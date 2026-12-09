// Sonic Heroes Recomp - guest CPU context and primitives shared by the code HeroesRecomp
// generates (ppc_recomp.*.cpp) and the native runtime.
//
// Guest memory model: one 4 GB host reservation `base`. Guest MEM1 (24 MB) is committed at
// base + 0x80000000. The uncached mirror 0xC0000000 folds onto it by clearing bit 30.
// Everything at or above 0xCC000000 (hardware registers, write-gather pipe, locked cache) goes
// through the runtime's slow path.
#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define PPC_BSWAP16(x) _byteswap_ushort(x)
#define PPC_BSWAP32(x) _byteswap_ulong(x)
#define PPC_BSWAP64(x) _byteswap_uint64(x)
#define PPC_NOINLINE __declspec(noinline)
#define PPC_FORCEINLINE __forceinline
#define PPC_UNLIKELY(x) (x)
#else
#define PPC_BSWAP16(x) __builtin_bswap16(x)
#define PPC_BSWAP32(x) __builtin_bswap32(x)
#define PPC_BSWAP64(x) __builtin_bswap64(x)
#define PPC_NOINLINE __attribute__((noinline))
#define PPC_FORCEINLINE inline __attribute__((always_inline))
#define PPC_UNLIKELY(x) __builtin_expect(!!(x), 0)
#endif

struct PPCCRField {
    uint8_t lt, gt, eq, so;

    template <typename T>
    PPC_FORCEINLINE void compare(T a, T b, uint8_t xer_so) {
        lt = a < b;
        gt = a > b;
        eq = a == b;
        so = xer_so;
    }
    PPC_FORCEINLINE void compare_f(double a, double b) {
        const bool un = std::isnan(a) || std::isnan(b);
        lt = !un && a < b;
        gt = !un && a > b;
        eq = !un && a == b;
        so = un;
    }
    PPC_FORCEINLINE uint32_t get() const {
        return (uint32_t(lt) << 3) | (uint32_t(gt) << 2) | (uint32_t(eq) << 1) | uint32_t(so);
    }
    PPC_FORCEINLINE void set(uint32_t v) {
        lt = (v >> 3) & 1;
        gt = (v >> 2) & 1;
        eq = (v >> 1) & 1;
        so = v & 1;
    }
};

struct alignas(64) PPCContext {
    uint32_t r[32];
    double f[32];    // FPR / paired-single slot 0
    double ps1[32];  // paired-single slot 1
    PPCCRField cr[8];
    uint32_t lr;
    uint32_t ctr;
    uint8_t xer_so, xer_ov, xer_ca, xer_bytes;
    uint32_t fpscr;
    uint32_t msr;
    uint32_t gqr[8];
    uint32_t srr0, srr1;
    uint32_t reserve_addr;
    uint8_t reserve;

    PPC_FORCEINLINE uint32_t get_cr() const {
        uint32_t v = 0;
        for (int i = 0; i < 8; i++)
            v |= cr[i].get() << (28 - 4 * i);
        return v;
    }
    PPC_FORCEINLINE void set_crf(int field, uint32_t cr_value) {
        cr[field].set((cr_value >> (28 - 4 * field)) & 0xF);
    }
    PPC_FORCEINLINE uint32_t get_xer() const {
        return (uint32_t(xer_so) << 31) | (uint32_t(xer_ov) << 30) | (uint32_t(xer_ca) << 29) |
               xer_bytes;
    }
    PPC_FORCEINLINE void set_xer(uint32_t v) {
        xer_so = (v >> 31) & 1;
        xer_ov = (v >> 30) & 1;
        xer_ca = (v >> 29) & 1;
        xer_bytes = v & 0x7F;
    }
};

using PPCFunc = void(PPCContext& __restrict ctx, uint8_t* base);

struct PPCFuncMapping {
    uint32_t address;
    PPCFunc* func;
};
extern const PPCFuncMapping g_ppc_func_mappings[];

// Relocatable modules: runtime section addresses, filled in when the game links a module.
extern uint32_t g_rel_sec[64][32];
struct PPCRelModule {
    uint32_t id;
    uint32_t text_section;
    uint32_t text_size;
    uint32_t text_vaddr;          // virtual address the module's code was recompiled at
    const PPCFuncMapping* funcs;  // virtual addresses, sorted
    const char* name;
};
extern const PPCRelModule g_ppc_rel_modules[];
#define PPC_FUNC(name) void name(PPCContext& __restrict ctx, uint8_t* base)
#define PPC_EXTERN_FUNC(name) extern PPC_FUNC(name)

// ---------------------------------------------------------------------------------------------
// Runtime services (implemented by the native runtime).
// ---------------------------------------------------------------------------------------------
uint32_t ppc_mmio_read(uint32_t ea, uint32_t size);
void ppc_mmio_write(uint32_t ea, uint32_t value, uint32_t size);
uint64_t ppc_mmio_read64(uint32_t ea);
void ppc_mmio_write64(uint32_t ea, uint64_t value);

void ppc_call_indirect(PPCContext& ctx, uint8_t* base, uint32_t target);
void ppc_interrupt_check(PPCContext& ctx, uint8_t* base, uint32_t resume_pc);
extern volatile int32_t g_ppc_irq_pending;

uint32_t ppc_mfspr(PPCContext& ctx, uint32_t spr);
void ppc_mtspr(PPCContext& ctx, uint8_t* base, uint32_t spr, uint32_t value);
uint32_t ppc_mftb(PPCContext& ctx, uint32_t tbr);
void ppc_mtmsr(PPCContext& ctx, uint8_t* base, uint32_t value, uint32_t next_pc);
void ppc_sc(PPCContext& ctx, uint8_t* base, uint32_t cia);
void ppc_rfi(PPCContext& ctx, uint8_t* base, uint32_t cia);
void ppc_trap(PPCContext& ctx, uint8_t* base, uint32_t cia);
void ppc_illegal(PPCContext& ctx, uint8_t* base, uint32_t cia, uint32_t raw);
void ppc_unresolved_jump(PPCContext& ctx, uint8_t* base, uint32_t cia, uint32_t target);
void ppc_dcbz(uint8_t* base, uint32_t ea);
void ppc_dcbz_l(uint8_t* base, uint32_t ea);
void ppc_cache_op(uint8_t* base, uint32_t op, uint32_t ea);
void ppc_idle_wait(PPCContext& ctx, uint8_t* base, uint32_t resume_pc);

// ---------------------------------------------------------------------------------------------
// Memory access.
// ---------------------------------------------------------------------------------------------
#define PPC_IS_IO(ea) PPC_UNLIKELY((uint32_t)(ea) >= 0xCC000000u)
#define PPC_HOST(base, ea) ((base) + ((uint32_t)(ea) & 0xBFFFFFFFu))

PPC_FORCEINLINE uint8_t ppc_ld8(uint8_t* base, uint32_t ea) {
    if (PPC_IS_IO(ea)) return (uint8_t)ppc_mmio_read(ea, 1);
    return *PPC_HOST(base, ea);
}
PPC_FORCEINLINE uint16_t ppc_ld16(uint8_t* base, uint32_t ea) {
    if (PPC_IS_IO(ea)) return (uint16_t)ppc_mmio_read(ea, 2);
    uint16_t v;
    std::memcpy(&v, PPC_HOST(base, ea), 2);
    return PPC_BSWAP16(v);
}
PPC_FORCEINLINE uint32_t ppc_ld32(uint8_t* base, uint32_t ea) {
    if (PPC_IS_IO(ea)) return ppc_mmio_read(ea, 4);
    uint32_t v;
    std::memcpy(&v, PPC_HOST(base, ea), 4);
    return PPC_BSWAP32(v);
}
PPC_FORCEINLINE uint64_t ppc_ld64(uint8_t* base, uint32_t ea) {
    if (PPC_IS_IO(ea)) return ppc_mmio_read64(ea);
    uint64_t v;
    std::memcpy(&v, PPC_HOST(base, ea), 8);
    return PPC_BSWAP64(v);
}
PPC_FORCEINLINE void ppc_st8(uint8_t* base, uint32_t ea, uint8_t v) {
    if (PPC_IS_IO(ea)) { ppc_mmio_write(ea, v, 1); return; }
    *PPC_HOST(base, ea) = v;
}
PPC_FORCEINLINE void ppc_st16(uint8_t* base, uint32_t ea, uint16_t v) {
    if (PPC_IS_IO(ea)) { ppc_mmio_write(ea, v, 2); return; }
    v = PPC_BSWAP16(v);
    std::memcpy(PPC_HOST(base, ea), &v, 2);
}
PPC_FORCEINLINE void ppc_st32(uint8_t* base, uint32_t ea, uint32_t v) {
    if (PPC_IS_IO(ea)) { ppc_mmio_write(ea, v, 4); return; }
    v = PPC_BSWAP32(v);
    std::memcpy(PPC_HOST(base, ea), &v, 4);
}
PPC_FORCEINLINE void ppc_st64(uint8_t* base, uint32_t ea, uint64_t v) {
    if (PPC_IS_IO(ea)) { ppc_mmio_write64(ea, v); return; }
    v = PPC_BSWAP64(v);
    std::memcpy(PPC_HOST(base, ea), &v, 8);
}

// RAM-only variants: emitted for accesses whose base register can never point at hardware
// registers (stack pointer r1, small-data bases r2/r13). No MMIO check -> smaller, faster code.
PPC_FORCEINLINE uint8_t ppc_ld8_ram(uint8_t* base, uint32_t ea) { return *PPC_HOST(base, ea); }
PPC_FORCEINLINE uint16_t ppc_ld16_ram(uint8_t* base, uint32_t ea) {
    uint16_t v;
    std::memcpy(&v, PPC_HOST(base, ea), 2);
    return PPC_BSWAP16(v);
}
PPC_FORCEINLINE uint32_t ppc_ld32_ram(uint8_t* base, uint32_t ea) {
    uint32_t v;
    std::memcpy(&v, PPC_HOST(base, ea), 4);
    return PPC_BSWAP32(v);
}
PPC_FORCEINLINE uint64_t ppc_ld64_ram(uint8_t* base, uint32_t ea) {
    uint64_t v;
    std::memcpy(&v, PPC_HOST(base, ea), 8);
    return PPC_BSWAP64(v);
}
PPC_FORCEINLINE void ppc_st8_ram(uint8_t* base, uint32_t ea, uint8_t v) { *PPC_HOST(base, ea) = v; }
PPC_FORCEINLINE void ppc_st16_ram(uint8_t* base, uint32_t ea, uint16_t v) {
    v = PPC_BSWAP16(v);
    std::memcpy(PPC_HOST(base, ea), &v, 2);
}
PPC_FORCEINLINE void ppc_st32_ram(uint8_t* base, uint32_t ea, uint32_t v) {
    v = PPC_BSWAP32(v);
    std::memcpy(PPC_HOST(base, ea), &v, 4);
}
PPC_FORCEINLINE void ppc_st64_ram(uint8_t* base, uint32_t ea, uint64_t v) {
    v = PPC_BSWAP64(v);
    std::memcpy(PPC_HOST(base, ea), &v, 8);
}

// ---------------------------------------------------------------------------------------------
// Integer helpers.
// ---------------------------------------------------------------------------------------------
PPC_FORCEINLINE uint32_t ppc_rotl(uint32_t v, uint32_t n) { return std::rotl(v, (int)(n & 31)); }

PPC_FORCEINLINE uint32_t ppc_mask(uint32_t mb, uint32_t me) {
    const uint32_t begin = 0xFFFFFFFFu >> mb;
    const uint32_t end = me < 31 ? (0xFFFFFFFFu >> (me + 1)) : 0u;
    const uint32_t mask = begin ^ end;
    return (mb <= me) ? mask : ~mask;
}

PPC_FORCEINLINE uint32_t ppc_cntlzw(uint32_t v) { return (uint32_t)std::countl_zero(v); }

PPC_FORCEINLINE uint32_t ppc_divw(uint32_t a, uint32_t b) {
    const int32_t sa = (int32_t)a, sb = (int32_t)b;
    if (sb == 0 || (sa == INT32_MIN && sb == -1))
        return (sa < 0) ? 0xFFFFFFFFu : 0u;
    return (uint32_t)(sa / sb);
}
PPC_FORCEINLINE uint32_t ppc_divwu(uint32_t a, uint32_t b) { return b ? a / b : 0u; }

PPC_FORCEINLINE uint32_t ppc_add_ca(uint32_t a, uint32_t b, uint8_t* ca) {
    const uint32_t r = a + b;
    *ca = r < a;
    return r;
}
PPC_FORCEINLINE uint32_t ppc_adde(uint32_t a, uint32_t b, uint8_t* ca) {
    const uint64_t r = (uint64_t)a + b + *ca;
    *ca = (uint8_t)(r >> 32);
    return (uint32_t)r;
}

PPC_FORCEINLINE uint32_t ppc_sraw(uint32_t v, uint32_t sh, uint8_t* ca) {
    sh &= 63;
    const int32_t s = (int32_t)v;
    if (sh >= 32) {
        *ca = s < 0;
        return s < 0 ? 0xFFFFFFFFu : 0u;
    }
    *ca = (s < 0) && (sh != 0) && ((v & ((1u << sh) - 1u)) != 0);
    return (uint32_t)(s >> sh);
}

// ---------------------------------------------------------------------------------------------
// Floating point. FPRs hold doubles. Single-precision results are rounded through float.
// ---------------------------------------------------------------------------------------------
PPC_FORCEINLINE double ppc_f32_to_f64(uint32_t bits) { return (double)std::bit_cast<float>(bits); }
PPC_FORCEINLINE uint32_t ppc_f64_to_f32_bits(double v) { return std::bit_cast<uint32_t>((float)v); }
PPC_FORCEINLINE double ppc_round_single(double v) { return (double)(float)v; }
PPC_FORCEINLINE uint64_t ppc_f64_bits(double v) { return std::bit_cast<uint64_t>(v); }
PPC_FORCEINLINE double ppc_bits_f64(uint64_t v) { return std::bit_cast<double>(v); }

PPC_FORCEINLINE double ppc_fsel(double a, double c, double b) { return (a >= 0.0) ? c : b; }

PPC_FORCEINLINE double ppc_fctiw(double v, bool truncate) {
    int32_t r;
    if (std::isnan(v)) r = INT32_MIN;
    else if (v >= 2147483647.0) r = INT32_MAX;
    else if (v < -2147483648.0) r = INT32_MIN;
    else r = truncate ? (int32_t)v : (int32_t)std::nearbyint(v);
    return ppc_bits_f64(0xFFF8000000000000ull | (uint32_t)r);
}

PPC_FORCEINLINE double ppc_fres(double v) { return ppc_round_single(1.0 / v); }
PPC_FORCEINLINE double ppc_frsqrte(double v) { return 1.0 / std::sqrt(v); }

// Quantized paired-single load/store (psq_l / psq_st) per GQR.
// 2^e as a float for the GQR scale range (e in -32..32): a power of two is exact, so x * ppc_pow2f(e)
// gives the same correctly rounded value as std::ldexp(x, e) without the libm call (~1.3 % of the
// game thread in levels).
PPC_FORCEINLINE float ppc_pow2f(int32_t e) { return std::bit_cast<float>((uint32_t)(127 + e) << 23); }
PPC_FORCEINLINE float ppc_dequant(uint8_t* base, uint32_t ea, uint32_t type, int32_t scale) {
    const float k = ppc_pow2f(-scale);
    switch (type) {
    case 4: return (float)ppc_ld8(base, ea) * k;
    case 5: return (float)ppc_ld16(base, ea) * k;
    case 6: return (float)(int8_t)ppc_ld8(base, ea) * k;
    case 7: return (float)(int16_t)ppc_ld16(base, ea) * k;
    default: return std::bit_cast<float>(ppc_ld32(base, ea));
    }
}
PPC_FORCEINLINE uint32_t ppc_qsize(uint32_t type) {
    return (type == 4 || type == 6) ? 1u : (type == 5 || type == 7) ? 2u : 4u;
}
PPC_FORCEINLINE int32_t ppc_qscale(uint32_t bits6) { return (int32_t)(bits6 << 26) >> 26; }

PPC_FORCEINLINE void ppc_psq_load(PPCContext& ctx, uint8_t* base, uint32_t fd, uint32_t ea,
                                  uint32_t w, uint32_t i) {
    const uint32_t gqr = ctx.gqr[i];
    const uint32_t type = (gqr >> 16) & 7;
    const int32_t scale = ppc_qscale((gqr >> 24) & 0x3F);
    if (type == 0) {
        ctx.f[fd] = (double)std::bit_cast<float>(ppc_ld32(base, ea));
        ctx.ps1[fd] = w ? 1.0 : (double)std::bit_cast<float>(ppc_ld32(base, ea + 4));
        return;
    }
    ctx.f[fd] = (double)ppc_dequant(base, ea, type, scale);
    ctx.ps1[fd] = w ? 1.0 : (double)ppc_dequant(base, ea + ppc_qsize(type), type, scale);
}

template <typename T>
PPC_FORCEINLINE T ppc_quant_clamp(float v, float lo, float hi) {
    if (std::isnan(v)) return 0;
    if (v <= lo) return (T)lo;
    if (v >= hi) return (T)hi;
    return (T)v;
}

PPC_FORCEINLINE void ppc_quant_store(uint8_t* base, uint32_t ea, uint32_t type, int32_t scale,
                                     double value) {
    const float v = (float)value * ppc_pow2f(scale);
    switch (type) {
    case 4: ppc_st8(base, ea, ppc_quant_clamp<uint8_t>(v, 0.0f, 255.0f)); break;
    case 5: ppc_st16(base, ea, ppc_quant_clamp<uint16_t>(v, 0.0f, 65535.0f)); break;
    case 6: ppc_st8(base, ea, (uint8_t)ppc_quant_clamp<int8_t>(v, -128.0f, 127.0f)); break;
    case 7: ppc_st16(base, ea, (uint16_t)ppc_quant_clamp<int16_t>(v, -32768.0f, 32767.0f)); break;
    default: ppc_st32(base, ea, ppc_f64_to_f32_bits(value)); break;
    }
}

PPC_FORCEINLINE void ppc_psq_store(PPCContext& ctx, uint8_t* base, uint32_t fs, uint32_t ea,
                                   uint32_t w, uint32_t i) {
    const uint32_t gqr = ctx.gqr[i];
    const uint32_t type = gqr & 7;
    const int32_t scale = ppc_qscale((gqr >> 8) & 0x3F);
    if (type == 0) {
        ppc_st32(base, ea, ppc_f64_to_f32_bits(ctx.f[fs]));
        if (!w) ppc_st32(base, ea + 4, ppc_f64_to_f32_bits(ctx.ps1[fs]));
        return;
    }
    ppc_quant_store(base, ea, type, scale, ctx.f[fs]);
    if (!w) ppc_quant_store(base, ea + ppc_qsize(type), type, scale, ctx.ps1[fs]);
}

// String load/store (lswi/lswx/stswi/stswx).
PPC_FORCEINLINE void ppc_lsw(PPCContext& ctx, uint8_t* base, uint32_t rd, uint32_t ea, uint32_t n) {
    uint32_t r = rd;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t byte = i & 3;
        if (byte == 0) {
            if (i) r = (r + 1) & 31;
            ctx.r[r] = 0;
        }
        ctx.r[r] |= (uint32_t)ppc_ld8(base, ea + i) << (24 - 8 * byte);
    }
}
PPC_FORCEINLINE void ppc_stsw(PPCContext& ctx, uint8_t* base, uint32_t rs, uint32_t ea, uint32_t n) {
    uint32_t r = rs;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t byte = i & 3;
        if (i && byte == 0) r = (r + 1) & 31;
        ppc_st8(base, ea + i, (uint8_t)(ctx.r[r] >> (24 - 8 * byte)));
    }
}
