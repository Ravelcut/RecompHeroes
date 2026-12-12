// POSIX (Linux) side of the platform layer. See platform.h.
#include "platform.h"

#include <SDL3/SDL_messagebox.h>

#include <iconv.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/mman.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

namespace sh::plat {

void* Reserve(size_t size) {
    void* p = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}
bool Commit(void* p, size_t size) { return mprotect(p, size, PROT_READ | PROT_WRITE) == 0; }

// ---- Fibers: ucontext on an mmap'd stack with a guard page below it.
namespace {
struct Fiber {
    ucontext_t ctx{};
    void* stack = nullptr;
    size_t stack_size = 0;
    void (*entry)(void*) = nullptr;
    void* param = nullptr;
};
thread_local Fiber* t_current = nullptr;
constexpr size_t kGuard = 64 * 1024;

void FiberTrampoline(unsigned lo, unsigned hi) {
    Fiber* f = reinterpret_cast<Fiber*>((uintptr_t)hi << 32 | lo);
    f->entry(f->param);
    std::abort();  // fiber entries never return
}
}  // namespace

void* FiberFromThread() {
    auto* f = new Fiber();
    t_current = f;
    return f;
}

void* FiberCreate(size_t stack_size, void (*entry)(void*), void* param) {
    auto* f = new Fiber();
    f->stack_size = stack_size + kGuard;
    f->stack = mmap(nullptr, f->stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                    -1, 0);
    if (f->stack == MAP_FAILED) {
        delete f;
        return nullptr;
    }
    mprotect(f->stack, kGuard, PROT_NONE);
    f->entry = entry;
    f->param = param;
    getcontext(&f->ctx);
    f->ctx.uc_stack.ss_sp = static_cast<char*>(f->stack) + kGuard;
    f->ctx.uc_stack.ss_size = stack_size;
    f->ctx.uc_link = nullptr;
    const uintptr_t v = reinterpret_cast<uintptr_t>(f);
    makecontext(&f->ctx, reinterpret_cast<void (*)()>(FiberTrampoline), 2, (unsigned)(v & 0xFFFFFFFFu),
                (unsigned)(v >> 32));
    return f;
}

void FiberSwitch(void* fiber) {
    Fiber* from = t_current;
    Fiber* to = static_cast<Fiber*>(fiber);
    t_current = to;
    swapcontext(&from->ctx, &to->ctx);
}

void FiberDelete(void* fiber) {
    Fiber* f = static_cast<Fiber*>(fiber);
    if (f->stack)
        munmap(f->stack, f->stack_size);
    delete f;
}

// ---- Clock and idle.
uint64_t Ticks() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
uint64_t TickFreq() { return 1000000000ull; }

namespace {
std::mutex g_idle_mutex;
std::condition_variable g_idle_cv;
bool g_idle_wake = false;
}  // namespace

void IdleWait(uint64_t ns) {
    std::unique_lock lk(g_idle_mutex);
    g_idle_cv.wait_for(lk, std::chrono::nanoseconds(ns), [] { return g_idle_wake; });
    g_idle_wake = false;
}
void IdleWake() {
    {
        std::lock_guard lk(g_idle_mutex);
        g_idle_wake = true;
    }
    g_idle_cv.notify_one();
}

// ---- Threads.
void StartThread(const char* name, void (*fn)(void*), void* arg) {
    std::string n = name ? name : "";
    std::thread([n, fn, arg] {
        if (!n.empty())
            SetThreadName(n.c_str());
        fn(arg);
    }).detach();
}
void SetThreadName(const char* name) {
    char buf[16];  // Linux limit: 15 chars + NUL
    std::strncpy(buf, name, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    pthread_setname_np(pthread_self(), buf);
}
void LowerThreadPriority() { setpriority(PRIO_PROCESS, id_t(gettid()), 5); }  // per thread on Linux
void SleepMs(unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
void TimerResolution1ms() {}
unsigned long ThreadId() { return (unsigned long)gettid(); }

// ---- Files and environment.
std::filesystem::path ResourceDir() {
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::current_path() : exe.parent_path();
}
// Started by RecompLauncher: RECOMPLAUNCHER set, or a launcher install (see LauncherGameDir).
bool FromRecompLauncher() {
    const char* v = std::getenv("RECOMPLAUNCHER");
    return (v != nullptr && *v != '\0' && std::strcmp(v, "0") != 0) || !LauncherGameDir().empty();
}
std::filesystem::path LauncherGameDir() {
    static const std::filesystem::path dir = [] {
        std::error_code ec;
        const std::filesystem::path exe = ResourceDir();
        const char* d = std::getenv("RECOMPLAUNCHER_DATA");
        if (d == nullptr || *d == '\0') {
            // Started by hand inside a launcher install (binary in {install}, or the unpacked AppImage's
            // {install}/usr/bin): same files.
            if (std::filesystem::is_directory(exe / "recompdata", ec))
                return exe;
            const std::filesystem::path up = exe.parent_path().parent_path();
            if (exe.filename() == "bin" && exe.parent_path().filename() == "usr" &&
                std::filesystem::is_directory(up / "recompdata", ec))
                return up;
            return std::filesystem::path();
        }
        std::filesystem::path p = std::filesystem::absolute(d, ec);  // a relative value: from the start folder
        if (ec)
            p = d;
        if (p.filename().empty())  // trailing separator
            p = p.parent_path();
        // {data} = {install}/recompdata: the game's folder when our binary is in it ({install}, or
        // {install}/usr/bin for the AppImage the launcher unpacks, whose usr/ every update replaces).
        const std::filesystem::path install = p.parent_path();
        const auto rel = std::filesystem::weakly_canonical(exe, ec).lexically_relative(
            std::filesystem::weakly_canonical(install, ec));
        if (!install.empty() && !rel.empty() && *rel.begin() != "..")
            return install;
        std::filesystem::create_directories(p, ec);  // any other layout: everything in {data}
        return p;
    }();
    return dir;
}
std::filesystem::path ExeDir() {
    if (auto d = LauncherGameDir(); !d.empty())
        return d;
    // AppImage: the runtime mounts the image read-only and sets APPIMAGE to the .AppImage file.
    if (const char* a = std::getenv("APPIMAGE"); a && *a) {
        const auto dir = std::filesystem::path(a).parent_path();
        if (!dir.empty())
            return dir;
    }
    return ResourceDir();
}
std::filesystem::path UserDataDir() {
    if (auto d = LauncherGameDir(); !d.empty())
        return d / "cache" / "shaders";  // custom_assets' CacheDir is cache/generated beside it
    // Same place SDL_GetPrefPath(nullptr, "Sonic Heroes") uses (aurora's caches).
    if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x)
        return std::filesystem::path(x) / "Sonic Heroes";
    if (const char* h = std::getenv("HOME"); h && *h)
        return std::filesystem::path(h) / ".local" / "share" / "Sonic Heroes";
    return {};
}
FILE* Fopen(const std::filesystem::path& p, const char* mode) { return std::fopen(p.c_str(), mode); }
bool HasEnv(const char* name) { return std::getenv(name) != nullptr; }
std::filesystem::path PathFromUtf8(const std::string& s) { return std::filesystem::path(s); }

std::filesystem::path FstName(const std::string& name) {
    bool ascii = true;
    for (unsigned char c : name)
        ascii &= c < 0x80;
    if (ascii)
        return std::filesystem::path(name);
    iconv_t cd = iconv_open("UTF-8", "CP932");
    if (cd == (iconv_t)-1)
        cd = iconv_open("UTF-8", "SHIFT_JIS");
    if (cd == (iconv_t)-1)
        return std::filesystem::path(name);
    std::string out(name.size() * 3 + 4, '\0');
    char* in = const_cast<char*>(name.data());
    size_t in_left = name.size();
    char* dst = out.data();
    size_t out_left = out.size();
    const size_t r = iconv(cd, &in, &in_left, &dst, &out_left);
    iconv_close(cd);
    if (r == (size_t)-1)
        return std::filesystem::path(name);
    out.resize(out.size() - out_left);
    return std::filesystem::path(out);
}

namespace {
std::vector<std::string> g_args;
}
const std::vector<std::string>& Args() { return g_args; }
void SetArgs(int argc, char** argv) {
    g_args.clear();
    for (int i = 0; i < argc; i++)
        g_args.emplace_back(argv[i] ? argv[i] : "");
}

// ---- Errors.
void ErrorBox(const char* title, const char* message) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, message, nullptr);
}
void DebugOut(const char*) {}
void ExitNow(int code) { _exit(code); }

}  // namespace sh::plat
