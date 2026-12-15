// Shared RenderWare compressed keyframe utilities and Amy's wall pose.
#pragma once
#include "runtime.h"

namespace sh::anim {
float KfDec(uint16_t c);
uint16_t KfEnc(float f);
void PutBe32(uint8_t* p, uint32_t v);
void PutBe16(uint8_t* p, uint16_t v);

struct OutKey {
    float t;
    uint32_t order;
    uint8_t raw[0x18];
};
using Tracks = std::vector<std::vector<OutKey>>;
bool Pack(const Tracks& tracks, uint32_t stride, uint32_t address, uint32_t limit, uint32_t& count, bool closeLoop);
void PrepareWall();
void WallRequested(uint32_t player);
void AmyLoaded(PPCContext& ctx, uint32_t player);
void AmyRelease(PPCContext& ctx, uint32_t player);
}  // namespace sh::anim
