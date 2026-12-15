// Others > Improvements: Amy's and Espio's full Speed moveset (issue #25; the Action Replay code
// "Amy and Espio's Restricted Moveset Unlocked"). Off = the original game.
// - config/recomp.ini [patch] 0 and 1: two instructions switched at run time (g_ppc_patch_on). The
//   index is the line order of [patch]: new patches go after these two.
// - Team Rose's and Team Chaotix's entries of the per-team move table (0x8024F80C, 0x8024F818)
//   point to Team Dark's routine (0x80097984): Rocket Accel.
#include <cstdint>

#include "ppc_recomp_shared.h"
#include "runtime.h"

bool g_ppc_patch_on[2] = {};

namespace sh {
namespace {
constexpr uint32_t kMoveTable[2] = {0x8024F80Cu, 0x8024F818u};
constexpr uint32_t kOriginal = 0x80097998u, kUnlocked = 0x80097984u;
}  // namespace

bool MovesetEnabled() { return g_ppc_patch_on[0]; }

// Once per game frame (hle.cpp): follows the option. While on, the table is checked every frame (a
// mod or a reload may restore it).
void MovesetFrame() {
    const bool on = g_settings.full_speed_moveset;
    if (!on && !g_ppc_patch_on[0])
        return;
    g_ppc_patch_on[0] = g_ppc_patch_on[1] = on;
    for (const uint32_t ea : kMoveTable)
        if (Read32(ea) == (on ? kOriginal : kUnlocked))
            Write32(ea, on ? kUnlocked : kOriginal);
}
}  // namespace sh
