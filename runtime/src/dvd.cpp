// Disc reads served from the exported game/ directory: disc offsets are mapped back to the
// files they came from through the disc's own FST (game/sys/fst.bin).
#include "bytes.h"
#include "runtime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <list>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <cwctype>

#include "platform.h"

namespace sh {
namespace {

struct DiscFile {
    uint64_t offset;
    uint32_t size;
    std::filesystem::path path;
};

std::vector<DiscFile> g_files;  // sorted by offset

struct OpenFile {
    const DiscFile* file;
    FILE* fp;
};
std::list<OpenFile> g_open;  // LRU of open handles

// FST names are Shift-JIS; the exporter wrote them as Unicode file names.
std::filesystem::path FstName(const std::string& name) { return plat::FstName(name); }


bool ReadAll(const std::filesystem::path& path, std::vector<uint8_t>* out) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

FILE* Handle(const DiscFile* file) {
    for (auto it = g_open.begin(); it != g_open.end(); ++it) {
        if (it->file == file) {
            g_open.splice(g_open.begin(), g_open, it);
            return it->fp;
        }
    }
    const double t0 = PerfSeconds();
    FILE* fp = plat::Fopen(file->path, "rb");
    const double open_ms = (PerfSeconds() - t0) * 1000.0;
    static const bool s_log = std::getenv("SH_DVD_LOG") != nullptr;  // debug: disc files opened
    if (s_log)
        Log("dvd open %s %.1f ms", file->path.string().c_str(), open_ms);
    if (open_ms > 10.0) {  // perf.log: slow opens (antivirus scan on open, cold disk)
        char line[512];
        std::snprintf(line, sizeof line, "dvd    abrir %.1f ms %s (%u KB)", open_ms, file->path.filename().string().c_str(),
                      file->size / 1024u);
        PerfText(line);
    }
    if (!fp)
        return nullptr;
    g_open.push_front({file, fp});
    if (g_open.size() > 16) {
        std::fclose(g_open.back().fp);
        g_open.pop_back();
    }
    return fp;
}

}  // namespace

std::filesystem::path g_game_dir;

namespace {
std::atomic<uint32_t> g_dvd_reads{0};
std::atomic<uint64_t> g_dvd_us{0};
}  // namespace

// perf.log: disc reads (count, ms incl. opens' seeks) since the last call.
void DvdPerfTake(uint32_t* reads, double* ms) {
    *reads = g_dvd_reads.exchange(0, std::memory_order_relaxed);
    *ms = (double)g_dvd_us.exchange(0, std::memory_order_relaxed) / 1000.0;
}

namespace {
std::vector<uint8_t> g_fst;                      // disc FST, mod files patched in
std::vector<std::filesystem::path> g_override;   // per FST entry: mod file serving it

std::wstring LowerW(std::wstring s) {
    for (wchar_t& c : s)
        c = (wchar_t)towlower(c);
    return s;
}

void Put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

// Disc file mods: every file under mods\<mod>\ whose path ends like a disc file (files\...,
// <anything>\files\..., or the bare disc path) replaces that file, at any size: it gets a new
// offset past the end of the disc in the FST the game sees. Code (main.dol, .rel modules) is
// recompiled into the executable and cannot be swapped; Dolphin texture packs (tex1_*) are not
// disc files.
void ApplyFileMods(const std::filesystem::path& mods_dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(mods_dir, ec) || g_fst.size() < 12)
        return;
    const uint32_t count = Be32(&g_fst[8]);
    if ((uint64_t)count * 12 > g_fst.size())
        return;
    const char* strings = (const char*)g_fst.data() + count * 12;
    const size_t strings_size = g_fst.size() - count * 12;
    std::map<std::wstring, uint32_t> by_path;  // lower-case disc path ("files/x/y") -> entry
    uint64_t disc_end = 0x57058000ull;          // GameCube disc size
    struct Dir {
        std::wstring path;
        uint32_t end;
    };
    std::vector<Dir> stack{{L"", count}};
    for (uint32_t i = 1; i < count; i++) {
        while (stack.size() > 1 && i >= stack.back().end)
            stack.pop_back();
        const uint8_t* e = &g_fst[i * 12];
        const uint32_t name_off = Be32(e) & 0x00FFFFFFu;
        if (name_off >= strings_size)
            return;
        const std::wstring name = FstName(std::string(strings + name_off)).wstring();
        const std::wstring path = stack.back().path.empty() ? name : stack.back().path + L"/" + name;
        if (e[0] != 0) {
            stack.push_back({path, Be32(e + 8)});
        } else {
            by_path[LowerW(path)] = i;
            disc_end = std::max<uint64_t>(disc_end, (uint64_t)Be32(e + 4) + Be32(e + 8));
        }
    }
    uint64_t next = (disc_end + 0x7FFFu) & ~0x7FFFull;
    const std::vector<std::filesystem::path> mods = ModsEnabled(mods_dir);  // later mods win
    g_override.assign(count, {});
    for (const auto& mod : mods) {
        int replaced = 0;
        for (auto it = std::filesystem::recursive_directory_iterator(
                 mod, std::filesystem::directory_options::skip_permission_denied, ec);
             it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (ec)
                break;
            if (!it->is_regular_file())
                continue;
            const auto& file = it->path();
            const std::wstring fname = LowerW(file.filename().wstring());
            if (fname.rfind(L"tex1_", 0) == 0)
                continue;
            std::vector<std::wstring> parts;
            for (const auto& part : std::filesystem::relative(file, mod, ec))
                parts.push_back(LowerW(part.wstring()));
            uint32_t entry = 0;
            for (size_t k = 0; k < parts.size() && entry == 0; k++) {
                std::wstring key;
                for (size_t j = k; j < parts.size(); j++)
                    key += (j > k ? L"/" : L"") + parts[j];
                if (auto f = by_path.find(key); f != by_path.end())
                    entry = f->second;
            }
            if (entry == 0)
                continue;
            const std::wstring ext = LowerW(file.extension().wstring());
            if (ext == L".rel" || ext == L".dol") {
                Log("mod \"%s\": %s es codigo recompilado, no se puede sustituir", mod.filename().string().c_str(),
                    file.filename().string().c_str());
                continue;
            }
            const auto size = std::filesystem::file_size(file, ec);
            if (ec || size >= 0x80000000ull || next + size >= 0xFFFF0000ull)
                continue;
            uint8_t* e = &g_fst[entry * 12];
            Put32(e + 4, (uint32_t)next);
            Put32(e + 8, (uint32_t)size);
            g_override[entry] = file;
            next = (next + size + 0x7FFFu) & ~0x7FFFull;
            replaced++;
        }
        if (replaced)
            Log("mod \"%s\": %d archivos del disco", mod.filename().string().c_str(), replaced);
    }
}
}  // namespace

bool DvdPrepare(const std::filesystem::path& game_dir, const std::filesystem::path& mods_dir, bool mods) {
    g_fst.clear();
    g_override.clear();
    if (!ReadAll(game_dir / "sys" / "fst.bin", &g_fst))
        return false;
    if (mods)
        ApplyFileMods(mods_dir);
    return true;
}

const std::vector<uint8_t>& DvdFst() { return g_fst; }

namespace {
// The menus' files (advertise\<language>\*.one, advertise\*.one, the 2P menu's mte_gcn.mtd and
// null.dff) read once in the background a few seconds after start: the first time a menu opens
// them, the open no longer waits on a cold disk / the antivirus scan (entering 2P: a 15 ms open
// inside a 35-75 ms load frame). Only the OS cache keeps them; nothing is held here.
void PrefetchMenus() {
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        static const char* const kLang[5] = {"E", "G", "F", "S", "I"};  // 0 en, 1 de, 2 fr, 3 es, 4 it
        const std::filesystem::path files = g_game_dir / "files";
        std::vector<std::filesystem::path> list;
        std::error_code ec;
        for (const auto& dir : {files / "advertise" / kLang[std::clamp(g_settings.language, 0, 4)], files / "advertise"})
            for (const auto& e : std::filesystem::directory_iterator(dir, ec))
                if (e.is_regular_file(ec) && e.path().extension() == ".one")
                    list.push_back(e.path());
        list.push_back(files / "mte_gcn.mtd");
        list.push_back(files / "null.dff");
        std::vector<char> buf(1u << 20);
        size_t total = 0;
        const double t0 = PerfSeconds();
        for (const auto& p : list) {
            std::ifstream f(p, std::ios::binary);
            while (f.read(buf.data(), std::streamsize(buf.size())) || f.gcount() > 0) {
                total += size_t(f.gcount());
                if (!f)
                    break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        Log("dvd: menus precargados (%zu archivos, %zu KB, %.0f ms)", list.size(), total / 1024u,
            (PerfSeconds() - t0) * 1000.0);
    }).detach();
}
}  // namespace

bool DvdInit(const std::filesystem::path& game_dir) {
    g_game_dir = game_dir;
    g_files.clear();
    const auto sys = game_dir / "sys";
    std::vector<uint8_t> boot;
    if (g_fst.empty() && !DvdPrepare(game_dir, {}, false))
        return false;
    const std::vector<uint8_t>& fst = g_fst;
    if (!ReadAll(sys / "boot.bin", &boot) || boot.size() < 0x440)
        return false;
    const uint32_t dol_off = Be32(&boot[0x420]);
    const uint32_t fst_off = Be32(&boot[0x424]);
    auto add_sys = [&](uint64_t off, const char* name) {
        const auto p = sys / name;
        std::error_code ec;
        const auto size = std::filesystem::file_size(p, ec);
        if (!ec)
            g_files.push_back({off, (uint32_t)size, p});
    };
    add_sys(0, "boot.bin");
    add_sys(0x440, "bi2.bin");
    add_sys(0x2440, "apploader.img");
    add_sys(dol_off, "main.dol");
    add_sys(fst_off, "fst.bin");

    // FST: 12-byte entries, then the string table.
    if (fst.size() < 12)
        return false;
    const uint32_t count = Be32(&fst[8]);
    if ((uint64_t)count * 12 > fst.size())
        return false;
    const char* strings = (const char*)fst.data() + count * 12;
    const size_t strings_size = fst.size() - count * 12;
    struct Dir {
        std::filesystem::path path;
        uint32_t end;
    };
    std::vector<Dir> stack{{game_dir / "files", count}};
    for (uint32_t i = 1; i < count; i++) {
        while (stack.size() > 1 && i >= stack.back().end)
            stack.pop_back();
        const uint8_t* e = &fst[i * 12];
        const uint32_t name_off = Be32(e) & 0x00FFFFFFu;
        const bool dir = e[0] != 0;
        if (name_off >= strings_size)
            return false;
        const std::string name(strings + name_off);
        const auto path = stack.back().path / FstName(name);
        if (dir)
            stack.push_back({path, Be32(e + 8)});
        else
            g_files.push_back({Be32(e + 4), Be32(e + 8),
                               i < g_override.size() && !g_override[i].empty() ? g_override[i] : path});
    }
    std::sort(g_files.begin(), g_files.end(),
              [](const DiscFile& a, const DiscFile& b) { return a.offset < b.offset; });
    Log("disc: %zu files mapped", g_files.size());
    PrefetchMenus();
    return true;
}

// Host file of a disc file, by name ("E0000_GC.sfd", any case; mods included). Empty if none.
std::filesystem::path DvdHostPath(const std::string& name) {
    const std::wstring want = LowerW(FstName(name).filename().wstring());
    for (const DiscFile& f : g_files)
        if (LowerW(f.path.filename().wstring()) == want)
            return f.path;
    return {};
}

bool DvdRead(uint64_t offset, void* out, uint32_t length) {
    // SH_DVD_DELAY_MS=<n> (tests): every read waits n ms first, a slow card / disc.
    static const int s_delay_ms = [] { const char* v = std::getenv("SH_DVD_DELAY_MS"); return v ? std::atoi(v) : 0; }();
    if (s_delay_ms > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(s_delay_ms));
    uint8_t* dst = (uint8_t*)out;
    while (length) {
        auto it = std::upper_bound(g_files.begin(), g_files.end(), offset,
                                   [](uint64_t o, const DiscFile& f) { return o < f.offset; });
        const DiscFile* file = nullptr;
        if (it != g_files.begin()) {
            const DiscFile& f = *std::prev(it);
            if (offset < f.offset + f.size)
                file = &f;
        }
        if (!file) {
            // Padding between files reads as zero.
            const uint64_t next = it == g_files.end() ? offset + length : it->offset;
            const uint32_t n = (uint32_t)std::min<uint64_t>(length, next - offset);
            if (n == 0)
                return false;
            std::memset(dst, 0, n);
            dst += n;
            offset += n;
            length -= n;
            continue;
        }
        const uint32_t n = (uint32_t)std::min<uint64_t>(length, file->offset + file->size - offset);
        FILE* fp = Handle(file);
        const double t0 = PerfSeconds();
#ifndef _WIN32
#define _fseeki64 fseeko
#endif
        if (!fp || _fseeki64(fp, (int64_t)(offset - file->offset), SEEK_SET) != 0 ||
            std::fread(dst, 1, n, fp) != n)
            return false;
        const double read_ms = (PerfSeconds() - t0) * 1000.0;
        static const int s_log_reads = [] {
            const char* v = std::getenv("SH_DVD_LOG");
            return v && v[0] >= '2' ? v[0] - '0' : 0;
        }();
        if (s_log_reads) {
            std::string chain;  // SH_DVD_LOG=3: guest call chain (LR, then saved return addresses)
            if (s_log_reads >= 3) {
                chain = std::string(" <- ") + SymbolName(g_ctx.lr);
                uint32_t sp = g_ctx.r[1];
                for (int k = 0; k < 18 && IsGuestRam(sp); k++) {
                    const uint32_t next = Read32(sp);
                    if (!next || !IsGuestRam(next))
                        break;
                    chain += " <- ";
                    chain += SymbolName(Read32(next + 4));
                    sp = next;
                }
            }
            if (s_log_reads >= 3)
                chain += " [hilo " + std::to_string(Read32(0x800000E4u)) + "]";
            Log("dvd read %.4f %s +%llX %u%s", t0, file->path.filename().string().c_str(),
                (unsigned long long)(offset - file->offset), n, chain.c_str());
        }
        g_dvd_reads.fetch_add(1, std::memory_order_relaxed);
        g_dvd_us.fetch_add((uint64_t)(read_ms * 1000.0), std::memory_order_relaxed);
        if (const double ms = read_ms; ms > 10.0) {
            char line[512];
            std::snprintf(line, sizeof line, "dvd    leer %.1f ms %s (%u KB)", ms, file->path.filename().string().c_str(),
                          n / 1024u);
            PerfText(line);
        }
        dst += n;
        offset += n;
        length -= n;
    }
    return true;
}

}  // namespace sh
