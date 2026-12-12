// Platform layer: the OS services the runtime core needs, so that memory.cpp, threads.cpp,
// machine.cpp and the file code build unchanged on Windows (platform_win.cpp) and Linux
// (platform_posix.cpp). Windows-only features (Win32 launcher, GDI+ drawing, profiler) keep
// their own #ifdef _WIN32 code.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace sh::plat {

// Guest address space: reserve (no access), then commit read/write ranges inside it.
void* Reserve(size_t size);
bool Commit(void* p, size_t size);

// Guest threads run as fibers on one host thread.
void* FiberFromThread();  // the calling thread becomes a fiber (once per host thread)
void* FiberCreate(size_t stack_size, void (*entry)(void*), void* param);
void FiberSwitch(void* fiber);
void FiberDelete(void* fiber);

// Monotonic clock.
uint64_t Ticks();
uint64_t TickFreq();

// Guest idle: sleep up to `ns` nanoseconds, or until IdleWake() from any thread.
void IdleWait(uint64_t ns);
void IdleWake();

// Host threads.
void StartThread(const char* name, void (*fn)(void*), void* arg);  // detached
void SetThreadName(const char* name);
void LowerThreadPriority();  // calling thread below normal (background preparation work)
void SleepMs(unsigned ms);
void TimerResolution1ms();  // finer Sleep granularity where the OS needs asking (Windows)
unsigned long ThreadId();

// Files and environment. Paths are std::filesystem; strings are UTF-8.
// ExeDir: where the game keeps its files (game/, saves/, mods/, custom/, the ini, logs): next to the
// executable, or next to the .AppImage file when run from an AppImage (its own folder is read-only).
// Started by RecompLauncher: the game's folder ({install}, the parent of RECOMPLAUNCHER_DATA =
// {install}/recompdata), laid out as a manual install; updates unpack over it and keep what the game
// wrote (an unpacked AppImage's program is in {install}/usr/bin, replaced by every update).
// ResourceDir: our read-only files shipped with the executable (SonicHeroes.pak, Launcher.pak,
// initial_pipeline_cache.db): the executable's folder (inside the AppImage when run from one).
std::filesystem::path ExeDir();
std::filesystem::path ResourceDir();
// Per-user cache dir: %APPDATA%\Sonic Heroes, ~/.local/share/Sonic Heroes; RecompLauncher: cache/shaders
// in the game's folder (nothing outside it).
std::filesystem::path UserDataDir();
// RecompLauncher (recomplauncher.com) started this process (RECOMPLAUNCHER=1): it installs and
// updates the game, so the game's own updater stays off. Nothing is written to the ini: started
// by hand later, the game checks for updates again.
bool FromRecompLauncher();
// RecompLauncher install: the game's folder ({install}); RECOMPLAUNCHER_DATA itself (made if missing)
// when the binary isn't inside its parent. Empty: not a launcher install. recompdata stays the launcher's.
std::filesystem::path LauncherGameDir();
FILE* Fopen(const std::filesystem::path& p, const char* mode);
bool HasEnv(const char* name);
std::filesystem::path PathFromUtf8(const std::string& s);
std::filesystem::path FstName(const std::string& shift_jis);  // disc (Shift-JIS) name -> file name
const std::vector<std::string>& Args();  // command line, UTF-8, argv[0] included
void SetArgs(int argc, char** argv);      // POSIX: from main()

// Errors.
void ErrorBox(const char* title, const char* message);
void DebugOut(const char* line);
[[noreturn]] void ExitNow(int code);

}  // namespace sh::plat
