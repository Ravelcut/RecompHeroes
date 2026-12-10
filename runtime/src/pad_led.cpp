// Controller light bar in the team's colours (setting pad_led, on by default; PS4 / PS5 and any
// controller SDL can set a LED colour on).
//   In a stage: the leader of the player's team. Team object i = *(u32*)(0x80303DC8 + 4 i)
//     (lbl_80303DC8, decomp action.cpp / eff_muteki.cpp): +0x3B s8 leader slot, +0x110 s8[3] slot
//     kinds (0 speed, 1 fly, 2 power). Checked against the HUD while changing formation.
//   In story select: the team under the cursor. The ADV_STORY task (advertiseD adv_story.cpp) runs
//     its per-frame OnExec fn_1_810C (wrapped in hle.cpp); ADV_STORY +0x10C is the current page.
//   Anywhere else: the controller's usual player-1 blue.
// The colour reaches the controller through aurora's PADSetColor (applied on the next PADRead).
#include <dolphin/pad.h>
#include <SDL3/SDL_scancode.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "runtime.h"

namespace sh {
namespace {
struct Rgb {
    uint8_t r, g, b;
    bool operator==(const Rgb& o) const { return r == o.r && g == o.g && b == o.b; }
};
constexpr Rgb kDefault{0x00, 0x00, 0x40};  // SDL's player-1 light bar on PS4 / PS5
constexpr Rgb kKind[3] = {{0x00, 0x30, 0xFF}, {0xFF, 0xB4, 0x00}, {0xFF, 0x00, 0x00}};  // speed fly power
// Story select pages: Sonic, Dark, Rose, Chaotix, Last story (light, whitish blue).
constexpr Rgb kStory[5] = {{0x00, 0x30, 0xFF}, {0xFF, 0x00, 0x00}, {0xFF, 0x3C, 0xAA}, {0x00, 0xFF, 0x30},
                           {0x8C, 0xA0, 0xFF}};
constexpr uint32_t kTeams = 0x80303DC8u;

uint32_t g_frame = 0;
uint32_t g_story = 0;        // ADV_STORY task seen through its characters
uint32_t g_story_frame = 0;  // g_frame when last seen
bool g_touched = false;      // a colour of ours was set (turning the option off restores the default)

void Set(uint32_t port, Rgb c) {
    uint8_t r = 0, g = 0, b = 0;
    if (PADGetColor(port, &r, &g, &b) && Rgb{r, g, b} == c)
        return;
    PADSetColor(port, c.r, c.g, c.b);
}

bool StageColour(uint32_t port, Rgb* out) {
    const uint32_t team = Read32(kTeams + 4u * port);
    if (team < 0x80000000u || team >= 0x81800000u)
        return false;
    const int slot = int8_t(GuestPtr(team + 0x3Bu)[0]);
    if (slot < 0 || slot > 2)
        return false;
    const int kind = int8_t(GuestPtr(team + 0x110u + uint32_t(slot))[0]);
    if (kind < 0 || kind > 2)
        return false;
    *out = kKind[kind];
    return true;
}

}  // namespace

void PadLedNoteStory(uint32_t task) {
    g_story = task;
    g_story_frame = g_frame;
}

void PadLedFrame() {
    ++g_frame;
    if (!g_settings.pad_led) {
        if (g_touched) {
            g_touched = false;
            for (uint32_t p = 0; p < PAD_CHANMAX; ++p)
                Set(p, kDefault);
        }
        return;
    }
    g_touched = true;
    const bool story = g_story != 0 && g_frame - g_story_frame <= 4u && !StageLoaded();
    Rgb storyColour = kDefault;
    if (story) {
        const int32_t page = int32_t(Read32(g_story + 0x10Cu));
        if (page >= 0 && page < 5)
            storyColour = kStory[page];
        static int32_t s_logged = -1;
        if (page != s_logged) {
            s_logged = page;
            Log("pad led: story page %d", int(page));
        }
    }
    const bool stage = StageLoaded();
    for (uint32_t p = 0; p < PAD_CHANMAX; ++p) {
        Rgb c = kDefault;
        if (story)
            c = storyColour;
        else if (stage)
            StageColour(p, &c);  // keeps the default without a team on that port
        Set(p, c);
    }
}
// Keyboard on player 1 or 2 (keyboard_player): its bindings (aurora keeps them per port, port 0 by
// default) move to that port, so keyboard + one pad are two players. Game thread, before PADRead.
// Without a pad on port 1 the keyboard stays player 1 (else nobody could move player 1 or reach the
// menus); it moves as soon as a pad is plugged in, and back when it is unplugged.
namespace {
int s_applied = 0;         // keyboard port + 1 (0: not applied yet)
int s_applied_preset = -1; // -1: not applied yet, 0: default, 1: PC Legacy

void ApplyPresetToPort(uint32_t port, int preset) {
    if (preset == 1) {
        PADKeyButtonBinding buttons[PAD_BUTTON_COUNT] = {
            {PAD_KEY_INVALID,     PAD_BUTTON_LEFT},
            {PAD_KEY_INVALID,     PAD_BUTTON_RIGHT},
            {PAD_KEY_INVALID,     PAD_BUTTON_DOWN},
            {PAD_KEY_INVALID,     PAD_BUTTON_UP},
            {SDL_SCANCODE_Z,       PAD_TRIGGER_Z},
            {SDL_SCANCODE_RSHIFT,  PAD_TRIGGER_R},
            {SDL_SCANCODE_LSHIFT,  PAD_TRIGGER_L},
            {SDL_SCANCODE_SPACE,   PAD_BUTTON_A},
            {SDL_SCANCODE_X,       PAD_BUTTON_B},
            {SDL_SCANCODE_B,       PAD_BUTTON_X},
            {SDL_SCANCODE_Y,       PAD_BUTTON_Y},
            {SDL_SCANCODE_RETURN,  PAD_BUTTON_START},
        };
        PADKeyAxisBinding axes[PAD_AXIS_COUNT] = {
            {SDL_SCANCODE_RIGHT,  PAD_AXIS_LEFT_X_POS,  32767},
            {SDL_SCANCODE_LEFT,   PAD_AXIS_LEFT_X_NEG,  32767},
            {SDL_SCANCODE_UP,     PAD_AXIS_LEFT_Y_POS,  32767},
            {SDL_SCANCODE_DOWN,   PAD_AXIS_LEFT_Y_NEG,  32767},
            {SDL_SCANCODE_H,      PAD_AXIS_RIGHT_X_POS, 32767},
            {SDL_SCANCODE_F,      PAD_AXIS_RIGHT_X_NEG, 32767},
            {SDL_SCANCODE_T,      PAD_AXIS_RIGHT_Y_POS, 32767},
            {SDL_SCANCODE_G,      PAD_AXIS_RIGHT_Y_NEG, 32767},
            {SDL_SCANCODE_LSHIFT, PAD_AXIS_TRIGGER_L,   32767},
            {SDL_SCANCODE_RSHIFT, PAD_AXIS_TRIGGER_R,   32767},
        };
        PADSetKeyButtonBindings(port, buttons);
        PADSetKeyAxisBindings(port, axes);
    } else {
        PADKeyButtonBinding buttons[PAD_BUTTON_COUNT] = {
            {SDL_SCANCODE_LEFT,   PAD_BUTTON_LEFT},
            {SDL_SCANCODE_RIGHT,  PAD_BUTTON_RIGHT},
            {SDL_SCANCODE_DOWN,   PAD_BUTTON_DOWN},
            {SDL_SCANCODE_UP,     PAD_BUTTON_UP},
            {SDL_SCANCODE_Q,      PAD_TRIGGER_Z},
            {SDL_SCANCODE_R,      PAD_TRIGGER_R},
            {SDL_SCANCODE_E,      PAD_TRIGGER_L},
            {SDL_SCANCODE_J,      PAD_BUTTON_A},
            {SDL_SCANCODE_K,      PAD_BUTTON_B},
            {SDL_SCANCODE_U,      PAD_BUTTON_X},
            {SDL_SCANCODE_I,      PAD_BUTTON_Y},
            {SDL_SCANCODE_RETURN, PAD_BUTTON_START},
        };
        PADKeyAxisBinding axes[PAD_AXIS_COUNT] = {
            {SDL_SCANCODE_D, PAD_AXIS_LEFT_X_POS,  32767},
            {SDL_SCANCODE_A, PAD_AXIS_LEFT_X_NEG,  32767},
            {SDL_SCANCODE_W, PAD_AXIS_LEFT_Y_POS,  32767},
            {SDL_SCANCODE_S, PAD_AXIS_LEFT_Y_NEG,  32767},
            {SDL_SCANCODE_H, PAD_AXIS_RIGHT_X_POS, 32767},
            {SDL_SCANCODE_F, PAD_AXIS_RIGHT_X_NEG, 32767},
            {SDL_SCANCODE_T, PAD_AXIS_RIGHT_Y_POS, 32767},
            {SDL_SCANCODE_G, PAD_AXIS_RIGHT_Y_NEG, 32767},
            {SDL_SCANCODE_E, PAD_AXIS_TRIGGER_L,   32767},
            {SDL_SCANCODE_R, PAD_AXIS_TRIGGER_R,   32767},
        };
        PADSetKeyButtonBindings(port, buttons);
        PADSetKeyAxisBindings(port, axes);
    }
}
}  // namespace
int KeyboardPort() { return s_applied > 0 ? s_applied - 1 : 0; }

void ApplyKeyboardPlayer() {
    CoopApplyPending();  // Co-op settings: may change keyboard_player and the pads' ports
    // Tests: SH_AUTOINPUT drives pad 1, so it counts as a pad there.
    static const bool s_test_pad = std::getenv("SH_AUTOINPUT") != nullptr;
    const int want = g_settings.keyboard_player == 2 && (PADGetIndexForPort(0) >= 0 || s_test_pad) ? 1 : 0;
    const int preset = g_settings.keyboard_preset == 1 ? 1 : 0;
    if (s_applied == want + 1 && s_applied_preset == preset)
        return;
    // Split screen (MODESWITCH +0x1E): player 1's pad dropping mid-match must not hand player 1 to the
    // keyboard player; the move back waits until the match is over.
    const uint32_t ms = Read32(0x8042C180u);
    if (s_applied == 2 && want == 0 && ms >= 0x80000000u && ms < 0x817FFFE0u && ((Read32(ms + 0x1Cu) >> 8) & 0xFFu) != 0u)
        return;
    u32 n = 0;
    int from = -1;
    for (int p = 0; p < 2 && from < 0; ++p)
        if (PADGetKeyButtonBindings(u32(p), &n) != nullptr)
            from = p;
    if (from < 0) {
        if (preset == 1)
            ApplyPresetToPort(u32(want), preset);
        PADSetKeyboardActive(u32(want), TRUE);
        s_applied = want + 1;
        s_applied_preset = preset;
        return;
    }
    if (from != want || s_applied_preset != preset) {
        ApplyPresetToPort(u32(want), preset);
        PADSetKeyboardActive(u32(want), TRUE);
        if (from != want)
            PADSetKeyboardActive(u32(from), FALSE);
    }
    // Only one port reads the keyboard.
    for (int p = 0; p < 2; ++p)
        if (p != want && PADGetKeyButtonBindings(u32(p), &n) != nullptr)
            PADSetKeyboardActive(u32(p), FALSE);
    const bool port_changed = (s_applied != want + 1);
    const bool preset_changed = (s_applied_preset != preset);
    s_applied = want + 1;
    s_applied_preset = preset;
    if (port_changed)
        Log("input: teclado = jugador %d", want + 1);
    if (preset_changed)
        Log("input: controles de teclado = %s", preset == 1 ? "clasico (PC)" : "predeterminado");
}
}  // namespace sh
