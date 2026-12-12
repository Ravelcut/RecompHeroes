// Tools to add cards to the game's own Rt2dMaestro menus. How-to: docs/re/menus/botones.md.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct PPCContext;

namespace sh::menu {

// ---- stream rewrite (maestro_card.cpp) ----
// A card cloned from an existing one: new objects, reps and a cursor segment appended to the
// decompressed stream (0x1B1 chunk, little-endian). Labels are the segment's five FRAME labels:
// select, selected (loop), loop end, decide, decided.
struct CardSpec {
    int32_t card;                         // source card object (plain)
    int32_t lit;                          // source lit card object
    std::array<int32_t, 2> moved;         // objects that follow the cursor (frame, flash)
    std::array<const char*, 5> src_labels;
    std::array<const char*, 5> new_labels;
    float dx, dy;                         // offset in stream units (y up)
    const char* plain_tex;                // texture names, no longer than the source's
    const char* lit_tex;
};
// Returns the new size, or 0 with buf untouched (already patched, bad stream, cap too small).
size_t AddCard(uint8_t* buf, size_t size, size_t cap, const CardSpec& spec, std::string* err);

// ---- guest helpers (native_menu.cpp) ----
// Own stack frame for direct guest calls from a wrap or HLE (the helpers below open their own).
struct GuestFrame {
    PPCContext& ctx;
    uint32_t sp;
    explicit GuestFrame(PPCContext& c);
    ~GuestFrame();
};

bool IsRam(uint32_t ea);
void PutString(uint32_t ea, const char* s);

constexpr uint32_t kLeft = 1, kRight = 2, kDown = 4, kUp = 8;
constexpr uint32_t kSeCursor = 0xE007u, kSeDecide = 0xE008u, kSeBack = 0xE009u;
enum Button : uint32_t { kNone = 0, kBack = 1, kDecide = 2, kHelp = 3 };

bool PadDir(PPCContext& ctx, uint8_t* base, uint32_t mask);  // newly pressed direction
Button PadButton(PPCContext& ctx, uint8_t* base);
void PlaySe(PPCContext& ctx, uint8_t* base, uint32_t se);

// RenderWare textures: `scratch` = 16 guest bytes for the name.
uint32_t CurrentTexDict(PPCContext& ctx, uint8_t* base);
uint32_t FindTexture(PPCContext& ctx, uint8_t* base, uint32_t dict, const char* name, uint32_t scratch);
// RGBA8 raster + texture named `name` in `dict`, filtering copied from `model`.
bool AddTexture(PPCContext& ctx, uint8_t* base, uint32_t dict, uint32_t model, const char* name,
                const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h, uint32_t scratch);

// Label table of a menu model ({3, count, keys {char*, f32}}): copy to `keys` plus `names`
// (strings written at `strings`, 16 B each).
void ExtendLabels(uint32_t table, uint32_t keys, uint32_t strings, const char* const* names, uint32_t count);
void RestoreLabels(uint32_t table, uint32_t orig_keys, uint32_t orig_count);

// EasySelect menus (advertiseD): cursor slots and the decide animation.
void SetSlotKeys(PPCContext& ctx, uint8_t* base, uint32_t obj, uint32_t slot, uint32_t start, uint32_t loop,
                 uint32_t end);
void SetSlotCell(PPCContext& ctx, uint8_t* base, uint32_t obj, uint32_t slot, uint32_t cell);
void TickSlot(PPCContext& ctx, uint8_t* base, uint32_t obj, uint32_t slot);
void PlayDecide(uint32_t obj, uint32_t start, uint32_t end, uint32_t next_mode);

}  // namespace sh::menu
