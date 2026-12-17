// Grounded capsules (all TObjItembox with HOMING : OFF) and Team Blast capsules as Homing Attack targets
// ("Otros", off = the original game). Wraps (config/recomp.ini): Init__7C_COLLIFP8CCL_INFOiUc, fn_8003BF04.
#include <algorithm>
#include <cstdint>
#include <mutex>
#include <vector>

#include "ppc_recomp_shared.h"
#include "runtime.h"

using sh::g_base;

// Team Blast capsules: in item_table across all stage RELs, index 7 is o_sfa (SFP RING).
// - Floating item balloons (TObjItembaloon / TObjScrollItembaloon) initialise C_COLLI via
//   Init__7C_COLLIFP8CCL_INFOiUc with a unique sphere CCL_INFO (kind=0, form=0, push=0xFF,
//   damage=0xE0, attr=0x00008000, center=(0,0,0), a=12.0f) and list id=4, count=1, without setting
//   homing-target flag 0x40 on colli+0x8. Team Blast balloons have item index 7 at this+0xB8
//   (colli+0x88). Only item index 7 balloons are targeted (regular item balloons are untouched).
// - Grounded item boxes (TObjItembox) initialise C_COLLI via fn_8003BF04 (id=5, count=1) with a
//   unique CCL_INFO (kind=21, form=0, push=0xFF, damage=0xE0, attr=0x00000000, center=(0,9,0),
//   a=8.0f). Their SETDATA_PARAM[1] (this+0xEC / colli+0xBC) suppresses flag 0x40 when non-zero
//   (HOMING : OFF), while ItemboxPlayer still clears 0x40 when enclosed in a cage/wall collider.
// nitpick_capsule_homing sets the flag on Team Blast balloons and clears HOMING : OFF on all
// grounded item boxes (while still respecting enclosed cages/walls); turning it off restores them.
namespace {
constexpr uint8_t kTeamBlastItemId = 7u;
constexpr uint32_t kColliFlags = 0x8u;      // C_COLLI flags (u16)
constexpr uint16_t kHomingTarget = 0x40u;   // flag: Homing Attack target
constexpr uint32_t kColliHomingOff = 0xBCu;  // item box: SETDATA_PARAM[1] copy (HOMING : OFF when non-zero)

struct GroundedItembox {
    uint32_t colli;
    uint32_t param_ea;
    uint8_t item_id;
    uint8_t homing_off;  // the box's own SETDATA_PARAM[1] (non-zero, else it is not tracked)
};

std::mutex g_tb_mutex;
std::vector<uint32_t> g_tb_balloon_collis;
std::vector<GroundedItembox> g_itemboxes;

bool IsValidGuestPtr(uint32_t ea, uint32_t size) {
    return ea >= 0x80000000u && ea < 0x81800000u && sh::GuestPtr(ea, size) != nullptr;
}

bool IsBalloonInfoHeader(uint8_t* base, uint32_t info) {
    return ppc_ld8(base, info + 0u) == 0u && ppc_ld8(base, info + 1u) == 0u && ppc_ld8(base, info + 2u) == 0xFFu &&
           ppc_ld8(base, info + 3u) == 0xE0u && ppc_ld32(base, info + 4u) == 0x00008000u;
}

bool IsTeamBlastBalloonInit(uint8_t* base, uint32_t colli, uint32_t ccl_info, uint32_t count, uint32_t id) {
    if (id != 4u || count != 1u || !IsValidGuestPtr(colli, 0x89u) || !IsValidGuestPtr(ccl_info, 0x30u))
        return false;
    if (!IsBalloonInfoHeader(base, ccl_info))
        return false;
    if (ppc_ld32(base, ccl_info + 0x8u) != 0u || ppc_ld32(base, ccl_info + 0xCu) != 0u ||
        ppc_ld32(base, ccl_info + 0x10u) != 0u || ppc_ld32(base, ccl_info + 0x14u) != 0x41400000u)
        return false;
    return ppc_ld8(base, colli + 0x88u) == kTeamBlastItemId;
}

bool IsLiveTeamBlastBalloon(uint8_t* base, uint32_t colli) {
    if (!IsValidGuestPtr(colli, 0x89u))
        return false;
    if (ppc_ld16(base, colli + 0x0u) != 4u || ppc_ld16(base, colli + 0xAu) != 1u)
        return false;
    const uint32_t info = ppc_ld32(base, colli + 0x10u);
    if (!IsValidGuestPtr(info, 0x30u) || !IsBalloonInfoHeader(base, info))
        return false;
    return ppc_ld8(base, colli + 0x88u) == kTeamBlastItemId;
}

bool IsItemboxInfo(uint8_t* base, uint32_t info) {
    return ppc_ld8(base, info + 0u) == 21u && ppc_ld8(base, info + 1u) == 0u && ppc_ld8(base, info + 2u) == 0xFFu &&
           ppc_ld8(base, info + 3u) == 0xE0u && ppc_ld32(base, info + 4u) == 0u &&
           ppc_ld32(base, info + 8u) == 0u && ppc_ld32(base, info + 0xCu) == 0x41100000u &&
           ppc_ld32(base, info + 0x10u) == 0u && ppc_ld32(base, info + 0x14u) == 0x41000000u;
}

bool IsLiveGroundedItembox(uint8_t* base, uint32_t colli, uint32_t param_ea, uint8_t item_id) {
    if (colli < 0x80000030u || !IsValidGuestPtr(colli - 0x30u, 0xF0u))
        return false;
    if (ppc_ld16(base, colli + 0x0u) != 5u || ppc_ld16(base, colli + 0xAu) != 1u)
        return false;
    const uint32_t info = ppc_ld32(base, colli + 0x10u);
    if (!IsValidGuestPtr(info, 0x30u) || !IsItemboxInfo(base, info))
        return false;
    if (ppc_ld8(base, colli + 0x88u) != item_id)
        return false;
    const uint32_t setdata = ppc_ld32(base, colli - 0x8u);
    return IsValidGuestPtr(setdata, 0x30u) && ppc_ld32(base, setdata + 0x2Cu) == param_ea;
}
}  // namespace

PPC_EXTERN_FUNC(sub_8003C200_orig);
void wrap_Init__7C_COLLIFP8CCL_INFOiUc(PPCContext& ctx, uint8_t* base) {
    const uint32_t colli = ctx.r[3];
    const uint32_t ccl_info = ctx.r[4];
    const uint32_t count = ctx.r[5];
    const uint32_t id = ctx.r[6];
    const bool is_tb = IsTeamBlastBalloonInit(base, colli, ccl_info, count, id);
    sub_8003C200_orig(ctx, base);
    if (is_tb && ctx.r[3] != 0xFFFFFFFFu) {
        {
            std::lock_guard<std::mutex> lock(g_tb_mutex);
            if (std::find(g_tb_balloon_collis.begin(), g_tb_balloon_collis.end(), colli) == g_tb_balloon_collis.end())
                g_tb_balloon_collis.push_back(colli);
        }
        if (sh::g_settings.nitpick_capsule_homing)
            ppc_st16(base, colli + kColliFlags, uint16_t(ppc_ld16(base, colli + kColliFlags) | kHomingTarget));
    }
}

PPC_EXTERN_FUNC(sub_8003BF04_orig);
void wrap_fn_8003BF04(PPCContext& ctx, uint8_t* base) {
    const uint32_t colli = ctx.r[3];
    const uint32_t ccl_info = ctx.r[4];
    const uint32_t count = ctx.r[5];
    const uint32_t id = ctx.r[6];
    uint32_t param_ea = 0u;
    uint8_t item_id = 0u;
    bool is_itembox = false;
    if (id == 5u && count == 1u && colli >= 0x80000030u && IsValidGuestPtr(colli - 0x30u, 0xF0u) &&
        IsValidGuestPtr(ccl_info, 0x30u) && IsItemboxInfo(base, ccl_info)) {
        item_id = ppc_ld8(base, colli + 0x88u);
        const uint32_t setdata = ppc_ld32(base, colli - 0x8u);
        if (IsValidGuestPtr(setdata, 0x30u)) {
            param_ea = ppc_ld32(base, setdata + 0x2Cu);
            if (IsValidGuestPtr(param_ea, 2u) && ppc_ld8(base, param_ea + 0u) == item_id)
                is_itembox = true;
        }
    }
    sub_8003BF04_orig(ctx, base);
    if (is_itembox && ctx.r[3] != 0xFFFFFFFFu) {
        uint8_t homing_off = 0u;
        {
            std::lock_guard<std::mutex> lock(g_tb_mutex);
            auto it = std::find_if(g_itemboxes.begin(), g_itemboxes.end(),
                                   [param_ea](const GroundedItembox& e) { return e.param_ea == param_ea; });
            if (it != g_itemboxes.end()) {
                it->colli = colli;
                it->item_id = item_id;
                homing_off = it->homing_off;
            } else {
                homing_off = ppc_ld8(base, param_ea + 1u);
                if (homing_off != 0u)
                    g_itemboxes.push_back({colli, param_ea, item_id, homing_off});
            }
        }
        if (homing_off != 0u) {
            if (sh::g_settings.nitpick_capsule_homing) {
                ppc_st8(base, param_ea + 1u, 0u);
                ppc_st32(base, colli + kColliHomingOff, 0u);
            } else {
                ppc_st8(base, param_ea + 1u, homing_off);
                ppc_st32(base, colli + kColliHomingOff, uint32_t(int32_t(int8_t(homing_off))));
            }
        }
    }
}

namespace {
// No stage linked: the tracked colliders are gone with it.
void ForgetAll() {
    std::lock_guard<std::mutex> lock(g_tb_mutex);
    g_tb_balloon_collis.clear();
    g_itemboxes.clear();
}
}  // namespace

void sh::ApplyCapsuleHoming() {
    if (!sh::StageLoaded()) {
        ForgetAll();
        return;
    }
    const bool on = sh::g_settings.nitpick_capsule_homing;
    std::lock_guard<std::mutex> lock(g_tb_mutex);
    for (size_t i = 0; i < g_tb_balloon_collis.size();) {
        const uint32_t colli = g_tb_balloon_collis[i];
        if (!IsLiveTeamBlastBalloon(g_base, colli)) {
            g_tb_balloon_collis[i] = g_tb_balloon_collis.back();
            g_tb_balloon_collis.pop_back();
            continue;
        }
        const uint16_t flags = ppc_ld16(g_base, colli + kColliFlags);
        ppc_st16(g_base, colli + kColliFlags, uint16_t(on ? (flags | kHomingTarget) : (flags & ~kHomingTarget)));
        ++i;
    }
    for (size_t i = 0; i < g_itemboxes.size();) {
        GroundedItembox& entry = g_itemboxes[i];
        if (!IsValidGuestPtr(entry.param_ea, 2u) || ppc_ld8(g_base, entry.param_ea + 0u) != entry.item_id) {
            g_itemboxes[i] = g_itemboxes.back();
            g_itemboxes.pop_back();
            continue;
        }
        ppc_st8(g_base, entry.param_ea + 1u, on ? 0u : entry.homing_off);
        if (entry.colli != 0u && IsLiveGroundedItembox(g_base, entry.colli, entry.param_ea, entry.item_id)) {
            ppc_st32(g_base, entry.colli + kColliHomingOff, on ? 0u : uint32_t(int32_t(int8_t(entry.homing_off))));
            if (!on) {
                const uint16_t flags = ppc_ld16(g_base, entry.colli + kColliFlags);
                ppc_st16(g_base, entry.colli + kColliFlags, uint16_t(flags & ~kHomingTarget));
            }
        } else {
            entry.colli = 0u;
        }
        ++i;
    }
}

void sh::CapsuleHomingUnlinked() {
    if (!sh::StageLoaded())
        ForgetAll();
}

// Formation gates during a Team Blast ("Otros", off = the original game). In the original game a
// Team Blast performed next to a formation gate makes the gate change the team's formation during
// the blast's animation, and the blast never ends: black background, no control, the music does
// not return. TObjFormGateSub::Exec (every stage REL) asks the team for the new formation through
// fn_80091830(team, formation). With the option on the request is ignored during the blast's
// animation (team state +0x154 = 9, or PARAM_SFA::sfa_trigger 0x80303D84[team +0x38] = 2 as it
// starts) and for kGateGraceFrames after it; not in the timed part afterwards (sfa_trigger 3, the
// bar at the top draining, team state back to normal): gates work there.
namespace {
constexpr uint32_t kSfaTrigger = 0x80303D84u;
constexpr uint32_t kTeamState = 0x154u;  // team object: state, 9 = Team Blast animation
constexpr uint32_t kGateGraceFrames = 45;  // 0.75 s of game frames
uint32_t g_gate_frame = 0;
uint32_t g_blast_anim_frame[4] = {};  // last game frame each team's blast animation ran (0 never)

bool BlastAnimating(uint8_t* base, uint32_t team, uint32_t n) {
    return int32_t(ppc_ld32(base, kSfaTrigger + n * 4u)) == 2 || int32_t(ppc_ld32(base, team + kTeamState)) == 9;
}
}  // namespace

namespace sh {
// Once per game frame (hle.cpp): notes the frames where a team's Team Blast animation runs.
void TeamBlastGateFrame() {
    ++g_gate_frame;
    if (!g_settings.nitpick_team_blast_gate)
        return;
    for (uint32_t slot = 0; slot < 4u; ++slot) {
        const uint32_t team = ppc_ld32(g_base, 0x80303DC8u + slot * 4u);
        if (!IsValidGuestPtr(team, 0x160u))
            continue;
        const uint32_t n = ppc_ld8(g_base, team + 0x38u);
        if (n < 4u && BlastAnimating(g_base, team, n))
            g_blast_anim_frame[n] = g_gate_frame;
    }
}
}  // namespace sh

PPC_EXTERN_FUNC(sub_80091830_orig);
void wrap_fn_80091830(PPCContext& ctx, uint8_t* base) {
    if (sh::g_settings.nitpick_team_blast_gate) {
        const uint32_t team = ctx.r[3];
        if (IsValidGuestPtr(team, 0x160u)) {
            const uint32_t n = ppc_ld8(base, team + 0x38u);
            if (n < 4u && (BlastAnimating(base, team, n) ||
                           (g_blast_anim_frame[n] != 0 && g_gate_frame - g_blast_anim_frame[n] <= kGateGraceFrames)))
                return;
        }
    }
    sub_80091830_orig(ctx, base);
}
