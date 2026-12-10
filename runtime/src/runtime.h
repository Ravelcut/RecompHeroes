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
// machine.cpp: a REL function reached only through indirect calls runs func instead (vaddr: its
// recompiled 0x9000xxxx address). Before the game starts.
void SetRelOverride(uint32_t vaddr, PPCFunc* func);
PPCFunc* LookupFunc(uint32_t address);
void CallGuest(PPCContext& ctx, uint32_t address);
const char* SymbolName(uint32_t address);

// ---- threads.cpp ----
void ThreadsInit();
void OptionsHexInit();                // PC hexagon art for the game's Options screen
void PauseOptionsInit();              // pause menu Options line art (pause_options.cpp)
void MainMenuExitInit();              // main menu Exit button art (main_menu_exit.cpp)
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
// ---- save_import.cpp ---- Dolphin saves (import/ folder, Dolphin's folders) into the card, before DevicesInit.
void ImportDolphinSaves(const std::filesystem::path& card, bool search_dolphin = true);
void MemoryCardFlush();
void ApplyHudMode();
bool StageLoaded();    // machine.cpp: a level (stageNND REL) is linked
void ApplyFrameRate(bool reask = false);  // settings.cpp: frame_rate (interpolation) inside levels only, 60 elsewhere
void ApplyRingLod();
void ApplyTeamBlastHoming();
// pad_led.cpp: controller light bar colour (pad_led), every frame.
void PadLedFrame();
// pad_led.cpp: keyboard bindings on the port of keyboard_player (game thread, before PADRead).
void ApplyKeyboardPlayer();
int KeyboardPort();  // pad_led.cpp: port the keyboard drives (0 or 1)
// coop.cpp: 2P menu panel (who is who) and the Co-op settings menu (aurora pc_menu.cpp).
void CoopInit();        // before the game starts
void CoopFrame();       // every frame (GXCopyDisp)
void CoopApplyPending();  // game thread, before PADRead: a new player / device assignment
int CoopIniKeyboardPlayer();  // keyboard_player to save (the Co-op menu's choice is not saved)
void SkipIntroFrame(PPCContext& ctx, uint8_t* base);  // skip_intro.cpp: boot/logos & ending FMV/credits skip, every frame
void ModernHudFrame(PPCContext& ctx, uint8_t* base);  // modern_hud.cpp: selective GC HUD suppression + live snapshot
uint16_t SkipIntroButtons();  // skip_intro.cpp: pad-1 buttons it presses (devices.cpp)
void PadLedNoteStory(uint32_t task);  // story select task (ADV_STORY) ran this frame  // machine.cpp: ring low-poly distance of the linked stage REL (nitpick_ring_lod)
bool MovieLoaded();
bool RelLoaded(const char* name);  // machine.cpp: that REL module is linked (not stale)
void ButtonIconsUpdate();  // button_icons.cpp: apply style (and auto-detect)  // HUD-at-edges only while a level (stage REL) is loaded  // write pending card changes now (exit)
bool MenuEastIsBackForPort(uint32_t port);  // button_icons.cpp: Xbox/PS style uses East (B/Circle) as Back in menus
int ActiveButtonStyle(uint32_t port = 0);  // button_icons.cpp: 1 GameCube, 2 Xbox, 3 PlayStation
uint16_t HostPadButtons(uint32_t port = 0);  // devices.cpp: raw latched buttons before runtime injection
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
constexpr uint32_t kAramHostSize = 0x00200000u;
uint8_t* AramPtr(uint32_t addr, uint32_t len);
uint16_t DspRead16(uint32_t offset);
void DspWrite16(uint32_t offset, uint16_t value);
void DspUpdate(uint64_t now_tb);
uint64_t DspNextDeadline();
bool DspInterruptPending();

// ---- profiler.cpp ----
void StartProfiler(const char* tag = "game");  // SH_PROFILE=start:duration; SH_PROFILE_THREAD=game|render

// ---- installer.cpp ----
// false: user cancelled. disc (--disc, RecompLauncher Easy Setup): the image is picked already and
// the export starts at once (a wrong image shows its error and waits for another one).
bool RunInstaller(const std::filesystem::path& game_dir, const std::filesystem::path& disc = {});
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
    bool hud_wide = false;     // HUD anchored outside the 4:3 area (hud_layout != 0)
    int hud_layout = 0;        // HUD in levels: 0 = 4:3 (console), 1 = 16:10 area, 2 = 16:9 (window edges)
    bool modern_hud = false;   // Native screen-space modern HUD prototype (replaces 1P core GC HUD)
    int keyboard_player = 1;   // keyboard controls player 1 or 2 (2: keyboard + pad = two players)
    int keyboard_preset = 0;   // 0 = Default (WASD + J/K/U/I), 1 = PC Legacy (Arrows + Space/X/B/Y/Z/Shift/Ctrl)
    bool two_player_60 = true;   // Otros: split screen (2P) at 60 FPS; off = the game's 30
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
    bool hd_font = false;      // game texts redrawn in HD with shared dynamic font
    std::string font_name = "Nunito";  // shared dynamic font (bundled or custom/fonts/*.ttf)
    int subtitle_bg = 0;       // band behind the subtitles: 0 none (the game), 1 translucent, 2 black
    int subtitle_size = 100;   // subtitle size, percent (50..100, 100 = the game)
    bool model_shine = true;   // environment-map shine on the playable characters
    // Nitpicks: quirks of the original game, smoothed only on request (default off = original).
    bool nitpick_team_select = false;  // team select characters complete from their first frame
    bool nitpick_ring_lod = false;     // rings keep the full model far away (no OBJ_RINGL low poly)
    bool nitpick_team_blast_homing = false;  // Speed characters can homing-attack Team Blast capsules
    bool skip_intro = false;           // boot past logos / PRESS START / file select to the main menu
    bool hold_b_skip_cutscene = true;  // hold B (BOTW/Frontiers ring) to skip CGI & in-engine cutscenes
    bool cutscene_skip_prompt = true;  // show on-screen skip button prompt during cutscenes
    bool skip_ending_credits = true;   // allow skipping ending FMVs and scrolling credits
    bool main_menu_save_files = true;  // show SAVE FILES button under 2P PLAY in Main Menu
    bool main_menu_exit = true;        // show EXIT button in Main Menu
    bool main_menu_exit_confirm = true;  // show PC-style "Are you sure?" modal when EXIT is pressed
    bool menu_keep_bgm = true;           // play SNG_SYS4.ADX inside Options & Save Files (instead of silence)
    bool show_fps = true;      // FPS counter, top-left
    int frame_rate = 60;       // presents per second: 60 original, more = frame interpolation
    bool pad_led = true;       // controller light bar: team leader's colour in stages, team in story select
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
// Windows update window (update_window.cpp): version shown, its release page (link), apply runs on a
// worker thread after Yes (0 ok, 1 download, 2 damaged, 3 apply). 0 updated, 1 no, 2 never ask.
// preview: the language choice is not saved.
using UpdateApply = std::function<int()>;
int UpdateWindow(const std::string& version, const std::string& page_url, UpdateApply apply, bool preview);
// Keeps the game language on the launcher / ini one (options_hex.cpp); called every frame.
void SyncGameLanguage();
void NoteGameBeat();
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
int SharedFontCount();
const char* SharedFontName(int index);
int SharedFontIndexByName(const std::string& name);
void SharedFontApply(const std::string& name);
void MenuAssetsInvalidateFont();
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
