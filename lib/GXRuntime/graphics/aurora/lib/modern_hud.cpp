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
std::mutex g_hudMutex;
AuroraHudState g_hudState{};

std::mutex g_cutsceneMutex;
AuroraCutsceneSkipState g_cutsceneState{};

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
void aurora_set_hud_state(const AuroraHudState* state) {
  std::lock_guard lk{g_hudMutex};
  if (state != nullptr)
    g_hudState = *state;
  else
    g_hudState = {};
}

void aurora_set_cutscene_skip_state(const AuroraCutsceneSkipState* state) {
  std::lock_guard lk{g_cutsceneMutex};
  if (state != nullptr)
    g_cutsceneState = *state;
  else
    g_cutsceneState = {};
}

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

static void draw_gameplay_hud() {
  AuroraHudState st{};
  {
    std::lock_guard lk{g_hudMutex};
    st = g_hudState;
  }
  if (!st.visible || pcmenu::is_open())
    return;

  const ImVec2 ds = ImGui::GetIO().DisplaySize;
  if (ds.x < 160.f || ds.y < 120.f)
    return;

  ImFont* font = imgui::g_hudFont != nullptr ? imgui::g_hudFont : ImGui::GetFont();
  ImDrawList* dl = ImGui::GetBackgroundDrawList();

  const float s = std::clamp(std::min(ds.x / 1920.f, ds.y / 1080.f), 0.55f, 2.5f);
  const float margin = 34.f * s;
  const float t = static_cast<float>(ImGui::GetTime());

  static const ImU32 kAccent[3] = {
      IM_COL32(45, 140, 255, 255),  // Speed: blue
      IM_COL32(255, 184, 28, 255),  // Fly: amber/yellow
      IM_COL32(255, 59, 59, 255),   // Power: red
  };
  static const char* const kShort[3] = {"SPD", "FLY", "PWR"};
  const int kind = std::clamp(static_cast<int>(st.leader_kind), 0, 2);
  const ImU32 accent = kAccent[kind];

  const ImU32 cardBg = IM_COL32(10, 14, 24, 182);
  const ImU32 cardBorder = IM_COL32(255, 255, 255, 38);
  const ImU32 labelCol = IM_COL32(185, 200, 224, 235);
  const ImU32 valueCol = IM_COL32(255, 255, 255, 255);

  // ---- Top-Left Panel: Score, Time, Rings (shifted below FPS overlay) ----
  {
    const float cardW = 336.f * s;
    const float cardH = 148.f * s;
    const ImVec2 a(margin, margin + 18.f * s);
    const ImVec2 b(a.x + cardW, a.y + cardH);
    const float rad = 14.f * s;

    dl->AddRectFilled(a, b, cardBg, rad);
    dl->AddRect(a, b, cardBorder, rad, 0, 1.5f * s);
    dl->AddRectFilled(ImVec2(a.x + 8.f * s, a.y + 12.f * s), ImVec2(a.x + 13.f * s, b.y - 12.f * s), accent,
                      2.5f * s);

    const float labelSz = 22.f * s;
    const float valSz = 31.f * s;
    const float lx = a.x + 24.f * s;
    const float rx = b.x - 18.f * s;

    char scoreBuf[16];
    std::snprintf(scoreBuf, sizeof scoreBuf, "%06d", std::max(0, st.score));
    char timeBuf[16];
    std::snprintf(timeBuf, sizeof timeBuf, "%02d:%02d.%02d", std::clamp(st.minutes, 0, 99),
                  std::clamp(st.seconds, 0, 59), std::clamp(st.centis, 0, 99));
    char ringBuf[16];
    std::snprintf(ringBuf, sizeof ringBuf, "%03d", std::clamp(st.rings, 0, 999));

    const float rowY[3] = {a.y + 14.f * s, a.y + 56.f * s, a.y + 98.f * s};
    const float rowH = 38.f * s;

    // Row 0: SCORE
    draw_shadow_text(dl, font, labelSz, ImVec2(lx, rowY[0] + (rowH - labelSz) * 0.5f), labelCol, "SCORE");
    {
      const float tw = font->CalcTextSizeA(valSz, FLT_MAX, 0.f, scoreBuf).x;
      draw_shadow_text(dl, font, valSz, ImVec2(rx - tw, rowY[0] + (rowH - valSz) * 0.5f), valueCol, scoreBuf);
    }

    // Row 1: TIME
    draw_shadow_text(dl, font, labelSz, ImVec2(lx, rowY[1] + (rowH - labelSz) * 0.5f), labelCol, "TIME");
    {
      const float tw = font->CalcTextSizeA(valSz, FLT_MAX, 0.f, timeBuf).x;
      draw_shadow_text(dl, font, valSz, ImVec2(rx - tw, rowY[1] + (rowH - valSz) * 0.5f), valueCol, timeBuf);
    }

    // Row 2: RINGS + ring emblem
    const float cy2 = rowY[2] + rowH * 0.5f;
    const float ringR = 9.5f * s;
    const ImVec2 ringC(lx + ringR, cy2);
    dl->AddCircle(ringC, ringR, IM_COL32(255, 212, 56, 255), 24, 3.2f * s);
    draw_shadow_text(dl, font, labelSz, ImVec2(lx + ringR * 2.f + 8.f * s, rowY[2] + (rowH - labelSz) * 0.5f),
                     IM_COL32(255, 224, 96, 255), "RINGS");
    {
      ImU32 ringCol = IM_COL32(255, 226, 82, 255);
      if (st.rings == 0) {
        const float pulse = 0.5f + 0.5f * std::sin(t * 7.5f);
        const int g = static_cast<int>(70.f + 100.f * pulse);
        ringCol = IM_COL32(255, g, 55, 255);
      }
      const float tw = font->CalcTextSizeA(valSz, FLT_MAX, 0.f, ringBuf).x;
      draw_shadow_text(dl, font, valSz, ImVec2(rx - tw, rowY[2] + (rowH - valSz) * 0.5f), ringCol, ringBuf);
    }
  }

  // ---- Bottom-Left Pill: Lives ----
  {
    const float pillW = 152.f * s;
    const float pillH = 54.f * s;
    const ImVec2 a(margin, ds.y - margin - pillH);
    const ImVec2 b(a.x + pillW, a.y + pillH);
    const float rad = pillH * 0.5f;

    dl->AddRectFilled(a, b, cardBg, rad);
    dl->AddRect(a, b, cardBorder, rad, 0, 1.5f * s);

    const float cy = (a.y + b.y) * 0.5f;
    const ImVec2 emb(a.x + 28.f * s, cy);
    dl->AddCircleFilled(emb, 13.f * s, accent, 24);
    dl->AddCircle(emb, 13.f * s, IM_COL32(255, 255, 255, 190), 24, 1.8f * s);
    {
      const float esz = 16.f * s;
      const char* ch = kShort[kind];
      const ImVec2 ts = font->CalcTextSizeA(esz, FLT_MAX, 0.f, ch);
      draw_shadow_text(dl, font, esz, ImVec2(emb.x - ts.x * 0.5f, emb.y - ts.y * 0.5f), valueCol, ch);
    }

    char lifeBuf[16];
    std::snprintf(lifeBuf, sizeof lifeBuf, "x %02d", std::max(0, st.lives));
    const float lsz = 30.f * s;
    draw_shadow_text(dl, font, lsz, ImVec2(a.x + 54.f * s, cy - lsz * 0.52f), valueCol, lifeBuf);
  }

  // ---- Top-Right Card: Team Blast Gauge ----
  {
    const float cardW = 310.f * s;
    const float cardH = 74.f * s;
    const ImVec2 a(ds.x - margin - cardW, margin);
    const ImVec2 b(a.x + cardW, a.y + cardH);
    const float rad = 14.f * s;

    const bool blastActive = st.team_blast_active > 0.01f;
    const bool ready = !blastActive && st.team_blast >= 0.999f;
    const float fillFrac = blastActive ? std::clamp(st.team_blast_active, 0.f, 1.f)
                                       : std::clamp(st.team_blast, 0.f, 1.f);

    const float pulse = 0.5f + 0.5f * std::sin(t * 6.5f);
    const ImU32 border = ready ? IM_COL32(255, 224, 90, static_cast<int>(140.f + 115.f * pulse))
                               : blastActive ? IM_COL32(100, 235, 255, 220) : cardBorder;

    dl->AddRectFilled(a, b, cardBg, rad);
    dl->AddRect(a, b, border, rad, 0, (ready || blastActive) ? 2.2f * s : 1.5f * s);

    const char* title = blastActive ? "BLAST ACTIVE!" : ready ? "TEAM BLAST READY!" : "TEAM BLAST";
    const float tsz = 20.f * s;
    const ImU32 titleCol = ready ? IM_COL32(255, 228, 96, 255)
                                 : blastActive ? IM_COL32(120, 240, 255, 255) : labelCol;
    draw_shadow_text(dl, font, tsz, ImVec2(a.x + 16.f * s, a.y + 10.f * s), titleCol, title);

    char pctBuf[16];
    std::snprintf(pctBuf, sizeof pctBuf, "%d%%", static_cast<int>(std::lround(fillFrac * 100.f)));
    const float pw = font->CalcTextSizeA(tsz, FLT_MAX, 0.f, pctBuf).x;
    draw_shadow_text(dl, font, tsz, ImVec2(b.x - 16.f * s - pw, a.y + 10.f * s), valueCol, pctBuf);

    const ImVec2 barA(a.x + 16.f * s, a.y + 40.f * s);
    const ImVec2 barB(b.x - 16.f * s, a.y + 57.f * s);
    const float barR = (barB.y - barA.y) * 0.5f;
    dl->AddRectFilled(barA, barB, IM_COL32(255, 255, 255, 28), barR);

    if (fillFrac > 0.005f) {
      const float fillX = barA.x + (barB.x - barA.x) * fillFrac;
      const ImVec2 fillB(std::max(barA.x + barR * 2.f, fillX), barB.y);
      const ImU32 cL = blastActive ? IM_COL32(70, 220, 255, 255)
                                   : ready ? IM_COL32(255, 196, 48, 255) : IM_COL32(45, 175, 255, 255);
      const ImU32 cR = blastActive ? IM_COL32(255, 95, 215, 255)
                                   : ready ? IM_COL32(255, 248, 165, 255) : IM_COL32(255, 214, 66, 255);
      dl->AddRectFilledMultiColor(barA, fillB, cL, cR, cR, cL);
      dl->AddRect(barA, fillB, IM_COL32(255, 255, 255, 80), 2.f * s, 0, 1.f * s);
    }
  }

  // ---- Bottom-Right Pill: Formation & Level-Up Indicator ----
  {
    const float badgeW = 76.f * s;
    const float badgeH = 50.f * s;
    const float gap = 8.f * s;
    const float pad = 10.f * s;
    const float pillW = pad * 2.f + badgeW * 3.f + gap * 2.f;
    const float pillH = badgeH + pad * 2.f;
    const ImVec2 a(ds.x - margin - pillW, ds.y - margin - pillH);
    const ImVec2 b(a.x + pillW, a.y + pillH);
    const float rad = 16.f * s;

    dl->AddRectFilled(a, b, cardBg, rad);
    dl->AddRect(a, b, cardBorder, rad, 0, 1.5f * s);

    static const uint8_t kAccentRgb[3][3] = {
        {45, 140, 255},  // Speed: blue
        {255, 184, 28},  // Fly: amber
        {255, 59, 59},   // Power: red
    };
    const float bsz = 19.f * s;
    const float pipR = 4.2f * s;
    const float pipStep = 14.5f * s;
    const float maxPulse = 0.65f + 0.35f * std::sin(t * 5.5f);

    for (int i = 0; i < 3; ++i) {
      const bool active = i == kind;
      const bool locked = st.locked[i] != 0;
      const int lv = std::clamp(static_cast<int>(st.levels[i]), 0, 3);
      const ImVec2 ba(a.x + pad + static_cast<float>(i) * (badgeW + gap), a.y + pad);
      const ImVec2 bb(ba.x + badgeW, ba.y + badgeH);
      const ImU32 fill = active ? kAccent[i] : (locked ? IM_COL32(255, 255, 255, 8) : IM_COL32(255, 255, 255, 16));
      dl->AddRectFilled(ba, bb, fill, 10.f * s);

      if (active) {
        dl->AddRect(ba, bb, IM_COL32(255, 255, 255, 210), 10.f * s, 0, 1.6f * s);
      } else if (lv == 3 && !locked) {
        const ImU32 maxBorder = IM_COL32(kAccentRgb[i][0], kAccentRgb[i][1], kAccentRgb[i][2], 145);
        dl->AddRect(ba, bb, maxBorder, 10.f * s, 0, 1.1f * s);
      }

      const ImVec2 ts = font->CalcTextSizeA(bsz, FLT_MAX, 0.f, kShort[i]);
      const ImU32 tc = active ? valueCol : (locked ? IM_COL32(140, 148, 164, 130) : IM_COL32(180, 192, 212, 185));
      const float labelTop = ba.y + 5.f * s;
      const float labelH = 24.f * s;
      draw_shadow_text(dl, font, bsz, ImVec2((ba.x + bb.x - ts.x) * 0.5f, labelTop + (labelH - ts.y) * 0.5f), tc,
                       kShort[i]);

      // 3 Level-Up pips (Lv. 0..3) centered near the bottom of the badge
      const float cx = (ba.x + bb.x) * 0.5f;
      const float pipY = bb.y - 11.f * s;
      for (int j = 0; j < 3; ++j) {
        const ImVec2 pc(cx + static_cast<float>(j - 1) * pipStep, pipY);
        if (j < lv) {
          const ImU32 haloCol = active
                                    ? IM_COL32(255, 255, 255, 85)
                                    : IM_COL32(kAccentRgb[i][0], kAccentRgb[i][1], kAccentRgb[i][2], 90);
          const ImU32 mainCol = active ? IM_COL32(255, 255, 255, 255) : kAccent[i];
          dl->AddCircleFilled(pc, pipR + 2.2f * s, haloCol, 16);
          dl->AddCircleFilled(pc, pipR, mainCol, 16);
          dl->AddCircleFilled(pc, pipR * 0.45f, IM_COL32(255, 255, 255, 235), 12);
          if (lv == 3) {
            const int rimA = static_cast<int>(135.f * maxPulse);
            dl->AddCircle(pc, pipR + 0.8f * s, IM_COL32(255, 255, 255, rimA), 16, 1.1f * s);
          }
        } else {
          const ImU32 unlitFill = active ? IM_COL32(0, 0, 0, 95) : IM_COL32(255, 255, 255, 24);
          const ImU32 unlitRing = IM_COL32(255, 255, 255, active ? 75 : 42);
          dl->AddCircleFilled(pc, pipR, unlitFill, 16);
          dl->AddCircle(pc, pipR, unlitRing, 16, 1.0f * s);
        }
      }

      if (locked) {
        dl->AddRectFilled(ba, bb, IM_COL32(8, 10, 16, 115), 10.f * s);
        const float xPad = 14.f * s;
        const float yPad = 9.f * s;
        const ImU32 xCol = IM_COL32(255, 64, 64, 230);
        dl->AddLine(ImVec2(ba.x + xPad, ba.y + yPad), ImVec2(bb.x - xPad, bb.y - yPad), xCol, 2.4f * s);
        dl->AddLine(ImVec2(bb.x - xPad, ba.y + yPad), ImVec2(ba.x + xPad, bb.y - yPad), xCol, 2.4f * s);
      }
    }
  }
}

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

  ImFont* font = imgui::g_hudFont != nullptr ? imgui::g_hudFont : ImGui::GetFont();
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

  ImFont* font = imgui::g_hudFont != nullptr ? imgui::g_hudFont : ImGui::GetFont();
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
  draw_gameplay_hud();
  draw_cutscene_skip();
  draw_exit_confirm();
}

}  // namespace aurora::modern_hud
