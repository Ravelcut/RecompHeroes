#pragma once

#include <SDL3/SDL_keyboard.h>
#include <array>
#include <atomic>
#include <mutex>
#include <string>

namespace key_prompt {
// Fixed legends (layout independent): nullptr for the keys whose legend comes from the layout.
inline const char* fixed_name(int sc) {
  switch (sc) {
  case SDL_SCANCODE_ESCAPE: return "Esc";
  case SDL_SCANCODE_RETURN: return "Enter";
  case SDL_SCANCODE_SPACE: return "Space";
  case SDL_SCANCODE_TAB: return "Tab";
  case SDL_SCANCODE_BACKSPACE: return "Backspace";
  case SDL_SCANCODE_CAPSLOCK: return "Caps";
  case SDL_SCANCODE_LSHIFT: return "Shift";
  case SDL_SCANCODE_LCTRL: return "Ctrl";
  case SDL_SCANCODE_LALT: return "Alt";
  case SDL_SCANCODE_RALT: return "AltGr";
  case SDL_SCANCODE_LGUI: return "Win";
  case SDL_SCANCODE_APPLICATION: return "Menu";
  case SDL_SCANCODE_INSERT: return "Ins";
  case SDL_SCANCODE_DELETE: return "Del";
  case SDL_SCANCODE_HOME: return "Home";
  case SDL_SCANCODE_END: return "End";
  case SDL_SCANCODE_PAGEUP: return "PgUp";
  case SDL_SCANCODE_PAGEDOWN: return "PgDn";
  case SDL_SCANCODE_PRINTSCREEN: return "PrtSc";
  case SDL_SCANCODE_SCROLLLOCK: return "ScrLk";
  case SDL_SCANCODE_PAUSE: return "Pause";
  case SDL_SCANCODE_NUMLOCKCLEAR: return "NumLk";
  case SDL_SCANCODE_UP: return "Up";
  case SDL_SCANCODE_DOWN: return "Down";
  case SDL_SCANCODE_LEFT: return "Left";
  case SDL_SCANCODE_RIGHT: return "Right";
  case SDL_SCANCODE_RSHIFT: return "RShift";
  case SDL_SCANCODE_RCTRL: return "RCtrl";
  case SDL_SCANCODE_RGUI: return "RWin";
  case SDL_SCANCODE_KP_DIVIDE: return "NumDiv";
  case SDL_SCANCODE_KP_MULTIPLY: return "NumMul";
  case SDL_SCANCODE_KP_MINUS: return "NumMinus";
  case SDL_SCANCODE_KP_PLUS: return "NumPlus";
  case SDL_SCANCODE_KP_PERIOD: return "NumDot";
  case SDL_SCANCODE_KP_COMMA: return "NumComma";
  case SDL_SCANCODE_KP_EQUALS: return "NumEqual";
  case SDL_SCANCODE_KP_ENTER: return "NumEnter";
  case SDL_SCANCODE_MENU: return "Menu";
  case SDL_SCANCODE_KP_0: return "Num0";
  case SDL_SCANCODE_KP_1: return "Num1";
  case SDL_SCANCODE_KP_2: return "Num2";
  case SDL_SCANCODE_KP_3: return "Num3";
  case SDL_SCANCODE_KP_4: return "Num4";
  case SDL_SCANCODE_KP_5: return "Num5";
  case SDL_SCANCODE_KP_6: return "Num6";
  case SDL_SCANCODE_KP_7: return "Num7";
  case SDL_SCANCODE_KP_8: return "Num8";
  case SDL_SCANCODE_KP_9: return "Num9";
  case SDL_SCANCODE_F1: return "F1";
  case SDL_SCANCODE_F2: return "F2";
  case SDL_SCANCODE_F3: return "F3";
  case SDL_SCANCODE_F4: return "F4";
  case SDL_SCANCODE_F5: return "F5";
  case SDL_SCANCODE_F6: return "F6";
  case SDL_SCANCODE_F7: return "F7";
  case SDL_SCANCODE_F8: return "F8";
  case SDL_SCANCODE_F9: return "F9";
  case SDL_SCANCODE_F10: return "F10";
  case SDL_SCANCODE_F11: return "F11";
  case SDL_SCANCODE_F12: return "F12";
  case SDL_SCANCODE_F13: return "F13";
  case SDL_SCANCODE_F14: return "F14";
  case SDL_SCANCODE_F15: return "F15";
  case SDL_SCANCODE_F16: return "F16";
  case SDL_SCANCODE_F17: return "F17";
  case SDL_SCANCODE_F18: return "F18";
  case SDL_SCANCODE_F19: return "F19";
  case SDL_SCANCODE_F20: return "F20";
  case SDL_SCANCODE_F21: return "F21";
  case SDL_SCANCODE_F22: return "F22";
  case SDL_SCANCODE_F23: return "F23";
  case SDL_SCANCODE_F24: return "F24";
  default: return nullptr;
  }
}

// Bindings remain physical scancodes. Only the displayed legend follows the layout.
// SDL's keymap is not thread safe: only the thread that pumps SDL events calls this (refresh).
inline std::string label_now(int sc) {
  if (const char* n = fixed_name(sc))
    return n;
  if (sc <= 0 || sc >= SDL_SCANCODE_COUNT)
    return "?";
  const auto scan = static_cast<SDL_Scancode>(sc);
  auto cp = SDL_GetKeyFromScancode(scan, SDL_KMOD_NONE, false);
  if (cp >= 0x21 && cp <= 0x10ffff) {
    if ((cp >= 'a' && cp <= 'z') || (cp >= 0xe0 && cp <= 0xfe && cp != 0xf7))
      cp -= 32;
    char buf[5]{};
    SDL_UCS4ToUTF8(cp, buf);
    return buf;
  }
  const char* name = SDL_GetScancodeName(scan);
  return name && *name ? name : "SC" + std::to_string(sc);
}

// Every legend, built on the SDL event thread (window.cpp: first poll and SDL_EVENT_KEYMAP_CHANGED)
// and read from any thread (HUD textures on the render / present threads, PC menu, Co-op panel).
namespace detail {
inline std::mutex g_mutex;
inline std::array<std::string, SDL_SCANCODE_COUNT> g_labels;
inline bool g_ready = false;
inline std::atomic<unsigned> g_generation{0};
}  // namespace detail

inline void refresh() {
  std::array<std::string, SDL_SCANCODE_COUNT> fresh;
  for (int sc = 1; sc < SDL_SCANCODE_COUNT; ++sc)
    fresh[sc] = label_now(sc);
  {
    std::lock_guard lock{detail::g_mutex};
    if (detail::g_ready && fresh == detail::g_labels)
      return;
    detail::g_labels.swap(fresh);
    detail::g_ready = true;
  }
  detail::g_generation.fetch_add(1);
}

// Changes whenever the legends do (keyboard layout switched).
inline unsigned generation() { return detail::g_generation.load(); }

inline std::string label(int sc) {
  if (sc <= 0 || sc >= SDL_SCANCODE_COUNT)
    return "?";
  {
    std::lock_guard lock{detail::g_mutex};
    if (detail::g_ready)
      return detail::g_labels[sc];
  }
  const char* n = fixed_name(sc);  // before the first refresh: no keymap access from this thread
  return n ? n : "?";
}

// Encode punctuation and international keys without using literal filename characters.
inline std::string art(const std::string& text) {
  const char* p = text.c_str();
  const auto cp = SDL_StepUTF8(&p, nullptr);
  std::string name = "btn_kb_hud_";
  if (!*p && !(cp >= 'A' && cp <= 'Z') && !(cp >= '0' && cp <= '9'))
    return name + "u" + std::to_string(cp);
  for (char c : text) {
    if (c >= 'A' && c <= 'Z')
      c += 32;
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
      name += c;
    else if (c != ' ')
      name += "_" + std::to_string(static_cast<unsigned char>(c));
  }
  return name;
}
}  // namespace key_prompt
