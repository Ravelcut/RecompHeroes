// Team Blast capsules as Homing Attack targets ("Otros", off = the original game). From PR #14 (Ravelcut).
// Wraps (config/recomp.ini): Init__7C_COLLIFP8CCL_INFOiUc, fn_8003BF04.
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
//   (colli+0x88).
// - Grounded item boxes (TObjItembox) initialise C_COLLI via fn_8003BF04 (id=5, count=1) with a
//   unique CCL_INFO (kind=21, form=0, push=0xFF, damage=0xE0, attr=0x00000000, center=(0,9,0),
//   a=8.0f). Their SETDATA_PARAM[1] (this+0xEC / colli+0xBC) suppresses flag 0x40 when non-zero
//   (HOMING : OFF), while ItemboxPlayer still clears 0x40 when enclosed in a cage/wall collider.
// Others option nitpick_team_blast_homing (default off = the original game) enables Speed Homing Attack for both.
namespace {
constexpr uint8_t kTeamBlastItemId = 7u;

struct TeamBlastItembox {
    uint32_t colli;
    uint32_t param_ea;
    uint8_t orig_b1;
};

std::mutex g_tb_mutex;
std::vector<uint32_t> g_tb_balloon_collis;
std::vector<TeamBlastItembox> g_tb_itemboxes;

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

bool IsLiveTeamBlastItembox(uint8_t* base, uint32_t colli, uint32_t param_ea) {
    if (colli < 0x80000030u || !IsValidGuestPtr(colli - 0x30u, 0xF0u))
        return false;
    if (ppc_ld16(base, colli + 0x0u) != 5u || ppc_ld16(base, colli + 0xAu) != 1u)
        return false;
    const uint32_t info = ppc_ld32(base, colli + 0x10u);
    if (!IsValidGuestPtr(info, 0x30u) || !IsItemboxInfo(base, info))
        return false;
    if (ppc_ld8(base, colli + 0x88u) != kTeamBlastItemId)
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
        if (sh::g_settings.nitpick_team_blast_homing)
            ppc_st16(base, colli + 0x8u, uint16_t(ppc_ld16(base, colli + 0x8u) | 0x40u));
    }
}

PPC_EXTERN_FUNC(sub_8003BF04_orig);
void wrap_fn_8003BF04(PPCContext& ctx, uint8_t* base) {
    const uint32_t colli = ctx.r[3];
    const uint32_t ccl_info = ctx.r[4];
    const uint32_t count = ctx.r[5];
    const uint32_t id = ctx.r[6];
    uint32_t param_ea = 0u;
    bool is_tb_box = false;
    if (id == 5u && count == 1u && colli >= 0x80000030u && IsValidGuestPtr(colli - 0x30u, 0xF0u) &&
        IsValidGuestPtr(ccl_info, 0x30u) && IsItemboxInfo(base, ccl_info) &&
        ppc_ld8(base, colli + 0x88u) == kTeamBlastItemId) {
        const uint32_t setdata = ppc_ld32(base, colli - 0x8u);
        if (IsValidGuestPtr(setdata, 0x30u)) {
            param_ea = ppc_ld32(base, setdata + 0x2Cu);
            if (IsValidGuestPtr(param_ea, 2u) && ppc_ld8(base, param_ea + 0u) == kTeamBlastItemId)
                is_tb_box = true;
        }
    }
    sub_8003BF04_orig(ctx, base);
    if (is_tb_box && ctx.r[3] != 0xFFFFFFFFu) {
        uint8_t orig_b1 = 0u;
        {
            std::lock_guard<std::mutex> lock(g_tb_mutex);
            auto it = std::find_if(g_tb_itemboxes.begin(), g_tb_itemboxes.end(),
                                   [param_ea](const TeamBlastItembox& e) { return e.param_ea == param_ea; });
            if (it != g_tb_itemboxes.end()) {
                it->colli = colli;
                orig_b1 = it->orig_b1;
            } else {
                orig_b1 = ppc_ld8(base, param_ea + 1u);
                if (orig_b1 != 0u)
                    g_tb_itemboxes.push_back({colli, param_ea, orig_b1});
            }
        }
        if (orig_b1 != 0u) {
            if (sh::g_settings.nitpick_team_blast_homing) {
                ppc_st8(base, param_ea + 1u, 0u);
                ppc_st32(base, colli + 0xBCu, 0u);
            } else {
                ppc_st8(base, param_ea + 1u, orig_b1);
                ppc_st32(base, colli + 0xBCu, uint32_t(int32_t(int8_t(orig_b1))));
            }
        }
    }
}

void sh::ApplyTeamBlastHoming() {
    if (!sh::StageLoaded()) {
        std::lock_guard<std::mutex> lock(g_tb_mutex);
        g_tb_balloon_collis.clear();
        g_tb_itemboxes.clear();
        return;
    }
    const bool on = sh::g_settings.nitpick_team_blast_homing;
    std::lock_guard<std::mutex> lock(g_tb_mutex);
    for (size_t i = 0; i < g_tb_balloon_collis.size();) {
        const uint32_t colli = g_tb_balloon_collis[i];
        if (!IsLiveTeamBlastBalloon(g_base, colli)) {
            g_tb_balloon_collis[i] = g_tb_balloon_collis.back();
            g_tb_balloon_collis.pop_back();
            continue;
        }
        const uint16_t fl = ppc_ld16(g_base, colli + 0x8u);
        ppc_st16(g_base, colli + 0x8u, uint16_t(on ? (fl | 0x40u) : (fl & ~0x40u)));
        ++i;
    }
    for (size_t i = 0; i < g_tb_itemboxes.size();) {
        TeamBlastItembox& entry = g_tb_itemboxes[i];
        if (!IsValidGuestPtr(entry.param_ea, 2u) || ppc_ld8(g_base, entry.param_ea + 0u) != kTeamBlastItemId) {
            g_tb_itemboxes[i] = g_tb_itemboxes.back();
            g_tb_itemboxes.pop_back();
            continue;
        }
        ppc_st8(g_base, entry.param_ea + 1u, on ? 0u : entry.orig_b1);
        if (entry.colli != 0u && IsLiveTeamBlastItembox(g_base, entry.colli, entry.param_ea)) {
            ppc_st32(g_base, entry.colli + 0xBCu, on ? 0u : uint32_t(int32_t(int8_t(entry.orig_b1))));
            if (!on) {
                const uint16_t fl = ppc_ld16(g_base, entry.colli + 0x8u);
                ppc_st16(g_base, entry.colli + 0x8u, uint16_t(fl & ~0x40u));
            }
        } else {
            entry.colli = 0u;
        }
        ++i;
    }
}

void sh::TeamBlastHomingUnlinked() {
    if (sh::StageLoaded())
        return;
    std::lock_guard<std::mutex> lock(g_tb_mutex);
    g_tb_balloon_collis.clear();
    g_tb_itemboxes.clear();
}
