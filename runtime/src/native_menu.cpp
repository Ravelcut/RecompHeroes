// Guest-side helpers for native menu additions (native_menu.h).
#include "native_menu.h"

#include <cstring>

#include "ppc_recomp_shared.h"
#include "runtime.h"

namespace sh::menu {
namespace {
constexpr uint32_t kPad = 0x80303EC8u;
constexpr uint32_t kSoundMan = 0x8042C388u;
}  // namespace

GuestFrame::GuestFrame(PPCContext& c) : ctx(c), sp(c.r[1]) {
    ctx.r[1] = sp - 0x40u;
    Write32(ctx.r[1], sp);
}
GuestFrame::~GuestFrame() { ctx.r[1] = sp; }

bool IsRam(uint32_t ea) { return ea >= 0x80000000u && ea < kGuestRamEnd - 0x40u; }

void PutString(uint32_t ea, const char* s) {
    const size_t n = std::strlen(s) + 1;
    std::memcpy(GuestPtr(ea, uint32_t(n)), s, n);
}

bool PadDir(PPCContext& ctx, uint8_t* base, uint32_t mask) {
    GuestFrame f(ctx);
    ctx.r[3] = kPad, ctx.r[4] = mask, ctx.r[5] = 0;
    sub_800A92E0(ctx, base);
    return ctx.r[3] != 0;
}

Button PadButton(PPCContext& ctx, uint8_t* base) {
    GuestFrame f(ctx);
    ctx.r[3] = kPad, ctx.r[4] = 0xFFFFFFFFu;
    sub_800A9398(ctx, base);
    return ctx.r[3] <= kHelp ? Button(ctx.r[3]) : kNone;
}

void PlaySe(PPCContext& ctx, uint8_t* base, uint32_t se) {
    const uint32_t s = Read32(kSoundMan);
    if (s == 0)
        return;
    GuestFrame f(ctx);
    ctx.r[3] = s, ctx.r[4] = se, ctx.r[5] = 0, ctx.r[6] = 0;
    sub_800B52E8(ctx, base);
}

uint32_t CurrentTexDict(PPCContext& ctx, uint8_t* base) {
    GuestFrame f(ctx);
    ctx.r[3] = 0;
    sub_801A4C98(ctx, base);  // RwTexDictionaryGetCurrent
    return ctx.r[3];
}

uint32_t FindTexture(PPCContext& ctx, uint8_t* base, uint32_t dict, const char* name, uint32_t scratch) {
    GuestFrame f(ctx);
    PutString(scratch, name);
    ctx.r[3] = dict, ctx.r[4] = scratch;
    sub_801A4BBC(ctx, base);  // RwTexDictionaryFindNamedTexture
    return ctx.r[3];
}

namespace {
// GX RGBA8: 4x4 tiles of 64 bytes, AR pairs then GB pairs.
std::vector<uint8_t> EncodeRgba8(const uint8_t* rgba, uint32_t w, uint32_t h) {
    const uint32_t W = (w + 3) & ~3u, H = (h + 3) & ~3u;
    std::vector<uint8_t> out(size_t(W) * H * 4, 0);
    size_t o = 0;
    for (uint32_t ty = 0; ty < H; ty += 4)
        for (uint32_t tx = 0; tx < W; tx += 4, o += 64)
            for (uint32_t i = 0; i < 16; ++i) {
                const uint32_t x = tx + i % 4, y = ty + i / 4;
                if (x >= w || y >= h)
                    continue;
                const uint8_t* p = &rgba[(size_t(y) * w + x) * 4];
                out[o + i * 2] = p[3];
                out[o + i * 2 + 1] = p[0];
                out[o + 32 + i * 2] = p[1];
                out[o + 32 + i * 2 + 1] = p[2];
            }
    return out;
}
}  // namespace

bool AddTexture(PPCContext& ctx, uint8_t* base, uint32_t dict, uint32_t model, const char* name,
                const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h, uint32_t scratch) {
    GuestFrame f(ctx);
    ctx.r[3] = w, ctx.r[4] = h, ctx.r[5] = 32, ctx.r[6] = 4;
    sub_801A19D4(ctx, base);  // RwRasterCreate(w, h, 32, rwRASTERTYPETEXTURE)
    const uint32_t raster = ctx.r[3];
    if (!IsRam(raster))
        return false;
    ctx.r[3] = raster, ctx.r[4] = 0, ctx.r[5] = 9;
    sub_801A1AC8(ctx, base);  // RwRasterLock(write | raw)
    const uint32_t pixels = ctx.r[3];
    const uint32_t stride = Read32(raster + 0x18u), height = Read32(raster + 0x10u);
    const std::vector<uint8_t> tex = EncodeRgba8(rgba.data(), w, h);
    const bool fits = IsRam(pixels) && size_t(stride) * height >= tex.size();
    if (fits)
        std::memcpy(GuestPtr(pixels, uint32_t(tex.size())), tex.data(), tex.size());
    ctx.r[3] = raster;
    sub_801A16A0(ctx, base);  // RwRasterUnlock
    if (!fits) {
        Log("menú nativo: ráster de %s inesperado (paso %u, alto %u)", name, stride, height);
        return false;
    }
    ctx.r[3] = raster;
    sub_801A4874(ctx, base);  // RwTextureCreate
    const uint32_t texture = ctx.r[3];
    if (!IsRam(texture))
        return false;
    Write32(texture + 0x50u, Read32(model + 0x50u));  // filtering / addressing
    PutString(scratch, name);
    ctx.r[3] = texture, ctx.r[4] = scratch;
    sub_801A49E4(ctx, base);  // RwTextureSetName
    ctx.r[3] = dict, ctx.r[4] = texture;
    sub_801A4B3C(ctx, base);  // RwTexDictionaryAddTexture
    return true;
}

void ExtendLabels(uint32_t table, uint32_t keys, uint32_t strings, const char* const* names, uint32_t count) {
    const uint32_t n = Read32(table + 4u), old = Read32(table + 8u);
    std::memcpy(GuestPtr(keys, n * 8u), GuestPtr(old, n * 8u), n * 8u);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t s = strings + i * 16u;
        PutString(s, names[i]);
        Write32(keys + (n + i) * 8u, s);
        Write32(keys + (n + i) * 8u + 4u, 0);
    }
    Write32(table + 8u, keys);
    Write32(table + 4u, n + count);
}

void RestoreLabels(uint32_t table, uint32_t orig_keys, uint32_t orig_count) {
    Write32(table + 4u, orig_count);
    Write32(table + 8u, orig_keys);
}

void SetSlotKeys(PPCContext& ctx, uint8_t* base, uint32_t obj, uint32_t slot, uint32_t start, uint32_t loop,
                 uint32_t end) {
    const uint32_t at = obj + 0x350u + slot * 0xCu;
    Write32(at, start);
    Write32(at + 4u, loop);
    Write32(at + 8u, end);
    GuestFrame f(ctx);
    ctx.r[3] = obj, ctx.r[4] = slot;
    sub_90004114(ctx, base);  // head to the segment's start
}

void SetSlotCell(PPCContext& ctx, uint8_t* base, uint32_t obj, uint32_t slot, uint32_t cell) {
    GuestFrame f(ctx);
    ctx.r[3] = obj, ctx.r[4] = slot, ctx.r[5] = cell;
    sub_90004144(ctx, base);  // the cell's own segment
    ctx.r[3] = obj, ctx.r[4] = slot;
    sub_90004114(ctx, base);
}

void TickSlot(PPCContext& ctx, uint8_t* base, uint32_t obj, uint32_t slot) {
    GuestFrame f(ctx);
    ctx.r[3] = obj, ctx.r[4] = slot;
    sub_900043C4(ctx, base);  // advance, loop at the segment's end
}

void PlayDecide(uint32_t obj, uint32_t start, uint32_t end, uint32_t next_mode) {
    Write32(obj + 0x64u, start);
    Write32(obj + 0x68u, end);
    Write32(obj + 0x60u, next_mode);
    Write32(obj + 0x2Cu, 1);
}

}  // namespace sh::menu
