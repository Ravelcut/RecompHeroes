// User settings (SonicHeroes.ini next to the executable): display mode and renderer options.
#include <atomic>
#include "runtime.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

extern "C" {
void VISetFrameBufferScale(float scale);
void AuroraSetViewportPolicy(int policy);  // 0 fit (keep 4:3), 1 stretch to the window
void AuroraGetRenderSize(uint32_t* width, uint32_t* height);
void aurora_set_fps_overlay(bool enabled);
void dol_aurora_set_frame_rate(int hz);
void aurora_set_side_bars(float fraction);
void aurora_set_logo_counter(const volatile std::uint32_t* counter);
void aurora_set_fullscreen(bool enabled);
void aurora_enable_vsync(bool enabled);
void aurora_set_vsync_mode(int mode);
void dol_aurora_set_present_pacing(int on);
struct AuroraRecompMenu {
    int* aspect;
    float* internal_scale;
    bool* model_shine;
    bool* texture_smooth;
    unsigned* anisotropy;
    bool* pillarbox_2d;
    bool* show_fps;
    bool* fullscreen;
    bool* hud_wide;
    int* vsync;
    int* volume;
    int* language;
    int* button_style;
    int* music_volume;
    int* sfx_volume;
    int* voice_volume;
    int* video_volume;
    int* hud_filter;
    void (*apply)();
    void (*save)();
    bool* mods;
    int (*mod_count)();
    const char* (*mod_name)(int);
    const char* (*mod_desc)(int);
    int (*mod_get)(int);
    void (*mod_set)(int, int);
    int (*mods_restart)();
    bool* hd_font;
    int* renderer;  // AuroraBackend, applies on restart
    bool* nitpick_team_select;
    int* subtitle_bg;
    int* subtitle_size;
    bool* nitpick_ring_lod;
    int* frame_rate;
    bool* pad_led;
    bool* skip_intro;
    bool* menus_4x3;
    int* hud_layout;       // replaces the hud_wide choice: 4:3 / 16:10 / 16:9
    bool* two_player_60;
    char* controls_pad;
    char* controls_keys;
    int* deadzone_left;
    int* deadzone_right;
    bool* invert_camera_x;
    bool* invert_camera_y;
    bool* main_menu_exit;
    bool* menu_east_back;
    bool* hold_b_skip_cutscene;
    bool* pause_modern;
    bool* skip_ending_credits;
    bool* nitpick_team_blast_homing;
    bool* menu_keep_bgm;
    bool* nitpick_team_blast_gate;
    bool* cheat_f4;
    bool* cheat_f12;
    bool* cheat_f5;
    bool* cheat_f10;
    bool* full_speed_moveset;
    bool* pal60_speed;
    int* rumble_strength;
    bool* cheat_rings999;
    bool* cheat_moonjump;
    bool* cheat_flyinf;
    bool* cheat_spboost;
    bool* cheat_sptime;
    bool* adv_actions;
    char* adv_action_pad;
    char* adv_action_keys;
};
void aurora_set_recomp_menu(const AuroraRecompMenu* menu);
void aurora_controls_apply(const char* pad, const char* keys);
}
namespace gxruntime::gxcore {
extern float g_perspective_x_scale;
extern float g_perspective_min_width;
extern std::uint32_t g_world_draw_count;
extern std::uint32_t g_movie_draw_count;
extern std::uint32_t g_still_draw_count;
extern std::uint32_t g_logo_draw_count;
extern bool g_texgen_normal_source;
extern int g_subtitle_bg;
extern float g_subtitle_scale;
extern bool g_hud_widescreen;
extern bool g_texture_smooth;
extern bool g_movie_pillarbox;
extern bool g_menu_4x3;
extern bool g_stage_active;
extern bool g_ui_smooth;
extern int g_ui_filter;
extern std::atomic_uint g_texture_replace_generation;
extern unsigned g_texture_anisotropy;
}

namespace sh {

void PcMenuInit();   // pc_previews.cpp
void HdTextInit();   // hd_text.cpp
void HdFontInit();   // hd_font.cpp
void PcMenuFrame();

Settings g_settings;
std::filesystem::path g_settings_path;
int g_menu_aspect = 0;

namespace {

const char kDefaultIni[] =
    "; Sonic Heroes - opciones de video\n"
    ";\n"
    "; aspect: 4:3 (original, con bandas laterales), 16:9 o auto (panoramico real con el\n"
    ";         aspecto de la ventana; amplia el campo de vision horizontal)\n"
    "aspect = 4:3\n"
    "; pillarbox_2d: en 16:9/auto, muestra los videos en 4:3 (bandas laterales)\n"
    "pillarbox_2d = true\n"
    "; menus_4_3: en 16:9/auto, muestra los menus en 4:3 (bandas laterales)\n"
    "menus_4_3 = true\n"
    "; hd_font: textos del juego redibujados en HD con la fuente Nunito\n"
    "hd_font = false\n"
    "; subtitle_bg: fondo detras de los subtitulos: no (como el juego), translucent o black\n"
    "subtitle_bg = no\n"
    "; subtitle_size: tamano de los subtitulos en % (50 a 100; 100 = como el juego)\n"
    "subtitle_size = 100\n"
    "; hud: HUD de los niveles en pantalla panoramica: 4:3 (centrado, como en la consola), 16:10 (a los\n"
    ";      bordes de un area 16:10, mas cerca del centro) o 16:9 (a los bordes de la ventana)\n"
    "hud = 4:3\n"
    "; model_shine: brillo de los modelos (reflejos de entorno en los personajes jugables; el resto no cambia)\n"
    "model_shine = true\n"
    "; hud_filter: filtro de iconos, HUD y menus: bilinear (suave), scale2x (escalado 4x pixel-art) u original\n"
    "hud_filter = bilinear\n"
    "; texture_filter: smooth (bilineal/trilineal, recomendado a alta resolucion) u original\n"
    "texture_filter = smooth\n"
    "; anisotropy: 1 = el de la consola (4x, solo suelo de los niveles), 0 = ninguno, 2-16 = en todo el escenario\n"
    "anisotropy = 8\n"
    "; show_fps: contador de FPS arriba a la izquierda\n"
    "show_fps = true\n"
    "; frame_rate: imagenes por segundo (60 = original; 120/144/165/180/195/240 interpolan entre frames del juego,\n"
    ";   la logica sigue a 60 Hz; +1 frame de retardo)\n"
    "frame_rate = 60\n"
    "; pad_led: luz del mando (PS4/PS5 y otros con LED) del color del lider del equipo en las fases\n"
    "; (azul velocidad, amarillo vuelo, rojo potencia) y del equipo en la seleccion de historia\n"
    "pad_led = true\n"
    "; internal_resolution: native (pixeles de la ventana), 75% / 50% de la ventana (graficas modestas,\n"
    ";   reescalado con enfoque) o un multiplo de 640x480 (1, 2, 3, 4...)\n"
    "internal_resolution = native\n"
    "; ventana inicial (0 = segun aspecto)\n"
    "window_width = 0\n"
    "window_height = 0\n"
    "fullscreen = false\n"
    "; vsync: on = vsync clasico; off = sin vsync (tearing, para FreeSync/G-Sync);\n"
    ";   fast = sin bloqueo y sin tearing, la imagen mas reciente en cada refresco\n"
    "vsync = fast\n"
    "; msaa: 1 o 4 (WebGPU no admite otros; 2 y 8 se toman como 4)\n"
    "msaa = 1\n"
    "; renderer: auto, d3d12, d3d11 (experimental) o vulkan (experimental); se aplica al reiniciar\n"
    "renderer = auto\n"
    "; update_check: al arrancar, mira si hay una version nueva en GitHub (true / false)\n"
    "update_check = true\n"
    "; directinput: mandos por DirectInput (solo Windows): auto, on u off\n"
    "directinput = auto\n"
    "; volume: volumen general 0-100\n"
    "volume = 100\n"
    "; music_volume / sfx_volume / voice_volume / video_volume: musica, efectos, voces y videos 0-100 (sobre el general)\n"
    "music_volume = 100\n"
    "sfx_volume = 100\n"
    "voice_volume = 100\n"
    "video_volume = 100\n"
    "; language: idioma del juego: en, de, fr, es, it o auto (el de Windows)\n"
    "language = auto\n"
    "; buttons: iconos de botones: auto (segun el mando), gamecube, xbox o playstation\n"
    "buttons = auto\n"
    "; controls_pad / controls_keys: botones del mando y teclas cambiados en Opciones PC > Controles\n"
    ";   (accion=boton|accion=boton...; vacio = los de fabrica)\n"
    "controls_pad = \n"
    "controls_keys = \n"
    "; deadzone_left / deadzone_right: zona muerta del stick izquierdo / derecho (stick C, camara) en %\n"
    ";   (0 a 50; circular, el resto del recorrido se reescala) u original (como hasta ahora: 24 % por eje)\n"
    "deadzone_left = original\n"
    "deadzone_right = original\n"
    "; invert_camera_x / invert_camera_y: invierte el eje X / Y de la camara (stick derecho o C y sus\n"
    ";   teclas: primera persona del juego; L/R no cambian)\n"
    "invert_camera_x = false\n"
    "invert_camera_y = false\n"
    "; mods: carga la carpeta mods\\ (packs de texturas de Dolphin y archivos del disco)\n"
    "mods = false\n"
    "; nitpicks: detalles del juego original que se pueden pulir (false = como en la consola)\n"
    "; nitpick_team_select: seleccion de equipo con los personajes completos desde el primer frame\n"
    ";   (el juego oculta 2 frames parpados, pestanas y alas de los recien elegidos)\n"
    "nitpick_team_select = false\n"
    "; nitpick_ring_lod: los anillos lejanos mantienen el modelo completo\n"
    ";   (el juego los cambia por un modelo de pocos poligonos a partir de cierta distancia)\n"
    "nitpick_ring_lod = false\n"
    "; two_player_60fps: modo 2 jugadores (pantalla partida) a 60 FPS (el juego: 30)\n"
    "two_player_60fps = true\n"
    "; skip_intro: al arrancar, sin logos: directo a PULSA START\n"
    "skip_intro = false\n"
    "; menu_east_back: mandos Xbox/PS: B / Circulo = atras en los menus\n"
    "menu_east_back = false\n"
    "; pause_modern: en la pausa, A elige y START / Atras la cierran\n"
    "pause_modern = false\n"
    "; hold_b_skip: mantener Atras salta las cinematicas de las fases\n"
    "hold_b_skip = false\n"
    "; skip_ending_credits: START salta los videos finales y los creditos\n"
    "skip_ending_credits = false\n"
    "; nitpick_team_blast_homing: el Homing Attack puede fijar las capsulas de Team Blast\n"
    "nitpick_team_blast_homing = false\n"
    "; nitpick_team_blast_gate: un Team Blast junto a un transformador ya no se queda atascado\n"
    "nitpick_team_blast_gate = false\n"
    "; full_speed_moveset: Amy y Espio con todos los movimientos de velocidad\n"
    "full_speed_moveset = false\n"
    "; pal60_speed: como la version PAL EUR a 60 Hz: fases al 120 %, menus a velocidad normal\n"
    "pal60_speed = false\n"
    "; rumble_strength: fuerza de la vibracion del mando 0-100 (0 = sin vibracion; el juego la pide si esta activada en sus Opciones)\n"
    "rumble_strength = 100\n"
    "; menu_keep_bgm: musica en Opciones y Archivos de guardado, como en la version de PC\n"
    "menu_keep_bgm = false\n"
    "; cheat_f4 / _f12 / _f5 / _f10: trucos de teclado activos (camara libre, Team Blast lleno,\n"
    ";   victoria instantanea, ocultar HUD)\n"
    "cheat_f4 = false\n"
    "cheat_f12 = false\n"
    "cheat_f5 = false\n"
    "cheat_f10 = false\n"
    "; cheat_rings999 / _moonjump / _flyinf / _spboost / _sptime: anillos siempre en 999, moon jump (A en el aire),\n"
    ";   vuelo infinito, impulso y tiempo infinitos en las fases especiales\n"
    "cheat_rings999 = false\n"
    "cheat_moonjump = false\n"
    "cheat_flyinf = false\n"
    "cheat_spboost = false\n"
    "cheat_sptime = false\n";

std::string Trim(std::string s) {
    while (!s.empty() && isspace((unsigned char)s.back()))
        s.pop_back();
    size_t i = 0;
    while (i < s.size() && isspace((unsigned char)s[i]))
        i++;
    return s.substr(i);
}

bool ParseBool(const std::string& v) { return v == "true" || v == "1" || v == "yes" || v == "on"; }

const char* const kLanguageCodes[] = {"en", "de", "fr", "es", "it"};

// Dead zone: "original" (or anything not a number) = -1, else percent 0..50 ("15" or "15%").
int ParseDeadZone(const std::string& v) {
    return !v.empty() && std::isdigit((unsigned char)v[0]) ? std::clamp(std::atoi(v.c_str()), 0, 50) : -1;
}
std::string DeadZoneName(int pct) { return pct < 0 ? "original" : std::to_string(pct > 50 ? 50 : pct); }

int SystemLanguage() {
#ifdef _WIN32
    switch (PRIMARYLANGID(GetUserDefaultUILanguage())) {
    case LANG_GERMAN: return 1;
    case LANG_FRENCH: return 2;
    case LANG_SPANISH: return 3;
    case LANG_ITALIAN: return 4;
    default: return 0;
    }
#else
    // LANGUAGE / LC_ALL / LC_MESSAGES / LANG, e.g. "es_ES.UTF-8".
    const char* lang = nullptr;
    for (const char* v : {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"})
        if (const char* e = std::getenv(v); e && *e) {
            lang = e;
            break;
        }
    if (lang == nullptr)
        return 0;
    const std::string l(lang, std::min<size_t>(2, std::strlen(lang)));
    return l == "de" ? 1 : l == "fr" ? 2 : l == "es" ? 3 : l == "it" ? 4 : 0;
#endif
}

}  // namespace

// After an update the player's ini lacks the options added since: append each missing one with its
// comment lines and default value (from kDefaultIni), so every option shows up in the file. Values
// already in the ini are never touched.
static void AddMissingKeys(const std::filesystem::path& path, const std::map<std::string, std::string>& kv) {
    std::istringstream def(kDefaultIni);
    std::string line, block, add;
    int added = 0;
    while (std::getline(def, line)) {
        block += line + "\n";
        if (line.empty() || line[0] == ';')
            continue;  // comment: belongs to the next key
        const size_t eq = line.find('=');
        if (eq != std::string::npos) {
            std::string k = Trim(line.substr(0, eq));
            std::transform(k.begin(), k.end(), k.begin(), ::tolower);
            if (kv.find(k) == kv.end()) {
                add += block;
                ++added;
            }
        }
        block.clear();
    }
    if (added == 0)
        return;
    {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (f && f.tellg() > 0) {
            f.seekg(-1, std::ios::end);
            char last = 0;
            f.get(last);
            if (last != '\n')
                add.insert(add.begin(), '\n');
        }
    }
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out << add;
    Log("settings: %d opciones nuevas anadidas al ini (valores por defecto)", added);
}

void SettingsLoad(const std::filesystem::path& path) {
    g_settings_path = path;
    std::ifstream in(path);
    if (!in) {
        std::ofstream out(path, std::ios::binary);
        out << kDefaultIni;
        in.open(path);
    }
    std::map<std::string, std::string> kv;
    std::string line;
    while (std::getline(in, line)) {
        // Older controls_keys records used SDL's literal ';' as a value.
        size_t c = line.find(';');
        if (c != std::string::npos && Trim(line.substr(0, line.find('='))) == "controls_keys") {
            while (c != std::string::npos && c > 0 && line[c - 1] == '=' &&
                   (c + 1 == line.size() || line[c + 1] == '|' || line[c + 1] == '\r' || line[c + 1] == ' '))
                c = line.find(';', c + 1);
        }
        if (c != std::string::npos)
            line.resize(c);
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string k = Trim(line.substr(0, eq)), v = Trim(line.substr(eq + 1));
        std::transform(k.begin(), k.end(), k.begin(), ::tolower);
        if (k != "mods_disabled" && k != "controls_pad" && k != "controls_keys")  // kept as written
            std::transform(v.begin(), v.end(), v.begin(), [](char ch) { return (char)std::tolower((unsigned char)ch); });
        kv[k] = v;
    }
    in.close();
    // hud_16_9 (before 0.9.4) became hud: its value carries over instead of hud's default being added.
    if (auto it = kv.find("hud_16_9"); it != kv.end() && kv.find("hud") == kv.end())
        kv["hud"] = ParseBool(it->second) ? "16:9" : "4:3";
    AddMissingKeys(path, kv);
    Settings& s = g_settings;
    if (auto it = kv.find("aspect"); it != kv.end()) {
        if (it->second == "16:9")
            s.aspect = Aspect::Wide16x9;
        else if (it->second == "auto")
            s.aspect = Aspect::Auto;
        else
            s.aspect = Aspect::Standard4x3;
    }
    if (auto it = kv.find("internal_resolution"); it != kv.end())
    {
        // native | 75% | 50% (fraction of the window's pixels, for weak GPUs) | multiple of 640x480
        const std::string& v = it->second;
        if (v == "native")
            s.internal_scale = 0.f;
        else if (!v.empty() && v.back() == '%')
            s.internal_scale = -std::clamp((float)std::atof(v.c_str()), 25.f, 100.f) / 100.f;
        else
            s.internal_scale = std::clamp((float)std::atof(v.c_str()), 0.f, 8.f);
        if (s.internal_scale == -1.f)
            s.internal_scale = 0.f;
    }
    if (auto it = kv.find("window_width"); it != kv.end())
        s.window_width = (unsigned)std::atoi(it->second.c_str());
    if (auto it = kv.find("window_height"); it != kv.end())
        s.window_height = (unsigned)std::atoi(it->second.c_str());
    if (auto it = kv.find("fullscreen"); it != kv.end())
        s.fullscreen = ParseBool(it->second);
    if (auto it = kv.find("show_fps"); it != kv.end())
        s.show_fps = ParseBool(it->second);
    if (auto it = kv.find("frame_rate"); it != kv.end())
        s.frame_rate = std::clamp(std::atoi(it->second.c_str()), 60, 360);
    if (auto it = kv.find("texture_filter"); it != kv.end())
        s.texture_smooth = it->second != "original";
    if (auto it = kv.find("anisotropy"); it != kv.end())
        s.anisotropy = (unsigned)std::clamp(std::atoi(it->second.c_str()), 0, 16);
    if (auto it = kv.find("hud_smooth"); it != kv.end())  // legacy key
        s.hud_filter = ParseBool(it->second) ? 1 : 0;
    if (auto it = kv.find("hud_filter"); it != kv.end())
        s.hud_filter = it->second == "original" || it->second == "nearest" ? 0 : it->second == "scale2x" ? 2 : 1;
    if (auto it = kv.find("model_shine"); it != kv.end())
        s.model_shine = ParseBool(it->second);
    if (auto it = kv.find("hud_16_9"); it != kv.end())  // before 0.9.4
        s.hud_layout = ParseBool(it->second) ? 2 : 0;
    if (auto it = kv.find("hud"); it != kv.end())
        s.hud_layout = it->second == "16:9" ? 2 : it->second == "16:10" ? 1 : 0;
    s.hud_wide = s.hud_layout != 0;
    if (auto it = kv.find("pillarbox_2d"); it != kv.end())
        s.pillarbox_2d = ParseBool(it->second);
    if (auto it = kv.find("menus_4_3"); it != kv.end())
        s.menus_4x3 = ParseBool(it->second);
    if (auto it = kv.find("hd_font"); it != kv.end())
        s.hd_font = ParseBool(it->second);
    if (auto it = kv.find("subtitle_bg"); it != kv.end())
        s.subtitle_bg = it->second == "black" ? 2 : it->second == "translucent" ? 1 : 0;
    if (auto it = kv.find("subtitle_size"); it != kv.end())
        s.subtitle_size = std::clamp(std::atoi(it->second.c_str()), 50, 100);
    if (auto it = kv.find("nitpick_team_select"); it != kv.end())
        s.nitpick_team_select = ParseBool(it->second);
    if (auto it = kv.find("nitpick_ring_lod"); it != kv.end())
        s.nitpick_ring_lod = ParseBool(it->second);
    if (auto it = kv.find("two_player_60fps"); it != kv.end())
        s.two_player_60 = ParseBool(it->second);
    if (auto it = kv.find("deadzone_left"); it != kv.end())
        s.deadzone_left = ParseDeadZone(it->second);
    if (auto it = kv.find("deadzone_right"); it != kv.end())
        s.deadzone_right = ParseDeadZone(it->second);
    if (auto it = kv.find("invert_camera_x"); it != kv.end())
        s.invert_camera_x = ParseBool(it->second);
    if (auto it = kv.find("invert_camera_y"); it != kv.end())
        s.invert_camera_y = ParseBool(it->second);
    if (auto it = kv.find("skip_intro"); it != kv.end())
        s.skip_intro = ParseBool(it->second);
    s.main_menu_exit = true;  // always on (user 2026-12-13): not an option any more
    if (auto it = kv.find("menu_east_back"); it != kv.end())
        s.menu_east_back = ParseBool(it->second);
    for (auto [key, b] : {std::pair{"cheat_f4", &s.cheat_f4}, std::pair{"cheat_f12", &s.cheat_f12},
                          std::pair{"cheat_f5", &s.cheat_f5}, std::pair{"cheat_f10", &s.cheat_f10},
                          std::pair{"cheat_rings999", &s.cheat_rings999}, std::pair{"cheat_moonjump", &s.cheat_moonjump}, std::pair{"cheat_flyinf", &s.cheat_flyinf}, std::pair{"cheat_spboost", &s.cheat_spboost}, std::pair{"cheat_sptime", &s.cheat_sptime}})
        if (auto it = kv.find(key); it != kv.end())
            *b = ParseBool(it->second);
    if (auto it = kv.find("hold_b_skip"); it != kv.end())
        s.hold_b_skip_cutscene = ParseBool(it->second);
    if (auto it = kv.find("pause_modern"); it != kv.end())
        s.pause_modern = ParseBool(it->second);
    if (auto it = kv.find("skip_ending_credits"); it != kv.end())
        s.skip_ending_credits = ParseBool(it->second);
    if (auto it = kv.find("nitpick_team_blast_homing"); it != kv.end())
        s.nitpick_team_blast_homing = ParseBool(it->second);
    if (auto it = kv.find("nitpick_team_blast_gate"); it != kv.end())
        s.nitpick_team_blast_gate = ParseBool(it->second);
    if (auto it = kv.find("full_speed_moveset"); it != kv.end())
        s.full_speed_moveset = ParseBool(it->second);
    if (auto it = kv.find("pal60_speed"); it != kv.end())
        s.pal60_speed = ParseBool(it->second);
    if (auto it = kv.find("rumble_strength"); it != kv.end())
        s.rumble_strength = std::clamp(std::atoi(it->second.c_str()), 0, 100);
    if (auto it = kv.find("menu_keep_bgm"); it != kv.end())
        s.menu_keep_bgm = ParseBool(it->second);
    if (auto it = kv.find("pad_led"); it != kv.end())
        s.pad_led = ParseBool(it->second);
    if (auto it = kv.find("clear_cache_on_exit"); it != kv.end())
        s.clear_cache_on_exit = ParseBool(it->second);
    if (auto it = kv.find("directinput"); it != kv.end())
        s.directinput = it->second;
#ifdef _WIN32
    // Read by aurora's input initialize (DirectInput auto probe, #85).
    _putenv_s("SH_DIRECTINPUT", s.directinput.c_str());
#endif
    if (auto it = kv.find("update_check"); it != kv.end())
        s.update_check = ParseBool(it->second);
    if (auto it = kv.find("volume"); it != kv.end())
        s.volume = std::clamp(std::atoi(it->second.c_str()), 0, 100);
    if (auto it = kv.find("music_volume"); it != kv.end())
        s.music_volume = std::clamp(std::atoi(it->second.c_str()), 0, 100);
    if (auto it = kv.find("sfx_volume"); it != kv.end())
        s.sfx_volume = std::clamp(std::atoi(it->second.c_str()), 0, 100);
    if (auto it = kv.find("voice_volume"); it != kv.end())
        s.voice_volume = std::clamp(std::atoi(it->second.c_str()), 0, 100);
    if (auto it = kv.find("video_volume"); it != kv.end())
        s.video_volume = std::clamp(std::atoi(it->second.c_str()), 0, 100);
    if (auto it = kv.find("vsync"); it != kv.end()) {  // true / false: the old switch, false being fast (mailbox)
        const std::string& v = it->second;
        s.vsync = v == "on" ? 0 : v == "off" ? 1 : v == "fast" ? 2 : ParseBool(v) ? 0 : 2;
    }
    if (auto it = kv.find("mods"); it != kv.end())
        s.mods = ParseBool(it->second);
    if (auto it = kv.find("mods_disabled"); it != kv.end())
        s.mods_disabled = it->second;
    if (auto it = kv.find("controls_pad"); it != kv.end())
        std::snprintf(s.controls_pad, sizeof s.controls_pad, "%s", it->second.c_str());
    if (auto it = kv.find("controls_keys"); it != kv.end())
        std::snprintf(s.controls_keys, sizeof s.controls_keys, "%s", it->second.c_str());
    if (auto it = kv.find("adv_actions"); it != kv.end())
        s.adv_actions = ParseBool(it->second);
    if (auto it = kv.find("adv_action_pad"); it != kv.end())
        std::snprintf(s.adv_action_pad, sizeof s.adv_action_pad, "%s", it->second.c_str());
    if (auto it = kv.find("adv_action_keys"); it != kv.end())
        std::snprintf(s.adv_action_keys, sizeof s.adv_action_keys, "%s", it->second.c_str());
    s.language = SystemLanguage();
    if (auto it = kv.find("buttons"); it != kv.end()) {
        const char* const styles[] = {"auto", "gamecube", "xbox", "playstation"};
        for (int i = 0; i < 4; i++)
            if (it->second == styles[i])
                s.button_style = i;
    }
    if (auto it = kv.find("language"); it != kv.end())
        for (int i = 0; i < 5; i++)
            if (it->second == kLanguageCodes[i])
                s.language = i;
    if (auto it = kv.find("renderer"); it != kv.end()) {
        const std::string& v = it->second;
        s.renderer = v == "d3d12" ? 2 : v == "d3d11" ? 1 : v == "vulkan" ? 4 : 0;
    }
    if (auto it = kv.find("msaa"); it != kv.end()) {
        const int m = std::atoi(it->second.c_str());
        s.msaa = m > 1 ? 4u : 1u;  // WebGPU: sampleCount 1 o 4 (8 abortaba Dawn Vulkan, #32)
    }
    if (s.window_width == 0 || s.window_height == 0) {
        if (s.aspect == Aspect::Standard4x3) {
            s.window_width = 1280;
            s.window_height = 960;
        } else {
            s.window_width = 1600;
            s.window_height = 900;
        }
    }
    // Values from older versions (vsync true/false, msaa 2/8): write back what the game uses, so the
    // launcher, which only knows the current values, shows them.
    const auto outdated = [&](const char* key, std::initializer_list<const char*> current) {
        const auto it = kv.find(key);
        if (it == kv.end())
            return false;
        for (const char* c : current)
            if (it->second == c)
                return false;
        return true;
    };
    if (outdated("vsync", {"on", "off", "fast"}) || outdated("msaa", {"1", "4"}))
        SettingsSave();
    Log("settings: aspect=%d internal=%.1f window=%ux%u fullscreen=%d vsync=%d msaa=%u", (int)s.aspect,
        s.internal_scale, s.window_width, s.window_height, s.fullscreen, s.vsync, s.msaa);
}

void SettingsSave() {
    // Rewrite known keys in place, keep comments and unknown lines.
    const Settings& s = g_settings;
    char res[16];
    if (s.internal_scale < 0.f)
        std::snprintf(res, sizeof res, "%d%%", (int)std::lround(-s.internal_scale * 100.f));
    else if (s.internal_scale == 0.f)
        std::snprintf(res, sizeof res, "native");
    else
        std::snprintf(res, sizeof res, "%g", s.internal_scale);
    const std::map<std::string, std::string> values = {
        {"aspect", s.aspect == Aspect::Wide16x9 ? "16:9" : s.aspect == Aspect::Auto ? "auto" : "4:3"},
        {"internal_resolution", res},
        {"fullscreen", s.fullscreen ? "true" : "false"},
        {"pillarbox_2d", s.pillarbox_2d ? "true" : "false"},
        {"menus_4_3", s.menus_4x3 ? "true" : "false"},
        {"hd_font", s.hd_font ? "true" : "false"},
        {"subtitle_bg", s.subtitle_bg == 2 ? "black" : s.subtitle_bg == 1 ? "translucent" : "no"},
        {"subtitle_size", std::to_string(s.subtitle_size)},
        {"renderer", s.renderer == 2 ? "d3d12" : s.renderer == 1 ? "d3d11" : s.renderer == 4 ? "vulkan" : "auto"},
        {"clear_cache_on_exit", s.clear_cache_on_exit ? "true" : "false"},
        {"update_check", s.update_check ? "true" : "false"},
        {"directinput", s.directinput},
        {"hud", std::array<const char*, 3>{"4:3", "16:10", "16:9"}[std::clamp(s.hud_layout, 0, 2)]},
        {"model_shine", s.model_shine ? "true" : "false"},
        {"hud_filter", s.hud_filter == 0 ? "original" : s.hud_filter == 2 ? "scale2x" : "bilinear"},
        {"texture_filter", s.texture_smooth ? "smooth" : "original"},
        {"anisotropy", std::to_string(s.anisotropy)},
        {"show_fps", s.show_fps ? "true" : "false"},
        {"frame_rate", std::to_string(s.frame_rate)},
        {"vsync", std::array<const char*, 3>{"on", "off", "fast"}[std::clamp(s.vsync, 0, 2)]},
        {"msaa", s.msaa > 1 ? "4" : "1"},
        {"volume", std::to_string(s.volume)},
        {"music_volume", std::to_string(s.music_volume)},
        {"sfx_volume", std::to_string(s.sfx_volume)},
        {"voice_volume", std::to_string(s.voice_volume)},
        {"video_volume", std::to_string(s.video_volume)},
        {"language", kLanguageCodes[std::clamp(s.language, 0, 4)]},
        {"buttons", std::array<const char*, 4>{"auto", "gamecube", "xbox", "playstation"}[std::clamp(s.button_style, 0, 3)]},
        {"mods", s.mods ? "true" : "false"},
        {"mods_disabled", s.mods_disabled},
        {"controls_pad", s.controls_pad},
        {"controls_keys", s.controls_keys},
        {"adv_actions", s.adv_actions ? "true" : "false"},
        {"adv_action_pad", s.adv_action_pad},
        {"adv_action_keys", s.adv_action_keys},
        {"nitpick_team_select", s.nitpick_team_select ? "true" : "false"},
        {"nitpick_ring_lod", s.nitpick_ring_lod ? "true" : "false"},
        {"two_player_60fps", s.two_player_60 ? "true" : "false"},
        {"deadzone_left", DeadZoneName(s.deadzone_left)},
        {"deadzone_right", DeadZoneName(s.deadzone_right)},
        {"invert_camera_x", s.invert_camera_x ? "true" : "false"},
        {"invert_camera_y", s.invert_camera_y ? "true" : "false"},
        {"skip_intro", s.skip_intro ? "true" : "false"},
        {"menu_east_back", s.menu_east_back ? "true" : "false"},
        {"hold_b_skip", s.hold_b_skip_cutscene ? "true" : "false"},
        {"pause_modern", s.pause_modern ? "true" : "false"},
        {"skip_ending_credits", s.skip_ending_credits ? "true" : "false"},
        {"nitpick_team_blast_homing", s.nitpick_team_blast_homing ? "true" : "false"},
        {"nitpick_team_blast_gate", s.nitpick_team_blast_gate ? "true" : "false"},
        {"full_speed_moveset", s.full_speed_moveset ? "true" : "false"},
        {"pal60_speed", s.pal60_speed ? "true" : "false"},
        {"rumble_strength", std::to_string(s.rumble_strength)},
        {"menu_keep_bgm", s.menu_keep_bgm ? "true" : "false"},
        {"cheat_f4", s.cheat_f4 ? "true" : "false"},
        {"cheat_f12", s.cheat_f12 ? "true" : "false"},
        {"cheat_f5", s.cheat_f5 ? "true" : "false"},
        {"cheat_f10", s.cheat_f10 ? "true" : "false"},
        {"cheat_rings999", s.cheat_rings999 ? "true" : "false"},
        {"cheat_moonjump", s.cheat_moonjump ? "true" : "false"},
        {"cheat_flyinf", s.cheat_flyinf ? "true" : "false"},
        {"cheat_spboost", s.cheat_spboost ? "true" : "false"},
        {"cheat_sptime", s.cheat_sptime ? "true" : "false"},
        {"pad_led", s.pad_led ? "true" : "false"},
    };
    std::vector<std::string> lines;
    std::map<std::string, bool> written;
    {
        std::ifstream in(g_settings_path);
        std::string line;
        bool retired = false;  // keyboard_player (now coop.cpp: the last device used): its line and comment go
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.rfind("; keyboard_player:", 0) == 0 || (retired && line.rfind(";     ", 0) == 0) ||
                line.rfind("keyboard_player", 0) == 0) {
                retired = true;
                continue;
            }
            retired = false;
            const size_t eq = line.find('=');
            if (eq != std::string::npos && line[0] != ';') {
                std::string k = Trim(line.substr(0, eq));
                std::transform(k.begin(), k.end(), k.begin(), ::tolower);
                if (auto it = values.find(k); it != values.end()) {
                    line = k + " = " + it->second;
                    written[k] = true;
                }
            }
            lines.push_back(line);
        }
    }
    for (const auto& [k, v] : values)
        if (!written[k])
            lines.push_back(k + " = " + v);
    std::ofstream out(g_settings_path, std::ios::binary | std::ios::trunc);
    for (const std::string& l : lines)
        out << l << "\n";
    Log("settings: saved %s", g_settings_path.string().c_str());
}

static void MenuApply() {
    g_settings.hud_wide = g_settings.hud_layout != 0;
    g_settings.aspect = g_menu_aspect == 1 ? Aspect::Wide16x9 : g_menu_aspect == 2 ? Aspect::Auto : Aspect::Standard4x3;
    SettingsApplyRenderer();
}

// More than 60 FPS (frame interpolation) only inside levels: the title, menus, team select and
// videos stay at the game's own 60. Called on every REL link/unlink and settings change (reask:
// the option was applied again: the pace guard measures anew even with the same value).
void ApplyFrameRate(bool reask) {
    int hz = g_settings.frame_rate;
    if (const char* e = std::getenv("SH_INTERP"))  // tests: SH_INTERP=120
        hz = std::atoi(e);
    if (!StageLoaded() || MovieLoaded())  // prerendered videos: never interpolated (#95)
        hz = 60;
    static int applied = -1;
    if (hz != applied || (reask && hz > 60)) {
        applied = hz;
        dol_aurora_set_frame_rate(hz);
        PerfTargetHz(hz);
    }
}

void SettingsApplyRenderer() {
    // RecompLauncher Big Picture starts full screen for that run (main.cpp) without touching the ini:
    // there only a change of the full screen option itself switches mode.
    static const bool big_picture = [] {
        const char* m = std::getenv("RECOMPLAUNCHER_MODE");
        return m != nullptr && std::strcmp(m, "bigpicture") == 0;
    }();
    static int applied_fullscreen = -1;
    if (!big_picture || (applied_fullscreen != -1 && applied_fullscreen != (int)g_settings.fullscreen))
        aurora_set_fullscreen(g_settings.fullscreen);
    applied_fullscreen = (int)g_settings.fullscreen;
    static int applied_vsync = -1;
    if (applied_vsync != -1 && applied_vsync != g_settings.vsync)
        aurora_set_vsync_mode(g_settings.vsync);
    applied_vsync = g_settings.vsync;
    // Without vsync (mailbox) presents are paced on the game's retrace (#70). SH_PRESENT_PACING=0/1.
    {
        const char* e = std::getenv("SH_PRESENT_PACING");
        dol_aurora_set_present_pacing(e != nullptr && *e ? std::atoi(e) : g_settings.vsync != 0);
    }
    gxruntime::gxcore::g_texgen_normal_source = g_settings.model_shine;
    ApplyHudMode();
    ApplyRingLod();
    ApplyTeamBlastHoming();
    ButtonIconsUpdate();
    gxruntime::gxcore::g_texture_smooth = g_settings.texture_smooth;
    gxruntime::gxcore::g_movie_pillarbox = g_settings.pillarbox_2d;
    // "Fuente HD": switched (with its cache flush and preparation) by MenuWordsFrame, game thread.
    gxruntime::gxcore::g_ui_filter = g_settings.hud_filter;
    gxruntime::gxcore::g_subtitle_bg = g_settings.subtitle_bg;
    gxruntime::gxcore::g_subtitle_scale = float(std::clamp(g_settings.subtitle_size, 50, 100)) / 100.f;
    if (gxruntime::gxcore::g_ui_smooth != (g_settings.hud_filter == 2)) {
        gxruntime::gxcore::g_ui_smooth = g_settings.hud_filter == 2;
        ++gxruntime::gxcore::g_texture_replace_generation;  // drop cached decodes
    }
    gxruntime::gxcore::g_texture_anisotropy = g_settings.anisotropy;
    aurora_set_fps_overlay(g_settings.show_fps);
    ApplyFrameRate(true);
    static AuroraRecompMenu menu{};
    if (menu.aspect == nullptr) {
        g_menu_aspect = g_settings.aspect == Aspect::Wide16x9 ? 1 : g_settings.aspect == Aspect::Auto ? 2 : 0;
        menu = {&g_menu_aspect,        &g_settings.internal_scale, &g_settings.model_shine,
                &g_settings.texture_smooth, &g_settings.anisotropy, &g_settings.pillarbox_2d,
                &g_settings.show_fps,  &g_settings.fullscreen,     &g_settings.hud_wide, &g_settings.vsync,
                &g_settings.volume,    &g_settings.language, &g_settings.button_style,
                &g_settings.music_volume, &g_settings.sfx_volume, &g_settings.voice_volume, &g_settings.video_volume, &g_settings.hud_filter, &MenuApply,
                &SettingsSave, &g_settings.mods, &ModsCount, &ModsName, &ModsDesc, &ModsGet, &ModsSet,
                &ModsNeedRestart, &g_settings.hd_font, &g_settings.renderer,
                &g_settings.nitpick_team_select, &g_settings.subtitle_bg, &g_settings.subtitle_size,
                &g_settings.nitpick_ring_lod, &g_settings.frame_rate, &g_settings.pad_led,
                &g_settings.skip_intro, &g_settings.menus_4x3, &g_settings.hud_layout,
                &g_settings.two_player_60, g_settings.controls_pad,
                g_settings.controls_keys, &g_settings.deadzone_left,
                &g_settings.deadzone_right, &g_settings.invert_camera_x, &g_settings.invert_camera_y,
                &g_settings.main_menu_exit, &g_settings.menu_east_back,
                &g_settings.hold_b_skip_cutscene, &g_settings.pause_modern, &g_settings.skip_ending_credits,
                &g_settings.nitpick_team_blast_homing, &g_settings.menu_keep_bgm,
                &g_settings.nitpick_team_blast_gate,
                &g_settings.cheat_f4, &g_settings.cheat_f12, &g_settings.cheat_f5, &g_settings.cheat_f10,
                &g_settings.full_speed_moveset, &g_settings.pal60_speed, &g_settings.rumble_strength,
                &g_settings.cheat_rings999, &g_settings.cheat_moonjump, &g_settings.cheat_flyinf, &g_settings.cheat_spboost, &g_settings.cheat_sptime,
                &g_settings.adv_actions, g_settings.adv_action_pad, g_settings.adv_action_keys};
        aurora_set_recomp_menu(&menu);
        aurora_controls_apply(g_settings.controls_pad, g_settings.controls_keys);  // Controles remap
        aurora_set_logo_counter(&gxruntime::gxcore::g_logo_draw_count);
        PcMenuInit();
        HdTextInit();
        HdFontInit();
    }
    AuroraSetViewportPolicy(g_settings.aspect == Aspect::Standard4x3 ? 0 : 1);
    VISetFrameBufferScale(g_settings.internal_scale);
    SettingsUpdateFrame();
}

void SettingsUpdateFrame() {
    static bool s_in_menu_frame = false;  // PcMenuFrame may re-apply settings (re-enters here)
    if (!s_in_menu_frame) {
        s_in_menu_frame = true;
        PcMenuFrame();
        s_in_menu_frame = false;
    }
    float xs = 1.f;
    bool wide = g_settings.aspect != Aspect::Standard4x3;
    if (wide) {
        uint32_t w = 0, h = 0;
        AuroraGetRenderSize(&w, &h);
        if (w && h) {
            const float aspect = (float)w / (float)h;
            if (aspect > 4.f / 3.f)
                xs = (4.f / 3.f) / aspect;
        }
    }
    gxruntime::gxcore::g_perspective_x_scale = xs;
    // Video playing (new FMV frames lately) in 4:3: black side bars over the EFB clear colour.
    static std::uint32_t s_movie_seen = 0;
    // Off at the start: the boot logos' first frame gets its bars from aurora (aurora_set_logo_counter,
    // #124); 30 frames on here covered the first second of PRESS START with skip_intro.
    static int s_movie_hold = 0;
    // Full-screen stills drawn in 4:3 count too (their texture is decoded once, then only drawn).
    const std::uint32_t movie_or_still = gxruntime::gxcore::g_movie_draw_count + gxruntime::gxcore::g_still_draw_count;
    static int s_full_recent = 0;  // a video frame or full-screen still in the last frames
    if (movie_or_still != s_movie_seen) {
        s_movie_seen = movie_or_still;
        s_movie_hold = 30;
        s_full_recent = 3;
    } else {
        if (s_movie_hold > 0)
            --s_movie_hold;
        if (s_full_recent > 0)
            --s_full_recent;
    }
    // Also while the movie module is linked: an ending video stops before the module does (its last
    // 14-41 s, the staff roll over black) and the bars went away there, showing the white EFB clear.
    const bool bars = s_movie_hold > 0 || MovieLoaded();
    // Menus (no level loaded) in 4:3 with the same bars; a video or still follows its own option.
    const bool menu43 = g_settings.menus_4x3 && !gxruntime::gxcore::g_stage_active && xs < 1.f;
    gxruntime::gxcore::g_menu_4x3 = menu43;
    // Videos stretched (option off): no bars over a stretched frame; the logos drawn between them
    // (Dolby) are menus and keep theirs, the EFB clear beside them is not black.
    // Boot logos: always 4:3, their bars drawn by aurora in each frame that draws one
    // (aurora_set_logo_counter): a hold here kept them over the first frames of the title.
    const bool side = (bars && g_settings.pillarbox_2d) ||
                      (menu43 && (g_settings.pillarbox_2d || s_full_recent == 0));
    aurora_set_side_bars(side && xs < 1.f ? (1.f - xs) * 0.5f : 0.f);
    // Videos (#95): while the movie module is linked, a second without a new frame is logged (a black
    // video), and the total at the end. SH_MOVIE_LOG=1: every second.
    static bool s_mv = false;
    static std::uint32_t s_mv_c0 = 0, s_mv_sec_c = 0, s_mv_gaps = 0;
    static std::chrono::steady_clock::time_point s_mv_t0, s_mv_sec;
    const auto now = std::chrono::steady_clock::now();
    const std::uint32_t mc = gxruntime::gxcore::g_movie_draw_count;
    if (MovieLoaded()) {
        if (!s_mv) {
            s_mv = true;
            s_mv_t0 = s_mv_sec = now;
            s_mv_c0 = s_mv_sec_c = mc;
            s_mv_gaps = 0;
        } else if (now - s_mv_sec >= std::chrono::seconds(1)) {
            static const bool verbose = std::getenv("SH_MOVIE_LOG") != nullptr;
            const std::uint32_t n = mc - s_mv_sec_c;
            const double t = std::chrono::duration<double>(now - s_mv_t0).count();
            if (verbose || (n == 0 && mc != s_mv_c0))
                Log("video: %u fotogramas en el segundo %.0f", n, t);
            if (n == 0 && mc != s_mv_c0)
                ++s_mv_gaps;
            s_mv_sec = now;
            s_mv_sec_c = mc;
        }
    } else if (s_mv) {
        s_mv = false;
        Log("video: fin, %u fotogramas en %.1f s, %u s sin fotogramas", mc - s_mv_c0,
            std::chrono::duration<double>(now - s_mv_t0).count(), s_mv_gaps);
    }
}

}  // namespace sh
