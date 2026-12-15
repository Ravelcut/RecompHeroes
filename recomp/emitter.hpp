// HeroesRecomp - Gekko PowerPC -> C++ code emitter.
#pragma once

#include "analysis.hpp"

#include <set>
#include <string>
#include <vector>

namespace hr {

struct RecompConfig {
    std::set<std::string> hle;    // body replaced by hle_<name>(ctx, base)
    std::set<std::string> hooks;  // hook_<name>(ctx, base) runs before the original body
    std::set<std::string> wraps;  // wrap_<name>(ctx, base) replaces the entry; original body is <sub>_orig
    std::vector<std::string> rels;  // relocatable modules (files/<name>.rel) to recompile
    // [patch] "ADDR WORD": the instruction at ADDR runs as WORD while g_ppc_patch_on[i] is set at
    // run time (i = the line's order), as the original otherwise. A patched branch must target a
    // label the function already has.
    std::vector<std::pair<uint32_t, uint32_t>> patches;
};

std::string FuncName(uint32_t address);

class Emitter {
public:
    Emitter(const Dol& dol, const Analysis& analysis, const RecompConfig& config)
        : dol_(dol), analysis_(analysis), config_(config) {}

    std::string EmitFunction(const Function& f);
    void set_external(const Analysis* external) { external_ = external; }
    uint64_t unhandled() const { return unhandled_; }
    const std::vector<std::string>& warnings() const { return warnings_; }

private:
    bool EmitInstruction(const Function& f, uint32_t pc, uint32_t raw, std::string& o);
    bool EmitBranch(const Function& f, uint32_t pc, uint32_t raw, std::string& o);
    void EmitJump(const Function& f, uint32_t pc, uint32_t target, std::string& o);
    void EmitCall(uint32_t pc, uint32_t target, std::string& o);

    const Dol& dol_;
    const Analysis& analysis_;
    const RecompConfig& config_;
    const Analysis* external_ = nullptr;
    uint64_t unhandled_ = 0;
    std::vector<std::string> warnings_;
};

}  // namespace hr
