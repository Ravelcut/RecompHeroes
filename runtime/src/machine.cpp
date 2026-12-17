// CPU-side machine state: timebase, decrementer, SPRs, MSR, exception delivery, indirect calls.
#include <thread>
#include "runtime.h"

#include "ppc_symbols.h"
namespace gxruntime::gxcore { extern std::uint64_t g_total_draws, g_total_vertices; extern bool g_hud_widescreen; extern float g_hud_area; extern bool g_stage_active; extern bool g_hud_force_4x3; extern bool g_split_screen; }

#include "platform.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

volatile int32_t g_ppc_irq_pending = 0;
uint32_t g_rel_sec[64][32];

namespace sh {

PPCContext g_ctx;

namespace {
uint64_t g_qpc_freq = 1, g_qpc_start = 0;
int64_t g_tb_offset = 0;
bool g_dec_armed = false;
uint64_t g_dec_deadline = 0;
uint32_t g_spr[1024];

std::vector<PPCFunc*> g_func_table;
uint32_t g_func_base = 0;
std::unordered_map<uint32_t, PPCFunc*> g_func_extra;

struct ActiveRel {
    uint32_t header;
    uint32_t text_base;
    const PPCRelModule* module;
    uint32_t count;
    bool stale = false;  // unlinked, but its code still sits in guest memory
};
std::vector<ActiveRel> g_active_rels;

// Native replacements of REL functions reached only through indirect calls (vtables), by their
// recompiled address (0x9000xxxx): no recompiler [wrap] needed. Set at init, before the game runs.
struct RelOverride {
    uint32_t vaddr;
    PPCFunc* func;
};
RelOverride g_rel_overrides[4];
int g_rel_override_count = 0;

PPCFunc* LookupRel(uint32_t address) {
    // Linked modules first; unlinked ones stay callable until overwritten (as on hardware,
    // where late callbacks into an unlinked module still run its code).
    for (int pass = 0; pass < 2; pass++)
    for (const ActiveRel& r : g_active_rels) {
        if (r.stale != (pass == 1))
            continue;
        if (address < r.text_base || address >= r.text_base + r.module->text_size)
            continue;
        const uint32_t v = r.module->text_vaddr + (address - r.text_base);
        const PPCFuncMapping* lo = r.module->funcs;
        const PPCFuncMapping* hi = lo + r.count;
        while (lo < hi) {
            const PPCFuncMapping* mid = lo + (hi - lo) / 2;
            if (mid->address < v)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo == r.module->funcs + r.count || lo->address != v)
            return nullptr;
        for (int i = 0; i < g_rel_override_count; i++)
            if (g_rel_overrides[i].vaddr == v)
                return g_rel_overrides[i].func;
        return lo->func;
    }
    return nullptr;
}

void TimerThread(void*) {
    plat::TimerResolution1ms();
    for (;;) {
        plat::SleepMs(1);
        g_ppc_irq_pending = 1;
    }
}
}  // namespace

uint64_t HostTicksToTimebase(uint64_t host_ticks) {
    const uint64_t f = g_qpc_freq;
    return (host_ticks / f) * kTimebaseHz + ((host_ticks % f) * kTimebaseHz) / f;
}

uint64_t TimebaseNow() {
    return HostTicksToTimebase(plat::Ticks() - g_qpc_start) + g_tb_offset;
}

void RaiseIrq() { g_ppc_irq_pending = 1; }

// Wakes the guest idle wait early (another host thread made an interrupt pending, e.g. the render
// thread finishing a GX fence) instead of letting it sleep until its timer.
void WakeIdle() {
    RaiseIrq();
    plat::IdleWake();
}

void MachineInit() {
    g_qpc_freq = plat::TickFreq();
    g_qpc_start = plat::Ticks();
    std::memset(&g_ctx, 0, sizeof(g_ctx));
    std::memset(g_spr, 0, sizeof(g_spr));
    g_spr[287] = 0x00083214u;  // PVR: Gekko
    g_ctx.msr = 0x00002032u;   // FP, IR, DR
    plat::StartThread("timer", TimerThread, nullptr);
}

void SetRelOverride(uint32_t vaddr, PPCFunc* func) {
    if (g_rel_override_count < 4)
        g_rel_overrides[g_rel_override_count++] = {vaddr, func};
}

void FuncTableInit() {
    uint32_t lo = 0xFFFFFFFFu, hi = 0;
    for (const PPCFuncMapping* m = g_ppc_func_mappings; m->func; m++) {
        lo = m->address < lo ? m->address : lo;
        hi = m->address > hi ? m->address : hi;
    }
    g_func_base = lo;
    g_func_table.assign((hi - lo) / 4 + 1, nullptr);
    for (const PPCFuncMapping* m = g_ppc_func_mappings; m->func; m++)
        g_func_table[(m->address - lo) / 4] = m->func;
}

void RegisterNativeFunc(uint32_t address, PPCFunc* func) { g_func_extra[address] = func; }

PPCFunc* LookupFunc(uint32_t address) {
    const uint32_t idx = (address - g_func_base) / 4;
    if (!(address & 3) && address >= g_func_base && idx < g_func_table.size() && g_func_table[idx])
        return g_func_table[idx];
    if (PPCFunc* f = LookupRel(address))
        return f;
    auto it = g_func_extra.find(address);
    return it == g_func_extra.end() ? nullptr : it->second;
}

const char* SymbolName(uint32_t address) {
    static thread_local char buf[64];
    const PPCSymbolName* best = nullptr;
    for (const PPCSymbolName* s = g_ppc_symbol_names; s->name; s++) {
        if (address >= s->address && address < s->end) {
            best = s;
            break;
        }
    }
    if (!best) {
        std::snprintf(buf, sizeof(buf), "%08X", address);
        return buf;
    }
    std::snprintf(buf, sizeof(buf), "%s+0x%X", best->name, address - best->address);
    return buf;
}

void RelLinked(uint32_t header, uint32_t bss) {
    const uint32_t id = Read32(header);
    const uint32_t nsec = Read32(header + 0x0C);
    uint32_t secinfo = Read32(header + 0x10);
    if (secinfo < 0x80000000u)
        secinfo += header;
    if (id >= 64 || nsec > 32) {
        Log("OSLink: bad module %08X (id %u)", header, id);
        return;
    }
    uint32_t sizes[32] = {};
    for (uint32_t i = 0; i < nsec; i++) {
        uint32_t off = Read32(secinfo + i * 8) & ~1u;
        const uint32_t size = Read32(secinfo + i * 8 + 4);
        sizes[i] = size;
        if (off)
            g_rel_sec[id][i] = off >= 0x80000000u ? off : header + off;
        else if (size)
            g_rel_sec[id][i] = bss;
        else
            g_rel_sec[id][i] = 0;
    }
    for (const PPCRelModule* m = g_ppc_rel_modules; m->funcs; m++) {
        if (m->id != id || m->text_section >= nsec || sizes[m->text_section] != m->text_size)
            continue;
        uint32_t count = 0;
        while (m->funcs[count].func)
            count++;
        std::erase_if(g_active_rels, [&](const ActiveRel& r) { return r.header == header || r.module->id == id; });
        const uint32_t text = g_rel_sec[id][m->text_section];
        std::erase_if(g_active_rels, [&](const ActiveRel& r) {
            return r.header == header ||
                   (r.stale && r.text_base < text + m->text_size && text < r.text_base + r.module->text_size);
        });
        g_active_rels.push_back({header, text, m, count});
        Log("OSLink: %s (id %u) code at %08X, bss %08X", m->name, id, g_rel_sec[id][m->text_section], bss);
        PerfRel("link", m->name);
        ApplyHudMode();
        ApplyRingLod();
        ApplyFrameRate();
        return;
    }
    Fatal("OSLink: module id %u (code size %X) was not recompiled", id, sizes[2]);
}

void RelUnlinked(uint32_t header) {
    for (ActiveRel& r : g_active_rels)
        if (r.header == header && !r.stale) {
            r.stale = true;
            Log("OSUnlink: %s", r.module->name);
            PerfRel("unlink", r.module->name);
        }
    ApplyHudMode();
    ApplyFrameRate();
}

// A level is running while one of the stageNND modules is linked; menus, team select, videos and
// the title only use the DOL, advertiseD and movieD.
bool StageLoaded() {
    for (const ActiveRel& r : g_active_rels)
        if (!r.stale && std::strncmp(r.module->name, "stage", 5) == 0)
            return true;
    return false;
}

bool RelLoaded(const char* name) {
    for (const ActiveRel& r : g_active_rels)
        if (!r.stale && std::strcmp(r.module->name, name) == 0)
            return true;
    return false;
}

bool MovieLoaded() {
    for (const ActiveRel& r : g_active_rels)
        if (!r.stale && std::strncmp(r.module->name, "movie", 5) == 0)
            return true;
    return false;
}

// HUD at the window edges (16:9) only inside levels: menus draw their layouts with the same
// flat-plane HUD technique and would be pulled apart.
void ApplyHudMode() {
    gxruntime::gxcore::g_stage_active = StageLoaded();
    // Goal sequence and results screen (ACTION 0x8029C310 mode 12, MODESWITCH mode 2 = Action):
    // the whole layout stays 4:3, centred, so its panels never split towards the window edges.
    const uint32_t ms = Read32(0x8042C180u);
    const uint32_t action = Read32(0x8029C31Cu);
    const bool results = ms != 0u && Read32(ms + 0x38u) == 2u && action >= 12u && action <= 0x11u;
    // Split screen (2P: MODESWITCH +0x1E set): g_hud_force_4x3 keeps the centered HUD layout
    // while g_hud_widescreen lets gxcore anchor the outer top corners (1P ring counter left,
    // 2P formation/team icons right) to the HUD edges when HUD mode is 16:10 or 16:9.
    const bool split = ms >= 0x80000000u && ms < 0x817FFFE0u && ppc_ld8(g_base, ms + 0x1Eu) != 0u;
    gxruntime::gxcore::g_hud_widescreen =
        g_settings.hud_layout != 0 && gxruntime::gxcore::g_stage_active && !results;
    gxruntime::gxcore::g_hud_area = g_settings.hud_layout == 1 ? 1.6f : 0.f;  // 16:10 area, or the window
    gxruntime::gxcore::g_hud_force_4x3 = results || (split && gxruntime::gxcore::g_stage_active);
    gxruntime::gxcore::g_split_screen = split && gxruntime::gxcore::g_stage_active;
}

// Rings (TObjRing::Disp and the set-ring groups' Disp, in every stage REL) draw OBJ_RINGL.DFF, a
// low-poly ring, instead of OBJ_RING.DFF when Distance2P2P(ring, eye) > ringLargeRange, a float
// constant (22500.0 = 150 units squared) in the REL's .rodata that only those two Disp functions
// read. Nitpick nitpick_ring_lod: the constant becomes FLT_MAX so the full model is always picked;
// off writes the game's value back. The recompiled code loads it from guest memory every frame.
void ApplyRingLod() {
    constexpr uint32_t kGameRange = 0x46AFC800u;  // 22500.0f
    constexpr uint32_t kNoLod = 0x7F7FFFFFu;      // FLT_MAX: no finite distance is larger
    for (const ActiveRel& r : g_active_rels) {
        if (r.stale || std::strncmp(r.module->name, "stage", 5) != 0)
            continue;
        const char* n = r.module->name;
        uint32_t off = 0x1E0u;  // ringLargeRange in .rodata (section 5)
        if (std::strcmp(n, "stage13D") == 0)
            off = 0x1F0u;
        else if (std::strcmp(n, "stage40D") == 0)
            off = 0x1DCu;
        else if (std::strcmp(n, "stage00D") == 0)
            continue;  // unusable test level (linked against an older DOL)
        const uint32_t rodata = g_rel_sec[r.module->id][5];
        if (rodata == 0)
            continue;
        const uint32_t cur = Read32(rodata + off);
        if (cur != kGameRange && cur != kNoLod) {
            Log("ring LOD: %s .rodata+%X = %08X, not the expected range; left alone", n, off, cur);
            continue;
        }
        const uint32_t want = g_settings.nitpick_ring_lod ? kNoLod : kGameRange;
        if (cur != want) {
            Write32(rodata + off, want);
            Log("ring LOD: %s %s (%08X)", n, g_settings.nitpick_ring_lod ? "full model always" : "game distance", rodata + off);
        }
    }
}

void CallGuest(PPCContext& ctx, uint32_t address) { ppc_call_indirect(ctx, g_base, address); }

uint32_t g_exc_count[16];

void DeliverException(PPCContext& ctx, uint32_t exc, uint32_t resume_pc) {
    g_exc_count[exc & 15]++;
    const uint32_t gc = Read32(0x800000C0u) | 0x80000000u;
    for (int i = 0; i < 32; i++)
        Write32(gc + 4 * i, ctx.r[i]);
    Write32(gc + 0x80, ctx.get_cr());
    Write32(gc + 0x84, ctx.lr);
    Write32(gc + 0x88, ctx.ctr);
    Write32(gc + 0x8C, ctx.get_xer());
    Write32(gc + 0x198, resume_pc);
    Write32(gc + 0x19C, ctx.msr);
    for (int i = 0; i < 8; i++)
        Write32(gc + 0x1A4 + 4 * i, ctx.gqr[i]);
    Write16(gc + 0x1A2, Read16(gc + 0x1A2) | 2);

    const PPCContext saved = ctx;
    DeliveryFrame frame;
    frame.guest_context = gc;
    BindContextToCurrentFiber(gc);
    PushDelivery(&frame);

    ctx.srr0 = resume_pc;
    ctx.srr1 = ctx.msr;
    ctx.msr &= ~0x8000u;
    ctx.r[3] = exc;
    ctx.r[4] = gc;
    const uint32_t handler = Read32(0x80003000u + exc * 4);
    if (setjmp(frame.jb) == 0) {
        if (handler)
            CallGuest(ctx, handler);
        else
            Log("exception %u with no handler", exc);
    }
    PopDelivery(&frame);

    // Return from interrupt: registers come back from the guest context (the OS may have edited
    // them); FPRs/paired singles from the host snapshot.
    ctx = saved;
    for (int i = 0; i < 32; i++)
        ctx.r[i] = Read32(gc + 4 * i);
    const uint32_t cr = Read32(gc + 0x80);
    for (int i = 0; i < 8; i++)
        ctx.set_crf(i, cr);
    ctx.lr = Read32(gc + 0x84);
    ctx.ctr = Read32(gc + 0x88);
    ctx.set_xer(Read32(gc + 0x8C));
    for (int i = 0; i < 8; i++)
        ctx.gqr[i] = Read32(gc + 0x1A4 + 4 * i);
    ctx.msr = Read32(gc + 0x19C);
    Write16(gc + 0x1A2, Read16(gc + 0x1A2) & ~2);
    const uint32_t srr0 = Read32(gc + 0x198);
    if (srr0 != resume_pc)
        Log("interrupt return to %08X instead of %08X (ignored)", srr0, resume_pc);
}

}  // namespace sh

using namespace sh;

namespace sh { extern uint32_t g_exc_count[16]; std::string DebugIrqState(); }
extern uint32_t g_present_count;
struct AuroraStatsView { uint32_t queued, created, draws; };
extern "C" const AuroraStatsView* aurora_get_stats();
static uint64_t g_idle_tb = 0;
static std::atomic<uint64_t> g_idle_total_tb{0};  // never reset: perf.log idle share of a long frame
double sh::GuestIdleSeconds() { return (double)g_idle_total_tb.load(std::memory_order_relaxed) / (double)kTimebaseHz; }
void ppc_interrupt_check(PPCContext& ctx, uint8_t*, uint32_t resume_pc) {
    g_ppc_irq_pending = 0;
    PollPeAsync();
    const uint64_t now = TimebaseNow();
    {
        static uint64_t next_sample = 0;
        static bool trace = std::getenv("SH_TRACE_PC") != nullptr;
        if (trace && now >= next_sample) {
            next_sample = now + kTimebaseHz;
            const std::string pc = SymbolName(resume_pc);
            // fn_801ABE94 (frame swap) waits a 2nd retrace when (*(r13-0x6324))&1: 30 fps mode.
            const uint32_t fr_ptr = Read32(ctx.r[13] - 0x6324u);
            const uint32_t fr_mode = IsGuestRam(fr_ptr) ? Read32(fr_ptr) : 0xFFFFFFFFu;
            static uint64_t last_draws = 0, last_verts = 0;
            static uint32_t last_presents = 0;
            const uint64_t td = gxruntime::gxcore::g_total_draws, tv = gxruntime::gxcore::g_total_vertices;
            const uint32_t np = g_present_count - last_presents ? g_present_count - last_presents : 1;
            static uint32_t last_retrace = 0;
            const uint32_t retrace = Read32(ctx.r[13] - 0x60E4u);  // VI retraceCount (VIWaitForRetrace)
            Log("pc~%s lr=%s msr=%08X exc4=%u exc8=%u presents=%u retraces/s=%u draws=%u idle=%u%% frmode=%08X "
                "perframe d=%llu v=%llu %s",
                pc.c_str(), SymbolName(ctx.lr), ctx.msr, g_exc_count[4], g_exc_count[8], g_present_count,
                retrace - last_retrace, aurora_get_stats()->draws, (unsigned)(g_idle_tb * 100 / kTimebaseHz), fr_mode,
                (unsigned long long)((td - last_draws) / np), (unsigned long long)((tv - last_verts) / np),
                DebugIrqState().c_str());
            last_draws = td;
            last_verts = tv;
            last_presents = g_present_count;
            last_retrace = retrace;
            g_idle_tb = 0;
            static unsigned n = 0;
            if (++n % 5 == 0) {
                // OS thread list (__OSActiveThreadQueue at 0x800000DC, linked through linkActive).
                uint32_t t = Read32(0x800000DCu);
                for (int i = 0; t && i < 32; i++) {
                    const uint16_t state = Read16(t + 0x2C8);
                    std::string chain;
                    uint32_t sp = Read32(t + 0x4);
                    for (int k = 0; k < 10 && IsGuestRam(sp); k++) {
                        const uint32_t next = Read32(sp);
                        if (!next || !IsGuestRam(next))
                            break;
                        chain += " <- ";
                        chain += SymbolName(Read32(next + 4));
                        sp = next;
                    }
                    Log("  thread %08X state=%u susp=%d prio=%d queue=%08X%s", t, state, (int)Read32(t + 0x2CC),
                        (int)Read32(t + 0x2D0), Read32(t + 0x2DC), chain.c_str());
                    t = Read32(t + 0x2FC);
                }
            }
        }
    }
    DevicesUpdate(now);
    if (!(ctx.msr & 0x8000u))
        return;
    if (ExternalInterruptPending()) {
        DeliverException(ctx, 4, resume_pc);
    } else if (g_dec_armed && now >= g_dec_deadline) {
        g_dec_armed = false;
        DeliverException(ctx, 8, resume_pc);
    }
    if (ExternalInterruptPending() || (g_dec_armed && TimebaseNow() >= g_dec_deadline) ||
        TimebaseNow() >= NextDeviceDeadline()) {  // an AI block held back above starts at once
        RaiseIrq();
        return;
    }
    // The OS idle loop (no runnable thread): sleep until the next device or decrementer event
    // instead of spinning.
    if (resume_pc - SH_SYM_SelectThread < 0x228u) {
        if (PerfStallCheck()) {
            // perf.log: no guest frame for 30 ms and every guest thread asleep: who waits on what.
            uint32_t th = Read32(0x800000DCu);
            for (int i = 0; th && i < 32; i++) {
                std::string chain;
                uint32_t sp = Read32(th + 0x4);
                for (int k = 0; k < 8 && IsGuestRam(sp); k++) {
                    const uint32_t next = Read32(sp);
                    if (!next || !IsGuestRam(next))
                        break;
                    chain += " <- ";
                    chain += SymbolName(Read32(next + 4));
                    sp = next;
                }
                char line[1024];
                std::snprintf(line, sizeof line, "espera: hilo %08X estado %u prio %d cola %08X%s", th, Read16(th + 0x2C8),
                              (int)Read32(th + 0x2D0), Read32(th + 0x2DC), chain.c_str());
                PerfText(line);
                th = Read32(th + 0x2FC);
            }
        }
        const uint64_t t = TimebaseNow();
        uint64_t deadline = NextDeviceDeadline();
        if (g_dec_armed && g_dec_deadline < deadline)
            deadline = g_dec_deadline;
        if (deadline > t + kTimebaseHz / 5000) {  // more than 0.2 ms away
            const uint64_t wait_tb = std::min<uint64_t>(deadline - t, kTimebaseHz / 500);  // cap 2 ms
            plat::IdleWait(wait_tb * 1000000000ull / kTimebaseHz);
            const uint64_t slept = TimebaseNow() - t;
            g_idle_tb += slept;
            g_idle_total_tb.fetch_add(slept, std::memory_order_relaxed);
        } else {
            // the next event is close: give the CPU to the render thread meanwhile (few-core CPUs)
            std::this_thread::yield();
        }
        RaiseIrq();
    }
}

// The game thread spins on GPU progress (RenderWare's draw-sync token check, fn_801B2894): sleep
// until the render thread completes a fence (GpuFenceDone -> WakeIdle) instead, at most 0.25 ms and
// never past the next device / decrementer event. Spinning took ~25% of the game thread in levels and
// competed with the render thread on CPUs with few cores. SH_GPU_SPIN=1: spin as before.
void sh::IdleForGpu() {
    static const bool spin = std::getenv("SH_GPU_SPIN") != nullptr;
    if (spin)
        return;
    const uint64_t t = TimebaseNow();
    uint64_t deadline = NextDeviceDeadline();
    if (g_dec_armed && g_dec_deadline < deadline)
        deadline = g_dec_deadline;
    if (deadline <= t + kTimebaseHz / 20000)  // under 50 us away: just go on
        return;
    const uint64_t wait_tb = std::min<uint64_t>(deadline - t, kTimebaseHz / 4000);
    plat::IdleWait(wait_tb * 1000000000ull / kTimebaseHz);
    const uint64_t slept = TimebaseNow() - t;
    g_idle_tb += slept;
    g_idle_total_tb.fetch_add(slept, std::memory_order_relaxed);
    RaiseIrq();  // the caller's loop runs ppc_interrupt_check: PE token, devices
}

void ppc_mtmsr(PPCContext& ctx, uint8_t* base, uint32_t value, uint32_t next_pc) {
    const uint32_t old = ctx.msr;
    ctx.msr = value;
    if (!(old & 0x8000u) && (value & 0x8000u))
        ppc_interrupt_check(ctx, base, next_pc);
}

uint32_t ppc_mftb(PPCContext&, uint32_t tbr) {
    const uint64_t tb = TimebaseNow();
    return tbr == 269 ? (uint32_t)(tb >> 32) : (uint32_t)tb;
}

uint32_t ppc_mfspr(PPCContext& ctx, uint32_t spr) {
    switch (spr) {
    case 22: {
        const int64_t left = (int64_t)g_dec_deadline - (int64_t)TimebaseNow();
        return (uint32_t)(int32_t)left;
    }
    case 26: return ctx.srr0;
    case 27: return ctx.srr1;
    case 268: return (uint32_t)TimebaseNow();
    case 269: return (uint32_t)(TimebaseNow() >> 32);
    default: return g_spr[spr & 1023];
    }
}

void ppc_mtspr(PPCContext& ctx, uint8_t*, uint32_t spr, uint32_t value) {
    switch (spr) {
    case 22:
        g_dec_deadline = TimebaseNow() + (uint64_t)((int32_t)value < 0 ? 0 : (int32_t)value);
        g_dec_armed = true;
        RaiseIrq();
        return;
    case 26: ctx.srr0 = value; return;
    case 27: ctx.srr1 = value; return;
    case 284:
    case 285: {
        const uint64_t tb = TimebaseNow();
        const uint64_t want = spr == 284 ? ((tb & 0xFFFFFFFF00000000ull) | value)
                                         : ((uint64_t)value << 32) | (tb & 0xFFFFFFFFull);
        g_tb_offset += (int64_t)(want - tb);
        return;
    }
    case 923:  // DMA_L: locked cache DMA
        if (value & 2) {
            const uint32_t dmau = g_spr[922];
            uint32_t lines = ((dmau & 0x1F) << 2) | ((value >> 2) & 3);
            if (lines == 0)
                lines = 128;
            const uint32_t mem = dmau & ~0x1Fu, lc = value & ~0x1Fu;
            uint8_t* m = GuestPtr(mem, lines * 32);
            uint8_t* c = GuestPtr(lc, lines * 32);
            if (m && c) {
                if (value & 0x10)
                    std::memcpy(c, m, lines * 32);
                else
                    std::memcpy(m, c, lines * 32);
            }
            value &= ~2u;
        }
        break;
    }
    g_spr[spr & 1023] = value;
}

void ppc_call_indirect(PPCContext& ctx, uint8_t* base, uint32_t target) {
    if (PPCFunc* f = LookupFunc(target)) {
        f(ctx, base);
        return;
    }
    if (target == 0x60) {  // debugger entry hook
        return;
    }
    Fatal("indirect call to unknown address %08X (lr=%08X)", target, ctx.lr);
}

void ppc_unresolved_jump(PPCContext& ctx, uint8_t* base, uint32_t cia, uint32_t target) {
    if (PPCFunc* f = LookupFunc(target)) {
        f(ctx, base);
        return;
    }
    Fatal("unresolved jump %s -> %08X", SymbolName(cia), target);
}

void ppc_sc(PPCContext&, uint8_t*, uint32_t) {}  // only used as a sync point by the SDK
void ppc_rfi(PPCContext&, uint8_t*, uint32_t cia) { Fatal("rfi reached at %s", SymbolName(cia)); }
void ppc_trap(PPCContext& ctx, uint8_t*, uint32_t cia) {
    Log("trap at %s (r3=%08X)", SymbolName(cia), ctx.r[3]);
}
void ppc_illegal(PPCContext&, uint8_t*, uint32_t cia, uint32_t raw) {
    Fatal("illegal instruction %08X at %s", raw, SymbolName(cia));
}

void ppc_dcbz(uint8_t*, uint32_t ea) {
    if (uint8_t* p = GuestPtr(ea, 32))
        std::memset(p, 0, 32);
}
void ppc_dcbz_l(uint8_t*, uint32_t ea) {
    if (uint8_t* p = GuestPtr(ea, 32))
        std::memset(p, 0, 32);
}
void ppc_cache_op(uint8_t*, uint32_t, uint32_t) {}
void ppc_idle_wait(PPCContext& ctx, uint8_t* base, uint32_t resume_pc) {
    ppc_interrupt_check(ctx, base, resume_pc);
}
