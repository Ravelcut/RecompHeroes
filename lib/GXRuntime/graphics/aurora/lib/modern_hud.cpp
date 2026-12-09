#include "pc_menu.hpp"

#include <aurora/imgui.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <vector>

namespace {
std::mutex g_exitMutex;
AuroraExitConfirmState g_exitState{};
std::atomic<int> g_exitAction{0};

struct WinTexSlot {
  std::vector<uint8_t> rgba;
  uint32_t w = 0, h = 0;
  ImTextureID tex_id = 0;
  bool dirty = false;
};
std::mutex g_winTexMutex;
std::array<WinTexSlot, 6> g_winTex{};

void draw_shadow_text(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 col, const char* txt) {
  const float so = std::max(1.f, size * 0.075f);
  dl->AddText(font, size, ImVec2(pos.x + so, pos.y + so), IM_COL32(0, 0, 10, 200), txt);
  dl->AddText(font, size, pos, col, txt);
}

ImTextureID get_win_tex(int slot) {
  if (slot < 0 || slot >= 6)
    return 0;
  std::vector<uint8_t> upload;
  uint32_t uw = 0, uh = 0;
  ImTextureID existing = 0;
  {
    std::lock_guard lk{g_winTexMutex};
    WinTexSlot& s = g_winTex[static_cast<size_t>(slot)];
    if (s.tex_id != 0 && !s.dirty)
      return s.tex_id;
    if (!s.dirty || s.rgba.empty() || s.w == 0 || s.h == 0)
      return s.tex_id;
    upload = s.rgba;
    uw = s.w;
    uh = s.h;
    existing = s.tex_id;
  }
  const ImTextureID id = existing != 0 ? existing : aurora_imgui_add_texture(uw, uh, upload.data());
  if (existing != 0)
    aurora_imgui_update_texture(existing, uw, uh, upload.data());
  std::lock_guard lk{g_winTexMutex};
  WinTexSlot& s = g_winTex[static_cast<size_t>(slot)];
  s.tex_id = id;
  s.dirty = false;
  return id;
}
}  // namespace

extern "C" {
void aurora_set_exit_confirm_state(const AuroraExitConfirmState* state) {
  std::lock_guard lk{g_exitMutex};
  if (state != nullptr)
    g_exitState = *state;
  else
    g_exitState = {};
}

int aurora_exit_confirm_take_action() { return g_exitAction.exchange(0); }

void aurora_set_adv_window_tex(int slot, uint32_t w, uint32_t h, const uint8_t* rgba) {
  if (slot < 0 || slot >= 6 || rgba == nullptr || w == 0 || h == 0)
    return;
  std::lock_guard lk{g_winTexMutex};
  WinTexSlot& s = g_winTex[static_cast<size_t>(slot)];
  s.w = w;
  s.h = h;
  s.rgba.assign(rgba, rgba + static_cast<size_t>(w) * h * 4u);
  s.dirty = true;
}
}  // extern "C"

namespace aurora::modern_hud {

static void draw_exit_confirm() {
  AuroraExitConfirmState st{};
  {
    std::lock_guard lk{g_exitMutex};
    st = g_exitState;
  }
  static int s_prevHover = 0;
  if (!st.visible || pcmenu::is_open()) {
    s_prevHover = 0;
    return;
  }

  ImGuiIO& io = ImGui::GetIO();
  const ImVec2 ds = io.DisplaySize;
  if (ds.x < 160.f || ds.y < 120.f)
    return;

  ImFont* font = imgui::g_menuFont != nullptr ? imgui::g_menuFont : ImGui::GetFont();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const float s = std::clamp(std::min(ds.x / 1920.f, ds.y / 1080.f), 0.55f, 2.5f);
  const int lang = std::clamp(static_cast<int>(st.lang), 0, 4);

  // Exact official Sonic Heroes PC text strings (Text*.utx [346], [339], [340]).
  static const char* const kPrompt[5] = {
      "End the game.",
      "Spiel beenden?",
      "Terminer la partie .",
      "Finalizar la partida.",
      "Esci dal gioco.",
  };
  static const char* const kYes[5] = {"Yes", "Ja", "Oui", "Sí", "Sì"};
  static const char* const kNo[5] = {"No", "Nein", "Non", "No", "No"};

  dl->AddRectFilled(ImVec2(0.f, 0.f), ds, IM_COL32(0, 0, 12, 145));

  const float winW = 540.f * s;
  const float winH = 220.f * s;
  const float bw = 20.f * s;
  const ImVec2 wa((ds.x - winW) * 0.5f, (ds.y - winH) * 0.5f);
  const ImVec2 wb(wa.x + winW, wa.y + winH);

  const ImTextureID texIn = get_win_tex(0);
  const ImTextureID texLine = get_win_tex(1);
  const ImTextureID texCorner = get_win_tex(2);
  const ImTextureID texSelOn = get_win_tex(3);
  const ImTextureID texSelOf = get_win_tex(4);

  if (texIn != 0 && texLine != 0 && texCorner != 0) {
    const float ix0 = wa.x + bw, iy0 = wa.y + bw, ix1 = wb.x - bw, iy1 = wb.y - bw;
    dl->AddImage(texIn, ImVec2(ix0, iy0), ImVec2(ix1, iy1));

    // Top-left corner (uv(0,0)=outer transparent corner, uv(1,1)=inner navy fill)
    dl->AddImageQuad(texCorner, ImVec2(wa.x, wa.y), ImVec2(ix0, wa.y), ImVec2(ix0, iy0), ImVec2(wa.x, iy0),
                     ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1));
    // Top-right corner
    dl->AddImageQuad(texCorner, ImVec2(wb.x, wa.y), ImVec2(wb.x, iy0), ImVec2(ix1, iy0), ImVec2(ix1, wa.y),
                     ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1));
    // Bottom-right corner
    dl->AddImageQuad(texCorner, ImVec2(wb.x, wb.y), ImVec2(ix1, wb.y), ImVec2(ix1, iy1), ImVec2(wb.x, iy1),
                     ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1));
    // Bottom-left corner
    dl->AddImageQuad(texCorner, ImVec2(wa.x, wb.y), ImVec2(wa.x, iy1), ImVec2(ix0, iy1), ImVec2(ix0, wb.y),
                     ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1));

    // Top border edge
    dl->AddImageQuad(texLine, ImVec2(ix0, wa.y), ImVec2(ix1, wa.y), ImVec2(ix1, iy0), ImVec2(ix0, iy0),
                     ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1));
    // Right border edge
    dl->AddImageQuad(texLine, ImVec2(wb.x, iy0), ImVec2(wb.x, iy1), ImVec2(ix1, iy1), ImVec2(ix1, iy0),
                     ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1));
    // Bottom border edge
    dl->AddImageQuad(texLine, ImVec2(ix1, wb.y), ImVec2(ix0, wb.y), ImVec2(ix0, iy1), ImVec2(ix1, iy1),
                     ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1));
    // Left border edge
    dl->AddImageQuad(texLine, ImVec2(wa.x, iy1), ImVec2(wa.x, iy0), ImVec2(ix0, iy0), ImVec2(ix0, iy1),
                     ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1));
  } else {
    dl->AddRectFilled(wa, wb, IM_COL32(17, 17, 119, 210), 18.f * s);
    dl->AddRect(wa, wb, IM_COL32(255, 255, 255, 235), 18.f * s, 0, 5.f * s);
    dl->AddRect(wa, wb, IM_COL32(0, 0, 255, 255), 18.f * s, 0, 2.f * s);
  }

  const float promptSz = 30.f * s;
  const ImVec2 pts = font->CalcTextSizeA(promptSz, FLT_MAX, 0.f, kPrompt[lang]);
  draw_shadow_text(dl, font, promptSz, ImVec2((wa.x + wb.x - pts.x) * 0.5f, wa.y + 56.f * s),
                   IM_COL32(255, 255, 255, 255), kPrompt[lang]);

  // Native Yes / No pill buttons (sel_on / sel_of)
  const float btnW = 160.f * s;
  const float btnH = 48.f * s;
  const float btnGap = 36.f * s;
  const float btnY = wb.y - bw - btnH - 22.f * s;
  const float startX = (wa.x + wb.x - (btnW * 2.f + btnGap)) * 0.5f;
  const ImVec2 yesA(startX, btnY), yesB(startX + btnW, btnY + btnH);
  const ImVec2 noA(startX + btnW + btnGap, btnY), noB(startX + btnW * 2.f + btnGap, btnY + btnH);

  const ImVec2 mouse = io.MousePos;
  const bool moved = io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f;
  const bool click = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
  auto inside = [&](ImVec2 a, ImVec2 b) { return mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y; };
  const int hoverBtn = inside(yesA, yesB) ? 1 : inside(noA, noB) ? 2 : 0;
  if (click && hoverBtn != 0) {
    g_exitAction.store(hoverBtn);
  } else if (moved && hoverBtn != 0 && hoverBtn != s_prevHover) {
    g_exitAction.store(hoverBtn == 1 ? 3 : 4);
  }
  s_prevHover = hoverBtn;

  auto draw_btn = [&](ImVec2 a, ImVec2 b, const char* label, bool selected) {
    const ImTextureID btex = selected ? texSelOn : texSelOf;
    if (btex != 0) {
      const float cap = (b.y - a.y) * 0.42f;
      dl->AddImage(btex, a, ImVec2(a.x + cap, b.y), ImVec2(0.f, 0.f), ImVec2(0.55f, 1.f));
      dl->AddImage(btex, ImVec2(a.x + cap, a.y), ImVec2(b.x - cap, b.y), ImVec2(0.55f, 0.f), ImVec2(0.95f, 1.f));
      dl->AddImage(btex, ImVec2(b.x - cap, a.y), b, ImVec2(0.55f, 0.f), ImVec2(0.f, 1.f));
    } else {
      const float br = (b.y - a.y) * 0.4f;
      dl->AddRectFilled(a, b, selected ? IM_COL32(28, 128, 235, 255) : IM_COL32(10, 26, 90, 235), br);
      dl->AddRect(a, b, IM_COL32(0, 60, 255, 255), br, 0, 2.f * s);
    }
    const float bsz = 26.f * s;
    const ImVec2 ls = font->CalcTextSizeA(bsz, FLT_MAX, 0.f, label);
    const float cy = (a.y + b.y) * 0.5f;
    draw_shadow_text(dl, font, bsz, ImVec2((a.x + b.x - ls.x) * 0.5f, cy - ls.y * 0.5f),
                     selected ? IM_COL32(255, 255, 255, 255) : IM_COL32(190, 205, 230, 230), label);
  };

  draw_btn(yesA, yesB, kYes[lang], st.selected_yes);
  draw_btn(noA, noB, kNo[lang], !st.selected_yes);
}

void draw() {
  draw_exit_confirm();
}

}  // namespace aurora::modern_hud
