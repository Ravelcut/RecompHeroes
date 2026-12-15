// ---- Controles: the player's remap of the controller and the keyboard (PC menu category) ----
// One row per game action, with a controller cell and a keyboard cell (as Zelda64Recomp and other
// recompilations do). A on a cell waits for the new button or key ("Pulsa..."); Esc or 5 s cancel;
// a button or key already used by another action swaps with it. Saved in SonicHeroes.ini as
// controls_pad / controls_keys ("id=name|...", ';' starts an ini comment), empty = the defaults. One controller mapping for every
// controller (pad.cpp PADSetUserButtonMapping); the keyboard on the port that has it (coop.cpp).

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
    {SDL_GAMEPAD_BUTTON_MISC2, "misc2"},
    {SDL_GAMEPAD_BUTTON_MISC3, "misc3"},
    {SDL_GAMEPAD_BUTTON_MISC4, "misc4"},
    {SDL_GAMEPAD_BUTTON_MISC5, "misc5"},
    {SDL_GAMEPAD_BUTTON_MISC6, "misc6"},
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
      // sc:N, the physical scancode, for keys whose SDL name cannot be stored (format_keys).
      if (n.starts_with("sc:")) {
        int value = 0;
        const char* end = n.data() + n.size();
        const auto result = std::from_chars(n.data() + 3, end, value);
        if (result.ec == std::errc{} && result.ptr == end && value >= 4 && value < SDL_SCANCODE_COUNT)
          g_key[i] = value;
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
    // SDL's name when it reads back as the same key and is safe in the ini (older builds read
    // names only); else the physical scancode, sc:N (';', '|', '=' or unnamed keys).
    std::string name = "none";
    if (g_key[i] > 0) {
      const char* n = SDL_GetScancodeName(static_cast<SDL_Scancode>(g_key[i]));
      const std::string sn = n != nullptr ? n : "";
      if (!sn.empty() && sn.find_first_of(";|=") == std::string::npos && sn != "none" &&
          SDL_GetScancodeFromName(sn.c_str()) == static_cast<SDL_Scancode>(g_key[i]))
        name = sn;
      else
        name = "sc:" + std::to_string(g_key[i]);
    }
    s += std::string(s.empty() ? "" : "|") + kActions[i].id + "=" + name;
  }
  return s;
}

// Into aurora: the controller mapping for every controller, the keyboard on its port.
void apply() {
  std::lock_guard lock{aurora::input::g_GameControllersMutex};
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
  pad_prompt::g_bindings_generation.fetch_add(1);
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

// ---- Icons: the standard button art (assets/pak/menu/buttons/btn_*.png, tools/make_ctrl_glyphs.py) ----
ImU32 with_alpha(ImU32 c, float a) {
  const int al = static_cast<int>(((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.f, 1.f));
  return (c & ~IM_COL32_A_MASK) | (static_cast<ImU32>(al) << IM_COL32_A_SHIFT);
}

// Draws image `name` of height h centred at c; returns its width (0 while not loaded).
float art(ImDrawList* dl, const char* name, ImVec2 c, float h, float a, bool measure) {
  const Tex& t = image(name);
  if (t.state != 2 || t.h <= 0.f)
    return 0.f;
  const float w = h * t.w / t.h;
  if (!measure)
    dl->AddImage(t.id, ImVec2(c.x - w * 0.5f, c.y - h * 0.5f), ImVec2(c.x + w * 0.5f, c.y + h * 0.5f), ImVec2(0, 0),
                 ImVec2(1, 1), IM_COL32(255, 255, 255, static_cast<int>(255.f * std::clamp(a, 0.f, 1.f))));
  return w;
}

// A blank cap (btn_kb_blank / btn_pill_blank) stretched to fit `label`: both ends kept, the middle
// stretched, the label written in `ink`.
float capped(ImDrawList* dl, const char* blank, const std::string& label, ImU32 ink, float edge, ImVec2 c, float h,
             float kText, float yText, float a, bool measure) {
  const Tex& t = image(blank);
  if (t.state != 2 || t.h <= 0.f)
    return 0.f;
  const float k = h * kText;
  const float end = h * t.w / t.h * edge;  // one end, on screen
  const float w = std::max(h * t.w / t.h, text_w(label.c_str(), k) + end * 1.4f);
  if (measure)
    return w;
  const ImU32 col = IM_COL32(255, 255, 255, static_cast<int>(255.f * std::clamp(a, 0.f, 1.f)));
  const float x0 = c.x - w * 0.5f, y0 = c.y - h * 0.5f, y1 = c.y + h * 0.5f;
  dl->AddImage(t.id, ImVec2(x0, y0), ImVec2(x0 + end, y1), ImVec2(0, 0), ImVec2(edge, 1), col);
  dl->AddImage(t.id, ImVec2(x0 + end, y0), ImVec2(x0 + w - end, y1), ImVec2(edge, 0), ImVec2(1 - edge, 1), col);
  dl->AddImage(t.id, ImVec2(x0 + w - end, y0), ImVec2(x0 + w, y1), ImVec2(1 - edge, 0), ImVec2(1, 1), col);
  text(dl, ImVec2(c.x - text_w(label.c_str(), k) * 0.5f, c.y + h * yText - mid_off(k)), k, with_alpha(ink, a),
       label.c_str(), false);
  return w;
}

float pad_icon(ImDrawList* dl, int style, u32 native, ImVec2 c, float h, float a, bool measure = false) {
  const char* n = pad_prompt::pad_art(style, native);
  const float k = style == 1 && native == SDL_GAMEPAD_BUTTON_WEST ? 0.8f : 1.f;
  const Tex& t = image(n);
  const bool wide = t.state == 2 && t.w > t.h * 1.3f;
  return art(dl, n, c, h * k * (wide ? 0.8f : 1.f), a, measure);
}

// The stick a movement / camera row is on (fixed on the controller).
float stick_icon(ImDrawList* dl, int style, int action, ImVec2 c, float h, float a) {
  const bool left = kActions[action].axis <= PAD_AXIS_LEFT_Y_NEG;
  const char* n = pad_prompt::stick_axis(style, left);
  return art(dl, n, c, h, a, false);
}

float key_icon(ImDrawList* dl, int sc, ImVec2 c, float h, float a, bool measure = false) {
  const auto lab = key_prompt::label(sc);
  const auto name = key_prompt::art(lab);
  if (!name.empty()) {
    if (const float w = art(dl, name.c_str(), c, h, a, measure); w > 0.f)
      return w;
  }
  const float kt = SDL_utf8strlen(lab.c_str()) <= 1 ? 1.f / 40.f : 1.f / 54.f;
  return capped(dl, "btn_kb_blank", lab, IM_COL32(16, 16, 22, 255), 0.3f, c, h, kt, -0.04f, a, measure);
}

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
