// Control presets (issue #37): built-in presets, Classic 2004 PC toggle, local presets/ folder,
// Zstd+base64url compact share format ("SHCP1:"), clipboard import/export, and GitHub community hook.
#include "platform.h"
#include "runtime.h"

#include <SDL3/SDL.h>
#include <zstd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

extern "C" {
void aurora_controls_apply(const char* pad, const char* keys);
bool PADIsInputBlocked();
}

namespace sh {
namespace {

namespace fs = std::filesystem;

constexpr const char* kClassicPcKeys =
    "a=Space|b=X|x=S|y=A|z=Z|l=Left Ctrl|r=Left Shift|start=Return|"
    "up=Up|down=Down|left=Left|right=Right|"
    "look_up=I|look_down=K|look_left=J|look_right=L|"
    "dup=Keypad 8|ddown=Keypad 2|dleft=Keypad 4|dright=Keypad 6";

constexpr const char* kClassicPcFullKeys =
    "a=Space|b=X|x=S,B|y=A,Y|z=Z|l=Left Ctrl|r=Left Shift|start=Return|"
    "up=Up|down=Down|left=Left|right=Right|"
    "look_up=I|look_down=K|look_left=J|look_right=L|"
    "dup=Keypad 8|ddown=Keypad 2|dleft=Keypad 4|dright=Keypad 6";

constexpr const char* kModernWasdKeys =
    "a=Space|b=Left Shift|x=E|y=Q|z=F|l=J|r=L|start=Return|"
    "up=W|down=S|left=A|right=D|"
    "look_up=I|look_down=K|look_left=U|look_right=O|"
    "dup=Up|ddown=Down|dleft=Left|dright=Right";

constexpr const char* kModernPad =
    "a=south|b=west|x=rb|y=lb|z=north|l=lt|r=rt|start=start|"
    "dup=dup|ddown=ddown|dleft=dleft|dright=dright";

enum class PresetSource { BuiltIn, Local, Community };

struct ControlPreset {
    PresetSource source = PresetSource::BuiltIn;
    std::string name;
    std::string author;
    std::string desc;
    bool set_pad = false;
    std::string pad;
    bool set_keys = false;
    std::string keys;
    std::string full_keys;  // preserves comma-separated secondary keys (e.g. x=S,B|y=A,Y)
    std::vector<std::pair<int, uint16_t>> extra_keys;  // (SDL scancode, GameCube PAD_BUTTON_* bit)
    std::string full_desc;
};

struct ActiveExtraKeys {
    std::string expected_keys;
    std::vector<int> primary_scancodes;
    std::vector<std::pair<int, uint16_t>> bindings;
};

std::mutex g_presets_mutex;
std::vector<ControlPreset> g_presets;
std::vector<ControlPreset> g_ui_presets;
ActiveExtraKeys g_extra_keys;
std::string g_prev_keys;
std::string g_community_status =
    "GitHub source not connected yet -- place .preset/.txt files in presets\\ or import from clipboard.";
std::string g_ui_community_status = g_community_status;
std::atomic<bool> g_presets_dirty{true};
std::atomic<bool> g_community_busy{false};

// ---- GitHub Community Presets plug-in point (owner fills URL + HTTP GET body) ----
// Expected manifest format: plain UTF-8 lines, each either a compact "SHCP1:..." string or comment '#'.
constexpr const char* kCommunityPresetsUrl = "";

bool IsAllowedPresetUrl(const std::string& url) {
    static const char* kHosts[] = {"raw.githubusercontent.com", "github.com", "api.github.com"};
    if (url.rfind("https://", 0) != 0)
        return false;
    const size_t path = url.find('/', 8);
    std::string host = url.substr(8, path == std::string::npos ? std::string::npos : path - 8);
    if (const size_t colon = host.find(':'); colon != std::string::npos)
        host.erase(colon);
    for (char& c : host)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const char* h : kHosts)
        if (host == h)
            return true;
    return false;
}

bool FetchCommunityManifest(const char* url, std::string& out_body, std::string& out_err) {
    if (url == nullptr || *url == '\0') {
        out_err = "GitHub source not configured yet";
        return false;
    }
    if (!IsAllowedPresetUrl(url)) {
        out_err = "Blocked non-GitHub preset URL";
        return false;
    }
    // Plug-in hook for maintainer: fetch HTTPS body (WinHTTP on Windows / curl on POSIX) into out_body.
    (void)out_body;
    out_err = "GitHub HTTP fetch not connected yet";
    return false;
}

// ---- String & base64url + Zstd helpers ("SHCP1:<base64url(zstd(payload))>") ----
std::string Trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return s.substr(a, b - a);
}

std::string SanitizeLine(const std::string& s, size_t max_len) {
    std::string out;
    out.reserve(std::min(s.size(), max_len));
    for (unsigned char ch : s) {
        if (out.size() >= max_len)
            break;
        if (ch >= 0x20u && ch != 0x7Fu)
            out.push_back(char(ch));
    }
    return Trim(out);
}

std::string SanitizeFileStem(const std::string& s) {
    std::string out;
    for (unsigned char ch : s) {
        if (std::isalnum(ch) || ch == '-' || ch == '_')
            out.push_back(char(ch));
        else if (ch == ' ' && (out.empty() || out.back() != '_'))
            out.push_back('_');
        if (out.size() >= 48u)
            break;
    }
    return out.empty() ? std::string("custom_preset") : out;
}

uint16_t ActionMaskForId(const std::string& id) {
    static constexpr std::pair<const char*, uint16_t> kMasks[] = {
        {"dleft", 0x0001u}, {"dright", 0x0002u}, {"ddown", 0x0004u}, {"dup", 0x0008u},
        {"z", 0x0010u},     {"r", 0x0020u},      {"l", 0x0040u},      {"a", 0x0100u},
        {"b", 0x0200u},     {"x", 0x0400u},      {"y", 0x0800u},      {"start", 0x1000u},
    };
    for (const auto& [k, mask] : kMasks)
        if (id == k)
            return mask;
    return 0u;
}

int ResolveScancode(const std::string& name) {
    if (name.empty() || name == "none")
        return -1;
    if (name.rfind("sc:", 0) == 0) {
        int val = -1;
        const char* end = name.data() + name.size();
        const auto res = std::from_chars(name.data() + 3, end, val);
        if (res.ec == std::errc{} && res.ptr == end && val >= 4 && val < SDL_SCANCODE_COUNT)
            return val;
        return -1;
    }
    const SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
    return sc != SDL_SCANCODE_UNKNOWN ? static_cast<int>(sc) : -1;
}

// Splits comma-separated multi-key entries ("x=S,B|y=A,Y"): first key stays in `primary_out`
// (for Controls UI / SonicHeroes.ini), extra keys populate `extras_out` as (scancode, GC bitmask).
void ParseKeysSpec(const std::string& raw, std::string& primary_out, std::vector<std::pair<int, uint16_t>>& extras_out,
                   std::vector<int>* primary_scancodes_out = nullptr) {
    primary_out.clear();
    extras_out.clear();
    if (primary_scancodes_out != nullptr)
        primary_scancodes_out->clear();
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t end = raw.find('|', pos);
        if (end == std::string::npos)
            end = raw.size();
        const std::string item = raw.substr(pos, end - pos);
        pos = end + 1;
        const size_t eq = item.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string id = Trim(item.substr(0, eq));
        const std::string vals = Trim(item.substr(eq + 1));
        if (id.empty() || vals.empty())
            continue;
        const uint16_t mask = ActionMaskForId(id);
        std::string first;
        size_t vp = 0;
        bool is_first = true;
        while (vp <= vals.size()) {
            size_t ve = vals.find(',', vp);
            if (ve == std::string::npos)
                ve = vals.size();
            const std::string tok = Trim(vals.substr(vp, ve - vp));
            if (is_first) {
                first = tok;
                is_first = false;
                if (primary_scancodes_out != nullptr)
                    if (const int sc = ResolveScancode(tok); sc > 0)
                        primary_scancodes_out->push_back(sc);
            } else if (mask != 0u && !tok.empty()) {
                if (const int sc = ResolveScancode(tok); sc > 0)
                    extras_out.emplace_back(sc, mask);
            }
            if (ve == vals.size())
                break;
            vp = ve + 1;
        }
        if (!primary_out.empty())
            primary_out += '|';
        primary_out += id + "=" + first;
    }
}

void SetActiveExtraKeysLocked(const std::string& primary_keys, const std::vector<std::pair<int, uint16_t>>& extras) {
    if (extras.empty()) {
        g_extra_keys = ActiveExtraKeys{};
        return;
    }
    ActiveExtraKeys next;
    next.expected_keys = primary_keys;
    next.bindings = extras;
    std::vector<std::pair<int, uint16_t>> unused;
    std::string normalized;
    ParseKeysSpec(primary_keys, normalized, unused, &next.primary_scancodes);
    g_extra_keys = std::move(next);
}

std::string Base64UrlEncode(const uint8_t* data, size_t len) {
    static constexpr char kAlpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve((len * 4u + 2u) / 3u);
    size_t i = 0;
    while (i < len) {
        const uint32_t a = data[i++];
        const bool have_b = i < len;
        const uint32_t b = have_b ? data[i++] : 0u;
        const bool have_c = i < len;
        const uint32_t c = have_c ? data[i++] : 0u;
        const uint32_t v = (a << 16) | (b << 8) | c;
        out.push_back(kAlpha[(v >> 18) & 63u]);
        out.push_back(kAlpha[(v >> 12) & 63u]);
        if (have_b)
            out.push_back(kAlpha[(v >> 6) & 63u]);
        if (have_c)
            out.push_back(kAlpha[v & 63u]);
    }
    return out;
}

bool Base64Decode(const std::string& in, std::vector<uint8_t>& out) {
    auto val = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
        if (c >= '0' && c <= '9') return 52 + (c - '0');
        if (c == '-' || c == '+') return 62;
        if (c == '_' || c == '/') return 63;
        return -1;
    };
    out.clear();
    uint32_t buf = 0;
    int bits = 0;
    for (unsigned char c : in) {
        if (std::isspace(c) || c == '=')
            continue;
        const int v = val(c);
        if (v < 0)
            return false;
        buf = (buf << 6) | uint32_t(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFFu));
        }
    }
    return !out.empty();
}

std::string EncodePresetSHCP1(const ControlPreset& p) {
    std::string payload;
    payload += "name=" + SanitizeLine(p.name, 64u) + "\n";
    if (!p.author.empty())
        payload += "author=" + SanitizeLine(p.author, 48u) + "\n";
    if (!p.desc.empty())
        payload += "desc=" + SanitizeLine(p.desc, 160u) + "\n";
    if (p.set_pad)
        payload += "pad=" + SanitizeLine(p.pad, 511u) + "\n";
    if (p.set_keys) {
        const std::string& ksrc = !p.full_keys.empty() ? p.full_keys : p.keys;
        payload += "keys=" + SanitizeLine(ksrc, 511u) + "\n";
    }
    const size_t bound = ZSTD_compressBound(payload.size());
    std::vector<uint8_t> comp(bound);
    const size_t z = ZSTD_compress(comp.data(), comp.size(), payload.data(), payload.size(), 9);
    if (ZSTD_isError(z))
        return {};
    return "SHCP1:" + Base64UrlEncode(comp.data(), z);
}

bool ParsePayloadLines(const std::string& payload, ControlPreset& out) {
    bool any = false;
    std::istringstream ss(payload);
    std::string line;
    while (std::getline(ss, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#')
            continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = Trim(line.substr(0, eq));
        const std::string v = SanitizeLine(line.substr(eq + 1), 511u);
        if (k == "name") {
            out.name = v.substr(0, 64u);
            any = true;
        } else if (k == "author") {
            out.author = v.substr(0, 48u);
        } else if (k == "desc") {
            out.desc = v.substr(0, 160u);
        } else if (k == "pad") {
            out.set_pad = true;
            out.pad = v;
            any = true;
        } else if (k == "keys") {
            out.set_keys = true;
            out.full_keys = v;
            ParseKeysSpec(v, out.keys, out.extra_keys);
            any = true;
        }
    }
    if (out.name.empty())
        out.name = "Custom Preset";
    return any && (out.set_pad || out.set_keys);
}

bool DecodePresetText(const std::string& raw, ControlPreset& out) {
    const std::string s = Trim(raw);
    if (s.empty())
        return false;
    if (s.rfind("SHCP1:", 0) == 0) {
        std::vector<uint8_t> comp;
        if (!Base64Decode(s.substr(6), comp))
            return false;
        const unsigned long long want = ZSTD_getFrameContentSize(comp.data(), comp.size());
        constexpr unsigned long long kMaxDecomp = 16384ull;
        if (want == ZSTD_CONTENTSIZE_ERROR || (want != ZSTD_CONTENTSIZE_UNKNOWN && want > kMaxDecomp))
            return false;
        std::string payload(want != ZSTD_CONTENTSIZE_UNKNOWN ? size_t(want) : size_t(kMaxDecomp), '\0');
        const size_t got = ZSTD_decompress(payload.data(), payload.size(), comp.data(), comp.size());
        if (ZSTD_isError(got) || got > kMaxDecomp)
            return false;
        payload.resize(got);
        return ParsePayloadLines(payload, out);
    }
    return ParsePayloadLines(s, out);
}

void FinalizeDesc(ControlPreset& p) {
    const char* tag = p.source == PresetSource::BuiltIn ? "[Built-in]"
                    : p.source == PresetSource::Local   ? "[Local]"
                                                        : "[Community]";
    p.full_desc = tag;
    if (!p.author.empty())
        p.full_desc += " by " + p.author;
    if (!p.desc.empty())
        p.full_desc += " — " + p.desc;
}

void AppendPresetsFromText(const std::string& text, PresetSource src, std::vector<ControlPreset>& dst) {
    // Support either a whole key=value preset file or a line-by-line manifest of SHCP1: strings.
    bool has_shcp1 = false;
    std::istringstream ss(text);
    std::string line;
    while (std::getline(ss, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#')
            continue;
        if (line.rfind("SHCP1:", 0) == 0) {
            has_shcp1 = true;
            ControlPreset p;
            p.source = src;
            if (DecodePresetText(line, p)) {
                FinalizeDesc(p);
                dst.push_back(std::move(p));
            }
        }
    }
    if (!has_shcp1) {
        ControlPreset p;
        p.source = src;
        if (DecodePresetText(text, p)) {
            FinalizeDesc(p);
            dst.push_back(std::move(p));
        }
    }
}

std::string ReadWholeFile(const fs::path& path) {
    FILE* f = plat::Fopen(path, "rb");
    if (f == nullptr)
        return {};
    std::string s;
    char buf[4096];
    while (size_t n = std::fread(buf, 1, sizeof buf, f))
        s.append(buf, n);
    std::fclose(f);
    return s;
}

void ReloadPresetsLocked() {
    g_presets.clear();
    auto add_builtin = [&](const char* name, const char* desc, bool sp, const char* pad, bool sk, const char* keys) {
        ControlPreset p;
        p.source = PresetSource::BuiltIn;
        p.name = name;
        p.desc = desc;
        p.set_pad = sp;
        p.pad = pad;
        p.set_keys = sk;
        if (sk) {
            p.full_keys = keys;
            ParseKeysSpec(keys, p.keys, p.extra_keys);
        }
        FinalizeDesc(p);
        g_presets.push_back(std::move(p));
    };
    add_builtin("Recomp Default",
                "Restores default GameCube controller mapping and Recomp keyboard bindings (WASD / J K U I Q E R).",
                true, "", true, "");
    add_builtin("Classic 2004 PC",
                "Classic 2004 PC port keyboard layout (Arrows move, Space jump, X action, A/Y + S/B team switch, Z Team Blast, Ctrl/Shift camera).",
                false, "", true, kClassicPcFullKeys);
    add_builtin("Modern WASD",
                "Modern PC keyboard bindings (WASD move, Space jump, Left Shift action, Q/E team, F Team Blast, U/O/I/K camera).",
                false, "", true, kModernWasdKeys);
    add_builtin("Modern Controller (LB/RB)",
                "Moves Team Switch to LB/RB shoulders so face buttons follow Jump (A), Action (X), and Team Blast (Y).",
                true, kModernPad, false, "");

    std::error_code ec;
    const fs::path local_dir = plat::ExeDir() / "presets";
    if (fs::exists(local_dir, ec) && fs::is_directory(local_dir, ec)) {
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(local_dir, ec)) {
            if (!entry.is_regular_file(ec))
                continue;
            const std::string ext = entry.path().extension().string();
            if (ext == ".preset" || ext == ".txt")
                files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
        for (const fs::path& f : files)
            AppendPresetsFromText(ReadWholeFile(f), PresetSource::Local, g_presets);
    }

    const fs::path cache_file = plat::UserDataDir() / "community_presets.txt";
    if (fs::exists(cache_file, ec) && fs::is_regular_file(cache_file, ec))
        AppendPresetsFromText(ReadWholeFile(cache_file), PresetSource::Community, g_presets);
    g_presets_dirty.store(true);
}

void SyncUiSnapshot() {
    if (!g_presets_dirty.exchange(false))
        return;
    std::lock_guard lk(g_presets_mutex);
    g_ui_presets = g_presets;
    g_ui_community_status = g_community_status;
}

void ApplyPresetData(const ControlPreset& p) {
    if (p.set_pad)
        std::snprintf(g_settings.controls_pad, sizeof g_settings.controls_pad, "%s", p.pad.c_str());
    if (p.set_keys) {
        std::snprintf(g_settings.controls_keys, sizeof g_settings.controls_keys, "%s", p.keys.c_str());
        std::lock_guard lk(g_presets_mutex);
        SetActiveExtraKeysLocked(p.keys, p.extra_keys);
    }
    aurora_controls_apply(g_settings.controls_pad, g_settings.controls_keys);
    SettingsSave();
}

void CommunityWorker(void*) {
    std::string body, err;
    if (FetchCommunityManifest(kCommunityPresetsUrl, body, err)) {
        std::error_code ec;
        const fs::path cache_file = plat::UserDataDir() / "community_presets.txt";
        fs::create_directories(cache_file.parent_path(), ec);
        if (FILE* f = plat::Fopen(cache_file, "wb")) {
            std::fwrite(body.data(), 1, body.size(), f);
            std::fclose(f);
        }
        std::lock_guard lk(g_presets_mutex);
        g_community_status = "Community presets updated from GitHub.";
        ReloadPresetsLocked();
    } else {
        std::lock_guard lk(g_presets_mutex);
        g_community_status = err.empty() ? "Community preset download failed." : err;
        ReloadPresetsLocked();
    }
    g_community_busy.store(false);
}

}  // namespace

void PresetsInit() {
    {
        std::lock_guard lk(g_presets_mutex);
        ReloadPresetsLocked();
        if (std::strcmp(g_settings.controls_keys, kClassicPcKeys) == 0) {
            std::string pri;
            std::vector<std::pair<int, uint16_t>> ext;
            ParseKeysSpec(kClassicPcFullKeys, pri, ext);
            SetActiveExtraKeysLocked(pri, ext);
        }
    }
    SyncUiSnapshot();
}

int PresetsCount() {
    SyncUiSnapshot();
    return static_cast<int>(g_ui_presets.size());
}

const char* PresetsName(int i) {
    if (i < 0 || i >= static_cast<int>(g_ui_presets.size()))
        return "";
    return g_ui_presets[i].name.c_str();
}

const char* PresetsDesc(int i) {
    if (i < 0 || i >= static_cast<int>(g_ui_presets.size()))
        return "";
    return g_ui_presets[i].full_desc.c_str();
}

bool PresetsApply(int i, char* msg, int msg_len) {
    SyncUiSnapshot();
    if (i < 0 || i >= static_cast<int>(g_ui_presets.size())) {
        if (msg != nullptr && msg_len > 0)
            std::snprintf(msg, msg_len, "Invalid preset.");
        return false;
    }
    const ControlPreset& chosen = g_ui_presets[i];
    ApplyPresetData(chosen);
    if (msg != nullptr && msg_len > 0)
        std::snprintf(msg, msg_len, "Applied preset: %s", chosen.name.c_str());
    return true;
}

int PresetsLegacyGet() {
    return std::strcmp(g_settings.controls_keys, kClassicPcKeys) == 0 ? 1 : 0;
}

void PresetsLegacySet(int on) {
    if (on != 0) {
        if (std::strcmp(g_settings.controls_keys, kClassicPcKeys) != 0)
            g_prev_keys = g_settings.controls_keys;
        std::snprintf(g_settings.controls_keys, sizeof g_settings.controls_keys, "%s", kClassicPcKeys);
        std::lock_guard lk(g_presets_mutex);
        std::string pri;
        std::vector<std::pair<int, uint16_t>> ext;
        ParseKeysSpec(kClassicPcFullKeys, pri, ext);
        SetActiveExtraKeysLocked(pri, ext);
    } else if (std::strcmp(g_settings.controls_keys, kClassicPcKeys) == 0) {
        std::snprintf(g_settings.controls_keys, sizeof g_settings.controls_keys, "%s", g_prev_keys.c_str());
        std::lock_guard lk(g_presets_mutex);
        SetActiveExtraKeysLocked("", {});
    }
    aurora_controls_apply(g_settings.controls_pad, g_settings.controls_keys);
    SettingsSave();
}

uint16_t PresetsExtraKeyboardButtons() {
    if (PADIsInputBlocked())
        return 0u;
    std::lock_guard lk(g_presets_mutex);
    if (g_extra_keys.bindings.empty() || g_extra_keys.expected_keys != g_settings.controls_keys)
        return 0u;
    int n = 0;
    const bool* kb = SDL_GetKeyboardState(&n);
    if (kb == nullptr)
        return 0u;
    uint16_t mask = 0u;
    for (const auto& [sc, bit] : g_extra_keys.bindings) {
        if (sc <= 0 || sc >= n || !kb[sc])
            continue;
        if (std::find(g_extra_keys.primary_scancodes.begin(), g_extra_keys.primary_scancodes.end(), sc) !=
            g_extra_keys.primary_scancodes.end())
            continue;
        mask |= bit;
    }
    return mask;
}

bool PresetsClipboard(int mode, char* msg, int msg_len) {
    if (mode == 0) {
        char* clip = SDL_GetClipboardText();
        const std::string raw = clip != nullptr ? clip : "";
        SDL_free(clip);
        ControlPreset p;
        p.source = PresetSource::Local;
        if (!DecodePresetText(raw, p)) {
            if (msg != nullptr && msg_len > 0)
                std::snprintf(msg, msg_len, "Clipboard does not contain a valid SHCP1 preset.");
            return false;
        }
        ApplyPresetData(p);
        const std::string encoded = EncodePresetSHCP1(p);
        if (!encoded.empty()) {
            std::error_code ec;
            const fs::path dir = plat::ExeDir() / "presets";
            fs::create_directories(dir, ec);
            const fs::path out_path = dir / (SanitizeFileStem(p.name) + ".preset");
            if (FILE* f = plat::Fopen(out_path, "wb")) {
                std::fwrite(encoded.data(), 1, encoded.size(), f);
                std::fclose(f);
            }
        }
        {
            std::lock_guard lk(g_presets_mutex);
            ReloadPresetsLocked();
        }
        SyncUiSnapshot();
        if (msg != nullptr && msg_len > 0)
            std::snprintf(msg, msg_len, "Imported preset: %s", p.name.c_str());
        return true;
    }

    ControlPreset cur;
    cur.name = "Custom Preset";
    cur.set_pad = g_settings.controls_pad[0] != '\0';
    cur.pad = g_settings.controls_pad;
    cur.set_keys = g_settings.controls_keys[0] != '\0';
    cur.keys = g_settings.controls_keys;
    if (std::strcmp(g_settings.controls_keys, kClassicPcKeys) == 0) {
        cur.name = "Classic 2004 PC";
        cur.full_keys = kClassicPcFullKeys;
    } else {
        std::lock_guard lk(g_presets_mutex);
        if (!g_extra_keys.bindings.empty() && g_extra_keys.expected_keys == g_settings.controls_keys) {
            for (const auto& p : g_presets)
                if (p.set_keys && p.keys == g_settings.controls_keys && !p.full_keys.empty()) {
                    cur.full_keys = p.full_keys;
                    break;
                }
        }
    }
    if (!cur.set_pad && !cur.set_keys) {
        cur.name = "Recomp Default";
        cur.set_pad = true;
        cur.set_keys = true;
    }
    const std::string encoded = EncodePresetSHCP1(cur);
    if (encoded.empty() || !SDL_SetClipboardText(encoded.c_str())) {
        if (msg != nullptr && msg_len > 0)
            std::snprintf(msg, msg_len, "Failed to copy preset to clipboard.");
        return false;
    }
    if (msg != nullptr && msg_len > 0)
        std::snprintf(msg, msg_len, "Copied compact preset (%zu chars) to clipboard.", encoded.size());
    return true;
}

void PresetsCommunityRefresh() {
    if (kCommunityPresetsUrl[0] == '\0') {
        {
            std::lock_guard lk(g_presets_mutex);
            g_community_status =
                "GitHub source not connected yet -- reloaded local presets\\ folder & cached community presets.";
            ReloadPresetsLocked();
        }
        SyncUiSnapshot();
        return;
    }
    if (g_community_busy.exchange(true))
        return;
    {
        std::lock_guard lk(g_presets_mutex);
        g_community_status = "Checking GitHub for community presets...";
        g_presets_dirty.store(true);
    }
    plat::StartThread("PresetFetch", &CommunityWorker, nullptr);
}

const char* PresetsCommunityStatus() {
    SyncUiSnapshot();
    return g_ui_community_status.c_str();
}

}  // namespace sh
