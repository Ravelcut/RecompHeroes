// 2P mode: device panel on ADV_2P and the Co-op settings menu (aurora draws both); assignment
// applied on the game thread before PADRead.
// Notas: docs/notas_codigo.md#coop
#include <aurora/key_prompt.hpp>
#include <aurora/pad_prompt.hpp>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_keyboard.h>
#include <dolphin/pad.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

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
    CoopLock(true);  // also when 2P was reached some other way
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
        std::lock_guard lock{aurora::input::g_GameControllersMutex};
        u32 nb = 0;
        st.kb_port = PADGetKeyButtonBindings(u32(KeyboardPort()), &nb) != nullptr ? KeyboardPort() : -1;
        if (st.kb_port >= 0) {
            st.start_key = KeyFor(u32(st.kb_port), PAD_BUTTON_START);
            st.x_key = KeyFor(u32(st.kb_port), PAD_BUTTON_X);
        }
    }
    aurora_coop_set_state(&st);
}

// Who drives player 1 and 2 (ports 0 and 1). Devices: 0 the keyboard, -1 nobody, else a
// controller's SDL instance id (kTestPad: SH_AUTOINPUT). Outside 2P the last device something was
// pressed on is player 1 and the next one (another controller, else the keyboard) player 2, so with
// a controller and the keyboard the game sees two pads and 2P can start. Choosing 2P on the main
// menu locks the pair until the main menu's cursor runs again; the Co-op menu changes the locked
// pair. Game thread, before PADRead.
namespace {
constexpr int32_t kKeyboard = 0, kNobody = -1;
constexpr int32_t kTestPad = 0x7FFFFFF0;
constexpr uint32_t kMaxPads = 8;

struct Seen {
    int32_t dev;
    uint32_t touch;  // g_touches when last pressed (0: never)
    bool held;
};
Seen g_dev[kMaxPads + 2] = {};  // + keyboard and test pad
int g_ndev = 0;
uint32_t g_touches = 0;
bool g_locked = false;
int32_t g_pair[2] = {kNobody, kNobody};  // locked player 1 / 2
int32_t g_cur[2] = {kNobody, kNobody};   // applied this frame
int g_kb_port = 0;                       // port with the keyboard's bindings (0 or 1)
bool g_logged = false;

Seen& Track(int32_t dev, bool active) {
    int i = 0;
    while (i < g_ndev && g_dev[i].dev != dev)
        ++i;
    if (i == g_ndev)
        g_dev[g_ndev++] = {dev, 0, false};
    Seen& s = g_dev[i];
    if (active && !s.held) {
        s.touch = ++g_touches;
        if (!g_locked && dev != g_cur[0])
            Log("input: pulsado en %s %d", dev == kKeyboard ? "teclado" : "mando", int(dev));
    }
    s.held = active;
    return s;
}

bool KeyboardActive() {
    std::lock_guard lock{aurora::input::g_GameControllersMutex};
    int nk = 0;
    const bool* keys = SDL_GetKeyboardState(&nk);
    u32 n = 0;
    if (keys == nullptr)
        return false;
    if (const PADKeyButtonBinding* b = PADGetKeyButtonBindings(u32(g_kb_port), &n); b != nullptr)
        for (u32 i = 0; i < n; ++i)
            if (b[i].scancode > 0 && b[i].scancode < nk && keys[b[i].scancode])
                return true;
    if (const PADKeyAxisBinding* a = PADGetKeyAxisBindings(u32(g_kb_port), &n); a != nullptr)
        for (u32 i = 0; i < n; ++i)
            if (a[i].scancode > 0 && a[i].scancode < nk && keys[a[i].scancode])
                return true;
    return false;
}

// The keyboard's bindings (aurora keeps them per port; Controles rebinds them on port 0 or 1, the
// first that has them) move to that port; only one port reads the keyboard.
void MoveKeyboard(int want) {
    std::lock_guard lock{aurora::input::g_GameControllersMutex};
    u32 n = 0;
    int from = -1;
    for (int p = 0; p < 2 && from < 0; ++p)
        if (PADGetKeyButtonBindings(u32(p), &n) != nullptr)
            from = p;
    if (from < 0 || from == want) {
        g_kb_port = from < 0 ? want : from;
        return;
    }
    PADKeyButtonBinding buttons[PAD_BUTTON_COUNT];
    PADKeyAxisBinding axes[PAD_AXIS_COUNT];
    std::memcpy(buttons, PADGetKeyButtonBindings(u32(from), &n), sizeof buttons);
    u32 na = 0;
    if (const PADKeyAxisBinding* a = PADGetKeyAxisBindings(u32(from), &na); a != nullptr)
        std::memcpy(axes, a, sizeof axes);
    else
        std::memset(axes, 0, sizeof axes);
    PADSetKeyButtonBindings(u32(want), buttons);
    PADSetKeyAxisBindings(u32(want), axes);
    PADSetKeyboardActive(u32(want), TRUE);
    PADSetKeyboardActive(u32(from), FALSE);
    g_kb_port = want;
}

const char* Name(int32_t dev) { return dev == kKeyboard ? "teclado" : dev == kNobody ? "nadie" : "mando"; }
}  // namespace

int KeyboardPort() { return g_kb_port; }

bool Player1Keyboard() { return g_cur[0] == kKeyboard; }

bool PlayerKeyboard(uint32_t port) { return port < 2u && g_cur[port] == kKeyboard; }

// Name of the key bound to a GameCube button on the keyboard's port ("" if none): "X", "Esc", "Enter".
std::string KeyNameFor(uint32_t pad_button) {
    const int sc = KeyFor(u32(g_kb_port), PADButton(pad_button));
    if (sc <= 0)
        return {};
    return key_prompt::label(sc);
}

void ApplyPlayerDevices() {
    CoopApplyPending();
    PADControllerInfo pads[kMaxPads];
    u32 np = PADListControllers(pads, kMaxPads);
    std::sort(pads, pads + np, [](const PADControllerInfo& a, const PADControllerInfo& b) { return a.id < b.id; });
    // Tests: SH_AUTOINPUT drives port 0 without a device; it counts as the first controller.
    static const bool s_test_pad = std::getenv("SH_AUTOINPUT") != nullptr;
    const bool keyboard = SDL_HasKeyboard() || s_test_pad;

    // Forget unplugged devices, note presses.
    for (int i = 0; i < g_ndev;) {
        bool here = g_dev[i].dev == kKeyboard || (g_dev[i].dev == kTestPad && s_test_pad);
        for (u32 k = 0; k < np && !here; ++k)
            here = int32_t(pads[k].id) == g_dev[i].dev;
        if (here)
            ++i;
        else
            g_dev[i] = g_dev[--g_ndev];
    }
    const uint32_t kb_touch = Track(kKeyboard, KeyboardActive()).touch;
    int32_t ctl[kMaxPads + 1];
    uint32_t touch[kMaxPads + 1];
    int nc = 0;
    if (s_test_pad)
        ctl[nc] = kTestPad, touch[nc++] = Track(kTestPad, false).touch;
    for (u32 k = 0; k < np; ++k)
        ctl[nc] = int32_t(pads[k].id), touch[nc++] = Track(int32_t(pads[k].id), pads[k].active != FALSE).touch;
    // The controller pressed last other than `skip` (the first connected when none was pressed).
    auto latest = [&](int32_t skip) {
        int best = -1;
        for (int k = 0; k < nc; ++k)
            if (ctl[k] != skip && (best < 0 || touch[k] > touch[best]))
                best = k;
        return best < 0 ? kNobody : ctl[best];
    };

    int32_t j1, j2;
    if (g_locked) {
        j1 = g_pair[0], j2 = g_pair[1];
        // A locked controller that is gone (unplugged: a new id when it comes back) hands its
        // player to a controller nobody has.
        for (int p = 0; p < 2; ++p) {
            int32_t& j = p == 0 ? j1 : j2;
            if (j <= kKeyboard || std::find(ctl, ctl + nc, j) != ctl + nc)
                continue;
            for (int k = 0; k < nc; ++k)
                if (ctl[k] != j1 && ctl[k] != j2) {
                    j = g_pair[p] = ctl[k];
                    break;
                }
        }
    } else {
        const int32_t pad = latest(kNobody);
        j1 = pad == kNobody || (keyboard && kb_touch > touch[std::find(ctl, ctl + nc, pad) - ctl]) ? kKeyboard : pad;
        j2 = j1 == kKeyboard ? pad : latest(j1);
        if (j2 == kNobody && j1 != kKeyboard && keyboard)
            j2 = kKeyboard;
    }

    MoveKeyboard(j2 == kKeyboard ? 1 : 0);
    for (u32 k = 0; k < np; ++k) {
        const int32_t id = int32_t(pads[k].id);
        const s32 want = id == j1 ? 0 : id == j2 ? 1 : -1;
        if (pads[k].port != want)
            PADSetPortForId(pads[k].id, want);
    }
    if (!g_logged || j1 != g_cur[0] || j2 != g_cur[1]) {
        g_logged = true;
        Log("input: J1 = %s %d, J2 = %s %d%s", Name(j1), int(j1), Name(j2), int(j2), g_locked ? " (2J, fijo)" : "");
    }
    g_cur[0] = j1, g_cur[1] = j2;
}

void CoopLock(bool lock) {
    if (lock == g_locked)
        return;
    g_locked = lock;
    g_pair[0] = g_cur[0], g_pair[1] = g_cur[1];
    Log("input: reparto %s (J1 = %s, J2 = %s)", lock ? "fijo para 2J" : "libre", Name(g_cur[0]), Name(g_cur[1]));
}

// Device codes from the Co-op menu: 0 keyboard, -1 nobody, else a controller's SDL instance id.
void CoopApplyPending() {
    int32_t dev[2];
    if (!aurora_coop_take_assign(&dev[0], &dev[1]))
        return;
    g_locked = true;
    g_pair[0] = dev[0], g_pair[1] = dev[1];
    Log("coop: J1 = %s, J2 = %s", Name(dev[0]), Name(dev[1]));
}

}  // namespace sh
