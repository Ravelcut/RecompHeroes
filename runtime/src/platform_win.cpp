// Windows side of the platform layer. See platform.h.
#include "platform.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdlib>
#include <iterator>

namespace sh::plat {

void* Reserve(size_t size) { return VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS); }
bool Commit(void* p, size_t size) { return VirtualAlloc(p, size, MEM_COMMIT, PAGE_READWRITE) != nullptr; }

void* FiberFromThread() { return ConvertThreadToFiber(nullptr); }
void* FiberCreate(size_t stack_size, void (*entry)(void*), void* param) {
    return CreateFiberEx(64 * 1024, stack_size, FIBER_FLAG_FLOAT_SWITCH, (LPFIBER_START_ROUTINE)entry, param);
}
void FiberSwitch(void* fiber) { SwitchToFiber(fiber); }
void FiberDelete(void* fiber) { DeleteFiber(fiber); }

uint64_t Ticks() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (uint64_t)t.QuadPart;
}
uint64_t TickFreq() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return (uint64_t)f.QuadPart;
}

static HANDLE IdleEvent() {
    static HANDLE e = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return e;
}
// Game thread only. Arming a high-resolution timer is a costly syscall (NtSetTimerEx ~6 % of the game
// thread's samples in levels, most of its idle overhead): when a fence wake (IdleWake) ended the last
// wait, the timer is still pending, and if it fires no later than the new deadline it is reused. An
// earlier wake is harmless (the callers re-check and wait again); never a later one.
// SH_IDLE_REARM=1: arm the timer on every wait as before.
void IdleWait(uint64_t ns) {
    static HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                 TIMER_ALL_ACCESS);
    static const bool rearm = std::getenv("SH_IDLE_REARM") != nullptr;
    static const uint64_t freq = TickFreq();
    static uint64_t armed_until = 0;  // QPC tick the pending timer fires at (0 = none pending)
    if (!timer)
        return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const uint64_t t = (uint64_t)now.QuadPart;
    const uint64_t want = t + (uint64_t)((double)ns * (double)freq * 1e-9);
    if (rearm || armed_until <= t || armed_until > want) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)(ns / 100);
        if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            armed_until = 0;
            return;
        }
        armed_until = want;
    }
    const HANDLE handles[2] = {timer, IdleEvent()};
    if (WaitForMultipleObjects(2, handles, FALSE, 5) != WAIT_OBJECT_0 + 1)
        armed_until = 0;  // the timer fired (auto-reset) or the wait failed
}
void IdleWake() { SetEvent(IdleEvent()); }

namespace {
struct ThreadStart {
    std::string name;
    void (*fn)(void*);
    void* arg;
};
}  // namespace

void StartThread(const char* name, void (*fn)(void*), void* arg) {
    auto* s = new ThreadStart{name ? name : "", fn, arg};
    HANDLE h = CreateThread(
        nullptr, 0,
        [](LPVOID p) -> DWORD {
            auto* s = static_cast<ThreadStart*>(p);
            if (!s->name.empty())
                SetThreadName(s->name.c_str());
            s->fn(s->arg);
            delete s;
            return 0;
        },
        s, 0, nullptr);
    if (h)
        CloseHandle(h);
}

void SetThreadName(const char* name) {
    wchar_t w[64];
    const int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, w, (int)std::size(w));
    if (n > 0)
        SetThreadDescription(GetCurrentThread(), w);
}
void LowerThreadPriority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }
void SleepMs(unsigned ms) { Sleep(ms); }
void TimerResolution1ms() {
    timeBeginPeriod(1);
    // Windows 11 throttles a minimized or fully occluded window's process (EcoQoS: slower cores,
    // and timeBeginPeriod ignored, so 1 ms sleeps become 15.6 ms). Minimized, the game thread's
    // frame went from 4 to 12 ms and presents lost the display rhythm (#86). Opt out of both.
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = 0x1u /*EXECUTION_SPEED*/ | 0x4u /*IGNORE_TIMER_RESOLUTION*/;
    state.StateMask = 0;  // controlled bits off: no throttling, timer resolution honoured
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state);
}
unsigned long ThreadId() { return GetCurrentThreadId(); }

// Started by RecompLauncher: RECOMPLAUNCHER set, or a launcher install (see LauncherGameDir).
bool FromRecompLauncher() {
    const wchar_t* v = _wgetenv(L"RECOMPLAUNCHER");
    return (v != nullptr && *v != L'\0' && std::wcscmp(v, L"0") != 0) || !LauncherGameDir().empty();
}
std::filesystem::path LauncherGameDir() {
    static const std::filesystem::path dir = [] {
        std::error_code ec;
        const std::filesystem::path exe = ResourceDir();
        const wchar_t* d = _wgetenv(L"RECOMPLAUNCHER_DATA");
        if (d == nullptr || *d == L'\0')  // the exe started by hand inside a launcher install: same files
            return std::filesystem::is_directory(exe / L"recompdata", ec) ? exe : std::filesystem::path();
        std::filesystem::path p = std::filesystem::absolute(d, ec);  // a relative value: from the start folder
        if (ec)
            p = d;
        if (p.filename().empty())  // trailing separator
            p = p.parent_path();
        // {data} = {install}/recompdata: the game's folder when our exe is in it (the usual case).
        const std::filesystem::path install = p.parent_path();
        const auto rel = std::filesystem::weakly_canonical(exe, ec).lexically_relative(
            std::filesystem::weakly_canonical(install, ec));
        if (!install.empty() && !rel.empty() && *rel.begin() != L"..")
            return install;
        std::filesystem::create_directories(p, ec);  // any other layout: everything in {data}
        return p;
    }();
    return dir;
}
std::filesystem::path ResourceDir() {
    wchar_t buf[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
    return std::filesystem::path(buf).parent_path();
}
std::filesystem::path ExeDir() {
    if (auto d = LauncherGameDir(); !d.empty())
        return d;
    return ResourceDir();
}
std::filesystem::path UserDataDir() {
    if (auto d = LauncherGameDir(); !d.empty())
        return d / "cache" / "shaders";  // custom_assets' CacheDir is cache/generated beside it
    const wchar_t* appdata = _wgetenv(L"APPDATA");
    if (appdata == nullptr)
        return {};
    return std::filesystem::path(appdata) / L"Sonic Heroes";
}
FILE* Fopen(const std::filesystem::path& p, const char* mode) {
    wchar_t wmode[8];
    size_t i = 0;
    for (; mode[i] && i + 1 < std::size(wmode); i++)
        wmode[i] = (wchar_t)mode[i];
    wmode[i] = 0;
    return _wfopen(p.c_str(), wmode);
}
bool HasEnv(const char* name) { return GetEnvironmentVariableA(name, nullptr, 0) != 0; }
std::filesystem::path PathFromUtf8(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}
std::filesystem::path FstName(const std::string& name) {
    const int n = MultiByteToWideChar(932, 0, name.data(), (int)name.size(), nullptr, 0);
    std::wstring w(n > 0 ? n : 0, L' ');
    if (n > 0)
        MultiByteToWideChar(932, 0, name.data(), (int)name.size(), w.data(), n);
    return std::filesystem::path(w);
}

const std::vector<std::string>& Args() {
    static const std::vector<std::string> args = [] {
        std::vector<std::string> out;
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 0; argv && i < argc; i++) {
            const int n = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
            std::string s(n > 1 ? n - 1 : 0, '\0');
            if (n > 1)
                WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, s.data(), n, nullptr, nullptr);
            out.push_back(std::move(s));
        }
        if (argv)
            LocalFree(argv);
        return out;
    }();
    return args;
}
void SetArgs(int, char**) {}

void ErrorBox(const char* title, const char* message) {
    MessageBoxA(nullptr, message, title, MB_ICONERROR | MB_OK);
}
void DebugOut(const char* line) {
    OutputDebugStringA(line);
    OutputDebugStringA("\n");
}
void ExitNow(int code) { ExitProcess((UINT)code); }

}  // namespace sh::plat
