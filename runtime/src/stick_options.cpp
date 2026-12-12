// Controles: stick dead zones and camera inversion (aurora radial dead zone, game clamp kept).
// Notas: docs/notas_codigo.md#stick_options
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
