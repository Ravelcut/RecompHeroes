// Sonic Heroes - native PC runtime entry point.
//
// Boots the recompiled main.dol against the game data exported from the user's own disc into
// game/ (next to the executable), the way the console's IPL and apploader would.
#include <algorithm>
#include <atomic>
#include <array>
#include <unordered_map>
#include <chrono>
#include <cwchar>
#include <cstdlib>
#include "runtime.h"

#include "ppc_config.h"

extern "C" {
#include "gxruntime/aurora_backend.h"
#include "gxruntime/platform.h"
}

#include "platform.h"

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <timeapi.h>
#include <shellapi.h>
#else
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <execinfo.h>
#include <signal.h>
#include <strings.h>
#include <unistd.h>
#endif

#include <csignal>
#include <exception>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

extern "C" void dol_aurora_render_status(unsigned long long* beat, int* phase);  // aurora_gx_thread.cpp
extern "C" unsigned long dol_aurora_render_tid();
extern "C" unsigned long dol_aurora_game_tid();
extern "C" unsigned long dol_aurora_present_tid();
extern "C" unsigned long aurora_render_worker_tid();

namespace sh {
uint32_t g_guest_scratch = 0;  // runtime.h
// Game-thread beat (debug tools, each game frame): the render watchdog cannot see a game thread stuck
// in a loop, since the render thread keeps beating while it waits for frames.
std::atomic<unsigned long long> g_game_beat{0};
std::atomic<unsigned long> g_game_tid{0};
void NoteGameBeat() {
#ifdef _WIN32
    if (g_game_tid.load(std::memory_order_relaxed) == 0)
        g_game_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
#endif
    g_game_beat.fetch_add(1, std::memory_order_relaxed);
}
extern "C" int aurora_get_backend(void);
extern "C" const char* aurora_get_gpu_info(void);

namespace {

FILE* g_log = nullptr;
std::mutex g_log_mutex;

uint32_t Be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

std::filesystem::path ExeDir() { return plat::ExeDir(); }

bool ReadFileBytes(const std::filesystem::path& p, std::vector<uint8_t>* out) {
    std::ifstream f(p, std::ios::binary);
    if (!f)
        return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

uint64_t Fnv1a(const std::vector<uint8_t>& bytes) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint8_t b : bytes) {
        h ^= b;
        h *= 0x100000001b3ull;
    }
    return h;
}

bool LoadDol(const std::vector<uint8_t>& dol) {
    if (dol.size() < 0x100)
        return false;
    const uint8_t* h = dol.data();
    for (uint32_t i = 0; i < 18; i++) {
        const uint32_t off = Be32(h + i * 4), addr = Be32(h + 0x48 + i * 4), size = Be32(h + 0x90 + i * 4);
        if (!size)
            continue;
        uint8_t* dst = GuestPtr(addr, size);
        if (!dst || (uint64_t)off + size > dol.size())
            return false;
        std::memcpy(dst, h + off, size);
    }
    const uint32_t bss = Be32(h + 0xD8), bss_size = Be32(h + 0xDC);
    if (uint8_t* p = GuestPtr(bss, bss_size)) {
        // BSS overlaps the small data sections in the DOL; only clear what no section covers.
        for (uint32_t a = bss; a < bss + bss_size; a += 4) {
            bool covered = false;
            for (uint32_t i = 7; i < 18 && !covered; i++) {
                const uint32_t sa = Be32(h + 0x48 + i * 4), ss = Be32(h + 0x90 + i * 4);
                covered = ss && a >= sa && a < sa + ss;
            }
            if (!covered)
                std::memset(p + (a - bss), 0, 4);
        }
    }
    return true;
}


bool SetupBoot(const std::filesystem::path& game) {
    std::vector<uint8_t> boot, bi2;
    const std::vector<uint8_t>& fst = DvdFst();
    if (!ReadFileBytes(game / "sys" / "boot.bin", &boot) || boot.size() < 0x440 || fst.empty() ||
        !ReadFileBytes(game / "sys" / "bi2.bin", &bi2))
        return false;
    std::memcpy(GuestPtr(0x80000000u, 0x20), boot.data(), 0x20);  // disc ID block
    Write32(0x80000020u, 0x0D15EA5Eu);  // booted from disc
    Write32(0x80000024u, 1);
    Write32(0x80000028u, kMem1Size);
    Write32(0x8000002Cu, 0x00000003u);  // retail console
    const uint32_t fst_size = (uint32_t)fst.size();
    const uint32_t fst_addr = (0x81800000u - fst_size) & ~31u;
    const uint32_t bi2_addr = (fst_addr - (uint32_t)bi2.size()) & ~31u;
    g_guest_scratch = (bi2_addr - kGuestScratchSize) & ~31u;  // below bi2, out of the arena
    std::memset(GuestPtr(g_guest_scratch, kGuestScratchSize), 0, kGuestScratchSize);
    std::memcpy(GuestPtr(fst_addr, fst_size), fst.data(), fst_size);
    std::memcpy(GuestPtr(bi2_addr, (uint32_t)bi2.size()), bi2.data(), bi2.size());
    Write32(0x80000030u, 0);         // arena low: from the DOL
    Write32(0x80000034u, g_guest_scratch);  // arena high (the runtime's scratch above it)
    Write32(0x80000038u, fst_addr);
    Write32(0x8000003Cu, Be32(&boot[0x42C]));
    Write32(0x800000CCu, 0);  // NTSC
    Write32(0x800000D0u, 0x01000000u);  // ARAM
    Write32(0x800000F0u, kMem1Size);
    Write32(0x800000F4u, bi2_addr);
    Write32(0x800000F8u, 162000000u);  // bus clock
    Write32(0x800000FCu, 486000000u);  // CPU clock
    return true;
}

bool ResolveGuest(void*, u32 address, u32 size, DolGuestAddressSpace space, DolGuestResourceKind,
                  const void** data, u32* available) {
    uint32_t phys;
    if (space == DOL_GUEST_ADDRESS_PHYSICAL || address < 0x80000000u)
        phys = address & 0x3FFFFFFFu;
    else
        phys = address & 0x3FFFFFFFu;
    if (phys >= kMem1Size)
        return false;
    *data = g_base + 0x80000000u + phys;
    *available = kMem1Size - phys;
    (void)size;
    return true;
}

// Call stack of the current thread into the log (abort / terminate: no exception record).
#ifndef _WIN32
void LogStack() {
    void* frames[48];
    const int n = backtrace(frames, 48);
    char** names = backtrace_symbols(frames, n);
    for (int i = 1; i < n; i++)
        Log("  #%d %s", i - 1, names ? names[i] : "?");
    std::free(names);
}
#else
void LogStack() {
    void* frames[48];
    const USHORT n = CaptureStackBackTrace(1, 48, frames, nullptr);
    HANDLE proc = GetCurrentProcess();
    static const bool sym_ok = [proc] {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        return SymInitialize(proc, nullptr, TRUE) != FALSE;
    }();
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
    for (USHORT i = 0; i < n; i++) {
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;
        DWORD64 disp = 0;
        HMODULE mod = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)frames[i], &mod);
        char mod_name[MAX_PATH] = "?";
        if (mod)
            GetModuleFileNameA(mod, mod_name, MAX_PATH);
        const char* base = std::strrchr(mod_name, '\\');
        if (sym_ok && SymFromAddr(proc, (DWORD64)frames[i], &disp, sym))
            Log("  #%u %s!%s+0x%llX", i, base ? base + 1 : mod_name, sym->Name, (unsigned long long)disp);
        else
            Log("  #%u %s+0x%llX", i, base ? base + 1 : mod_name,
                (unsigned long long)((uint8_t*)frames[i] - (uint8_t*)mod));
    }
}
#endif

void OnAbort(int) {
    Log("CRASH: abort() en hilo %lu", plat::ThreadId());
    LogStack();
    if (g_log)
        std::fflush(g_log);
}

void OnTerminate() {
    const char* what = "(sin excepcion)";
    std::string msg;
    if (auto e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& ex) {
            msg = ex.what();
            what = msg.c_str();
        } catch (...) {
            what = "(excepcion desconocida)";
        }
    }
    Log("CRASH: std::terminate: %s", what);
    std::abort();
}

// Freeze diagnosis: the render loop stops beating for 4 s (Windows then closes the game as hung,
// with no crash log): log what the render thread was doing and where the game thread is, and how
// long it took if it comes back.
#ifdef _WIN32
// Hang watchdog: the render thread's stack (suspended a moment), symbols from the pdb.
void LogThreadStack(unsigned long tid, const char* tag = "render", bool ours_only = false) {
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (th == nullptr)
        return;
    HANDLE proc = GetCurrentProcess();
    static const bool sym_ok = [proc] {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        return SymInitialize(proc, nullptr, TRUE) != FALSE;
    }();
    DWORD64 pcs[40];
    int n = 0;
    if (SuspendThread(th) != (DWORD)-1) {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(th, &ctx)) {
            STACKFRAME64 f{};
            f.AddrPC.Offset = ctx.Rip;
            f.AddrPC.Mode = AddrModeFlat;
            f.AddrFrame.Offset = ctx.Rbp;
            f.AddrFrame.Mode = AddrModeFlat;
            f.AddrStack.Offset = ctx.Rsp;
            f.AddrStack.Mode = AddrModeFlat;
            while (n < 40 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, th, &f, &ctx, nullptr,
                                         SymFunctionTableAccess64, SymGetModuleBase64, nullptr) &&
                   f.AddrPC.Offset != 0)
                pcs[n++] = f.AddrPC.Offset;
        }
        ResumeThread(th);  // before any logging: the log may need a lock the thread holds
    }
    CloseHandle(th);
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
    std::vector<std::string> lines;
    bool ours = false;
    const HMODULE exe = GetModuleHandleW(nullptr);
    for (int i = 0; i < n; i++) {
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;
        DWORD64 disp = 0;
        HMODULE mod = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)pcs[i], &mod);
        ours |= mod == exe;
        char line[400];
        if (sym_ok && SymFromAddr(proc, pcs[i], &disp, sym))
            std::snprintf(line, sizeof line, "  %s #%d %s+0x%llX", tag, i, sym->Name, (unsigned long long)disp);
        else
            std::snprintf(line, sizeof line, "  %s #%d %llX", tag, i, (unsigned long long)pcs[i]);
        lines.emplace_back(line);
    }
    if (ours_only && !ours)
        return;  // a system / driver pool thread: no code of ours on its stack
    for (const std::string& l : lines)
        Log("%s", l.c_str());
}
#endif

#ifdef _WIN32
#ifdef SH_PGO_GEN
extern "C" int __llvm_profile_write_file(void);
#endif

// Walks a suspended thread's stack with the OS unwind tables (no dbghelp, no allocation: StackWalk64
// while the thread was suspended inside the heap or dbghelp could deadlock the sampler). Code without
// unwind data (driver JIT, shader compilers) is taken for a leaf, which can lead the walk to a bad
// stack address: the read faults are caught and the walk stops there (before, they killed the game
// when the render thread was sampled in a level).
static void SampleStack(CONTEXT ctx, DWORD64* pcs, int max) {
    __try {
        for (int n = 0; n < max && ctx.Rip != 0; ++n) {
            pcs[n] = ctx.Rip;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr);
            if (fe == nullptr) {  // leaf: return address on top of the stack
                ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
                ctx.Rsp += 8;
            } else {
                void* hd = nullptr;
                DWORD64 ef = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fe, &ctx, &hd, &ef, nullptr);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// SH_PROF="start:secs[:game|worker|present]": sampling profiler. From start (s after launch) for secs,
// every ms the render (or game, render worker, present) thread is suspended and its stack walked;
// prof.txt gets the hottest functions, self (top frame) and inclusive (anywhere in the first 24 frames).
void StartSampler() {
    const char* env = std::getenv("SH_PROF");
    if (env == nullptr)
        return;
    double start = 0, secs = 0;
    char which[16] = "";
    if (std::sscanf(env, "%lf:%lf:%15s", &start, &secs, which) < 2)
        return;
    const bool game = std::strcmp(which, "game") == 0;
    const bool worker = std::strcmp(which, "worker") == 0;
    const bool present = std::strcmp(which, "present") == 0;
    std::thread([start, secs, game, worker, present] {
        std::this_thread::sleep_for(std::chrono::milliseconds(int(start * 1000)));
        const unsigned long tid = game      ? dol_aurora_game_tid()
                                  : worker  ? aurora_render_worker_tid()
                                  : present ? dol_aurora_present_tid()
                                            : dol_aurora_render_tid();
        HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
        if (th == nullptr)
            return;
        HANDLE proc = GetCurrentProcess();
        static const bool sym_ok = [proc] {
            SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
            return SymInitialize(proc, nullptr, TRUE) != FALSE;
        }();
        timeBeginPeriod(1);
        std::vector<std::array<DWORD64, 24>> samples;
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(int(secs * 1000));
        while (std::chrono::steady_clock::now() < end) {
            std::array<DWORD64, 24> pcs{};
            if (SuspendThread(th) != (DWORD)-1) {
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_FULL;
                if (GetThreadContext(th, &ctx))
                    SampleStack(ctx, pcs.data(), 24);
                ResumeThread(th);
                samples.push_back(pcs);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        timeEndPeriod(1);
        CloseHandle(th);
        // Symbolize (function start address -> name), count self and inclusive.
        std::unordered_map<DWORD64, std::string> names;
        auto name_of = [&](DWORD64 pc, DWORD64& fn) -> const std::string& {
            alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
            auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
            sym->SizeOfStruct = sizeof(SYMBOL_INFO);
            sym->MaxNameLen = 255;
            DWORD64 disp = 0;
            fn = pc;
            std::string nm = "?";
            if (sym_ok && SymFromAddr(proc, pc, &disp, sym)) {
                fn = pc - disp;
                nm = sym->Name;
            }
            return names.emplace(fn, nm).first->second;
        };
        std::unordered_map<std::string, unsigned> self, incl, lines, under_self, under_child;
        // SH_PROF_UNDER=<part of a function name>: also what the samples inside that function spend
        // (their top frame) and its direct callees.
        const char* under_env = std::getenv("SH_PROF_UNDER");
        const std::string under = under_env != nullptr ? under_env : "";
        unsigned under_n = 0;
        for (const auto& s : samples) {
            if (s[0] != 0) {
                IMAGEHLP_LINE64 ln{};
                ln.SizeOfStruct = sizeof ln;
                DWORD ldisp = 0;
                if (sym_ok && SymGetLineFromAddr64(proc, s[0], &ldisp, &ln)) {
                    const char* f = std::strrchr(ln.FileName, '\\');
                    char key[300];
                    std::snprintf(key, sizeof key, "%s:%lu", f ? f + 1 : ln.FileName, ln.LineNumber);
                    ++lines[key];
                }
            }
            if (!under.empty()) {
                for (int i = 0; i < 24 && s[i] != 0; ++i) {
                    DWORD64 fn = 0;
                    if (name_of(s[i], fn).find(under) == std::string::npos)
                        continue;
                    ++under_n;
                    DWORD64 f0 = 0;
                    ++under_self[name_of(s[0], f0)];
                    ++under_child[i > 0 ? name_of(s[i - 1], f0) : std::string("(propio)")];
                    break;
                }
            }
            std::vector<std::string> seen;
            for (int i = 0; i < 24 && s[i] != 0; ++i) {
                DWORD64 fn = 0;
                const std::string nm = name_of(s[i], fn);
                if (i == 0)
                    ++self[nm];
                if (std::find(seen.begin(), seen.end(), nm) == seen.end()) {
                    seen.push_back(nm);
                    ++incl[nm];
                }
            }
        }
        FILE* out = std::fopen("prof.txt", "w");
        if (out == nullptr)
            return;
        auto dump = [&](const char* title, const std::unordered_map<std::string, unsigned>& m) {
            std::vector<std::pair<unsigned, std::string>> v;
            for (const auto& [k, c] : m)
                v.emplace_back(c, k);
            std::sort(v.rbegin(), v.rend());
            std::fprintf(out, "== %s (%zu muestras, hilo %s)\n", title, samples.size(), game ? "juego" : "render");
            for (size_t i = 0; i < v.size() && i < 45; ++i)
                std::fprintf(out, "%6.2f%%  %s\n", 100.0 * v[i].first / samples.size(), v[i].second.c_str());
        };
        dump("propio", self);
        dump("inclusivo", incl);
        dump("lineas (propio)", lines);
        if (!under.empty()) {
            std::fprintf(out, "== bajo %s: %u muestras (%.2f%%)\n", under.c_str(), under_n,
                         samples.empty() ? 0.0 : 100.0 * under_n / samples.size());
            dump("bajo: propio", under_self);
            dump("bajo: hijos directos", under_child);
        }
        std::fclose(out);
    }).detach();
}
#endif

void StartHangWatchdog() {
    std::thread([] {
        using Clock = std::chrono::steady_clock;
        unsigned long long last = 0;
        auto since = Clock::now();
        bool reported = false;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            unsigned long long beat = 0;
            int phase = 0;
            dol_aurora_render_status(&beat, &phase);
            const auto now = Clock::now();
            const double secs = std::chrono::duration<double>(now - since).count();
            {
                static unsigned long long g_last = 0;
                static auto g_since = now;
                static bool g_told = false;
                const unsigned long long gb = g_game_beat.load(std::memory_order_relaxed);
                if (gb != g_last || gb == 0) {
                    g_last = gb;
                    g_since = now;
                    g_told = false;
                } else if (!g_told && std::chrono::duration<double>(now - g_since).count() >= 4.0) {
                    g_told = true;
                    Log("cuelgue: juego parado 4 s; juego en lr=%s r1=%08X", SymbolName(g_ctx.lr), g_ctx.r[1]);
#ifdef _WIN32
                    if (const unsigned long gt = g_game_tid.load(std::memory_order_relaxed))
                        LogThreadStack(gt, "juego");
#endif
                }
            }
            if (beat != last) {
                if (reported)
                    Log("cuelgue: render reanudado tras %.1f s", secs);
                last = beat;
                since = now;
                reported = false;
                continue;
            }
            if (beat == 0 || reported || secs < 4.0)
                continue;  // renderer not threaded yet, already told, or still short
            static const char* const kPhase[] = {"esperando", "interpolacion", "GX", "eventos de ventana"};
            Log("cuelgue: render parado %.1f s (fase %s); juego en lr=%s r1=%08X", secs,
                phase >= 0 && phase < 4 ? kPhase[phase] : "?", SymbolName(g_ctx.lr), g_ctx.r[1]);
#ifdef _WIN32
            if (const unsigned long tid = dol_aurora_render_tid()) {
                LogThreadStack(tid);
                // Every other thread too (who holds the lock the render thread waits on).
                HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
                if (snap != INVALID_HANDLE_VALUE) {
                    THREADENTRY32 te{};
                    te.dwSize = sizeof te;
                    const DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
                    int dumped = 0;
                    for (BOOL ok = Thread32First(snap, &te); ok && dumped < 200; ok = Thread32Next(snap, &te)) {
                        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self || te.th32ThreadID == tid)
                            continue;
                        char tag[24];
                        std::snprintf(tag, sizeof tag, "hilo %lu", te.th32ThreadID);
                        LogThreadStack(te.th32ThreadID, tag, true);
                        ++dumped;
                    }
                    CloseHandle(snap);
                }
            }
#endif
            reported = true;
        }
    }).detach();
}

// Guest call chain at a crash: PPC EABI back chain from r1 (frame +0 = caller's frame, caller's
// frame +4 = saved LR). Only meaningful for the main guest thread (g_ctx).
void LogGuestStack() {
    uint32_t sp = g_ctx.r[1];
    for (int i = 0; i < 16; ++i) {
        if (sp < 0x80000000u || sp >= 0x81800000u || (sp & 3u) != 0u)
            break;
        const uint32_t next = Read32(sp);
        if (next <= sp || next >= 0x81800000u)
            break;
        Log("  guest #%d %s", i, SymbolName(Read32(next + 4u)));
        sp = next;
    }
}

#ifndef _WIN32
// SIGSEGV & co.: log where (host and guest address) and the stack, then let the default action run.
void CrashSignal(int sig, siginfo_t* info, void*) {
    const uint64_t addr = (uint64_t)(uintptr_t)info->si_addr;
    Log("CRASH: senal %d, acceso %llX (guest %08llX); lr=%s r1=%08X", sig, (unsigned long long)addr,
        (unsigned long long)(addr - (uint64_t)(uintptr_t)g_base), SymbolName(g_ctx.lr), g_ctx.r[1]);
    LogStack();
    LogGuestStack();
    if (g_log)
        std::fflush(g_log);
    signal(sig, SIG_DFL);
    raise(sig);
}

void InstallCrashHandlers() {
    struct sigaction sa {};
    sa.sa_sigaction = CrashSignal;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE})
        sigaction(sig, &sa, nullptr);
}
#else
LONG WINAPI CrashFilter(EXCEPTION_POINTERS* info) {
    const auto* rec = info->ExceptionRecord;
    uint64_t guest = 0;
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2)
        guest = rec->ExceptionInformation[1] - (uint64_t)g_base;
    Log("CRASH: exe+0x%llX", (unsigned long long)((uint8_t*)rec->ExceptionAddress - (uint8_t*)GetModuleHandleW(nullptr)));
    Log("CRASH: code %08lX at %p, access %llX (guest %08llX); lr=%s r1=%08X", rec->ExceptionCode,
        rec->ExceptionAddress, (unsigned long long)(rec->NumberParameters >= 2 ? rec->ExceptionInformation[1] : 0),
        (unsigned long long)guest, SymbolName(g_ctx.lr), g_ctx.r[1]);
    LogGuestStack();
    if (g_log)
        std::fflush(g_log);
    return EXCEPTION_CONTINUE_SEARCH;
}

void InstallCrashHandlers() {
    SetUnhandledExceptionFilter(CrashFilter);
    AddVectoredExceptionHandler(1, [](EXCEPTION_POINTERS* info) -> LONG {
        if (info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
            CrashFilter(info);
        return EXCEPTION_CONTINUE_SEARCH;
    });
}
#endif

}  // namespace

void Log(const char* fmt, ...) {
    char buf[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log) {
        std::fprintf(g_log, "%s\n", buf);
        std::fflush(g_log);
    }
    std::fprintf(stderr, "%s\n", buf);
    plat::DebugOut(buf);
}

void Fatal(const char* fmt, ...) {
    char buf[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    Log("FATAL: %s", buf);
    plat::ErrorBox("Sonic Heroes", buf);
    plat::ExitNow(1);
}

}  // namespace sh

using namespace sh;

static int RunGame();

// Aurora's static main library expects this symbol; the Windows entry point below is used.
static int RunGameImpl();
static std::filesystem::path g_start_dir;  // working folder at launch (relative --disc paths)
extern "C" void (*gx_aurora_log_sink)(const char* line);  // aurora_backend.cpp

static int RunGame() {
    {
        std::error_code ec;
        g_start_dir = std::filesystem::current_path(ec);
    }
    gx_aurora_log_sink = [](const char* line) { sh::Log("%s", line); };  // controller lines in the log
    // RecompLauncher: files opened by a relative name (renderer_errors.log and the opt-in debug logs)
    // land in the game's folder, never in usr/bin, whatever folder the launcher starts in.
    if (const std::filesystem::path d = plat::LauncherGameDir(); !d.empty()) {
        std::error_code ec;
        std::filesystem::current_path(d, ec);
    }
    try {
        return RunGameImpl();
    } catch (const std::exception& e) {
        Fatal("unhandled exception: %s", e.what());
    }
}

extern "C" int aurora_main(int argc, char** argv) {
    plat::SetArgs(argc, argv);
    return RunGame();
}

// clear_cache_on_exit: the caches are still open while the game exits, so a hidden helper deletes
// them a moment after this process is gone.
void sh::ClearCachesOnExit() {
    static bool done = false;
    if (done || !g_settings.clear_cache_on_exit)
        return;
    done = true;
#ifndef _WIN32
    // POSIX: open files can be unlinked; the space is freed when this process closes them.
    const std::filesystem::path dir = plat::UserDataDir();
    std::error_code ec;
    for (const char* base : {"pipeline_cache.db", "dawn_cache.db"})
        for (const char* ext : {"", "-wal", "-shm"})
            std::filesystem::remove(dir / (std::string(base) + ext), ec);
#else
    const std::filesystem::path cache = plat::UserDataDir();  // RecompLauncher: {data}/cache/shaders
    if (cache.empty())
        return;
    const std::wstring dir = cache.wstring() + L"\\";
    std::wstring cmd = L"cmd.exe /c ping -n 3 127.0.0.1 >nul & del /f /q \"" + dir + L"pipeline_cache.db*\" \"" +
                       dir + L"dawn_cache.db*\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr,
                       nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
#endif
}

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) { return RunGame(); }
#endif

extern "C" void sh_gpu_process_events();

#ifndef _WIN32
// Linux window identity: app id "sonicheroes" as the .desktop file's StartupWMClass (X11 WM_CLASS,
// Wayland xdg app_id) and the recomp's logo (icon.png in SonicHeroes.pak, the 256 px PNG of
// runtime/res/icon.ico) as the window icon. Windows takes its icon from app.rc.
static void LinuxWindowIdentity(AuroraBackendConfig& cfg) {
    SDL_SetHint(SDL_HINT_APP_ID, "sonicheroes");
    SDL_SetAppMetadata("Sonic Heroes", nullptr, "sonicheroes");
    static std::vector<uint8_t> icon;
    static uint32_t w = 0, h = 0;
    if (icon.empty() && !PakLoad("icon.png", icon, w, h)) {
        icon.clear();
        Log("icono: icon.png no esta en SonicHeroes.pak (ventana sin icono)");
    }
    if (!icon.empty() && icon.size() == size_t(w) * h * 4) {
        cfg.icon_rgba8 = icon.data();
        cfg.icon_width = w;
        cfg.icon_height = h;
    }
}
#endif

// --precompile (started hidden by the launcher after installing): opens the renderer only, lets
// the pipeline thread compile the bundled seed list (initial_pipeline_cache.db) into the GPU
// shader cache, prints "done total" progress lines on stdout and exits. The first real launch
// then loads the compiled shaders instead of building them while the menus wait.
// RecompLauncher: pad mappings and the shader caches go in the game's folder too (cache/shaders),
// with everything else the game writes (plat::ExeDir). Otherwise aurora's own places.
static void LauncherPaths(AuroraBackendConfig& cfg) {
    static std::string user, cache;
    const std::filesystem::path data = plat::LauncherGameDir();
    if (data.empty())
        return;
    auto utf8 = [](const std::filesystem::path& p) {
        const auto s = p.u8string();
        return std::string(s.begin(), s.end());
    };
    std::error_code ec;
    std::filesystem::create_directories(plat::UserDataDir(), ec);
    user = utf8(data);
    cache = utf8(plat::UserDataDir());
    cfg.user_path = user.c_str();
    cfg.cache_path = cache.c_str();
}

static int RunPrecompile() {
    SettingsLoad(ExeDir() / "SonicHeroes.ini");
    AuroraBackendConfig cfg{};
    cfg.app_name = "Sonic Heroes";
    cfg.window_width = 640;
    cfg.window_height = 360;
    cfg.vsync = false;
    cfg.start_fullscreen = false;
    cfg.msaa = g_settings.msaa;  // same MSAA variants the game will ask for
    LauncherPaths(cfg);
#ifndef _WIN32
    static const std::string res_dir = plat::ResourceDir().string();  // the seed list (AppImage: inside)
    cfg.resources_path = res_dir.c_str();
#endif
#ifndef _WIN32
    LinuxWindowIdentity(cfg);
#endif
    char arg0[] = "SonicHeroes";
    char* argv[] = {arg0, nullptr};
    if (!dol_aurora_initialize(1, argv, &cfg)) {
        Log("precompile: no se pudo abrir el renderer");
        return 1;
    }
#ifdef _WIN32
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
#endif
    const auto t0 = std::chrono::steady_clock::now();
    uint32_t peak = 0, last_done = UINT32_MAX;
    for (;;) {
        sh_gpu_process_events();
        const uint32_t queued = PipelinesQueued();
        peak = (std::max)(peak, queued);
        const uint32_t done = peak - queued;
        if (done != last_done) {
            char line[48];
            const int n = std::snprintf(line, sizeof line, "%u %u\n", done, peak);
#ifdef _WIN32
            if (out != nullptr && out != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                WriteFile(out, line, (DWORD)n, &written, nullptr);
            }
#else
            if (write(STDOUT_FILENO, line, (size_t)n) < 0) {
            }
#endif
            last_done = done;
        }
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (queued == 0 || secs > 300.0)
            break;
        plat::SleepMs(15);
    }
    Log("precompile: %u pipelines en %.1f s", peak,
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    dol_aurora_shutdown();
#ifndef _WIN32
    // Static wgpu objects (a sampler) released by the exit handlers drop the last Dawn GL device
    // after Mesa has torn down EGL: SIGSEGV (status 139). Everything is saved: skip them.
    std::fflush(nullptr);
    std::_Exit(0);
#endif
    return 0;
}

static int RunGameImpl() {
    const auto exe_dir = ExeDir();
    const std::vector<std::string>& args = plat::Args();
    if (std::find(args.begin() + (args.empty() ? 0 : 1), args.end(), "--precompile") != args.end()) {
        g_log = plat::Fopen(exe_dir / "precompile.log", "w");
        return RunPrecompile();
    }
    g_log = plat::Fopen(exe_dir / "SonicHeroes.log", "w");
    InstallCrashHandlers();
    std::signal(SIGABRT, OnAbort);
    std::set_terminate(OnTerminate);
    StartHangWatchdog();
#ifdef _WIN32
    StartSampler();
#endif
#ifdef SH_PGO_GEN
    // Instrumented build (SH_PGO_GEN): SH_PGO_DUMP=secs writes the profile then (LLVM_PROFILE_FILE);
    // test runs end by being killed, before the runtime would write it at exit.
    if (const char* e = std::getenv("SH_PGO_DUMP")) {
        const double secs = std::atof(e);
        std::thread([secs] {
            std::this_thread::sleep_for(std::chrono::milliseconds(int(secs * 1000)));
            __llvm_profile_write_file();
        }).detach();
    }
#endif

    std::filesystem::path game = exe_dir / "game";
    bool show_launcher = false;  // --launcher: preview the launcher art
    bool update_preview = false;  // --update-preview: the update window alone
    // --disc <image>: the player's disc image. Not installed yet: the setup window opens with it
    // and exports it at once, then the game starts. Installed: ignored (game/ is already there).
    std::filesystem::path disc;
    for (size_t i = 1; i < args.size(); i++) {
        const std::string& a = args[i];
        if (a == "--launcher" || a == "--LAUNCHER")
            show_launcher = true;
        else if (a == "--disc" && i + 1 < args.size()) {
            disc = plat::PathFromUtf8(args[++i]);  // RecompLauncher Easy Setup: {input:game}
            if (disc.is_relative() && !g_start_dir.empty())
                disc = g_start_dir / disc;
        } else if (a.size() >= 2 && a[0] == '-' && a[1] == '-') {
            // other --flags take a value
            if (i + 1 < args.size() && !args[i + 1].empty() && args[i + 1][0] != '-')
                i++;
        } else
            game = plat::PathFromUtf8(a);
    }
    SettingsLoad(exe_dir / "SonicHeroes.ini");
    if (update_preview) {
        UpdatePreview();
        return 0;
    }
    if (UpdateCheck(exe_dir))  // updating: this process closes, the update starts the new one
        return 0;
    if (show_launcher || !std::filesystem::exists(game / "sys" / "main.dol")) {
        if (!RunInstaller(game, show_launcher ? std::filesystem::path() : disc) &&
            !std::filesystem::exists(game / "sys" / "main.dol"))
            return 0;
    }

    std::vector<uint8_t> dol;
    if (!ReadFileBytes(game / "sys" / "main.dol", &dol))
        Fatal("Can't read main.dol");
    if (dol.size() != PPC_CONFIG_DOL_SIZE || Fnv1a(dol) != PPC_CONFIG_DOL_HASH)
        Fatal("game/sys/main.dol doesn't match the executable this build was recompiled from.");

    if (!MemoryInit())
        Fatal("Can't reserve guest memory");
    MachineInit();
    FuncTableInit();
    CoopInit();
    ThreadsInit();
    if (!LoadDol(dol))
        Fatal("main.dol is malformed");
    if (!DvdPrepare(game, exe_dir / "mods", g_settings.mods))
        Fatal("Can't read game/sys/fst.bin");
    if (!SetupBoot(game))
        Fatal("game/sys is incomplete");
    if (!DvdInit(game))
        Fatal("Can't map the disc file system");

    // clear_cache_on_exit (ini): the shader / pipeline caches in %APPDATA%\Sonic Heroes are deleted
    // when the game closes, and at start too (in case it was killed), so every run is a first run.
    if (g_settings.clear_cache_on_exit) {
        if (const std::filesystem::path dir = plat::UserDataDir(); !dir.empty()) {
            std::error_code ec;
            for (const char* base : {"pipeline_cache.db", "dawn_cache.db"})
                for (const char* ext : {"", "-wal", "-shm"})
                    std::filesystem::remove(dir / (std::string(base) + ext), ec);
        }
        std::atexit(ClearCachesOnExit);
        Log("caches: se borran al cerrar (clear_cache_on_exit)");
    }
    AuroraBackendConfig cfg{};
    cfg.app_name = "Sonic Heroes";
    cfg.window_width = g_settings.window_width;
    cfg.window_height = g_settings.window_height;
    // The game paces itself on the emulated 60 Hz retrace. A blocking host vsync inside the frame
    // halves the frame rate, so the swap chain uses a non-blocking tear-free mode (mailbox)
    // unless the user forces classic vsync.
    cfg.vsync = g_settings.vsync;
    cfg.start_fullscreen = g_settings.fullscreen;
    // Play pressed in RecompLauncher's Big Picture mode (a controller, the couch): full screen for
    // this run; the ini keeps the player's own choice.
    if (const char* mode = std::getenv("RECOMPLAUNCHER_MODE"); mode != nullptr && std::strcmp(mode, "bigpicture") == 0)
        cfg.start_fullscreen = true;
    cfg.msaa = g_settings.msaa;
    cfg.backend = g_settings.renderer;
    LauncherPaths(cfg);
#ifndef _WIN32
    static const std::string res_dir = plat::ResourceDir().string();  // AppImage: inside the image
    cfg.resources_path = res_dir.c_str();
#endif
    cfg.force_untextured = plat::HasEnv("SH_UNTEXTURED");
    cfg.graphics_logging = plat::HasEnv("SH_GFX_LOG");
#ifndef _WIN32
    LinuxWindowIdentity(cfg);
    EnsureLinuxShortcuts();
#endif
    char arg0[] = "SonicHeroes";
    char* argv[] = {arg0, nullptr};
    if (!dol_aurora_initialize(1, argv, &cfg))
        Fatal("Can't initialize the renderer (WebGPU)");
    {
        static const char* const kNames[] = {"auto", "d3d11", "d3d12", "metal", "vulkan", "opengl", "opengles", "webgpu", "null"};
        const int b = aurora_get_backend();
        Log("renderer: %s (pedido %s)", b >= 0 && b < 9 ? kNames[b] : "?", kNames[g_settings.renderer & 7]);
        Log("gpu: %s", aurora_get_gpu_info());  // for bug reports (issue #4: driver-specific artifacts)
    }
    ModsMenuInit(exe_dir / "mods");
    if (g_settings.mods) {
        ModsLoadTextures(exe_dir / "mods");
        ModsLoadCheats(exe_dir / "mods", dol);
    }
    SettingsApplyRenderer();  // after the mods: the PC Settings art picks its HD title by them
    dol_platform_set_guest_address_resolver(ResolveGuest, nullptr);
    dol_platform_pad_init();

    // SH_CARD=<file>: another memory card image (tests: an empty card shows the format dialogs).
    const char* card = std::getenv("SH_CARD");
    const bool custom_card = card != nullptr && *card;
    const std::filesystem::path card_path = custom_card ? std::filesystem::path(card) : ExeDir() / "saves" / "MemoryCardA.raw";
    // Saves from Dolphin: import/ always; Dolphin's own folders only for the default card (SH_DOLPHIN_DIR: tests).
    ImportDolphinSaves(card_path, !custom_card);
    SetMemoryCardPath(card_path);
    DevicesInit();
    Log("booting %08X", PPC_CONFIG_ENTRY);
    // Threaded GX (default): the game runs on its own thread and only queues GX FIFO bytes;
    // this thread (window/WebGPU owner) parses, renders and presents in parallel.
    // SH_GX_SINGLE_THREAD=1 keeps the old single-thread path.
    if (!plat::HasEnv("SH_GX_SINGLE_THREAD")) {
        dol_aurora_set_retrace_source([] { return LastRetraceSteadyNs(); });
        dol_aurora_set_present_callback([] {
            PerfPresent();
            const auto t = std::chrono::steady_clock::now();
            SettingsUpdateFrame();
            PerfMenuMs(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
        });
        plat::SetThreadName("render");
        StartProfiler("render");  // this thread renders from here on
        dol_aurora_run_threaded(
            [](void*) -> int {
                ThreadsInit();  // this thread becomes the guest's fiber host
                plat::SetThreadName("game");
                StartProfiler();
                try {
                    CallGuest(g_ctx, PPC_CONFIG_ENTRY);
                } catch (const std::exception& e) {
                    Fatal("unhandled exception: %s", e.what());
                }
                return 0;
            },
            nullptr, 16u << 20);
    } else {
        StartProfiler();
        CallGuest(g_ctx, PPC_CONFIG_ENTRY);
    }
    Log("entry point returned");
    dol_aurora_shutdown();
    return 0;
}
