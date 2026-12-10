#pragma once

#include <cstdint>

// Recomp options bridge (filled by the game runtime; layout shared with runtime/src/settings.cpp).
extern "C" struct AuroraRecompMenu {
  int* aspect;            // 0 4:3, 1 16:9, 2 auto
  float* internal_scale;  // 0 native, < 0 fraction of native, else multiple of 640x480
  bool* model_shine;
  bool* texture_smooth;
  unsigned* anisotropy;
  bool* pillarbox_2d;
  bool* show_fps;
  bool* fullscreen;
  bool* hud_wide;
  bool* vsync;
  int* volume;        // 0..100
  int* language;      // game language 0 en, 1 de, 2 fr, 3 es, 4 it (applies on restart)
  int* button_style;  // 0 auto, 1 GameCube, 2 Xbox, 3 PlayStation
  int* music_volume;  // 0..100 per category (multiplied by the master volume)
  int* sfx_volume;
  int* voice_volume;
  int* hud_filter;  // 0 original, 1 bilinear, 2 scale2x
  void (*apply)();
  void (*save)();
  bool* mods;  // load mods\ at all (applies on restart)
  int (*mod_count)();  // folders of mods\ (also the disabled ones)
  const char* (*mod_name)(int);
  const char* (*mod_desc)(int);
  int (*mod_get)(int);
  void (*mod_set)(int, int);
  int (*mods_restart)();  // a change only applies when the game starts again
  bool* hd_font;          // game texts redrawn with the HD font (Nunito)
  int* renderer;          // AuroraBackend (0 auto, 2 D3D12, 1 D3D11, 4 Vulkan); applies on restart
  bool* nitpick_team_select;  // Nitpicks (original-game quirks, off = original): team select parts
  int* subtitle_bg;           // band behind the subtitles: 0 none, 1 translucent, 2 black
  int* subtitle_size;         // subtitle size, percent (50..100)
  bool* nitpick_ring_lod;     // Nitpick: rings keep the full model far away (no low-poly ring)
  int* frame_rate;            // presents per second: 60 original, more = frame interpolation
  bool* pad_led;              // controller light bar in the team's colours
  bool* skip_intro;           // Otros: boot past the logos and PRESS START, the save loaded, to the main menu
  bool* menus_4x3;            // 16:9: menus (outside levels) in 4:3 with side bars; pillarbox_2d = videos
  int* hud_layout;            // HUD mode 0 4:3, 1 16:10, 2 16:9 (replaces the hud_wide choice); null = hud_wide
  int* keyboard_player;       // keyboard on player 1 or 2; null = hidden
  bool* two_player_60;        // Otros: 2P split screen at 60 FPS; null = hidden
  bool* nitpick_team_blast_homing;  // Nitpick: allow homing attack on Team Blast capsules
  bool* modern_hud;           // Native screen-space modern HUD prototype
  int (*font_count)();        // Shared dynamic fonts available
  const char* (*font_name_at)(int);
  int (*font_get)();
  void (*font_set)(int);
  bool* hold_b_skip_cutscene;
  bool* cutscene_skip_prompt;
  bool* skip_ending_credits;
  bool* main_menu_save_files;
  bool* main_menu_exit;
  bool* main_menu_exit_confirm;
  int* keyboard_preset;
  bool* menu_keep_bgm;
};

// On-screen cutscene skip prompt state (runtime/src/skip_intro.cpp).
extern "C" struct AuroraCutsceneSkipState {
  bool visible;
  bool hold_mode;   // true = Hold B ring, false = Press START
  float progress;   // 0.0 .. 1.0
  int32_t style;    // 1 = GameCube, 2 = Xbox, 3 = PlayStation
  bool is_credits;
  int32_t lang;     // 0 en, 1 de, 2 fr, 3 es, 4 it
};
extern "C" void aurora_set_cutscene_skip_state(const AuroraCutsceneSkipState* state);

// PC-style Main Menu "Are you sure?" Exit modal state (runtime/src/main_menu_exit.cpp).
extern "C" struct AuroraExitConfirmState {
  bool visible;
  bool selected_yes;
  int32_t lang;     // 0 en, 1 de, 2 fr, 3 es, 4 it
};
extern "C" void aurora_set_exit_confirm_state(const AuroraExitConfirmState* state);
// Returns: 0 none, 1 clicked Yes, 2 clicked No, 3 hovered Yes, 4 hovered No.
extern "C" int aurora_exit_confirm_take_action();

// Native adv_window.one RGBA8 textures (0=win_in, 1=line, 2=corner, 3=sel_on, 4=sel_of, 5=sel_ok).
extern "C" void aurora_set_adv_window_tex(int slot, uint32_t w, uint32_t h, const uint8_t* rgba);

// Live 1P gameplay HUD snapshot pushed from the game runtime (runtime/src/modern_hud.cpp).
extern "C" struct AuroraHudState {
  bool visible;
  int32_t rings;
  int32_t lives;
  int32_t score;
  int32_t minutes;
  int32_t seconds;
  int32_t centis;
  float team_blast;         // 0.0 .. 1.0
  float team_blast_active;  // > 0 while Team Blast is active
  int32_t leader_kind;      // 0 = Speed, 1 = Fly, 2 = Power
  uint32_t frame;
  int32_t levels[3];        // 0..3 per formation kind (0=Speed, 1=Fly, 2=Power)
  uint8_t locked[3];        // non-zero if formation kind is captured/unavailable
};
extern "C" void aurora_set_hud_state(const AuroraHudState* state);
extern "C" void aurora_set_shared_font(const uint8_t* ttf_bytes, uint32_t size);
extern "C" void aurora_pcmenu_invalidate_font();

// Art of the PC menu, provided by the game runtime (runtime/src/menu_assets.cpp; layout shared with
// it). The menu asks once per image and uploads it at once; pixels are RGBA8, straight alpha.
extern "C" struct AuroraMenuImage {
  const uint8_t* rgba;
  uint32_t width, height;
};
// One glyph of the game's subtitle font (font/a_euascii_0..2.png): its box on the stacked sheets,
// in 1x sheet pixels (the three 256x256 sheets one under the other). sheet < 0: no glyph.
extern "C" struct AuroraMenuGlyph {
  int16_t sheet;
  uint16_t x0, x1;  // x1 exclusive; the advance is x1 - x0
  uint16_t y0;      // top of the glyph's 26-pixel row (its first line holds the sheet's markers)
};
extern "C" struct AuroraMenuFont {
  AuroraMenuImage atlas[2];  // the stacked sheets at 4x and 2x: white, coverage in alpha
  int scale[2];              // 4, 2
  AuroraMenuGlyph glyphs[256];  // by cp1252 code
  float top, bottom;   // rows of a 26-pixel row the game shows (2 .. 23.5)
  float cap, base;     // cap top and baseline rows (from the 'H')
};
extern "C" struct AuroraMenuAssets {
  // By name: "title_card", "background_standard", "background_standard_4_3", "options_background".
  bool (*image)(const char* name, AuroraMenuImage* out);
  // A word in the game's title font (white, blue border): lang 0 en .. 4 it, id ("title",
  // "sec_display", ...), text UTF-8. Words of one size share one line height (cropped sideways only).
  bool (*word)(int lang, const char* id, const char* utf8, AuroraMenuImage* out);
  // The subtitle font; hd: the HD font setting's redraw (Nunito) when available.
  bool (*font)(bool hd, AuroraMenuFont* out);
};

// 2P panel / Co-op menu: the devices, published every frame by the game runtime (runtime/src/coop.cpp;
// layout shared with it). Controllers by connection order.
extern "C" struct AuroraCoopState {
  bool panel;            // the game's 2P mode list is on screen
  int32_t pads;          // connected controllers (up to 4)
  uint32_t pad_id[4];    // SDL joystick instance id
  int32_t pad_port[4];   // port it drives, -1 none
  int32_t pad_type[4];   // PADControllerType
  int32_t kb_port;       // port the keyboard drives, -1 none
  int32_t start_key;     // SDL scancodes of the keyboard's START and GameCube X (0: unknown)
  int32_t x_key;
};

struct ImFont;

namespace aurora::imgui {
// Large UI font for the options menu and shared dynamic HUD font, or nullptr.
extern ImFont* g_menuFont;
extern ImFont* g_hudFont;
}

namespace aurora::modern_hud {
void draw();
}  // namespace aurora::modern_hud

namespace aurora::pcmenu {
// Draws the PC options menu (and the Options-screen prompt) for this frame; handles its input.
void draw(const AuroraRecompMenu* menu);
bool is_open();
void set_open(const AuroraRecompMenu* menu, bool open);
uint64_t get_image_tex(const char* name, float* out_w, float* out_h);
}  // namespace aurora::pcmenu
