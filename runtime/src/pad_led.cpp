// Controller light bar in the team's colours (stage leader / story select page / default blue).
// Notas: docs/notas_codigo.md#pad_led
#include <dolphin/pad.h>

#include <cstdint>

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
    if (!IsGuestRam(team))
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
}  // namespace sh
