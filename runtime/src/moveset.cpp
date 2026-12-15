// Others > Improvements: Amy's and Espio's full Speed moveset (issue #25; the Action Replay code
// "Amy and Espio's Restricted Moveset Unlocked"). Off = the original game.
// - config/recomp.ini [patch] 0 and 1: two instructions switched at run time (g_ppc_patch_on).
// - Two speed-character entries of the move table at 0x8024F800 point to Sonic's routine.
#include <cstdint>

#include "ppc_recomp_shared.h"
#include "runtime.h"

bool g_ppc_patch_on[2] = {};

namespace sh {
namespace {
constexpr uint32_t kMoveTable[2] = {0x8024F80Cu, 0x8024F818u};
constexpr uint32_t kOriginal = 0x80097998u, kUnlocked = 0x80097984u;
}  // namespace

// Once per game frame (hle.cpp): follows the option.
void MovesetFrame() {
    const bool on = g_settings.full_speed_moveset;
    if (g_ppc_patch_on[0] == on)
        return;
    g_ppc_patch_on[0] = g_ppc_patch_on[1] = on;
    for (const uint32_t ea : kMoveTable)
        if (Read32(ea) == (on ? kOriginal : kUnlocked))
            Write32(ea, on ? kUnlocked : kOriginal);
}
}  // namespace sh
