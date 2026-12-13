// PC options menu glue (game side):
// - detects the game's Options screen (its hexagon icon textures) for the PC hexagon;
// - SH_SETAT test hook: settings changed at given times (automated screenshots, tests).
#define NOMINMAX
#include "platform.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "runtime.h"

extern "C" {
void aurora_pcmenu_set_options_screen(bool visible);
bool aurora_pcmenu_hide_game_ui();
double aurora_burst_elapsed();
}
namespace gxruntime::gxcore {
extern bool g_hide_ui_2d;
extern std::uint32_t g_hud_frame;
extern std::uint64_t g_watch_hash[8];
extern std::uint32_t g_watch_seen[8];
extern unsigned g_watch_count;
extern bool g_stage_active;
}  // namespace gxruntime::gxcore

namespace sh {
namespace {
namespace gxc = gxruntime::gxcore;

// Hexagon icons of the game's Options screen (texel hashes, 140x150 CI4).
constexpr uint64_t kOptionsHex[2] = {0x42c9bc618d433e21ull, 0x363f39cfb06b0cb9ull};


// SH_SETAT="t:key=v,key=v;t:key=v": at t seconds (SH_BURST clock) change those settings
// (aspect 0/1/2, scale, fs, vsync, hud, hudf, tex, aniso, shine, fps, pillar, btn, nitteam, hdfont,
// bettercam, dzl/dzr dead zones -1|0..50, invx/invy).
struct SetAt {
    double t;
    std::string changes;
};
std::vector<SetAt> g_setat;
size_t g_setat_next = 0;

void ParseSetAt() {
    const char* env = std::getenv("SH_SETAT");
    if (env == nullptr)
        return;
    std::string s = env;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t end = s.find(';', pos);
        if (end == std::string::npos)
            end = s.size();
        const std::string item = s.substr(pos, end - pos);
        const size_t colon = item.find(':');
        if (colon != std::string::npos)
            g_setat.push_back({std::atof(item.substr(0, colon).c_str()), item.substr(colon + 1)});
        pos = end + 1;
    }
}

void ApplySetAt(const std::string& changes) {
    size_t pos = 0;
    while (pos < changes.size()) {
        size_t end = changes.find(',', pos);
        if (end == std::string::npos)
            end = changes.size();
        const std::string kv = changes.substr(pos, end - pos);
        pos = end + 1;
        const size_t eq = kv.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = kv.substr(0, eq);
        const double v = std::atof(kv.c_str() + eq + 1);
        const int i = int(v);
        Settings& g = g_settings;
        if (k == "aspect")
            g.aspect = i == 1 ? Aspect::Wide16x9 : i == 2 ? Aspect::Auto : Aspect::Standard4x3;
        else if (k == "scale")
            g.internal_scale = float(v);
        else if (k == "fs")
            g.fullscreen = i != 0;
        else if (k == "vsync")
            g.vsync = i != 0;
        else if (k == "hud")
            g.hud_layout = i, g.hud_wide = i != 0;
        else if (k == "hudf")
            g.hud_filter = i;
        else if (k == "tex")
            g.texture_smooth = i != 0;
        else if (k == "aniso")
            g.anisotropy = unsigned(i);
        else if (k == "shine")
            g.model_shine = i != 0;
        else if (k == "fps")
            g.show_fps = i != 0;
        else if (k == "pillar")
            g.pillarbox_2d = i != 0;
        else if (k == "menu43")
            g.menus_4x3 = i != 0;
        else if (k == "btn")
            g.button_style = i;
        else if (k == "tbhoming")
            g.nitpick_team_blast_homing = i != 0;
        else if (k == "nitteam")
            g.nitpick_team_select = i != 0;
        else if (k == "ringlod")
            g.nitpick_ring_lod = i != 0;
        else if (k == "fps2p")
            g.two_player_60 = i != 0;
        else if (k == "dzl")  // dead zones: -1 original, else percent
            g.deadzone_left = std::min(i, 50);
        else if (k == "dzr")
            g.deadzone_right = std::min(i, 50);
        else if (k == "invx")
            g.invert_camera_x = i != 0;
        else if (k == "invy")
            g.invert_camera_y = i != 0;
        else if (k == "subbg")
            g.subtitle_bg = i;
        else if (k == "subsize")
            g.subtitle_size = i;
    }
    Log("SH_SETAT: %s", changes.c_str());
    SettingsApplyRenderer();
}

}  // namespace

void PcMenuInit() {
    gxc::g_watch_hash[0] = kOptionsHex[0];
    gxc::g_watch_hash[1] = kOptionsHex[1];
    gxc::g_watch_count = 2;
    OptionsHexInit();
    PauseOptionsInit();
    MenuAssetsInit();
    ParseSetAt();
}

void PcMenuFrame() {
    bool options = false;
    for (int i = 0; i < 2; i++)
        if (gxc::g_watch_seen[i] != 0 && gxc::g_hud_frame - gxc::g_watch_seen[i] <= 3)
            options = true;
    aurora_pcmenu_set_options_screen(false);  // the PC hexagon is the entry there now
    // PC menu up in a stage: the game's 2D (pause box, HUD) is left out of the frames, so the
    // menu's blurred backdrop is the scene alone. On the Options screen everything is 2D: kept.
    gxc::g_hide_ui_2d = (aurora_pcmenu_hide_game_ui() && gxc::g_stage_active);

    if (g_setat_next < g_setat.size() && aurora_burst_elapsed() >= g_setat[g_setat_next].t)
        ApplySetAt(g_setat[g_setat_next++].changes);  // re-enters PcMenuFrame through SettingsUpdateFrame
}

}  // namespace sh
