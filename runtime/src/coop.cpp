// 2P mode: device panel on ADV_2P and the Co-op settings menu (aurora draws both); assignment
// applied on the game thread before PADRead.
// Notas: docs/notas_codigo.md#coop
#include <SDL3/SDL_gamepad.h>
#include <dolphin/pad.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>

#include "native_menu.h"
#include "ppc_recomp_shared.h"
#include "runtime.h"

extern "C" {
// Layout shared with lib/GXRuntime/graphics/aurora/lib/pc_menu.hpp.
struct AuroraCoopState {
    bool panel;            // the 2P mode list is on screen
    int32_t pads;          // connected controllers (up to 4), by connection order
    uint32_t pad_id[4];    // SDL joystick instance id (0x7FFFFFF0: the test input SH_AUTOINPUT)
    int32_t pad_port[4];   // port it drives, -1 none
    int32_t pad_type[4];   // PADControllerType
    int32_t kb_port;       // port the keyboard drives, -1 none
    int32_t start_key;     // SDL scancodes of the keyboard's START and GameCube X
    int32_t x_key;
};
void aurora_coop_set_state(const AuroraCoopState* state);
bool aurora_coop_take_assign(int32_t* p1, int32_t* p2);
bool aurora_coop_menu_open();
uint32_t aurora_pcmenu_take_sounds();
}

namespace sh {
namespace {
constexpr uint32_t kAdv2pExec = 0x90010140u;  // fn_1_10054
uint32_t g_frame = 0;
uint32_t g_seen = 0;  // g_frame when ADV_2P Exec last ran
int32_t g_mode = -1, g_state = -1;


void Adv2pExec(PPCContext& __restrict ctx, uint8_t* base) {
    const uint32_t self = ctx.r[3];
    const int32_t mode = int32_t(Read32(self + 0x28u)), state = int32_t(Read32(self + 0x2Cu));
    if (mode != g_mode || state != g_state) {
        Log("coop: menu 2P modo %d estado %d", int(mode), int(state));
        g_mode = mode, g_state = state;
    }
    g_seen = g_frame;
    // The Co-op menu's sounds, with the game's own menu sounds (cursor, decide, back).
    if (const uint32_t snd = aurora_pcmenu_take_sounds()) {
        if (snd & 1u)
            sh::menu::PlaySe(ctx, base, sh::menu::kSeCursor);
        if (snd & 2u)
            sh::menu::PlaySe(ctx, base, sh::menu::kSeDecide);
        if (snd & 4u)
            sh::menu::PlaySe(ctx, base, sh::menu::kSeBack);
    }
    ctx.r[3] = self;
    sub_90010140(ctx, base);
}

int KeyFor(uint32_t port, PADButton button) {
    u32 n = 0;
    const PADKeyButtonBinding* b = PADGetKeyButtonBindings(port, &n);
    if (b == nullptr)
        return 0;
    for (u32 i = 0; i < n; ++i)
        if (b[i].padButton == button && b[i].scancode > 0)
            return b[i].scancode;
    return 0;
}

// Controller index (aurora's order) of an SDL instance id, -1 when it is gone.
int IndexOf(uint32_t id) {
    const u32 n = PADCount();
    for (u32 i = 0; i < n; ++i)
        if (SDL_Gamepad* g = PADGetSDLGamepadForIndex(i); g != nullptr && uint32_t(SDL_GetGamepadID(g)) == id)
            return int(i);
    return -1;
}

}  // namespace

void CoopInit() { SetRelOverride(kAdv2pExec, &Adv2pExec); }

void CoopFrame() {
    ++g_frame;
    const bool panel = g_frame - g_seen <= 2u && g_mode == 5 && !StageLoaded();
    AuroraCoopState st{};
    st.panel = panel;
    st.kb_port = -1;
    if (panel || aurora_coop_menu_open()) {
        struct Pad {
            uint32_t id;
            int index;
        };
        Pad pads[4];
        int np = 0;
        const u32 n = PADCount();
        for (u32 i = 0; i < n && np < 4; ++i)
            if (SDL_Gamepad* g = PADGetSDLGamepadForIndex(i); g != nullptr)
                pads[np++] = {uint32_t(SDL_GetGamepadID(g)), int(i)};
        std::sort(pads, pads + np, [](const Pad& a, const Pad& b) { return a.id < b.id; });
        int port_of[4] = {-1, -1, -1, -1};
        for (int p = 0; p < 4; ++p)
            if (const int32_t idx = PADGetIndexForPort(u32(p)); idx >= 0)
                for (int k = 0; k < np; ++k)
                    if (pads[k].index == idx)
                        port_of[k] = p;
        // Tests: SH_AUTOINPUT is a controller on port 0 (it drives pad 1 without any device).
        static const bool s_test_pad = std::getenv("SH_AUTOINPUT") != nullptr;
        if (s_test_pad && PADGetIndexForPort(0) < 0 && np < 4) {
            for (int k = np; k > 0; --k)
                pads[k] = pads[k - 1], port_of[k] = port_of[k - 1];
            pads[0] = {0x7FFFFFF0u, -1};  // no such SDL id: claims of it change nothing
            port_of[0] = 0;
            ++np;
        }
        st.pads = np;
        for (int k = 0; k < np; ++k) {
            st.pad_id[k] = pads[k].id;
            st.pad_port[k] = port_of[k];
            st.pad_type[k] = pads[k].index >= 0 ? int32_t(PADGetControllerTypeForIndex(u32(pads[k].index))) : 0;
        }
        u32 nb = 0;
        st.kb_port = PADGetKeyButtonBindings(u32(KeyboardPort()), &nb) != nullptr ? KeyboardPort() : -1;
        if (st.kb_port >= 0) {
            st.start_key = KeyFor(u32(st.kb_port), PAD_BUTTON_START);
            st.x_key = KeyFor(u32(st.kb_port), PAD_BUTTON_X);
        }
    }
    aurora_coop_set_state(&st);
}

// keyboard_player as the ini has it while the Co-op menu overrides it (0: no override), and the
// Co-op value. The assignment only lasts the session: SettingsSave writes the ini value back unless
// the player changed keyboard_player in the PC menu afterwards.
static int g_kb_ini = 0;
static int g_kb_coop = 0;

int CoopIniKeyboardPlayer() {
    if (g_kb_ini != 0 && g_settings.keyboard_player == g_kb_coop)
        return g_kb_ini;
    g_kb_ini = 0;
    return g_settings.keyboard_player;
}

// Device codes from the menu: 0 keyboard, -1 nobody, else a controller's SDL instance id.
void CoopApplyPending() {
    int32_t dev[2];
    if (!aurora_coop_take_assign(&dev[0], &dev[1]))
        return;
    for (int p = 0; p < 2; ++p) {
        if (dev[p] > 0) {
            if (const int idx = IndexOf(uint32_t(dev[p])); idx >= 0)
                PADSetPortForIndex(u32(idx), u32(p));
        } else if (PADGetIndexForPort(u32(p)) >= 0) {
            PADClearPort(u32(p));  // the keyboard (or nobody): no controller on that port
        }
    }
    const int kb = dev[1] == 0 ? 2 : 1;
    if (g_kb_ini == 0)
        g_kb_ini = g_settings.keyboard_player;
    g_kb_coop = kb;
    g_settings.keyboard_player = kb;
    Log("coop: J1 = %s, J2 = %s", dev[0] == 0 ? "teclado" : dev[0] > 0 ? "mando" : "nadie",
        dev[1] == 0 ? "teclado" : dev[1] > 0 ? "mando" : "nadie");
}

}  // namespace sh
