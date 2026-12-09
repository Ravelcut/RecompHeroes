// Prototype Native Screen-Space HUD (modern_hud toggle in PC Settings -> Interface / HUD).
//
// Selectively suppresses 1P core GC HUD textures (ring_*, zanki_*, sfa_*, fchg_*, lvup_*, nofchg_*) in gxcore
// while reading live Score / Time / Rings / Lives / Team Blast / Leader Formation / Levels / Locked from MEM1 and
// forwarding a clean snapshot to Aurora's native overlay renderer (modern_hud.cpp).
#include "runtime.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gxruntime::gxcore {
extern std::uint32_t g_hud_frame;
struct ModernHudSuppress {
    bool enabled = false;
    std::uint32_t frame = 0;
    std::uint32_t seen_frame = 0;
    std::uint32_t count = 0;
    std::uint32_t addrs[64] = {};
    std::uint32_t num_count = 0;
    std::uint32_t num_addrs[8] = {};
};
extern ModernHudSuppress g_modern_hud;
}  // namespace gxruntime::gxcore

extern "C" {
struct AuroraHudState {
    bool visible;
    int32_t rings;
    int32_t lives;
    int32_t score;
    int32_t minutes;
    int32_t seconds;
    int32_t centis;
    float team_blast;
    float team_blast_active;
    int32_t leader_kind;
    uint32_t frame;
    int32_t levels[3];
    uint8_t locked[3];
};
void aurora_set_hud_state(const AuroraHudState* state);
bool aurora_pcmenu_is_open();
}

namespace sh {
namespace {

namespace gxc = gxruntime::gxcore;

constexpr uint32_t kMem1 = 0x80000000u;
constexpr uint32_t kTxdDict = 0x8042C3F0u;   // stage HUD texture dictionary (game_disp)
constexpr uint32_t kTeams = 0x80303DC8u;     // team pointers per player

bool IsRam(uint32_t ea) { return ea >= kMem1 && ea < kMem1 + kMem1Size - 0x40u; }

bool IsCoreHudTexName(const char* name) {
    return std::strncmp(name, "ring_", 5) == 0 || std::strncmp(name, "zanki_", 6) == 0 ||
           std::strncmp(name, "sfa_", 4) == 0 || std::strncmp(name, "fchg_", 5) == 0 ||
           std::strncmp(name, "lvup_", 5) == 0 || std::strncmp(name, "nofchg_", 7) == 0;
}

void RefreshHudAddresses() {
    static uint32_t s_last_dict = 0;
    const uint32_t dict = Read32(kTxdDict);
    if (!IsRam(dict)) {
        s_last_dict = 0;
        gxc::g_modern_hud.count = 0;
        return;
    }
    if (dict == s_last_dict && gxc::g_modern_hud.count > 0)
        return;

    uint32_t addrs[64] = {};
    uint32_t count = 0;
    const uint32_t list = dict + 8u;
    uint32_t node = Read32(list);
    for (int n = 0; node != list && IsRam(node) && n < 1024; ++n, node = Read32(node)) {
        const uint32_t tex = node - 8u;
        char name[33];
        for (int i = 0; i < 32; ++i)
            name[i] = char(g_base[tex + 0x10u + uint32_t(i)]);
        name[32] = 0;
        if (!IsCoreHudTexName(name))
            continue;
        const uint32_t raster = Read32(tex);
        if (!IsRam(raster))
            continue;
        const uint32_t phys = Read32(raster + 0x4Cu) & 0x1FFFFFFFu;
        if (phys == 0u)
            continue;
        bool dup = false;
        for (uint32_t i = 0; i < count; ++i)
            if (addrs[i] == phys) {
                dup = true;
                break;
            }
        if (!dup && count < 64u)
            addrs[count++] = phys;
    }

    if (count > 0u) {
        s_last_dict = dict;
        std::memcpy(gxc::g_modern_hud.addrs, addrs, sizeof addrs);
        gxc::g_modern_hud.count = count;

        // Also locate a_num_sa / a_num_sb RwTextures in MEM1 for HUD digits (once per stage dict).
        uint32_t num_addrs[8] = {};
        uint32_t num_count = 0;
        const uint8_t* m = g_base + kMem1;
        for (uint32_t off = 0x20u; off + 0x20u < kMem1Size; off += 4u) {
            if (m[off] == 'a' && m[off + 1] == '_' && m[off + 2] == 'n' && m[off + 3] == 'u' &&
                m[off + 4] == 'm' && m[off + 5] == '_' && m[off + 6] == 's' &&
                (m[off + 7] == 'a' || m[off + 7] == 'b') && m[off + 8] == '\0') {
                const uint32_t tex = kMem1 + off - 0x10u;
                const uint32_t raster = Read32(tex);
                if (!IsRam(raster))
                    continue;
                const uint32_t phys = Read32(raster + 0x4Cu) & 0x1FFFFFFFu;
                if (phys == 0u)
                    continue;
                bool dup = false;
                for (uint32_t i = 0; i < num_count; ++i)
                    if (num_addrs[i] == phys) {
                        dup = true;
                        break;
                    }
                if (!dup && num_count < 8u)
                    num_addrs[num_count++] = phys;
            }
        }
        std::memcpy(gxc::g_modern_hud.num_addrs, num_addrs, sizeof num_addrs);
        gxc::g_modern_hud.num_count = num_count;
    } else {
        gxc::g_modern_hud.count = 0;
        gxc::g_modern_hud.num_count = 0;
    }
}

float ReadFloat(uint32_t ea) {
    const uint32_t bits = Read32(ea);
    float v = 0.f;
    std::memcpy(&v, &bits, sizeof v);
    return std::isfinite(v) ? v : 0.f;
}

void ReadTeamState(uint8_t* base, int32_t& leader_kind, int32_t levels[3], uint8_t locked[3]) {
    leader_kind = 0;
    levels[0] = levels[1] = levels[2] = 0;
    locked[0] = locked[1] = locked[2] = 0;

    const uint32_t team = Read32(kTeams);
    if (!IsRam(team) || team + 0x20Cu >= kMem1 + kMem1Size)
        return;

    const int slot = int8_t(base[team + 0x3Bu]);
    if (slot >= 0 && slot <= 2) {
        const int kind = int8_t(base[team + 0x110u + uint32_t(slot)]);
        if (kind >= 0 && kind <= 2)
            leader_kind = kind;
    }

    for (uint32_t s = 0; s < 3u; ++s) {
        const int kind = int8_t(base[team + 0x110u + s]);
        if (kind < 0 || kind > 2)
            continue;
        levels[kind] = std::clamp<int32_t>(int8_t(base[team + 0x208u + s]), 0, 3);
        const uint32_t player = Read32(team + 0x114u + s * 4u);
        if (IsRam(player) && player + 0x6F2u < kMem1 + kMem1Size) {
            const uint32_t p628 = Read32(player + 0x628u);
            const int16_t p6f0 = int16_t(ppc_ld16(base, player + 0x6F0u));
            if (p628 == 0x12u || p6f0 == 0x26 || p6f0 == 0x27)
                locked[kind] = 1u;
        }
    }
}

}  // namespace

void ModernHudFrame(PPCContext& ctx, uint8_t* base) {
    const uint32_t ms = Read32(0x8042C180u);
    const uint32_t action = Read32(0x8029C31Cu);
    const bool results = IsRam(ms) && Read32(ms + 0x38u) == 2u && action >= 12u && action <= 0x11u;
    const bool split = IsRam(ms) && ppc_ld8(base, ms + 0x1Eu) != 0u;
    const bool active = g_settings.modern_hud && StageLoaded() && !results && !split;

    if (!active) {
        gxc::g_modern_hud.enabled = false;
        const AuroraHudState off{};
        aurora_set_hud_state(&off);
        return;
    }

    RefreshHudAddresses();
    gxc::g_modern_hud.enabled = gxc::g_modern_hud.count > 0u;
    gxc::g_modern_hud.frame = gxc::g_hud_frame != 0u ? gxc::g_hud_frame : 1u;

    const bool core_drawn = gxc::g_modern_hud.enabled && gxc::g_modern_hud.seen_frame != 0u &&
                            (gxc::g_hud_frame - gxc::g_modern_hud.seen_frame) <= 4u;

    AuroraHudState st{};
    st.visible = core_drawn && !aurora_pcmenu_is_open();
    if (st.visible) {
        st.rings = std::clamp(int32_t(Read32(0x80303D28u)), 0, 999);
        st.lives = std::clamp(int32_t(Read32(0x80303D44u)), -1, 99);
        st.score = static_cast<int32_t>(Read32(0x80303D54u) + Read32(0x80303D58u) + Read32(0x80303D5Cu));
        const uint32_t time_base = ctx.r[13] + 0xFFFF959Bu;
        if (IsRam(time_base)) {
            st.minutes = std::clamp(int32_t(int8_t(base[time_base + 0u])), 0, 99);
            st.seconds = std::clamp(int32_t(int8_t(base[time_base + 1u])), 0, 59);
            const int32_t frm = int32_t(int8_t(base[time_base + 2u]));
            st.centis = std::clamp(frm * 100 / 60, 0, 99);
        }
        st.team_blast = std::clamp(ReadFloat(0x80303D94u) / 100.f, 0.f, 1.f);
        st.team_blast_active = std::clamp(ReadFloat(0x80303DA4u), 0.f, 1.f);
        ReadTeamState(base, st.leader_kind, st.levels, st.locked);
        st.frame = gxc::g_hud_frame;
    }
    aurora_set_hud_state(&st);
}

}  // namespace sh
