// mods\ folder next to the executable: one subfolder per mod, as downloaded (GameBanana etc.).
//  - Texture packs made for Dolphin (tex1_WxH_hash[_tlut]_fmt.dds/.png, any folder layout such as
//    Load\Textures\G9SE8P\...) replace game textures by the same hash Dolphin uses.
//  - A folder whose name starts with '_' or '.' is disabled.
//  - Mods are applied in name order; a later mod wins over an earlier one.
// The button icons stay ours: a pack's Xbox / PlayStation button sets are skipped, and our button
// art (button_icons.cpp) takes priority over any pack texture.
#include "runtime.h"

#include <aurora/texture.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace sh {
namespace {

std::string Lower(std::string s) {
    for (char& c : s)
        c = (char)std::tolower((unsigned char)c);
    return s;
}

// Folder names of a pack that hold alternative button art for other controllers.
bool IsButtonSetFolder(const std::string& name) {
    static const char* const kWords[] = {"xbox", "ps4", "ps5", "ps2", "playstation", "dualshock", "dualsense"};
    for (const char* w : kWords)
        if (name.find(w) != std::string::npos)
            return true;
    return false;
}

// Dolphin keeps packs per game ID (G9SE8P, or the 3-letter G9S): skip other games' folders.
bool IsOtherGameFolder(const std::string& name) {
    if (name.size() != 6 && name.size() != 3)
        return false;
    for (char c : name)
        if (!std::isalnum((unsigned char)c))
            return false;
    if (!std::isupper((unsigned char)name[0]))
        return false;
    bool has_digit = false;
    for (char c : name)
        has_digit |= std::isdigit((unsigned char)c) != 0;
    if (!has_digit)
        return false;  // a plain word, not an ID
    return name != "G9SE8P" && name != "G9S";
}

bool SameName(const std::string& a, const std::string& b) { return Lower(a) == Lower(b); }  // Windows: any case

bool IsDisabledInIni(const std::string& name) {
    const std::string& list = g_settings.mods_disabled;
    size_t a = 0;
    while (a < list.size()) {
        size_t b = list.find('|', a);
        if (b == std::string::npos)
            b = list.size();
        if (b > a && SameName(list.substr(a, b - a), name))
            return true;
        a = b + 1;
    }
    return false;
}

void SetDisabledInIni(const std::string& name, bool disabled) {
    std::vector<std::string> names;
    const std::string& list = g_settings.mods_disabled;
    size_t a = 0;
    while (a < list.size()) {
        size_t b = list.find('|', a);
        if (b == std::string::npos)
            b = list.size();
        if (b > a && !SameName(list.substr(a, b - a), name))
            names.push_back(list.substr(a, b - a));
        a = b + 1;
    }
    if (disabled)
        names.push_back(name);
    std::string out;
    for (const auto& n : names)
        out += (out.empty() ? "" : "|") + n;
    g_settings.mods_disabled = out;
}

// Every folder of mods\ with what it holds. Texture packs load live: the options menu turns them
// on and off while playing; disc files and Gecko codes need the game started again.
struct ModEntry {
    std::filesystem::path dir;
    std::string name;         // folder name shown in the menu (without a leading '_')
    bool underscore = false;  // folder disabled by its '_' prefix
    int textures = 0, files = 0, codes = 0;  // tex1_ files, other files, Gecko inis
    bool boot_on = false;  // loaded when the game started
    bool on = false;
    bool tex_loaded = false;
    aurora::texture::ReplacementGroup group;
    std::string desc;
};
std::filesystem::path g_mods_dir;
std::vector<ModEntry> g_mod_list;
bool g_mods_scanned = false;
bool g_boot_mods = true;  // global "mods" setting when the game started

std::string ToUtf8(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

aurora::texture::ReplacementGroup LoadTexturePack(const std::filesystem::path& mod, int priority) {
    aurora::texture::ReplacementOptions opt;
    opt.priority = priority;
    opt.accept = [mod](const std::filesystem::path& file) {
        std::error_code rec;
        const auto rel = std::filesystem::relative(file.parent_path(), mod, rec);
        if (rec)
            return true;
        for (const auto& part : rel) {
            const std::string raw = part.string();
            if (IsOtherGameFolder(raw) || IsButtonSetFolder(Lower(raw)))
                return false;
        }
        return true;
    };
    return aurora::texture::load_replacement_directory(mod, opt);
}

// Mod description in the PC menu, in the game language (0 en, 1 de, 2 fr, 3 es, 4 it).
void DescribeMod(ModEntry& m) {
    static const char* const kText[5][5] = {
        {"Texture pack (%d). Applies instantly. ", "Replaces game files (%d): restart the game. ",
         "Gecko codes (%d): restart the game. ", "Nothing to load in this folder. ", "Folder: "},
        {"Texturpaket (%d). Wird sofort \xc3\xbc" "bernommen. ", "Ersetzt Spieldateien (%d): Spiel neu starten. ",
         "Gecko-Codes (%d): Spiel neu starten. ", "In diesem Ordner gibt es nichts zu laden. ", "Ordner: "},
        {"Pack de textures (%d). S'applique imm\xc3\xa9" "diatement. ",
         "Remplace des fichiers du jeu (%d) : red\xc3\xa9" "marre le jeu. ",
         "Codes Gecko (%d) : red\xc3\xa9" "marre le jeu. ", "Rien \xc3\xa0 charger dans ce dossier. ", "Dossier : "},
        {"Pack de texturas (%d). Se aplica al momento. ", "Cambia archivos del juego (%d): hay que reiniciar el juego. ",
         "C\xc3\xb3" "digos Gecko (%d): hay que reiniciar el juego. ", "No hay nada que cargar en esta carpeta. ",
         "Carpeta: "},
        {"Pacchetto di texture (%d). Si applica subito. ", "Sostituisce file del gioco (%d): riavvia il gioco. ",
         "Codici Gecko (%d): riavvia il gioco. ", "Niente da caricare in questa cartella. ", "Cartella: "},
    };
    const auto& t = kText[std::clamp(g_settings.language, 0, 4)];
    std::string d;
    char buf[160];
    if (m.textures) {
        std::snprintf(buf, sizeof buf, t[0], m.textures);
        d += buf;
    }
    if (m.files) {
        std::snprintf(buf, sizeof buf, t[1], m.files);
        d += buf;
    }
    if (m.codes) {
        std::snprintf(buf, sizeof buf, t[2], m.codes);
        d += buf;
    }
    if (d.empty())
        d = t[3];
    d += std::string(t[4]) + "mods\\" + ToUtf8(m.dir.filename());
    m.desc = d;
}

void ScanMods() {
    if (g_mods_scanned || g_mods_dir.empty())
        return;
    g_mods_scanned = true;
    std::error_code ec;
    std::vector<std::filesystem::path> dirs;
    for (const auto& e : std::filesystem::directory_iterator(g_mods_dir, ec)) {
        const std::string name = ToUtf8(e.path().filename());
        if (e.is_directory() && !name.empty() && name[0] != '.')
            dirs.push_back(e.path());
    }
    std::sort(dirs.begin(), dirs.end());
    for (const auto& dir : dirs) {
        ModEntry m;
        m.dir = dir;
        m.name = ToUtf8(dir.filename());
        m.underscore = m.name[0] == '_';
        if (m.underscore)
            m.name.erase(0, 1);
        for (auto it = std::filesystem::recursive_directory_iterator(
                 dir, std::filesystem::directory_options::skip_permission_denied, ec);
             it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (ec)
                break;
            if (!it->is_regular_file())
                continue;
            const std::string fname = Lower(it->path().filename().string());
            const std::string ext = Lower(it->path().extension().string());
            if (fname.rfind("tex1_", 0) == 0) {
                m.textures++;
            } else if (ext == ".ini") {
                std::ifstream in(it->path(), std::ios::binary);
                std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                if (Lower(text).find("[gecko") != std::string::npos)
                    m.codes++;
            } else if (ext != ".txt" && ext != ".md" && ext != ".png" && ext != ".jpg" && ext != ".jpeg" &&
                       ext != ".dds" && ext != ".url" && ext != ".pdf" && ext != ".json" && ext != ".gif" &&
                       ext != ".webp" && ext != ".htm" && ext != ".html") {
                m.files++;
            }
        }
        m.on = !m.underscore && !IsDisabledInIni(m.name);
        m.boot_on = g_boot_mods && m.on;
        DescribeMod(m);
        g_mod_list.push_back(std::move(m));
    }
}

int ModPriority(const ModEntry& m) { return int(&m - g_mod_list.data()) + 1; }

}  // namespace

std::vector<std::filesystem::path> ModsEnabled(const std::filesystem::path& mods_dir) {
    std::vector<std::filesystem::path> mods;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(mods_dir, ec)) {
        const std::string name = ToUtf8(e.path().filename());
        if (e.is_directory() && !name.empty() && name[0] != '_' && name[0] != '.' && !IsDisabledInIni(name))
            mods.push_back(e.path());
    }
    std::sort(mods.begin(), mods.end());
    return mods;
}

void ModsMenuInit(const std::filesystem::path& mods_dir) {
    g_mods_dir = mods_dir;
    g_boot_mods = g_settings.mods;
}

void ModsLoadTextures(const std::filesystem::path& mods_dir) {
    g_mods_dir = mods_dir;
    std::error_code ec;
    if (!std::filesystem::is_directory(mods_dir, ec)) {
        std::filesystem::create_directories(mods_dir, ec);
        return;
    }
    ScanMods();
    for (auto& m : g_mod_list) {
        if (!m.on) {
            Log("mod \"%s\": desactivado", m.name.c_str());
            continue;
        }
        if (m.textures == 0)
            continue;
        m.group = LoadTexturePack(m.dir, ModPriority(m));
        m.tex_loaded = true;
        Log("mod \"%s\": %zu textures", m.name.c_str(), m.group.registrations.size());
    }
}

int ModsTexturePacksLoaded() {
    int n = 0;
    for (const auto& m : g_mod_list)
        n += m.tex_loaded ? 1 : 0;
    return n;
}

int ModsCount() {
    ScanMods();
    return (int)g_mod_list.size();
}
const char* ModsName(int i) { return i >= 0 && i < ModsCount() ? g_mod_list[i].name.c_str() : ""; }
const char* ModsDesc(int i) { return i >= 0 && i < ModsCount() ? g_mod_list[i].desc.c_str() : ""; }
int ModsGet(int i) { return i >= 0 && i < ModsCount() && g_mod_list[i].on ? 1 : 0; }

void ModsSet(int i, int on_value) {
    if (i < 0 || i >= ModsCount())
        return;
    ModEntry& m = g_mod_list[i];
    const bool on = on_value != 0;
    if (on == m.on)
        return;
    if (on && m.underscore) {
        // Folder disabled by its '_' prefix: drop the prefix (nothing of it is loaded).
        std::error_code ec;
        const auto to = m.dir.parent_path() / std::filesystem::path(std::u8string(m.name.begin(), m.name.end()));
        std::filesystem::rename(m.dir, to, ec);
        if (ec) {
            Log("mod \"%s\": no se pudo renombrar la carpeta (%s)", m.name.c_str(), ec.message().c_str());
            return;
        }
        m.dir = to;
        m.underscore = false;
        DescribeMod(m);
    }
    SetDisabledInIni(m.name, !on);
    m.on = on;
    if (g_boot_mods && m.textures) {
        if (on && !m.tex_loaded) {
            m.group = LoadTexturePack(m.dir, ModPriority(m));
            m.tex_loaded = true;
        } else if (!on && m.tex_loaded) {
            aurora::texture::unregister_replacements(m.group);
            m.group = {};
            m.tex_loaded = false;
        }
    }
    Log("mod \"%s\": %s", m.name.c_str(), on ? "activado" : "desactivado");
    SettingsSave();
}

// Changes that only apply when the game starts again.
int ModsNeedRestart() {
    if (g_settings.mods != g_boot_mods)
        return 1;
    for (const auto& m : g_mod_list) {
        if (m.on == m.boot_on)
            continue;
        if (!g_boot_mods || m.files || m.codes)
            return 1;
    }
    return 0;
}

// ---- Gecko codes from mod ini files ([Gecko_Enabled]); memory writes only, no code patches ----
// Notas: docs/notas_codigo.md#mods-gecko-codes
namespace {

struct GeckoCode {
    std::string name;
    std::vector<uint32_t> words;  // pairs
    bool disabled = false;
};
std::vector<GeckoCode> g_gecko;
std::vector<std::pair<uint32_t, uint32_t>> g_text_ranges;  // main.dol text sections

bool InText(uint32_t addr) {
    for (const auto& r : g_text_ranges)
        if (addr >= r.first && addr < r.second)
            return true;
    return false;
}

std::string TrimS(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return {};
    return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

void LoadGeckoFile(const std::filesystem::path& file, const std::string& mod) {
    std::ifstream in(file);
    std::string line, section;
    std::vector<GeckoCode> codes;
    std::vector<std::string> enabled;
    bool has_enabled = false;
    while (std::getline(in, line)) {
        line = TrimS(line);
        if (line.empty())
            continue;
        if (line[0] == '[') {
            section = Lower(line);
            if (section == "[gecko_enabled]")
                has_enabled = true;
            continue;
        }
        if (section == "[gecko]") {
            if (line[0] == '$') {
                codes.push_back({TrimS(line.substr(1))});
            } else if (line[0] != '*' && !codes.empty()) {
                unsigned a = 0, b = 0;
                if (std::sscanf(line.c_str(), "%8x %8x", &a, &b) == 2) {
                    codes.back().words.push_back(a);
                    codes.back().words.push_back(b);
                }
            }
        } else if (section == "[gecko_enabled]" && line[0] == '$') {
            enabled.push_back(TrimS(line.substr(1)));
        }
    }
    int n = 0;
    for (auto& c : codes) {
        if (c.words.empty())
            continue;
        if (has_enabled && std::find(enabled.begin(), enabled.end(), c.name) == enabled.end())
            continue;
        g_gecko.push_back(std::move(c));
        n++;
    }
    if (n)
        Log("mod \"%s\": %d codigos Gecko (%s)", mod.c_str(), n, file.filename().string().c_str());
}

void DisableCode(GeckoCode& c, const char* why) {
    c.disabled = true;
    Log("codigo Gecko \"%s\" desactivado: %s", c.name.c_str(), why);
}

void RunCode(GeckoCode& c) {
    const uint32_t ba_default = 0x80000000u;
    uint32_t ba = ba_default, po = ba_default;
    int skip = 0;  // > 0 while inside a false condition (nesting depth)
    const auto& w = c.words;
    for (size_t i = 0; i + 1 < w.size() && !c.disabled; i += 2) {
        const uint32_t w0 = w[i], w1 = w[i + 1];
        const uint32_t ct = w0 >> 24;
        const uint32_t type = ct & 0xEEu;  // drop address bit 24 and the ba/po selector
        const uint32_t addr = ((ct & 0x10u) ? po : ba) + (w0 & 0x01FFFFFFu);
        if (type >= 0x20u && type <= 0x2Eu) {  // conditions
            if (skip) {
                skip++;
                continue;
            }
            if (w0 & 1u)  // "endif, then if"
                ;
            const uint32_t a = addr & ~1u;
            if (!GuestPtr(a, 4)) {
                skip = 1;
                continue;
            }
            bool ok;
            if (type <= 0x26u) {
                const uint32_t v = Read32(a);
                ok = type == 0x20 ? v == w1 : type == 0x22 ? v != w1 : type == 0x24 ? v > w1 : v < w1;
            } else {
                const uint32_t v = Read16(a) & ~(w1 >> 16) & 0xFFFFu, x = w1 & 0xFFFFu;
                ok = type == 0x28 ? v == x : type == 0x2A ? v != x : type == 0x2C ? v > x : v < x;
            }
            if (!ok)
                skip = 1;
            continue;
        }
        if (ct == 0xE2u) {  // endif(s)
            const uint32_t n = std::max<uint32_t>(w0 & 0xFFu, 1u);
            skip = skip > (int)n ? skip - (int)n : 0;
            if (!skip) {
                if (w1 >> 16)
                    ba = w1 & 0xFFFF0000u;
                if (w1 & 0xFFFFu)
                    po = w1 << 16;
            }
            continue;
        }
        if (ct == 0xE0u) {  // full terminator
            skip = 0;
            ba = (w1 >> 16) ? (w1 & 0xFFFF0000u) : ba_default;
            po = (w1 & 0xFFFFu) ? (w1 << 16) : ba_default;
            continue;
        }
        if (ct == 0xF0u)
            break;
        if (skip) {
            if (type == 0x06u)  // string payload lines
                i += ((w1 + 7u) / 8u) * 2u;
            continue;
        }
        switch (type) {
        case 0x00u:
        case 0x02u:
        case 0x04u: {
            const uint32_t size = type == 0x00u ? 1u : type == 0x02u ? 2u : 4u;
            const uint32_t count = size == 4u ? 1u : (w1 >> 16) + 1u;
            if (InText(addr)) {
                DisableCode(c, "parche de codigo (el codigo esta recompilado)");
                break;
            }
            for (uint32_t k = 0; k < count; k++) {
                const uint32_t a = addr + k * size;
                if (!GuestPtr(a, size))
                    break;
                if (size == 1u)
                    *GuestPtr(a) = (uint8_t)w1;
                else if (size == 2u)
                    Write16(a, (uint16_t)w1);
                else
                    Write32(a, w1);
            }
            break;
        }
        case 0x06u: {  // string write: w1 bytes follow
            const uint32_t len = w1;
            if (InText(addr)) {
                DisableCode(c, "parche de codigo (el codigo esta recompilado)");
                break;
            }
            for (uint32_t k = 0; k < len; k++) {
                const size_t wi = i + 2 + k / 4;
                if (wi >= w.size() || !GuestPtr(addr + k))
                    break;
                *GuestPtr(addr + k) = (uint8_t)(w[wi] >> (24 - 8 * (k % 4)));
            }
            i += ((len + 7u) / 8u) * 2u;
            break;
        }
        default:
            if (ct == 0xC2u || ct == 0xC3u || ct == 0xC0u)
                DisableCode(c, "inserta ensamblador PowerPC (no aplicable a codigo recompilado)");
            else {
                char why[64];
                std::snprintf(why, sizeof why, "tipo %02X no soportado", ct);
                DisableCode(c, why);
            }
            break;
        }
    }
}

}  // namespace

void ModsLoadCheats(const std::filesystem::path& mods_dir, const std::vector<uint8_t>& dol) {
    g_gecko.clear();
    g_text_ranges.clear();
    if (dol.size() >= 0x100) {
        auto be = [&](size_t o) { return (uint32_t)dol[o] << 24 | dol[o + 1] << 16 | dol[o + 2] << 8 | dol[o + 3]; };
        for (int s = 0; s < 7; s++) {
            const uint32_t addr = be(0x48 + 4 * s), size = be(0x90 + 4 * s);
            if (addr && size)
                g_text_ranges.push_back({addr, addr + size});
        }
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(mods_dir, ec))
        return;
    for (const auto& mod : ModsEnabled(mods_dir))
        for (auto it = std::filesystem::recursive_directory_iterator(
                 mod, std::filesystem::directory_options::skip_permission_denied, ec);
             it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (ec)
                break;
            if (it->is_regular_file() && Lower(it->path().extension().string()) == ".ini")
                LoadGeckoFile(it->path(), mod.filename().string());
        }
}

void ModsCheatsTick() {
    for (auto& c : g_gecko)
        if (!c.disabled)
            RunCode(c);
}

}  // namespace sh
