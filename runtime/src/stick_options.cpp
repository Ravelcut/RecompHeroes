// Controles: stick dead zones (deadzone_left / deadzone_right) and camera inversion (invert_camera_x / _y).
//   Dead zone -1 (original, the default): aurora's own, 8000 of 32767 (24.4 %) on each axis, no rescale
//     (an axis jumps from 0 to 31): exactly as before. 0..50 %: aurora applies a radial dead zone to each
//     controller's analog stick (PADSetStickDeadZones), the rest of the travel rescaled to the full range,
//     before the keyboard's digital axes are combined with it (they are never dead-zoned).
//   The game has its own: ChkController (80014F60) runs PADClamp (801DDC88, ClampRegion 0x8023D450:
//     sticks min 15, max 72 / 59) on every read, then Peripheral's ClampAnalogPad (|v| < 6 -> 0, clamp
//     64). Each moved axis gets PADClamp's 15 back on top, so the game sees the rescaled value from just
//     past our edge (only its own 6 is left) and the two dead zones do not stack.
//   Inversion: the C stick of every port (the pad, the keyboard's camera keys and the tests'
//     SH_AUTOSTICK alike), before the game reads it: its first-person look and
//     its camera orbit both follow. L / R (camera turn) are buttons: unchanged (the Controles
//     remap can swap them).
#include <dolphin/pad.h>

#include <algorithm>

#include "runtime.h"

namespace sh {
namespace {
constexpr int kPadClampMin = 15;  // PADClamp's stick / substick minimum (ClampRegion 0x8023D450)
}  // namespace

bool StickRadial(bool c_stick) { return (c_stick ? g_settings.deadzone_right : g_settings.deadzone_left) >= 0; }

void StickOptionsBefore() {
    const Settings& s = g_settings;
    const int state = (s.deadzone_left + 1) | (s.deadzone_right + 1) << 8 | int(s.invert_camera_x) << 16 |
                      int(s.invert_camera_y) << 17;
    static int applied = -1;
    if (state == applied)
        return;
    applied = state;
    PADSetStickDeadZones(s.deadzone_left, s.deadzone_right, kPadClampMin);
    Log("sticks: zona muerta izq %d der %d (-1 original), invertir camara x %d y %d", s.deadzone_left,
        s.deadzone_right, s.invert_camera_x, s.invert_camera_y);
}

void StickScripted(int& x, int& y, bool c_stick) {
    if (!StickRadial(c_stick))
        return;  // original: scripted values reach the game as given, as before
    s8 ox = 0, oy = 0;
    PADApplyStickDeadZone(float(x) / 127.0f, float(y) / 127.0f, c_stick ? TRUE : FALSE, &ox, &oy);
    x = ox;
    y = oy;
}

void CameraInvert(int& cx, int& cy) {
    if (g_settings.invert_camera_x)
        cx = std::clamp(-cx, -127, 127);
    if (g_settings.invert_camera_y)
        cy = std::clamp(-cy, -127, 127);
}

}  // namespace sh
