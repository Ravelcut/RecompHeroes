// Sonic Heroes native runtime - shared internals.
#pragma once

#include "ppc_context.h"

#include <csetjmp>
#include <cstdarg>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace sh {

// ---- memory.cpp ----
constexpr uint32_t kMem1Size = 0x01800000u;
constexpr uint32_t kLockedCacheSize = 0x4000u;
extern uint8_t* g_base;  // 4 GB reservation; MEM1 lives at g_base + 0x80000000
bool MemoryInit();
// Host pointer for a guest virtual (0x8/0xC) or physical (< 0x01800000) address, or nullptr.
uint8_t* GuestPtr(uint32_t address, uint32_t size = 1);
inline uint32_t Read32(uint32_t ea) { return ppc_ld32(g_base, ea); }
inline uint16_t Read16(uint32_t ea) { return ppc_ld16(g_base, ea); }
inline void Write32(uint32_t ea, uint32_t v) { ppc_st32(g_base, ea, v); }
inline void Write16(uint32_t ea, uint16_t v) { ppc_st16(g_base, ea, v); }
std::string ReadCString(uint32_t ea, size_t max = 1024);
uint8_t* LockedCache();

// ---- machine.cpp ----
extern PPCContext g_ctx;
constexpr uint64_t kTimebaseHz = 40500000ull;
uint64_t TimebaseNow();
uint64_t HostTicksToTimebase(uint64_t host_ticks);
void MachineInit();
void RaiseIrq();  // something became pending: check at the next safe point
void WakeIdle();  // RaiseIrq from another host thread, also ending the guest idle wait now
void IdleForGpu();  // game thread waiting on the render thread (draw-sync token): sleep, not spin
// Deliver an exception (4 external, 8 decrementer) through the guest OS handler table.
void DeliverException(PPCContext& ctx, uint32_t exc, uint32_t resume_pc);
void FuncTableInit();
PPCFunc* LookupFunc(uint32_t address);
void CallGuest(PPCContext& ctx, uint32_t address);
const char* SymbolName(uint32_t address);

// ---- threads.cpp ----
void ThreadsInit();
void DebugWatchInit();                // SH_WATCH (debug): hardware write watch on a guest address
void DebugWatchFrame(bool options);
void OptionsHexInit();                // PC hexagon art for the game's Options screen
void PauseOptionsInit();              // pause menu Options line art (pause_options.cpp)
void hle_OSSaveContextImpl(PPCContext& ctx);
void hle_OSLoadContextImpl(PPCContext& ctx);
// Per-fiber interrupt delivery frames (setjmp based).
struct DeliveryFrame {
    jmp_buf jb;
    uint32_t guest_context;
    DeliveryFrame* prev;
};
[[noreturn]] void ReturnFromDelivery(DeliveryFrame* frame);
DeliveryFrame* CurrentDelivery();
void PushDelivery(DeliveryFrame* frame);
void PopDelivery(DeliveryFrame* frame);
void BindContextToCurrentFiber(uint32_t guest_context);

// ---- devices.cpp ----
void SetMemoryCardPath(const std::filesystem::path& path);  // before DevicesInit
void MemoryCardFlush();
void ApplyHudMode();
bool StageLoaded();    // machine.cpp: a level (stageNND REL) is linked
void ApplyFrameRate();  // settings.cpp: frame_rate (interpolation) inside levels only, 60 elsewhere
void ApplyRingLod();
// pad_led.cpp: controller light bar colour (pad_led), every frame.
void PadLedFrame();
// custom_team.cpp: HUD faces of the characters in a custom team (after the HUD loads, then per frame).
void CustomTeamHudLoaded();
void CustomTeamFrame();
// custom_team.cpp: debugHeroes' Speed / Fly / Power pick (ids, -1 = the team's own); wins over the
// Otros > Custom Team setting while any is set.
void CustomTeamOverride(const int kinds[3]);
// custom_team.cpp: debugHeroes' Super team (L1): Sonic / Tails / Knuckles built as on stage 24.
extern bool g_dbg_super;
void SkipIntroFrame();  // skip_intro.cpp: boot to the main menu (option / SH_SKIP_INTRO), every frame
uint16_t SkipIntroButtons();  // skip_intro.cpp: pad-1 buttons it presses (devices.cpp)
void PadLedNoteStory(uint32_t task);  // story select task (ADV_STORY) ran this frame  // machine.cpp: ring low-poly distance of the linked stage REL (nitpick_ring_lod)
bool MovieLoaded();
void ButtonIconsUpdate();  // button_icons.cpp: apply style (and auto-detect)  // HUD-at-edges only while a level (stage REL) is loaded  // write pending card changes now (exit)
void DevicesInit();
void DevicesUpdate(uint64_t now_tb);  // fire due timed events
bool ExternalInterruptPending();
uint64_t NextDeviceDeadline();  // timebase ticks, UINT64_MAX if none
long long LastRetraceSteadyNs();  // devices.cpp: present pacing
void RequestEarlyRetrace();     // next VI retrace fires now (frames the game did not draw)
void NoteFrameDrawn();          // GXCopyDisp: this game frame produced a picture
void SignalPeFinish();
void SignalPeToken(uint16_t token);
void GpuFenceDone(bool is_token, uint16_t token);  // any thread: GX consumed up to the fence
void PollPeAsync();                                     // game thread: raise due PE interrupts
void VideoRetraceTick();
void GxTagPlayer(bool on);  // following draws are playable-character ones (model shine)

// ---- dvd.cpp ----
// Before SetupBoot: reads the FST and patches in disc file mods from mods_dir (if mods).
bool DvdPrepare(const std::filesystem::path& game_dir, const std::filesystem::path& mods_dir, bool mods);
const std::vector<uint8_t>& DvdFst();
bool DvdInit(const std::filesystem::path& game_dir);
extern std::filesystem::path g_game_dir;  // the exported disc (game\)
bool DvdRead(uint64_t disc_offset, void* out, uint32_t length);

// ---- dsp.cpp ----
void DspInit();
constexpr uint32_t kAramHostBase = 0x01000000u;  // host-only ARAM above the real 16 MB
uint8_t* AramPtr(uint32_t addr, uint32_t len);
uint16_t DspRead16(uint32_t offset);
void DspWrite16(uint32_t offset, uint16_t value);
void DspUpdate(uint64_t now_tb);
uint64_t DspNextDeadline();
bool DspInterruptPending();

// ---- profiler.cpp ----
void StartProfiler(const char* tag = "game");  // SH_PROFILE=start:duration; SH_PROFILE_THREAD=game|render

// ---- installer.cpp ----
bool RunInstaller(const std::filesystem::path& game_dir);  // false: user cancelled
#ifndef _WIN32
void EnsureLinuxShortcuts();  // menu entry + icon with the logo (installer_posix.cpp, #85 Linux)
#endif

// ---- settings.cpp ----
enum class Aspect { Standard4x3, Wide16x9, Auto };
struct Settings {
    Aspect aspect = Aspect::Standard4x3;
    float internal_scale = 0.f;  // 0 = native window pixels, < 0 = fraction of native, else multiple of 640x480
    unsigned window_width = 0, window_height = 0;
    bool fullscreen = false;
    bool vsync = false;
    bool hud_wide = false;
    int music_volume = 100;    // per-category volumes 0..100 (times the master volume)
    int sfx_volume = 100;
    int voice_volume = 100;
    int volume = 100;          // master volume 0..100     // 16:9: anchor HUD elements to the window edges
    bool pillarbox_2d = true;  // 16:9: videos and full-screen stills as 4:3
    bool menus_4x3 = true;     // 16:9: menus (no level loaded) as 4:3 with side bars
    std::string directinput = "auto";  // Windows pads via DirectInput: auto / on / off (#85)
    bool clear_cache_on_exit = false;  // delete the shader caches on exit (and at start): fresh runs
    bool use_custom_folder = false;  // release exe reads custom/ art over the pak (developer's PC only; ini only)
    bool update_check = true;  // look for a newer release on GitHub at startup (updater.cpp)
    bool hd_font = false;      // game texts redrawn in HD with Nunito (SonicHeroes.pak)
    int subtitle_bg = 0;       // band behind the subtitles: 0 none (the game), 1 translucent, 2 black
    int subtitle_size = 100;   // subtitle size, percent (50..100, 100 = the game)
    bool model_shine = true;   // environment-map shine on the playable characters
    // Nitpicks: quirks of the original game, smoothed only on request (default off = original).
    bool nitpick_team_select = false;  // team select characters complete from their first frame
    bool nitpick_ring_lod = false;     // rings keep the full model far away (no OBJ_RINGL low poly)
    bool skip_intro = false;           // boot past logos / PRESS START / file select to the main menu
    bool show_fps = true;      // FPS counter, top-left
    int frame_rate = 60;       // presents per second: 60 original, more = frame interpolation
    bool pad_led = true;       // controller light bar: team leader's colour in stages, team in story select
    // Custom team (Otros): speed / fly / power character in stages (0 so .. 11 be), -1 = the team's own.
    int custom_team[3] = {-1, -1, -1};
    int hud_filter = 1;         // HUD/menu art: 0 original, 1 bilinear, 2 scale2x 4x upscale
    bool texture_smooth = true;  // bilinear/trilinear instead of the game's point sampling
    unsigned anisotropy = 8;
    unsigned msaa = 1;
    int renderer = 0;  // AuroraBackend: 0 auto, 2 D3D12, 1 D3D11 (experimental), 4 Vulkan (experimental)
    int language = 0;  // game language (IPL SRAM): 0 en, 1 de, 2 fr, 3 es, 4 it
    int button_style = 0;  // button icons: 0 auto (by controller), 1 GameCube, 2 Xbox, 3 PlayStation
    bool mods = true;      // load mods/ (texture packs, disc file replacements)
    std::string mods_disabled;  // mod folders turned off in the options menu, '|'-separated
};
extern Settings g_settings;
void SettingsLoad(const std::filesystem::path& path);
void SettingsApplyRenderer();  // after the renderer exists (also re-applies live changes)
void SettingsSave();
// SonicHeroes.exe at startup: a newer release on GitHub? Asks; on yes downloads it, starts the
// update (applied once this process has closed) and returns true: the caller exits (updater.cpp).
bool UpdateCheck(const std::filesystem::path& exe_dir);
void UpdatePreview();  // debugUpdate.exe: the modal only, for a made-up newer version
// Windows update window (update_window.cpp): version shown, its release page (link), apply runs on a
// worker thread after Yes (0 ok, 1 download, 2 damaged, 3 apply). 0 updated, 1 no, 2 never ask.
// preview: the language choice is not saved.
using UpdateApply = std::function<int()>;
int UpdateWindow(const std::string& version, const std::string& page_url, UpdateApply apply, bool preview);
// Keeps the game language on the launcher / ini one (options_hex.cpp); called every frame.
void SyncGameLanguage();
// Debug test tools (debug_tools.cpp, only with -DSH_DEBUG_TOOLS=ON); called every frame.
void DebugToolsFrame(PPCContext& ctx);
void NoteGameBeat();
// MODESWITCH::SetModeSwitch wrap: the movie player turns a mode change into the next video (#95).
void DebugModeSwitch(PPCContext& ctx);
// debugHeroes F10 (or SH_DBG_HIDE_UI=1): the game's 2D (HUD, stage title card) and the FPS counter hidden.
extern bool g_dbg_hide_ui;
// debugHeroes.exe start: --team N --stage N on the command line, else the picker window.
// Returns false when the player closed it (do not start the game).
bool DebugToolsStart();           // write current settings back to SonicHeroes.ini
void SettingsUpdateFrame();    // once per presented frame
void PerfGameFrame();          // perf.log: game thread frame (GXCopyDisp)
void PerfPresent();            // perf.log: presented frame (render thread)
void PerfMenuMs(double ms);
uint32_t PipelinesQueued();  // pipelines waiting to compile (aurora stats)
bool PerfStallCheck();
void PerfText(const char* text);
double PerfSeconds();  // perf.log clock (seconds since start)
double GuestIdleSeconds();
void DvdPerfTake(uint32_t* reads, double* ms);
uint32_t DvdReadsTotal();  // disc reads since the last call  // game thread time spent in the guest OS idle loop (all threads asleep)
void PerfRel(const char* what, const char* name);

// ---- mods (mods.cpp) ----
// Mod folders that load: not starting with '_' or '.', not turned off in the ini; name order.
std::vector<std::filesystem::path> ModsEnabled(const std::filesystem::path& mods_dir);
// Options menu list (render thread).
void ModsMenuInit(const std::filesystem::path& mods_dir);
int ModsCount();
const char* ModsName(int i);
const char* ModsDesc(int i);
int ModsGet(int i);
void ModsSet(int i, int on);
int ModsNeedRestart();
int ModsTexturePacksLoaded();
void ModsLoadTextures(const std::filesystem::path& mods_dir);  // after the renderer exists
void ModsLoadCheats(const std::filesystem::path& mods_dir, const std::vector<uint8_t>& dol);
void ModsCheatsTick();  // once per retrace, game thread

// ---- PC options menu art (menu_assets.cpp; the subtitle font from hd_font.cpp) ----
struct MenuFontSheets {
    std::vector<uint8_t> rgba4x;  // 1024 x 3072: font/a_euascii_0..2.png stacked at 4x, white + coverage
    int16_t sheet[256];           // per cp1252 code: its sheet, -1 none
    uint16_t x0[256], x1[256], y0[256];  // its 1x box on the stacked sheets (y0: top of its 26-px row)
    int cap = 4, base = 20;       // cap top and baseline rows within a row
};
bool HdFontMenuSheets(bool hd, MenuFontSheets& out);
void MenuAssetsInit();  // registers the menu's art callbacks with aurora; preloads off-thread
// Words in the game's title font, built from the player's disc (menu_title_font.cpp); lang 0 en,
// 1 de, 2 fr, 3 es, 4 it. The cached form loads / saves custom\menu_text\<lang>_<id>.png.
bool MenuTitleWord(const char* utf8, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);
bool MenuTitleWordCached(int lang, const char* id, const char* utf8, std::vector<uint8_t>& rgba, uint32_t& w,
                         uint32_t& h);

// ---- custom\ art (custom_assets.cpp): editable PNGs next to the exe ----
bool CustomLoad(const std::string& name, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);
void CustomSave(const std::string& name, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h);  // if missing
void CustomReplace(const std::string& name, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h);  // overwrite
// Launcher.pak next to the exe: the launcher's default art (encoded PNG / JPEG bytes by file name).
bool LauncherPakFile(const std::string& name, std::vector<uint8_t>& bytes);
// A PNG of SonicHeroes.pak decoded to RGBA (the default art, whatever custom\ holds).
bool PakLoad(const std::string& name, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);
// A file of SonicHeroes.pak by name (any type), e.g. "fonts/Nunito.ttf".
bool PakFile(const std::string& name, std::vector<uint8_t>& bytes);
// clear_cache_on_exit (ini): deletes the shader caches once the game has closed (main.cpp).
void ClearCachesOnExit();

// ---- log ----
void Log(const char* fmt, ...);
[[noreturn]] void Fatal(const char* fmt, ...);

}  // namespace sh
