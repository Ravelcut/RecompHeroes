#include "emitter.hpp"

#include <cstdarg>
#include <cstdio>

namespace hr {
namespace {

void Emit(std::string& o, const char* fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    o += "\t";
    o += buf;
    o += "\n";
}

std::string Fmt(const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return buf;
}

// Instruction fields.
inline uint32_t OPCD(uint32_t r) { return r >> 26; }
inline uint32_t RD(uint32_t r) { return (r >> 21) & 31; }
inline uint32_t RA(uint32_t r) { return (r >> 16) & 31; }
inline uint32_t RB(uint32_t r) { return (r >> 11) & 31; }
inline uint32_t RC(uint32_t r) { return (r >> 6) & 31; }
inline int32_t SIMM(uint32_t r) { return (int16_t)(r & 0xFFFF); }
inline uint32_t UIMM(uint32_t r) { return r & 0xFFFF; }
inline bool Rc(uint32_t r) { return r & 1; }
inline bool OE(uint32_t r) { return (r >> 10) & 1; }
inline uint32_t XO10(uint32_t r) { return (r >> 1) & 0x3FF; }
inline uint32_t XO9(uint32_t r) { return (r >> 1) & 0x1FF; }
inline uint32_t XO5(uint32_t r) { return (r >> 1) & 0x1F; }
inline uint32_t MB(uint32_t r) { return (r >> 6) & 31; }
inline uint32_t ME(uint32_t r) { return (r >> 1) & 31; }
inline uint32_t CRFD(uint32_t r) { return (r >> 23) & 7; }
inline uint32_t CRFS(uint32_t r) { return (r >> 18) & 7; }
inline uint32_t SPR(uint32_t r) { return ((r >> 16) & 0x1F) | (((r >> 11) & 0x1F) << 5); }

std::string Ra0(uint32_t a) { return a ? Fmt("ctx.r[%u]", a) : std::string("0u"); }
std::string Hex(uint32_t v) { return Fmt("0x%Xu", v); }

std::string CrBit(uint32_t bit) {
    static const char* names[4] = {"lt", "gt", "eq", "so"};
    return Fmt("ctx.cr[%u].%s", bit >> 2, names[bit & 3]);
}

std::string Record(uint32_t reg) {
    return Fmt("ctx.cr[0].compare<int32_t>((int32_t)ctx.r[%u], 0, ctx.xer_so);", reg);
}

std::string Mask(uint32_t mb, uint32_t me) {
    const uint32_t begin = 0xFFFFFFFFu >> mb;
    const uint32_t end = me < 31 ? (0xFFFFFFFFu >> (me + 1)) : 0u;
    const uint32_t m = begin ^ end;
    return Hex(mb <= me ? m : ~m);
}

}  // namespace

std::string FuncName(uint32_t address) { return Fmt("sub_%08X", address); }

void Emitter::EmitCall(uint32_t pc, uint32_t target, std::string& o) {
    Emit(o, "ctx.lr = 0x%Xu;", pc + 4);
    if (analysis_.FindStart(target) || (external_ && external_->FindStart(target))) {
        Emit(o, "%s(ctx, base);", FuncName(target).c_str());
    } else {
        warnings_.push_back(Fmt("call into the middle of a function: %08X -> %08X", pc, target));
        Emit(o, "ppc_call_indirect(ctx, base, 0x%Xu);", target);
    }
}

void Emitter::EmitJump(const Function& f, uint32_t pc, uint32_t target, std::string& o) {
    if (target >= f.start && target < f.end) {
        if (target <= pc)
            Emit(o, "if (g_ppc_irq_pending) ppc_interrupt_check(ctx, base, 0x%Xu);", target);
        Emit(o, "goto loc_%08X;", target);
        return;
    }
    if (analysis_.FindStart(target) || (external_ && external_->FindStart(target))) {
        Emit(o, "%s(ctx, base); return;", FuncName(target).c_str());
    } else {
        warnings_.push_back(Fmt("jump into the middle of a function: %08X -> %08X", pc, target));
        Emit(o, "ppc_unresolved_jump(ctx, base, 0x%Xu, 0x%Xu); return;", pc, target);
    }
}

bool Emitter::EmitBranch(const Function& f, uint32_t pc, uint32_t raw, std::string& o) {
    const uint32_t opcd = OPCD(raw);
    const bool lk = raw & 1;
    if (opcd == 18) {
        const uint32_t target = dol_.BranchTargetAt(pc, raw);
        if (lk) {
            if (target == pc + 4)
                Emit(o, "ctx.lr = 0x%Xu;", pc + 4);
            else
                EmitCall(pc, target, o);
        } else {
            EmitJump(f, pc, target, o);
        }
        return true;
    }

    // Conditional forms: bc / bclr / bcctr.
    const uint32_t bo = RD(raw);
    const uint32_t bi = RA(raw);
    std::string cond;
    const bool decrement = !(bo & 4);
    if (decrement) {
        Emit(o, "--ctx.ctr;");
        cond = (bo & 2) ? "ctx.ctr == 0" : "ctx.ctr != 0";
    }
    if (!(bo & 0x10)) {
        const std::string bit = CrBit(bi);
        const std::string c = (bo & 8) ? bit : "!" + bit;
        cond = cond.empty() ? c : cond + " && " + c;
    }
    const bool always = cond.empty();

    if (opcd == 16) {
        const uint32_t target = dol_.BranchTargetAt(pc, raw);
        if (!always)
            o += Fmt("\tif (%s) {\n", cond.c_str());
        if (lk) {
            if (target == pc + 4)
                Emit(o, "ctx.lr = 0x%Xu;", pc + 4);
            else
                EmitCall(pc, target, o);
        } else {
            EmitJump(f, pc, target, o);
        }
        if (!always)
            o += "\t}\n";
        return true;
    }

    const uint32_t xo = XO10(raw);
    if (xo == 16) {  // bclr
        if (!always)
            o += Fmt("\tif (%s) {\n", cond.c_str());
        if (lk) {
            Emit(o, "{ uint32_t t = ctx.lr; ctx.lr = 0x%Xu; ppc_call_indirect(ctx, base, t); }", pc + 4);
        } else {
            Emit(o, "return;");
        }
        if (!always)
            o += "\t}\n";
        return true;
    }
    if (xo == 528) {  // bcctr
        if (!always)
            o += Fmt("\tif (%s) {\n", cond.c_str());
        if (lk) {
            Emit(o, "ctx.lr = 0x%Xu; ppc_call_indirect(ctx, base, ctx.ctr);", pc + 4);
        } else if (!f.data_labels.empty()) {
            if (dol_.is_rel)
                o += Fmt("\tswitch (ctx.ctr - g_rel_sec[%u][%u] + 0x%Xu) {\n", dol_.rel_id,
                         dol_.text_section, dol_.text_vaddr);
            else
                o += "\tswitch (ctx.ctr) {\n";
            for (uint32_t l : f.data_labels)
                o += Fmt("\tcase 0x%Xu: goto loc_%08X;\n", l, l);
            o += "\tdefault: ppc_call_indirect(ctx, base, ctx.ctr); return;\n\t}\n";
        } else {
            Emit(o, "ppc_call_indirect(ctx, base, ctx.ctr); return;");
        }
        if (!always)
            o += "\t}\n";
        return true;
    }
    return false;
}

bool Emitter::EmitInstruction(const Function& f, uint32_t pc, uint32_t raw, std::string& o) {
    const uint32_t op = OPCD(raw);
    const uint32_t d = RD(raw), a = RA(raw), b = RB(raw), c = RC(raw);
    const int32_t simm = SIMM(raw);
    const uint32_t uimm = UIMM(raw);
    // Immediate operand as C++ expressions; relocated immediates (RELs) are runtime values.
    std::string IS = Hex((uint32_t)simm), IU = Hex(uimm), ISH = Hex(uimm << 16);
    bool reloc_imm = false;
    if (auto it = dol_.imm_exprs.find(pc); it != dol_.imm_exprs.end()) {
        IS = "(uint32_t)(int32_t)(int16_t)" + it->second;
        IU = "(uint32_t)" + it->second;
        ISH = "((uint32_t)" + it->second + " << 16)";
        reloc_imm = true;
    }
    const std::string ea_d = a ? Fmt("ctx.r[%u] + %s", a, IS.c_str()) : IS;
    const std::string ea_x = a ? Fmt("ctx.r[%u] + ctx.r[%u]", a, b) : Fmt("ctx.r[%u]", b);
    // r1 (stack), r2 and r13 (small-data bases, reserved by the ABI) always point into RAM:
    // d-form accesses off them skip the inline hardware-register (MMIO) check.
    const bool ram_d = a == 1 || a == 2 || a == 13;
    auto mem_fn = [&](const char* fn, bool indexed) -> std::string {
        return !indexed && ram_d ? std::string(fn) + "_ram" : std::string(fn);
    };

    auto load = [&](const char* fn_in, const char* conv, bool update, bool indexed) {
        const std::string fn_s = mem_fn(fn_in, indexed);
        const char* fn = fn_s.c_str();
        const std::string ea = indexed ? ea_x : ea_d;
        if (update) {
            Emit(o, "{ uint32_t ea = %s; ctx.r[%u] = %s(%s(base, ea)); ctx.r[%u] = ea; }", ea.c_str(),
                 d, conv, fn, a);
        } else {
            Emit(o, "ctx.r[%u] = %s(%s(base, %s));", d, conv, fn, ea.c_str());
        }
    };
    auto store = [&](const char* fn_in, const char* cast, bool update, bool indexed) {
        const std::string fn_s = mem_fn(fn_in, indexed);
        const char* fn = fn_s.c_str();
        const std::string ea = indexed ? ea_x : ea_d;
        if (update) {
            Emit(o, "{ uint32_t ea = %s; %s(base, ea, %s ctx.r[%u]); ctx.r[%u] = ea; }", ea.c_str(),
                 fn, cast, d, a);
        } else {
            Emit(o, "%s(base, %s, %s ctx.r[%u]);", fn, ea.c_str(), cast, d);
        }
    };
    auto fload = [&](bool single, bool update, bool indexed) {
        const std::string ea = indexed ? ea_x : ea_d;
        const char* sfx = !indexed && ram_d ? "_ram" : "";
        o += Fmt("\t{ uint32_t ea = %s; ", ea.c_str());
        if (single)
            o += Fmt("double v = ppc_f32_to_f64(ppc_ld32%s(base, ea)); ctx.f[%u] = v; ctx.ps1[%u] = v; ", sfx, d, d);
        else
            o += Fmt("ctx.f[%u] = ppc_bits_f64(ppc_ld64%s(base, ea)); ", d, sfx);
        if (update)
            o += Fmt("ctx.r[%u] = ea; ", a);
        o += "}\n";
    };
    auto fstore = [&](int kind, bool update, bool indexed) {  // 0 single, 1 double, 2 int word
        const std::string ea = indexed ? ea_x : ea_d;
        const char* sfx = !indexed && ram_d ? "_ram" : "";
        o += Fmt("\t{ uint32_t ea = %s; ", ea.c_str());
        if (kind == 0)
            o += Fmt("ppc_st32%s(base, ea, ppc_f64_to_f32_bits(ctx.f[%u])); ", sfx, d);
        else if (kind == 1)
            o += Fmt("ppc_st64%s(base, ea, ppc_f64_bits(ctx.f[%u])); ", sfx, d);
        else
            o += Fmt("ppc_st32%s(base, ea, (uint32_t)ppc_f64_bits(ctx.f[%u])); ", sfx, d);
        if (update)
            o += Fmt("ctx.r[%u] = ea; ", a);
        o += "}\n";
    };
    auto rec = [&](uint32_t reg) {
        if (Rc(raw))
            Emit(o, "%s", Record(reg).c_str());
    };
    auto frec = [&]() {
        if (Rc(raw))
            Emit(o, "ctx.cr[1].set(ctx.fpscr >> 28);");
    };
    auto single_result = [&](const std::string& expr) {
        Emit(o, "{ double v = ppc_round_single(%s); ctx.f[%u] = v; ctx.ps1[%u] = v; }", expr.c_str(), d, d);
        frec();
    };
    auto ps_result = [&](const std::string& e0, const std::string& e1) {
        Emit(o, "{ double v0 = ppc_round_single(%s); double v1 = ppc_round_single(%s); ctx.f[%u] = v0; ctx.ps1[%u] = v1; }",
             e0.c_str(), e1.c_str(), d, d);
        frec();
    };
    auto set_ov_add = [&](const std::string& x, const std::string& y) {
        if (OE(raw))
            Emit(o, "ctx.xer_ov = ((((%s) ^ ctx.r[%u]) & ((%s) ^ ctx.r[%u])) >> 31); ctx.xer_so |= ctx.xer_ov;",
                 x.c_str(), d, y.c_str(), d);
    };

    switch (op) {
    case 3:  // twi
    {
        const uint32_t to = d;
        std::string cond;
        auto add = [&](const std::string& c) { cond = cond.empty() ? c : cond + " || " + c; };
        const std::string va = Fmt("ctx.r[%u]", a), vb = IS;
        if (to & 16) add(Fmt("(int32_t)%s < (int32_t)%s", va.c_str(), vb.c_str()));
        if (to & 8) add(Fmt("(int32_t)%s > (int32_t)%s", va.c_str(), vb.c_str()));
        if (to & 4) add(Fmt("%s == %s", va.c_str(), vb.c_str()));
        if (to & 2) add(Fmt("%s < %s", va.c_str(), vb.c_str()));
        if (to & 1) add(Fmt("%s > %s", va.c_str(), vb.c_str()));
        if (!cond.empty())
            Emit(o, "if (%s) ppc_trap(ctx, base, 0x%Xu);", cond.c_str(), pc);
        return true;
    }
    case 4:
        break;  // paired singles, below
    case 7:
        Emit(o, "ctx.r[%u] = (uint32_t)((int32_t)ctx.r[%u] * (int32_t)%s);", d, a, IS.c_str());
        return true;
    case 8:
        Emit(o, "{ uint8_t ca = 1; ctx.r[%u] = ppc_adde(~ctx.r[%u], 0x%Xu, &ca); ctx.xer_ca = ca; }", d, a,
             (uint32_t)simm);
        return true;
    case 10:
        Emit(o, "ctx.cr[%u].compare<uint32_t>(ctx.r[%u], %s, ctx.xer_so);", CRFD(raw), a, IU.c_str());
        return true;
    case 11:
        Emit(o, "ctx.cr[%u].compare<int32_t>((int32_t)ctx.r[%u], (int32_t)%s, ctx.xer_so);", CRFD(raw), a, IS.c_str());
        return true;
    case 12:
    case 13:
        Emit(o, "ctx.r[%u] = ppc_add_ca(ctx.r[%u], %s, &ctx.xer_ca);", d, a, IS.c_str());
        if (op == 13)
            Emit(o, "%s", Record(d).c_str());
        return true;
    case 14:
        Emit(o, "ctx.r[%u] = %s;", d, a ? Fmt("ctx.r[%u] + %s", a, IS.c_str()).c_str() : IS.c_str());
        return true;
    case 15:
        Emit(o, "ctx.r[%u] = %s;", d,
             a ? Fmt("ctx.r[%u] + %s", a, ISH.c_str()).c_str() : ISH.c_str());
        return true;
    case 16:
    case 18:
        return EmitBranch(f, pc, raw, o);
    case 17:
        Emit(o, "ppc_sc(ctx, base, 0x%Xu);", pc);
        return true;
    case 19: {
        const uint32_t xo = XO10(raw);
        switch (xo) {
        case 0:
            Emit(o, "ctx.cr[%u] = ctx.cr[%u];", CRFD(raw), CRFS(raw));
            return true;
        case 16:
        case 528:
            return EmitBranch(f, pc, raw, o);
        case 33: Emit(o, "%s = !(%s | %s);", CrBit(d).c_str(), CrBit(a).c_str(), CrBit(b).c_str()); return true;
        case 129: Emit(o, "%s = %s & !%s;", CrBit(d).c_str(), CrBit(a).c_str(), CrBit(b).c_str()); return true;
        case 193: Emit(o, "%s = %s ^ %s;", CrBit(d).c_str(), CrBit(a).c_str(), CrBit(b).c_str()); return true;
        case 225: Emit(o, "%s = !(%s & %s);", CrBit(d).c_str(), CrBit(a).c_str(), CrBit(b).c_str()); return true;
        case 257: Emit(o, "%s = %s & %s;", CrBit(d).c_str(), CrBit(a).c_str(), CrBit(b).c_str()); return true;
        case 289: Emit(o, "%s = !(%s ^ %s);", CrBit(d).c_str(), CrBit(a).c_str(), CrBit(b).c_str()); return true;
        case 417: Emit(o, "%s = %s | !%s;", CrBit(d).c_str(), CrBit(a).c_str(), CrBit(b).c_str()); return true;
        case 449: Emit(o, "%s = %s | %s;", CrBit(d).c_str(), CrBit(a).c_str(), CrBit(b).c_str()); return true;
        case 50:
            Emit(o, "ppc_rfi(ctx, base, 0x%Xu); return;", pc);
            return true;
        case 150:
            return true;  // isync
        }
        return false;
    }
    case 20:  // rlwimi
        Emit(o, "{ uint32_t m = %s; ctx.r[%u] = (ppc_rotl(ctx.r[%u], %u) & m) | (ctx.r[%u] & ~m); }",
             Mask(MB(raw), ME(raw)).c_str(), a, d, b, a);
        rec(a);
        return true;
    case 21:  // rlwinm
        if (b == 0)
            Emit(o, "ctx.r[%u] = ctx.r[%u] & %s;", a, d, Mask(MB(raw), ME(raw)).c_str());
        else
            Emit(o, "ctx.r[%u] = ppc_rotl(ctx.r[%u], %u) & %s;", a, d, b, Mask(MB(raw), ME(raw)).c_str());
        rec(a);
        return true;
    case 23:  // rlwnm
        Emit(o, "ctx.r[%u] = ppc_rotl(ctx.r[%u], ctx.r[%u]) & %s;", a, d, b, Mask(MB(raw), ME(raw)).c_str());
        rec(a);
        return true;
    case 24:
        if (!(d == 0 && a == 0 && uimm == 0 && !reloc_imm))
            Emit(o, "ctx.r[%u] = ctx.r[%u] | %s;", a, d, IU.c_str());
        return true;
    case 25: Emit(o, "ctx.r[%u] = ctx.r[%u] | %s;", a, d, ISH.c_str()); return true;
    case 26: Emit(o, "ctx.r[%u] = ctx.r[%u] ^ %s;", a, d, IU.c_str()); return true;
    case 27: Emit(o, "ctx.r[%u] = ctx.r[%u] ^ %s;", a, d, ISH.c_str()); return true;
    case 28: Emit(o, "ctx.r[%u] = ctx.r[%u] & %s;", a, d, IU.c_str()); Emit(o, "%s", Record(a).c_str()); return true;
    case 29: Emit(o, "ctx.r[%u] = ctx.r[%u] & %s;", a, d, ISH.c_str()); Emit(o, "%s", Record(a).c_str()); return true;
    case 31:
        break;  // below
    case 32: load("ppc_ld32", "", false, false); return true;
    case 33: load("ppc_ld32", "", true, false); return true;
    case 34: load("ppc_ld8", "(uint32_t)", false, false); return true;
    case 35: load("ppc_ld8", "(uint32_t)", true, false); return true;
    case 36: store("ppc_st32", "", false, false); return true;
    case 37: store("ppc_st32", "", true, false); return true;
    case 38: store("ppc_st8", "(uint8_t)", false, false); return true;
    case 39: store("ppc_st8", "(uint8_t)", true, false); return true;
    case 40: load("ppc_ld16", "(uint32_t)", false, false); return true;
    case 41: load("ppc_ld16", "(uint32_t)", true, false); return true;
    case 42: load("ppc_ld16", "(uint32_t)(int32_t)(int16_t)", false, false); return true;
    case 43: load("ppc_ld16", "(uint32_t)(int32_t)(int16_t)", true, false); return true;
    case 44: store("ppc_st16", "(uint16_t)", false, false); return true;
    case 45: store("ppc_st16", "(uint16_t)", true, false); return true;
    case 46:  // lmw
        Emit(o, "{ uint32_t ea = %s; for (uint32_t i = %u; i < 32; i++, ea += 4) ctx.r[i] = ppc_ld32%s(base, ea); }",
             ea_d.c_str(), d, ram_d ? "_ram" : "");
        return true;
    case 47:  // stmw
        Emit(o, "{ uint32_t ea = %s; for (uint32_t i = %u; i < 32; i++, ea += 4) ppc_st32%s(base, ea, ctx.r[i]); }",
             ea_d.c_str(), d, ram_d ? "_ram" : "");
        return true;
    case 48: fload(true, false, false); return true;
    case 49: fload(true, true, false); return true;
    case 50: fload(false, false, false); return true;
    case 51: fload(false, true, false); return true;
    case 52: fstore(0, false, false); return true;
    case 53: fstore(0, true, false); return true;
    case 54: fstore(1, false, false); return true;
    case 55: fstore(1, true, false); return true;
    case 56:
    case 57:
    case 60:
    case 61: {
        const uint32_t w = (raw >> 15) & 1, i = (raw >> 12) & 7;
        const int32_t off = (int32_t)((raw & 0xFFF) << 20) >> 20;
        const std::string ea = a ? Fmt("ctx.r[%u] + 0x%Xu", a, (uint32_t)off) : Hex((uint32_t)off);
        const bool st = op >= 60;
        const bool upd = op == 57 || op == 61;
        Emit(o, "{ uint32_t ea = %s; ppc_psq_%s(ctx, base, %u, ea, %u, %u);%s }", ea.c_str(),
             st ? "store" : "load", d, w, i, upd ? Fmt(" ctx.r[%u] = ea;", a).c_str() : "");
        return true;
    }
    case 59: {
        const std::string fa = Fmt("ctx.f[%u]", a), fb = Fmt("ctx.f[%u]", b), fc = Fmt("ctx.f[%u]", c);
        switch (XO5(raw)) {
        case 18: single_result(fa + " / " + fb); return true;
        case 20: single_result(fa + " - " + fb); return true;
        case 21: single_result(fa + " + " + fb); return true;
        case 24: single_result("ppc_fres(" + fb + ")"); return true;
        case 25: single_result(fa + " * " + fc); return true;
        case 28: single_result("std::fma(" + fa + ", " + fc + ", -" + fb + ")"); return true;
        case 29: single_result("std::fma(" + fa + ", " + fc + ", " + fb + ")"); return true;
        case 30: single_result("-std::fma(" + fa + ", " + fc + ", -" + fb + ")"); return true;
        case 31: single_result("-std::fma(" + fa + ", " + fc + ", " + fb + ")"); return true;
        }
        return false;
    }
    case 63: {
        const std::string fa = Fmt("ctx.f[%u]", a), fb = Fmt("ctx.f[%u]", b), fc = Fmt("ctx.f[%u]", c);
        auto dres = [&](const std::string& e) {
            Emit(o, "ctx.f[%u] = %s;", d, e.c_str());
            frec();
        };
        switch (XO5(raw)) {
        case 18: dres(fa + " / " + fb); return true;
        case 20: dres(fa + " - " + fb); return true;
        case 21: dres(fa + " + " + fb); return true;
        case 23: dres("ppc_fsel(" + fa + ", " + fc + ", " + fb + ")"); return true;
        case 25: dres(fa + " * " + fc); return true;
        case 26: dres("ppc_frsqrte(" + fb + ")"); return true;
        case 28: dres("std::fma(" + fa + ", " + fc + ", -" + fb + ")"); return true;
        case 29: dres("std::fma(" + fa + ", " + fc + ", " + fb + ")"); return true;
        case 30: dres("-std::fma(" + fa + ", " + fc + ", -" + fb + ")"); return true;
        case 31: dres("-std::fma(" + fa + ", " + fc + ", " + fb + ")"); return true;
        }
        switch (XO10(raw)) {
        case 0:
        case 32:
            Emit(o, "ctx.cr[%u].compare_f(ctx.f[%u], ctx.f[%u]);", CRFD(raw), a, b);
            return true;
        case 12: single_result(fb); return true;
        case 14: dres("ppc_fctiw(" + fb + ", false)"); return true;
        case 15: dres("ppc_fctiw(" + fb + ", true)"); return true;
        case 38: Emit(o, "ctx.fpscr |= 0x%Xu;", 0x80000000u >> d); frec(); return true;
        case 70: Emit(o, "ctx.fpscr &= ~0x%Xu;", 0x80000000u >> d); frec(); return true;
        case 40: dres("-" + fb); return true;
        case 64:
            Emit(o, "ctx.cr[%u].set((ctx.fpscr >> (28 - 4 * %u)) & 0xF);", CRFD(raw), CRFS(raw));
            return true;
        case 72: dres(fb); return true;
        case 134: {
            const uint32_t field = CRFD(raw), imm = (raw >> 12) & 0xF;
            Emit(o, "ctx.fpscr = (ctx.fpscr & ~0x%Xu) | 0x%Xu;", 0xF0000000u >> (4 * field),
                 (imm << 28) >> (4 * field));
            frec();
            return true;
        }
        case 136: dres("-std::fabs(" + fb + ")"); return true;
        case 264: dres("std::fabs(" + fb + ")"); return true;
        case 583: Emit(o, "ctx.f[%u] = ppc_bits_f64((uint64_t)ctx.fpscr);", d); frec(); return true;
        case 711: {
            const uint32_t fm = (raw >> 17) & 0xFF;
            uint32_t mask = 0;
            for (int i = 0; i < 8; i++)
                if (fm & (0x80 >> i))
                    mask |= 0xF0000000u >> (4 * i);
            Emit(o, "ctx.fpscr = (ctx.fpscr & ~0x%Xu) | ((uint32_t)ppc_f64_bits(ctx.f[%u]) & 0x%Xu);", mask, b, mask);
            frec();
            return true;
        }
        }
        return false;
    }
    default:
        return false;
    }

    if (op == 4) {
        const std::string a0 = Fmt("ctx.f[%u]", a), a1 = Fmt("ctx.ps1[%u]", a);
        const std::string b0 = Fmt("ctx.f[%u]", b), b1 = Fmt("ctx.ps1[%u]", b);
        const std::string c0 = Fmt("ctx.f[%u]", c), c1 = Fmt("ctx.ps1[%u]", c);
        switch (XO5(raw)) {
        case 10: ps_result(a0 + " + " + b1, c1); return true;                            // ps_sum0
        case 11: ps_result(c0, a0 + " + " + b1); return true;                            // ps_sum1
        case 12: ps_result(a0 + " * " + c0, a1 + " * " + c0); return true;               // ps_muls0
        case 13: ps_result(a0 + " * " + c1, a1 + " * " + c1); return true;               // ps_muls1
        case 14: ps_result("std::fma(" + a0 + ", " + c0 + ", " + b0 + ")", "std::fma(" + a1 + ", " + c0 + ", " + b1 + ")"); return true;
        case 15: ps_result("std::fma(" + a0 + ", " + c1 + ", " + b0 + ")", "std::fma(" + a1 + ", " + c1 + ", " + b1 + ")"); return true;
        case 18: ps_result(a0 + " / " + b0, a1 + " / " + b1); return true;
        case 20: ps_result(a0 + " - " + b0, a1 + " - " + b1); return true;
        case 21: ps_result(a0 + " + " + b0, a1 + " + " + b1); return true;
        case 23: ps_result("ppc_fsel(" + a0 + ", " + c0 + ", " + b0 + ")", "ppc_fsel(" + a1 + ", " + c1 + ", " + b1 + ")"); return true;
        case 24: ps_result("ppc_fres(" + b0 + ")", "ppc_fres(" + b1 + ")"); return true;
        case 25: ps_result(a0 + " * " + c0, a1 + " * " + c1); return true;
        case 26: ps_result("ppc_frsqrte(" + b0 + ")", "ppc_frsqrte(" + b1 + ")"); return true;
        case 28: ps_result("std::fma(" + a0 + ", " + c0 + ", -" + b0 + ")", "std::fma(" + a1 + ", " + c1 + ", -" + b1 + ")"); return true;
        case 29: ps_result("std::fma(" + a0 + ", " + c0 + ", " + b0 + ")", "std::fma(" + a1 + ", " + c1 + ", " + b1 + ")"); return true;
        case 30: ps_result("-std::fma(" + a0 + ", " + c0 + ", -" + b0 + ")", "-std::fma(" + a1 + ", " + c1 + ", -" + b1 + ")"); return true;
        case 31: ps_result("-std::fma(" + a0 + ", " + c0 + ", " + b0 + ")", "-std::fma(" + a1 + ", " + c1 + ", " + b1 + ")"); return true;
        }
        const uint32_t xo6 = (raw >> 1) & 0x3F;
        if (xo6 == 6 || xo6 == 7 || xo6 == 38 || xo6 == 39) {
            const uint32_t w = (raw >> 10) & 1, i = (raw >> 7) & 7;
            const bool st = xo6 & 1, upd = xo6 >= 38;
            Emit(o, "{ uint32_t ea = %s; ppc_psq_%s(ctx, base, %u, ea, %u, %u);%s }", ea_x.c_str(),
                 st ? "store" : "load", d, w, i, upd ? Fmt(" ctx.r[%u] = ea;", a).c_str() : "");
            return true;
        }
        switch (XO10(raw)) {
        case 0:
        case 32: Emit(o, "ctx.cr[%u].compare_f(%s, %s);", CRFD(raw), a0.c_str(), b0.c_str()); return true;
        case 64:
        case 96: Emit(o, "ctx.cr[%u].compare_f(%s, %s);", CRFD(raw), a1.c_str(), b1.c_str()); return true;
        case 40: Emit(o, "ctx.f[%u] = -%s; ctx.ps1[%u] = -%s;", d, b0.c_str(), d, b1.c_str()); frec(); return true;
        case 72: Emit(o, "{ double v0 = %s, v1 = %s; ctx.f[%u] = v0; ctx.ps1[%u] = v1; }", b0.c_str(), b1.c_str(), d, d); frec(); return true;
        case 136: Emit(o, "ctx.f[%u] = -std::fabs(%s); ctx.ps1[%u] = -std::fabs(%s);", d, b0.c_str(), d, b1.c_str()); frec(); return true;
        case 264: Emit(o, "ctx.f[%u] = std::fabs(%s); ctx.ps1[%u] = std::fabs(%s);", d, b0.c_str(), d, b1.c_str()); frec(); return true;
        case 528: ps_result(a0, b0); return true;
        case 560: ps_result(a0, b1); return true;
        case 592: ps_result(a1, b0); return true;
        case 624: ps_result(a1, b1); return true;
        case 1014: Emit(o, "ppc_dcbz_l(base, (%s) & ~31u);", ea_x.c_str()); return true;
        }
        return false;
    }

    // Opcode 31.
    const uint32_t xo = XO10(raw);
    const std::string rs = Fmt("ctx.r[%u]", d), ra = Fmt("ctx.r[%u]", a), rb = Fmt("ctx.r[%u]", b);
    switch (xo) {
    case 0:
        Emit(o, "ctx.cr[%u].compare<int32_t>((int32_t)ctx.r[%u], (int32_t)ctx.r[%u], ctx.xer_so);", CRFD(raw), a, b);
        return true;
    case 32:
        Emit(o, "ctx.cr[%u].compare<uint32_t>(ctx.r[%u], ctx.r[%u], ctx.xer_so);", CRFD(raw), a, b);
        return true;
    case 4: {
        std::string cond;
        auto add = [&](const std::string& cc) { cond = cond.empty() ? cc : cond + " || " + cc; };
        if (d & 16) add(Fmt("(int32_t)%s < (int32_t)%s", ra.c_str(), rb.c_str()));
        if (d & 8) add(Fmt("(int32_t)%s > (int32_t)%s", ra.c_str(), rb.c_str()));
        if (d & 4) add(Fmt("%s == %s", ra.c_str(), rb.c_str()));
        if (d & 2) add(Fmt("%s < %s", ra.c_str(), rb.c_str()));
        if (d & 1) add(Fmt("%s > %s", ra.c_str(), rb.c_str()));
        if (!cond.empty())
            Emit(o, "if (%s) ppc_trap(ctx, base, 0x%Xu);", cond.c_str(), pc);
        return true;
    }
    case 19: Emit(o, "ctx.r[%u] = ctx.get_cr();", d); return true;
    case 144: {
        const uint32_t crm = (raw >> 12) & 0xFF;
        for (int i = 0; i < 8; i++)
            if (crm & (0x80 >> i))
                Emit(o, "ctx.set_crf(%d, ctx.r[%u]);", i, d);
        return true;
    }
    case 512:
        Emit(o, "ctx.cr[%u].lt = ctx.xer_so; ctx.cr[%u].gt = ctx.xer_ov; ctx.cr[%u].eq = ctx.xer_ca; ctx.cr[%u].so = 0; ctx.xer_so = ctx.xer_ov = ctx.xer_ca = 0;",
             CRFD(raw), CRFD(raw), CRFD(raw), CRFD(raw));
        return true;
    case 20:
        Emit(o, "{ uint32_t ea = %s; ctx.reserve = 1; ctx.reserve_addr = ea; ctx.r[%u] = ppc_ld32(base, ea); }", ea_x.c_str(), d);
        return true;
    case 150:
        Emit(o, "{ uint32_t ea = %s; bool ok = ctx.reserve && ctx.reserve_addr == ea; if (ok) ppc_st32(base, ea, ctx.r[%u]); ctx.reserve = 0; ctx.cr[0].lt = 0; ctx.cr[0].gt = 0; ctx.cr[0].eq = ok; ctx.cr[0].so = ctx.xer_so; }",
             ea_x.c_str(), d);
        return true;
    case 23: load("ppc_ld32", "", false, true); return true;
    case 55: load("ppc_ld32", "", true, true); return true;
    case 87: load("ppc_ld8", "(uint32_t)", false, true); return true;
    case 119: load("ppc_ld8", "(uint32_t)", true, true); return true;
    case 279: load("ppc_ld16", "(uint32_t)", false, true); return true;
    case 311: load("ppc_ld16", "(uint32_t)", true, true); return true;
    case 343: load("ppc_ld16", "(uint32_t)(int32_t)(int16_t)", false, true); return true;
    case 375: load("ppc_ld16", "(uint32_t)(int32_t)(int16_t)", true, true); return true;
    case 534: load("ppc_ld32", "PPC_BSWAP32", false, true); return true;
    case 790: load("ppc_ld16", "(uint32_t)PPC_BSWAP16", false, true); return true;
    case 151: store("ppc_st32", "", false, true); return true;
    case 183: store("ppc_st32", "", true, true); return true;
    case 215: store("ppc_st8", "(uint8_t)", false, true); return true;
    case 247: store("ppc_st8", "(uint8_t)", true, true); return true;
    case 407: store("ppc_st16", "(uint16_t)", false, true); return true;
    case 439: store("ppc_st16", "(uint16_t)", true, true); return true;
    case 662: Emit(o, "ppc_st32(base, %s, PPC_BSWAP32(ctx.r[%u]));", ea_x.c_str(), d); return true;
    case 918: Emit(o, "ppc_st16(base, %s, PPC_BSWAP16((uint16_t)ctx.r[%u]));", ea_x.c_str(), d); return true;
    case 535: fload(true, false, true); return true;
    case 567: fload(true, true, true); return true;
    case 599: fload(false, false, true); return true;
    case 631: fload(false, true, true); return true;
    case 663: fstore(0, false, true); return true;
    case 695: fstore(0, true, true); return true;
    case 727: fstore(1, false, true); return true;
    case 759: fstore(1, true, true); return true;
    case 983: fstore(2, false, true); return true;
    case 597: Emit(o, "ppc_lsw(ctx, base, %u, %s, %u);", d, Ra0(a).c_str(), b ? b : 32); return true;
    case 533: Emit(o, "ppc_lsw(ctx, base, %u, %s, ctx.xer_bytes);", d, ea_x.c_str()); return true;
    case 725: Emit(o, "ppc_stsw(ctx, base, %u, %s, %u);", d, Ra0(a).c_str(), b ? b : 32); return true;
    case 661: Emit(o, "ppc_stsw(ctx, base, %u, %s, ctx.xer_bytes);", d, ea_x.c_str()); return true;
    case 24:
        Emit(o, "ctx.r[%u] = (ctx.r[%u] & 0x20) ? 0u : (ctx.r[%u] << (ctx.r[%u] & 31));", a, b, d, b);
        rec(a);
        return true;
    case 536:
        Emit(o, "ctx.r[%u] = (ctx.r[%u] & 0x20) ? 0u : (ctx.r[%u] >> (ctx.r[%u] & 31));", a, b, d, b);
        rec(a);
        return true;
    case 792: Emit(o, "ctx.r[%u] = ppc_sraw(ctx.r[%u], ctx.r[%u], &ctx.xer_ca);", a, d, b); rec(a); return true;
    case 824: Emit(o, "ctx.r[%u] = ppc_sraw(ctx.r[%u], %u, &ctx.xer_ca);", a, d, b); rec(a); return true;
    case 26: Emit(o, "ctx.r[%u] = ppc_cntlzw(ctx.r[%u]);", a, d); rec(a); return true;
    case 28: Emit(o, "ctx.r[%u] = %s & %s;", a, rs.c_str(), rb.c_str()); rec(a); return true;
    case 60: Emit(o, "ctx.r[%u] = %s & ~%s;", a, rs.c_str(), rb.c_str()); rec(a); return true;
    case 124: Emit(o, "ctx.r[%u] = ~(%s | %s);", a, rs.c_str(), rb.c_str()); rec(a); return true;
    case 284: Emit(o, "ctx.r[%u] = ~(%s ^ %s);", a, rs.c_str(), rb.c_str()); rec(a); return true;
    case 316: Emit(o, "ctx.r[%u] = %s ^ %s;", a, rs.c_str(), rb.c_str()); rec(a); return true;
    case 412: Emit(o, "ctx.r[%u] = %s | ~%s;", a, rs.c_str(), rb.c_str()); rec(a); return true;
    case 444: Emit(o, "ctx.r[%u] = %s | %s;", a, rs.c_str(), rb.c_str()); rec(a); return true;
    case 476: Emit(o, "ctx.r[%u] = ~(%s & %s);", a, rs.c_str(), rb.c_str()); rec(a); return true;
    case 922: Emit(o, "ctx.r[%u] = (uint32_t)(int32_t)(int16_t)%s;", a, rs.c_str()); rec(a); return true;
    case 954: Emit(o, "ctx.r[%u] = (uint32_t)(int32_t)(int8_t)%s;", a, rs.c_str()); rec(a); return true;
    case 83: Emit(o, "ctx.r[%u] = ctx.msr;", d); return true;
    case 146: Emit(o, "ppc_mtmsr(ctx, base, ctx.r[%u], 0x%Xu);", d, pc + 4); return true;
    case 210:
    case 242: return true;  // mtsr / mtsrin
    case 595:
    case 659: Emit(o, "ctx.r[%u] = 0;", d); return true;  // mfsr / mfsrin
    case 339: {
        const uint32_t spr = SPR(raw);
        if (spr == 8) Emit(o, "ctx.r[%u] = ctx.lr;", d);
        else if (spr == 9) Emit(o, "ctx.r[%u] = ctx.ctr;", d);
        else if (spr == 1) Emit(o, "ctx.r[%u] = ctx.get_xer();", d);
        else if (spr >= 912 && spr <= 919) Emit(o, "ctx.r[%u] = ctx.gqr[%u];", d, spr - 912);
        else Emit(o, "ctx.r[%u] = ppc_mfspr(ctx, %u);", d, spr);
        return true;
    }
    case 467: {
        const uint32_t spr = SPR(raw);
        if (spr == 8) Emit(o, "ctx.lr = ctx.r[%u];", d);
        else if (spr == 9) Emit(o, "ctx.ctr = ctx.r[%u];", d);
        else if (spr == 1) Emit(o, "ctx.set_xer(ctx.r[%u]);", d);
        else if (spr >= 912 && spr <= 919) Emit(o, "ctx.gqr[%u] = ctx.r[%u];", spr - 912, d);
        else Emit(o, "ppc_mtspr(ctx, base, %u, ctx.r[%u]);", spr, d);
        return true;
    }
    case 371: Emit(o, "ctx.r[%u] = ppc_mftb(ctx, %u);", d, SPR(raw)); return true;
    case 54:
    case 86:
    case 246:
    case 278:
    case 982:
        return true;  // dcbst, dcbf, dcbtst, dcbt, icbi
    case 470: Emit(o, "ppc_cache_op(base, 0, %s);", ea_x.c_str()); return true;  // dcbi
    case 1014: Emit(o, "ppc_dcbz(base, (%s) & ~31u);", ea_x.c_str()); return true;
    case 598:
    case 854:
    case 306:
    case 566:
        return true;  // sync, eieio, tlbie, tlbsync
    case 310: Emit(o, "ctx.r[%u] = ppc_ld32(base, %s);", d, ea_x.c_str()); return true;  // eciwx
    case 438: Emit(o, "ppc_st32(base, %s, ctx.r[%u]);", ea_x.c_str(), d); return true;  // ecowx
    }

    // XO-form arithmetic (OE in bit 10).
    switch (XO9(raw)) {
    case 266:  // add
        Emit(o, "{ uint32_t x = ctx.r[%u], y = ctx.r[%u]; ctx.r[%u] = x + y;", a, b, d);
        if (OE(raw)) Emit(o, "ctx.xer_ov = (((x ^ ctx.r[%u]) & (y ^ ctx.r[%u])) >> 31); ctx.xer_so |= ctx.xer_ov;", d, d);
        o += "\t}\n";
        rec(d);
        return true;
    case 10:  // addc
        Emit(o, "{ uint32_t x = ctx.r[%u], y = ctx.r[%u]; ctx.r[%u] = ppc_add_ca(x, y, &ctx.xer_ca);", a, b, d);
        set_ov_add("x", "y");
        o += "\t}\n";
        rec(d);
        return true;
    case 138:  // adde
        Emit(o, "{ uint32_t x = ctx.r[%u], y = ctx.r[%u]; ctx.r[%u] = ppc_adde(x, y, &ctx.xer_ca);", a, b, d);
        set_ov_add("x", "y");
        o += "\t}\n";
        rec(d);
        return true;
    case 202:  // addze
        Emit(o, "{ uint32_t x = ctx.r[%u], y = 0; ctx.r[%u] = ppc_adde(x, y, &ctx.xer_ca);", a, d);
        set_ov_add("x", "y");
        o += "\t}\n";
        rec(d);
        return true;
    case 234:  // addme
        Emit(o, "{ uint32_t x = ctx.r[%u], y = 0xFFFFFFFFu; ctx.r[%u] = ppc_adde(x, y, &ctx.xer_ca);", a, d);
        set_ov_add("x", "y");
        o += "\t}\n";
        rec(d);
        return true;
    case 40:  // subf
        Emit(o, "{ uint32_t x = ~ctx.r[%u], y = ctx.r[%u]; ctx.r[%u] = y - ctx.r[%u];", a, b, d, a);
        set_ov_add("x", "y");
        o += "\t}\n";
        rec(d);
        return true;
    case 8:  // subfc
        Emit(o, "{ uint32_t x = ~ctx.r[%u], y = ctx.r[%u]; ctx.xer_ca = 1; ctx.r[%u] = ppc_adde(x, y, &ctx.xer_ca);", a, b, d);
        set_ov_add("x", "y");
        o += "\t}\n";
        rec(d);
        return true;
    case 136:  // subfe
        Emit(o, "{ uint32_t x = ~ctx.r[%u], y = ctx.r[%u]; ctx.r[%u] = ppc_adde(x, y, &ctx.xer_ca);", a, b, d);
        set_ov_add("x", "y");
        o += "\t}\n";
        rec(d);
        return true;
    case 200:  // subfze
        Emit(o, "{ uint32_t x = ~ctx.r[%u], y = 0; ctx.r[%u] = ppc_adde(x, y, &ctx.xer_ca);", a, d);
        set_ov_add("x", "y");
        o += "\t}\n";
        rec(d);
        return true;
    case 232:  // subfme
        Emit(o, "{ uint32_t x = ~ctx.r[%u], y = 0xFFFFFFFFu; ctx.r[%u] = ppc_adde(x, y, &ctx.xer_ca);", a, d);
        set_ov_add("x", "y");
        o += "\t}\n";
        rec(d);
        return true;
    case 104:  // neg
        Emit(o, "ctx.r[%u] = 0u - ctx.r[%u];", d, a);
        if (OE(raw)) Emit(o, "ctx.xer_ov = ctx.r[%u] == 0x80000000u; ctx.xer_so |= ctx.xer_ov;", d);
        rec(d);
        return true;
    case 235:  // mullw
        Emit(o, "{ int64_t p = (int64_t)(int32_t)ctx.r[%u] * (int32_t)ctx.r[%u]; ctx.r[%u] = (uint32_t)p;", a, b, d);
        if (OE(raw)) Emit(o, "ctx.xer_ov = p != (int64_t)(int32_t)p; ctx.xer_so |= ctx.xer_ov;");
        o += "\t}\n";
        rec(d);
        return true;
    case 75:  // mulhw
        Emit(o, "ctx.r[%u] = (uint32_t)(((int64_t)(int32_t)ctx.r[%u] * (int32_t)ctx.r[%u]) >> 32);", d, a, b);
        rec(d);
        return true;
    case 11:  // mulhwu
        Emit(o, "ctx.r[%u] = (uint32_t)(((uint64_t)ctx.r[%u] * ctx.r[%u]) >> 32);", d, a, b);
        rec(d);
        return true;
    case 491:  // divw
        if (OE(raw))
            Emit(o, "ctx.xer_ov = ctx.r[%u] == 0 || (ctx.r[%u] == 0x80000000u && ctx.r[%u] == 0xFFFFFFFFu); ctx.xer_so |= ctx.xer_ov;", b, a, b);
        Emit(o, "ctx.r[%u] = ppc_divw(ctx.r[%u], ctx.r[%u]);", d, a, b);
        rec(d);
        return true;
    case 459:  // divwu
        if (OE(raw)) Emit(o, "ctx.xer_ov = ctx.r[%u] == 0; ctx.xer_so |= ctx.xer_ov;", b);
        Emit(o, "ctx.r[%u] = ppc_divwu(ctx.r[%u], ctx.r[%u]);", d, a, b);
        rec(d);
        return true;
    }
    return false;
}

std::string Emitter::EmitFunction(const Function& f) {
    std::string o;
    o.reserve((f.end - f.start) * 24);
    o += Fmt("// %08X-%08X %s\n", f.start, f.end, f.name.c_str());
    if (!f.name.empty() && config_.wraps.count(f.name)) {
        // Native wrapper around the recompiled body (code before and after it). Declared here,
        // not in the shared header, so adding one only rebuilds this unit.
        o += Fmt("void wrap_%s(PPCContext& ctx, uint8_t* base);\n", f.name.c_str());
        o += Fmt("PPC_FUNC(%s) {\n\twrap_%s(ctx, base);\n}\n", FuncName(f.start).c_str(), f.name.c_str());
        o += Fmt("PPC_FUNC(%s_orig) {\n", FuncName(f.start).c_str());
    } else {
        o += Fmt("PPC_FUNC(%s) {\n", FuncName(f.start).c_str());
    }

    if (!f.name.empty() && config_.hle.count(f.name)) {
        o += Fmt("\thle_%s(ctx, base);\n}\n\n", f.name.c_str());
        return o;
    }
    if (!f.name.empty() && config_.hooks.count(f.name))
        o += Fmt("\thook_%s(ctx, base);\n", f.name.c_str());

    bool ends_in_transfer = false;
    const uint32_t emit_end = f.emit_end ? f.emit_end : f.end;
    for (uint32_t pc = f.start; pc < emit_end; pc += 4) {
        uint32_t raw = 0;
        dol_.Read32(pc, &raw);
        if (f.labels.count(pc))
            o += Fmt("loc_%08X:\n", pc);
        int patch = -1;
        for (size_t i = 0; i < config_.patches.size(); ++i)
            if (config_.patches[i].first == pc)
                patch = int(i);
        if (patch >= 0) {
            o += Fmt("\tif (g_ppc_patch_on[%d]) {\n", patch);
            if (!EmitInstruction(f, pc, config_.patches[size_t(patch)].second, o)) {
                ++unhandled_;
                Emit(o, "ppc_illegal(ctx, base, 0x%Xu, 0x%08Xu); return;", pc, config_.patches[size_t(patch)].second);
            }
            o += "\t} else {\n";
        }
        if (!EmitInstruction(f, pc, raw, o)) {
            ++unhandled_;
            Emit(o, "ppc_illegal(ctx, base, 0x%Xu, 0x%08Xu); return;", pc, raw);
        }
        if (patch >= 0)
            o += "\t}\n";
        // Unconditional transfers that never fall through.
        const uint32_t op = OPCD(raw);
        const bool uncond_b = op == 18 && !(raw & 1);
        const bool uncond_bclr = op == 19 && XO10(raw) == 16 && (RD(raw) & 0x14) == 0x14 && !(raw & 1);
        const bool uncond_bcctr = op == 19 && XO10(raw) == 528 && (RD(raw) & 0x14) == 0x14 && !(raw & 1);
        const bool uncond_bc = op == 16 && (RD(raw) & 0x14) == 0x14 && !(raw & 1);
        ends_in_transfer = uncond_b || uncond_bclr || uncond_bcctr || uncond_bc ||
                           (op == 19 && XO10(raw) == 50);
    }
    if (!ends_in_transfer) {
        // Falls through into the next function.
        if (analysis_.FindStart(emit_end))
            o += Fmt("\t%s(ctx, base);\n", FuncName(emit_end).c_str());
        else
            o += Fmt("\tppc_unresolved_jump(ctx, base, 0x%Xu, 0x%Xu);\n", emit_end - 4, emit_end);
    }
    o += "}\n\n";
    return o;
}

}  // namespace hr
