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
  int* vsync;  // 0 on, 1 off, 2 fast
  int* volume;        // 0..100
  int* language;      // game language 0 en, 1 de, 2 fr, 3 es, 4 it (applies on restart)
  int* button_style;  // 0 auto, 1 GameCube, 2 Xbox, 3 PlayStation
  int* music_volume;  // 0..100 per category (multiplied by the master volume)
  int* sfx_volume;
  int* voice_volume;
  int* video_volume;  // videos: one track with music and voices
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
  bool* two_player_60;        // Otros: 2P split screen at 60 FPS; null = hidden
  char* controls_pad;         // Controles: controller remap "id=name|..." (512 bytes), empty = defaults; null = hidden
  char* controls_keys;        // Controles: keyboard remap, same form
  int* deadzone_left;         // Controles: left stick dead zone, percent 0..50 (radial), -1 = original; null = hidden
  int* deadzone_right;        // Controles: right (C) stick dead zone, same
  bool* invert_camera_x;      // Controles: camera (right / C stick and its keys) left-right inverted; null = hidden
  bool* invert_camera_y;      // Controles: camera up-down inverted
  bool* main_menu_exit;       // Otros: EXIT card in the game's main menu (runtime main_menu_exit.cpp)
  bool* menu_east_back;       // Otros: Xbox B / PS Circle = Back in the game's menus
  bool* hold_b_skip_cutscene;  // Otros: holding Back skips in-stage cutscenes (cutscene_skip.cpp)
  bool* pause_modern;          // Otros: pause menu, A chooses, START / Back close it (pause_options.cpp)
  bool* skip_ending_credits;   // Otros: START skips the ending videos and credits
  bool* nitpick_team_blast_homing;  // Otros: Homing Attack can target Team Blast capsules
  bool* menu_keep_bgm;  // Otros: music in Options and Save Files, as the PC release (runtime menu_bgm.cpp)
  bool* nitpick_team_blast_gate;  // Otros: formation gates do nothing during a Team Blast (no softlock)
  bool* cheat_f4;   // Otros > Trucos (debugHeroes): F4 free camera
  bool* cheat_f12;  // F12 full Team Blast
  bool* cheat_f5;   // F5 instant win
  bool* cheat_f10;  // F10 hide HUD
  bool* full_speed_moveset;  // Otros > Modificadores: Amy and Espio full Speed moveset (runtime moveset.cpp)
  bool* pal60_speed;  // Otros > Modificadores: PAL EUR 60 Hz behaviour, gameplay 120 %, menus normal (runtime hle.cpp)
  int* rumble_strength;  // Controles: rumble strength, percent (0 = off)
  bool* cheat_rings999;  // Otros > Trucos: always 999 rings
  bool* cheat_moonjump;  // moon jump (A held in the air)
  bool* cheat_flyinf;    // endless flight
  bool* cheat_spboost;   // endless boost in the special stages
  bool* cheat_sptime;    // the special stages' clock does not run
  int (*preset_count)();
  const char* (*preset_name)(int);
  const char* (*preset_desc)(int);
  bool (*preset_apply)(int, char* msg, int msg_len);
  int (*preset_legacy_get)();
  void (*preset_legacy_set)(int);
  bool (*preset_clipboard)(int mode, char* msg, int msg_len);
  void (*preset_community_refresh)();
  const char* (*preset_community_status)();
};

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
// Large UI font for the options menu (Segoe UI Bold from Windows), or nullptr.
extern ImFont* g_menuFont;
}

namespace aurora::pcmenu {
// Draws the PC options menu (and the Options-screen prompt) for this frame; handles its input.
void draw(const AuroraRecompMenu* menu);
bool is_open();
void set_open(const AuroraRecompMenu* menu, bool open);
}  // namespace aurora::pcmenu

