// Sonic Heroes native runtime: shared internals, grouped by the file that implements them.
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
constexpr uint32_t kGuestRamSize = kMem1Size;
constexpr uint32_t kGuestRamEnd = 0x80000000u + kGuestRamSize;  // first address past guest RAM
constexpr uint32_t kLockedCacheSize = 0x4000u;
extern uint8_t* g_base;  // 4 GB reservation; MEM1 at g_base + 0x80000000
bool MemoryInit();
// Host pointer for a guest virtual (0x8/0xC) or physical address, or nullptr.
uint8_t* GuestPtr(uint32_t address, uint32_t size = 1);
// `ea` is a guest RAM address with at least `span` bytes after it (pointer sanity check).
inline bool IsGuestRam(uint32_t ea, uint32_t span = 0) { return ea >= 0x80000000u && ea < kGuestRamEnd - span; }
inline uint32_t Read32(uint32_t ea) { return ppc_ld32(g_base, ea); }
inline uint16_t Read16(uint32_t ea) { return ppc_ld16(g_base, ea); }
inline void Write32(uint32_t ea, uint32_t v) { ppc_st32(g_base, ea, v); }
inline void Write16(uint32_t ea, uint16_t v) { ppc_st16(g_base, ea, v); }
std::string ReadCString(uint32_t ea, size_t max = 1024);
// The game's language setting (system block +0x13); 1 before it exists.
inline int GuestLanguage() {
    const uint32_t blk = Read32(0x8042C180u);
    const uint8_t* p = blk != 0 ? GuestPtr(blk + 0x13u) : nullptr;
    return p != nullptr ? int(*p) : 1;
}

// ---- main.cpp ----
// 4 KB of zeroed guest RAM kept out of the game's arena: tables handed to the game.
constexpr uint32_t kGuestScratchSize = 0x1000u;
extern uint32_t g_guest_scratch;
void NoteGameBeat();
void ClearCachesOnExit();  // clear_cache_on_exit: shader caches deleted once the game has closed

// ---- machine.cpp ----
extern PPCContext g_ctx;
constexpr uint64_t kTimebaseHz = 40500000ull;
uint64_t TimebaseNow();
uint64_t HostTicksToTimebase(uint64_t host_ticks);
void MachineInit();
void RaiseIrq();    // something became pending: check at the next safe point
void WakeIdle();    // RaiseIrq from another host thread, ending the idle wait now
void IdleForGpu();  // game thread waiting on the render thread: sleep, not spin
double GuestIdleSeconds();  // game thread time in the guest OS idle loop
// Deliver an exception (4 external, 8 decrementer) through the guest OS handler table.
void DeliverException(PPCContext& ctx, uint32_t exc, uint32_t resume_pc);
void FuncTableInit();
// A REL function reached only indirectly runs `func` instead (vaddr: its 0x9000xxxx address).
void SetRelOverride(uint32_t vaddr, PPCFunc* func);
PPCFunc* LookupFunc(uint32_t address);
void RegisterNativeFunc(uint32_t address, PPCFunc* func);  // a guest address that calls native code
void CallGuest(PPCContext& ctx, uint32_t address);
const char* SymbolName(uint32_t address);
bool StageLoaded();                // a level (stageNND REL) is linked
bool MovieLoaded();
bool RelLoaded(const char* name);  // that REL is linked (not stale)
void ApplyHudMode();               // HUD at the edges only while a level is loaded
void ApplyRingLod();               // ring low-poly distance of the linked stage (nitpick_ring_lod)

// ---- threads.cpp ----
void ThreadsInit();
void hle_OSSaveContextImpl(PPCContext& ctx);
void hle_OSLoadContextImpl(PPCContext& ctx);
// Per-fiber interrupt delivery frames (setjmp based).
struct DeliveryFrame {
    jmp_buf jb;
    uint32_t guest_context;
    DeliveryFrame* prev;
};
[[noreturn]] void ReturnFromDelivery(DeliveryFrame* frame);
void PushDelivery(DeliveryFrame* frame);
void PopDelivery(DeliveryFrame* frame);
void BindContextToCurrentFiber(uint32_t guest_context);

// ---- devices.cpp ----
void SetMemoryCardPath(const std::filesystem::path& path);  // before DevicesInit
void MemoryCardFlush();  // write pending card changes now (exit)
bool MenuEastIsBackForPort(uint32_t port);  // button_icons.cpp: menu_east_back on and an Xbox/PS pad: B/Circle = Back in menus
uint16_t HostPadButtons(uint32_t port = 0);  // devices.cpp: the pad's own buttons (before runtime injection)
void CutsceneSkipFrame(PPCContext& ctx, uint8_t* base);  // cutscene_skip.cpp: every frame
void ApplyTeamBlastHoming();    // team_blast_homing.cpp: nitpick_team_blast_homing on the live capsules
void CheatsFrame(PPCContext& ctx);  // cheats.cpp: per game frame, Otros > Trucos (F4 F12 F5 F10)
bool CheatFreecamPad(uint16_t buttons, int sx, int sy, int cx, int cy, int tl, int tr);  // F4: true = the camera takes the pad
void CheatFreecamApply(PPCContext& ctx, uint32_t camera);  // F4: the main camera's frame, before its update
extern bool g_cheat_hide_ui;  // F10: the game's 2D and FPS counter hidden
bool MovesetEnabled();  // moveset.cpp: the option as applied this game frame
void MovesetFrame();  // moveset.cpp: per game frame, full_speed_moveset
void AdvancedActionsPoll();   // advanced_actions.cpp: sample live inputs in SiLatchPads
void AdvancedActionsFrame();  // advanced_actions.cpp: latch per-game-frame presses/holds
bool AdvancedActionsPromptOverride(uint32_t port, int* out_native_pad, int* out_key_scancode,
                                   uint64_t* out_key_token);
void Pal60ModeFrame();  // hle.cpp: per game frame, PAL EUR MODESWITCH +0x11 (pal60_speed)
void TeamBlastGateFrame();      // team_blast_homing.cpp: per game frame, nitpick_team_blast_gate
void TeamBlastHomingUnlinked();  // team_blast_homing.cpp: a REL unlinked (stage gone: forget the capsules)
void DevicesInit();
void DevicesUpdate(uint64_t now_tb);  // fire due timed events
bool ExternalInterruptPending();
uint64_t NextDeviceDeadline();  // timebase ticks, UINT64_MAX if none
long long LastRetraceSteadyNs();
void RequestEarlyRetrace();  // next VI retrace fires now (frames the game did not draw)
void NoteFrameDrawn();       // GXCopyDisp: this game frame produced a picture
void SignalPeFinish();
void SignalPeToken(uint16_t token);
void GpuFenceDone(bool is_token, uint16_t token);  // any thread: GX consumed up to the fence
void PollPeAsync();                                // game thread: raise due PE interrupts
void VideoRetraceTick();
void GxDepthBias(float ndc);  // depth bias toward the camera for the following draws (0 = none)
void GxTagPlayer(bool on);    // following draws are playable characters (model shine)
void GxTagObject(uint32_t atomic, uint32_t instance);  // following draws: this atomic / instance (interp pairing)

// ---- dvd.cpp ----
// Before SetupBoot: reads the FST and patches in disc file mods.
bool DvdPrepare(const std::filesystem::path& game_dir, const std::filesystem::path& mods_dir, bool mods);
const std::vector<uint8_t>& DvdFst();
bool DvdInit(const std::filesystem::path& game_dir);
extern std::filesystem::path g_game_dir;  // the exported disc (game/)
bool DvdRead(uint64_t disc_offset, void* out, uint32_t length);
std::filesystem::path DvdHostPath(const std::string& name);
void DvdPerfTake(uint32_t* reads, double* ms);

// ---- dsp.cpp ----
void DspInit();
constexpr uint32_t kAramHostBase = 0x01000000u;  // host-only ARAM above the real 16 MB
constexpr uint32_t kWallAramSize = 0x8000u;  // dedicated tail for Amy's wall clip (anim_retarget.cpp)
constexpr uint32_t kAramHostSize = 0x00200000u + kWallAramSize;
uint8_t* AramPtr(uint32_t addr, uint32_t len);
uint16_t DspRead16(uint32_t offset);
void DspWrite16(uint32_t offset, uint16_t value);
void DspUpdate(uint64_t now_tb);
uint64_t DspNextDeadline();
bool DspInterruptPending();

// ---- save_import.cpp ----
// Dolphin saves into the card, before DevicesInit.
void ImportDolphinSaves(const std::filesystem::path& card, bool search_dolphin = true);

// ---- installer.cpp ----
// false: cancelled. disc: image already picked, the export starts at once.
bool RunInstaller(const std::filesystem::path& game_dir, const std::filesystem::path& disc = {});
#ifndef _WIN32
void EnsureLinuxShortcuts();  // menu entry + icon (installer_posix.cpp)
#endif

// ---- settings.cpp ----
enum class Aspect { Standard4x3, Wide16x9, Auto };
struct Settings {
    // Video
    Aspect aspect = Aspect::Standard4x3;
    float internal_scale = 0.f;  // 0 window pixels, < 0 fraction of them, else multiple of 640x480
    unsigned window_width = 0, window_height = 0;
    bool fullscreen = false;
    int vsync = 2;  // 0 on (FIFO), 1 off (immediate: tears, follows VRR), 2 fast (mailbox: no tearing)
    int frame_rate = 60;          // 60 original, more = frame interpolation
    bool show_fps = true;
    int renderer = 0;             // 0 auto, 2 D3D12, 1 D3D11, 4 Vulkan
    bool texture_smooth = true;   // bilinear/trilinear instead of point sampling
    unsigned anisotropy = 8;
    unsigned msaa = 1;
    int hud_filter = 1;           // HUD/menu art: 0 original, 1 bilinear, 2 scale2x 4x
    bool model_shine = true;      // environment-map shine on the playable characters
    // 16:9
    bool hud_wide = false;        // HUD outside the 4:3 area (hud_layout != 0)
    int hud_layout = 0;           // 0 4:3, 1 16:10 area, 2 window edges
    bool pillarbox_2d = true;     // videos and full-screen stills as 4:3
    bool menus_4x3 = true;        // menus as 4:3 with side bars
    // Audio, 0..100
    int volume = 100;
    int music_volume = 100;
    int sfx_volume = 100;
    int voice_volume = 100;
    int video_volume = 100;  // videos (music and voices in one track)
    // Text
    int language = 0;             // 0 en, 1 de, 2 fr, 3 es, 4 it
    bool hd_font = false;         // texts redrawn in HD (Nunito)
    int subtitle_bg = 0;          // 0 none, 1 translucent, 2 black
    int subtitle_size = 100;      // percent, 50..100
    // Controls
    int button_style = 0;         // 0 auto, 1 GameCube, 2 Xbox, 3 PlayStation
    std::string directinput = "auto";  // Windows pads via DirectInput: auto / on / off
    int deadzone_left = -1;       // percent 0..50 (radial); -1 original
    int deadzone_right = -1;
    bool invert_camera_x = false;
    bool invert_camera_y = false;
    bool pad_led = true;          // controller light bar in the team's colours
    char controls_pad[512] = {};  // remaps "id=name|...", empty = defaults
    char controls_keys[512] = {};
    bool adv_actions = false;           // Controles > Acciones avanzadas: separate Attack / Light Speed Dash / Grab
    char adv_action_pad[256] = {};      // "attack=west|light_dash=lstick|grab=lb", empty = defaults
    char adv_action_keys[256] = {};     // "attack=K|light_dash=none|grab=none", empty = defaults
    // Otros (off = the original game, except main_menu_exit)
    bool two_player_60 = true;    // split screen at 60 FPS
    bool nitpick_team_select = false;  // team select characters complete from the first frame
    bool nitpick_ring_lod = false;     // rings keep the full model far away
    bool skip_intro = false;           // boot to the main menu
    bool main_menu_exit = true;        // EXIT card in the main menu
    bool menu_east_back = false;       // Xbox B / PS Circle = Back in menus (button_icons.cpp)
    bool hold_b_skip_cutscene = false;  // holding Back skips in-stage cutscenes (cutscene_skip.cpp)
    bool pause_modern = false;          // pause menu: A chooses, START / Back close it
    bool skip_ending_credits = false;   // START skips the ending videos and credits
    bool nitpick_team_blast_homing = false;  // Speed characters can homing-attack Team Blast capsules
    bool full_speed_moveset = false;  // Amy and Espio get the full Speed moveset (issue #25)
    int rumble_strength = 100;  // controller rumble, percent (0 = off)
    bool pal60_speed = false;  // PAL EUR 60 Hz behaviour: gameplay 120 %, menus normal (issue #22)
    bool nitpick_team_blast_gate = false;    // formation gates do nothing during a Team Blast (no softlock)
    bool menu_keep_bgm = false;  // music in Options and Save Files, as the PC release (menu_bgm.cpp)
    bool cheat_f4 = false, cheat_f12 = false, cheat_f5 = false, cheat_f10 = false;  // Otros > Trucos: F-key cheats on
    bool cheat_rings999 = false, cheat_moonjump = false, cheat_flyinf = false, cheat_spboost = false,
         cheat_sptime = false;  // Otros > Trucos
    // Program
    bool mods = false;  // off by default in every build (user 2026-12-13)
    std::string mods_disabled;    // '|'-separated
    bool clear_cache_on_exit = false;
    bool update_check = true;
};
extern Settings g_settings;
void SettingsLoad(const std::filesystem::path& path);
void SettingsApplyRenderer();  // after the renderer exists (also live changes)
void SettingsSave();           // back to SonicHeroes.ini
void SettingsUpdateFrame();    // once per presented frame
void ApplyFrameRate(bool reask = false);  // frame_rate inside levels only, 60 elsewhere

// ---- updater.cpp / update_window.cpp ----
// true: an update was started and the caller exits.
bool UpdateCheck(const std::filesystem::path& exe_dir);
void UpdatePreview();  // --update-preview: the modal only, for a made-up newer version
// apply runs on a worker after Yes (0 ok, 1 download, 2 damaged, 3 apply). Returns 0 updated, 1 no,
// 2 never ask.
using UpdateApply = std::function<int()>;
int UpdateWindow(const std::string& version, const std::string& page_url, UpdateApply apply, bool preview);

// ---- input and camera ----
void StickOptionsBefore();  // stick_options.cpp: before the host pad read
void StickScripted(int& x, int& y, bool c_stick);
void CameraInvert(int& cx, int& cy);
bool StickRadial(bool c_stick);  // that stick uses our radial dead zone
void PadLedFrame();              // pad_led.cpp
void PadLedNoteStory(uint32_t task);
void CoopInit();                 // coop.cpp: before the game starts
void CoopFrame();
void ApplyPlayerDevices();       // game thread, before PADRead: who drives ports 0 and 1
void CoopApplyPending();         // (called by it) a new assignment from the Co-op menu
void CoopLock(bool lock);        // 2P: the pair of players stays until unlocked
int KeyboardPort();              // 0 or 1
bool Player1Keyboard();          // coop.cpp: player 1 is on the keyboard (last device used)
std::string KeyNameFor(uint32_t pad_button);  // coop.cpp: key bound to a GameCube button ("" none)
void SkipIntroFrame(PPCContext& ctx, uint8_t* base);           // skip_intro.cpp
uint16_t SkipIntroButtons();     // pad-1 buttons it presses
void ButtonIconsInit();
void RequestButtonIcons();
void ButtonIconsDevice(bool keyboard, bool swap_back);
void ButtonIconsUpdate();        // button_icons.cpp: apply style (and auto-detect)

// ---- menus ----
void OptionsHexInit();        // options_hex.cpp: PC hexagon
void OptionsHexTitleFrame();
void SyncGameLanguage(PPCContext& ctx, uint8_t* base);  // game language = the ini one, every frame
extern int g_game_language;   // 0 en, 1 de, 2 fr, 3 es, 4 it; -1 not yet
// stage_language.cpp: the game language changed inside a stage (HUD / pause art, hints).
void StageHudLoaded();
int StageLanguageFrame(PPCContext& ctx, uint8_t* base, int session, bool in_stage, bool changed);
bool StageLangReplace(uint64_t hash, uint32_t w, uint32_t h, std::vector<uint8_t>& out, uint32_t& out_w,
                      uint32_t& out_h);
extern int g_lang_txd;        // last language given to SetModeSwitch (game order; its DOL texture dictionary)
void PauseOptionsInit();      // pause_options.cpp
// After each Expand2 (hle.cpp): MAIN.ANM gets the EXIT card (main_menu_exit.cpp). Returns the new size.
uint32_t MainMenuAfterExpand(PPCContext& ctx, uint8_t* base, uint32_t dst, uint32_t size);
// Texture hook: the EXIT card's 4x art with HD menu words.
bool MainExitReplace(uint32_t w, uint32_t h, const uint8_t* rgba, std::vector<uint8_t>& out, uint32_t& out_w,
                     uint32_t& out_h);

// ---- HD text (menu_words.cpp, hd_font.cpp) ----
bool MenuWordsReplace(uint64_t hash, uint32_t w, uint32_t h, const uint8_t* rgba, std::vector<uint8_t>& out,
                      uint32_t& out_w, uint32_t& out_h);
void MenuWordsFrame();
bool MenuWordsActive();
bool MenuWordsReady();  // active and loaded
// 4x cleaned art / letter layer of a disc word texture.
bool MenuWordsParts(uint64_t hash, uint32_t w, uint32_t h, const uint8_t* rgba, std::vector<uint8_t>* art,
                    std::vector<uint8_t>* layer);
bool MenuWordsPauseWord(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);  // pause "Opciones" at 4x
bool HdFontOn();           // "Fuente HD" as the texture hooks see it
void HdFontPreload();      // off the render thread, once
void HdFontSaveLetters();  // learned letters to cache/

// ---- PC options menu art (menu_assets.cpp, hd_font.cpp, menu_title_font.cpp) ----
struct MenuFontSheets {
    std::vector<uint8_t> rgba4x;          // 1024 x 3072: font sheets stacked at 4x
    int16_t sheet[256];                   // per cp1252 code: its sheet, -1 none
    uint16_t x0[256], x1[256], y0[256];   // its 1x box (y0: top of its 26-px row)
    int cap = 4, base = 20;               // cap top and baseline within a row
};
bool HdFontMenuSheets(bool hd, MenuFontSheets& out);
void MenuAssetsInit();  // registers the art callbacks with aurora; preloads off-thread
// Words in the game's title font from the player's disc; cached in custom/menu_text/<lang>_<id>.png.
bool MenuTitleWord(const char* utf8, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);
bool MenuTitleWordCached(int lang, const char* id, const char* utf8, std::vector<uint8_t>& rgba, uint32_t& w,
                         uint32_t& h);

// ---- custom_assets.cpp: custom/ PNGs, cache/, paks ----
bool CustomLoad(const std::string& name, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);
void CustomSave(const std::string& name, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h);  // if missing
void CustomReplace(const std::string& name, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h);
bool CacheRead(const std::string& name, std::vector<uint8_t>& bytes);
void CacheWrite(const std::string& name, const std::vector<uint8_t>& bytes);  // whole or nothing
bool LauncherPakFile(const std::string& name, std::vector<uint8_t>& bytes);
bool PakLoad(const std::string& name, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);  // SonicHeroes.pak PNG
bool PakFile(const std::string& name, std::vector<uint8_t>& bytes);                           // any file

// ---- mods.cpp ----
// Mod folders that load: not starting with '_' or '.', not turned off; name order.
std::vector<std::filesystem::path> ModsEnabled(const std::filesystem::path& mods_dir);
void ModsMenuInit(const std::filesystem::path& mods_dir);  // options menu list (render thread)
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

// ---- perf.cpp, profiler.cpp ----
void PerfGameFrame();  // game thread frame (GXCopyDisp)
void PerfPresent();    // presented frame (render thread)
void PerfMenuMs(double ms);
uint32_t PipelinesQueued();
bool PerfStallCheck();
void PerfText(const char* text);
double PerfSeconds();
void PerfRel(const char* what, const char* name);
void PerfDropsInit();       // before the renderer
void PerfTargetHz(int hz);
void StartProfiler(const char* tag = "game");  // SH_PROFILE=start:duration

// ---- log ----
void Log(const char* fmt, ...);
[[noreturn]] void Fatal(const char* fmt, ...);

}  // namespace sh
