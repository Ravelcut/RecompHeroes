// ---- 2P mode: who is who (included by pc_menu.cpp, inside its namespace) ----
// The panel at the bottom of the game's 2P mode list: player 1 (the 2P team select's red 1J arrow)
// and player 2 (blue 2J) with the controller (black, white rim, its number by connection order) or
// keyboard each one plays with, and on the right the east face button (PS circle, Xbox B, GameCube X,
// keyboard: the key of GameCube X) that opens the Co-op settings: the PC menu's frame with its own
// title, where player 1 and then player 2 press START on their controller (or the keyboard's START
// key, Enter) to take it. The runtime (coop.cpp) follows the game, publishes the devices every frame
// and applies the assignment on the game thread.

std::mutex g_coopMutex;
AuroraCoopState g_coopState{};      // last published by the runtime
std::atomic<bool> g_coopMenu{false};  // the open menu is the Co-op one
bool g_coop = false;
std::atomic<bool> g_coopAssignReady{false};
int32_t g_coopAssign[2] = {-1, -1};  // device codes: 0 keyboard, -1 nobody, else a controller's SDL id

// Panel slide: on (rising from below, its parts one after the other) / off (all together, faster).
bool g_panelOn = false;
double g_panelT = -10.0;   // when it last turned on / off
float g_panelOffFrom = 0.f;  // progress when it turned off

// Claims: step 0 player 1, 1 player 2, 2 done (closes a moment later).
int g_coopStep = 0;
int32_t g_coopDev[2] = {-1, -1};
double g_coopStepT = 0.0, g_coopRejectT = -10.0;
bool g_coopPrev[5] = {};  // START held last frame: controllers 0..3 (by order), keyboard (4)
bool g_coopPrevX[5] = {};  // east button / X key held last frame (opening from the panel)
size_t g_coopTestNext = 0;  // SH_COOP test steps done

AuroraCoopState coop_state() {
  std::lock_guard lk{g_coopMutex};
  return g_coopState;
}

void open_menu(const AuroraRecompMenu* m);

// ---- Icons ----

float art(ImDrawList* dl, const char* name, ImVec2 c, float h, float a, bool measure = false);

// A capsule (two round ends) from a to b, radius r.
void capsule_seg(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, ImU32 col) {
  const float dx = b.x - a.x, dy = b.y - a.y, l = std::max(1e-3f, std::sqrt(dx * dx + dy * dy));
  const ImVec2 n(-dy / l * r, dx / l * r);
  dl->AddQuadFilled(ImVec2(a.x + n.x, a.y + n.y), ImVec2(b.x + n.x, b.y + n.y), ImVec2(b.x - n.x, b.y - n.y),
                    ImVec2(a.x - n.x, a.y - n.y), col);
  dl->AddCircleFilled(a, r, col, 24);
  dl->AddCircleFilled(b, r, col, 24);
}

// Controller: all black with a white rim, its number (1, 2: connection order) inside. Height h,
// centred at c; returns its width.
float pad_icon(ImDrawList* dl, ImVec2 c, float h, int num, float a, bool measure = false) {
  // Our art (menu/buttons/btn_pad_<n>.png); the drawn one until it loads.
  {
    char n[24];
    std::snprintf(n, sizeof n, "btn_pad_%d", std::clamp(num, 1, 4));
    if (const float w = art(dl, n, c, h, a, measure); w > 0.f)
      return w;
  }
  const float w = h * 1.5f;
  if (measure || a <= 0.f)
    return w;
  const float t = std::max(1.5f, h * 0.075f);
  auto shape = [&](float g, ImU32 col) {
    dl->AddRectFilled(ImVec2(c.x - w * 0.41f - g, c.y - h * 0.44f - g), ImVec2(c.x + w * 0.41f + g, c.y + h * 0.12f + g),
                      col, h * 0.24f + g);
    for (int s = -1; s <= 1; s += 2)
      capsule_seg(dl, ImVec2(c.x + s * w * 0.24f, c.y - h * 0.04f), ImVec2(c.x + s * w * 0.31f, c.y + h * 0.33f),
                  h * 0.16f + g, col);
  };
  shape(t, rgba(255, 255, 255, a));
  shape(0.f, rgba(0, 0, 0, a));
  char n[4];
  std::snprintf(n, sizeof n, "%d", num);
  // Bold: the digit stamped around itself in white.
  const float k = h * 0.50f / 18.f;
  text_ol(dl, ImVec2(c.x - text_w(n, k) * 0.5f, c.y - h * 0.16f - mid_off(k)), k, rgba(255, 255, 255, a), n,
          rgba(255, 255, 255, a));
  return w;
}

// Keyboard: the same black with a white rim, white keys.
float kb_icon(ImDrawList* dl, ImVec2 c, float h, float a, bool measure = false) {
  if (const float w = art(dl, "btn_keyboard", c, h * 0.82f, a, measure); w > 0.f)
    return w;
  const float w = h * 1.9f, bh = h * 0.86f;
  if (measure || a <= 0.f)
    return w;
  const float t = std::max(1.5f, h * 0.075f);
  const ImVec2 p0(c.x - w * 0.5f, c.y - bh * 0.5f), p1(c.x + w * 0.5f, c.y + bh * 0.5f);
  dl->AddRectFilled(ImVec2(p0.x - t, p0.y - t), ImVec2(p1.x + t, p1.y + t), rgba(255, 255, 255, a), h * 0.16f + t);
  dl->AddRectFilled(p0, p1, rgba(0, 0, 0, a), h * 0.16f);
  const float kx = w * 0.84f / 7.f, ky = bh * 0.78f / 3.f, gap = std::max(1.f, h * 0.05f);
  const ImU32 key = rgba(255, 255, 255, 0.9f * a);
  for (int row = 0; row < 3; ++row) {
    const float y = p0.y + bh * 0.11f + row * ky;
    if (row < 2) {
      const int nk = row == 0 ? 7 : 6;
      const float x0 = c.x - nk * kx * 0.5f;
      for (int i = 0; i < nk; ++i)
        dl->AddRectFilled(ImVec2(x0 + i * kx + gap * 0.5f, y + gap * 0.5f), ImVec2(x0 + (i + 1) * kx - gap * 0.5f, y + ky - gap * 0.5f),
                          key, gap);
    } else {
      dl->AddRectFilled(ImVec2(c.x - kx * 2.f, y + gap * 0.5f), ImVec2(c.x + kx * 2.f, y + ky - gap * 0.5f), key, gap);
    }
  }
  return w;
}

// Pad style (1 GameCube, 2 Xbox, 3 PlayStation) for the START label: the setting, else the first
// controller's kind (GameCube without any).
int pad_style(const AuroraRecompMenu& m, const AuroraCoopState& st, int k = 0) {
  const int s = m.button_style != nullptr ? *m.button_style : 0;
  if (s >= 1 && s <= 3)
    return s;
  switch (k < st.pads ? st.pad_type[k] : PAD_TYPE_UNKNOWN) {
  case PAD_TYPE_XBOX360:
  case PAD_TYPE_XBOXONE:
  case PAD_TYPE_STANDARD:
    return 2;
  case PAD_TYPE_PS3:
  case PAD_TYPE_PS4:
  case PAD_TYPE_PS5:
    return 3;
  default:
    return 1;
  }
}

// A key cap with its name (keys without our own art), height h centred at c; returns its width.
float key_cap(ImDrawList* dl, ImVec2 c, float h, const char* name, float a, bool measure = false) {
  const float k = h * 0.45f / 18.f;
  const float w = std::max(h, text_w(name, k) + h * 0.6f);
  if (!measure) {
    dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.5f), ImVec2(c.x + w * 0.5f, c.y + h * 0.5f),
                      rgba(150, 152, 160, a), h * 0.18f);
    dl->AddRectFilled(ImVec2(c.x - w * 0.5f + h * 0.06f, c.y - h * 0.5f + h * 0.05f),
                      ImVec2(c.x + w * 0.5f - h * 0.06f, c.y + h * 0.5f - h * 0.14f), rgba(238, 238, 242, a), h * 0.14f);
    text(dl, ImVec2(c.x - text_w(name, k) * 0.5f, c.y - h * 0.05f - mid_off(k)), k, rgba(30, 30, 36, a), name, false);
  }
  return w;
}

std::string key_name(int sc) {
  if (sc == SDL_SCANCODE_RETURN || sc <= 0)
    return "Enter";
  const char* n = SDL_GetScancodeName(static_cast<SDL_Scancode>(sc));
  return n != nullptr && *n ? n : "?";
}

// Button art by name, height h centred at c (our menu/buttons PNGs); 0 while it is not loaded.
float art(ImDrawList* dl, const char* name, ImVec2 c, float h, float a, bool measure) {
  const Tex& t = image(name);
  if (t.state != 2 || t.h <= 0.f)
    return 0.f;
  const float w = h * t.w / t.h;
  if (!measure)
    dl->AddImage(t.id, ImVec2(c.x - w * 0.5f, c.y - h * 0.5f), ImVec2(c.x + w * 0.5f, c.y + h * 0.5f), ImVec2(0, 0),
                 ImVec2(1, 1), rgba(255, 255, 255, a));
  return w;
}

// With "Back with East" (menu_east_back) an Xbox / PS pad's East is Back: the Co-op menu opens with
// West there (the game's X too, as East was: nothing on this screen).
bool coop_west(int style) { return g_eastBack && style >= 2; }

// The button that opens the Co-op menu: east face button (west, coop_west) or the key of GameCube X.
float east_icon(ImDrawList* dl, int style, int xkey, ImVec2 c, float h, float a, bool measure = false) {
  if (style == 0) {
    if (xkey == SDL_SCANCODE_U || xkey <= 0)
      if (const float w = art(dl, "btn_kb_u", c, h, a, measure); w > 0.f)
        return w;
    return key_cap(dl, c, h * 0.8f, key_name(xkey).c_str(), a, measure);
  }
  const bool west = coop_west(style);
  const char* n = style == 3 ? (west ? "btn_ps_square" : "btn_ps_circle")
                  : style == 2 ? (west ? "btn_xb_x" : "btn_xb_b")
                               : "btn_gc_x";
  if (const float w = art(dl, n, c, h, a, measure); w > 0.f)
    return w;
  return face_icon(dl, c, h * 0.45f, style, false, rgba(255, 255, 255, a), std::max(1.f, h * 0.06f), measure);
}

float start_icon(ImDrawList* dl, int style, ImVec2 c, float h, float a, bool measure = false) {
  const char* n = style == 3 ? "btn_ps_options" : style == 2 ? "btn_xb_menu" : "btn_gc_start";
  if (const float w = art(dl, n, c, h, a, measure); w > 0.f)
    return w;
  return key_cap(dl, c, h * 0.8f, style == 3 ? "OPTIONS" : style == 2 ? "MENU" : "START", a, measure);
}

float enter_icon(ImDrawList* dl, int skey, ImVec2 c, float h, float a, bool measure = false) {
  if (skey == SDL_SCANCODE_RETURN || skey <= 0)
    if (const float w = art(dl, "btn_kb_enter", c, h, a, measure); w > 0.f)
      return w;
  return key_cap(dl, c, h * 0.8f, key_name(skey).c_str(), a, measure);
}

const char* lang_dir() {
  static const char* const kDir[5] = {"E", "G", "F", "S", "I"};  // g_lang: en de fr es it
  return kDir[std::clamp(g_lang, 0, 4)];
}

// The 1J / 2J arrow (player 0 / 1), height h, its left edge at x, centred on cy; returns its width.
float arrow(ImDrawList* dl, int player, float x, float cy, float h, float a, bool measure = false) {
  const std::string n = std::string("coop_") + (player ? "2" : "1") + "p_" + lang_dir();
  const Tex& t = image(n.c_str());
  if (t.state == 2 && t.h > 0.f) {
    const float w = h * t.w / t.h;
    if (!measure)
      dl->AddImage(t.id, ImVec2(x, cy - h * 0.5f), ImVec2(x + w, cy + h * 0.5f), ImVec2(0, 0), ImVec2(1, 1),
                   rgba(255, 255, 255, a));
    return w;
  }
  // Without the disc's art: a flag in the player's colour with its number.
  const float w = h * 1.45f;
  if (!measure) {
    const ImU32 col = player ? rgba(30, 110, 255, a) : rgba(235, 20, 30, a);
    dl->PathLineTo(ImVec2(x, cy - h * 0.42f));
    dl->PathLineTo(ImVec2(x + w * 0.72f, cy - h * 0.42f));
    dl->PathLineTo(ImVec2(x + w, cy));
    dl->PathLineTo(ImVec2(x + w * 0.72f, cy + h * 0.42f));
    dl->PathLineTo(ImVec2(x, cy + h * 0.42f));
    dl->PathFillConvex(col);
    const char* l = player ? "2" : "1";
    const float k = h * 0.5f / 18.f;
    text(dl, ImVec2(x + w * 0.36f - text_w(l, k) * 0.5f, cy - mid_off(k)), k, rgba(255, 255, 255, a), l, false);
  }
  return w;
}

// Devices a port plays with: its controller (number by connection order) and / or the keyboard.
// Returns the width; draws from x on, centred on cy, icons of height h.
float port_devices(ImDrawList* dl, const AuroraCoopState& st, int port, float x, float cy, float h, float a,
                   bool measure = false) {
  float w = 0.f;
  const float gap = h * 0.25f;
  for (int k = 0; k < st.pads; ++k)
    if (st.pad_port[k] == port) {
      w += (w > 0.f ? gap : 0.f);
      const float iw = pad_icon(dl, ImVec2(), h, k + 1, a, true);
      if (!measure)
        pad_icon(dl, ImVec2(x + w + iw * 0.5f, cy), h, k + 1, a);
      w += iw;
    }
  if (st.kb_port == port) {
    w += (w > 0.f ? gap : 0.f);
    const float iw = kb_icon(dl, ImVec2(), h, a, true);
    if (!measure)
      kb_icon(dl, ImVec2(x + w + iw * 0.5f, cy), h, a);
    w += iw;
  }
  if (w <= 0.f) {  // nobody: a dash
    const float k = h * 0.6f / 18.f;
    if (!measure)
      text(dl, ImVec2(x, cy - mid_off(k)), k, rgba(255, 255, 255, 0.6f * a), "-", false);
    w = text_w("-", k);
  }
  return w;
}

// Code of a claimed device: 0 keyboard, else the controller's SDL id.
// Drawn from x on, centred on cy; returns its width.
float device_icon(ImDrawList* dl, const AuroraCoopState& st, int32_t dev, float x, float cy, float h, float a) {
  if (dev == 0) {
    const float w = kb_icon(dl, ImVec2(), h, a, true);
    return kb_icon(dl, ImVec2(x + w * 0.5f, cy), h, a);
  }
  for (int k = 0; k < st.pads; ++k)
    if (static_cast<int32_t>(st.pad_id[k]) == dev) {
      const float w = pad_icon(dl, ImVec2(), h, k + 1, a, true);
      return pad_icon(dl, ImVec2(x + w * 0.5f, cy), h, k + 1, a);
    }
  return 0.f;
}

std::string device_name(const AuroraCoopState& st, int32_t dev) {
  if (dev == 0)
    return T("Teclado");
  for (int k = 0; k < st.pads; ++k)
    if (static_cast<int32_t>(st.pad_id[k]) == dev) {
      char b[96];
      std::snprintf(b, sizeof b, "%s %d", T("Mando"), k + 1);
      return b;
    }
  return "-";
}

// The game picture's horizontal extent: the centred 4:3 area when the game (or its menus) is 4:3.
void picture_x(const AuroraRecompMenu& m, ImVec2 ds, float& x0, float& x1) {
  const bool four3 = (m.aspect != nullptr && *m.aspect == 0) || (m.menus_4x3 != nullptr && *m.menus_4x3) ||
                     ds.x / ds.y < 1.5f;
  const float w = four3 ? std::min(ds.x, ds.y * 4.f / 3.f) : ds.x;
  x0 = (ds.x - w) * 0.5f;
  x1 = x0 + w;
}

// The panel's and menu's art, asked for once a few seconds after start (decoded on the runtime's
// threads, uploaded here): entering the 2P menu reads nothing then.
void coop_preload(double now) {
  static bool s_done = false;
  if (s_done || now < 4.0 || g_assets.load() == nullptr)
    return;
  s_done = true;
  for (const char* n : {"btn_pad_1", "btn_pad_2", "btn_keyboard", "btn_ps_circle", "btn_xb_b", "btn_gc_x",
                        "btn_kb_u", "btn_ps_options", "btn_xb_menu", "btn_gc_start", "btn_kb_enter"})
    image(n);
  for (int p = 0; p < 2; ++p)
    image((std::string("coop_") + (p ? "2" : "1") + "p_" + lang_dir()).c_str());
}

// ---- Panel (menu closed) ----
void coop_panel(ImDrawList* dl, const AuroraRecompMenu& m, ImVec2 ds, double now) {
  coop_preload(now);
  const AuroraCoopState st = coop_state();
  if (st.panel != g_panelOn) {
    if (!st.panel) {
      // progress where it stands now, so a quick on / off does not jump
      const float e = clamp01(static_cast<float>(now - g_panelT) / 0.42f);
      g_panelOffFrom = e;
    }
    g_panelOn = st.panel;
    g_panelT = now;
  }
  const float tt = static_cast<float>(now - g_panelT);
  auto prog = [&](float delay) {
    if (g_panelOn)
      return ease_out((tt - delay) / 0.30f);
    return g_panelOffFrom * (1.f - clamp01(tt / 0.18f));
  };
  if (!g_panelOn && prog(0.f) <= 0.f)
    return;

  // Last device used decides the prompt's look, as in the menu.
  for (int k = ImGuiKey_GamepadStart; k <= ImGuiKey_GamepadRStickDown; ++k)
    if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(k), false))
      g_pad = true;
  for (int k = ImGuiKey_Tab; k < ImGuiKey_GamepadStart; ++k)
    if (k < ImGuiKey_MouseLeft && ImGui::IsKeyPressed(static_cast<ImGuiKey>(k), false))
      g_pad = false;
  if (st.pads == 0)
    g_pad = false;

  float x0 = 0.f, x1 = ds.x;
  picture_x(m, ds, x0, x1);
  const float s = ds.y / 1080.f;
  const float cy0 = ds.y - 74.f * s;  // centre line of the panel
  const float ph = 82.f * s, pad = 16.f * s, rise = 170.f * s;
  const float arrowH = 66.f * s, iconH = 54.f * s;

  auto pill_bg = [&](ImVec2 a, ImVec2 b, float al) {
    dl->AddRectFilled(ImVec2(a.x + 3.f * s, a.y + 4.f * s), ImVec2(b.x + 3.f * s, b.y + 4.f * s), rgba(0, 0, 0, 0.25f * al),
                      (b.y - a.y) * 0.5f);
    dl->AddRectFilled(a, b, rgba(0, 0, 12, 0.55f * al), (b.y - a.y) * 0.5f);
    dl->AddRect(a, b, rgba(255, 255, 255, 0.35f * al), (b.y - a.y) * 0.5f, 0, 2.f * s);
  };

  float x = x0 + 48.f * s;
  for (int p = 0; p < 2; ++p) {
    const float e = prog(0.07f * p);
    if (e <= 0.f) {
      x += 0.f;
      continue;
    }
    const float cy = cy0 + rise * (1.f - e);
    const float aw = arrow(dl, p, 0.f, 0.f, arrowH, 1.f, true);
    const float dw = port_devices(dl, st, p, 0.f, 0.f, iconH, 1.f, true);
    const float w = pad + aw + 14.f * s + dw + pad + 8.f * s;
    pill_bg(ImVec2(x, cy - ph * 0.5f), ImVec2(x + w, cy + ph * 0.5f), 1.f);
    arrow(dl, p, x + pad * 0.6f, cy, arrowH, 1.f);
    port_devices(dl, st, p, x + pad * 0.6f + aw + 14.f * s, cy, iconH, 1.f);
    x += w + 26.f * s;
  }
  // Right: [Co-op settings][button]
  {
    const float e = prog(0.14f);
    if (e > 0.f) {
      const float cy = cy0 + rise * (1.f - e);
      const int style = g_pad ? pad_style(m, st) : 0;
      const char* lab = T("Opciones Co-op");
      const float k = 1.25f * s;
      const float ih = 52.f * s;
      const float iw = east_icon(dl, style, st.x_key, ImVec2(), ih, 1.f, true);
      const float w = pad + text_w(lab, k) + 14.f * s + iw + pad * 0.7f;
      const float xr = x1 - 48.f * s;
      const ImVec2 a(xr - w, cy - ph * 0.5f), b(xr, cy + ph * 0.5f);
      pill_bg(a, b, 1.f);
      text(dl, ImVec2(a.x + pad, cy - mid_off(k)), k, rgba(255, 255, 255, 1.f), lab);
      east_icon(dl, style, st.x_key, ImVec2(b.x - pad * 0.7f - iw * 0.5f, cy), ih, 1.f);
    }
  }
}

// Opening from the panel: the east face button on any controller (west, coop_west), or the
// keyboard's GameCube X key.
bool coop_open_pressed(const AuroraRecompMenu& m, const AuroraCoopState& st) {
  bool any = false;
  for (int k = 0; k < 4; ++k) {
    bool held = false;
    if (k < st.pads)
      if (SDL_Gamepad* g = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(st.pad_id[k])); g != nullptr)
        held = SDL_GetGamepadButton(g, coop_west(pad_style(m, st, k)) ? SDL_GAMEPAD_BUTTON_WEST
                                                                       : SDL_GAMEPAD_BUTTON_EAST);
    any |= held && !g_coopPrevX[k];
    g_coopPrevX[k] = held;
  }
  const bool* keys = SDL_GetKeyboardState(nullptr);
  const int sc = st.x_key > 0 ? st.x_key : SDL_SCANCODE_U;
  const bool held = st.kb_port >= 0 && keys != nullptr && keys[sc];
  any |= held && !g_coopPrevX[4];
  g_coopPrevX[4] = held;
  return any;
}

void coop_begin(const AuroraRecompMenu* mp, double now) {
  g_coop = true;
  g_coopMenu = true;
  g_coopStep = 0;
  g_coopDev[0] = g_coopDev[1] = -1;
  g_coopStepT = now;
  g_coopRejectT = -10.0;
  // Held keys are not presses.
  const AuroraCoopState st = coop_state();
  for (int k = 0; k < 4; ++k) {
    g_coopPrev[k] = false;
    if (k < st.pads)
      if (SDL_Gamepad* g = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(st.pad_id[k])); g != nullptr)
        g_coopPrev[k] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_START);
  }
  const bool* keys = SDL_GetKeyboardState(nullptr);
  g_coopPrev[4] = keys != nullptr && (keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER] ||
                                      (st.start_key > 0 && keys[st.start_key]));
  g_catTarget = 0;
  g_row = 0;
  g_confirmArmed = false;
  open_menu(mp);
  snd(2);
}

// Test hook: SH_COOP="16:open;18:k;19.5:1" opens the Co-op menu (while the 2P panel is up) and claims
// devices at those seconds (ImGui clock): k the keyboard, 1..4 a controller by connection order.
// Returns the device code claimed this frame, or -2.
int32_t coop_test(const AuroraRecompMenu* mp, const AuroraCoopState& st, double now, bool* open) {
  static const char* spec = std::getenv("SH_COOP");
  if (spec == nullptr)
    return -2;
  std::string all(spec);
  size_t pos = 0, idx = 0;
  while (pos < all.size()) {
    size_t end = all.find(';', pos);
    if (end == std::string::npos)
      end = all.size();
    const std::string item = all.substr(pos, end - pos);
    pos = end + 1;
    if (idx++ < g_coopTestNext)
      continue;
    const size_t colon = item.find(':');
    if (colon == std::string::npos || now < std::atof(item.c_str()))
      return -2;
    const std::string what = item.substr(colon + 1);
    if (what == "open" && !st.panel)
      return -2;  // waits for the panel
    ++g_coopTestNext;
    if (what == "open") {
      *open = true;
      return -2;
    }
    if (what == "k")
      return 0;
    const int k = std::atoi(what.c_str()) - 1;
    return k >= 0 && k < st.pads ? static_cast<int32_t>(st.pad_id[k]) : -2;
  }
  (void)mp;
  return -2;
}

// ---- The open Co-op menu: input (claims, back) ----
void coop_input(const AuroraRecompMenu* mp, double now, const std::function<void()>& start_close) {
  const AuroraCoopState st = coop_state();
  bool openDummy = false;
  int32_t claim = coop_test(mp, st, now, &openDummy);
  // START on a controller (by order) or the keyboard's START key.
  for (int k = 0; k < 4; ++k) {
    bool held = false;
    if (k < st.pads)
      if (SDL_Gamepad* g = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(st.pad_id[k])); g != nullptr)
        held = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_START);
    if (held && !g_coopPrev[k] && claim == -2)
      claim = static_cast<int32_t>(st.pad_id[k]);
    g_coopPrev[k] = held;
  }
  {
    const bool* keys = SDL_GetKeyboardState(nullptr);
    const bool held = keys != nullptr && (keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER] ||
                                          (st.start_key > 0 && keys[st.start_key]));
    if (held && !g_coopPrev[4] && claim == -2)
      claim = 0;
    g_coopPrev[4] = held;
  }
  if (g_coopStep >= 2) {
    if (now - g_coopStepT > 0.9)
      set_open(mp, false);
    return;
  }
  if (pressed({ImGuiKey_Escape, pad_back_key(), ImGuiKey_Backspace, ImGuiKey_F1,
               ImGuiKey_GamepadBack},
              false)) {
    start_close();  // nothing changes
    return;
  }
  if (claim == -2)
    return;
  if (g_coopStep == 1 && claim == g_coopDev[0]) {
    g_coopRejectT = now;  // already player 1's
    snd(1);
    return;
  }
  g_coopDev[g_coopStep] = claim;
  snd(2);
  const int devices = st.pads + (st.kb_port >= 0 ? 1 : 0);
  g_coopStep = g_coopStep == 0 && devices >= 2 ? 1 : 2;
  g_coopStepT = now;
  if (g_coopStep == 2) {
    g_coopAssign[0] = g_coopDev[0];
    g_coopAssign[1] = g_coopDev[1];
    g_coopAssignReady = true;
  }
}

// ---- The open Co-op menu: body (two rows, J1 and J2) ----
void coop_body(ImDrawList* dl, const AuroraRecompMenu& m, const Layout& L, double now, float cA) {
  const AuroraCoopState st = coop_state();
  auto P = [&](float x, float y) { return ImVec2(L.o.x + x * L.s, L.o.y + y * L.s); };
  const float s = L.s;
  const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(now) * 5.f);
  const float xa = L.narrow ? 110.f : 367.f, xb = L.narrow ? 1330.f : 1553.f;
  const int style = pad_style(m, st);
  for (int p = 0; p < 2; ++p) {
    const float e = ease_out(static_cast<float>(now - g_openTime - 0.12 - 0.06 * p) / 0.28f);
    const float a = cA * e;
    if (a <= 0.01f)
      continue;
    const float y0 = 330.f + p * 190.f + 24.f * (1.f - e), y1 = y0 + 160.f;
    const float cy = (y0 + y1) * 0.5f;
    const bool active = g_coopStep == p;
    const ImVec2 ra = P(xa, y0), rb = P(xb, y1);
    dl->AddRectFilled(ra + ImVec2(5.f * s, 7.f * s), rb + ImVec2(5.f * s, 7.f * s), rgba(0, 0, 0, 0.3f * a), 26.f * s);
    dl->AddRectFilled(ra, rb, active ? rgba(40, 90, 210, (0.42f + 0.08f * pulse) * a) : rgba(0, 0, 12, 0.5f * a), 26.f * s);
    dl->AddRect(ra, rb, active ? rgba(255, 205, 40, (0.65f + 0.35f * pulse) * a) : rgba(255, 255, 255, 0.3f * a), 26.f * s,
                0, (active ? 4.f : 2.f) * s);
    float x = P(xa + 36.f, 0).x;
    x += arrow(dl, p, x, P(0, cy).y, 96.f * s, a) + 40.f * s;
    const float k = 1.7f * s;
    const int32_t dev = g_coopDev[p];
    float shake = 0.f;
    if (active && now - g_coopRejectT < 0.3)
      shake = std::sin(static_cast<float>(now - g_coopRejectT) * 60.f) * 8.f * s * (1.f - static_cast<float>(now - g_coopRejectT) / 0.3f);
    if (dev != -1) {
      // Taken: its icon and name.
      const float ih = 74.f * s;
      const float w = device_icon(dl, st, dev, x, P(0, cy).y, ih, a);
      x += w + 34.f * s;
      const std::string n = device_name(st, dev);
      text(dl, ImVec2(x, P(0, cy).y - mid_off(k)), k, rgba(255, 255, 255, a), n.c_str());
    } else if (active) {
      // "Press [START] or [Enter]"
      const float al = a * (0.7f + 0.3f * pulse);
      x += shake;
      const char* press = T("Pulsa");
      text_ol(dl, ImVec2(x, P(0, cy).y - mid_off(k)), k, rgba(255, 255, 255, al), press, rgba(255, 205, 40, al));
      x += text_w(press, k) + 24.f * s;
      const float bh = 64.f * s;
      if (st.pads > 0) {
        const float w = start_icon(dl, style, ImVec2(), bh, al, true);
        start_icon(dl, style, ImVec2(x + w * 0.5f, P(0, cy).y), bh, al);
        x += w + 20.f * s;
        if (st.kb_port >= 0) {
          const char* o = T("o");
          text(dl, ImVec2(x, P(0, cy).y - mid_off(k)), k, rgba(255, 255, 255, al), o);
          x += text_w(o, k) + 20.f * s;
        }
      }
      if (st.kb_port >= 0) {
        const float w = enter_icon(dl, st.start_key, ImVec2(), bh, al, true);
        enter_icon(dl, st.start_key, ImVec2(x + w * 0.5f, P(0, cy).y), bh, al);
      }
    } else {
      // Waiting for player 1: what this player has now, dimmed.
      port_devices(dl, st, p, x, P(0, cy).y, 60.f * s, 0.45f * a);
    }
  }
  // Note under the rows.
  {
    const char* note = g_coopStep >= 2 ? T("¡Listo!") : T("Cada jugador pulsa [START] en su mando, o [ENTER] en el teclado.");
    const float k = 1.3f * s;
    const float tw = rich_w(note, k);
    rich_text(dl, ImVec2((P(xa, 0).x + P(xb, 0).x - tw) * 0.5f, P(0, 742.f).y), k, rgba(225, 232, 255, 0.92f * cA), note);
  }
}
