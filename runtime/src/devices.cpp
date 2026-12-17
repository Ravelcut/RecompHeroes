// Hardware registers (0xCC000000+): CP, PE, VI/PI, MI, DSP/AI, DI, SI, EXI and the write-gather
// pipe that feeds the GX command stream to the native renderer.
#include <SDL3/SDL.h>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <chrono>
#include "runtime.h"

extern "C" {
#include "gxruntime/di.h"
#include "gxruntime/interrupts.h"
#include "gxruntime/platform.h"
}

#include <cstring>
#include <ctime>
#include <algorithm>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#include "platform.h"

void FrameTrace(const char* what, unsigned arg);  // hle.cpp: SH_FRAME_TRACE
extern "C" bool PADIsInputBlocked();

namespace sh {
namespace {

DolInterrupts g_irq;
DolDi g_di;

// ---------------------------------------------------------------- CP / PE / MI
uint16_t g_cp[0x40];
uint16_t g_pe[0x80];
uint16_t g_mi[0x80];
uint16_t g_pe_token = 0;
bool g_cp_bp_hit = false;

// FIFO breakpoint: the GP drains the FIFO as fast as it is written, so an enabled breakpoint
// (which always points at data already written) is reached right away.
void UpdateCpBreakpoint() { g_cp_bp_hit = (g_cp[0x02 / 2] & 0x2) != 0; }

bool CpInterruptPending() { return g_cp_bp_hit && (g_cp[0x02 / 2] & 0x20); }

void UpdatePe() {
    const uint16_t ctrl = g_pe[0x0A / 2];
    dol_interrupts_set_source(&g_irq, DOL_PI_CAUSE_PE_TOKEN, (ctrl & 0x4) && (ctrl & 0x1));
    dol_interrupts_set_source(&g_irq, DOL_PI_CAUSE_PE_FINISH, (ctrl & 0x8) && (ctrl & 0x2));
}

// ---------------------------------------------------------------- PI FIFO + write-gather pipe
uint32_t g_pi_fifo_base = 0, g_pi_fifo_end = 0, g_pi_fifo_wptr = 0;
uint8_t g_gather[64];
uint32_t g_gather_len = 0;

uint32_t CpFifoBase() { return ((uint32_t)g_cp[0x22 / 2] << 16 | g_cp[0x20 / 2]) & 0x03FFFFE0u; }

bool FifoLinked() { return (g_pi_fifo_base & 0x03FFFFE0u) == CpFifoBase(); }

void GatherWrite(uint64_t value, uint32_t size) {
    if (FifoLinked())
        dol_platform_gx_write(value, (uint8_t)size);
    for (uint32_t i = 0; i < size; i++)
        g_gather[g_gather_len++] = (uint8_t)(value >> (8 * (size - 1 - i)));
    while (g_gather_len >= 32) {
        const uint32_t wptr = g_pi_fifo_wptr & 0x03FFFFE0u;
        if (uint8_t* p = GuestPtr(wptr, 32))
            std::memcpy(p, g_gather, 32);
        uint32_t next = wptr + 32;
        uint32_t wrap = g_pi_fifo_wptr & 0x04000000u;
        if (next >= (g_pi_fifo_end & 0x03FFFFE0u) && g_pi_fifo_end) {
            next = g_pi_fifo_base & 0x03FFFFE0u;
            wrap = 0x04000000u;
        }
        g_pi_fifo_wptr = next | wrap;
        std::memmove(g_gather, g_gather + 32, g_gather_len - 32);
        g_gather_len -= 32;
    }
}

// ---------------------------------------------------------------- VI timing
constexpr uint64_t kRetraceTicks = kTimebaseHz / 60;  // NTSC ~59.94, close enough for pacing
uint64_t g_next_retrace = 0;
uint64_t g_retrace_start = 0;

// ---------------------------------------------------------------- SI (controllers)
uint32_t g_si_out[4], g_si_in_h[4], g_si_in_l[4];
uint32_t g_si_poll = 0, g_si_comcsr = 0, g_si_status = 0, g_si_exilk = 0;
uint8_t g_si_io[128];

bool SiControllerPresent(uint32_t ch) { return ch == 0 || dol_platform_available(); }

// Ports with a controller (or keyboard bindings) behind them. PADRead's return value is the rumble
// mask (only port 0), not this: used as the connection mask it kept ports 2-4 empty, so a second
// pad never reached the game (2P mode).
uint32_t ConnectedMask(const DolPadState pads[4]) {
    uint32_t m = 1u;  // port 0 always: the game asks for a controller at boot
    for (uint32_t ch = 1; ch < 4; ch++)
        if (pads[ch].error == 0)
            m |= 1u << ch;
    return m;
}

// Test automation: SH_AUTOINPUT="13:S;15:S;19:A;24:A,R" presses pad-1 buttons at the given
// seconds after launch for ~150 ms (A B X Y S=start Z L R U D <=left >=right), no host input needed.
// SH_AUTOINPUT2: same for pad 2 (only while port 2 has a device: with SH_AUTOINPUT, the keyboard).
uint16_t AutoInputButtons(int port = 0) {
    struct Step {
        double t;
        uint16_t buttons;
    };
    static std::vector<Step> all_steps[2];
    static bool all_parsed[2] = {};
    static const auto t0 = std::chrono::steady_clock::now();
    std::vector<Step>& steps = all_steps[port & 1];
    if (!all_parsed[port & 1]) {
        all_parsed[port & 1] = true;
        if (const char* spec = std::getenv(port ? "SH_AUTOINPUT2" : "SH_AUTOINPUT")) {
            std::string all(spec);
            size_t pos = 0;
            while (pos < all.size()) {
                size_t end = all.find(';', pos);
                if (end == std::string::npos)
                    end = all.size();
                const std::string item = all.substr(pos, end - pos);
                pos = end + 1;
                const size_t colon = item.find(':');
                if (colon == std::string::npos)
                    continue;
                uint16_t b = 0;
                for (char c : item.substr(colon + 1)) {
                    switch (c) {
                    case 'A': b |= 0x100; break;
                    case 'B': b |= 0x200; break;
                    case 'X': b |= 0x400; break;
                    case 'Y': b |= 0x800; break;
                    case 'S': b |= 0x1000; break;
                    case 'Z': b |= 0x10; break;
                    case 'R': b |= 0x20; break;
                    case 'L': b |= 0x40; break;
                    case 'U': b |= 0x08; break;
                    case 'D': b |= 0x04; break;
                    case '<': b |= 0x01; break;
                    case '>': b |= 0x02; break;
                    default: break;
                    }
                }
                steps.push_back({std::atof(item.c_str()), b});
            }
        }
    }
    if (steps.empty())
        return 0;
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    // SH_AUTOINPUT_MS: press length (default 150 ms; shorter for fast repeated presses).
    static const double press = std::getenv("SH_AUTOINPUT_MS") ? std::atof(std::getenv("SH_AUTOINPUT_MS")) / 1000.0 : 0.15;
    uint16_t b = 0;
    for (const Step& s : steps)
        if (now >= s.t && now < s.t + press)
            b |= s.buttons;
    return b;
}

// Test automation: SH_AUTOSTICK="20:60:0:100;..." holds pad-1's main stick at (x, y) from second 20
// to 60 after launch (x/y -127..127, up = +y). Used by the pipeline seed sweep to walk stages.
// Optional 5th/6th fields hold the C stick (camera): "20:60:0:0:100:0".
// SH_AUTOSTICK2: same for pad 2 (only while port 2 has a controller).
static bool AutoStick(int& x, int& y, int& cx, int& cy, int port = 0) {
    struct Hold {
        double from, to;
        int x, y, cx, cy;
    };
    static std::vector<Hold> all_holds[2];
    static bool all_parsed[2] = {};
    static const auto t0 = std::chrono::steady_clock::now();
    std::vector<Hold>& holds = all_holds[port & 1];
    if (!all_parsed[port & 1]) {
        all_parsed[port & 1] = true;
        if (const char* spec = std::getenv(port ? "SH_AUTOSTICK2" : "SH_AUTOSTICK")) {
            const char* p = spec;
            while (*p) {
                Hold h{};
                if (std::sscanf(p, "%lf:%lf:%d:%d:%d:%d", &h.from, &h.to, &h.x, &h.y, &h.cx, &h.cy) >= 4)
                    holds.push_back(h);
                const char* semi = std::strchr(p, ';');
                if (!semi)
                    break;
                p = semi + 1;
            }
        }
    }
    if (holds.empty())
        return false;
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    for (const Hold& h : holds) {
        if (now >= h.from && now < h.to) {
            x = std::clamp(h.x, -127, 127);
            y = std::clamp(h.y, -127, 127);
            cx = std::clamp(h.cx, -127, 127);
            cy = std::clamp(h.cy, -127, 127);
            return true;
        }
    }
    return false;
}

// Ports with a controller, from the last latch (SiTransfer answers type queries from it: no extra
// host pad read per SI command).
static uint32_t g_connected_mask = 1u;
// SI latch: a second PADRead in the same retrace gets the same data (2P held buttons, no repeats).
// Notas: docs/notas_codigo.md#devices-si-latch
static std::atomic<uint16_t> g_host_pad_buttons[4]{};  // pads' own buttons this retrace (HostPadButtons)
static uint32_t g_si_latched = 0;
// SH_PAD_TRACE=1: logs the game's PADStatus (button/err of ports 1-2, DOL 0x8029C1D4; port 1's sticks
// after the game's PADClamp) when it changes, and how many times the game read each port's SI buffer
// since the last retrace.
static uint32_t g_si_reads[4] = {};
static void PadTrace() {
    static const bool on = std::getenv("SH_PAD_TRACE") != nullptr;
    if (!on || g_base == nullptr)
        return;
    static uint32_t last[2] = {0xFFFFFFFFu, 0xFFFFFFFFu}, last_reads = 0xFFFFFFFFu, last_sticks = 0xFFFFFFFFu;
    const uint8_t* st = g_base + 0x8029C1D4u;
    const uint32_t sticks = (uint32_t)st[2] << 24 | (uint32_t)st[3] << 16 | (uint32_t)st[4] << 8 | st[5];
    uint32_t cur[2];
    for (int ch = 0; ch < 2; ch++)
        cur[ch] = (uint32_t)st[ch * 12] << 24 | (uint32_t)st[ch * 12 + 1] << 16 | st[ch * 12 + 10];
    const uint32_t reads = g_si_reads[0] | g_si_reads[1] << 8 | g_connected_mask << 16;
    if (cur[0] != last[0] || cur[1] != last[1] || reads != last_reads || sticks != last_sticks)
        Log("padtrace: p1 btn %04X err %d stick %d %d c %d %d | p2 btn %04X err %d | si reads %u/%u conn %X",
            cur[0] >> 16, (int)(int8_t)cur[0], (int)(int8_t)st[2], (int)(int8_t)st[3], (int)(int8_t)st[4],
            (int)(int8_t)st[5], cur[1] >> 16, (int)(int8_t)cur[1], g_si_reads[0], g_si_reads[1], g_connected_mask);
    last[0] = cur[0]; last[1] = cur[1]; last_reads = reads; last_sticks = sticks;
    g_si_reads[0] = g_si_reads[1] = g_si_reads[2] = g_si_reads[3] = 0;
}

static bool MenuEscBack() {
    static bool s_esc_prev = false;
    static bool s_esc_allowed = false;
    int n = 0;
    const bool* kb = (!StageLoaded() && !PADIsInputBlocked()) ? SDL_GetKeyboardState(&n) : nullptr;
    const bool esc_now = kb != nullptr && SDL_SCANCODE_ESCAPE < n && kb[SDL_SCANCODE_ESCAPE];
    if (!esc_now) {
        s_esc_prev = false;
        s_esc_allowed = false;
        return false;
    }
    if (!s_esc_prev)
        s_esc_allowed = (TitleQuitPhase() == 0);
    s_esc_prev = true;
    return s_esc_allowed;
}

void SiLatchPads() {
    PadTrace();
    DolPadState pads[4] = {};
    uint32_t connected = 1u;
    if (dol_platform_available()) {
        ApplyPlayerDevices();
        StickOptionsBefore();  // Controles: stick dead zones (aurora applies them)
        dol_platform_pad_read(pads);
        connected = ConnectedMask(pads);
        for (uint32_t ch = 0; ch < 4; ch++)
            g_host_pad_buttons[ch].store(pads[ch].button, std::memory_order_relaxed);
    } else {
        for (uint32_t ch = 0; ch < 4; ch++)
            g_host_pad_buttons[ch].store(0u, std::memory_order_relaxed);
    }
    g_connected_mask = connected;
    g_si_latched = 0;
    const bool esc_back = MenuEscBack();
    pads[0].button |= AutoInputButtons() | SkipIntroButtons();
    if (connected & 2u) {
        pads[1].button |= AutoInputButtons(1);
        if (int sx = 0, sy = 0, cx = 0, cy = 0; AutoStick(sx, sy, cx, cy, 1)) {
            StickScripted(sx, sy, false);  // a scripted analog stick gets the Controles dead zone
            pads[1].stick_x = static_cast<decltype(pads[1].stick_x)>(sx);
            pads[1].stick_y = static_cast<decltype(pads[1].stick_y)>(sy);
        }
    }
    if (int sx = 0, sy = 0, cx = 0, cy = 0; AutoStick(sx, sy, cx, cy)) {
        StickScripted(sx, sy, false);
        pads[0].stick_x = static_cast<decltype(pads[0].stick_x)>(sx);
        pads[0].stick_y = static_cast<decltype(pads[0].stick_y)>(sy);
        if (cx != 0 || cy != 0) {
            StickScripted(cx, cy, true);
            pads[0].substick_x = static_cast<decltype(pads[0].substick_x)>(cx);
            pads[0].substick_y = static_cast<decltype(pads[0].substick_y)>(cy);
        }
    }
    // Controles: camera inversion, every port's C stick (after the tests' SH_AUTOSTICK).
    for (DolPadState& p : pads) {
        int cx = p.substick_x, cy = p.substick_y;
        CameraInvert(cx, cy);
        p.substick_x = static_cast<decltype(p.substick_x)>(cx);
        p.substick_y = static_cast<decltype(p.substick_y)>(cy);
    }
    if (CheatFreecamPad(pads[0].button, pads[0].stick_x, pads[0].stick_y, pads[0].substick_x, pads[0].substick_y,
                        pads[0].trigger_left, pads[0].trigger_right))
    {
        const auto start = static_cast<decltype(pads[0].button)>(pads[0].button & 0x1000u);
        pads[0] = DolPadState{};  // F4 free camera: the player stands still; START still pauses
        pads[0].button = start;
    }
    for (uint32_t ch = 0; ch < 4; ch++) {
        if (!(g_si_poll & (0x80u >> ch)))
            continue;
        const bool present = ch == 0 || (connected & (1u << ch));
        if (!present) {
            g_si_status |= 0x08u << (24 - 8 * ch);  // NOREP
            continue;
        }
        const DolPadState& p = pads[ch];
        uint32_t buttons = (p.button & 0x1F7Fu);
        const bool swap_back = !StageLoaded() && MenuEastIsBackForPort(ch);
        if (ch == 0)
            ButtonIconsDevice(Player1Keyboard(), swap_back);
        if (swap_back) {
            const uint32_t b = buttons & 0x0200u;
            const uint32_t x = buttons & 0x0400u;
            buttons = (buttons & ~0x0600u) | (x >> 1) | (b << 1);
        }
        const int kb_port = KeyboardPort();
        if (esc_back && (ch == 0u || (kb_port >= 0 && ch == uint32_t(kb_port))))
            buttons |= 0x0200u;  // Esc always acts as Back (GameCube B) in game menus
        g_si_in_h[ch] = (buttons << 16) | 0x00800000u | ((uint32_t)(uint8_t)(p.stick_x + 128) << 8) |
                        (uint8_t)(p.stick_y + 128);
        g_si_in_l[ch] = ((uint32_t)(uint8_t)(p.substick_x + 128) << 24) |
                        ((uint32_t)(uint8_t)(p.substick_y + 128) << 16) |
                        ((uint32_t)p.trigger_left << 8) | p.trigger_right;
        g_si_status |= 0x20u << (24 - 8 * ch);  // RDST
        g_si_latched |= 1u << ch;
    }
}

bool SiRdst() { return (g_si_status & 0x20202020u) != 0; }

void UpdateSi() {
    if (SiRdst())
        g_si_comcsr |= 0x10000000u;
    else
        g_si_comcsr &= ~0x10000000u;
    const bool pending = ((g_si_comcsr & 0x80000000u) && (g_si_comcsr & 0x40000000u)) ||
                         ((g_si_comcsr & 0x10000000u) && (g_si_comcsr & 0x08000000u));
    dol_interrupts_set_source(&g_irq, DOL_PI_CAUSE_SI, pending);
}

void SiTransfer() {
    const uint32_t ch = (g_si_comcsr >> 1) & 3;
    uint32_t out_len = (g_si_comcsr >> 16) & 0x7F;
    uint32_t in_len = (g_si_comcsr >> 8) & 0x7F;
    if (!out_len) out_len = 128;
    if (!in_len) in_len = 128;
    const uint8_t cmd = g_si_io[0];
    uint8_t resp[16] = {};
    uint32_t resp_len = 0;
    bool present = SiControllerPresent(ch);
    if (ch != 0)
        present = dol_platform_available() && (g_connected_mask & (1u << ch)) != 0;
    if (present) {
        switch (cmd) {
        case 0x00:
        case 0xFF:
            resp[0] = 0x09; resp[1] = 0x00; resp[2] = 0x00;  // standard controller
            resp_len = 3;
            break;
        case 0x41:
        case 0x42:
            resp[0] = 0x00; resp[1] = 0x80;
            resp[2] = resp[3] = resp[4] = resp[5] = 0x80;
            resp[6] = resp[7] = 0x1F;
            resp_len = 10;
            break;
        default:
            resp_len = 0;
            break;
        }
    }
    g_si_status &= ~(0x0Fu << (24 - 8 * ch));
    if (!present || resp_len == 0) {
        g_si_comcsr |= 0x20000000u;  // COMERR
        g_si_status |= 0x08u << (24 - 8 * ch);
    } else {
        g_si_comcsr &= ~0x20000000u;
        std::memcpy(g_si_io, resp, resp_len < in_len ? resp_len : in_len);
    }
    g_si_comcsr &= ~1u;
    g_si_comcsr |= 0x80000000u;
    UpdateSi();
}

uint32_t SiRead(uint32_t off) {
    if (off < 0x30) {
        const uint32_t ch = off / 0xC, r = off % 0xC;
        if (r == 0) return g_si_out[ch];
        if (r == 4) {
            g_si_reads[ch]++;
            g_si_status &= ~(0x20u << (24 - 8 * ch));
            UpdateSi();
            return g_si_in_h[ch];
        }
        return g_si_in_l[ch];
    }
    switch (off) {
    case 0x30: return g_si_poll;
    case 0x34: return g_si_comcsr;
    case 0x38:
        // Re-arm consumed latches (see g_si_latched). Not with RDST interrupts on: those would refire.
        if (!(g_si_comcsr & 0x08000000u))
            for (uint32_t ch = 0; ch < 4; ch++)
                if ((g_si_latched & (1u << ch)) && (g_si_poll & (0x80u >> ch)))
                    g_si_status |= 0x20u << (24 - 8 * ch);
        return g_si_status;
    case 0x3C: return g_si_exilk;
    }
    if (off >= 0x80 && off < 0x100) {
        const uint8_t* p = g_si_io + (off - 0x80);
        return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    }
    return 0;
}

// Rumble: PADControlMotor puts the motor in the low 2 bits of the channel's output command
// (0x40 cc mm: 0 stop, 1 rumble, 2 hard stop); pass each change to the host controller.
extern "C" void aurora_pad_set_rumble_scale(float scale);
void SiMotor(uint32_t ch, uint32_t v) {
    static uint32_t last[4] = {~0u, ~0u, ~0u, ~0u};
    if ((v >> 16) != 0x40u)
        return;
    const uint32_t motor = v & 3u;
    if (motor == last[ch])
        return;
    last[ch] = motor;
    static const bool log = std::getenv("SH_RUMBLE_LOG") != nullptr;
    if (log)
        Log("rumble: port %u motor %u (%d %%)", ch + 1, motor, g_settings.rumble_strength);
    aurora_pad_set_rumble_scale(float(g_settings.rumble_strength) / 100.0f);
    dol_platform_pad_control_motor(ch, motor);
}

void SiWrite(uint32_t off, uint32_t v) {
    if (off < 0x30) {
        const uint32_t ch = off / 0xC, r = off % 0xC;
        if (r == 0) {
            g_si_out[ch] = v;
            SiMotor(ch, v);
        }
        return;
    }
    switch (off) {
    case 0x30: g_si_poll = v; return;
    case 0x34:
        if (v & 0x80000000u) g_si_comcsr &= ~0x80000000u;  // TCINT w1c
        g_si_comcsr = (g_si_comcsr & 0xB0000000u) | (v & 0x4F7F7F07u);
        if (v & 1) SiTransfer();
        UpdateSi();
        return;
    case 0x38:
        if (v & 0x80000000u) {  // WR: copy out buffers (already latched)
        }
        // error bits are write-one-to-clear
        g_si_status &= ~(v & 0x0F0F0F0Fu);
        return;
    case 0x3C: g_si_exilk = v; return;
    }
    if (off >= 0x80 && off < 0x100) {
        uint8_t* p = g_si_io + (off - 0x80);
        p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
    }
}

// ---------------------------------------------------------------- EXI (IPL: RTC/SRAM/ROM)
struct ExiChannel {
    uint32_t csr = 0, mar = 0, len = 0, cr = 0, data = 0;
    uint32_t selected_cs = 0;
    uint32_t bytes = 0;  // bytes transferred since chip select
    uint32_t command = 0;
};
ExiChannel g_exi[3];
uint8_t g_sram[64];

void InitSram() {
    std::memset(g_sram, 0, sizeof(g_sram));
    // 0x00 checksum, 0x02 inverse checksum, 0x04 ead0, 0x08 ead1, 0x0C counter bias,
    // 0x10 display offset, 0x11 ntd (video), 0x12 language, 0x13 flags.
    g_sram[0x11] = 0x00;
    g_sram[0x12] = (uint8_t)std::clamp(g_settings.language, 0, 4);  // IPL language (game text)
    g_sram[0x13] = 0x2C;  // sound mode stereo, boot flags as the IPL leaves them
    // OSSramEx at 0x14: flashID[2][12] stay zero; flashIDCheckSum[chan] = ~sum(flashID[chan]).
    g_sram[0x14 + 0x26] = 0xFF;
    g_sram[0x14 + 0x27] = 0xFF;
    uint16_t chk = 0, inv = 0;
    for (int i = 0x0C; i < 0x14; i += 2) {
        const uint16_t w = (uint16_t)(g_sram[i] << 8 | g_sram[i + 1]);
        chk += w;
        inv += (uint16_t)~w;
    }
    g_sram[0] = chk >> 8; g_sram[1] = (uint8_t)chk;
    g_sram[2] = inv >> 8; g_sram[3] = (uint8_t)inv;
}

uint32_t RtcSeconds() {
    // Seconds since 2000-01-01 00:00 local time.
    std::time_t now = std::time(nullptr);
    std::tm lt;
#ifdef _WIN32
    localtime_s(&lt, &now);
#else
    localtime_r(&now, &lt);
#endif
    std::tm base{};
    base.tm_year = 100; base.tm_mon = 0; base.tm_mday = 1;
#ifndef _WIN32
#define _mkgmtime timegm
#endif
    const std::time_t t2000 = _mkgmtime(&base);
    const std::time_t local_as_utc = _mkgmtime(&lt);
    return (uint32_t)(local_as_utc - t2000);
}

// IPL device byte stream: first 4 bytes are the command, the rest is data.
uint8_t IplReadByte(ExiChannel& c, uint32_t index) {
    const uint32_t addr = (c.command & 0x7FFFFF00u) >> 6;
    if (addr & 0x00800000u) {
        const uint32_t reg = addr & 0x7FFFFFu;
        if (reg == 0x0000) {  // RTC
            const uint32_t s = RtcSeconds();
            return (uint8_t)(s >> (8 * (3 - (index & 3))));
        }
        if (reg >= 0x0004 && reg < 0x0004 + 0x40 / 4 * 0 + 0x40) {
            const uint32_t off = (reg - 4) * 4 + index;  // SRAM
            return off < 64 ? g_sram[off] : 0;
        }
        return 0;
    }
    return 0;  // mask ROM (fonts): not available, reads as zero
}

void IplWriteByte(ExiChannel& c, uint32_t index, uint8_t v) {
    const uint32_t addr = (c.command & 0x7FFFFF00u) >> 6;
    if ((addr & 0x00800000u) && (addr & 0x7FFFFFu) >= 4 && (addr & 0x7FFFFFu) < 0x400) {
        const uint32_t off = ((addr & 0x7FFFFFu) - 4) * 4 + index;
        if (off < 64)
            g_sram[off] = v;
    }
}

// ---- Memory card in slot A (channel 0, CS0): 4 Mbit (59 blocks) raw flash image.
constexpr uint32_t kCardSize = 0x80000u;
constexpr uint32_t kCardId = 0x00000004u;  // size in Mbit; latency/sector-size codes 0
std::vector<uint8_t> g_card;
std::filesystem::path g_card_path;
uint8_t g_card_cmd[8];
uint32_t g_card_ptr = 0;  // flash offset for the current read/program
bool g_card_irq_enable = false;
bool g_card_dirty = false;
uint8_t g_card_status = 0x41;  // unlocked | ready

uint64_t g_card_last_write = 0;  // timebase of the last flash change
std::mutex g_card_io;            // serializes writes of the .raw file

void CardWriteFile(const std::vector<uint8_t>& data) {
    std::lock_guard lk(g_card_io);
    std::error_code ec;
    std::filesystem::create_directories(g_card_path.parent_path(), ec);
    std::filesystem::path tmp = g_card_path;
    tmp += ".tmp";
    if (FILE* f = plat::Fopen(tmp, "wb")) {
        const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
        std::fclose(f);
        if (ok)
            std::filesystem::rename(tmp, g_card_path, ec);  // atomic replace
    }
}

// A flash erase/program only marks the card dirty. Formatting or saving issues hundreds of
// sector erases and 128-byte page programs; rewriting the whole 512 KB file for each one on
// the game thread stalled the game (and starved audio: a loud pop). The file is written once
// the card has been idle for a moment, from a snapshot, on a background thread.
void CardMarkDirty() {
    g_card_dirty = true;
    g_card_last_write = TimebaseNow();
}

void CardSaveIfIdle(uint64_t now) {
    if (!g_card_dirty || g_card_path.empty() || now - g_card_last_write < kTimebaseHz / 4)
        return;
    g_card_dirty = false;
    std::thread([snapshot = g_card] { CardWriteFile(snapshot); }).detach();
}

uint32_t CardAddress() {
    return (uint32_t)(g_card_cmd[1] & 0x7F) << 17 | (uint32_t)g_card_cmd[2] << 9 | (uint32_t)(g_card_cmd[3] & 3) << 7 |
           (g_card_cmd[4] & 0x7F);
}

void CardTransferByte(ExiChannel& c, bool write, uint8_t* byte) {
    const uint32_t i = c.bytes;
    if (write && i < sizeof(g_card_cmd))
        g_card_cmd[i] = *byte;
    const uint8_t op = g_card_cmd[0];
    if (i == 0) {
        if (!write)
            *byte = 0xFF;
        return;
    }
    switch (op) {
    case 0x00:  // device ID: 2 command bytes, then 4 ID bytes
        if (!write)
            *byte = i >= 2 && i < 6 ? (uint8_t)(kCardId >> (8 * (5 - i))) : 0;
        break;
    case 0x83:  // status
        if (!write)
            *byte = g_card_status;
        break;
    case 0x52:  // read array: 5 command bytes, latency dummies (writes), then data
        if (write) {
            if (i == 4)
                g_card_ptr = CardAddress();
        } else if (i >= 5) {
            *byte = g_card_ptr < kCardSize ? g_card[g_card_ptr] : 0xFF;
            g_card_ptr++;
        } else {
            *byte = 0xFF;
        }
        break;
    case 0xF2:  // page program
        if (write) {
            if (i == 4)
                g_card_ptr = CardAddress();
            else if (i >= 5 && g_card_ptr < kCardSize) {
                g_card[g_card_ptr++] = *byte;
                CardMarkDirty();
            }
        }
        break;
    default:
        if (!write)
            *byte = 0;
        break;
    }
}

// Chip select released: commit the command that just finished.
void CardDeselect(ExiChannel& c) {
    if (c.bytes == 0)
        return;
    // SH_CARD_LOG=1: every command but read/status/write. Off by default: a save sent ~250 lines,
    // each one flushed to the log file, during the autosave.
    static const bool s_card_log = std::getenv("SH_CARD_LOG") != nullptr;
    if (s_card_log && g_card_cmd[0] != 0x52 && g_card_cmd[0] != 0x83 && g_card_cmd[0] != 0xF2)
        Log("card cmd %02X %02X %02X (%u bytes)", g_card_cmd[0], g_card_cmd[1], g_card_cmd[2], c.bytes);
    bool done_irq = false;
    switch (g_card_cmd[0]) {
    case 0x89:  // clear status
        g_card_status &= ~0x18u;
        break;
    case 0x81:  // interrupt enable
        g_card_irq_enable = (g_card_cmd[1] & 1) != 0;
        break;
    case 0xF1: {  // sector erase (8 KiB)
        const uint32_t a = ((uint32_t)(g_card_cmd[1] & 0x7F) << 17 | (uint32_t)g_card_cmd[2] << 9) & ~0x1FFFu;
        if (a < kCardSize)
            std::memset(g_card.data() + a, 0xFF, 0x2000);
        CardMarkDirty();
        done_irq = true;
        break;
    }
    case 0xF4:  // chip erase
        std::fill(g_card.begin(), g_card.end(), (uint8_t)0xFF);
        CardMarkDirty();
        done_irq = true;
        break;
    case 0xF2:
        done_irq = true;
        break;
    }
    if (done_irq) {
        if (g_card_irq_enable)
            c.csr |= 0x2;  // EXIINT
    }
}

bool ExiDevicePresent(uint32_t ch, uint32_t cs) { return ch == 0 && cs == 1; }

void ExiTransferByte(ExiChannel& c, uint32_t ch, bool write, uint8_t* byte) {
    const uint32_t cs = c.selected_cs;
    if (ch == 0 && cs == 0 && !g_card.empty()) {
        CardTransferByte(c, write, byte);
        c.bytes++;
        return;
    }
    if (!ExiDevicePresent(ch, cs)) {
        if (!write) *byte = 0xFF;
        c.bytes++;
        return;
    }
    if (c.bytes < 4) {
        if (write)
            c.command = (c.command & ~(0xFFu << (8 * (3 - c.bytes)))) | ((uint32_t)*byte << (8 * (3 - c.bytes)));
        else
            *byte = 0;
    } else {
        const uint32_t index = c.bytes - 4;
        if (write) {
            if (c.command & 0x80000000u)
                IplWriteByte(c, index, *byte);
        } else {
            *byte = IplReadByte(c, index);
        }
    }
    c.bytes++;
}

void UpdateExi() {
    bool pending = false;
    for (auto& c : g_exi)
        pending |= ((c.csr & 0x2) && (c.csr & 0x1)) || ((c.csr & 0x8) && (c.csr & 0x4)) ||
                   ((c.csr & 0x800) && (c.csr & 0x400));
    dol_interrupts_set_source(&g_irq, DOL_PI_CAUSE_EXI, pending);
}

void ExiWrite(uint32_t off, uint32_t v) {
    const uint32_t ch = off / 0x14, r = off % 0x14;
    if (ch >= 3) return;
    ExiChannel& c = g_exi[ch];
    switch (r) {
    case 0x00: {
        const uint32_t w1c = v & 0x80Au;
        c.csr &= ~w1c;
        const uint32_t keep_ro = c.csr & (0x80Au | 0x1000u);
        c.csr = keep_ro | (v & ~(0x80Au | 0x1000u));
        const uint32_t csbits = (v >> 7) & 7;
        const uint32_t cs = csbits & 1 ? 0 : csbits & 2 ? 1 : csbits & 4 ? 2 : 3;
        if (cs != c.selected_cs) {
            if (ch == 0 && c.selected_cs == 0 && !g_card.empty())
                CardDeselect(c);
            c.selected_cs = cs;
            c.bytes = 0;
            c.command = 0;
        }
        break;
    }
    case 0x04: c.mar = v & 0x03FFFFE0u; break;
    case 0x08: c.len = v & 0x03FFFFE0u; break;
    case 0x0C:
        c.cr = v & 0x3F;
        if (v & 1) {
            const bool dma = v & 2;
            const uint32_t rw = (v >> 2) & 3;
            if (dma) {
                uint8_t* p = GuestPtr(c.mar, c.len);
                for (uint32_t i = 0; p && i < c.len; i++)
                    ExiTransferByte(c, ch, rw == 1, p + i);
            } else {
                const uint32_t n = ((v >> 4) & 3) + 1;
                uint32_t result = 0;
                for (uint32_t i = 0; i < n; i++) {
                    uint8_t b = (uint8_t)(c.data >> (24 - 8 * i));
                    ExiTransferByte(c, ch, rw == 1, &b);
                    result |= (uint32_t)b << (24 - 8 * i);
                }
                if (rw != 1)
                    c.data = result;
            }
            c.cr &= ~1u;
            c.csr |= 0x8;  // TCINT
        }
        break;
    case 0x10: c.data = v; break;
    }
    UpdateExi();
}

uint32_t ExiRead(uint32_t off) {
    const uint32_t ch = off / 0x14, r = off % 0x14;
    if (ch >= 3) return 0;
    ExiChannel& c = g_exi[ch];
    switch (r) {
    case 0x00: {
        uint32_t v = c.csr & ~0x1000u;
        if (ch == 0 && !g_card.empty())
            v |= 0x1000u;  // EXT: memory card in slot A
        return v;
    }
    case 0x04: return c.mar;
    case 0x08: return c.len;
    case 0x0C: return c.cr;
    case 0x10: return c.data;
    }
    return 0;
}

// ---------------------------------------------------------------- DI (disc drive over game/)
DolDiCommandResult DiExecute(void*, DolDiCommand* cmd) {
    const uint32_t op = cmd->command[0] >> 24;
    switch (op) {
    case 0xA8: {
        uint64_t offset;
        uint32_t length;
        if ((cmd->command[0] & 0xFF) == 0x40) {  // read disc ID
            offset = 0;
            length = 0x20;
        } else {
            offset = (uint64_t)cmd->command[1] << 2;
            length = cmd->command[2];
        }
        if (length > cmd->dma_length)
            length = cmd->dma_length;
        uint8_t* dst = GuestPtr(cmd->dma_address, length);
        if (!dst || !DvdRead(offset, dst, length)) {
            Log("DI read failed: offset %llX len %X -> %08X", (unsigned long long)offset, length,
                cmd->dma_address);
            return DOL_DI_COMMAND_ERROR;
        }
        return DOL_DI_COMMAND_COMPLETE;
    }
    case 0x12: {  // inquiry
        if (uint8_t* dst = GuestPtr(cmd->dma_address, 0x20)) {
            static const uint8_t info[0x20] = {0x00, 0x00, 0x00, 0x02, 0x20, 0x02, 0x04, 0x02,
                                               0x61, 0x00, 0x00, 0x00};
            std::memcpy(dst, info, 0x20);
        }
        return DOL_DI_COMMAND_COMPLETE;
    }
    case 0xE0:  // request error
    case 0xE2:  // audio stream status
        if (cmd->immediate_data)
            *cmd->immediate_data = 0;
        return DOL_DI_COMMAND_COMPLETE;
    default:
        return DOL_DI_COMMAND_COMPLETE;
    }
}

// ---------------------------------------------------------------- AI
uint32_t g_ai_cr = 0, g_ai_vr = 0, g_ai_scnt = 0, g_ai_it = 0;
uint64_t g_ai_scnt_tb = 0;  // timebase when g_ai_scnt was last brought up to date

// Streaming sample counter: runs while PSTAT is set, at 48 kHz (AISFR=1) or 32 kHz.
void AdvanceAiCounter(uint64_t now) {
    if (g_ai_cr & 1) {
        const uint64_t rate = (g_ai_cr & 2) ? 48000 : 32000;
        const uint64_t samples = (now - g_ai_scnt_tb) * rate / kTimebaseHz;
        if (samples) {
            const uint32_t before = g_ai_scnt;
            g_ai_scnt += (uint32_t)samples;
            g_ai_scnt_tb += samples * kTimebaseHz / rate;
            if ((g_ai_cr & 0x10) && before < g_ai_it && g_ai_scnt >= g_ai_it)
                g_ai_cr |= 0x8;  // AIINT
        }
    } else {
        g_ai_scnt_tb = now;
    }
}

void UpdateAi() {
    dol_interrupts_set_source(&g_irq, DOL_PI_CAUSE_AI, (g_ai_cr & 0x8) && (g_ai_cr & 0x4));
}

void SyncSources() {
    UpdatePe();
    dol_interrupts_set_source(&g_irq, DOL_PI_CAUSE_CP, CpInterruptPending());
    UpdateSi();
    UpdateExi();
    UpdateAi();
    dol_interrupts_set_source(&g_irq, DOL_PI_CAUSE_DI, dol_di_interrupt_pending(&g_di));
    dol_interrupts_set_source(&g_irq, DOL_PI_CAUSE_DSP, DspInterruptPending());
}

uint32_t ViCurrentLineRegs(uint64_t now) {
    const uint64_t into = (now - g_retrace_start) % kRetraceTicks;
    const uint32_t line = 1 + (uint32_t)(into * 263 / kRetraceTicks);
    const uint32_t hct = 1 + (uint32_t)((into * 263 % kRetraceTicks) * 858 / kRetraceTicks);
    return (line << 16) | hct;
}

}  // namespace

uint16_t HostPadButtons(uint32_t port) {
    return port < 4u ? g_host_pad_buttons[port].load(std::memory_order_relaxed) : 0u;
}

void SetMemoryCardPath(const std::filesystem::path& path) { g_card_path = path; }

void MemoryCardFlush() {
    if (g_card_dirty && !g_card_path.empty() && !g_card.empty()) {
        g_card_dirty = false;
        CardWriteFile(g_card);
    }
    std::lock_guard lk(g_card_io);  // wait for a background write still in flight
}

void DevicesInit() {
    dol_interrupts_init(&g_irq);
    dol_di_init(&g_di);
    dol_di_set_command_callback(&g_di, DiExecute, nullptr);
    dol_di_set_disc_present(&g_di, true);
    std::memset(g_cp, 0, sizeof(g_cp));
    std::memset(g_pe, 0, sizeof(g_pe));
    std::memset(g_mi, 0, sizeof(g_mi));
    InitSram();
    g_card.assign(kCardSize, 0xFF);
    if (!g_card_path.empty()) {
        if (FILE* f = plat::Fopen(g_card_path, "rb")) {
            std::fread(g_card.data(), 1, kCardSize, f);
            std::fclose(f);
            Log("memory card A: %s", g_card_path.string().c_str());
        } else {
            Log("memory card A: new card %s", g_card_path.string().c_str());
        }
    }
    for (auto& c : g_exi)
        c = ExiChannel{};
    g_exi[0].csr |= 0x1000u;  // EXT: IPL chip present on channel 0
    g_exi[0].selected_cs = 3;
    g_exi[1].selected_cs = 3;
    g_exi[2].selected_cs = 3;
    g_ai_cr = 0;
    g_retrace_start = TimebaseNow();
    g_next_retrace = g_retrace_start + kRetraceTicks;
    DspInit();
}

// steady_clock ns of the last VI retrace (the one the game's current frame started at), for the
// renderer's present pacing (dol_aurora_set_retrace_source). Game thread.
long long LastRetraceSteadyNs() {
    const uint64_t now = TimebaseNow();
    const uint64_t ago = now > g_retrace_start ? now - g_retrace_start : 0;
    const long long ago_ns = (long long)(ago / kTimebaseHz * 1000000000ull + (ago % kTimebaseHz) * 1000000000ull / kTimebaseHz);
    return (long long)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count() - ago_ns;
}

void RequestEarlyRetrace() {
    const uint64_t now = TimebaseNow();
    if (g_next_retrace > now)
        g_next_retrace = now;
}

void VideoRetraceTick() {
    ModsCheatsTick();
    dol_interrupts_assert_vi_retrace(&g_irq);
    SiLatchPads();
    UpdateSi();
}

void DevicesUpdate(uint64_t now) {
    CardSaveIfIdle(now);
    static uint64_t s_next_icons = 0;  // auto button style follows controller hot-plug
    if (now >= s_next_icons) {
        s_next_icons = now + kTimebaseHz;
        RequestButtonIcons();
    }
    if (now >= g_next_retrace) {
        // Skip retraces we missed while the game was busy instead of bursting them.
        g_retrace_start = g_next_retrace;
        while (g_next_retrace <= now)
            g_next_retrace += kRetraceTicks;
        VideoRetraceTick();
        if (dol_platform_available() && dol_platform_should_quit()) {
            MemoryCardFlush();
            ClearCachesOnExit();
            plat::ExitNow(0);
        }
    }
    DspUpdate(now);
    AdvanceAiCounter(now);
    SyncSources();
}

bool ExternalInterruptPending() {
    SyncSources();
    return dol_interrupts_external_pending(&g_irq);
}

uint64_t NextDeviceDeadline() {
    const uint64_t d = DspNextDeadline();
    return d < g_next_retrace ? d : g_next_retrace;
}

std::string DebugIrqState() {
    SyncSources();
    char b[160];
    std::snprintf(b, sizeof(b), "pi cause=%08X mask=%08X di=%08X/%08X vi30=%02X%02X%02X%02X pe=%04X",
                  dol_interrupts_pi_cause(&g_irq), dol_interrupts_pi_mask(&g_irq), g_di.status, g_di.control,
                  g_irq.vi_regs[0x30], g_irq.vi_regs[0x31], g_irq.vi_regs[0x32], g_irq.vi_regs[0x33],
                  g_pe[0x0A / 2]);
    return b;
}

uint32_t AiDspSampleRate() { return (g_ai_cr & 0x40) ? 32000u : 48000u; }

// GX fences (GXDrawDone / GXSetDrawSync). With threaded GX they complete when the render
// thread has consumed every command before them (like the real GP finishing); the game
// thread then raises the PE interrupt at its next safe point. No artificial delay.
std::atomic<uint32_t> g_pe_async{0};  // bit 0 finish, bit 1 token
std::atomic<uint32_t> g_pe_async_token{0};

void GpuFenceDone(bool is_token, uint16_t token) {  // any thread
    ::FrameTrace(is_token ? "tokendone" : "finishdone", token);
    if (is_token) {
        g_pe_async_token.store(token);
        g_pe_async.fetch_or(2u);
    } else {
        g_pe_async.fetch_or(1u);
    }
    WakeIdle();
}

void PollPeAsync() {
    const uint32_t f = g_pe_async.load(std::memory_order_acquire);
    if (f == 0)
        return;
    const uint32_t got = g_pe_async.exchange(0);
    if (got & 2u)
        SignalPeToken((uint16_t)g_pe_async_token.load());
    if (got & 1u)
        SignalPeFinish();
}

void SignalPeFinish() {
    g_pe[0x0A / 2] |= 0x8;
    UpdatePe();
    RaiseIrq();
}

void SignalPeToken(uint16_t token) {
    g_pe_token = token;
    g_pe[0x0E / 2] = token;
    g_pe[0x0A / 2] |= 0x4;
    UpdatePe();
    RaiseIrq();
}

// XF 0x104F = playable-character draws; XF 0x104E = depth bias (float bits). Live FIFO only.
// Notas: docs/notas_codigo.md#devices-xf-tags
void GxDepthBias(float ndc) {
    if (!FifoLinked())
        return;
    uint32_t bits;
    std::memcpy(&bits, &ndc, 4);
    GatherWrite(0x10, 1);
    GatherWrite(0x104Eu, 4);
    GatherWrite(bits, 4);
}

// XF 0x104C-0x104D = which object a draw is (interp pairing): the RenderWare atomic being drawn and the
// instance (the vector its frame was translated to: one ring, one laser segment), 0 = none. One XF load
// of both, only when they change. Notas: docs/notas_codigo.md#devices-xf-tags
void GxTagObject(uint32_t atomic, uint32_t instance) {
    static uint32_t s_atomic = 0, s_instance = 0;
    if ((atomic == s_atomic && instance == s_instance) || !FifoLinked())
        return;
    s_atomic = atomic;
    s_instance = instance;
    GatherWrite(0x10, 1);
    GatherWrite(0x0001104Cu, 4);  // 2 registers from 0x104C
    GatherWrite(atomic, 4);
    GatherWrite(instance, 4);
}

void GxTagPlayer(bool on) {
    if (!FifoLinked())
        return;
    GatherWrite(0x10, 1);       // XF load, 1 word
    GatherWrite(0x104Fu, 4);
    GatherWrite(on ? 1u : 0u, 4);
}

}  // namespace sh

using namespace sh;

namespace {

uint32_t Read16Reg(const uint16_t* regs, uint32_t off, uint32_t size) {
    if (size == 4)
        return (uint32_t)regs[(off / 2) & 0x7F] << 16 | regs[(off / 2 + 1) & 0x7F];
    return regs[(off / 2) & 0x7F];
}

void Write16Reg(uint16_t* regs, uint32_t off, uint32_t value, uint32_t size) {
    if (size == 4) {
        regs[(off / 2) & 0x7F] = (uint16_t)(value >> 16);
        regs[(off / 2 + 1) & 0x7F] = (uint16_t)value;
    } else {
        regs[(off / 2) & 0x7F] = (uint16_t)value;
    }
}

}  // namespace

uint32_t ppc_mmio_read(uint32_t ea, uint32_t size) {
    if (ea >= 0xE0000000u) {
        const uint8_t* p = GuestPtr(ea, size);
        if (!p) return 0;
        uint32_t v = 0;
        for (uint32_t i = 0; i < size; i++)
            v = v << 8 | p[i];
        return v;
    }
    const uint32_t a = ea & 0xFFFFFF00u ? ea : ea;
    if (a >= 0xCC000000u && a < 0xCC001000u) {  // CP
        const uint32_t off = a & 0x7F;
        if (off == 0x00) return 0x000C | (g_cp_bp_hit ? 0x10 : 0);  // GP idle; breakpoint
        if (off == 0x30 || off == 0x32) return 0;  // read/write distance
        if (off == 0x38) return g_cp[0x34 / 2];
        if (off == 0x3A) return g_cp[0x36 / 2];
        return Read16Reg(g_cp, off, size);
    }
    if (a >= 0xCC001000u && a < 0xCC002000u) {  // PE
        const uint32_t off = a & 0xFF;
        if (off == 0x0E) return g_pe_token;
        return Read16Reg(g_pe, off, size);
    }
    if (a >= 0xCC002000u && a < 0xCC002100u) {  // VI
        const uint32_t off = a & 0xFF;
        if (off == 0x2C || off == 0x2E) {
            const uint32_t v = ViCurrentLineRegs(TimebaseNow());
            if (size == 4 && off == 0x2C) return v;
            return off == 0x2C ? v >> 16 : v & 0xFFFF;
        }
        return (uint32_t)dol_interrupts_mmio_read(&g_irq, ea, (uint8_t)size);
    }
    if (a >= 0xCC003000u && a < 0xCC003100u) {  // PI
        switch (a & 0xFF) {
        case 0x00:
        case 0x04: SyncSources(); return (uint32_t)dol_interrupts_mmio_read(&g_irq, ea, (uint8_t)size);
        case 0x0C: return g_pi_fifo_base;
        case 0x10: return g_pi_fifo_end;
        case 0x14: return g_pi_fifo_wptr;
        case 0x2C: return 0x246500B1u;  // hardware revision
        default: return 0;
        }
    }
    if (a >= 0xCC004000u && a < 0xCC005000u)  // MI
        return Read16Reg(g_mi, a & 0xFF, size);
    if (a >= 0xCC005000u && a < 0xCC005200u) {  // DSP / ARAM / AI DMA
        const uint32_t off = a & 0x1FF;
        if (size == 4)
            return (uint32_t)DspRead16(off) << 16 | DspRead16(off + 2);
        return DspRead16(off);
    }
    if (a >= 0xCC006000u && a < 0xCC006040u) {  // DI
        SyncSources();
        return (uint32_t)dol_di_mmio_read(&g_di, ea & ~3u, 4);
    }
    if (a >= 0xCC006400u && a < 0xCC006500u)  // SI
        return SiRead(a & 0xFF);
    if (a >= 0xCC006800u && a < 0xCC006840u)  // EXI
        return ExiRead(a & 0x3F);
    if (a >= 0xCC006C00u && a < 0xCC006C20u) {  // AI
        switch (a & 0x1F) {
        case 0x00: return g_ai_cr;
        case 0x04: return g_ai_vr;
        case 0x08: AdvanceAiCounter(TimebaseNow()); return g_ai_scnt;
        case 0x0C: return g_ai_it;
        }
        return 0;
    }
    Log("unhandled MMIO read%u %08X", size * 8, ea);
    return 0;
}

void ppc_mmio_write(uint32_t ea, uint32_t value, uint32_t size) {
    if (ea >= 0xE0000000u) {
        if (uint8_t* p = GuestPtr(ea, size))
            for (uint32_t i = 0; i < size; i++)
                p[i] = (uint8_t)(value >> (8 * (size - 1 - i)));
        return;
    }
    if ((ea & 0xFFFFF000u) == 0xCC008000u) {  // write-gather pipe
        GatherWrite(value, size);
        return;
    }
    const uint32_t a = ea;
    if (a >= 0xCC000000u && a < 0xCC001000u) {
        Write16Reg(g_cp, a & 0x7F, value, size);
        const uint32_t off = a & 0x7F;
        if (off == 0x02 || off == 0x3C || off == 0x3E) {
            UpdateCpBreakpoint();
            RaiseIrq();
        }
        return;
    }
    if (a >= 0xCC001000u && a < 0xCC002000u) {
        const uint32_t off = a & 0xFF;
        if (off == 0x0A) {
            // bits 0/1: interrupt enables; bits 2/3: write one to acknowledge.
            uint16_t ctrl = g_pe[0x0A / 2];
            ctrl = (uint16_t)((ctrl & 0x0C & ~(value & 0x0C)) | (value & 0x03) | (value & ~0x0Fu & 0xFFF0));
            g_pe[0x0A / 2] = ctrl;
            UpdatePe();
            return;
        }
        Write16Reg(g_pe, off, value, size);
        return;
    }
    if (a >= 0xCC002000u && a < 0xCC002100u) {
        dol_interrupts_mmio_write(&g_irq, ea, (uint8_t)size, value);
        RaiseIrq();
        return;
    }
    if (a >= 0xCC003000u && a < 0xCC003100u) {
        switch (a & 0xFF) {
        case 0x00:
        case 0x04:
            dol_interrupts_mmio_write(&g_irq, ea, (uint8_t)size, value);
            RaiseIrq();
            return;
        case 0x0C: g_pi_fifo_base = value; return;
        case 0x10: g_pi_fifo_end = value; return;
        case 0x14: g_pi_fifo_wptr = value; return;
        default: return;
        }
    }
    if (a >= 0xCC004000u && a < 0xCC005000u) {
        Write16Reg(g_mi, a & 0xFF, value, size);
        return;
    }
    if (a >= 0xCC005000u && a < 0xCC005200u) {
        const uint32_t off = a & 0x1FF;
        if (size == 4) {
            DspWrite16(off, (uint16_t)(value >> 16));
            DspWrite16(off + 2, (uint16_t)value);
        } else {
            DspWrite16(off, (uint16_t)value);
        }
        RaiseIrq();
        return;
    }
    if (a >= 0xCC006000u && a < 0xCC006040u) {
        static const bool s_log = [] {
            const char* v = std::getenv("SH_DVD_LOG");
            return v && v[0] >= '2';
        }();
        if (s_log && (a & 0x3Fu) == 0u && (value & 0x10u))  // DISR write acking TCINT
            Log("di ack %.4f lr %s", PerfSeconds(), SymbolName(g_ctx.lr));
        dol_di_mmio_write(&g_di, nullptr, ea & ~3u, 4, value);
        RaiseIrq();
        return;
    }
    if (a >= 0xCC006400u && a < 0xCC006500u) {
        SiWrite(a & 0xFF, value);
        RaiseIrq();
        return;
    }
    if (a >= 0xCC006800u && a < 0xCC006840u) {
        ExiWrite(a & 0x3F, value);
        RaiseIrq();
        return;
    }
    if (a >= 0xCC006C00u && a < 0xCC006C20u) {
        switch (a & 0x1F) {
        case 0x00: {
            AdvanceAiCounter(TimebaseNow());
            const uint32_t w1c = value & 0x8;
            g_ai_cr = (g_ai_cr & 0x8 & ~w1c) | (value & ~0x8u & 0x7F);
            if (value & 0x20) g_ai_scnt = 0;
            break;
        }
        case 0x04: g_ai_vr = value; break;
        case 0x08: break;
        case 0x0C: g_ai_it = value; break;
        }
        UpdateAi();
        RaiseIrq();
        return;
    }
    Log("unhandled MMIO write%u %08X = %08X", size * 8, ea, value);
}

uint64_t ppc_mmio_read64(uint32_t ea) {
    return (uint64_t)ppc_mmio_read(ea, 4) << 32 | ppc_mmio_read(ea + 4, 4);
}

void ppc_mmio_write64(uint32_t ea, uint64_t value) {
    if ((ea & 0xFFFFF000u) == 0xCC008000u) {
        GatherWrite(value >> 32, 4);
        GatherWrite((uint32_t)value, 4);
        return;
    }
    ppc_mmio_write(ea, (uint32_t)(value >> 32), 4);
    ppc_mmio_write(ea + 4, (uint32_t)value, 4);
}
