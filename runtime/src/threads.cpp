// Guest OS threads as host fibers.
//
// The game's scheduler (SelectThread) still runs as recompiled code; only the two primitives that
// touch the register file are native:
//   OSSaveContext(ctx)  - stores the registers into the guest OSContext, binds it to this fiber.
//   OSLoadContext(ctx)  - (a) the interrupted context of this fiber's active exception delivery:
//                             return from interrupt (longjmp back to DeliverException);
//                         (b) a context owned by another fiber: park here, switch there;
//                         (c) a context nobody owns yet (fresh thread): new fiber that enters
//                             srr0 with the context's registers and exits through its lr;
//                         (d) this fiber's own saved context: just return (the caller only
//                             unwinds after it).
#include "runtime.h"

#include "platform.h"

#include <cstring>
#include <unordered_map>

namespace sh {
namespace {

struct Fiber {
    void* handle = nullptr;
    PPCContext snapshot{};
    DeliveryFrame* delivery = nullptr;
    uint32_t start_context = 0;
    bool finished = false;
};

Fiber g_main_fiber;
Fiber* g_current = nullptr;
std::unordered_map<uint32_t, Fiber*> g_owner;

uint32_t Norm(uint32_t ea) { return (ea & 0x01FFFFFFu) | 0x80000000u; }

void SwitchTo(Fiber* target) {
    Fiber* self = g_current;
    self->snapshot = g_ctx;
    g_current = target;
    plat::FiberSwitch(target->handle);
    // Resumed.
    g_current = self;
    g_ctx = self->snapshot;
}

void LoadFromGuestContext(PPCContext& ctx, uint32_t gc) {
    std::memset(&ctx, 0, sizeof(ctx));
    for (int i = 0; i < 32; i++)
        ctx.r[i] = Read32(gc + 4 * i);
    const uint32_t cr = Read32(gc + 0x80);
    for (int i = 0; i < 8; i++)
        ctx.set_crf(i, cr);
    ctx.lr = Read32(gc + 0x84);
    ctx.ctr = Read32(gc + 0x88);
    ctx.set_xer(Read32(gc + 0x8C));
    ctx.fpscr = Read32(gc + 0x194);
    if (Read16(gc + 0x1A2) & 1) {
        for (int i = 0; i < 32; i++) {
            ctx.f[i] = ppc_bits_f64(ppc_ld64(g_base, gc + 0x90 + 8 * i));
            ctx.ps1[i] = ppc_bits_f64(ppc_ld64(g_base, gc + 0x1C8 + 8 * i));
        }
    }
    for (int i = 0; i < 8; i++)
        ctx.gqr[i] = Read32(gc + 0x1A4 + 4 * i);
    ctx.msr = Read32(gc + 0x19C);
    ctx.srr0 = Read32(gc + 0x198);
    ctx.srr1 = ctx.msr;
}

void FiberEntry(void* param) {
    Fiber* self = (Fiber*)param;
    g_current = self;
    LoadFromGuestContext(g_ctx, self->start_context);
    Write16(self->start_context + 0x1A2, Read16(self->start_context + 0x1A2) & ~2);
    const uint32_t exit_lr = g_ctx.lr;
    CallGuest(g_ctx, g_ctx.srr0);
    // Thread function returned: continue at the context's lr (OSExitThread) with r3 = result.
    CallGuest(g_ctx, exit_lr);
    self->finished = true;
    Fatal("guest thread (context %08X) ran past its exit", self->start_context);
}

}  // namespace

void ThreadsInit() {
    g_main_fiber.handle = plat::FiberFromThread();
    if (!g_main_fiber.handle)
        Fatal("ConvertThreadToFiber failed");
    g_current = &g_main_fiber;
}

void BindContextToCurrentFiber(uint32_t gc) { g_owner[Norm(gc)] = g_current; }

void PushDelivery(DeliveryFrame* frame) {
    frame->prev = g_current->delivery;
    g_current->delivery = frame;
}
void PopDelivery(DeliveryFrame* frame) { g_current->delivery = frame->prev; }
DeliveryFrame* CurrentDelivery() { return g_current->delivery; }
void ReturnFromDelivery(DeliveryFrame* frame) { longjmp(frame->jb, 1); }

void hle_OSSaveContextImpl(PPCContext& ctx) {
    const uint32_t gc = ctx.r[3];
    for (int i = 0; i < 32; i++)
        Write32(gc + 4 * i, ctx.r[i]);
    Write32(gc + 0x0C, 1);  // r3 seen by whoever resumes this context
    Write32(gc + 0x80, ctx.get_cr());
    Write32(gc + 0x84, ctx.lr);
    Write32(gc + 0x88, ctx.ctr);
    Write32(gc + 0x8C, ctx.get_xer());
    for (int i = 0; i < 32; i++) {
        ppc_st64(g_base, gc + 0x90 + 8 * i, ppc_f64_bits(ctx.f[i]));
        ppc_st64(g_base, gc + 0x1C8 + 8 * i, ppc_f64_bits(ctx.ps1[i]));
    }
    Write32(gc + 0x194, ctx.fpscr);
    Write32(gc + 0x198, ctx.lr);
    Write32(gc + 0x19C, ctx.msr);
    Write16(gc + 0x1A2, Read16(gc + 0x1A2) | 1);
    for (int i = 0; i < 8; i++)
        Write32(gc + 0x1A4 + 4 * i, ctx.gqr[i]);
    BindContextToCurrentFiber(gc);
    ctx.r[3] = 0;
}

void hle_OSLoadContextImpl(PPCContext& ctx) {
    const uint32_t gc = Norm(ctx.r[3]);
    if (DeliveryFrame* d = g_current->delivery; d && Norm(d->guest_context) == gc)
        ReturnFromDelivery(d);  // (a)

    auto it = g_owner.find(gc);
    if (it != g_owner.end() && it->second == g_current)
        return;  // (d)

    Fiber* target;
    if (it != g_owner.end() && !it->second->finished) {
        target = it->second;  // (b)
    } else {
        target = new Fiber();  // (c)
        target->start_context = gc;
        target->handle = plat::FiberCreate(8 * 1024 * 1024, FiberEntry, target);
        if (!target->handle)
            Fatal("CreateFiberEx failed");
        g_owner[gc] = target;
    }
    SwitchTo(target);
}

// A new thread is being created in this OSThread: forget whichever fiber owned its context.
void hook_OSCreateThread(PPCContext& ctx, uint8_t*) {
    auto it = g_owner.find(Norm(ctx.r[3]));
    if (it == g_owner.end())
        return;
    Fiber* old = it->second;
    g_owner.erase(it);
    if (old != g_current && old != &g_main_fiber) {
        bool still_owned = false;
        for (auto& [c, f] : g_owner)
            still_owned |= f == old;
        if (!still_owned) {
            plat::FiberDelete(old->handle);
            delete old;
        }
    }
}

}  // namespace sh

void hle_OSSaveContext(PPCContext& ctx, uint8_t*) { sh::hle_OSSaveContextImpl(ctx); }
void hle_OSLoadContext(PPCContext& ctx, uint8_t*) { sh::hle_OSLoadContextImpl(ctx); }
void hook_OSCreateThread(PPCContext& ctx, uint8_t* base) { sh::hook_OSCreateThread(ctx, base); }
