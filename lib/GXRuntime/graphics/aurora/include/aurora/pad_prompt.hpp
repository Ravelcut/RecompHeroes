#pragma once

#include <atomic>
#include <mutex>
#include <SDL3/SDL_gamepad.h>
#include <dolphin/pad.h>

// Shared with PADRead, controller hotplug and PADSetUserButtonMapping.
// A pointer returned by PADGet*Mappings is only valid while this lock is held.
namespace aurora::input {
extern std::recursive_mutex g_GameControllersMutex;
}

namespace pad_prompt {
// Bumped whenever Controles applies a new controller mapping or key bindings: the game's
// button prompts (runtime button_icons.cpp) are redrawn at once.
inline std::atomic<unsigned> g_bindings_generation{0};

// Axes describe movement. SDL stick buttons are clicks, even on Xbox.
inline const char* stick_axis(int style, bool left) {
  if (style == 1)
    return left ? "btn_gc_stick" : "btn_gc_cstick";
  if (style == 3)
    return left ? "btn_ps_ls" : "btn_ps_rs";
  return left ? "btn_xb_ls" : "btn_xb_rs";
}

// The art of a controller input in the prompt style (1 GameCube, 2 Xbox, 3 PlayStation).
inline const char* pad_art(int style, u32 native) {
  const bool gc = style == 1, ps = style == 3;
  switch (native) {
  case SDL_GAMEPAD_BUTTON_SOUTH: return gc ? "btn_gc_a" : ps ? "btn_ps_cross" : "btn_xb_a";
  case SDL_GAMEPAD_BUTTON_WEST: return gc ? "btn_gc_b" : ps ? "btn_ps_square" : "btn_xb_x";
  case SDL_GAMEPAD_BUTTON_EAST: return gc ? "btn_gc_x" : ps ? "btn_ps_circle" : "btn_xb_b";
  case SDL_GAMEPAD_BUTTON_NORTH: return gc ? "btn_gc_y" : ps ? "btn_ps_triangle" : "btn_xb_y";
  case SDL_GAMEPAD_BUTTON_START: return gc ? "btn_gc_start" : ps ? "btn_ps_options" : "btn_xb_menu";
  case SDL_GAMEPAD_BUTTON_BACK: return ps ? "btn_ps_share" : "btn_xb_view";
  case SDL_GAMEPAD_BUTTON_LEFT_STICK: return ps ? "btn_ps_l3" : "btn_xb_l3";
  case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return ps ? "btn_ps_r3" : "btn_xb_r3";
  case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ps ? "btn_ps_l1" : "btn_xb_lb";
  case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return gc ? "btn_gc_z" : ps ? "btn_ps_r1" : "btn_xb_rb";  // GC: Z
  case PAD_NATIVE_TRIGGER_LEFT: return gc ? "btn_gc_l" : ps ? "btn_ps_l2" : "btn_xb_lt";
  case PAD_NATIVE_TRIGGER_RIGHT: return gc ? "btn_gc_r" : ps ? "btn_ps_r2" : "btn_xb_rt";
  case SDL_GAMEPAD_BUTTON_DPAD_UP: return gc ? "btn_gc_dpad_up" : "btn_dpad_up";
  case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return gc ? "btn_gc_dpad_down" : "btn_dpad_down";
  case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return gc ? "btn_gc_dpad_left" : "btn_dpad_left";
  case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return gc ? "btn_gc_dpad_right" : "btn_dpad_right";
  case SDL_GAMEPAD_BUTTON_MISC2: return "btn_aux_m2";
  case SDL_GAMEPAD_BUTTON_MISC3: return "btn_aux_m3";
  case SDL_GAMEPAD_BUTTON_MISC4: return "btn_aux_m4";
  case SDL_GAMEPAD_BUTTON_MISC5: return "btn_aux_m5";
  case SDL_GAMEPAD_BUTTON_MISC6: return "btn_aux_m6";
  case SDL_GAMEPAD_BUTTON_MISC1: return "btn_aux_m1";
  case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1: return "btn_aux_p1";
  case SDL_GAMEPAD_BUTTON_LEFT_PADDLE1: return "btn_aux_p2";
  case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2: return "btn_aux_p3";
  case SDL_GAMEPAD_BUTTON_LEFT_PADDLE2: return "btn_aux_p4";
  case SDL_GAMEPAD_BUTTON_TOUCHPAD: return "btn_aux_touch";
  default: return "btn_aux_none";
  }
}
}  // namespace pad_prompt
