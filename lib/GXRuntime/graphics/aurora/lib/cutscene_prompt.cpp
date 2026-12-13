// On-screen skip prompt for cutscenes, videos and credits (runtime cutscene_skip.cpp publishes its state).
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


std::mutex g_cutsceneMutex;
AuroraCutsceneSkipState g_cutsceneState{};

void draw_shadow_text(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, ImU32 col, const char* txt) {
  const float so = std::max(1.f, size * 0.075f);
  dl->AddText(font, size, ImVec2(pos.x + so, pos.y + so), IM_COL32(0, 0, 10, 200), txt);
  dl->AddText(font, size, pos, col, txt);
}
}  // namespace

extern "C" {
void aurora_set_cutscene_skip_state(const AuroraCutsceneSkipState* state) {
  std::lock_guard lk{g_cutsceneMutex};
  if (state != nullptr)
    g_cutsceneState = *state;
  else
    g_cutsceneState = {};
}

}  // extern "C"

namespace aurora::cutscene_prompt {

static void draw_cutscene_skip() {
  AuroraCutsceneSkipState st{};
  {
    std::lock_guard lk{g_cutsceneMutex};
    st = g_cutsceneState;
  }
  if (!st.visible || pcmenu::is_open())
    return;

  const ImVec2 ds = ImGui::GetIO().DisplaySize;
  if (ds.x < 160.f || ds.y < 120.f)
    return;

  ImFont* font = imgui::g_menuFont != nullptr ? imgui::g_menuFont : ImGui::GetFont();
  ImDrawList* dl = ImGui::GetForegroundDrawList();

  const float s = std::clamp(std::min(ds.x / 1920.f, ds.y / 1080.f), 0.55f, 2.5f);
  const float margin = 36.f * s;
  const int lang = std::clamp(static_cast<int>(st.lang), 0, 4);

  static const char* const kHoldLabel[5] = {
      "Hold to Skip",
      "Halten: Überspringen",
      "Maintenir : Passer",
      "Mantén para saltar",
      "Tieni per saltare",
  };
  static const char* const kPressLabel[5] = {
      "Skip",
      "Überspringen",
      "Passer",
      "Saltar",
      "Salta",
  };
  static const char* const kPressCredits[5] = {
      "Skip Credits",
      "Abspann überspringen",
      "Passer les crédits",
      "Saltar créditos",
      "Salta crediti",
  };

  const char* label = st.hold_mode ? kHoldLabel[lang] : (st.is_credits ? kPressCredits[lang] : kPressLabel[lang]);
  const float fontSz = 24.f * s;
  const ImVec2 ts = font->CalcTextSizeA(fontSz, FLT_MAX, 0.f, label);

  if (st.hold_mode) {
    const float ringR = 23.f * s;
    const float iconH = 34.f * s;
    const float padX = 16.f * s;
    const float padY = 10.f * s;
    const float gap = 14.f * s;
    const float pillH = std::max(ringR * 2.f + padY * 2.f, ts.y + padY * 2.f);
    const float pillW = padX + ringR * 2.f + gap + ts.x + padX + 4.f * s;
    const ImVec2 a(ds.x - margin - pillW, ds.y - margin - pillH);
    const ImVec2 b(a.x + pillW, a.y + pillH);
    const float rad = pillH * 0.5f;
    const float cy = (a.y + b.y) * 0.5f;

    dl->AddRectFilled(a, b, IM_COL32(10, 14, 24, 198), rad);
    dl->AddRect(a, b, IM_COL32(255, 255, 255, 48), rad, 0, 1.5f * s);

    const ImVec2 center(a.x + padX + ringR, cy);
    // Track ring
    dl->AddCircle(center, ringR, IM_COL32(255, 255, 255, 55), 48, 3.6f * s);

    // BOTW / Sonic Frontiers clockwise hold progress arc
    const float p = std::clamp(st.progress, 0.f, 1.f);
    if (p > 0.005f) {
      constexpr float kPi = 3.14159265f;
      const float a0 = -kPi * 0.5f;
      const float a1 = a0 + 2.f * kPi * p;
      const int g = static_cast<int>(214.f + (236.f - 214.f) * p);
      const int bl = static_cast<int>(255.f * (1.f - 0.65f * p));
      const ImU32 arcCol = IM_COL32(static_cast<int>(68.f + 187.f * p), g, bl, 255);
      dl->PathClear();
      dl->PathArcTo(center, ringR, a0, a1, 48);
      dl->PathStroke(IM_COL32(68, 214, 255, 70), ImDrawFlags_None, 7.5f * s);
      dl->PathClear();
      dl->PathArcTo(center, ringR, a0, a1, 48);
      dl->PathStroke(arcCol, ImDrawFlags_None, 4.0f * s);
    }

    // Existing button PNG from SonicHeroes.pak (menu/buttons/btn_*).
    const char* btnName = (st.style == 3) ? "btn_ps_circle" : (st.style == 2) ? "btn_xb_b" : "btn_gc_b";
    float tw = 0.f, th = 0.f;
    const uint64_t tid = pcmenu::get_image_tex(btnName, &tw, &th);
    if (tid != 0 && th > 0.f) {
      const float iw = iconH * (tw / th);
      dl->AddImage(tid, ImVec2(center.x - iw * 0.5f, center.y - iconH * 0.5f),
                   ImVec2(center.x + iw * 0.5f, center.y + iconH * 0.5f));
    } else {
      const float btnR = 16.f * s;
      dl->AddCircleFilled(center, btnR, IM_COL32(218, 46, 46, 255), 32);
      const float bsz = 19.f * s;
      const ImVec2 bts = font->CalcTextSizeA(bsz, FLT_MAX, 0.f, "B");
      draw_shadow_text(dl, font, bsz, ImVec2(center.x - bts.x * 0.5f, center.y - bts.y * 0.5f),
                       IM_COL32(255, 255, 255, 255), "B");
    }

    draw_shadow_text(dl, font, fontSz, ImVec2(center.x + ringR + gap, cy - ts.y * 0.5f),
                     IM_COL32(245, 248, 255, 255), label);
  } else {
    // Existing Start / Menu / Options button PNG from SonicHeroes.pak (menu/buttons/btn_*).
    const char* startName = (st.style == 3) ? "btn_ps_options" : (st.style == 2) ? "btn_xb_menu" : "btn_gc_start";
    float tw = 0.f, th = 0.f;
    const uint64_t tid = pcmenu::get_image_tex(startName, &tw, &th);
    const char* keyName = (st.style == 3) ? "OPTIONS" : "START";
    const float ksz = 18.f * s;
    const ImVec2 ks = font->CalcTextSizeA(ksz, FLT_MAX, 0.f, keyName);

    const float padX = 16.f * s;
    const float padY = 10.f * s;
    const float gap = 12.f * s;
    const float iconH = 32.f * s;
    const float capW = (tid != 0 && th > 0.f) ? (iconH * tw / th) : (ks.x + 22.f * s);
    const float capH = (tid != 0 && th > 0.f) ? iconH : (ks.y + 10.f * s);
    const float pillH = std::max(capH, ts.y) + padY * 2.f;
    const float pillW = padX + capW + gap + ts.x + padX + 4.f * s;
    const ImVec2 a(ds.x - margin - pillW, ds.y - margin - pillH);
    const ImVec2 b(a.x + pillW, a.y + pillH);
    const float rad = pillH * 0.5f;
    const float cy = (a.y + b.y) * 0.5f;

    dl->AddRectFilled(a, b, IM_COL32(10, 14, 24, 198), rad);
    dl->AddRect(a, b, IM_COL32(255, 255, 255, 48), rad, 0, 1.5f * s);

    if (tid != 0 && th > 0.f) {
      dl->AddImage(tid, ImVec2(a.x + padX, cy - capH * 0.5f), ImVec2(a.x + padX + capW, cy + capH * 0.5f));
    } else {
      const ImVec2 ka(a.x + padX, cy - capH * 0.5f);
      const ImVec2 kb(ka.x + capW, cy + capH * 0.5f);
      dl->AddRectFilled(ka, kb, IM_COL32(36, 44, 66, 255), capH * 0.5f);
      dl->AddRect(ka, kb, IM_COL32(220, 232, 255, 210), capH * 0.5f, 0, 1.5f * s);
      draw_shadow_text(dl, font, ksz, ImVec2((ka.x + kb.x - ks.x) * 0.5f, cy - ks.y * 0.5f),
                       IM_COL32(255, 255, 255, 255), keyName);
    }
    draw_shadow_text(dl, font, fontSz, ImVec2(a.x + padX + capW + gap, cy - ts.y * 0.5f),
                     IM_COL32(245, 248, 255, 255), label);
  }
}

void draw() {
  draw_cutscene_skip();
}

}  // namespace aurora::cutscene_prompt
