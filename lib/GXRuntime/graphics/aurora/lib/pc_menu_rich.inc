// ---- Help texts with button icons ----
// The notes and descriptions name buttons and keys as tokens, drawn as the art of the controller or
// keyboard in use (g_promptStyle), never as letters: [A] confirm (Enter on the keyboard), [L] / [R]
// rotate the camera (as bound now in Controles), [START], [NORTH] (north face button, Supr on the
// keyboard), [BACK] (the game's Back, as bound now), [EAST] / [WEST] (Xbox / PS face buttons), and
// keyboard-only keys [ESC] [DEL] [TAB] [ENTER] [F11] [ALT]. Option names take them too.

float help_icon(ImDrawList* dl, const std::string& t, ImVec2 c, float h, float a, bool measure) {
  const int st = g_promptStyle;
  const int pst = st == 0 ? 1 : st;  // a controller button named while the keyboard is in use: GameCube art
  auto kb_art = [&](const char* name, int sc) {
    if (const float w = ctl::art(dl, name, c, h, a, measure); w > 0.f)
      return w;
    return ctl::key_icon(dl, sc, c, h, a, measure);
  };
  if (t == "A")
    return st == 0 ? kb_art("btn_kb_enter", SDL_SCANCODE_RETURN)
                   : ctl::pad_icon(dl, st, SDL_GAMEPAD_BUTTON_SOUTH, c, h, a, measure);
  if (t == "GA")  // the game's A (jump), as bound now in Controles: J on the keyboard by default
    return st == 0 ? ctl::key_icon(dl, ctl::g_key[0], c, h, a, measure)
                   : ctl::pad_icon(dl, st, ctl::g_pad[0], c, h, a, measure);
  if (t == "NORTH")
    return st == 0 ? ctl::key_icon(dl, SDL_SCANCODE_DELETE, c, h, a, measure)
                   : ctl::pad_icon(dl, st, SDL_GAMEPAD_BUTTON_NORTH, c, h, a, measure);
  if (t == "L" || t == "R") {
    const int i = t == "L" ? 5 : 6;  // ctl::kActions "l" / "r"
    return st == 0 ? ctl::key_icon(dl, ctl::g_key[i], c, h, a, measure)
                   : ctl::pad_icon(dl, st, ctl::g_pad[i], c, h, a, measure);
  }
  if (t == "START") {
    if (st != 0)  // the PlayStation OPTIONS pill is tall and thin: bigger, or its name cannot be read
      return ctl::pad_icon(dl, st, SDL_GAMEPAD_BUTTON_START, c, st == 3 ? h * 1.45f : h, a, measure);
    const int k = ctl::g_key[7];  // ctl::kActions "start"
    return k == SDL_SCANCODE_RETURN ? kb_art("btn_kb_enter", k) : ctl::key_icon(dl, k, c, h, a, measure);
  }
  if (t == "BACK") {  // the game's Back (GameCube B; B / Circle with "Atrás con B / Círculo")
    if (st == 0)
      return ctl::key_icon(dl, ctl::g_key[1], c, h, a, measure);
    return ctl::pad_icon(dl, st, ctl::g_pad[st >= 2 && g_eastBack ? 2 : 1], c, h, a, measure);
  }
  if (t == "EAST" || t == "WEST")  // Xbox / PlayStation face buttons (GameCube and keyboard: Xbox art)
    return ctl::pad_icon(dl, st >= 2 ? st : 2, t == "EAST" ? SDL_GAMEPAD_BUTTON_EAST : SDL_GAMEPAD_BUTTON_WEST, c, h,
                         a, measure);
  if (t == "ESC")
    return kb_art("btn_kb_esc", SDL_SCANCODE_ESCAPE);
  if (t == "ENTER")
    return kb_art("btn_kb_enter", SDL_SCANCODE_RETURN);
  if (t == "DEL")
    return ctl::key_icon(dl, SDL_SCANCODE_DELETE, c, h, a, measure);
  if (t == "TAB")
    return ctl::key_icon(dl, SDL_SCANCODE_TAB, c, h, a, measure);
  if (t == "F11")
    return ctl::key_icon(dl, SDL_SCANCODE_F11, c, h, a, measure);
  if (t == "ALT")
    return ctl::key_icon(dl, SDL_SCANCODE_LALT, c, h, a, measure);
  return 0.f;
}

// A token at s ("[A]"...): its length (with the brackets) and name, 0 when it is not one.
size_t help_token(const char* s, std::string* name) {
  if (s[0] != '[')
    return 0;
  size_t n = 1;
  while (n < 8 && ((s[n] >= 'A' && s[n] <= 'Z') || (s[n] >= '0' && s[n] <= '9')))
    ++n;
  if (n == 1 || s[n] != ']')
    return 0;
  if (name != nullptr)
    name->assign(s + 1, n - 1);
  return n + 1;
}

float rich_icon_h(float k) { return line_h(k) * 1.0f; }

// Draws (or measures) one line: text runs and icons, the icons centred on the text. Returns its width.
float rich_line(ImDrawList* dl, ImVec2 p, float k, ImU32 col, const std::string& line, bool measure, ImU32 outline = 0) {
  const float a = static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.f;
  const float h = rich_icon_h(k), cy = p.y + mid_off(k);
  float x = p.x;
  std::string run, name;
  auto flush = [&] {
    if (run.empty())
      return;
    if (!measure) {
      if (outline != 0)
        text_ol(dl, ImVec2(x, p.y), k, col, run.c_str(), outline);
      else
        text(dl, ImVec2(x, p.y), k, col, run.c_str());
    }
    x += text_w(run.c_str(), k);
    run.clear();
  };
  for (size_t i = 0; i < line.size();) {
    if (const size_t n = help_token(line.c_str() + i, &name)) {
      const float w = help_icon(dl, name, ImVec2(0.f, 0.f), h, a, true);
      if (w > 0.f) {
        flush();
        const float gap = h * 0.08f;
        if (!measure)
          help_icon(dl, name, ImVec2(x + gap + w * 0.5f, cy), h, a, false);
        x += w + gap * 2.f;
        i += n;
        continue;
      }
    }
    run.push_back(line[i++]);
  }
  flush();
  return x - p.x;
}

float rich_w(const std::string& line, float k) { return rich_line(nullptr, ImVec2(0.f, 0.f), k, IM_COL32_WHITE, line, true); }

void rich_text(ImDrawList* dl, ImVec2 p, float k, ImU32 col, const std::string& line) { rich_line(dl, p, k, col, line, false); }

// wrap() measuring the icons as drawn.
std::vector<std::string> rich_wrap(const char* s, float k, float maxw) {
  std::vector<std::string> lines;
  std::string line, word;
  auto flush_word = [&] {
    if (word.empty())
      return;
    const std::string cand = line.empty() ? word : line + " " + word;
    if (!line.empty() && rich_w(cand, k) > maxw) {
      lines.push_back(line);
      line = word;
    } else {
      line = cand;
    }
    word.clear();
  };
  for (const char* p = s; *p != 0; ++p) {
    if (*p == ' ') {
      flush_word();
    } else if (*p == '\n') {
      flush_word();
      lines.push_back(line);
      line.clear();
    } else {
      word.push_back(*p);
    }
  }
  flush_word();
  if (!line.empty() || lines.empty())
    lines.push_back(line);
  return lines;
}
