// DSP interface (0xCC005000): mailboxes, control/status, ARAM and its DMA, and the audio
// interface DMA that streams the mixed output to the host audio device.
//
// The DSP itself is high-level: it speaks the SDK task protocol (boot handshake, task init and
// per-frame resume mails) so the AX library runs normally.
#include "runtime.h"

extern "C" {
#include "gxruntime/platform.h"
bool aurora_window_focused();
}

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <vector>

namespace sh {
uint32_t AiDspSampleRate();

namespace {

std::vector<uint8_t> g_aram;
uint16_t g_regs[0x100];  // raw 16-bit registers by offset/2
uint16_t g_csr = 0;

// Mailboxes.
uint32_t g_cpu_to_dsp = 0;
bool g_cpu_to_dsp_full = false;
struct Mail {
    uint32_t value;
    bool interrupt;
};
std::deque<Mail> g_dsp_to_cpu;
bool g_dsp_mail_latched = false;
uint32_t g_dsp_mail = 0;

// Task protocol state.
enum class DspState { Reset, BootParams, Running } g_state = DspState::Reset;
uint32_t g_boot_words = 0;
uint32_t g_pending_cmd = 0;
bool g_expect_cl = false;

// Audio DMA.
uint32_t g_ai_start = 0, g_ai_blocks = 0;
uint32_t g_ai_cur_addr = 0, g_ai_cur_blocks = 0, g_ai_blocks_left = 0;
bool g_ai_playing = false;
uint64_t g_ai_next = UINT64_MAX;

constexpr uint16_t kCsrRes = 0x0001, kCsrHalt = 0x0004, kCsrAidInt = 0x0008, kCsrAidMsk = 0x0010,
                   kCsrArInt = 0x0020, kCsrArMsk = 0x0040, kCsrDspInt = 0x0080,
                   kCsrDspMsk = 0x0100, kCsrBootRom = 0x0800;

void PushMail(uint32_t value, bool interrupt) {
    g_dsp_to_cpu.push_back({value, interrupt});
    RaiseIrq();
}

void LatchNextMail() {
    if (g_dsp_mail_latched || g_dsp_to_cpu.empty())
        return;
    const Mail m = g_dsp_to_cpu.front();
    g_dsp_to_cpu.pop_front();
    g_dsp_mail = m.value;
    g_dsp_mail_latched = true;
    if (m.interrupt)
        g_csr |= kCsrDspInt;
}

void DspReset() {
    g_state = DspState::Reset;
    g_boot_words = 0;
    g_expect_cl = false;
    g_dsp_to_cpu.clear();
    g_dsp_mail_latched = false;
    // The boot ROM greets the CPU once it is out of reset.
    PushMail(0x8071FEEDu, false);
    LatchNextMail();
}

// ---------------------------------------------------------------- AX (high-level microcode)
// One AX frame is 5 ms of 32 kHz audio. Parameter blocks (PBs) live in main memory and are
// chained through their first word; sample data lives in ARAM.
constexpr int kAxFrame = 160;
int32_t g_mix_l[kAxFrame], g_mix_r[kAxFrame];
int32_t g_aux[2][3][kAxFrame];
uint32_t g_aux_stats[4];  // debug: frames with aux write addr, read addr, nonzero send, nonzero return  // aux A/B: L, R, S (sent to the game's CPU effects)

namespace pb {
constexpr uint32_t kNext = 0x00, kMixerCtrl = 0x0C, kState = 0x0E, kType = 0x10, kVolL = 0x12, kDeltaL = 0x14,
                   kVolR = 0x16, kDeltaR = 0x18, kAuxAL = 0x1A, kAuxAR = 0x1E, kAuxBL = 0x22, kAuxBR = 0x26, kUpdNum = 0x44, kUpdData = 0x4E, kVeVol = 0x64, kVeDelta = 0x66,
                   kLoopFlag = 0x6E, kFormat = 0x70, kLoopAddr = 0x72, kEndAddr = 0x76, kCurAddr = 0x7A,
                   kCoefs = 0x7E, kPredScale = 0xA0, kYn1 = 0xA2, kYn2 = 0xA4, kRatio = 0xA6, kFrac = 0xAA,
                   kLast = 0xAC, kLoopPredScale = 0xB4, kLoopYn1 = 0xB6, kLoopYn2 = 0xB8;
}

struct Voice {
    uint32_t base;
    uint16_t R16(uint32_t o) const { return Read16(base + o); }
    void W16(uint32_t o, uint16_t v) const { Write16(base + o, v); }
    uint32_t R32(uint32_t o) const { return (uint32_t)R16(o) << 16 | R16(o + 2); }
    void W32(uint32_t o, uint32_t v) const {
        W16(o, (uint16_t)(v >> 16));
        W16(o + 2, (uint16_t)v);
    }
};

inline int16_t Clamp16(int32_t v) { return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

uint8_t AramByte(uint32_t a) { return a < g_aram.size() ? g_aram[a] : 0; }

// Decodes the sample at the voice's current address and advances it; stops a voice that
// reached its end without looping.
struct Decoder {
    Voice v;
    uint16_t format = 0;
    uint32_t cur = 0, end = 0, loop = 0;
    bool looping = false, stream = false;
    int32_t yn1 = 0, yn2 = 0;
    uint16_t ps = 0;
    int16_t coef[16] = {};
    bool running = true;

    void Next(int16_t* out) {
        if (!running) {
            *out = 0;
            return;
        }
        int32_t s = 0;
        if (format == 0x00) {  // 4-bit ADPCM: nibble addresses, 8-byte frames led by a header byte
            if ((cur & 0xF) == 0) {
                ps = AramByte(cur >> 1);
                cur += 2;
            }
            const uint8_t b = AramByte(cur >> 1);
            int32_t n = (cur & 1) ? (b & 0xF) : (b >> 4);
            if (n >= 8)
                n -= 16;
            const int32_t scale = 1 << (ps & 0xF);
            const int idx = ((ps >> 4) & 7) * 2;
            s = Clamp16((((n * scale) << 11) + coef[idx] * yn1 + coef[idx + 1] * yn2 + 1024) >> 11);
            yn2 = yn1;
            yn1 = s;
        } else if (format == 0x0A) {  // PCM16: sample addresses
            s = (int16_t)(AramByte(cur * 2) << 8 | AramByte(cur * 2 + 1));
        } else if (format == 0x19) {  // PCM8
            s = (int8_t)AramByte(cur) * 256;
        }
        *out = (int16_t)s;
        if (cur >= end) {
            if (looping) {
                cur = loop;
                if (format == 0x00 && !stream) {
                    ps = v.R16(pb::kLoopPredScale);
                    yn1 = (int16_t)v.R16(pb::kLoopYn1);
                    yn2 = (int16_t)v.R16(pb::kLoopYn2);
                }
            } else {
                running = false;
            }
        } else {
            cur++;
        }
    }
};

void ApplyUpdates(const Voice& v, uint32_t ms, uint32_t* data) {
    const uint16_t n = v.R16(pb::kUpdNum + ms * 2);
    for (uint16_t i = 0; i < n && i < 64; i++, *data += 4) {
        const uint16_t idx = Read16(*data), val = Read16(*data + 2);
        if (idx < 0x60)
            v.W16(idx * 2u, val);
    }
}

uint32_t g_ax_frames = 0, g_ax_voices = 0, g_ax_pbs = 0;
uint32_t g_ax_formats = 0;

// Depop (the AX ucode's dpop): a voice cut while it still sounds (stopped, or restarted on new
// sample data, e.g. the menu cursor sound on every quick cursor move) would leave a step in the
// mix, heard as a crackle. Its last output fades linearly to zero over one AX frame instead.
struct VoiceTail {
    uint32_t frame = 0;    // depop frame the voice last sounded in
    uint32_t cur_end = 0;  // its sample address after that frame
    int32_t l = 0, r = 0;  // its last output sample
};
std::unordered_map<uint32_t, VoiceTail> g_tails;
uint32_t g_depop_frame = 0;
struct Fade {
    int32_t l, r, left;  // value fading to zero, samples still to go
};
std::vector<Fade> g_fades;
constexpr int32_t kFadeLen = kAxFrame;  // 5 ms
// Mixes fades into samples [from, kAxFrame) of this frame; a fade cut at the frame end goes on next frame.
void MixFades(int from, std::vector<Fade>& fades) {
    for (Fade& f : fades)
        for (int i = from; i < kAxFrame && f.left > 0; i++, f.left--) {
            g_mix_l[i] += f.l * f.left / kFadeLen;
            g_mix_r[i] += f.r * f.left / kFadeLen;
        }
}
void AddTail(int32_t l, int32_t r, int from = 0) {
    if (!(l | r))
        return;
    std::vector<Fade> one{{l, r, kFadeLen}};
    MixFades(from, one);
    if (one[0].left > 0)
        g_fades.push_back(one[0]);
}

void ProcessVoice(const Voice& v) {
    g_ax_pbs++;
    // Like the AX ucode: the frame is five 1 ms sub-blocks of 32 samples; each one applies its
    // updates first and then plays only if the voice is running. Updates can start a stopped
    // voice or stop and restart one inside the same frame.
    uint32_t upd = v.R32(pb::kUpdData);
    const bool any_upd = [&] {
        for (uint32_t ms = 0; ms < 5; ms++)
            if (v.R16(pb::kUpdNum + ms * 2) != 0)
                return true;
        return false;
    }();
    if (v.R16(pb::kState) != 1 && !any_upd)
        return;
    static const bool vlog = std::getenv("SH_AX_VLOG") != nullptr;
    if (vlog && g_ax_frames % 100 == 0)
        Log("AXV %08X fmt=%02X type=%u ctrl=%04X vol=%04X/%04X ve=%04X cur=%08X end=%08X loop=%08X lf=%u ratio=%08X",
            v.base, v.R16(pb::kFormat), v.R16(pb::kType), v.R16(pb::kMixerCtrl), v.R16(pb::kVolL), v.R16(pb::kVolR),
            v.R16(pb::kVeVol), v.R32(pb::kCurAddr), v.R32(pb::kEndAddr), v.R32(pb::kLoopAddr), v.R16(pb::kLoopFlag),
            v.R32(pb::kRatio));
    Decoder d{v};
    auto load = [&] {
        d.format = v.R16(pb::kFormat);
        d.cur = v.R32(pb::kCurAddr);
        d.end = v.R32(pb::kEndAddr);
        d.loop = v.R32(pb::kLoopAddr);
        d.looping = v.R16(pb::kLoopFlag) != 0;
        d.stream = v.R16(pb::kType) != 0;
        d.ps = v.R16(pb::kPredScale);
        d.yn1 = (int16_t)v.R16(pb::kYn1);
        d.yn2 = (int16_t)v.R16(pb::kYn2);
        d.running = true;
        for (int i = 0; i < 16; i++)
            d.coef[i] = (int16_t)v.R16(pb::kCoefs + i * 2);
    };
    static constexpr uint32_t kAuxVol[4] = {pb::kAuxAL, pb::kAuxAR, pb::kAuxBL, pb::kAuxBR};
    static constexpr uint16_t kAuxBit[4] = {0x10, 0x20, 0x200, 0x400};
    VoiceTail& tail = g_tails[v.base];
    const bool was_on = tail.frame + 1u == g_depop_frame;
    // Voice state held in locals while it plays (written back to the PB before each update).
    int32_t cat_vol = 256, ve = 0, ve_delta = 0, vol_l = 0, vol_r = 0, delta_l = 0, delta_r = 0;
    int32_t aux_vol[4] = {}, aux_delta[4] = {};
    uint32_t ratio = 0, frac = 0;
    uint16_t ctrl = 0;
    int16_t hist[4] = {};
    int32_t out_l = 0, out_r = 0;
    bool playing = false, played = false;
    auto read_params = [&] {
        ve = v.R16(pb::kVeVol);
        ve_delta = (int16_t)v.R16(pb::kVeDelta);
        ratio = v.R32(pb::kRatio);
        ctrl = v.R16(pb::kMixerCtrl);
        vol_l = v.R16(pb::kVolL);
        vol_r = v.R16(pb::kVolR);
        delta_l = (int16_t)v.R16(pb::kDeltaL);
        delta_r = (int16_t)v.R16(pb::kDeltaR);
        for (int k = 0; k < 4; k++) {
            aux_vol[k] = v.R16(kAuxVol[k]);
            aux_delta[k] = (int16_t)v.R16(kAuxVol[k] + 2);
        }
        // Volume category. The game streams ADX (music, character voices) through looping
        // PCM16 ring buffers in ARAM: music is stereo, one voice per hard-panned channel; voices
        // are mono and centred. Everything else (ADPCM banks, one-shot PCM16) is a sound effect.
        const uint16_t mix = ctrl & 3u;
        const bool ring = d.format == 0x0A && d.looping && d.loop < 0x20000u && ((d.end + 1u - d.loop) & 0xFFFu) == 0u;
        const int pct = !ring ? g_settings.sfx_volume
                        : (mix == 1u || mix == 2u) ? g_settings.music_volume
                                                   : g_settings.voice_volume;
        cat_vol = pct * 256 / 100;
    };
    auto write_back = [&] {
        v.W32(pb::kCurAddr, d.cur);
        v.W16(pb::kPredScale, d.ps);
        v.W16(pb::kYn1, (uint16_t)d.yn1);
        v.W16(pb::kYn2, (uint16_t)d.yn2);
        v.W16(pb::kFrac, (uint16_t)frac);
        for (int i = 0; i < 4; i++)
            v.W16(pb::kLast + i * 2, d.running ? (uint16_t)hist[i] : 0);
        v.W16(pb::kVeVol, (uint16_t)ve);
        v.W16(pb::kVolL, (uint16_t)vol_l);
        v.W16(pb::kVolR, (uint16_t)vol_r);
        for (int k = 0; k < 4; k++)
            v.W16(kAuxVol[k], (uint16_t)aux_vol[k]);
    };
    for (int ms = 0; ms < 5; ms++) {
        if (playing)
            write_back();
        ApplyUpdates(v, (uint32_t)ms, &upd);
        const int i0 = ms * 32;
        if (v.R16(pb::kState) != 1) {
            if (playing) {  // stopped here: fade what it was playing
                AddTail(out_l, out_r, i0);
                out_l = out_r = 0;
                playing = false;
            }
            continue;
        }
        if (!playing) {
            // (Re)started at this sub-block. History only for the voice that keeps playing the
            // same data from the last frame: a reused PB still held the previous sound's tail
            // (its last samples came out as the new sound's first, a 1-3 sample spike).
            load();
            const bool continues = ms == 0 && was_on && d.cur == tail.cur_end;
            if (ms == 0 && was_on && !continues)
                AddTail(tail.l, tail.r);  // restarted on new data while it still sounded
            frac = v.R16(pb::kFrac);
            for (int i = 0; i < 4; i++)
                hist[i] = continues ? (int16_t)v.R16(pb::kLast + i * 2) : 0;
            g_ax_formats |= 1u << (d.format & 31);
            playing = played = true;
        } else {
            load();  // the update may have moved addresses or the ADPCM state
        }
        read_params();
        for (int i = i0; i < i0 + 32; i++) {
            frac += ratio;
            while (frac >= 0x10000u) {
                frac -= 0x10000u;
                hist[0] = hist[1];
                hist[1] = hist[2];
                hist[2] = hist[3];
                d.Next(&hist[3]);
            }
            int32_t s = hist[2] + (((int32_t)hist[3] - hist[2]) * (int32_t)(frac >> 1) >> 15);
            s = s * ve >> 15;
            s = s * cat_vol >> 8;
            ve = std::clamp(ve + ve_delta, 0, 0x7FFF);
            out_l = ctrl & 0x1 ? s * vol_l >> 15 : 0;
            out_r = ctrl & 0x2 ? s * vol_r >> 15 : 0;
            g_mix_l[i] += out_l;
            g_mix_r[i] += out_r;
            if (ctrl & 0x8) {
                vol_l = std::clamp(vol_l + delta_l, 0, 0x7FFF);
                vol_r = std::clamp(vol_r + delta_r, 0, 0x7FFF);
            }
            for (int k = 0; k < 4; k++) {
                if (!(ctrl & kAuxBit[k]))
                    continue;
                g_aux[k >> 1][k & 1][i] += s * aux_vol[k] >> 15;
                if (ctrl & (k < 2 ? 0x40 : 0x800))
                    aux_vol[k] = std::clamp(aux_vol[k] + aux_delta[k], 0, 0x7FFF);
            }
            if (!d.running) {
                AddTail(out_l, out_r, i + 1);  // ended on its own: its last sample need not be at rest
                out_l = out_r = 0;
                break;
            }
        }
        if (!d.running) {  // a later update in this frame may start it again
            write_back();
            v.W16(pb::kState, 0);
            playing = false;
        }
    }
    if (playing)
        write_back();
    if (played)
        g_ax_voices++;
    if (played || !was_on) {
        tail.frame = playing ? g_depop_frame : 0u;  // stopped or ended: its fade is already queued
        tail.cur_end = d.cur;
        tail.l = out_l;
        tail.r = out_r;
    }
}

void ProcessPbList(uint32_t addr) {
    ++g_depop_frame;
    {  // fades still going from earlier frames
        std::vector<Fade> carry;
        carry.swap(g_fades);
        MixFades(0, carry);
        for (const Fade& f : carry)
            if (f.left > 0)
                g_fades.push_back(f);
    }
    for (int guard = 0; addr && guard < 256; guard++) {
        if (!GuestPtr(addr, 0xC0))
            break;
        const Voice v{addr};
        ProcessVoice(v);
        addr = v.R32(pb::kNext);
    }
    // Voices that sounded last frame and were stopped since: fade their last sample out.
    for (auto it = g_tails.begin(); it != g_tails.end();) {
        if (it->second.frame == g_depop_frame) {
            ++it;
            continue;
        }
        if (it->second.frame + 1u == g_depop_frame)
            AddTail(it->second.l, it->second.r);
        it = g_tails.erase(it);
    }
}

// Limiter: with every volume at 100 % many simultaneous sounds (formation spam, team select)
// overflow 16 bits and the hard clip crackles. The frame's gain ramps smoothly down to fit the
// peak and recovers over ~100 ms; below the threshold nothing changes (gain stays 1).
void LimitFrame() {
    static float s_gain = 1.f;
    int32_t peak = 0;
    for (int i = 0; i < kAxFrame; i++)
        peak = std::max({peak, std::abs(g_mix_l[i]), std::abs(g_mix_r[i])});
    constexpr float kCeil = 31000.f;
    const float want = peak > kCeil ? kCeil / (float)peak : 1.f;
    const float next = want < s_gain ? want : s_gain + (std::min(want, 1.f) - s_gain) * 0.05f;
    if (s_gain >= 0.9999f && next >= 0.9999f) {
        s_gain = 1.f;
        return;
    }
    for (int i = 0; i < kAxFrame; i++) {
        // attack: reach the new gain within the first 32 samples (the peak may be early)
        const float t = want < s_gain ? std::min(1.f, (float)(i + 1) / 32.f) : (float)(i + 1) / kAxFrame;
        const float g = s_gain + (next - s_gain) * t;
        g_mix_l[i] = (int32_t)((float)g_mix_l[i] * g);
        g_mix_r[i] = (int32_t)((float)g_mix_r[i] * g);
    }
    s_gain = next;
}

void OutputFrame(uint32_t lr_addr) {
    uint8_t* out = GuestPtr(lr_addr, kAxFrame * 4);
    if (!out)
        return;
    LimitFrame();
    for (int i = 0; i < kAxFrame; i++) {
        const uint16_t l = (uint16_t)Clamp16(g_mix_l[i]), r = (uint16_t)Clamp16(g_mix_r[i]);
        out[i * 4 + 0] = (uint8_t)(r >> 8);
        out[i * 4 + 1] = (uint8_t)r;
        out[i * 4 + 2] = (uint8_t)(l >> 8);
        out[i * 4 + 3] = (uint8_t)l;
    }
}

void RunAxCommandList(uint32_t cl) {
    std::memset(g_mix_l, 0, sizeof(g_mix_l));
    std::memset(g_mix_r, 0, sizeof(g_mix_r));
    std::memset(g_aux, 0, sizeof(g_aux));
    uint32_t pb_addr = 0;
    auto word = [&]() -> uint32_t {
        const uint16_t w = Read16(cl);
        cl += 2;
        return w;
    };
    auto addr32 = [&]() -> uint32_t {
        const uint32_t hi = word();
        return hi << 16 | word();
    };
    for (int guard = 0; guard < 512; guard++) {
        const uint32_t cmd = word();
        static const bool s_log = std::getenv("SH_AX_LOG") != nullptr;
        static uint32_t s_seen = 0;
        if (s_log && cmd < 32 && !(s_seen & (1u << cmd))) {
            s_seen |= 1u << cmd;
            Log("AX: command %02X first seen, next words %04X %04X %04X %04X", cmd, Read16(cl), Read16(cl + 2),
                Read16(cl + 4), Read16(cl + 6));
        }
        switch (cmd) {
        case 0x00: addr32(); break;                // setup
        case 0x02: pb_addr = addr32(); break;      // first PB
        case 0x03: ProcessPbList(pb_addr); break;  // process voices
        case 0x04:
        case 0x05: {  // aux A/B: upload this frame's bus, mix back the CPU-processed one
            const uint32_t write_addr = addr32(), read_addr = addr32();
            int32_t(&bus)[3][kAxFrame] = g_aux[cmd - 0x04];
            g_aux_stats[0] += write_addr != 0;
            g_aux_stats[1] += read_addr != 0;
            for (int i = 0; i < kAxFrame; i++)
                if (bus[0][i] | bus[1][i]) {
                    g_aux_stats[2]++;
                    break;
                }
            if (write_addr) {
                if (uint8_t* w = GuestPtr(write_addr, 3 * kAxFrame * 4))
                    for (int c = 0; c < 3; c++)
                        for (int i = 0; i < kAxFrame; i++) {
                            const uint32_t x = (uint32_t)bus[c][i];
                            uint8_t* o = w + (c * kAxFrame + i) * 4;
                            o[0] = (uint8_t)(x >> 24); o[1] = (uint8_t)(x >> 16);
                            o[2] = (uint8_t)(x >> 8); o[3] = (uint8_t)x;
                        }
            }
            if (read_addr) {
                if (const uint8_t* r = GuestPtr(read_addr, 3 * kAxFrame * 4))
                    for (int i = 0; i < kAxFrame; i++) {
                        auto rd = [&](int c) {
                            const uint8_t* q = r + (c * kAxFrame + i) * 4;
                            return (int32_t)((uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3]);
                        };
                        if (i == 0 && (rd(0) | rd(1)))
                            g_aux_stats[3]++;
                        g_mix_l[i] += rd(0);
                        g_mix_r[i] += rd(1);
                    }
            }
            break;
        }
        case 0x10:  // aux B L/R variant (not used by this game's mixer)
            addr32();
            addr32();
            break;
        case 0x07:
        case 0x11: addr32(); break;  // main L/R buffer setup
        case 0x12:
            word();
            word();
            addr32();
            break;
        case 0x13:
            for (int i = 0; i < 6; i++)
                addr32();
            break;
        case 0x0E: {  // output: surround buffer, then interleaved R/L samples for the AI
            addr32();
            OutputFrame(addr32());
            break;
        }
        case 0x0F: return;
        default: {
            static bool warned = false;
            if (!warned) {
                warned = true;
                Log("AX: unknown command %04X", cmd);
            }
            return;
        }
        }
    }
}

void ProcessAxFrame(uint32_t cl_address) {
    RunAxCommandList(cl_address);
    static const bool log = std::getenv("SH_AX_LOG") != nullptr;
    ++g_ax_frames;
    if (log && g_ax_frames % 200 == 0) {
        Log("AX: %u frames, last second %u voice-frames over %u PBs, formats %08X", g_ax_frames, g_ax_voices,
            g_ax_pbs, g_ax_formats);
        Log("AX: aux write=%u read=%u send=%u return=%u", g_aux_stats[0], g_aux_stats[1], g_aux_stats[2],
            g_aux_stats[3]);
        g_ax_voices = g_ax_pbs = g_ax_formats = 0;
        std::memset(g_aux_stats, 0, sizeof(g_aux_stats));
    }
    PushMail(0xDCD10001u, true);  // resume: frame done
}

void ReceiveMail(uint32_t mail) {
    switch (g_state) {
    case DspState::Reset:
        if (mail == 0x80F3A001u) {
            g_state = DspState::BootParams;
            g_boot_words = 1;
        }
        return;
    case DspState::BootParams:
        g_boot_words++;
        if (g_boot_words == 10) {  // ... 0x80F3D001, init vector
            g_state = DspState::Running;
            PushMail(0xDCD10000u, true);  // task init
        }
        return;
    case DspState::Running:
        if (g_expect_cl) {
            g_expect_cl = false;
            if ((g_pending_cmd & 0xFFFF0000u) == 0xBABE0000u)
                ProcessAxFrame(mail);
            return;
        }
        if ((mail & 0xFFFF0000u) == 0xBABE0000u) {
            g_pending_cmd = mail;
            g_expect_cl = true;
            return;
        }
        if ((mail & 0xFFFF0000u) == 0xCDD10000u) {
            // Task control from the CPU (yield/stop/resume): acknowledge as finished work.
            if (mail == 0xCDD10003u)
                PushMail(0xDCD10003u, true);
            return;
        }
        return;
    }
}

void AramDma() {
    const uint32_t mm = ((uint32_t)g_regs[0x20 / 2] << 16 | g_regs[0x22 / 2]) & 0x03FFFFE0u;
    const uint32_t ar = ((uint32_t)g_regs[0x24 / 2] << 16 | g_regs[0x26 / 2]) & 0x03FFFFE0u;
    const uint32_t cnt = (uint32_t)g_regs[0x28 / 2] << 16 | g_regs[0x2A / 2];
    const bool to_mram = cnt & 0x80000000u;
    const uint32_t len = cnt & 0x03FFFFE0u;
    uint8_t* ram = GuestPtr(mm, len);
    if (ram) {
        // No expansion ARAM for the game (its size probe sees none): above 16 MB writes are
        // dropped and reads see the host-only area (zero until the runtime fills it), zero past it.
        const uint32_t lim = to_mram ? static_cast<uint32_t>(g_aram.size()) : kAramHostBase;
        const uint32_t n = ar < lim ? std::min(len, lim - ar) : 0u;
        if (to_mram) {
            if (n != 0)
                std::memcpy(ram, g_aram.data() + ar, n);
            std::memset(ram + n, 0, len - n);
        } else if (n != 0) {
            std::memcpy(g_aram.data() + ar, ram, n);
        }
    }
    g_regs[0x28 / 2] = 0;
    g_regs[0x2A / 2] = 0;
    g_csr |= kCsrArInt;
    RaiseIrq();
}

uint64_t BlockTicks(uint32_t blocks) {
    const uint32_t rate = AiDspSampleRate();
    const uint64_t frames = (uint64_t)blocks * 32 / 4;
    return frames * kTimebaseHz / rate;
}

void AiStartBlock(uint64_t now) {
    g_ai_cur_addr = g_ai_start;
    g_ai_cur_blocks = g_ai_blocks;
    g_ai_blocks_left = g_ai_blocks;
    g_ai_next = now + BlockTicks(g_ai_cur_blocks ? g_ai_cur_blocks : 1);
    // The latched buffer goes to the host now; the CPU may program the next one.
    if (dol_platform_available() && g_ai_cur_blocks) {
        const uint32_t bytes = g_ai_cur_blocks * 32;
        if (const uint8_t* p = GuestPtr(g_ai_cur_addr, bytes)) {
            static std::vector<int16_t> pcm;
            pcm.resize(bytes / 2);
            static const bool env_mute = std::getenv("SH_MUTE") != nullptr;  // automated test runs
            const bool unfocused_mute = g_settings.mute_unfocused && !aurora_window_focused();
            const int32_t target_vol = (env_mute || unfocused_mute) ? 0 : g_settings.volume * 256 / 100;  // 8.8 fixed point
            static int32_t s_prev_vol = -1;
            if (s_prev_vol < 0)
                s_prev_vol = target_vol;
            const uint32_t frames = bytes / 4;
            for (uint32_t f = 0; f < frames; ++f) {
                const int32_t vol = (s_prev_vol == target_vol || frames == 0)
                                        ? target_vol
                                        : s_prev_vol + (target_vol - s_prev_vol) * int32_t(f + 1) / int32_t(frames);
                const uint32_t i = f * 4;
                const int16_t r = (int16_t)(p[i] << 8 | p[i + 1]);
                const int16_t l = (int16_t)(p[i + 2] << 8 | p[i + 3]);
                pcm[f * 2] = (int16_t)(l * vol >> 8);
                pcm[f * 2 + 1] = (int16_t)(r * vol >> 8);
            }
            s_prev_vol = target_vol;
            dol_platform_audio_set_sample_rate(AiDspSampleRate());
            dol_platform_audio_push(pcm.data(), bytes / 4);
        }
    }
    g_csr |= kCsrAidInt;
    RaiseIrq();
}

}  // namespace

// 16 MB of ARAM plus 2 MB the game never allocates (it sizes ARAM itself): the runtime keeps data
// it builds for the game's DMA loaders there (retargeted animations).
uint8_t* AramPtr(uint32_t addr, uint32_t len) {
    return addr <= g_aram.size() && len <= g_aram.size() - addr ? g_aram.data() + addr : nullptr;
}

void DspInit() {
    g_aram.assign(kAramHostBase + kAramHostSize, 0);
    std::memset(g_regs, 0, sizeof(g_regs));
    g_csr = 0;
    g_state = DspState::Reset;
    g_dsp_to_cpu.clear();
    g_dsp_mail_latched = false;
    g_cpu_to_dsp_full = false;
}

bool DspInterruptPending() {
    return ((g_csr & kCsrAidInt) && (g_csr & kCsrAidMsk)) ||
           ((g_csr & kCsrArInt) && (g_csr & kCsrArMsk)) ||
           ((g_csr & kCsrDspInt) && (g_csr & kCsrDspMsk));
}

uint16_t DspRead16(uint32_t off) {
    switch (off) {
    case 0x00: return (uint16_t)((g_cpu_to_dsp >> 16) | (g_cpu_to_dsp_full ? 0x8000 : 0)) | 0;
    case 0x02: return (uint16_t)g_cpu_to_dsp;
    case 0x04:
        LatchNextMail();
        return g_dsp_mail_latched ? (uint16_t)((g_dsp_mail >> 16) | 0x8000) : 0;
    case 0x06: {
        LatchNextMail();
        const uint16_t lo = (uint16_t)g_dsp_mail;
        g_dsp_mail_latched = false;
        LatchNextMail();
        return lo;
    }
    case 0x0A: return g_csr;
    case 0x16: return (uint16_t)(g_regs[0x16 / 2] | 1);  // ARAM initialised
    case 0x3A: return (uint16_t)g_ai_blocks_left;
    default: return g_regs[(off / 2) & 0xFF];
    }
}

void DspWrite16(uint32_t off, uint16_t v) {
    switch (off) {
    case 0x00:
        g_cpu_to_dsp = (g_cpu_to_dsp & 0xFFFF) | ((uint32_t)(v & 0x7FFF) << 16);
        g_cpu_to_dsp_full = true;
        return;
    case 0x02:
        g_cpu_to_dsp = (g_cpu_to_dsp & 0xFFFF0000u) | v;
        g_cpu_to_dsp_full = false;  // consumed immediately
        ReceiveMail(g_cpu_to_dsp | 0x80000000u);
        return;
    case 0x0A: {
        const uint16_t w1c = v & (kCsrAidInt | kCsrArInt | kCsrDspInt);
        g_csr &= ~w1c;
        g_csr = (g_csr & (kCsrAidInt | kCsrArInt | kCsrDspInt)) |
                (v & ~(kCsrAidInt | kCsrArInt | kCsrDspInt | kCsrRes));
        if (v & kCsrRes)
            DspReset();
        else if (!(v & kCsrHalt) && g_state == DspState::Reset && g_dsp_to_cpu.empty() &&
                 !g_dsp_mail_latched)
            DspReset();
        return;
    }
    case 0x2A:
        g_regs[off / 2] = v;
        AramDma();
        return;
    case 0x36: {
        g_regs[off / 2] = v;
        g_ai_start = ((uint32_t)g_regs[0x30 / 2] << 16 | g_regs[0x32 / 2]) & 0x03FFFFE0u;
        g_ai_blocks = v & 0x7FFF;
        const bool enable = v & 0x8000;
        if (enable && !g_ai_playing) {
            g_ai_playing = true;
            AiStartBlock(TimebaseNow());
        } else if (!enable) {
            g_ai_playing = false;
            g_ai_next = UINT64_MAX;
        }
        return;
    }
    default:
        g_regs[(off / 2) & 0xFF] = v;
        return;
    }
}

void DspUpdate(uint64_t now) {
    LatchNextMail();
    if (g_ai_playing && now >= g_ai_next) {
        // Only once the CPU has taken the previous block's AI interrupt (__AXOutNewFrame ->
        // AIInitDMA programs the other buffer there): latching before replays the same 5 ms block.
        if ((g_ctx.msr & 0x8000u) == 0 || ((g_csr & kCsrAidInt) && (g_csr & kCsrAidMsk)))
            return;
        // Re-latch the (possibly re-programmed) source registers for the next block.
        g_ai_start = ((uint32_t)g_regs[0x30 / 2] << 16 | g_regs[0x32 / 2]) & 0x03FFFFE0u;
        g_ai_blocks = g_regs[0x36 / 2] & 0x7FFF;
        // Don't fall behind by more than a few blocks after a stall.
        const uint64_t period = BlockTicks(g_ai_blocks ? g_ai_blocks : 1);
        if (now - g_ai_next > period * 4)
            g_ai_next = now;
        AiStartBlock(g_ai_next);
    }
}

uint64_t DspNextDeadline() { return g_ai_next; }

}  // namespace sh
