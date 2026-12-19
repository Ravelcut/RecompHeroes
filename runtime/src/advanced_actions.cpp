// Controles > Acciones avanzadas: optional split of GameCube B (Action) into three independent
// bindings — Attack / Default Action, Light Speed Dash, and Grab Lever / Switch — routed by
// guest return address (ctx.lr) inside the five DOL Action-B input helpers.
// Notas: docs/notas_codigo.md#advanced_actions
#include "ppc_recomp_shared.h"
#include "runtime.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>

extern "C" {
bool PADIsInputBlocked();
bool PADIsNativeButtonPressed(uint32_t port, uint32_t nativeButton);
}

namespace {

constexpr uint32_t kPadNativeInvalid = 0xFFFFFFFFu;
constexpr uint32_t kPadNativeTriggerLeft = 0x100u;
constexpr uint32_t kPadNativeTriggerRight = 0x101u;

enum AdvAct : int {
    kActAttack = 0,
    kActLightDash = 1,
    kActGrab = 2,
    kActCount = 3,
};

constexpr std::pair<uint32_t, const char*> kNative[] = {
    {SDL_GAMEPAD_BUTTON_SOUTH, "south"},          {SDL_GAMEPAD_BUTTON_EAST, "east"},
    {SDL_GAMEPAD_BUTTON_WEST, "west"},            {SDL_GAMEPAD_BUTTON_NORTH, "north"},
    {SDL_GAMEPAD_BUTTON_BACK, "back"},            {SDL_GAMEPAD_BUTTON_START, "start"},
    {SDL_GAMEPAD_BUTTON_LEFT_STICK, "lstick"},    {SDL_GAMEPAD_BUTTON_RIGHT_STICK, "rstick"},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, "lb"},     {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, "rb"},
    {SDL_GAMEPAD_BUTTON_DPAD_UP, "dup"},          {SDL_GAMEPAD_BUTTON_DPAD_DOWN, "ddown"},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT, "dleft"},      {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, "dright"},
    {SDL_GAMEPAD_BUTTON_MISC1, "misc1"},          {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, "rpaddle1"},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, "lpaddle1"}, {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, "rpaddle2"},
    {SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, "lpaddle2"}, {SDL_GAMEPAD_BUTTON_TOUCHPAD, "touchpad"},
    {kPadNativeTriggerLeft, "lt"},                {kPadNativeTriggerRight, "rt"},
    {SDL_GAMEPAD_BUTTON_MISC2, "misc2"},          {SDL_GAMEPAD_BUTTON_MISC3, "misc3"},
    {SDL_GAMEPAD_BUTTON_MISC4, "misc4"},          {SDL_GAMEPAD_BUTTON_MISC5, "misc5"},
    {SDL_GAMEPAD_BUTTON_MISC6, "misc6"},          {kPadNativeInvalid, "none"},
};

constexpr const char* kActionIds[kActCount] = {"attack", "light_dash", "grab"};
constexpr uint32_t kDefaultPad[kActCount] = {
    SDL_GAMEPAD_BUTTON_WEST,
    SDL_GAMEPAD_BUTTON_LEFT_STICK,
    SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
};
constexpr int kDefaultKey[kActCount] = {SDL_SCANCODE_K, -1, -1};

std::mutex g_mu;
std::string g_lastPadIni, g_lastKeyIni;
bool g_syncedOnce = false;
uint32_t g_padBind[kActCount] = {kDefaultPad[0], kDefaultPad[1], kDefaultPad[2]};
int g_keyBind[kActCount] = {kDefaultKey[0], kDefaultKey[1], kDefaultKey[2]};

bool g_prevRetrace[4][kActCount] = {};
bool g_pendingPress[4][kActCount] = {};
bool g_pendingRel[4][kActCount] = {};
bool g_liveHeld[4][kActCount] = {};
bool g_tickPress[4][kActCount] = {};
bool g_tickHeld[4][kActCount] = {};
bool g_tickRel[4][kActCount] = {};
bool g_tickAllowed[4] = {};
std::atomic<uint8_t> g_promptAct[2]{0u, 0u};

std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t'))
        ++a;
    return s.substr(a);
}

template <typename F>
void ParsePairs(const char* text, F&& fn) {
    const std::string s = text != nullptr ? text : "";
    size_t pos = 0;
    while (pos < s.size()) {
        size_t end = s.find('|', pos);
        if (end == std::string::npos)
            end = s.size();
        const std::string item = s.substr(pos, end - pos);
        pos = end + 1;
        const size_t eq = item.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string id = Trim(item.substr(0, eq));
        const std::string val = Trim(item.substr(eq + 1));
        for (int i = 0; i < kActCount; ++i) {
            if (id == kActionIds[i])
                fn(i, val);
        }
    }
}

void SyncBindingsLocked() {
    const char* pad = sh::g_settings.adv_action_pad;
    const char* keys = sh::g_settings.adv_action_keys;
    if (g_syncedOnce && g_lastPadIni == pad && g_lastKeyIni == keys)
        return;

    for (int i = 0; i < kActCount; ++i) {
        g_padBind[i] = kDefaultPad[i];
        g_keyBind[i] = kDefaultKey[i];
    }

    if (pad != nullptr && *pad != '\0') {
        ParsePairs(pad, [](int i, const std::string& val) {
            for (const auto& [code, name] : kNative) {
                if (val == name) {
                    g_padBind[i] = code;
                    break;
                }
            }
        });
    }

    if (keys != nullptr && *keys != '\0') {
        ParsePairs(keys, [](int i, const std::string& val) {
            if (val == "none") {
                g_keyBind[i] = -1;
                return;
            }
            if (val.starts_with("sc:")) {
                int sc = 0;
                const char* end = val.data() + val.size();
                const auto res = std::from_chars(val.data() + 3, end, sc);
                if (res.ec == std::errc{} && res.ptr == end && sc >= 4 && sc < SDL_SCANCODE_COUNT)
                    g_keyBind[i] = sc;
                return;
            }
            const SDL_Scancode sc = SDL_GetScancodeFromName(val.c_str());
            if (sc != SDL_SCANCODE_UNKNOWN)
                g_keyBind[i] = static_cast<int>(sc);
        });
    }

    g_lastPadIni = pad != nullptr ? pad : "";
    g_lastKeyIni = keys != nullptr ? keys : "";
    g_syncedOnce = true;
}

uint32_t ClassifyAction(uint32_t lr) {
    switch (lr) {
    // Light Speed Dash call sites inside Speed action check sub_80081DC4.
    case 0x80082010u:
    case 0x80082188u:
    case 0x80082604u:
    case 0x8008299Cu:
    case 0x80082A04u:
    case 0x80082A84u:
    case 0x80082AECu:
    case 0x80082B50u:
    case 0x80082BB4u:
    case 0x80082C98u:
    case 0x800833B8u:
        return 1u << kActLightDash;

    // Grab lever / switch / pole / pulley interact (Power 0x22, Fly 0x22, Speed 0x22, 0x4C, 0x4D).
    case 0x8006EB3Cu:
    case 0x800784A0u:
    case 0x80084C44u:
    case 0x8008529Cu:
    case 0x80085394u:
        return 1u << kActGrab;

    // Trap / cage mash escape (Enemy trap/cage): accept either Grab or Attack so the player never softlocks.
    case 0x800AA770u:
    case 0x800AA780u:
        return (1u << kActGrab) | (1u << kActAttack);

    default:
        return 1u << kActAttack;
    }
}

int PadPortFromCharSlot(uint8_t* base, int slot) {
    if (slot < 0 || slot >= 8)
        return -1;
    const uint32_t info = ppc_ld32(base, 0x802AD0D0u + static_cast<uint32_t>(slot) * 4u);
    if (info < 0x80000000u || info >= 0x81800000u)
        return -1;
    const int port = static_cast<int8_t>(ppc_ld8(base, info + 0x25Eu));
    return (port >= 0 && port < 4) ? port : -1;
}

enum QueryKind {
    kQueryPress = 0,
    kQueryHeld = 1,
    kQueryRelease = 2,
};

bool SpecialStageActive() {
    const uint32_t stage = sh::Read32(0x8029C310u + 0x34u);
    if (!sh::IsGuestRam(stage, 8u))
        return false;
    const int id = static_cast<int32_t>(sh::Read32(stage + 4u));
    return (id >= 40 && id <= 49) || (id >= 80 && id <= 89);
}

bool ActiveForGameplay() {
    return sh::g_settings.adv_actions && sh::StageLoaded() && !SpecialStageActive();
}

bool IsHumanPort(uint8_t* base, int port) {
    if (port < 0 || port >= 4)
        return false;
    if (port == 0)
        return true;
    const uint32_t ms = ppc_ld32(base, 0x8042C180u);
    return sh::IsGuestRam(ms, 0x20u) && ppc_ld8(base, ms + 0x1Eu) != 0u;
}

int HwPortFromPlayer(uint8_t* base, int player_port) {
    if (player_port < 0 || player_port >= 4)
        return -1;
    const uint32_t hw = ppc_ld32(base, 0x802408F8u + static_cast<uint32_t>(player_port) * 4u);
    return hw < 4u ? static_cast<int>(hw) : player_port;
}

// Matches MakeGameKeyData (0x80014994): GamePeri (GetGamePeriPtr) is zeroed whenever the port is
// disconnected (+0x00 != 1), gameplay input is disabled (+0x18 != 1, e.g. stage/boss intros, Goal Ring,
// Mission Failure), a 1-frame script suppress is active (+0x30 != 0, e.g. boss title cards & .rel locks),
// or system input is blocked (+0x3D8 != 0).
bool GameInputAllowedForHwPort(uint8_t* base, int hw_port) {
    if (hw_port < 0 || hw_port >= 4)
        return false;
    const uint32_t off = static_cast<uint32_t>(hw_port) * 4u;
    const uint32_t connected = ppc_ld32(base, 0x8029BBD0u + off);
    const uint32_t game_en = ppc_ld32(base, 0x8029BBD0u + 0x18u + off);
    const uint32_t suppress = ppc_ld32(base, 0x8029BBD0u + 0x30u + off);
    const uint32_t sys_blk = ppc_ld32(base, 0x8029BBD0u + 0x3D8u + off);
    return connected == 1u && game_en == 1u && suppress == 0u && sys_blk == 0u;
}

bool GameInputAllowedForPlayer(uint8_t* base, int player_port) {
    return base != nullptr && GameInputAllowedForHwPort(base, HwPortFromPlayer(base, player_port));
}

// Exact mirror of sub_800C1D98: hides the HUD Action-B prompt when engine gameplay input is locked
// (e.g. boss/teamfight title cards, stage intros, Goal Ring), where vanilla's loc_8009774C shows it early.
void HideActionPrompt(const PPCContext& ctx, uint8_t* base, int player) {
    if (player < 0 || player >= 2)
        return;
    const uint32_t off = static_cast<uint32_t>(player) * 4u;
    const uint32_t obj = ppc_ld32(base, 0x80304408u + off);
    if (!sh::IsGuestRam(obj, 0x50u) || ppc_ld32(base, obj + 0x4Cu) != 1u)
        return;
    ppc_st32(base, obj + 0x4Cu, 0u);
    const uint32_t sprite = ppc_ld32(base, (ctx.r[13] + 0xFFFF86A8u) + off);
    for (uint32_t i = 0; i < 64u; ++i) {
        const uint32_t slot_ea = 0x803042C8u + i * 4u;
        if (ppc_ld32(base, slot_ea) == sprite) {
            ppc_st32(base, slot_ea, 0u);
            return;
        }
    }
}

uint32_t QueryTickMask(uint8_t* base, int port, uint32_t lr, QueryKind kind, uint32_t ret_bit) {
    if (port < 0 || port >= 4 || !GameInputAllowedForPlayer(base, port))
        return 0u;
    const uint32_t mask = ClassifyAction(lr);
    std::lock_guard lock{g_mu};
    if (!g_tickAllowed[port])
        return 0u;
    if (port < 2) {
        if (mask == (1u << kActGrab))
            g_promptAct[port].store(kActGrab, std::memory_order_relaxed);
        else if (mask == ((1u << kActGrab) | (1u << kActAttack)))
            g_promptAct[port].store(kActAttack, std::memory_order_relaxed);
    }
    const bool (&state)[kActCount] =
        kind == kQueryHeld ? g_tickHeld[port] : (kind == kQueryRelease ? g_tickRel[port] : g_tickPress[port]);
    for (int a = 0; a < kActCount; ++a) {
        if ((mask & (1u << a)) != 0u && state[a])
            return ret_bit;
    }
    return 0u;
}

}  // namespace

namespace sh {

void AdvancedActionsPoll() {
    std::lock_guard lock{g_mu};
    SyncBindingsLocked();
    if (!ActiveForGameplay()) {
        std::memset(g_prevRetrace, 0, sizeof g_prevRetrace);
        std::memset(g_pendingPress, 0, sizeof g_pendingPress);
        std::memset(g_pendingRel, 0, sizeof g_pendingRel);
        std::memset(g_liveHeld, 0, sizeof g_liveHeld);
        g_promptAct[0].store(kActAttack, std::memory_order_relaxed);
        g_promptAct[1].store(kActAttack, std::memory_order_relaxed);
        return;
    }

    const bool blocked = PADIsInputBlocked();
    int nkeys = 0;
    const bool* kb = !blocked ? SDL_GetKeyboardState(&nkeys) : nullptr;
    const int kb_port = KeyboardPort();

    for (int p = 0; p < 4; ++p) {
        for (int a = 0; a < kActCount; ++a) {
            bool now = false;
            if (!blocked) {
                if (g_padBind[a] != kPadNativeInvalid && PADIsNativeButtonPressed(static_cast<uint32_t>(p), g_padBind[a]))
                    now = true;
                if (p == kb_port && g_keyBind[a] >= 4 && g_keyBind[a] < nkeys && kb != nullptr && kb[g_keyBind[a]])
                    now = true;
            }
            if (now && !g_prevRetrace[p][a])
                g_pendingPress[p][a] = true;
            if (!now && g_prevRetrace[p][a])
                g_pendingRel[p][a] = true;
            g_prevRetrace[p][a] = now;
            g_liveHeld[p][a] = now;
        }
    }
}

void AdvancedActionsFrame() {
    const bool active = ActiveForGameplay();
    if (!active) {
        g_promptAct[0].store(kActAttack, std::memory_order_relaxed);
        g_promptAct[1].store(kActAttack, std::memory_order_relaxed);
    }
    std::lock_guard lock{g_mu};
    for (int p = 0; p < 4; ++p) {
        const bool allow = active && GameInputAllowedForPlayer(sh::g_base, p);
        g_tickAllowed[p] = allow;
        for (int a = 0; a < kActCount; ++a) {
            if (allow) {
                g_tickPress[p][a] = g_pendingPress[p][a];
                g_tickRel[p][a] = g_pendingRel[p][a];
                g_tickHeld[p][a] = g_liveHeld[p][a];
            } else {
                g_tickPress[p][a] = false;
                g_tickRel[p][a] = false;
                g_tickHeld[p][a] = false;
            }
            g_pendingPress[p][a] = false;
            g_pendingRel[p][a] = false;
        }
    }
}

bool AdvancedActionsPromptOverride(uint32_t port, int* out_native_pad, int* out_key_scancode,
                                   uint64_t* out_key_token) {
    if (!ActiveForGameplay())
        return false;
    const uint8_t act = port < 2u ? g_promptAct[port].load(std::memory_order_relaxed) : uint8_t(kActAttack);
    const int idx = act < kActCount ? int(act) : int(kActAttack);
    uint32_t pad = kDefaultPad[idx];
    int key = kDefaultKey[idx];
    {
        std::lock_guard lock{g_mu};
        SyncBindingsLocked();
        pad = g_padBind[idx];
        key = g_keyBind[idx];
    }
    if (out_native_pad != nullptr)
        *out_native_pad = (pad == kPadNativeInvalid) ? -1 : static_cast<int>(pad);
    if (out_key_scancode != nullptr)
        *out_key_scancode = key;
    if (out_key_token != nullptr) {
        *out_key_token =
            (uint64_t(idx + 1) << 48) ^ (uint64_t(pad) << 16) ^ uint64_t(static_cast<uint16_t>(key + 2));
    }
    return true;
}

}  // namespace sh

PPC_EXTERN_FUNC(sub_800E2574_orig);
PPC_EXTERN_FUNC(sub_800E25C4_orig);
PPC_EXTERN_FUNC(sub_800E2614_orig);
PPC_EXTERN_FUNC(sub_800E2654_orig);
PPC_EXTERN_FUNC(sub_800E24D4_orig);

void wrap_fn_800E2574(PPCContext& ctx, uint8_t* base) {
    if (!ActiveForGameplay()) {
        sub_800E2574_orig(ctx, base);
        return;
    }
    const int slot = (ctx.r[3] >= 0x80000000u && ctx.r[3] < 0x81800000u)
                         ? static_cast<int8_t>(ppc_ld8(base, ctx.r[3] + 0x760u))
                         : -1;
    const int port = PadPortFromCharSlot(base, slot);
    if (!IsHumanPort(base, port)) {
        sub_800E2574_orig(ctx, base);
        return;
    }
    if (ctx.lr == 0x80097934u && ctx.r[30] >= 0x80000000u && ctx.r[30] < 0x81800000u) {
        const uint8_t flags = ppc_ld8(base, ctx.r[30] + 0x14Du);
        if (port >= 0 && port < 2 && flags != 0u) {
            uint8_t pact = kActAttack;
            if ((flags & 0x02u) != 0u)
                pact = kActLightDash;
            else if ((flags & 0x01u) != 0u)
                pact = kActGrab;
            g_promptAct[port].store(pact, std::memory_order_relaxed);
        }
        const bool live_ok = port >= 0 && port < 4 && GameInputAllowedForPlayer(base, port);
        bool allow = false;
        bool grab_press = false;
        bool atk_press = false;
        if (live_ok) {
            std::lock_guard lock{g_mu};
            allow = g_tickAllowed[port];
            if (allow) {
                grab_press = g_tickPress[port][kActGrab];
                atk_press = g_tickPress[port][kActAttack];
            }
        }
        if (!live_ok || !allow) {
            HideActionPrompt(ctx, base, static_cast<int8_t>(ppc_ld8(base, ctx.r[30] + 0x38u)));
            ctx.r[3] = 0u;
            return;
        }
        if ((flags & 0x01u) != 0u && grab_press) {
            if ((flags & 0x16u) != 0u)
                ppc_st8(base, ctx.r[30] + 0x14Du, static_cast<uint8_t>(flags & ~0x16u));
            ctx.r[3] = 4u;
            return;
        }
        if (atk_press) {
            if ((flags & 0x03u) != 0u)
                ppc_st8(base, ctx.r[30] + 0x14Du, static_cast<uint8_t>(flags & ~0x03u));
            ctx.r[3] = 4u;
            return;
        }
        ctx.r[3] = 0u;
        return;
    }
    ctx.r[3] = QueryTickMask(base, port, ctx.lr, kQueryPress, 4u);
}

void wrap_fn_800E25C4(PPCContext& ctx, uint8_t* base) {
    if (!ActiveForGameplay()) {
        sub_800E25C4_orig(ctx, base);
        return;
    }
    const int slot = (ctx.r[3] >= 0x80000000u && ctx.r[3] < 0x81800000u)
                         ? static_cast<int8_t>(ppc_ld8(base, ctx.r[3] + 0x760u))
                         : -1;
    const int port = PadPortFromCharSlot(base, slot);
    if (!IsHumanPort(base, port)) {
        sub_800E25C4_orig(ctx, base);
        return;
    }
    ctx.r[3] = QueryTickMask(base, port, ctx.lr, kQueryHeld, 1u);
}

void wrap_fn_800E2614(PPCContext& ctx, uint8_t* base) {
    if (!ActiveForGameplay()) {
        sub_800E2614_orig(ctx, base);
        return;
    }
    const int port = PadPortFromCharSlot(base, static_cast<int32_t>(ctx.r[3]));
    if (!IsHumanPort(base, port)) {
        sub_800E2614_orig(ctx, base);
        return;
    }
    ctx.r[3] = QueryTickMask(base, port, ctx.lr, kQueryPress, 4u);
}

void wrap_fn_800E2654(PPCContext& ctx, uint8_t* base) {
    if (!ActiveForGameplay()) {
        sub_800E2654_orig(ctx, base);
        return;
    }
    const int port = PadPortFromCharSlot(base, static_cast<int32_t>(ctx.r[3]));
    if (!IsHumanPort(base, port)) {
        sub_800E2654_orig(ctx, base);
        return;
    }
    ctx.r[3] = QueryTickMask(base, port, ctx.lr, kQueryHeld, 1u);
}

void wrap_fn_800E24D4(PPCContext& ctx, uint8_t* base) {
    if (!ActiveForGameplay()) {
        sub_800E24D4_orig(ctx, base);
        return;
    }
    const int slot = (ctx.r[3] >= 0x80000000u && ctx.r[3] < 0x81800000u)
                         ? static_cast<int8_t>(ppc_ld8(base, ctx.r[3] + 0x760u))
                         : -1;
    const int port = PadPortFromCharSlot(base, slot);
    if (!IsHumanPort(base, port)) {
        sub_800E24D4_orig(ctx, base);
        return;
    }
    ctx.r[3] = QueryTickMask(base, port, ctx.lr, kQueryRelease, 8u);
}
