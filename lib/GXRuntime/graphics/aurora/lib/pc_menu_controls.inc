// ---- Controles: the player's remap of the controller and the keyboard (PC menu category) ----
// One row per game action, with a controller cell and a keyboard cell (as Zelda64Recomp and other
// recompilations do). A on a cell waits for the new button or key ("Pulsa..."); Esc or 5 s cancel;
// a button or key already used by another action swaps with it. Saved in SonicHeroes.ini as
// controls_pad / controls_keys ("id=name|...", ';' starts an ini comment), empty = the defaults. One controller mapping for every
// controller (pad.cpp PADSetUserButtonMapping); the keyboard on the port that has it (keyboard_player).

namespace ctl {

struct Action {
  const char* id;    // ini name
  const char* name;  // Spanish label (T)
  PADButton btn;     // GameCube button (0: a stick direction)
  int axis;          // PAD_AXIS_* for the keyboard, -1 none
  int defKey;        // default SDL scancode (aurora_input.cpp)
};
// Sonic Heroes on GameCube: A jump, B action, X / Y formation change (clockwise / counter-clockwise),
// Z Team Blast, L / R rotate the camera, START pause, stick moves, C-stick looks around.
constexpr Action kActions[] = {
    {"a", "Saltar", PAD_BUTTON_A, -1, SDL_SCANCODE_J},
    {"b", "Acción", PAD_BUTTON_B, -1, SDL_SCANCODE_K},
    {"x", "Formación siguiente", PAD_BUTTON_X, -1, SDL_SCANCODE_U},
    {"y", "Formación anterior", PAD_BUTTON_Y, -1, SDL_SCANCODE_I},
    {"z", "Team Blast", PAD_TRIGGER_Z, -1, SDL_SCANCODE_Q},
    {"l", "Girar cámara a la izquierda", PAD_TRIGGER_L, PAD_AXIS_TRIGGER_L, SDL_SCANCODE_E},
    {"r", "Girar cámara a la derecha", PAD_TRIGGER_R, PAD_AXIS_TRIGGER_R, SDL_SCANCODE_R},
    {"start", "Pausa", PAD_BUTTON_START, -1, SDL_SCANCODE_RETURN},
    {"up", "Mover adelante", 0, PAD_AXIS_LEFT_Y_POS, SDL_SCANCODE_W},
    {"down", "Mover atrás", 0, PAD_AXIS_LEFT_Y_NEG, SDL_SCANCODE_S},
    {"left", "Mover a la izquierda", 0, PAD_AXIS_LEFT_X_NEG, SDL_SCANCODE_A},
    {"right", "Mover a la derecha", 0, PAD_AXIS_LEFT_X_POS, SDL_SCANCODE_D},
    {"look_up", "Mirar arriba", 0, PAD_AXIS_RIGHT_Y_POS, SDL_SCANCODE_T},
    {"look_down", "Mirar abajo", 0, PAD_AXIS_RIGHT_Y_NEG, SDL_SCANCODE_G},
    {"look_left", "Mirar a la izquierda", 0, PAD_AXIS_RIGHT_X_NEG, SDL_SCANCODE_F},
    {"look_right", "Mirar a la derecha", 0, PAD_AXIS_RIGHT_X_POS, SDL_SCANCODE_H},
    {"dup", "Cruceta arriba", PAD_BUTTON_UP, -1, SDL_SCANCODE_UP},
    {"ddown", "Cruceta abajo", PAD_BUTTON_DOWN, -1, SDL_SCANCODE_DOWN},
    {"dleft", "Cruceta izquierda", PAD_BUTTON_LEFT, -1, SDL_SCANCODE_LEFT},
    {"dright", "Cruceta derecha", PAD_BUTTON_RIGHT, -1, SDL_SCANCODE_RIGHT},
};
constexpr int kN = static_cast<int>(sizeof(kActions) / sizeof(kActions[0]));
constexpr u32 kNone = PAD_NATIVE_BUTTON_INVALID;
bool pad_action(int i) { return kActions[i].btn != 0; }
int count() { return kN; }
const char* action_name(int i) { return kActions[i].name; }

// Native controller inputs by ini name.
constexpr std::pair<u32, const char*> kNative[] = {
    {SDL_GAMEPAD_BUTTON_SOUTH, "south"},          {SDL_GAMEPAD_BUTTON_EAST, "east"},
    {SDL_GAMEPAD_BUTTON_WEST, "west"},            {SDL_GAMEPAD_BUTTON_NORTH, "north"},
    {SDL_GAMEPAD_BUTTON_BACK, "back"},            {SDL_GAMEPAD_BUTTON_START, "start"},
    {SDL_GAMEPAD_BUTTON_LEFT_STICK, "lstick"},    {SDL_GAMEPAD_BUTTON_RIGHT_STICK, "rstick"},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, "lb"},     {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, "rb"},
    {SDL_GAMEPAD_BUTTON_DPAD_UP, "dup"},          {SDL_GAMEPAD_BUTTON_DPAD_DOWN, "ddown"},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, "dleft"},      {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, "dright"},
    {SDL_GAMEPAD_BUTTON_MISC1, "misc1"},          {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, "rpaddle1"},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, "lpaddle1"}, {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, "rpaddle2"},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, "lpaddle2"}, {SDL_GAMEPAD_BUTTON_TOUCHPAD, "touchpad"},
    {PAD_NATIVE_TRIGGER_LEFT, "lt"},              {PAD_NATIVE_TRIGGER_RIGHT, "rt"},
    {kNone, "none"},
};

u32 g_pad[kN];      // native input per action (pad actions only)
int g_key[kN];      // SDL scancode per action, PAD_KEY_INVALID none
bool g_padCustom = false, g_keyCustom = false;
bool g_loaded = false;
std::string g_padIni, g_keyIni;  // what was last loaded / saved

// Capture ("Pulsa...").
bool g_cap = false;
int g_capRow = 0, g_capCol = 0;  // action, 0 controller / 1 keyboard
bool g_capArmed = false;         // everything released since it began
double g_capT = 0.0, g_capEndT = -10.0, g_flashT = -10.0;
int g_flashRow = -1, g_flashCol = 0;
int g_col = 0;  // selected cell of the rows: 0 controller, 1 keyboard

void pad_defaults(u32 out[kN]) {
  PADButtonMapping m[PAD_BUTTON_COUNT];
  PADGetDefaultButtonMappingForIndex(0, m);
  for (int i = 0; i < kN; ++i) {
    out[i] = kNone;
    for (const auto& b : m)
      if (pad_action(i) && b.padButton == kActions[i].btn)
        out[i] = b.nativeButton;
  }
}

std::string trim(std::string s) {
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
    s.pop_back();
  size_t a = 0;
  while (a < s.size() && (s[a] == ' ' || s[a] == '\t'))
    ++a;
  return s.substr(a);
}

// "id=name|id=name": calls f(action, name) for the known ids.
template <typename F>
void parse(const char* text, F&& f) {
  const std::string s = text != nullptr ? text : "";
  size_t pos = 0;
  while (pos < s.size()) {
    size_t end = s.find('|', pos);
    if (end == std::string::npos)
      end = s.size();
    const std::string item = s.substr(pos, end - pos);
    pos = end + 1;
    const size_t eq = item.find('=');
    if (eq == std::string::npos)
      continue;
    const std::string id = trim(item.substr(0, eq)), name = trim(item.substr(eq + 1));
    for (int i = 0; i < kN; ++i)
      if (id == kActions[i].id)
        f(i, name);
  }
}

void load(const char* pad, const char* keys) {
  pad_defaults(g_pad);
  for (int i = 0; i < kN; ++i)
    g_key[i] = kActions[i].defKey;
  g_padCustom = pad != nullptr && *pad != 0;
  g_keyCustom = keys != nullptr && *keys != 0;
  if (g_padCustom)
    parse(pad, [](int i, const std::string& n) {
      if (!pad_action(i))
        return;
      for (const auto& [v, name] : kNative)
        if (n == name)
          g_pad[i] = v;
    });
  if (g_keyCustom)
    parse(keys, [](int i, const std::string& n) {
      if (n == "none") {
        g_key[i] = PAD_KEY_INVALID;
        return;
      }
      const SDL_Scancode sc = SDL_GetScancodeFromName(n.c_str());
      if (sc != SDL_SCANCODE_UNKNOWN)
        g_key[i] = static_cast<int>(sc);
    });
  g_padIni = pad != nullptr ? pad : "";
  g_keyIni = keys != nullptr ? keys : "";
  g_loaded = true;
}

std::string format_pad() {
  if (!g_padCustom)
    return "";
  std::string s;
  for (int i = 0; i < kN; ++i) {
    if (!pad_action(i))
      continue;
    const char* n = "none";
    for (const auto& [v, name] : kNative)
      if (v == g_pad[i])
        n = name;
    s += std::string(s.empty() ? "" : "|") + kActions[i].id + "=" + n;
  }
  return s;
}

std::string format_keys() {
  if (!g_keyCustom)
    return "";
  std::string s;
  for (int i = 0; i < kN; ++i) {
    const char* n = g_key[i] > 0 ? SDL_GetScancodeName(static_cast<SDL_Scancode>(g_key[i])) : "none";
    s += std::string(s.empty() ? "" : "|") + kActions[i].id + "=" + (n != nullptr && *n ? n : "none");
  }
  return s;
}

// Into aurora: the controller mapping for every controller, the keyboard on its port.
void apply() {
  if (g_padCustom) {
    PADButtonMapping m[PAD_BUTTON_COUNT];
    int n = 0;
    for (int i = 0; i < kN && n < PAD_BUTTON_COUNT; ++i)
      if (pad_action(i))
        m[n++] = {g_pad[i], kActions[i].btn};
    PADSetUserButtonMapping(n == PAD_BUTTON_COUNT ? m : nullptr);
  } else {
    PADButtonMapping cur[PAD_BUTTON_COUNT];
    if (PADGetUserButtonMapping(cur))
      PADSetUserButtonMapping(nullptr);
  }
  // Keyboard: aurora_input.cpp's order (buttons LEFT RIGHT DOWN UP Z R L A B X Y START).
  static constexpr PADButton kOrder[PAD_BUTTON_COUNT] = {PAD_BUTTON_LEFT, PAD_BUTTON_RIGHT, PAD_BUTTON_DOWN,
                                                         PAD_BUTTON_UP,   PAD_TRIGGER_Z,    PAD_TRIGGER_R,
                                                         PAD_TRIGGER_L,   PAD_BUTTON_A,     PAD_BUTTON_B,
                                                         PAD_BUTTON_X,    PAD_BUTTON_Y,     PAD_BUTTON_START};
  PADKeyButtonBinding kb[PAD_BUTTON_COUNT];
  for (int b = 0; b < PAD_BUTTON_COUNT; ++b) {
    kb[b] = {PAD_KEY_INVALID, kOrder[b]};
    for (int i = 0; i < kN; ++i)
      if (kActions[i].btn == kOrder[b])
        kb[b].scancode = g_key[i];
  }
  PADKeyAxisBinding ax[PAD_AXIS_COUNT];
  for (int a = 0; a < PAD_AXIS_COUNT; ++a) {
    ax[a] = {PAD_KEY_INVALID, static_cast<PADAxis>(a), 32767};
    for (int i = 0; i < kN; ++i)
      if (kActions[i].axis == a)
        ax[a].scancode = g_key[i];
  }
  u32 count = 0;
  int port = 0;
  for (int p = 0; p < 2; ++p)
    if (PADGetKeyButtonBindings(static_cast<u32>(p), &count) != nullptr) {
      port = p;
      break;
    }
  PADSetKeyButtonBindings(static_cast<u32>(port), kb);
  PADSetKeyAxisBindings(static_cast<u32>(port), ax);
  PADSetKeyboardActive(static_cast<u32>(port), TRUE);
}

// The menu's buffers (runtime SonicHeroes.ini), kControlsLen bytes each.
constexpr size_t kIniLen = 512;
void store(const AuroraRecompMenu& m) {
  g_padIni = format_pad();
  g_keyIni = format_keys();
  if (m.controls_pad != nullptr)
    SDL_strlcpy(m.controls_pad, g_padIni.c_str(), kIniLen);
  if (m.controls_keys != nullptr)
    SDL_strlcpy(m.controls_keys, g_keyIni.c_str(), kIniLen);
}

void sync(const AuroraRecompMenu& m) {
  if (m.controls_pad == nullptr)
    return;
  if (!g_loaded || g_padIni != m.controls_pad || g_keyIni != m.controls_keys)
    load(m.controls_pad, m.controls_keys);
}

// Gives action i the new input; one already used by another action swaps with it.
void assign(int i, int col, int value) {
  if (col == 0) {
    if (!g_padCustom) {  // the first change starts from the defaults shown
      pad_defaults(g_pad);
      g_padCustom = true;
    }
    const u32 v = static_cast<u32>(value);
    for (int j = 0; j < kN; ++j)
      if (j != i && pad_action(j) && g_pad[j] == v && v != kNone)
        g_pad[j] = g_pad[i];
    g_pad[i] = v;
  } else {
    g_keyCustom = true;
    for (int j = 0; j < kN; ++j)
      if (j != i && g_key[j] == value && value != PAD_KEY_INVALID)
        g_key[j] = g_key[i];
    g_key[i] = value;
  }
}

void reset(int which) {  // 1 controller, 2 keyboard
  if (which == 1) {
    g_padCustom = false;
    pad_defaults(g_pad);
  } else {
    g_keyCustom = false;
    for (int i = 0; i < kN; ++i)
      g_key[i] = kActions[i].defKey;
  }
}

void begin_capture(int row, int col, double now) {
  g_cap = true;
  g_capRow = row;
  g_capCol = col;
  g_capArmed = false;
  g_capT = now;
}

bool any_key_down(int* first) {
  int n = 0;
  const bool* keys = SDL_GetKeyboardState(&n);
  if (keys == nullptr)
    return false;
  for (int k = 4; k < n; ++k)  // past SDL_SCANCODE_UNKNOWN and the reserved codes
    if (keys[k]) {
      if (first != nullptr)
        *first = k;
      return true;
    }
  return false;
}

// One frame of the capture. Returns true when it ended this frame (assigned or cancelled), with
// *changed set when a binding changed.
bool capture_step(double now, bool* changed) {
  *changed = false;
  if (!g_cap)
    return false;
  const s32 pad = PADScanNativeInput();
  int key = -1;
  const bool keyDown = any_key_down(&key);
  if (!g_capArmed) {
    if (pad < 0 && !keyDown)
      g_capArmed = true;
    if (now - g_capT > 5.0) {
      g_cap = false;
      g_capEndT = now;
      return true;
    }
    return false;
  }
  auto end = [&] {
    g_cap = false;
    g_capEndT = now;
  };
  if (keyDown && key == SDL_SCANCODE_ESCAPE) {
    end();
    return true;
  }
  if (now - g_capT > 5.0) {
    end();
    return true;
  }
  if (g_capCol == 0) {
    if (keyDown) {  // a key while waiting for a controller button: cancel
      end();
      return true;
    }
    if (pad >= 0) {
      assign(g_capRow, 0, pad);
      *changed = true;
      g_flashRow = g_capRow, g_flashCol = 0, g_flashT = now;
      end();
      return true;
    }
  } else {
    if (pad >= 0) {
      end();
      return true;
    }
    if (keyDown) {
      assign(g_capRow, 1, key);
      *changed = true;
      g_flashRow = g_capRow, g_flashCol = 1, g_flashT = now;
      end();
      return true;
    }
  }
  return false;
}

// ---- Icons, in the flat style of the menu's button art (assets/pak/menu/buttons) ----
const ImU32 kBody = IM_COL32(34, 36, 44, 255), kRing = IM_COL32(12, 12, 16, 255);

ImU32 with_alpha(ImU32 c, float a) {
  const int al = static_cast<int>(((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.f, 1.f));
  return (c & ~IM_COL32_A_MASK) | (static_cast<ImU32>(al) << IM_COL32_A_SHIFT);
}

// Face button: dark disc with a black ring, the letter or the PlayStation shape in colour.
float face(ImDrawList* dl, ImVec2 c, float h, const char* letter, ImU32 col, int shape, float a, bool measure) {
  const float r = h * 0.5f;
  if (measure)
    return h;
  dl->AddCircleFilled(c, r, with_alpha(kRing, a), 40);
  dl->AddCircleFilled(c, r * 0.9f, with_alpha(kBody, a), 40);
  const ImU32 cc = with_alpha(col, a);
  const float th = std::max(2.f, h * 0.075f);
  switch (shape) {
  case 1: {  // cross
    const float d = r * 0.36f;
    dl->AddLine(ImVec2(c.x - d, c.y - d), ImVec2(c.x + d, c.y + d), cc, th);
    dl->AddLine(ImVec2(c.x - d, c.y + d), ImVec2(c.x + d, c.y - d), cc, th);
    break;
  }
  case 2:  // circle
    dl->AddCircle(c, r * 0.4f, cc, 32, th);
    break;
  case 3: {  // square
    const float d = r * 0.34f;
    dl->AddRect(ImVec2(c.x - d, c.y - d), ImVec2(c.x + d, c.y + d), cc, 0.f, 0, th);
    break;
  }
  case 4: {  // triangle
    const float d = r * 0.44f;
    dl->AddTriangle(ImVec2(c.x, c.y - d), ImVec2(c.x + d * 0.95f, c.y + d * 0.62f),
                    ImVec2(c.x - d * 0.95f, c.y + d * 0.62f), cc, th);
    break;
  }
  default: {
    const float k = h / 42.f;
    text(dl, ImVec2(c.x - text_w(letter, k) * 0.5f, c.y - mid_off(k)), k, cc, letter, false);
  }
  }
  return h;
}

// Shoulder / trigger / small button: a rounded dark pill with its label.
float pill(ImDrawList* dl, ImVec2 c, float h, const char* label, bool trigger, float a, bool measure) {
  const float k = h / 46.f;
  const float w = std::max(h * 1.45f, text_w(label, k) + h * 0.7f);
  if (measure)
    return w;
  const ImVec2 p0(c.x - w * 0.5f, c.y - h * 0.42f), p1(c.x + w * 0.5f, c.y + h * 0.42f);
  const float rr = trigger ? h * 0.42f : h * 0.22f;
  dl->AddRectFilled(p0, p1, with_alpha(kRing, a), rr);
  const float in = h * 0.05f;
  dl->AddRectFilled(ImVec2(p0.x + in, p0.y + in), ImVec2(p1.x - in, p1.y - in), with_alpha(kBody, a), rr - in);
  text(dl, ImVec2(c.x - text_w(label, k) * 0.5f, c.y - mid_off(k)), k, with_alpha(IM_COL32(236, 236, 242, 255), a),
       label, false);
  return w;
}

// D-pad: a dark cross with the pressed arm white.
float dpad(ImDrawList* dl, ImVec2 c, float h, int dir, float a, bool measure) {
  if (measure)
    return h;
  const float r = h * 0.48f, t = h * 0.17f;
  auto bar = [&](ImU32 col, float grow) {
    dl->AddRectFilled(ImVec2(c.x - t - grow, c.y - r - grow), ImVec2(c.x + t + grow, c.y + r + grow), col, 3.f);
    dl->AddRectFilled(ImVec2(c.x - r - grow, c.y - t - grow), ImVec2(c.x + r + grow, c.y + t + grow), col, 3.f);
  };
  bar(with_alpha(kRing, a), h * 0.04f);
  bar(with_alpha(kBody, a), 0.f);
  const ImU32 w = with_alpha(IM_COL32(240, 240, 246, 255), a);
  const float m = t * 0.72f;
  switch (dir) {
  case 0: dl->AddRectFilled(ImVec2(c.x - m, c.y - r + m * 0.4f), ImVec2(c.x + m, c.y - t), w, 2.f); break;
  case 1: dl->AddRectFilled(ImVec2(c.x - m, c.y + t), ImVec2(c.x + m, c.y + r - m * 0.4f), w, 2.f); break;
  case 2: dl->AddRectFilled(ImVec2(c.x - r + m * 0.4f, c.y - m), ImVec2(c.x - t, c.y + m), w, 2.f); break;
  default: dl->AddRectFilled(ImVec2(c.x + t, c.y - m), ImVec2(c.x + r - m * 0.4f, c.y + m), w, 2.f); break;
  }
  return h;
}

// Stick: a dark disc with a lighter cap and its letter.
float stick(ImDrawList* dl, ImVec2 c, float h, const char* label, float a, bool measure) {
  if (measure)
    return h;
  const float r = h * 0.5f;
  dl->AddCircleFilled(c, r, with_alpha(kRing, a), 40);
  dl->AddCircleFilled(c, r * 0.9f, with_alpha(kBody, a), 40);
  dl->AddCircle(c, r * 0.62f, with_alpha(IM_COL32(120, 124, 140, 255), a), 40, std::max(2.f, h * 0.05f));
  const float k = h / 52.f;
  text(dl, ImVec2(c.x - text_w(label, k) * 0.5f, c.y - mid_off(k)), k, with_alpha(IM_COL32(236, 236, 242, 255), a),
       label, false);
  return h;
}

// A controller input in the prompt style (1 GameCube / Nintendo, 2 Xbox, 3 PlayStation).
float pad_icon(ImDrawList* dl, int style, u32 native, ImVec2 c, float h, float a, bool measure = false) {
  const bool ps = style == 3, xb = style == 2;
  switch (native) {
  case SDL_GAMEPAD_BUTTON_SOUTH:
    return ps ? face(dl, c, h, "", IM_COL32(124, 172, 255, 255), 1, a, measure)
              : face(dl, c, h, "A", xb ? IM_COL32(106, 196, 80, 255) : IM_COL32(64, 200, 150, 255), 0, a, measure);
  case SDL_GAMEPAD_BUTTON_EAST:
    return ps ? face(dl, c, h, "", IM_COL32(240, 71, 63, 255), 2, a, measure)
              : face(dl, c, h, xb ? "B" : "X", xb ? IM_COL32(240, 71, 63, 255) : IM_COL32(220, 220, 228, 255), 0, a,
                     measure);
  case SDL_GAMEPAD_BUTTON_WEST:
    return ps ? face(dl, c, h, "", IM_COL32(240, 138, 214, 255), 3, a, measure)
              : face(dl, c, h, xb ? "X" : "B", xb ? IM_COL32(61, 143, 240, 255) : IM_COL32(240, 71, 63, 255), 0, a,
                     measure);
  case SDL_GAMEPAD_BUTTON_NORTH:
    return ps ? face(dl, c, h, "", IM_COL32(64, 214, 170, 255), 4, a, measure)
              : face(dl, c, h, "Y", xb ? IM_COL32(250, 200, 50, 255) : IM_COL32(220, 220, 228, 255), 0, a, measure);
  case SDL_GAMEPAD_BUTTON_BACK: return pill(dl, c, h, ps ? "SHARE" : xb ? "VIEW" : "-", false, a, measure);
  case SDL_GAMEPAD_BUTTON_START: return pill(dl, c, h, ps ? "OPTIONS" : xb ? "MENU" : "START", false, a, measure);
  case SDL_GAMEPAD_BUTTON_LEFT_STICK: return stick(dl, c, h, ps ? "L3" : "LS", a, measure);
  case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return stick(dl, c, h, ps ? "R3" : "RS", a, measure);
  case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return pill(dl, c, h, ps ? "L1" : xb ? "LB" : "L", false, a, measure);
  case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return pill(dl, c, h, ps ? "R1" : xb ? "RB" : "R", false, a, measure);
  case SDL_GAMEPAD_BUTTON_DPAD_UP: return dpad(dl, c, h, 0, a, measure);
  case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return dpad(dl, c, h, 1, a, measure);
  case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return dpad(dl, c, h, 2, a, measure);
  case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return dpad(dl, c, h, 3, a, measure);
  case PAD_NATIVE_TRIGGER_LEFT: return pill(dl, c, h, ps ? "L2" : xb ? "LT" : "ZL", true, a, measure);
  case PAD_NATIVE_TRIGGER_RIGHT: return pill(dl, c, h, ps ? "R2" : xb ? "RT" : "ZR", true, a, measure);
  case SDL_GAMEPAD_BUTTON_TOUCHPAD: return pill(dl, c, h, "TOUCH", false, a, measure);
  case SDL_GAMEPAD_BUTTON_MISC1: return pill(dl, c, h, "M1", false, a, measure);
  case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1: return pill(dl, c, h, "P1", false, a, measure);
  case SDL_GAMEPAD_BUTTON_LEFT_PADDLE1: return pill(dl, c, h, "P2", false, a, measure);
  case SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2: return pill(dl, c, h, "P3", false, a, measure);
  case SDL_GAMEPAD_BUTTON_LEFT_PADDLE2: return pill(dl, c, h, "P4", false, a, measure);
  default: return 0.f;
  }
}

// Short label of a key (SDL names are English and long).
std::string key_label(int sc) {
  switch (sc) {
  case SDL_SCANCODE_RETURN: return "Enter";
  case SDL_SCANCODE_KP_ENTER: return "Enter";
  case SDL_SCANCODE_SPACE: return T("Espacio");
  case SDL_SCANCODE_LSHIFT: return T("Mayús");
  case SDL_SCANCODE_RSHIFT: return T("Mayús D");
  case SDL_SCANCODE_LCTRL: return "Ctrl";
  case SDL_SCANCODE_RCTRL: return T("Ctrl D");
  case SDL_SCANCODE_LALT: return "Alt";
  case SDL_SCANCODE_RALT: return "Alt Gr";
  case SDL_SCANCODE_BACKSPACE: return T("Retroceso");
  case SDL_SCANCODE_TAB: return "Tab";
  case SDL_SCANCODE_CAPSLOCK: return T("Bloq Mayús");
  case SDL_SCANCODE_DELETE: return T("Supr");
  case SDL_SCANCODE_INSERT: return T("Insert");
  case SDL_SCANCODE_HOME: return T("Inicio");
  case SDL_SCANCODE_END: return T("Fin");
  case SDL_SCANCODE_PAGEUP: return T("RePág");
  case SDL_SCANCODE_PAGEDOWN: return T("AvPág");
  default: break;
  }
  const char* n = SDL_GetScancodeName(static_cast<SDL_Scancode>(sc));
  std::string s = n != nullptr ? n : "?";
  if (s.rfind("Keypad ", 0) == 0)
    s = "Num " + s.substr(7);
  return s;
}

// Keyboard key: a white key cap with a grey bottom edge (btn_kb_* art); arrows drawn as triangles.
float key_icon(ImDrawList* dl, int sc, ImVec2 c, float h, float a, bool measure = false) {
  const bool arrow = sc == SDL_SCANCODE_UP || sc == SDL_SCANCODE_DOWN || sc == SDL_SCANCODE_LEFT ||
                     sc == SDL_SCANCODE_RIGHT;
  const std::string lab = arrow ? "" : key_label(sc);
  const float k = h / 46.f;
  const float w = std::max(h * 0.95f, text_w(lab.c_str(), k) + h * 0.55f);
  if (measure)
    return w;
  const float r = h * 0.2f, edge = h * 0.1f;
  const ImVec2 p0(c.x - w * 0.5f, c.y - h * 0.5f), p1(c.x + w * 0.5f, c.y + h * 0.5f);
  dl->AddRectFilled(p0, p1, with_alpha(IM_COL32(150, 150, 158, 255), a), r);
  dl->AddRectFilled(p0, ImVec2(p1.x, p1.y - edge), with_alpha(IM_COL32(238, 238, 242, 255), a), r);
  const ImU32 ink = with_alpha(IM_COL32(30, 30, 38, 255), a);
  const ImVec2 m(c.x, c.y - edge * 0.5f);
  if (arrow) {
    const float d = h * 0.2f;
    switch (sc) {
    case SDL_SCANCODE_UP: dl->AddTriangleFilled(ImVec2(m.x, m.y - d), ImVec2(m.x + d, m.y + d * 0.7f), ImVec2(m.x - d, m.y + d * 0.7f), ink); break;
    case SDL_SCANCODE_DOWN: dl->AddTriangleFilled(ImVec2(m.x, m.y + d), ImVec2(m.x - d, m.y - d * 0.7f), ImVec2(m.x + d, m.y - d * 0.7f), ink); break;
    case SDL_SCANCODE_LEFT: dl->AddTriangleFilled(ImVec2(m.x - d, m.y), ImVec2(m.x + d * 0.7f, m.y - d), ImVec2(m.x + d * 0.7f, m.y + d), ink); break;
    default: dl->AddTriangleFilled(ImVec2(m.x + d, m.y), ImVec2(m.x - d * 0.7f, m.y + d), ImVec2(m.x - d * 0.7f, m.y - d), ink); break;
    }
  } else {
    text(dl, ImVec2(m.x - text_w(lab.c_str(), k) * 0.5f, m.y - mid_off(k)), k, ink, lab.c_str(), false);
  }
  return w;
}

// The controller cell of a stick row: the stick it is on, fixed.
const char* stick_note(int i) { return kActions[i].axis <= PAD_AXIS_LEFT_Y_NEG ? "L" : "R"; }

}  // namespace ctl

extern "C" void aurora_controls_apply(const char* pad, const char* keys) {
  ctl::load(pad, keys);
  ctl::apply();
}

// Again after the game's PADInit (it resets the keyboard bindings).
extern "C" void aurora_controls_reapply() {
  if (ctl::g_loaded)
    ctl::apply();
}
