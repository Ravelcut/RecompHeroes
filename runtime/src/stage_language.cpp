// Game language changed inside a stage: its HUD / pause art (game_disp<team><lang>.one, loaded
// with the stage) is drawn in the new language at once. Every language's file has the same
// textures (names, sizes, formats), so the texture hook swaps each one of the stage's language
// for the same-named one of the new language (by the hash of its texels, as the HD words); the HD
// words of the new language then go over it. The stage's hint texts are reloaded too, between
// hints. Undone when the stage is left or its HUD is loaded again (it then loads the new files).
// Notas: docs/notas_codigo.md#options_hex-game-language
#include "disc_assets.h"
#include "bytes.h"
#include "ppc_recomp_shared.h"
#include "runtime.h"

#include <xxhash.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace gxruntime::gxcore {
extern std::atomic_uint g_texture_replace_generation;
}

namespace sh {
namespace {
const char kLangFile[5] = {'E', 'G', 'F', 'S', 'I'};  // ours: 0 en, 1 de, 2 fr, 3 es, 4 it
const char* const kTeams[5] = {"", "C", "D", "R", "2"};

struct Swap {
    uint64_t hash = 0;  // the new texture's texels (for its HD word)
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;
};
using SwapMap = std::map<uint64_t, Swap>;  // stage language's texel hash -> new language's texture

std::mutex g_mu;
std::shared_ptr<const SwapMap> g_map;  // under g_mu (read by the texture hook)
std::atomic<int> g_built_for{-1};      // new language of the map in g_map (-1 none)
int g_stage_lang = -1;                 // language of the HUD the stage loaded
int g_building = -1;
int g_session = -1;                    // the language chosen now (the one the byte has)

// Names of the textures in a TXD.
std::vector<std::string> TxdNames(const std::vector<uint8_t>& t) {
    std::vector<std::string> names;
    auto walk = [&](auto&& self, size_t p, size_t end, int depth) -> void {
        while (p + 12 <= end) {
            const uint32_t type = Le32(&t[p]), size = Le32(&t[p + 4]);
            const size_t body = p + 12;
            if (body + size > end)
                return;
            if (type == 0x16u || type == 0x15u)
                self(self, body, body + size, depth + 1);
            else if (type == 1u && depth == 2 && size > 0x6C && t[body + 3] == 6u)
                names.emplace_back((const char*)&t[body + 0x18], strnlen((const char*)&t[body + 0x18], 32));
            p = body + size;
        }
    };
    walk(walk, 0, t.size(), 0);
    return names;
}

bool HudTxd(int lang, const char* team, std::vector<uint8_t>& txd) {
    const std::string name = std::string("game_disp") + team + kLangFile[lang] + ".one";
    return disc::OneFile(disc::ReadAll(g_game_dir / "files" / name), "GAME_DISP.TXD", txd);
}

void Build(int from, int to) {
    auto map = std::make_shared<SwapMap>();
    for (const char* team : kTeams) {
        std::vector<uint8_t> a, b;
        if (!HudTxd(from, team, a) || !HudTxd(to, team, b))
            continue;
        for (const std::string& n : TxdNames(a)) {
            disc::Tex ta, tb;
            std::vector<uint8_t> xa, xb;
            if (!disc::TxdTexels(a, n.c_str(), ta, xa) || !disc::TxdTexels(b, n.c_str(), tb, xb) || xa == xb ||
                ta.w != tb.w || ta.h != tb.h || tb.rgba.empty())
                continue;
            Swap s;
            s.hash = XXH3_64bits(xb.data(), xb.size());
            s.w = tb.w, s.h = tb.h;
            s.rgba = std::move(tb.rgba);
            map->emplace(XXH3_64bits(xa.data(), xa.size()), std::move(s));
        }
    }
    Log("idioma en fase: %zu texturas del HUD %c -> %c", map->size(), kLangFile[from], kLangFile[to]);
    {
        std::lock_guard lk(g_mu);
        g_map = std::move(map);
    }
    g_built_for.store(to, std::memory_order_release);
}

void Clear() {
    bool had = false;
    {
        std::lock_guard lk(g_mu);
        had = g_map != nullptr;
        g_map.reset();
    }
    g_built_for.store(-1, std::memory_order_release);
    if (had)
        ++gxruntime::gxcore::g_texture_replace_generation;
}

// The stage's hint texts (font/hint<stage><lang>.bin) loaded again in the language byte's language:
// the task is replaced (fn_80110C18 / fn_80110C38, as the menus do) while no hint is on.
bool ReloadHints(PPCContext& ctx, uint8_t* base) {
    const uint32_t task = Read32(0x8042C610u);
    if (!IsGuestRam(task, 0x84u))
        return true;  // none in this stage
    if (Read32(task + 0x2Cu) != 0u || Read32(task + 0x58u) != 0xFFFFFFFFu)
        return false;  // a hint is on: later
    const PPCContext saved = ctx;
    ctx.r[1] = saved.r[1] - 0x40u;
    Write32(ctx.r[1], saved.r[1]);
    ::sub_80110C18(ctx, base);
    ::sub_80110C38(ctx, base);
    ctx = saved;
    Log("idioma en fase: pistas recargadas");
    return true;
}
}  // namespace

// wrap_fn_800C731C: the stage HUD was loaded, in the language byte's language.
void StageHudLoaded() {
    g_stage_lang = g_session >= 0 ? g_session : std::clamp(g_settings.language, 0, 4);
    g_building = -1;
    Clear();
}

// Every frame (SyncGameLanguage). Returns the language the stage's HUD now shows.
int StageLanguageFrame(PPCContext& ctx, uint8_t* base, int session, bool in_stage, bool changed) {
    static bool hints = false;
    g_session = session;
    if (!in_stage) {
        g_stage_lang = -1, g_building = -1, hints = false;
        Clear();
        return session;
    }
    if (g_stage_lang < 0)
        g_stage_lang = session;  // entered before any HUD load was seen
    if (changed)
        hints = true;
    const uint32_t action = Read32(0x8029C31Cu);  // ACTION mode: 5 play, 6 pause
    if (hints && (action == 5u || action == 6u) && ReloadHints(ctx, base))
        hints = false;
    if (session == g_stage_lang) {
        if (g_built_for.load(std::memory_order_acquire) >= 0) {
            g_building = -1;
            Clear();
        }
        return session;
    }
    const int built = g_built_for.load(std::memory_order_acquire);
    if (built == session)
        return session;
    if (g_building != session) {
        g_building = session;
        std::thread(Build, g_stage_lang, session).detach();
        return built >= 0 ? built : g_stage_lang;
    }
    return built >= 0 ? built : g_stage_lang;
}

// Texture hook (button_icons.cpp ReplaceEditable): a texture of the stage's HUD language drawn as
// the new language's one, with its HD word when there is one.
bool StageLangReplace(uint64_t hash, uint32_t w, uint32_t h, std::vector<uint8_t>& out, uint32_t& out_w,
                      uint32_t& out_h) {
    if (g_built_for.load(std::memory_order_acquire) < 0)
        return false;
    std::shared_ptr<const SwapMap> map;
    {
        std::lock_guard lk(g_mu);
        map = g_map;
    }
    if (!map)
        return false;
    const auto it = map->find(hash);
    if (it == map->end() || it->second.w != w || it->second.h != h)
        return false;
    const Swap& s = it->second;
    if (MenuWordsReplace(s.hash, w, h, s.rgba.data(), out, out_w, out_h))
        return true;
    out = s.rgba, out_w = w, out_h = h;
    return true;
}
}  // namespace sh
