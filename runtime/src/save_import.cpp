// Import Sonic Heroes saves (G9SE/8P) from Dolphin into our slot A memory card image, before the
// card is loaded (DevicesInit). Players coming from Dolphin keep their progress.
//
// Sources:
//  1. Folder `import/` next to the exe (tests: SH_IMPORT_DIR): every *.gci (Dolphin GCI folder files /
//     exported saves: 0x40-byte DEntry + blocks) and every raw card image *.raw (any size 512 KB..16 MB,
//     e.g. Dolphin's MemoryCardA.USA.raw). A source is renamed to <name>.importado once used (
//     .importado-parcial when some of its saves did not fit); if it can't be renamed it is listed in
//     import/importados.txt (name, size, time) and skipped from then on: never imported twice.
//     Same-named files already on our card are replaced; between sources, the newest save wins.
//  2. Automatic, once (marker saves/dolphin_importado.txt), only when our card has no G9SE/8P file yet
//     (and only for the default card, not SH_CARD;
//     tests: SH_DOLPHIN_DIR=<Dolphin GC folder> searches only there, also with SH_CARD): Dolphin's own
//     folders (USA\Card A|B\*.gci, MemoryCardA|B.USA.raw); the source with the newest save wins. Dolphin's
//     files are only read.
// The card is backed up to <card>.bak-<yyyymmdd-hhmmss> before it changes. A card that exists but can't
// be read, or holds data that is not a valid card, is never touched. A missing / blank card
// becomes a freshly formatted 59-block card (serial built the way CARDFormat does with the zero flash ID
// our SRAM reports, so the game's VerifyID accepts it).
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#pragma comment(lib, "ole32.lib")  // CoTaskMemFree
#endif

#include "platform.h"
#include "runtime.h"

namespace sh {
namespace {
namespace fs = std::filesystem;

constexpr uint32_t kBlock = 0x2000;
constexpr uint32_t kOurSize = 0x80000;  // 4 Mbit: 64 blocks, 59 for files
constexpr uint32_t kMaxSize = 0x1000000;  // 128 Mbit (Dolphin's 2043-block card)
constexpr int kEntries = 127;
constexpr uint32_t kDentry = 0x40;
constexpr uint32_t kOffStart = 0x36, kOffLength = 0x38, kOffTime = 0x28;
// Directory block: counter/checksums at the end. BAT block: checksums, counter, free, last, map[].
constexpr uint32_t kDirCounter = 0x1FFA, kDirSum = 0x1FFC;
constexpr uint32_t kBatCounter = 4, kBatFree = 6, kBatLast = 8, kBatMap = 0x0A;

uint16_t Get16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint32_t Get32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
void Put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
void Put32(uint8_t* p, uint32_t v) { Put16(p, (uint16_t)(v >> 16)); Put16(p + 2, (uint16_t)v); }

// __CARDCheckSum: 16-bit sum and sum of complements of the big-endian words; 0xFFFF reads as 0.
void Checksum(const uint8_t* p, size_t n, uint16_t* sum, uint16_t* inv) {
    uint16_t a = 0, b = 0;
    for (size_t i = 0; i + 1 < n; i += 2) {
        const uint16_t w = Get16(p + i);
        a = (uint16_t)(a + w);
        b = (uint16_t)(b + (uint16_t)~w);
    }
    *sum = a == 0xFFFF ? 0 : a;
    *inv = b == 0xFFFF ? 0 : b;
}

bool SumOk(const uint8_t* p, size_t n, const uint8_t* at) {
    uint16_t a, b;
    Checksum(p, n, &a, &b);
    return Get16(at) == a && Get16(at + 2) == b;
}

bool IsHeroes(const uint8_t* e) { return std::memcmp(e, "G9SE", 4) == 0 && std::memcmp(e + 4, "8P", 2) == 0; }
bool IsFree(const uint8_t* e) { return Get32(e) == 0xFFFFFFFFu; }
std::string FileName(const uint8_t* e) { return std::string((const char*)e + 8, strnlen((const char*)e + 8, 32)); }
std::string Narrow(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

struct SaveFile {
    uint8_t dentry[kDentry];
    std::vector<uint8_t> data;
    size_t source;  // index in the source list
};

// A raw card image with its active directory / BAT copy.
struct Card {
    std::vector<uint8_t> img;
    uint8_t dir[kBlock];
    uint8_t bat[kBlock];
    uint16_t counter = 0;  // highest update counter seen (dir/BAT); the next write uses +1
    uint32_t Blocks() const { return (uint32_t)(img.size() / kBlock); }
    uint16_t Map(uint32_t blk) const { return Get16(bat + kBatMap + (blk - 5) * 2); }
    void SetMap(uint32_t blk, uint16_t v) { Put16(bat + kBatMap + (blk - 5) * 2, v); }
};

// Picks the valid copy with the newer counter (the SDK compares (s16)(c0 - c1)).
int PickCopy(bool ok0, uint16_t c0, bool ok1, uint16_t c1) {
    if (ok0 && ok1)
        return (int16_t)(uint16_t)(c0 - c1) < 0 ? 1 : 0;
    return ok0 ? 0 : ok1 ? 1 : -1;
}

bool ParseCard(Card& c) {
    const size_t n = c.img.size();
    if (n < kOurSize || n > kMaxSize || n % kBlock != 0)
        return false;
    const uint8_t* d0 = &c.img[1 * kBlock];
    const uint8_t* d1 = &c.img[2 * kBlock];
    const uint8_t* b0 = &c.img[3 * kBlock];
    const uint8_t* b1 = &c.img[4 * kBlock];
    const int di = PickCopy(SumOk(d0, kDirSum, d0 + kDirSum), Get16(d0 + kDirCounter),
                            SumOk(d1, kDirSum, d1 + kDirSum), Get16(d1 + kDirCounter));
    const int bi = PickCopy(SumOk(b0 + 4, kBlock - 4, b0), Get16(b0 + kBatCounter),
                            SumOk(b1 + 4, kBlock - 4, b1), Get16(b1 + kBatCounter));
    if (di < 0 || bi < 0)
        return false;
    std::memcpy(c.dir, di ? d1 : d0, kBlock);
    std::memcpy(c.bat, bi ? b1 : b0, kBlock);
    c.counter = std::max(Get16(c.dir + kDirCounter), Get16(c.bat + kBatCounter));
    return Get16(c.bat + kBatFree) <= c.Blocks() - 5;
}

// Follows a file's BAT chain; false on a broken chain.
bool Chain(const Card& c, const uint8_t* e, std::vector<uint32_t>* out) {
    out->clear();
    uint32_t blk = Get16(e + kOffStart);
    const uint32_t len = Get16(e + kOffLength);
    if (len == 0)
        return false;
    for (uint32_t i = 0; i < len; i++) {
        if (blk < 5 || blk >= c.Blocks() || std::find(out->begin(), out->end(), blk) != out->end())
            return false;
        out->push_back(blk);
        blk = c.Map(blk);
    }
    return true;
}

bool CardHasHeroes(const Card& c) {
    for (int i = 0; i < kEntries; i++)
        if (IsHeroes(c.dir + i * kDentry))
            return true;
    return false;
}

// Freshly formatted card, as CARDFormat lays it out (flash ID all zero, like our SRAM).
Card NewCard() {
    Card c;
    c.img.assign(kOurSize, 0xFF);
    uint8_t* h = c.img.data();
    const int64_t secs = (int64_t)std::time(nullptr) - 946684800;  // OSTime counts from 2000
    const int64_t time = std::max<int64_t>(secs, 1) * 40500000;    // timebase 40.5 MHz
    int64_t rand = time;
    for (int i = 0; i < 12; i++) {
        rand = (int64_t)((uint64_t)rand * 1103515245u + 12345u) >> 16;
        h[i] = (uint8_t)rand;  // flashID[i] (0) + rand
        rand = ((int64_t)((uint64_t)rand * 1103515245u + 12345u) >> 16) & 0x7FFF;
    }
    Put32(h + 0x0C, (uint32_t)((uint64_t)time >> 32));
    Put32(h + 0x10, (uint32_t)time);
    Put32(h + 0x14, 0);           // SRAM counter bias
    Put32(h + 0x18, 1);           // SRAM language
    Put32(h + 0x1C, 0);
    Put16(h + 0x20, 0);           // device ID
    Put16(h + 0x22, kOurSize / 0x20000);  // size in Mbit
    Put16(h + 0x24, 0);           // encoding ANSI (USA)
    uint16_t a, b;
    Checksum(h, 0x1FC, &a, &b);
    Put16(h + 0x1FC, a);
    Put16(h + 0x1FE, b);
    for (int i = 0; i < 2; i++) {
        uint8_t* d = &c.img[(1 + i) * kBlock];
        Put16(d + kDirCounter, (uint16_t)i);
        Checksum(d, kDirSum, &a, &b);
        Put16(d + kDirSum, a);
        Put16(d + kDirSum + 2, b);
        uint8_t* t = &c.img[(3 + i) * kBlock];
        std::memset(t, 0, kBlock);
        Put16(t + kBatCounter, (uint16_t)i);
        Put16(t + kBatFree, (uint16_t)(kOurSize / kBlock - 5));
        Put16(t + kBatLast, 4);
        Checksum(t + 4, kBlock - 4, &a, &b);
        Put16(t, a);
        Put16(t + 2, b);
    }
    ParseCard(c);
    return c;
}

// Writes the edited directory / BAT into both copies with the next update counter.
void Commit(Card& c) {
    c.counter = (uint16_t)(c.counter + 1);
    uint16_t a, b;
    Put16(c.dir + kDirCounter, c.counter);
    Checksum(c.dir, kDirSum, &a, &b);
    Put16(c.dir + kDirSum, a);
    Put16(c.dir + kDirSum + 2, b);
    Put16(c.bat + kBatCounter, c.counter);
    Checksum(c.bat + 4, kBlock - 4, &a, &b);
    Put16(c.bat, a);
    Put16(c.bat + 2, b);
    for (int i = 0; i < 2; i++) {
        std::memcpy(&c.img[(1 + i) * kBlock], c.dir, kBlock);
        std::memcpy(&c.img[(3 + i) * kBlock], c.bat, kBlock);
    }
}

// Inserts (or replaces the same-named file); the card is left unchanged on failure.
bool Insert(Card& c, const SaveFile& f) {
    Card backup = c;
    const uint32_t len = Get16(f.dentry + kOffLength);
    int slot = -1;
    std::vector<uint32_t> chain;
    for (int i = 0; i < kEntries; i++) {
        uint8_t* e = c.dir + i * kDentry;
        if (!IsFree(e) && std::memcmp(e, f.dentry, 6) == 0 && std::memcmp(e + 8, f.dentry + 8, 32) == 0) {
            if (!Chain(c, e, &chain)) {
                Log("importar partidas: %s de la tarjeta esta danado, no se reemplaza", FileName(f.dentry).c_str());
                c = backup;
                return false;
            }
            for (uint32_t blk : chain)
                c.SetMap(blk, 0);
            Put16(c.bat + kBatFree, (uint16_t)(Get16(c.bat + kBatFree) + chain.size()));
            std::memset(e, 0xFF, kDentry);
            slot = i;
            Log("importar partidas: se reemplaza %s de la tarjeta", FileName(f.dentry).c_str());
            break;
        }
    }
    for (int i = 0; slot < 0 && i < kEntries; i++)
        if (IsFree(c.dir + i * kDentry))
            slot = i;
    if (slot < 0 || Get16(c.bat + kBatFree) < len) {
        Log("importar partidas: no cabe %s (%u bloques, libres %u)", FileName(f.dentry).c_str(), len,
            slot < 0 ? 0u : Get16(c.bat + kBatFree));
        c = backup;
        return false;
    }
    // Allocate like the SDK: forward from the last allocated block, wrapping to block 5.
    std::vector<uint32_t> blocks;
    uint32_t cur = Get16(c.bat + kBatLast);
    for (uint32_t tries = 0; blocks.size() < len && tries < c.Blocks(); tries++) {
        cur = cur + 1 >= c.Blocks() || cur + 1 < 5 ? 5 : cur + 1;
        if (c.Map(cur) == 0 && std::find(blocks.begin(), blocks.end(), cur) == blocks.end())
            blocks.push_back(cur);
    }
    if (blocks.size() < len) {
        Log("importar partidas: BAT inconsistente, no se importa %s", FileName(f.dentry).c_str());
        c = backup;
        return false;
    }
    for (uint32_t i = 0; i < len; i++) {
        c.SetMap(blocks[i], i + 1 < len ? (uint16_t)blocks[i + 1] : 0xFFFF);
        std::memcpy(&c.img[blocks[i] * kBlock], &f.data[i * kBlock], kBlock);
    }
    Put16(c.bat + kBatFree, (uint16_t)(Get16(c.bat + kBatFree) - len));
    Put16(c.bat + kBatLast, (uint16_t)blocks.back());
    uint8_t* e = c.dir + slot * kDentry;
    std::memcpy(e, f.dentry, kDentry);
    Put16(e + kOffStart, (uint16_t)blocks[0]);
    Commit(c);
    return true;
}

bool ReadAll(const fs::path& p, std::vector<uint8_t>* out, uintmax_t max) {
    std::error_code ec;
    const uintmax_t n = fs::file_size(p, ec);
    if (ec || n > max)
        return false;
    FILE* f = plat::Fopen(p, "rb");
    if (f == nullptr)
        return false;
    out->resize((size_t)n);
    const bool ok = std::fread(out->data(), 1, out->size(), f) == out->size();
    std::fclose(f);
    return ok;
}

bool WriteAll(const fs::path& p, const std::vector<uint8_t>& data) {
    fs::path tmp = p;
    tmp += ".tmp";
    FILE* f = plat::Fopen(tmp, "wb");
    if (f == nullptr)
        return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = std::fclose(f) == 0 && ok;
    std::error_code ec;
    if (ok)
        fs::rename(tmp, p, ec);
    if (!ok || ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

// Sonic Heroes files of a .gci or raw card; `found` counts them (0: nothing for us there).
bool LoadSource(const fs::path& p, size_t index, std::vector<SaveFile>* out, int* found) {
    *found = 0;
    const size_t before = out->size();
    std::string ext = Narrow(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
    std::vector<uint8_t> bytes;
    if (ext == ".gci") {
        if (!ReadAll(p, &bytes, kMaxSize + kDentry) || bytes.size() < kDentry + kBlock) {
            Log("importar partidas: %s no es un .gci valido", Narrow(p).c_str());
            return false;
        }
        if (!IsHeroes(bytes.data())) {
            Log("importar partidas: omitido %s (%.4s/%.2s, no es Sonic Heroes USA)", Narrow(p).c_str(),
                (const char*)bytes.data(), (const char*)bytes.data() + 4);
            return false;
        }
        const uint32_t len = Get16(bytes.data() + kOffLength);
        if (len == 0 || bytes.size() != kDentry + (size_t)len * kBlock) {
            Log("importar partidas: %s tamano incoherente (%u bloques)", Narrow(p).c_str(), len);
            return false;
        }
        SaveFile f;
        std::memcpy(f.dentry, bytes.data(), kDentry);
        f.data.assign(bytes.begin() + kDentry, bytes.end());
        f.source = index;
        out->push_back(std::move(f));
        *found = 1;
        return true;
    }
    Card c;
    if (!ReadAll(p, &c.img, kMaxSize) || !ParseCard(c)) {
        Log("importar partidas: %s no es una tarjeta de memoria valida", Narrow(p).c_str());
        return false;
    }
    for (int i = 0; i < kEntries; i++) {
        const uint8_t* e = c.dir + i * kDentry;
        if (IsFree(e))
            continue;
        if (!IsHeroes(e)) {
            Log("importar partidas: omitido %.4s/%.2s %s de %s", (const char*)e, (const char*)e + 4,
                FileName(e).c_str(), Narrow(p.filename()).c_str());
            continue;
        }
        std::vector<uint32_t> chain;
        if (!Chain(c, e, &chain)) {
            Log("importar partidas: %s danado en %s", FileName(e).c_str(), Narrow(p).c_str());
            out->resize(before);
            *found = 0;
            return false;
        }
        SaveFile f;
        std::memcpy(f.dentry, e, kDentry);
        for (uint32_t blk : chain)
            f.data.insert(f.data.end(), c.img.begin() + blk * kBlock, c.img.begin() + (blk + 1) * kBlock);
        f.source = index;
        out->push_back(std::move(f));
        ++*found;
    }
    return *found > 0;
}

fs::path EnvPath(const char* name) {
#ifdef _WIN32
    std::wstring w(name, name + std::strlen(name));
    wchar_t* v = nullptr;
    size_t n = 0;
    fs::path p;
    if (_wdupenv_s(&v, &n, w.c_str()) == 0 && v != nullptr && *v)
        p = v;
    std::free(v);
    return p;
#else
    const char* v = std::getenv(name);
    return v != nullptr && *v ? fs::path(v) : fs::path();
#endif
}

std::vector<fs::path> DolphinRoots() {
    std::vector<fs::path> roots;
    if (fs::path p = EnvPath("SH_DOLPHIN_DIR"); !p.empty())
        return {p};
#ifdef _WIN32
    PWSTR docs = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)) && docs != nullptr)
        roots.push_back(fs::path(docs) / "Dolphin Emulator" / "GC");
    CoTaskMemFree(docs);
    if (fs::path p = EnvPath("OneDrive"); !p.empty())
        roots.push_back(p / "Documents" / "Dolphin Emulator" / "GC");
    if (fs::path p = EnvPath("USERPROFILE"); !p.empty()) {
        roots.push_back(p / "Documents" / "Dolphin Emulator" / "GC");
        roots.push_back(p / "OneDrive" / "Documents" / "Dolphin Emulator" / "GC");
    }
    if (fs::path p = EnvPath("APPDATA"); !p.empty())
        roots.push_back(p / "Dolphin Emulator" / "GC");
#else
    if (fs::path p = EnvPath("XDG_DATA_HOME"); !p.empty())
        roots.push_back(p / "dolphin-emu" / "GC");
    if (fs::path h = EnvPath("HOME"); !h.empty()) {
        roots.push_back(h / ".local" / "share" / "dolphin-emu" / "GC");
        roots.push_back(h / ".dolphin-emu" / "GC");
        roots.push_back(h / ".var" / "app" / "org.DolphinEmu.dolphin-emu" / "data" / "dolphin-emu" / "GC");
    }
#endif
    return roots;
}

std::vector<fs::path> ListFiles(const fs::path& dir, const char* ext_a, const char* ext_b) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec))
            continue;
        std::string ext = Narrow(it->path().extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
        if (ext == ext_a || (ext_b != nullptr && ext == ext_b))
            out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Newest Dolphin source (a GCI folder or a raw card) holding Sonic Heroes saves.
std::vector<SaveFile> FindDolphinSaves() {
    std::vector<SaveFile> best;
    uint32_t best_time = 0;
    std::string best_desc;
    std::vector<fs::path> seen;
    for (const fs::path& root : DolphinRoots()) {
        std::error_code ec;
        const fs::path canon = fs::weakly_canonical(root, ec);
        if (!fs::is_directory(root, ec) || std::find(seen.begin(), seen.end(), canon) != seen.end())
            continue;
        seen.push_back(canon);
        for (const char* slot : {"A", "B"}) {
            std::vector<std::vector<SaveFile>> sources(2);
            for (const fs::path& gci : ListFiles(root / "USA" / (std::string("Card ") + slot), ".gci", nullptr)) {
                std::vector<uint8_t> head(kDentry);
                if (FILE* f = plat::Fopen(gci, "rb")) {  // peek: only read our game's files whole
                    const bool ok = std::fread(head.data(), 1, kDentry, f) == kDentry;
                    std::fclose(f);
                    int found = 0;
                    if (ok && IsHeroes(head.data()))
                        LoadSource(gci, 0, &sources[0], &found);
                }
            }
            const fs::path raw = root / (std::string("MemoryCard") + slot + ".USA.raw");
            if (fs::is_regular_file(raw, ec)) {
                int found = 0;
                LoadSource(raw, 0, &sources[1], &found);
            }
            for (int k = 0; k < 2; k++) {
                uint32_t t = 0;
                for (const SaveFile& f : sources[k])
                    t = std::max(t, Get32(f.dentry + kOffTime));
                if (!sources[k].empty() && (best.empty() || t > best_time)) {
                    best = std::move(sources[k]);
                    best_time = t;
                    best_desc = Narrow(k == 0 ? root / "USA" / (std::string("Card ") + slot) : raw) +
                                (k == 0 ? " (carpeta GCI)" : " (tarjeta raw)");
                }
            }
        }
    }
    if (!best.empty())
        Log("importar partidas: desde Dolphin %s", best_desc.c_str());
    return best;
}

std::string Stamp() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
    return buf;
}

}  // namespace

void ImportDolphinSaves(const std::filesystem::path& card_path, bool search_dolphin) {
    std::error_code ec;
    // 1. Import folder.
    fs::path import_dir = EnvPath("SH_IMPORT_DIR");
    if (import_dir.empty())
        import_dir = plat::ExeDir() / "import";
    std::vector<fs::path> sources;
    std::vector<int> wanted;  // Sonic Heroes files per source
    std::vector<SaveFile> files;
    const fs::path done_list = import_dir / "importados.txt";
    const std::string done_text = [&] {
        std::vector<uint8_t> b;
        return ReadAll(done_list, &b, 1u << 20) ? std::string(b.begin(), b.end()) : std::string();
    }();
    auto done_key = [&](const fs::path& p) {
        std::error_code e2;
        const auto size = fs::file_size(p, e2);
        const auto time = fs::last_write_time(p, e2).time_since_epoch().count();
        return Narrow(p.filename()) + "\t" + std::to_string(size) + "\t" + std::to_string((long long)time);
    };
    if (fs::is_directory(import_dir, ec)) {
        for (const fs::path& p : ListFiles(import_dir, ".gci", ".raw")) {
            if (done_text.find(done_key(p) + "\n") != std::string::npos)
                continue;  // imported before, could not be renamed
            int found = 0;
            if (LoadSource(p, sources.size(), &files, &found)) {
                sources.push_back(p);
                wanted.push_back(found);
            }
        }
    }

    // Same save in two sources: the newest one is imported, the other source counts as done.
    for (size_t i = 0; i < files.size(); i++)
        for (size_t j = i + 1; j < files.size();) {
            if (std::memcmp(files[i].dentry, files[j].dentry, 6) != 0 ||
                std::memcmp(files[i].dentry + 8, files[j].dentry + 8, 32) != 0) {
                j++;
                continue;
            }
            if (Get32(files[j].dentry + kOffTime) > Get32(files[i].dentry + kOffTime))
                std::swap(files[i], files[j]);
            Log("importar partidas: %s repetido, se importa el mas reciente", FileName(files[i].dentry).c_str());
            if (files[j].source < wanted.size())
                wanted[files[j].source]--;
            files.erase(files.begin() + (std::ptrdiff_t)j);
        }

    // Our card. One that exists but can't be read now (locked, cloud file) or isn't a card: untouched.
    Card card;
    const bool exists = fs::exists(card_path, ec) || ec;
    const bool read = exists && ReadAll(card_path, &card.img, kMaxSize);
    bool valid = read && card.img.size() == kOurSize && ParseCard(card) &&
                 SumOk(card.img.data(), 0x1FC, card.img.data() + 0x1FC) && Get16(card.img.data() + 0x22) == 4;
    const bool blank = read && !card.img.empty() &&
                       std::all_of(card.img.begin(), card.img.end(), [&](uint8_t v) { return v == card.img[0]; });
    if (exists && !valid && !blank) {
        if (!files.empty() || search_dolphin)
            Log("importar partidas: no se puede leer %s o no es una tarjeta valida: no se importa nada",
                Narrow(card_path).c_str());
        return;
    }

    // 2. Dolphin's folders, only for a player without a Sonic Heroes save yet.
    // Once: a player who later deletes the save in the game doesn't get Dolphin's back.
    const fs::path marker = card_path.parent_path() / "dolphin_importado.txt";
    const bool dolphin = (search_dolphin || !EnvPath("SH_DOLPHIN_DIR").empty()) && !fs::exists(marker, ec);
    bool from_dolphin = false;
    if (files.empty() && dolphin && !(valid && CardHasHeroes(card))) {
        files = FindDolphinSaves();
        from_dolphin = !files.empty();
    }
    if (files.empty())
        return;

    if (!valid) {
        if (exists)
            Log("importar partidas: %s sin formato, se crea una tarjeta nueva", Narrow(card_path).c_str());
        card = NewCard();
    }
    std::vector<int> imported(sources.size(), 0);
    int total = 0;
    for (const SaveFile& f : files) {
        if (!Insert(card, f))
            continue;
        total++;
        if (f.source < imported.size() && !sources.empty())
            imported[f.source]++;
        Log("importar partidas: %s (%u bloques) importado", FileName(f.dentry).c_str(), Get16(f.dentry + kOffLength));
    }
    if (total == 0)
        return;

    fs::create_directories(card_path.parent_path(), ec);
    if (exists) {
        fs::path bak = card_path;
        bak += ".bak-" + Stamp();
        for (int n = 2; fs::exists(bak, ec); n++) {
            bak = card_path;
            bak += ".bak-" + Stamp() + "-" + std::to_string(n);
        }
        if (!fs::copy_file(card_path, bak, fs::copy_options::none, ec) || ec) {
            Log("importar partidas: no se pudo copiar %s a %s, no se importa nada", Narrow(card_path).c_str(),
                Narrow(bak).c_str());
            return;
        }
        Log("importar partidas: copia de seguridad %s", Narrow(bak).c_str());
    }
    if (!WriteAll(card_path, card.img)) {
        Log("importar partidas: no se pudo escribir %s", Narrow(card_path).c_str());
        return;
    }
    Log("importar partidas: %d archivo(s) en %s", total, Narrow(card_path).c_str());
    if (from_dolphin) {
        const std::string note = "Partida de Dolphin importada " + Stamp() + ". Borra este archivo para importar otra vez.\n";
        WriteAll(marker, std::vector<uint8_t>(note.begin(), note.end()));
    }
    // Every source that gave something is done (never imported again over newer progress).
    std::string add_done;
    for (size_t i = 0; i < sources.size(); i++) {
        if (imported[i] == 0 && wanted[i] > 0)
            continue;  // nothing of it fit: tried again next start
        const std::string key = done_key(sources[i]);
        const char* suffix = imported[i] >= wanted[i] ? ".importado" : ".importado-parcial";
        fs::path done = sources[i];
        done += suffix;
        for (int n = 2; fs::exists(done, ec); n++) {
            done = sources[i];
            done += std::string(suffix) + std::to_string(n);
        }
        fs::rename(sources[i], done, ec);
        if (ec) {
            Log("importar partidas: no se pudo renombrar %s (queda anotado en importados.txt)", Narrow(sources[i]).c_str());
            add_done += key + "\n";
        }
    }
    if (!add_done.empty()) {
        const std::string all = done_text + add_done;
        WriteAll(done_list, std::vector<uint8_t>(all.begin(), all.end()));
    }
}

}  // namespace sh
