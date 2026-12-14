// ---- Quit dialog (included by pc_menu.cpp) ----
// On the title (boot logos, PRESS START) and in the attract demos, Back (west face button: GameCube B,
// Xbox X, PS square; Esc / Backspace) asks "Quit the game?", laid out as the PC
// menu: its yellow band with the title ("Salir", title font) at the top left, the RecompHeroes logo
// under it, the question, Yes (left) / No (right, the default) as square plates without a border. Yes closes the game as
// the window's close button does (SDL quit event); No or Back again goes back where it was. The game
// sees a neutral pad while it is up. The runtime says where the game is (skip_intro.cpp
// TitleQuitPhase, set with aurora_quitdlg_set_query). The runtime can also open it itself
// (aurora_quitdlg_request_open: the main menu EXIT card, main_menu_exit.cpp).

std::atomic<int (*)()> g_quitQuery{nullptr};
std::atomic<bool> g_quitRequest{false};  // open on the next frame (dropped while the PC menu is up)
bool g_quit = false;         // up (also while fading out)
bool g_quitClosing = false;  // fading out
bool g_quitUnblock = false;  // closed: the pad comes back once the close keys are up
bool g_quitArmed = false;    // confirm released since opening (the press that opened it is not an answer)
int g_quitSel = 1;           // 0 Yes, 1 No
double g_quitOpenT = 0.0, g_quitCloseT = 0.0, g_quitSelT = -10.0;

// Own texts: in pc_menu_text.inc "Sí" / "No" are the On / Off of the options.
const char* quit_text(int i) {  // 0 question, 1 Yes, 2 No, 3 Confirm, 4 title
  static const char* const k[5][5] = {
      {"Do you want to quit the game?", "Möchtest du das Spiel beenden?", "Voulez-vous quitter le jeu ?",
       "¿Quieres salir del juego?", "Vuoi uscire dal gioco?"},
      {"Yes", "Ja", "Oui", "Sí", "Sì"},
      {"No", "Nein", "Non", "No", "No"},
      {"Confirm", "Bestätigen", "Valider", "Aceptar", "Conferma"},
      {"Quit", "Beenden", "Quitter", "Salir", "Uscire"},
  };
  return k[std::clamp(i, 0, 4)][std::clamp(g_lang, 0, 4)];
}

void quit_close(double now) {
  if (!g_quitClosing) {
    g_quitClosing = true;
    g_quitCloseT = now;
  }
}

// Every frame while the PC menu is closed; true while the dialog is up (draw() then stops there).
bool quit_frame(const AuroraRecompMenu& m, ImDrawList* dl, ImVec2 ds, double now) {
  const auto backKeys = {ImGuiKey_Escape, pad_back_key(), ImGuiKey_Backspace, ImGuiKey_GamepadBack};
  const auto okKeys = {ImGuiKey_GamepadFaceDown, ImGuiKey_Enter, ImGuiKey_Space, ImGuiKey_KeypadEnter};
  bool opening = false;  // the press that opened it is not also an answer
  if (!g_quit) {
    if (g_quitUnblock && !down(backKeys) && !down(okKeys)) {
      g_quitUnblock = false;
      PADBlockInput(false);
    }
    const bool request = g_quitRequest.exchange(false);
    if (g_quitUnblock || g_unblock || g_coopMenu.load() || g_achMode)
      return false;
    if (!request) {
      // Back: West (GameCube B / Xbox X / PS square), or East (B / Circle) with "Atrás con B / Círculo".
      if (!pressed({ImGuiKey_Escape, pad_back_key(), ImGuiKey_Backspace}, false))
        return false;
      int (*const query)() = g_quitQuery.load();
      if (query == nullptr || query() == 0)
        return false;
    }
    PADBlockInput(true);
    g_quit = true;
    g_quitClosing = false;
    g_quitArmed = false;
    g_quitSel = 1;
    g_quitOpenT = now;
    g_quitSelT = -10.0;
    if (!request)
      g_pad = !pressed({ImGuiKey_Escape, ImGuiKey_Backspace}, false);
    opening = true;
  }

  // ---- Input ----
  ImGuiIO& io = ImGui::GetIO();
  const Layout L = make_layout(m, ds);
  auto P = [&](float x, float y) { return ImVec2(L.o.x + x * L.s, L.o.y + y * L.s); };
  const float s = L.s, cx = L.bw * 0.5f;
  const float optY = 820.f, optW = 300.f, optH = 92.f, optGap = 380.f;  // option plates (base units)
  auto opt_rect = [&](int i, ImVec2& a, ImVec2& b) {
    const float x = cx + (i == 0 ? -0.5f : 0.5f) * optGap;
    a = P(x - optW * 0.5f, optY - optH * 0.5f);
    b = P(x + optW * 0.5f, optY + optH * 0.5f);
  };
  bool yes = false;
  if (!g_quitClosing && !opening) {
    for (ImGuiKey k : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickLeft,
                       ImGuiKey_GamepadLStickRight, ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceLeft,
                       ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadBack})
      if (ImGui::IsKeyPressed(k, false))
        g_pad = true;
    for (ImGuiKey k : {ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_A, ImGuiKey_D, ImGuiKey_Enter,
                       ImGuiKey_Escape, ImGuiKey_Backspace, ImGuiKey_Space})
      if (ImGui::IsKeyPressed(k, false))
        g_pad = false;
    const int before = g_quitSel;
    if (pressed({ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_LeftArrow, ImGuiKey_A}, false))
      g_quitSel = 0;
    if (pressed({ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow, ImGuiKey_D}, false))
      g_quitSel = 1;
    const bool moved = io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f;
    const bool click = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    for (int i = 0; i < 2; ++i) {
      ImVec2 a, b;
      opt_rect(i, a, b);
      const bool in = io.MousePos.x >= a.x && io.MousePos.x < b.x && io.MousePos.y >= a.y && io.MousePos.y < b.y;
      if (in && (moved || click))
        g_quitSel = i;
      if (in && click) {
        if (i == 0)
          yes = true;
        else
          quit_close(now);
      }
    }
    if (g_quitSel != before)
      g_quitSelT = now;
    if (!down(okKeys))
      g_quitArmed = true;
    if (pressed(backKeys, false)) {
      quit_close(now);
    } else if (g_quitArmed && pressed(okKeys, false)) {
      if (g_quitSel == 0)
        yes = true;
      else
        quit_close(now);
    }
  }
  if (yes) {
    // As the window's close button: the platform loop sees the quit and shuts the game down.
    SDL_Event ev{};
    ev.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&ev);
    g_quitSel = 0;
  }

  // ---- Animation (the PC menu's timings) ----
  const float t = static_cast<float>(now - g_quitOpenT);
  float gA = 1.f;
  if (g_quitClosing) {
    gA = 1.f - static_cast<float>(now - g_quitCloseT) / 0.15f;
    if (gA <= 0.f) {
      g_quit = false;
      g_quitClosing = false;
      g_quitUnblock = true;  // PADBlockInput(false) once the close button is up
      return false;
    }
  }
  const float bgA = clamp01(t / 0.2f) * gA;
  const float bandE = ease_out(t / 0.28f);
  const float titleE = ease_out((t - 0.08f) / 0.3f);
  const float logoE = ease_out((t - 0.1f) / 0.3f);
  const float cA = clamp01((t - 0.15f) / 0.2f) * gA;
  const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(now) * 4.f);

  // ---- 1. Veil over the live game (the PC menu's, with the 4:3 side bars) ----
  {
    dl->AddRectFilled(ImVec2(0, 0), ds, rgba(0, 0, 6, 0.55f * bgA));
    const Tex& veil = image(L.narrow ? "background_standard_4_3" : "background_standard");
    const ImVec2 a = L.narrow ? P(0, 0) : ImVec2(0, 0), b = L.narrow ? P(L.bw, 1080) : ds;
    if (veil.state == 2)
      cover(dl, veil, a, b, rgba(255, 255, 255, bgA));
    if (L.narrow) {
      dl->AddRectFilled(ImVec2(0, 0), ImVec2(a.x, ds.y), rgba(0, 0, 0, bgA));
      dl->AddRectFilled(ImVec2(b.x, 0), ImVec2(ds.x, ds.y), rgba(0, 0, 0, bgA));
    }
  }
  // ---- 2. The PC menu's yellow band, sliding in from the left ----
  {
    const float left = L.narrow ? L.o.x : 0.f;
    const float dx = -P(L.bandW, 0).x * (1.f - bandE);
    const ImVec2 a = P(0, L.bandY) + ImVec2(dx, 0), b = P(L.bandW, L.bandY + L.bandH) + ImVec2(dx, 0);
    const Tex& band = image("title_card");
    const ImU32 col = rgba(255, 255, 255, gA);
    if (band.state == 2) {
      if (a.x > left + dx)
        dl->AddImage(band.id, ImVec2(left + dx, a.y), ImVec2(a.x + 1.f, b.y), ImVec2(0, 0), ImVec2(2.f / band.w, 1), col);
      dl->AddImage(band.id, a, b, ImVec2(0, 0), ImVec2(1, 1), col);
    } else {
      dl->AddQuadFilled(ImVec2(left + dx, a.y), ImVec2(b.x, a.y), ImVec2(b.x - (b.y - a.y) * 0.8f, b.y),
                        ImVec2(left + dx, b.y), rgba(176, 147, 60, gA));
    }
  }
  // ---- 3. Title ("Salir") in the title font, as "PC SETTINGS", dropping from the top ----
  {
    const char* title = quit_text(4);
    const Tex& tw = word("title_quit", title);
    const float drop = -(L.titleY + L.titleH + 40.f) * (1.f - titleE);
    const float alpha = clamp01(titleE * 1.5f) * gA;
    if (tw.state == 2) {
      const float h = L.titleH * s, w = h * tw.w / tw.h;
      const ImVec2 a = P(L.titleX, L.titleY + drop);
      const float so = 5.f * s;  // dark brown shadow, down and right
      dl->AddImage(tw.id, ImVec2(a.x + so, a.y + so), ImVec2(a.x + so + w, a.y + so + h), ImVec2(0, 0), ImVec2(1, 1),
                   rgba(70, 40, 12, 0.85f * alpha));
      dl->AddImage(tw.id, a, ImVec2(a.x + w, a.y + h), ImVec2(0, 0), ImVec2(1, 1), rgba(255, 255, 255, alpha));
    } else if (tw.state == 3) {
      text_outlined(dl, g_imfont, L.titleH * 0.9f * s, P(L.titleX, L.titleY + drop), rgba(255, 255, 255, alpha),
                    rgba(20, 40, 160, alpha), 3.f * s, title);
    }
  }
  // ---- 4. The logo under the band (clear of it), the question, Yes / No ----
  {
    const Tex& logo = image("recomp_logo");
    if (logo.state == 2) {
      const float h = 300.f, w = h * logo.w / logo.h;
      const float y = L.bandY + L.bandH + 50.f + 60.f * (1.f - logoE);
      dl->AddImage(logo.id, P(cx - w * 0.5f, y), P(cx + w * 0.5f, y + h), ImVec2(0, 0), ImVec2(1, 1),
                   rgba(255, 255, 255, clamp01(logoE * 1.5f) * gA));
    }
    const char* q = quit_text(0);
    const float k = 1.6f * s;
    text(dl, ImVec2(P(cx, 0).x - text_w(q, k) * 0.5f, P(0, 690.f).y - mid_off(k)), k, rgba(255, 255, 255, cA), q);
  }
  for (int i = 0; i < 2; ++i) {
    ImVec2 a, b;
    opt_rect(i, a, b);
    const bool sel = i == g_quitSel;
    const float kick = sel ? 1.f + 0.06f * (1.f - ease_out(static_cast<float>(now - g_quitSelT) / 0.18f)) : 1.f;
    const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    const ImVec2 hs((b.x - a.x) * 0.5f * kick, (b.y - a.y) * 0.5f * kick);
    const ImVec2 aa(c.x - hs.x, c.y - hs.y), bb(c.x + hs.x, c.y + hs.y);
    // Square corners and no border; the selected plate lit and pulsing, its word yellow (PC menu rows).
    dl->AddRectFilled(aa, bb, sel ? rgba(70, 135, 255, (0.42f + 0.14f * pulse) * cA) : rgba(0, 0, 12, 0.55f * cA));
    const char* l = quit_text(1 + i);
    const float kt = 1.75f * s * kick;
    const ImVec2 tp(c.x - text_w(l, kt) * 0.5f, c.y - mid_off(kt));
    if (sel)
      text_ol(dl, tp, kt, rgba(255, 236, 140, cA), l, rgba(20, 40, 160, cA));
    else
      text(dl, tp, kt, rgba(215, 222, 240, cA), l);
  }
  // ---- 5. Prompts at the bottom right: Confirm, Back (the PC menu's pills) ----
  {
    const int style = prompt_style(m);
    const ImU32 white = rgba(255, 255, 255, cA), shadow = rgba(0, 0, 10, 0.6f * cA);
    const float r = 18.f * s, th = 2.5f * s, so = 2.f * s, kLab = 1.35f * s;
    const float ph = 54.f * s, pad = 13.f * s, gap = 10.f * s, ih = 40.f * s;
    const float aw = 35.f * s, ah = 22.f * s, ath = 4.5f * s;
    static const char* const kOk[4] = {"btn_kb_enter", "btn_gc_a", "btn_xb_a", "btn_ps_cross"};
    auto icon = [&](ImVec2 c, bool ok, bool measure) {
      const float w = ok ? art(dl, kOk[std::clamp(style, 0, 3)], c, ih, cA, measure)
                         : btn_img(dl, style, 3, c, ih, cA, measure);
      if (w > 0.f || ok)
        return w;
      if (!measure) {
        face_icon(dl, c + ImVec2(so, so), r, style, false, shadow, th);
        face_icon(dl, c, r, style, false, white, th);
      }
      return face_icon(dl, ImVec2(), r, style, false, white, th, true);
    };
    auto pill = [&](float xr, float cy, bool ok) {
      const char* lab = quit_text(3);
      const float iw = icon(ImVec2(), ok, true);
      const float cw = ok ? text_w(lab, kLab) : aw;
      const float w = pad + cw + gap + iw + pad;
      const ImVec2 a(xr - w, cy - ph * 0.5f), b(xr, cy + ph * 0.5f);
      dl->AddRectFilled(a, b, rgba(0, 0, 12, 0.45f * cA), ph * 0.5f);
      dl->AddRect(a, b, rgba(255, 255, 255, 0.30f * cA), ph * 0.5f, 0, 2.f * s);
      icon(ImVec2(b.x - pad - iw * 0.5f, cy), ok, false);
      if (ok) {
        text(dl, ImVec2(a.x + pad, cy - mid_off(kLab)), kLab, white, lab);
      } else {
        const ImVec2 aa(a.x + pad, cy - ah * 0.5f);
        back_arrow(dl, aa + ImVec2(so, so), aw, ah, shadow, ath);
        back_arrow(dl, aa, aw, ah, white, ath);
      }
      return w;
    };
    const float xr = P(L.promptR, 0).x, cy = P(0, L.narrow ? L.backY : 1016.f).y;
    const float bw = pill(xr, cy, false);
    pill(xr - bw - 20.f * s, cy, true);
  }
  return true;
}
