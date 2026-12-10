// PC options menu: the recomp's own settings (image, graphics, interface, sound, language, nitpicks,
// mods) as a full-screen, gamepad-driven menu drawn like the game's own menus (design and progress
// log: REDISENO_MENU_OPCIONES.md). Layers, bottom to top: the game frame read back at opening
// (reduced to 480 lines, the console's resolution, and blurred), the dark veil with the HEROES
// RECOMPILED logo, the yellow title band with the title, the section carousel (L1 / R1), the option
// rows, a scroll bar and the button prompts. Body text uses the game's subtitle font; the title and
// the section names are words in the game's title font. All that art comes from the game runtime
// (AuroraMenuAssets: the player's files, SonicHeroes.pak, and the player's own disc).
// It opens from the game's Options screen (PC hexagon) and from the in-stage pause menu (Options).
#include "pc_menu.hpp"

#include <aurora/gfx.h>
#include <aurora/imgui.h>
#include <dolphin/pad.h>
#include <imgui.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" double aurora_burst_elapsed();  // aurora.cpp: the SH_BURST capture clock

namespace aurora::pcmenu {
namespace {

std::mutex g_mutex;  // status
std::string g_status;
std::atomic<bool> g_optionsScreen{false};
bool g_open = false;
int g_cat = 0, g_row = 0;
// Menu sounds asked for this frame (1 cursor, 2 decide, 4 back): the game plays them from its own
// frame (pause_options.cpp / options_hex.cpp take them with aurora_pcmenu_take_sounds).
std::atomic<uint32_t> g_sounds{0};
void snd(uint32_t bit) { g_sounds.fetch_or(bit); }
std::atomic<const AuroraMenuAssets*> g_assets{nullptr};

// Menu texts follow the game language (pc_menu_text.inc); the Spanish text is the key.
int g_lang = 0;  // 0 en, 1 de, 2 fr, 3 es, 4 it
const char* T(const char* es) {
  struct Row {
    const char* es;
    const char* en;
    const char* de;
    const char* fr;
    const char* it;
  };
  static const Row kRows[] = {
#include "pc_menu_text.inc"
  };
  static const std::map<std::string, const Row*> kMap = [] {
    std::map<std::string, const Row*> m;
    for (const Row& r : kRows)
      m.emplace(r.es, &r);
    return m;
  }();
  const auto it = kMap.find(es);
  if (it == kMap.end())
    return es;
  switch (g_lang) {
  case 0: return it->second->en;
  case 1: return it->second->de;
  case 2: return it->second->fr;
  case 4: return it->second->it;
  default: return es;
  }
}

enum class Kind { Toggle, Choice, Slider, Button, Submenu };  // Button: centred label; Submenu: opens child options

struct Opt {
  const char* label;
  const char* desc;
  Kind kind;
  std::function<int()> get;
  std::function<void(int)> set;
  std::vector<const char*> names;  // Toggle {off, on}; Choice: one per value
  int lo = 0, hi = 100, step = 5;  // Slider
  const char* box = nullptr;  // extra note under the description
  std::vector<Opt> sub = {};  // Submenu child options
};
struct Category {
  const char* name;
  const char* id;  // title-font word id (AuroraMenuAssets::word)
  std::vector<Opt> opts;
};

std::vector<Category> build(const AuroraRecompMenu& m) {
  auto toggle = [](bool* b) {
    return std::make_pair(std::function<int()>([b] { return *b ? 1 : 0; }),
                          std::function<void(int)>([b](int v) { *b = v != 0; }));
  };
  auto integer = [](int* p) {
    return std::make_pair(std::function<int()>([p] { return *p; }), std::function<void(int)>([p](int v) { *p = v; }));
  };
  std::vector<Category> cats;

  Category screen{T("Pantalla"), "sec_display", {}};
  {
    auto [g, s] = integer(m.aspect);
    screen.opts.push_back({T("Aspecto"),
                           T("4:3 es la imagen original, con bandas a los lados. 16:9 amplía el campo de visión: "
                           "se ve más escenario a izquierda y derecha. Auto usa la forma de la ventana."),
                           Kind::Choice, g, s, {T("4:3 original"), T("16:9 panorámico"), T("Auto (ventana)")}, 0, 0, 1});
  }
  {
    auto [g, s] = toggle(m.fullscreen);
    screen.opts.push_back({T("Pantalla completa"), T("Pantalla completa sin bordes. También con F11 o Alt+Intro."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
  }
  {
    auto [g, s] = toggle(m.vsync);
    screen.opts.push_back({T("Sincronización vertical"),
                           T("Desactivada (recomendado): imagen sin bloqueos ni tearing, el juego mantiene su ritmo. "
                           "Activada: vsync clásico, puede añadir retardo."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
  }
  {
    auto [g, s] = toggle(m.pillarbox_2d);
    screen.opts.push_back({T("Vídeos en 4:3"),
                           T("En 16:9, los vídeos y las imágenes de pantalla completa se muestran en 4:3 con bandas "
                           "laterales en vez de estirarse."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
  }
  if (m.menus_4x3 != nullptr) {
    auto [g, s] = toggle(m.menus_4x3);
    screen.opts.push_back({T("Menús en 4:3"),
                           T("En 16:9, los menús (fuera de los niveles) se muestran en 4:3 con bandas laterales, como "
                           "en GameCube. No: los menús ocupan toda la pantalla."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
  }
  {
    auto [g, s] = toggle(m.show_fps);
    if (m.frame_rate != nullptr) {
      int* fr = m.frame_rate;
      static const int kRates[] = {60, 120, 144, 165, 180, 195, 240};
      screen.opts.push_back({T("Fotogramas por segundo"),
                             T("60: como el original. Más: se dibujan imágenes intermedias entre los fotogramas del "
                             "juego (la lógica y la física siguen a 60, nada se acelera). Añade un fotograma de retardo "
                             "y pide más GPU. Ideal con un monitor de esa frecuencia."),
                             Kind::Choice,
                             [fr] {
                               int i = 0;
                               while (i < 6 && kRates[i] < *fr)
                                 ++i;
                               return i;
                             },
                             [fr](int v) { *fr = kRates[std::clamp(v, 0, 6)]; },
                             {T("60 (original)"), "120", "144", "165", "180", "195", "240"}, 0, 0, 1});
    }
    screen.opts.push_back({T("Contador de FPS"), T("Muestra los fotogramas por segundo arriba a la izquierda."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
  }
  cats.push_back(std::move(screen));

  Category gfx{T("Gráficos"), "sec_graphics", {}};
  {
    float* f = m.internal_scale;
    gfx.opts.push_back({T("Resolución interna"),
                           T("Resolución a la que se dibuja el juego. Nativa usa los píxeles de tu pantalla (lo más "
                           "nítido). Nativa 75% / 50%: para gráficas modestas, dibuja con menos píxeles y reescala "
                           "con enfoque. 1x es la de la GameCube (640x480): bordes dentados. Más alta pide más GPU."),
                           Kind::Choice,
                           // Order: Nativa, Nativa 75 %, Nativa 50 %, then the 640x480 multiples.
                           [f] {
                             if (*f < 0.f)
                               return *f < -0.6f ? 1 : 2;  // -0.75 = 75 %, -0.5 = 50 %
                             const int m = std::clamp(static_cast<int>(*f), 0, 6);
                             return m == 0 ? 0 : m + 2;
                           },
                           [f](int v) {
                             *f = v == 1 ? -0.75f : v == 2 ? -0.5f : v == 0 ? 0.f : static_cast<float>(v - 2);
                           },
                           {T("Nativa"), T("Nativa 75%"), T("Nativa 50%"), "1x  640x480", "2x  1280x960",
                            "3x  1920x1440", "4x  2560x1920", "5x  3200x2400", "6x  3840x2880"},
                           0, 0, 1});
  }
  {
    auto [g, s] = toggle(m.texture_smooth);
    gfx.opts.push_back({T("Filtrado de texturas"),
                        T("Suave: filtrado bilineal y trilineal, las texturas no se ven en bloques a alta resolución. "
                        "Original: muestreo de la consola, pixelado de cerca."),
                        Kind::Toggle, g, s, {T("Original"), T("Suave")}, 0, 0, 1});
  }
  {
    unsigned* a = m.anisotropy;
    static const int kVals[] = {1, 2, 4, 8, 16};
    gfx.opts.push_back({T("Filtrado anisotrópico"),
                        T("Nitidez del suelo y las paredes vistos en ángulo, a lo lejos. Necesita el filtrado de "
                        "texturas suave."),
                        Kind::Choice,
                        [a] {
                          int i = 0;
                          while (i < 4 && kVals[i] < static_cast<int>(*a))
                            ++i;
                          return i;
                        },
                        [a](int v) { *a = static_cast<unsigned>(kVals[std::clamp(v, 0, 4)]); },
                        {T("No"), "2x", "4x", "8x", "16x"}, 0, 0, 1});
  }
  {
    auto [g, s] = toggle(m.model_shine);
    gfx.opts.push_back({T("Brillo de los modelos"),
                        T("Reflejos de entorno en los personajes jugables, como en la consola. El escenario, los anillos "
                        "y los objetos no cambian."),
                        Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
  }
  if (m.renderer != nullptr) {
    int* r = m.renderer;
#ifdef _WIN32
    static const int kBackends[] = {0, 2, 1, 4};  // Auto, D3D12, D3D11, Vulkan
    std::vector<const char*> names = {T("Auto"), "Direct3D 12", T("Direct3D 11 (experimental)"),
                                      T("Vulkan (experimental)")};
#else
    static const int kBackends[] = {0, 4};  // Auto, Vulkan
    std::vector<const char*> names = {T("Auto"), "Vulkan"};
#endif
    const int count = static_cast<int>(sizeof kBackends / sizeof kBackends[0]);
    gfx.opts.push_back({T("Renderizador"),
                        T("API gráfica. Auto elige la mejor (Direct3D 12 en Windows). Direct3D 11 y Vulkan son "
                        "experimentales: pueden ir mejor en gráficas antiguas o con algunos drivers, o mostrar "
                        "fallos. Se aplica al reiniciar el juego; si no arranca, se usa otra automáticamente."),
                        Kind::Choice,
                        [r, count] {
                          for (int i = 0; i < count; ++i)
                            if (kBackends[i] == *r)
                              return i;
                          return 0;
                        },
                        [r, count](int v) { *r = kBackends[std::clamp(v, 0, count - 1)]; }, names, 0, 0, 1});
  }
  cats.push_back(std::move(gfx));

  Category ui{T("Interfaz / HUD"), "sec_ui", {}};
  if (m.hud_layout != nullptr) {
    auto [g, s] = integer(m.hud_layout);
    ui.opts.push_back({T("Modo HUD"),
                       T("16:9: el marcador, los anillos y los iconos del equipo van a los bordes de la pantalla. "
                       "16:10: a los bordes de un área 16:10, algo más cerca del centro. 4:3: HUD en el área "
                       "central, como en la consola. Solo en los niveles con aspecto panorámico."),
                       Kind::Choice, g, s, {"4:3", "16:10", "16:9"}, 0, 0, 1});
  } else {
    auto [g, s] = toggle(m.hud_wide);
    ui.opts.push_back({T("Modo HUD"),
                       T("16:9: el marcador, los anillos y los iconos del equipo van a los bordes de la pantalla. "
                       "4:3: HUD en el área central, como en la consola. Solo en los niveles con aspecto 16:9."),
                       Kind::Choice, g, s, {"4:3", "16:9"}, 0, 0, 1});
  }
  if (m.hd_font != nullptr) {
    auto [g, s] = toggle(m.hd_font);
    ui.opts.push_back({T("Fuente HD"),
                       T("Los textos del juego (menús, diálogos, pistas) se redibujan en alta resolución con la "
                       "fuente Nunito. Desactivada: la fuente original de la consola."),
                       Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
  }
  if (m.subtitle_bg != nullptr) {
    auto [g, s] = integer(m.subtitle_bg);
    ui.opts.push_back({T("Fondo de subtítulos"),
                       T("Pone una franja oscura detrás de los subtítulos de los niveles para leerlos mejor sobre "
                       "fondos claros. No: como el juego original."),
                       Kind::Choice, g, s, {T("No"), T("Translúcido"), T("Negro")}, 0, 0, 1});
  }
  if (m.subtitle_size != nullptr) {
    auto [g, s] = integer(m.subtitle_size);
    ui.opts.push_back({T("Tamaño de subtítulos"),
                       T("Hace más pequeños los subtítulos de los niveles. 100 %: tamaño original."),
                       Kind::Slider, g, s, {}, 50, 100, 5});
  }
  if (m.hud_filter != nullptr) {
    auto [g, s] = integer(m.hud_filter);
    ui.opts.push_back({T("Filtro de HUD y menús"),
                       T("Bilineal: iconos y textos suaves. Original: píxeles tal cual, como en la consola. Scale2x: "
                       "escalado de pixel art, bordes nítidos con escalones."),
                       Kind::Choice, g, s, {T("Original"), T("Bilineal"), "Scale2x"}, 0, 0, 1});
  }
  if (m.button_style != nullptr) {
    auto [g, s] = integer(m.button_style);
    ui.opts.push_back({T("Iconos de botones"),
                       T("Cambia los botones que muestra el juego por los de tu mando. Automático: según el mando "
                       "conectado."),
                       Kind::Choice, g, s, {T("Automático"), "GameCube", "Xbox", "PlayStation"}, 0, 0, 1});
  }
  if (m.keyboard_player != nullptr) {
    int* kp = m.keyboard_player;
    ui.opts.push_back({T("Teclado"),
                       T("Jugador que maneja el teclado. Jugador 2: teclado y mando juegan a la vez (modo 2 "
                       "jugadores), el mando es el jugador 1. Con dos mandos, cada uno es un jugador."),
                       Kind::Choice, [kp] { return *kp == 2 ? 1 : 0; }, [kp](int v) { *kp = v == 1 ? 2 : 1; },
                       {T("Jugador 1"), T("Jugador 2")}, 0, 0, 1});
  }
  if (m.keyboard_preset != nullptr) {
    auto [g, s] = integer(m.keyboard_preset);
    ui.opts.push_back({T("Controles de teclado"),
                       T("Elige la distribución de teclas. Predeterminado: WASD mover, J saltar, K acción, U/I cambiar "
                       "líder, Q Team Blast, E/R cámara, TFGH mirar, Enter pausa. Clásico (PC): flechas mover, "
                       "Espacio saltar, X acción, B/Y cambiar líder, Z Team Blast, Shift izq./der. cámara, Ctrl vista "
                       "en primera persona, Enter pausa."),
                       Kind::Choice, g, s, {T("Predeterminado"), T("Clásico (PC)")}, 0, 0, 1});
  }
  cats.push_back(std::move(ui));

  Category snd{T("Sonido"), "sec_sound", {}};
  {
    auto [g, s] = integer(m.volume);
    snd.opts.push_back({T("Volumen general"), T("Volumen de todo el juego. Multiplica a los volúmenes de abajo."),
                        Kind::Slider, g, s, {}, 0, 100, 5});
  }
  if (m.music_volume != nullptr) {
    auto [g, s] = integer(m.music_volume);
    snd.opts.push_back({T("Música"), T("Volumen de la música."), Kind::Slider, g, s, {}, 0, 100, 5});
    auto [g2, s2] = integer(m.sfx_volume);
    snd.opts.push_back({T("Efectos"), T("Volumen de los efectos de sonido (anillos, golpes, saltos...)."), Kind::Slider,
                        g2, s2, {}, 0, 100, 5});
    auto [g3, s3] = integer(m.voice_volume);
    snd.opts.push_back({T("Voces"), T("Volumen de las voces de los personajes."), Kind::Slider, g3, s3, {}, 0, 100, 5});
  }
  cats.push_back(std::move(snd));

  if (m.language != nullptr) {
    Category lang{T("Idioma"), "sec_language", {}};
    auto [g, s] = integer(m.language);
    lang.opts.push_back({T("Idioma del juego"),
                         T("Idioma de los textos del juego y de este menú. Se aplica al reiniciar el juego. Si lo "
                         "cambias en Opciones > Idioma del propio juego, también cambia aquí."),
                         Kind::Choice, g, s, {"English", "Deutsch", "Français", "Español", "Italiano"}, 0, 0, 1});
    cats.push_back(std::move(lang));
  }

  // Others: organized into submenus (Nitpicks & Gameplay, Cutscenes & Intro, Main Menu, HUD & Fonts).
  if (m.nitpick_team_select != nullptr) {
    Category nit{T("Otros"), "sec_other", {}};

    // 1. Nitpicks & Gameplay
    {
      Opt sub{T("Ajustes y jugabilidad"), T("Pequeños detalles del juego original y mejoras de jugabilidad."),
              Kind::Submenu, [] { return 0; }, [](int) {}, {}};
      {
        auto [g, s] = toggle(m.nitpick_team_select);
        sub.sub.push_back({T("Personajes completos al elegir equipo"),
                           T("Al cambiar de equipo en la selección, el juego oculta durante 2 fotogramas los párpados, "
                           "pestañas y alas de los personajes nuevos (Rouge sale un instante sin ellos). Activado: "
                           "completos desde el primer fotograma. Desactivado: como el juego original."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1,
                           T("Pequeños detalles del juego original que se pueden pulir. Desactivados: el juego tal "
                           "cual es en la consola.")});
      }
      if (m.nitpick_ring_lod != nullptr) {
        auto [g2, s2] = toggle(m.nitpick_ring_lod);
        sub.sub.push_back({T("Anillos lejanos con modelo completo"),
                           T("A partir de cierta distancia, el juego dibuja los anillos con un modelo de pocos "
                           "polígonos (se ven planos y facetados). Activado: todos los anillos con el modelo "
                           "completo a cualquier distancia. Desactivado: como el juego original."),
                           Kind::Toggle, g2, s2, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.nitpick_team_blast_homing != nullptr) {
        auto [g6, s6] = toggle(m.nitpick_team_blast_homing);
        sub.sub.push_back({T("Arreglar Homing Attack en cápsulas del suelo"),
                           T("Algunas cápsulas del suelo (y las flotantes de Team Blast) no se pueden fijar con el "
                           "Homing Attack en el juego original. Activado: los personajes rápidos pueden fijarlas y "
                           "atacarlas con Homing Attack. Desactivado: como el juego original."),
                           Kind::Toggle, g6, s6, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.two_player_60 != nullptr) {
        auto [g5, s5] = toggle(m.two_player_60);
        sub.sub.push_back({T("2 jugadores a 60 FPS"),
                           T("En el modo 2 jugadores (pantalla partida) el juego va a 30 FPS. Activado: a 60 FPS, "
                           "a la misma velocidad de juego. Desactivado: como el juego original."),
                           Kind::Toggle, g5, s5, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.pad_led != nullptr) {
        auto [g3, s3] = toggle(m.pad_led);
        sub.sub.push_back({T("Luz del mando por equipo"),
                           T("Mandos con luz (PS4, PS5 y otros): en las fases, el color del líder (azul velocidad, "
                           "amarillo vuelo, rojo potencia). En la selección de historia, el del equipo."),
                           Kind::Toggle, g3, s3, {T("No"), T("Sí")}, 0, 0, 1});
      }
      nit.opts.push_back(std::move(sub));
    }

    // 2. Cutscenes & Intro
    {
      Opt sub{T("Cinemáticas e intro"), T("Opciones para saltar logos, cinemáticas y créditos."),
              Kind::Submenu, [] { return 0; }, [](int) {}, {}};
      if (m.skip_intro != nullptr) {
        auto [g, s] = toggle(m.skip_intro);
        sub.sub.push_back({T("Saltar logos"),
                           T("Al arrancar, sin los logos: directo a PULSA START. Desactivado: como el juego original."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.hold_b_skip_cutscene != nullptr) {
        auto [g, s] = toggle(m.hold_b_skip_cutscene);
        sub.sub.push_back({T("Mantener B para saltar cinemáticas"),
                           T("Muestra un anillo de carga al estilo Frontiers/BOTW al mantener B (o Círculo en PlayStation) "
                           "para saltar cinemáticas CGI y del motor."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.cutscene_skip_prompt != nullptr) {
        auto [g, s] = toggle(m.cutscene_skip_prompt);
        sub.sub.push_back({T("Aviso en pantalla al saltar"),
                           T("Muestra el botón e indicador de carga en la esquina inferior derecha durante las cinemáticas."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.skip_ending_credits != nullptr) {
        auto [g, s] = toggle(m.skip_ending_credits);
        sub.sub.push_back({T("Saltar vídeos finales y créditos"),
                           T("Permite saltar las cinemáticas finales y los créditos tras completar la historia."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (!sub.sub.empty())
        nit.opts.push_back(std::move(sub));
    }

    // 3. Main Menu
    if (m.main_menu_save_files != nullptr || m.main_menu_exit != nullptr || m.main_menu_exit_confirm != nullptr ||
        m.menu_keep_bgm != nullptr) {
      Opt sub{T("Menú principal"), T("Personaliza los botones adicionales del menú principal."),
              Kind::Submenu, [] { return 0; }, [](int) {}, {}};
      if (m.main_menu_save_files != nullptr) {
        auto [g, s] = toggle(m.main_menu_save_files);
        sub.sub.push_back({T("Botón SAVE FILES en el menú"),
                           T("Añade la opción SAVE FILES debajo de 2P PLAY en el menú principal para cambiar de archivo "
                           "de guardado directamente."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.main_menu_exit != nullptr) {
        auto [g, s] = toggle(m.main_menu_exit);
        sub.sub.push_back({T("Botón EXIT en el menú principal"),
                           T("Añade un botón para cerrar el juego desde el menú principal."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.main_menu_exit_confirm != nullptr) {
        auto [g, s] = toggle(m.main_menu_exit_confirm);
        sub.sub.push_back({T("Confirmación al salir (EXIT)"),
                           T("Muestra una ventana preguntando si estás seguro antes de cerrar el juego desde el menú principal."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.menu_keep_bgm != nullptr) {
        auto [g, s] = toggle(m.menu_keep_bgm);
        sub.sub.push_back({T("Música en Opciones y Guardado"),
                           T("Reproduce la música de Opciones y Archivos de guardado (como en PC) en lugar de "
                             "silenciarla. La sala de audio sigue pausándola."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (!sub.sub.empty())
        nit.opts.push_back(std::move(sub));
    }

    // 4. HUD & Fonts
    {
      Opt sub{T("HUD y fuentes"), T("Configura el HUD moderno nativo y la fuente compartida."),
              Kind::Submenu, [] { return 0; }, [](int) {}, {}};
      if (m.modern_hud != nullptr) {
        auto [g, s] = toggle(m.modern_hud);
        sub.sub.push_back({T("HUD nativo (Prototipo)"),
                           T("Sustituye el HUD clásico de 1 jugador (puntuación, tiempo, anillos, vidas y Team Blast) "
                           "por una interfaz moderna dibujada directamente sobre la pantalla a resolución nativa."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.hd_font != nullptr) {
        auto [g, s] = toggle(m.hd_font);
        sub.sub.push_back({T("Fuente HD"),
                           T("Los textos del juego (menús, diálogos, pistas) se redibujan en alta resolución con la "
                           "fuente Nunito. Desactivada: la fuente original de la consola."),
                           Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1});
      }
      if (m.font_count != nullptr && m.font_name_at != nullptr && m.font_get != nullptr && m.font_set != nullptr) {
        const int n = m.font_count();
        if (n > 0) {
          std::vector<const char*> fnames;
          fnames.reserve(static_cast<size_t>(n));
          for (int i = 0; i < n; ++i)
            fnames.push_back(m.font_name_at(i));
          sub.sub.push_back({T("Fuente compartida"),
                             T("Fuente utilizada en el HUD nativo, contador de FPS, menús PC y textos HD del juego. "
                             "Puedes añadir fuentes .ttf/.otf propias en la carpeta custom\\fonts\\."),
                             Kind::Choice, m.font_get, m.font_set, std::move(fnames), 0, 0, 1});
        }
      }
      if (!sub.sub.empty())
        nit.opts.push_back(std::move(sub));
    }

    cats.push_back(std::move(nit));
  }

  if (m.mods != nullptr && m.mod_count != nullptr) {
    Category mods{"Mods", "sec_mods", {}};
    auto [g, s] = toggle(m.mods);
    mods.opts.push_back({T("Usar mods"),
                         T("Carga la carpeta mods\\ (packs de texturas, archivos del disco, códigos Gecko). "
                         "Se aplica al reiniciar el juego."),
                         Kind::Toggle, g, s, {T("No"), T("Sí")}, 0, 0, 1,
                         T("Cada mod va en su carpeta dentro de mods\\\n(tal cual se descomprime).")});
    const int n = m.mod_count();
    for (int i = 0; i < n; ++i) {
      auto get = m.mod_get;
      auto set = m.mod_set;
      mods.opts.push_back({m.mod_name(i), m.mod_desc(i), Kind::Toggle, [get, i] { return get(i); },
                           [set, i](int v) { set(i, v); }, {T("No"), T("Sí")}, 0, 0, 1});
    }
    if (n == 0)
      mods.opts.back().box = T("No hay mods.\nPon cada mod en su carpeta dentro de mods\\");
    cats.push_back(std::move(mods));
  }
  return cats;
}

bool change(Opt& o, int dir) {
  const int v = o.get();
  int nv = v;
  switch (o.kind) {
  case Kind::Toggle:
    nv = v ? 0 : 1;
    break;
  case Kind::Choice: {
    const int n = static_cast<int>(o.names.size());
    nv = ((v + dir) % n + n) % n;
    break;
  }
  case Kind::Slider:
    nv = std::clamp(v + dir * o.step, o.lo, o.hi);
    break;
  case Kind::Button:
  case Kind::Submenu:
    return false;
  }
  if (nv == v)
    return false;
  o.set(nv);
  return true;
}

std::string value_text(const Opt& o) {
  const int v = o.get();
  if (o.kind == Kind::Button || o.kind == Kind::Submenu)
    return "";
  if (o.kind == Kind::Slider)
    return std::to_string(v) + " %";
  if (v >= 0 && v < static_cast<int>(o.names.size()))
    return o.names[v];
  return "?";
}

bool pressed(std::initializer_list<ImGuiKey> keys, bool repeat = true) {
  for (ImGuiKey k : keys)
    if (ImGui::IsKeyPressed(k, repeat))
      return true;
  return false;
}
bool down(std::initializer_list<ImGuiKey> keys) {
  for (ImGuiKey k : keys)
    if (ImGui::IsKeyDown(k))
      return true;
  return false;
}

ImVec2 operator+(ImVec2 a, ImVec2 b) { return {a.x + b.x, a.y + b.y}; }
float clamp01(float v) { return std::clamp(v, 0.f, 1.f); }
float ease_out(float t) {  // cubic: fast start, soft landing
  t = clamp01(t);
  const float u = 1.f - t;
  return 1.f - u * u * u;
}
ImU32 rgba(int r, int g, int b, float a) {
  return IM_COL32(r, g, b, static_cast<int>(std::clamp(a, 0.f, 1.f) * 255.f + 0.5f));
}

void text_outlined(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 col, ImU32 outline, float w,
                   const char* t) {
  static const float kDirs[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
  for (const auto& d : kDirs)
    dl->AddText(f, size, ImVec2(p.x + d[0] * w, p.y + d[1] * w), outline, t);
  dl->AddText(f, size, p, col, t);
}

ImVec2 text_size(ImFont* f, float size, const char* t, float wrap = 0.f) {
  return f->CalcTextSizeA(size, FLT_MAX, wrap, t);
}

// Capsule (fully rounded rectangle) with a top highlight.
void capsule(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 fill, ImU32 border, float thick) {
  const float r = (b.y - a.y) * 0.5f;
  dl->AddRectFilled(a, b, fill, r);
  dl->AddRectFilled(ImVec2(a.x + r * 0.5f, a.y + 2.f), ImVec2(b.x - r * 0.5f, a.y + (b.y - a.y) * 0.45f),
                    IM_COL32(255, 255, 255, 28), r * 0.8f);
  if (thick > 0.f)
    dl->AddRect(a, b, border, r, 0, thick);
}

std::string g_testSpec;  // SH_PCMENU="t:cat:row" opens the menu at t seconds (automated tests)
bool g_testDone = false;
bool g_testPress = false;  // SH_PCMENU="t:cat:row:1": also change that row's value once
std::atomic<bool> g_requestOpen{false};  // the game's PC hexagon was chosen (guest thread)
bool g_confirmArmed = true;

// ---- Animation and navigation state ----
bool g_closing = false;
double g_openTime = 0.0, g_closeTime = 0.0;
int g_catTarget = 0;  // unwrapped section index: the carousel turns past the ends
float g_catPos = 0.f, g_catFrom = 0.f;
double g_catTime = -10.0;
int g_catDir = 0;
int g_sub = -1;
int g_subSavedRow = 0;
float g_subSavedScroll = 0.f;
double g_subTime = -10.0;
int g_subDir = 0;
float g_scroll = 0.f, g_scrollTarget = 0.f, g_selY = 0.f;
bool g_snap = true;  // first frame after opening / a section change: no glide
bool g_pad = false;      // the last input came from a gamepad (prompt icons)
bool g_unblock = false;  // closed: the game gets its pad back once the close keys are up
int g_kickDir = 0;       // value arrows nudge when a value changes
double g_kickTime = -10.0;

// ---- Art from the runtime: textures made once, loaded off the render thread ----
struct Tex {
  int state = 0;  // 0 not asked, 1 loading, 2 ready, 3 missing
  ImTextureID id = 0;
  float w = 0.f, h = 0.f;
};
std::map<std::string, Tex> g_tex;
struct Loaded {
  std::string key;
  AuroraMenuImage im;
  bool ok;
};
std::mutex g_loadMutex;
std::vector<Loaded> g_loaded;

void take_loaded() {
  std::vector<Loaded> done;
  {
    std::lock_guard lk{g_loadMutex};
    done.swap(g_loaded);
  }
  for (const Loaded& l : done) {
    Tex& t = g_tex[l.key];
    if (l.ok && l.im.rgba != nullptr && l.im.width > 0 && l.im.height > 0) {
      t.id = aurora_imgui_add_texture(l.im.width, l.im.height, l.im.rgba);
      t.w = static_cast<float>(l.im.width);
      t.h = static_cast<float>(l.im.height);
      t.state = 2;
    } else {
      t.state = 3;
    }
  }
}

// The runtime decodes / generates on its own thread (PNG decoding, word drawing take tens of ms);
// the image's pixels stay valid in the runtime's cache, so the texture is made here later.
const Tex& request(const std::string& key, std::function<bool(AuroraMenuImage*)> fn) {
  Tex& t = g_tex[key];
  if (t.state == 0) {
    t.state = 1;
    std::thread([key, fn = std::move(fn)] {
      AuroraMenuImage im{};
      const bool ok = fn(&im);
      std::lock_guard lk{g_loadMutex};
      g_loaded.push_back({key, im, ok});
    }).detach();
  }
  return t;
}

const Tex& image(const char* name) {
  static const Tex kNone{3};
  const AuroraMenuAssets* a = g_assets.load();
  if (a == nullptr || a->image == nullptr)
    return kNone;
  return request(std::string("i|") + name,
                 [a, n = std::string(name)](AuroraMenuImage* o) { return a->image(n.c_str(), o); });
}

const Tex& word(const char* id, const char* text) {
  static const Tex kNone{3};
  const AuroraMenuAssets* a = g_assets.load();
  if (a == nullptr || a->word == nullptr)
    return kNone;
  const int lang = g_lang;
  return request("w|" + std::to_string(lang) + "|" + id + "|" + text,
                 [a, lang, i = std::string(id), t = std::string(text)](AuroraMenuImage* o) {
                   return a->word(lang, i.c_str(), t.c_str(), o);
                 });
}

// The game's subtitle font: atlases (4x, 2x) and glyph boxes.
struct SubFont {
  int state = 0;
  ImTextureID tex[2] = {0, 0};
  AuroraMenuGlyph g[256];
  float top = 2.f, bottom = 23.5f, cap = 4.f, base = 20.f;
};
SubFont g_fonts[2];  // [hd]
std::atomic<int> g_fontDone[2] = {0, 0};  // loader: 1 ok, 2 failed
AuroraMenuFont* g_fontData[2] = {nullptr, nullptr};
std::atomic<uint32_t> g_fontGen{0};
uint32_t g_loadedFontGen = 0;

SubFont* font_for(bool hd) {
  SubFont& f = g_fonts[hd ? 1 : 0];
  if (hd && f.state != 1) {
    const uint32_t gen = g_fontGen.load(std::memory_order_acquire);
    if (g_loadedFontGen != gen) {
      g_loadedFontGen = gen;
      f = SubFont{};
      g_fontDone[1].store(0, std::memory_order_relaxed);
      delete g_fontData[1];
      g_fontData[1] = nullptr;
    }
  }
  if (f.state == 0) {
    const AuroraMenuAssets* a = g_assets.load();
    if (a == nullptr || a->font == nullptr) {
      f.state = 3;
    } else {
      f.state = 1;
      std::thread([a, hd] {
        auto* out = new AuroraMenuFont{};
        const bool ok = a->font(hd, out);
        g_fontData[hd ? 1 : 0] = out;
        g_fontDone[hd ? 1 : 0].store(ok ? 1 : 2, std::memory_order_release);
      }).detach();
    }
  }
  if (f.state == 1) {
    const int done = g_fontDone[hd ? 1 : 0].load(std::memory_order_acquire);
    if (done != 0) {
      AuroraMenuFont* d = g_fontData[hd ? 1 : 0];
      if (done == 1) {
        for (int i = 0; i < 2; ++i)
          f.tex[i] = aurora_imgui_add_texture(d->atlas[i].width, d->atlas[i].height, d->atlas[i].rgba);
        std::memcpy(f.g, d->glyphs, sizeof f.g);
        f.top = d->top, f.bottom = d->bottom, f.cap = d->cap, f.base = d->base;
      }
      f.state = done == 1 ? 2 : 3;
      delete d;
      g_fontData[hd ? 1 : 0] = nullptr;
    }
  }
  return f.state == 2 ? &f : nullptr;
}

// ---- Text in the subtitle font (ImGui's menu font if the disc's is not available) ----
SubFont* g_f = nullptr;  // this frame's font
ImFont* g_imfont = nullptr;

// UTF-8 to the font's cp1252 codes ('?' for what it cannot show).
void to_cp1252(const char* s, std::string& out) {
  static const uint16_t k80[32] = {0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                   0x2039, 0x0152, 0, 0x017D, 0, 0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                   0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};
  out.clear();
  const auto* p = reinterpret_cast<const unsigned char*>(s);
  while (p != nullptr && *p != 0) {
    uint32_t c = *p++;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    c &= extra == 3 ? 0x07 : extra == 2 ? 0x0F : extra == 1 ? 0x1F : 0x7F;
    for (; extra > 0 && (*p & 0xC0) == 0x80; --extra)
      c = (c << 6) | (*p++ & 0x3F);
    if (c < 0x80 || (c >= 0xA0 && c <= 0xFF)) {
      out.push_back(static_cast<char>(c));
      continue;
    }
    char b = '?';
    for (int i = 0; i < 32; ++i)
      if (k80[i] == c)
        b = static_cast<char>(0x80 + i);
    out.push_back(b);
  }
}

// k = screen pixels per font pixel (the font's capitals are about 16 font pixels tall).
float im_size(float k) { return 22.f * k; }
float line_h(float k) { return 26.f * k * 0.92f; }

const AuroraMenuGlyph& glyph(unsigned char c) {
  const AuroraMenuGlyph& g = g_f->g[c];
  return g.sheet >= 0 ? g : g_f->g[static_cast<unsigned char>('?')];
}

float text_w(const char* s, float k) {
  if (g_f == nullptr)
    return text_size(g_imfont, im_size(k), s).x;
  std::string b;
  to_cp1252(s, b);
  float w = 0.f, best = 0.f;
  for (unsigned char c : b) {
    if (c == '\n') {
      best = std::max(best, w);
      w = 0.f;
      continue;
    }
    const AuroraMenuGlyph& g = glyph(c);
    w += static_cast<float>(g.x1 - g.x0) * k;
  }
  return std::max(best, w);
}

// Offset from a text's draw position to the middle of its capitals (to centre it on a line).
float mid_off(float k) {
  if (g_f == nullptr)
    return im_size(k) * 0.55f;
  return ((g_f->cap + g_f->base) * 0.5f - g_f->top) * k;
}

// White letters with the dark offset shadow of the game's subtitles. p: top-left of the line.
void text(ImDrawList* dl, ImVec2 p, float k, ImU32 col, const char* s, bool shadow = true) {
  const float alpha = static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.f;
  if (alpha <= 0.f)
    return;
  const ImU32 sh = rgba(0, 0, 8, 0.72f * alpha);
  const float so = std::max(1.f, 1.2f * k);
  if (g_f == nullptr) {
    if (shadow)
      dl->AddText(g_imfont, im_size(k), ImVec2(p.x + so, p.y + so), sh, s);
    dl->AddText(g_imfont, im_size(k), p, col, s);
    return;
  }
  std::string b;
  to_cp1252(s, b);
  const int lvl = k > 2.4f ? 0 : 1;  // the 4x atlas above 2.4 screen px per font px, else the 2x
  const ImTextureID tex = g_f->tex[lvl];
  const float gh = (g_f->bottom - g_f->top) * k;
  for (int pass = shadow ? 0 : 1; pass < 2; ++pass) {
    const ImU32 c = pass == 0 ? sh : col;
    float x = std::round(p.x) + (pass == 0 ? so : 0.f), y = std::round(p.y) + (pass == 0 ? so : 0.f);
    const float x0 = x;
    for (unsigned char ch : b) {
      if (ch == '\n') {
        x = x0;
        y += line_h(k);
        continue;
      }
      const AuroraMenuGlyph& g = glyph(ch);
      const float w = static_cast<float>(g.x1 - g.x0) * k;
      if (ch != ' ') {
        const float gx = std::round(x);
        dl->AddImage(tex, ImVec2(gx, y), ImVec2(gx + w, y + gh), ImVec2(g.x0 / 256.f, (g.y0 + g_f->top) / 768.f),
                     ImVec2(g.x1 / 256.f, (g.y0 + g_f->bottom) / 768.f), c);
      }
      x += w;
    }
  }
}

// Lines of at most maxw pixels (breaks at spaces and '\n'; a single long word stays whole).
std::vector<std::string> wrap(const char* s, float k, float maxw) {
  std::vector<std::string> lines;
  std::string line, word;
  auto flush_word = [&] {
    if (word.empty())
      return;
    const std::string cand = line.empty() ? word : line + " " + word;
    if (!line.empty() && text_w(cand.c_str(), k) > maxw) {
      lines.push_back(line);
      line = word;
    } else {
      line = cand;
    }
    word.clear();
  };
  for (const char* p = s; *p != 0; ++p) {
    if (*p == ' ') {
      flush_word();
    } else if (*p == '\n') {
      flush_word();
      lines.push_back(line);
      line.clear();
    } else {
      word.push_back(*p);
    }
  }
  flush_word();
  if (!line.empty() || lines.empty())
    lines.push_back(line);
  return lines;
}

// ---- Backdrop: the game frame at opening, 480 lines, blurred ----
enum class Cap { Idle, Arm, Wait, Blur, Done, Failed };
Cap g_cap = Cap::Idle;
int g_capFrames = 0;
double g_capT = 0.0;  // readback asked / backdrop ready
unsigned g_capGen = 0;
ImTextureID g_capTex = 0;
uint32_t g_capW = 0, g_capH = 0;
struct CapOut {
  std::vector<uint8_t> rgba;
  uint32_t w = 0, h = 0;
  unsigned gen = 0;
  bool ready = false;
};
std::mutex g_capMutex;
CapOut g_capOut;

// Area-average down to 480 lines (the console's resolution, whatever the internal scale), then a
// light gaussian blur (sigma 2 there, about 4.5 pixels at 1080p).
void blur_480(const std::vector<uint8_t>& src, uint32_t w, uint32_t h, CapOut& out) {
  const uint32_t oh = std::min<uint32_t>(480u, h);
  const uint32_t ow = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(double(w) * oh / h)));
  std::vector<float> tmp(size_t(ow) * h * 3), img(size_t(ow) * oh * 3);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < ow; ++x) {
      const uint32_t x0 = x * w / ow, x1 = std::max(x0 + 1, (x + 1) * w / ow);
      float s[3] = {0, 0, 0};
      for (uint32_t i = x0; i < x1; ++i)
        for (int c = 0; c < 3; ++c)
          s[c] += src[(size_t(y) * w + i) * 4 + c];
      for (int c = 0; c < 3; ++c)
        tmp[(size_t(y) * ow + x) * 3 + c] = s[c] / float(x1 - x0);
    }
  for (uint32_t y = 0; y < oh; ++y) {
    const uint32_t y0 = y * h / oh, y1 = std::max(y0 + 1, (y + 1) * h / oh);
    for (uint32_t x = 0; x < ow; ++x) {
      float s[3] = {0, 0, 0};
      for (uint32_t j = y0; j < y1; ++j)
        for (int c = 0; c < 3; ++c)
          s[c] += tmp[(size_t(j) * ow + x) * 3 + c];
      for (int c = 0; c < 3; ++c)
        img[(size_t(y) * ow + x) * 3 + c] = s[c] / float(y1 - y0);
    }
  }
  constexpr int kR = 6;
  constexpr float kSigma = 2.f;
  float kern[2 * kR + 1], sum = 0.f;
  for (int i = -kR; i <= kR; ++i)
    sum += kern[i + kR] = std::exp(-float(i * i) / (2.f * kSigma * kSigma));
  for (float& v : kern)
    v /= sum;
  auto pass = [&](bool horiz) {
    std::vector<float> o(img.size());
    for (uint32_t y = 0; y < oh; ++y)
      for (uint32_t x = 0; x < ow; ++x) {
        float s[3] = {0, 0, 0};
        for (int i = -kR; i <= kR; ++i) {
          const int sx = horiz ? std::clamp(int(x) + i, 0, int(ow) - 1) : int(x);
          const int sy = horiz ? int(y) : std::clamp(int(y) + i, 0, int(oh) - 1);
          for (int c = 0; c < 3; ++c)
            s[c] += kern[i + kR] * img[(size_t(sy) * ow + sx) * 3 + c];
        }
        for (int c = 0; c < 3; ++c)
          o[(size_t(y) * ow + x) * 3 + c] = s[c];
      }
    img.swap(o);
  };
  pass(true);
  pass(false);
  out.rgba.resize(size_t(ow) * oh * 4);
  for (size_t i = 0; i < size_t(ow) * oh; ++i) {
    for (int c = 0; c < 3; ++c)
      out.rgba[i * 4 + c] = static_cast<uint8_t>(std::clamp(img[i * 3 + c] + 0.5f, 0.f, 255.f));
    out.rgba[i * 4 + 3] = 255;
  }
  out.w = ow, out.h = oh;
}

void capture_frame(double now) {
  switch (g_cap) {
  case Cap::Arm:
    // A few frames after opening: the runtime has stopped drawing the game's 2D by then (pause box).
    if (++g_capFrames >= 4) {
      aurora_request_framebuffer_readback();
      g_cap = Cap::Wait;
      g_capT = now;
    }
    break;
  case Cap::Wait: {
    const uint8_t* px = nullptr;
    uint32_t w = 0, h = 0;
    if (aurora_take_framebuffer_readback(&px, &w, &h) && px != nullptr && w >= 16 && h >= 16) {
      std::vector<uint8_t> src(px, px + size_t(w) * h * 4);
      const unsigned gen = g_capGen;
      g_cap = Cap::Blur;
      std::thread([src = std::move(src), w, h, gen] {
        CapOut out;
        blur_480(src, w, h, out);
        out.gen = gen;
        out.ready = true;
        std::lock_guard lk{g_capMutex};
        g_capOut = std::move(out);
      }).detach();
    } else {
      aurora_pump_framebuffer_readback();
      if (now - g_capT > 2.0)
        g_cap = Cap::Failed;  // no readback (unsupported surface format): the stock backdrop
    }
    break;
  }
  case Cap::Blur: {
    std::lock_guard lk{g_capMutex};
    if (!g_capOut.ready)
      break;
    g_capOut.ready = false;
    if (g_capOut.gen != g_capGen)
      break;  // from an earlier opening
    if (g_capTex == 0 || g_capW != g_capOut.w || g_capH != g_capOut.h ||
        !aurora_imgui_update_texture(g_capTex, g_capOut.w, g_capOut.h, g_capOut.rgba.data())) {
      g_capTex = aurora_imgui_add_texture(g_capOut.w, g_capOut.h, g_capOut.rgba.data());
      g_capW = g_capOut.w, g_capH = g_capOut.h;
    }
    g_cap = Cap::Done;
    g_capT = now;
    break;
  }
  default:
    break;
  }
}

// Image drawn over a rectangle, cropped to keep its shape (CSS "cover").
void cover(ImDrawList* dl, const Tex& t, ImVec2 a, ImVec2 b, ImU32 col) {
  if (t.state != 2 || t.h <= 0.f || b.y <= a.y)
    return;
  const float ri = t.w / t.h, rr = (b.x - a.x) / (b.y - a.y);
  ImVec2 u0(0, 0), u1(1, 1);
  if (rr > ri) {
    const float v = ri / rr;
    u0.y = 0.5f - v * 0.5f, u1.y = 0.5f + v * 0.5f;
  } else {
    const float u = rr / ri;
    u0.x = 0.5f - u * 0.5f, u1.x = 0.5f + u * 0.5f;
  }
  dl->AddImage(t.id, a, b, u0, u1, col);
}

// ---- Layout: a 1920x1080 base (16:9) or 1440x1080 (4:3), scaled to the window ----
struct Layout {
  bool narrow = false;  // 4:3 design (second mockup): simpler, rows across the whole width
  bool four3 = false;   // the game itself is in 4:3 (side bars): the picture is the centred 4:3 area
  ImVec2 o;             // screen = o + base * s
  float s = 1.f, bw = 1920.f;
  ImVec2 pic0, pic1;    // the game picture on screen
  float bandW, bandH, bandY, titleX, titleY, titleH;
  float shL, shR, shY, shK;  // L1 / R1 label centres, font scale
  float tabCX, tabW0, tabH0, tabY0, tabW1, tabH1, tabY1, tabOff, wordH0, wordH1;
  float nameX, nameW, arrowL, arrowR, valueCX, sliderX0, sliderX1;
  float listY0, pitch;
  int rows;
  float sbX0, sbX1, sbY0, sbY1;
  float promptR;  // right edge of the prompts
  float helpY, backY;
  float noteW;
};

Layout make_layout(const AuroraRecompMenu& m, ImVec2 ds) {
  Layout L;
  L.four3 = m.aspect != nullptr && *m.aspect == 0;
  L.narrow = L.four3 || ds.x / ds.y < 1.5f;
  L.bw = L.narrow ? 1440.f : 1920.f;
  L.s = std::min(ds.x / L.bw, ds.y / 1080.f);
  L.o = ImVec2((ds.x - L.bw * L.s) * 0.5f, (ds.y - 1080.f * L.s) * 0.5f);
  if (L.four3) {
    const float w = std::min(ds.x, ds.y * 4.f / 3.f);
    L.pic0 = ImVec2((ds.x - w) * 0.5f, 0.f);
    L.pic1 = ImVec2((ds.x + w) * 0.5f, ds.y);
  } else {
    L.pic0 = ImVec2(0.f, 0.f);
    L.pic1 = ds;
  }
  L.listY0 = 372.f;
  L.pitch = 110.f;
  L.rows = 5;
  L.shY = 289.f;
  L.shK = 3.6f;
  L.wordH0 = 50.f;
  L.wordH1 = 37.f;
  if (!L.narrow) {
    // Measured on the 16:9 mockup (x 1.347).
    L.bandW = 965.f, L.bandH = 113.f, L.bandY = 88.f;
    L.titleX = 238.f, L.titleY = 105.f, L.titleH = 67.f;
    L.shL = 323.f, L.shR = 1620.f;
    L.tabCX = 972.f, L.tabW0 = 560.f, L.tabH0 = 56.f, L.tabY0 = 251.f;
    L.tabW1 = 417.f, L.tabH1 = 49.f, L.tabY1 = 282.f, L.tabOff = 279.5f;
    L.nameX = 367.f, L.nameW = 590.f;
    L.arrowL = 1013.f, L.arrowR = 1451.f, L.valueCX = 1232.f;
    L.sliderX0 = 993.f, L.sliderX1 = 1494.f;
    L.sbX0 = 1528.f, L.sbX1 = 1580.f, L.sbY0 = 380.f, L.sbY1 = 914.f;
    L.promptR = 1872.f, L.helpY = 931.f, L.backY = 1016.f;
    L.noteW = 1180.f;
  } else {
    // 4:3 mockup (x 1.25): the band and title as there; tabs and rows across the width.
    L.bandW = 890.f, L.bandH = 104.f, L.bandY = 87.f;
    L.titleX = 119.f, L.titleY = 104.f, L.titleH = 68.f;
    L.shL = 112.f, L.shR = 1328.f;
    L.tabCX = 720.f, L.tabW0 = 480.f, L.tabH0 = 56.f, L.tabY0 = 251.f;
    L.tabW1 = 360.f, L.tabH1 = 49.f, L.tabY1 = 282.f, L.tabOff = 245.f;
    L.nameX = 110.f, L.nameW = 600.f;
    L.arrowL = 800.f, L.arrowR = 1240.f, L.valueCX = 1020.f;
    L.sliderX0 = 785.f, L.sliderX1 = 1265.f;
    L.sbX0 = 1336.f, L.sbX1 = 1384.f, L.sbY0 = 380.f, L.sbY1 = 914.f;
    L.promptR = 1392.f, L.helpY = 1007.f, L.backY = 1007.f;
    L.noteW = 980.f;
  }
  return L;
}

// ---- Button prompts: the last device used, in the button_style setting's look ----
// style: 0 keyboard, 1 GameCube, 2 Xbox, 3 PlayStation. GameCube menus use West (B) as Back;
// Xbox/PlayStation menus use East (Xbox B / PS Circle) as Back.
int pad_back_style(const AuroraRecompMenu& m) {
  const int s = m.button_style != nullptr ? *m.button_style : 0;
  if (s >= 1 && s <= 3)
    return s;
  switch (PADGetControllerTypeForIndex(0)) {
  case PAD_TYPE_XBOX360:
  case PAD_TYPE_XBOXONE:
  case PAD_TYPE_STANDARD:
    return 2;
  case PAD_TYPE_PS3:
  case PAD_TYPE_PS4:
  case PAD_TYPE_PS5:
    return 3;
  default:
    return 1;
  }
}

int prompt_style(const AuroraRecompMenu& m) {
  if (!g_pad)
    return 0;
  return pad_back_style(m);
}

const char* shoulder_label(int style, bool right) {
  switch (style) {
  case 3: return right ? "R1" : "L1";
  case 2: return right ? "RB" : "LB";
  case 1: return right ? "R" : "L";
  default: return right ? "E" : "Q";
  }
}

// White outline icon of a face button (help = north, else west) centred at c, radius r.
// Returns its width.
float face_icon(ImDrawList* dl, ImVec2 c, float r, int style, bool help, ImU32 col, float th, bool measure = false) {
  if (style == 0) {  // keyboard: a key cap with the key's name
    const char* key = help ? "I" : "Esc";
    const float k = r / 13.f;
    const float w = std::max(r * 1.9f, text_w(key, k) + r * 1.0f);
    if (!measure) {
      dl->AddRect(ImVec2(c.x - w * 0.5f, c.y - r * 0.85f), ImVec2(c.x + w * 0.5f, c.y + r * 0.85f), col, r * 0.3f, 0,
                  th);
      text(dl, ImVec2(c.x - text_w(key, k) * 0.5f, c.y - mid_off(k)), k, col, key, false);
    }
    return w;
  }
  if (measure)
    return r * 2.f;
  dl->AddCircle(c, r, col, 48, th);
  if (style == 3) {
    if (help) {
      const float a = r * 0.52f;
      dl->AddTriangle(ImVec2(c.x, c.y - a), ImVec2(c.x + a * 0.95f, c.y + a * 0.62f),
                      ImVec2(c.x - a * 0.95f, c.y + a * 0.62f), col, th);
    } else {
      dl->AddCircle(c, r * 0.44f, col, 32, th);
    }
  } else {
    const char* l = style == 2 ? (help ? "Y" : "B") : (help ? "Y" : "B");
    const float k = r / 11.f;
    text(dl, ImVec2(c.x - text_w(l, k) * 0.5f, c.y - mid_off(k)), k, col, l, false);
  }
  return r * 2.f;
}

// The "back" arrow: a compact return hook, bold, with a filled head pointing left. Box w x h.
// (The user found the thin chevron version of the mockup too big and too thin.)
void back_arrow(ImDrawList* dl, ImVec2 a, float w, float h, ImU32 col, float th) {
  constexpr float kHalfPi = 1.5707963f;
  const float hh = h * 0.30f, hl = hh * 1.15f;  // head half height, head length
  const float yb = a.y + h - hh, yt = a.y + th * 0.5f, r = (yb - yt) * 0.5f;
  const float xr = a.x + w - r - th * 0.5f;
  dl->PathLineTo(ImVec2(a.x + hl * 0.7f, yb));
  dl->PathLineTo(ImVec2(xr, yb));
  dl->PathArcTo(ImVec2(xr, yt + r), r, kHalfPi, -kHalfPi, 18);
  dl->PathLineTo(ImVec2(xr - r * 0.55f, yt));
  dl->PathStroke(col, 0, th);
  dl->AddCircleFilled(ImVec2(xr - r * 0.55f, yt), th * 0.5f, col, 12);  // round tail
  dl->AddTriangleFilled(ImVec2(a.x, yb), ImVec2(a.x + hl, yb - hh), ImVec2(a.x + hl, yb + hh), col);
}

// Text with a coloured outline (the selected row): soft shadow, the outline stamped around the
// glyphs in 12 directions, then the letters on top.
void text_ol(ImDrawList* dl, ImVec2 p, float k, ImU32 col, const char* s, ImU32 outline) {
  const float alpha = static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.f;
  const float r = std::max(1.f, 0.55f * k), so = std::max(1.f, 1.2f * k);
  text(dl, ImVec2(p.x + so + r * 0.5f, p.y + so + r * 0.5f), k, rgba(0, 0, 8, 0.6f * alpha), s, false);
  for (int i = 0; i < 12; ++i) {
    const float an = static_cast<float>(i) * 0.5235988f;
    text(dl, ImVec2(p.x + std::cos(an) * r, p.y + std::sin(an) * r), k, outline, s, false);
  }
  text(dl, p, k, col, s, false);
}

// Button prompt art (our own PNGs in menu/buttons/): 0 left shoulder, 1 right shoulder, 2 help
// (north face button), 3 back (west face button), by prompt style (0 keyboard, 1 GameCube, 2 Xbox,
// 3 PlayStation).
const char* btn_name(int style, int which) {
  static const char* const kNames[4][4] = {
      {"btn_kb_q", "btn_kb_e", "btn_kb_i", "btn_kb_esc"},
      {"btn_gc_l", "btn_gc_r", "btn_gc_y", "btn_gc_b"},
      {"btn_xb_lb", "btn_xb_rb", "btn_xb_y", "btn_xb_b"},
      {"btn_ps_l1", "btn_ps_r1", "btn_ps_triangle", "btn_ps_circle"},
  };
  return kNames[std::clamp(style, 0, 3)][std::clamp(which, 0, 3)];
}

// Draws a button icon of height h centred at c; returns its width, 0 while the art is not loaded
// (the caller then falls back to the drawn outline icons).
float btn_img(ImDrawList* dl, int style, int which, ImVec2 c, float h, float alpha, bool measure = false) {
  const Tex& t = image(btn_name(style, which));
  if (t.state != 2 || t.h <= 0.f)
    return 0.f;
  const float w = h * t.w / t.h;
  if (!measure)
    dl->AddImage(t.id, ImVec2(c.x - w * 0.5f, c.y - h * 0.5f), ImVec2(c.x + w * 0.5f, c.y + h * 0.5f), ImVec2(0, 0),
                 ImVec2(1, 1), IM_COL32(255, 255, 255, static_cast<int>(255.f * std::clamp(alpha, 0.f, 1.f))));
  return w;
}

// ---- Test hooks: SH_PCMENU_KEYS="t:KEY;t:KEY" presses those keys at t seconds of the SH_BURST clock
// (aurora_burst_elapsed, so frame captures and key presses line up), one frame each ----
// Pad: L1 R1 U D L R A X(west, back) Y(north, help) B(east). Keyboard: kQ kE kEsc kI kUp kDown kLeft kRight kEnter.
struct TestKey {
  double t;
  ImGuiKey key;
  int phase;
};
std::vector<TestKey> g_testKeys;
void test_keys(double now) {
  static bool parsed = false;
  if (!parsed) {
    parsed = true;
    if (const char* env = std::getenv("SH_PCMENU_KEYS")) {
      static const std::pair<const char*, ImGuiKey> kNames[] = {
          {"L1", ImGuiKey_GamepadL1},          {"R1", ImGuiKey_GamepadR1},          {"U", ImGuiKey_GamepadDpadUp},
          {"D", ImGuiKey_GamepadDpadDown},     {"L", ImGuiKey_GamepadDpadLeft},     {"R", ImGuiKey_GamepadDpadRight},
          {"A", ImGuiKey_GamepadFaceDown},     {"X", ImGuiKey_GamepadFaceLeft},     {"Y", ImGuiKey_GamepadFaceUp},
          {"B", ImGuiKey_GamepadFaceRight},    {"kQ", ImGuiKey_Q},                  {"kE", ImGuiKey_E},
          {"kEsc", ImGuiKey_Escape},           {"kI", ImGuiKey_I},                  {"kUp", ImGuiKey_UpArrow},
          {"kDown", ImGuiKey_DownArrow},       {"kLeft", ImGuiKey_LeftArrow},       {"kRight", ImGuiKey_RightArrow},
          {"kEnter", ImGuiKey_Enter},          {"OPEN", ImGuiKey_None}};  // OPEN: as the PC hexagon does
      std::string s = env;
      size_t pos = 0;
      while (pos < s.size()) {
        size_t end = s.find_first_of(";,", pos);
        if (end == std::string::npos)
          end = s.size();
        const std::string item = s.substr(pos, end - pos);
        pos = end + 1;
        const size_t colon = item.find(':');
        if (colon == std::string::npos)
          continue;
        const std::string name = item.substr(colon + 1);
        for (const auto& [n, k] : kNames)
          if (name == n)
            g_testKeys.push_back({std::atof(item.c_str()), k, 0});
      }
    }
  }
  ImGuiIO& io = ImGui::GetIO();
  for (TestKey& k : g_testKeys) {
    if (k.phase == 0 && now >= k.t) {
      if (k.key == ImGuiKey_None)
        g_requestOpen = true;
      else
        io.AddKeyEvent(k.key, true);
      k.phase = 1;
    } else if (k.phase == 1) {
      if (k.key != ImGuiKey_None)
        io.AddKeyEvent(k.key, false);
      k.phase = 2;
    }
  }
}

#include "pc_menu_coop.inc"

void open_menu(const AuroraRecompMenu* m) {
  (void)m;
  g_open = true;
  g_closing = false;
  g_unblock = false;
  PADBlockInput(true);  // the game sees a neutral pad while the menu is up
  g_openTime = ImGui::GetTime();
  g_snap = true;
  g_catPos = g_catFrom = static_cast<float>(g_catTarget);
  g_catTime = -10.0;
  g_sub = -1;
  g_subTime = -10.0;
  g_scrollTarget = 0.f;
  g_cap = Cap::Arm;
  g_capFrames = 0;
  ++g_capGen;
  g_pad = (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasGamepad) != 0;
}

void finish_close(const AuroraRecompMenu* m) {
  g_open = false;
  g_closing = false;
  g_coop = false;
  g_coopMenu = false;
  g_sub = -1;
  g_subTime = -10.0;
  g_cap = Cap::Idle;
  g_unblock = true;  // PADBlockInput(false) once the close button is released
  if (m != nullptr && m->save != nullptr)
    m->save();
}

}  // namespace

bool is_open() { return g_open; }

uint64_t get_image_tex(const char* name, float* out_w, float* out_h) {
  if (name == nullptr)
    return 0;
  take_loaded();
  const Tex& t = image(name);
  if (t.state != 2 || t.h <= 0.f)
    return 0;
  if (out_w != nullptr)
    *out_w = t.w;
  if (out_h != nullptr)
    *out_h = t.h;
  return static_cast<uint64_t>(t.id);
}

void set_open(const AuroraRecompMenu* m, bool open) {
  if (open) {
    if (!g_open || g_closing)
      open_menu(m);
  } else if (g_open && !g_closing) {
    g_closing = true;  // fades out, then finish_close
    g_closeTime = ImGui::GetTime();
  }
}

void draw(const AuroraRecompMenu* mp) {
  if (mp == nullptr)
    return;
  const AuroraRecompMenu& m = *mp;
  g_lang = m.language != nullptr ? std::clamp(*m.language, 0, 4) : 0;
  ImGuiIO& io = ImGui::GetIO();
  g_imfont = imgui::g_menuFont != nullptr ? imgui::g_menuFont : ImGui::GetFont();
  const ImVec2 ds = io.DisplaySize;
  if (ds.x < 64.f || ds.y < 64.f)
    return;
  const double now = ImGui::GetTime();
  take_loaded();
  test_keys(aurora_burst_elapsed());

  if (!g_testDone) {
    if (const char* t = std::getenv("SH_PCMENU")) {
      double at = 0;
      int cat = 0, row = 0, press = 0;
      std::sscanf(t, "%lf:%d:%d:%d", &at, &cat, &row, &press);
      if (now >= at) {
        g_testDone = true;
        g_catTarget = cat;
        g_row = row;
        g_testPress = press != 0;
        open_menu(mp);
      }
    } else {
      g_testDone = true;
    }
  }

  // SH_PCMENU_CLOSE=<t>: closes the menu at t seconds, like Back (automated tests of the menu
  // opened from the game, e.g. the pause menu Options line).
  {
    static const char* s_close = std::getenv("SH_PCMENU_CLOSE");
    static bool s_closed = false;
    if (s_close != nullptr && !s_closed && g_open && now >= std::atof(s_close)) {
      s_closed = true;
      set_open(mp, false);
    }
  }
  if (g_requestOpen.exchange(false) && (!g_open || g_closing)) {
    g_catTarget = 0;
    g_row = 0;
    g_confirmArmed = false;
    open_menu(mp);
  }
  // Closed by Back: that button is still held, and the game must not take it as its own Back
  // (the pause menu would close too). Its pad comes back once the close keys are up.
  if (!g_open && g_unblock &&
      !down({ImGuiKey_Escape, ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceRight, ImGuiKey_Backspace, ImGuiKey_F1,
             ImGuiKey_GamepadBack, ImGuiKey_GamepadFaceDown, ImGuiKey_Enter, ImGuiKey_Space, ImGuiKey_GamepadStart,
             ImGuiKey_KeypadEnter})) {
    g_unblock = false;
    PADBlockInput(false);
  }

  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const float us = ds.y / 900.f;
  {
    const bool hd = m.hd_font != nullptr && *m.hd_font;
    g_f = font_for(hd);
    if (g_f == nullptr && g_fonts[hd ? 0 : 1].state == 2)
      g_f = &g_fonts[hd ? 0 : 1];  // the other one until this one is ready
  }

  auto toast = [&](float alpha) {
    std::lock_guard lk{g_mutex};
    if (g_status.empty())
      return;
    const float k = 1.25f * ds.y / 1080.f;
    const float tw = text_w(g_status.c_str(), k), th = 26.f * k;
    const ImVec2 p(24.f * us, ds.y - th - 34.f * us);
    capsule(dl, ImVec2(p.x - 14 * us, p.y - 6 * us), ImVec2(p.x + tw + 14 * us, p.y + th + 2 * us),
            rgba(10, 25, 80, 0.86f * alpha), rgba(90, 190, 255, alpha), 2.f * us);
    text(dl, ImVec2(p.x, p.y + th * 0.5f - mid_off(k)), k, rgba(255, 255, 255, alpha), g_status.c_str());
  };

  if (!g_open) {
    toast(1.f);
    // 2P mode list: who is who, and the Co-op settings on the east button.
    coop_panel(dl, m, ds, now);
    {
      const AuroraCoopState st = coop_state();
      bool testOpen = false;
      coop_test(mp, st, now, &testOpen);
      const bool press = coop_open_pressed(m, st);
      if (st.panel && (press || testOpen) && !g_unblock) {
        coop_begin(mp, now);
        return;
      }
    }
    if (g_optionsScreen.load()) {
      // Prompt on the game's Options screen, in its capsule style.
      ImFont* font = g_imfont;
      const int style = m.button_style != nullptr ? *m.button_style : 0;
      const char* btn = style == 3 ? "SHARE" : style == 2 ? "VIEW" : "SELECT";
      char label[64];
      std::snprintf(label, sizeof label, "%s", T("Opciones PC"));
      const float sz = 30.f * us, bsz = 20.f * us;
      const ImVec2 ts = text_size(font, sz, label), bs = text_size(font, bsz, btn), ks = text_size(font, bsz, "F1");
      const float h = 54.f * us;
      const float wcap = 24 * us + bs.x + 24 * us + ts.x + 26 * us + ks.x + 30 * us;
      const float x0 = ds.x * 0.5f - wcap * 0.5f, y0 = ds.y * 0.86f;
      const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(now) * 3.f);
      capsule(dl, ImVec2(x0, y0), ImVec2(x0 + wcap, y0 + h), IM_COL32(38, 40, 46, 235),
              IM_COL32(60, 170, 255, static_cast<int>(180 + 75 * pulse)), 3.f * us);
      float x = x0 + 16 * us;
      capsule(dl, ImVec2(x, y0 + 11 * us), ImVec2(x + bs.x + 20 * us, y0 + h - 11 * us), IM_COL32(15, 17, 20, 255),
              IM_COL32(120, 125, 135, 255), 1.5f * us);
      dl->AddText(font, bsz, ImVec2(x + 10 * us, y0 + (h - bs.y) * 0.5f), IM_COL32(235, 235, 235, 255), btn);
      x += bs.x + 32 * us;
      dl->AddText(font, sz, ImVec2(x, y0 + (h - ts.y) * 0.5f), IM_COL32(255, 255, 255, 255), label);
      x += ts.x + 18 * us;
      dl->AddRectFilled(ImVec2(x, y0 + 13 * us), ImVec2(x + ks.x + 14 * us, y0 + h - 13 * us),
                        IM_COL32(200, 205, 215, 255), 4 * us);
      dl->AddText(font, bsz, ImVec2(x + 7 * us, y0 + (h - ks.y) * 0.5f), IM_COL32(20, 20, 30, 255), "F1");
    }
    return;
  }

  const float dt = std::clamp(io.DeltaTime, 0.f, 0.1f);
  // Last device used: its buttons are the ones shown.
  for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
    if (k >= ImGuiKey_MouseLeft && k <= ImGuiKey_MouseWheelY)
      continue;
    if (k >= ImGuiKey_ReservedForModCtrl)
      break;
    if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(k), false))
      g_pad = k >= ImGuiKey_GamepadStart && k <= ImGuiKey_GamepadRStickDown;
  }

  std::vector<Category> cats = build(m);
  const int ncat = static_cast<int>(cats.size());
  auto wrap_cat = [&](int i) { return ((i % ncat) + ncat) % ncat; };
  g_cat = wrap_cat(g_catTarget);
  if (g_sub >= static_cast<int>(cats[g_cat].opts.size()) || g_sub < 0 ||
      cats[g_cat].opts[g_sub].kind != Kind::Submenu || cats[g_cat].opts[g_sub].sub.empty()) {
    g_sub = -1;
  }
  std::vector<Opt>* activeOpts = (g_sub >= 0) ? &cats[g_cat].opts[g_sub].sub : &cats[g_cat].opts;
  g_row = std::clamp(g_row, 0, static_cast<int>(activeOpts->size()) - 1);
  bool changed = false;
  if (g_testPress) {
    g_testPress = false;
    changed |= change((*activeOpts)[g_row], +1);
  }
  auto switch_cat = [&](int dir) {
    g_catFrom = g_catPos;
    g_catTarget += dir;
    g_catTime = now;
    g_catDir = dir;
    g_sub = -1;
    snd(1);
    g_cat = wrap_cat(g_catTarget);
    g_row = 0;
    g_scroll = g_scrollTarget = g_selY = 0.f;
    activeOpts = &cats[g_cat].opts;
  };
  auto enter_sub = [&](int idx) {
    if (idx < 0 || idx >= static_cast<int>(cats[g_cat].opts.size()))
      return;
    Opt& parent = cats[g_cat].opts[idx];
    if (parent.kind != Kind::Submenu || parent.sub.empty())
      return;
    g_subSavedRow = g_row;
    g_subSavedScroll = g_scrollTarget;
    g_sub = idx;
    g_row = 0;
    g_scroll = g_scrollTarget = g_selY = 0.f;
    g_subTime = now;
    g_subDir = +1;
    snd(2);
    activeOpts = &parent.sub;
  };
  auto exit_sub = [&] {
    if (g_sub < 0)
      return;
    g_sub = -1;
    g_row = std::clamp(g_subSavedRow, 0, static_cast<int>(cats[g_cat].opts.size()) - 1);
    g_scroll = g_scrollTarget = g_subSavedScroll;
    g_selY = static_cast<float>(g_row);
    g_subTime = now;
    g_subDir = -1;
    snd(4);
    activeOpts = &cats[g_cat].opts;
  };
  auto change_row = [&](Opt& o, int dir) {
    if (change(o, dir)) {
      changed = true;
      snd(1);
      g_kickDir = o.kind == Kind::Toggle ? 1 : dir;
      g_kickTime = now;
    }
  };
  auto start_close = [&] {
    snd(4);
    set_open(mp, false);
  };

  // Input: pad, keyboard. Back (GameCube west B, Xbox/PS east B/Circle), also Esc, Backspace,
  // F1, SELECT.
  if (g_coop) {
    if (!g_closing)
      coop_input(mp, now, start_close);
  } else if (!g_closing) {
    const ImGuiKey pad_back = pad_back_style(m) >= 2 ? ImGuiKey_GamepadFaceRight : ImGuiKey_GamepadFaceLeft;
    if (pressed({ImGuiKey_F1}, false)) {
      start_close();
    } else if (pressed({ImGuiKey_Escape, pad_back, ImGuiKey_Backspace, ImGuiKey_GamepadBack}, false)) {
      if (g_sub >= 0)
        exit_sub();
      else
        start_close();
    } else if (pressed({ImGuiKey_GamepadL1, ImGuiKey_Q, ImGuiKey_PageUp}, false)) {
      switch_cat(-1);
    } else if (pressed({ImGuiKey_GamepadR1, ImGuiKey_E, ImGuiKey_PageDown, ImGuiKey_Tab}, false)) {
      switch_cat(+1);
    } else {
      std::vector<Opt>& opts = *activeOpts;
      const int n = static_cast<int>(opts.size());
      const int rowBefore = g_row;
      if (pressed({ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp, ImGuiKey_UpArrow, ImGuiKey_W}))
        g_row = (g_row + n - 1) % n;
      if (pressed({ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown, ImGuiKey_DownArrow, ImGuiKey_S}))
        g_row = (g_row + 1) % n;
      if (io.MouseWheel != 0.f)
        g_row = std::clamp(g_row - static_cast<int>(io.MouseWheel), 0, n - 1);
      if (g_row != rowBefore)
        snd(1);
      Opt& o = opts[g_row];
      if (o.kind == Kind::Submenu) {
        if (!ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown) && !ImGui::IsKeyDown(ImGuiKey_Enter) &&
            !ImGui::IsKeyDown(ImGuiKey_Space))
          g_confirmArmed = true;
        if (pressed({ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow, ImGuiKey_D}) ||
            (g_confirmArmed && pressed({ImGuiKey_GamepadFaceDown, ImGuiKey_Enter, ImGuiKey_Space}, false))) {
          enter_sub(g_row);
        }
      } else {
        if (pressed({ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_LeftArrow, ImGuiKey_A}))
          change_row(o, -1);
        if (pressed({ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow, ImGuiKey_D}))
          change_row(o, +1);
        // Opened with A on the game's PC hexagon: that press must not also change a value.
        if (!ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown) && !ImGui::IsKeyDown(ImGuiKey_Enter) &&
            !ImGui::IsKeyDown(ImGuiKey_Space))
          g_confirmArmed = true;
        if (g_confirmArmed && pressed({ImGuiKey_GamepadFaceDown, ImGuiKey_Enter, ImGuiKey_Space}, false)) {
          change_row(o, +1);
        }
      }
    }
  }

  capture_frame(now);

  // ---- Animation ----
  const float tOpen = static_cast<float>(now - g_openTime);
  float gA = 1.f;  // closing fade
  if (g_closing) {
    gA = 1.f - static_cast<float>(now - g_closeTime) / 0.15f;
    if (gA <= 0.f) {
      finish_close(mp);
      toast(1.f);
      return;
    }
  }
  const float bgA = clamp01(tOpen / 0.2f) * gA;
  const float bandE = ease_out(tOpen / 0.28f);
  const float titleE = ease_out((tOpen - 0.1f) / 0.3f);
  const float cA = clamp01((tOpen - 0.15f) / 0.2f) * gA;
  const float catE = ease_out(static_cast<float>(now - g_catTime) / 0.22f);
  g_catPos = g_catFrom + (static_cast<float>(g_catTarget) - g_catFrom) * catE;
  const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(now) * 4.f);

  const Layout L = make_layout(m, ds);
  auto P = [&](float x, float y) { return ImVec2(L.o.x + x * L.s, L.o.y + y * L.s); };
  const float s = L.s;
  const ImVec2 mouse = io.MousePos;
  const bool click = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !g_closing;
  const bool clickMenu = click;
  const bool moved = io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f;
  auto hover = [&](ImVec2 a, ImVec2 b) { return mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y; };

  Category& cur = cats[g_cat];
  std::vector<Opt>& curOpts = *activeOpts;
  const int nrows = static_cast<int>(curOpts.size());
  g_row = std::clamp(g_row, 0, nrows - 1);
  {
    // Keep the selected row off the window's edge rows when the list scrolls.
    const float maxFirst = static_cast<float>(std::max(0, nrows - L.rows));
    float target = g_scrollTarget;
    if (static_cast<float>(g_row) < target + 1.f)
      target = static_cast<float>(g_row) - 1.f;
    if (static_cast<float>(g_row) > target + static_cast<float>(L.rows) - 2.f)
      target = static_cast<float>(g_row) - static_cast<float>(L.rows) + 2.f;
    g_scrollTarget = std::clamp(target, 0.f, maxFirst);
    const float a = 1.f - std::exp(-dt / 0.06f);
    g_scroll += (g_scrollTarget - g_scroll) * a;
    g_selY += (static_cast<float>(g_row) - g_selY) * a;
    if (g_snap) {
      g_scroll = g_scrollTarget;
      g_selY = static_cast<float>(g_row);
      g_snap = false;
    }
  }

  // ---- 1. Backdrop: the blurred game frame (or the stock picture) ----
  if (g_cap == Cap::Done && g_capTex != 0) {
    const float capA = clamp01(static_cast<float>(now - g_capT) / 0.15f);
    dl->AddImage(g_capTex, L.pic0, L.pic1, ImVec2(0, 0), ImVec2(1, 1), rgba(255, 255, 255, bgA * capA));
  } else if (g_cap == Cap::Failed || tOpen > 1.f) {
    cover(dl, image("options_background"), L.pic0, L.pic1, rgba(255, 255, 255, bgA));
  }
  // ---- 2. Veil with the logo and scan lines ----
  {
    const Tex& veil = image(L.narrow ? "background_standard_4_3" : "background_standard");
    const ImVec2 a = L.narrow ? P(0, 0) : ImVec2(0, 0), b = L.narrow ? P(L.bw, 1080) : ds;
    if (veil.state == 2)
      cover(dl, veil, a, b, rgba(255, 255, 255, bgA));
    else
      dl->AddRectFilled(a, b, rgba(2, 2, 6, 0.82f * bgA));
    if (L.narrow) {  // outside the 4:3 area
      dl->AddRectFilled(ImVec2(0, 0), ImVec2(a.x, ds.y), rgba(0, 0, 0, bgA));
      dl->AddRectFilled(ImVec2(b.x, 0), ImVec2(ds.x, ds.y), rgba(0, 0, 0, bgA));
    }
  }
  // ---- 3. Yellow band, sliding in from the left ----
  {
    const float left = L.narrow ? L.o.x : 0.f;  // 16:9: from the window's left edge
    const float dx = -P(L.bandW, 0).x * (1.f - bandE);  // starts with its right end at the window edge
    const ImVec2 a = P(0, L.bandY) + ImVec2(dx, 0), b = P(L.bandW, L.bandY + L.bandH) + ImVec2(dx, 0);
    const Tex& band = image("title_card");
    const ImU32 col = rgba(255, 255, 255, gA);
    if (band.state == 2) {
      if (a.x > left + dx)  // wider than 16:9: the band's first column carried to the window edge
        dl->AddImage(band.id, ImVec2(left + dx, a.y), ImVec2(a.x + 1.f, b.y), ImVec2(0, 0),
                     ImVec2(2.f / band.w, 1), col);
      dl->AddImage(band.id, a, b, ImVec2(0, 0), ImVec2(1, 1), col);
    } else {
      dl->AddQuadFilled(ImVec2(left + dx, a.y), ImVec2(b.x, a.y), ImVec2(b.x - (b.y - a.y) * 0.8f, b.y),
                        ImVec2(left + dx, b.y), rgba(176, 147, 60, gA));
    }
  }
  // ---- 4. Title, dropping from the top ----
  {
    const char* title = T(g_coop ? "Opciones Co-op" : "Opciones PC");
    const Tex& t = word(g_coop ? "title_coop" : "title", title);
    const float drop = -(L.titleY + L.titleH + 40.f) * (1.f - titleE);
    const float alpha = clamp01(titleE * 1.5f) * gA;
    if (t.state == 2) {
      const float h = L.titleH * s, w = h * t.w / t.h;
      const ImVec2 a = P(L.titleX, L.titleY + drop);
      const float so = 5.f * s;  // dark brown shadow, down and right
      dl->AddImage(t.id, ImVec2(a.x + so, a.y + so), ImVec2(a.x + so + w, a.y + so + h), ImVec2(0, 0), ImVec2(1, 1),
                   rgba(70, 40, 12, 0.85f * alpha));
      dl->AddImage(t.id, a, ImVec2(a.x + w, a.y + h), ImVec2(0, 0), ImVec2(1, 1), rgba(255, 255, 255, alpha));
    } else if (t.state == 3) {
      text_outlined(dl, g_imfont, L.titleH * 0.9f * s, P(L.titleX, L.titleY + drop), rgba(255, 255, 255, alpha),
                    rgba(20, 40, 160, alpha), 3.f * s, title);
    }
  }

  // ---- 5. Section carousel ----
  const int style = prompt_style(m);
  if (!g_coop) {
    struct Slot {
      float cx, w, h, y0, r, g, b, wordH, tint, a;
    };
    auto lerp = [](const Slot& p, const Slot& q, float t) {
      auto f = [t](float x, float y) { return x + (y - x) * t; };
      return Slot{f(p.cx, q.cx), f(p.w, q.w), f(p.h, q.h), f(p.y0, q.y0), f(p.r, q.r), f(p.g, q.g),
                  f(p.b, q.b),   f(p.wordH, q.wordH), f(p.tint, q.tint), f(p.a, q.a)};
    };
    auto slot_at = [&](float d) {
      const float sg = d < 0.f ? -1.f : 1.f;
      const Slot c{L.tabCX, L.tabW0, L.tabH0, L.tabY0, 186, 56, 56, L.wordH0, 1.f, 1.f};
      const Slot s1{L.tabCX + sg * L.tabOff, L.tabW1, L.tabH1, L.tabY1, 126, 25, 25, L.wordH1, 0.5f, 1.f};
      const Slot s2{L.tabCX + sg * L.tabOff * 1.8f, L.tabW1 * 0.85f, L.tabH1 * 0.9f, L.tabY1 + 3.f, 100, 18, 18,
                    L.wordH1 * 0.9f, 0.4f, 0.f};
      const float ad = std::fabs(d);
      return ad <= 1.f ? lerp(c, s1, ad) : lerp(s1, s2, std::min(ad - 1.f, 1.f));
    };
    struct Item {
      int i;
      float d;
    };
    std::vector<Item> items;
    for (int i = 0; i < ncat; ++i) {
      float d = std::fmod(static_cast<float>(i) - g_catPos, static_cast<float>(ncat));
      if (d < -ncat * 0.5f)
        d += ncat;
      if (d >= ncat * 0.5f)
        d -= ncat;
      if (std::fabs(d) < 2.f)
        items.push_back({i, d});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return std::fabs(a.d) > std::fabs(b.d); });
    for (const Item& it : items) {
      const Slot sl = slot_at(it.d);
      const float a = sl.a * cA;
      if (a <= 0.01f)
        continue;
      const ImVec2 ta = P(sl.cx - sl.w * 0.5f, sl.y0), tb = P(sl.cx + sl.w * 0.5f, sl.y0 + sl.h);
      dl->AddRectFilled(ImVec2(ta.x + 4.f * s, ta.y + 5.f * s), ImVec2(tb.x + 4.f * s, tb.y + 5.f * s),
                        rgba(0, 0, 0, 0.35f * a));
      dl->AddRectFilled(ta, tb, rgba(static_cast<int>(sl.r), static_cast<int>(sl.g), static_cast<int>(sl.b), a));
      if (clickMenu && std::fabs(it.d) > 0.5f && hover(ta, tb))
        switch_cat(it.d < 0.f ? -1 : 1);
      const Tex& w = word(cats[it.i].id, cats[it.i].name);
      const int tint = static_cast<int>(255.f * sl.tint);
      if (w.state == 2) {
        float h = sl.wordH * s, ww = h * w.w / w.h;
        if (std::fabs(it.d) < 0.5f && ww > (sl.w - 30.f) * s) {  // long names fit the centre tab
          ww = (sl.w - 30.f) * s;
          h = ww * w.h / w.w;
        }
        const ImVec2 c((ta.x + tb.x) * 0.5f, (ta.y + tb.y) * 0.5f);
        // Side tabs keep long names (e.g. "Interface / HUD") inside their own red box, as in the
        // mockup where the side words are cut off.
        dl->PushClipRect(ta, tb, true);
        dl->AddImage(w.id, ImVec2(c.x - ww * 0.5f, c.y - h * 0.5f), ImVec2(c.x + ww * 0.5f, c.y + h * 0.5f),
                     ImVec2(0, 0), ImVec2(1, 1), rgba(tint, tint, tint, a));
        dl->PopClipRect();
      } else if (w.state == 3) {
        const float k = sl.wordH * s / 30.f;
        const float tw = text_w(cats[it.i].name, k);
        text(dl, ImVec2((ta.x + tb.x - tw) * 0.5f, (ta.y + tb.y) * 0.5f - mid_off(k)), k, rgba(tint, tint, tint, a),
             cats[it.i].name);
      }
    }
    // L1 / R1 (Q / E ...) at the sides.
    for (int side = 0; side < 2; ++side) {
      const char* lab = shoulder_label(style, side == 1);
      const float k = L.shK * 0.66f * s;
      const ImVec2 c = P(side ? L.shR : L.shL, L.shY);
      // The controller's own shoulder button art (L1 / LB / L / Q); its text label until loaded.
      // 66 px at 1080p (was 100: too big, user 2026-11-30).
      float tw = btn_img(dl, style, side, c, 66.f * s, cA);
      if (tw <= 0.f) {
        tw = text_w(lab, k);
        text(dl, ImVec2(c.x - tw * 0.5f, c.y - mid_off(k)), k, rgba(255, 255, 255, cA), lab);
      }
      if (clickMenu && hover(ImVec2(c.x - tw * 0.5f - 20 * s, c.y - 45 * s), ImVec2(c.x + tw * 0.5f + 20 * s, c.y + 45 * s)))
        switch_cat(side ? 1 : -1);
    }
  }

  // ---- 6. Option rows ----
  int pendingSub = -1;
  bool pendingSubBack = false;
  if (g_coop)
    coop_body(dl, m, L, now, cA);
  else {
  const bool useSubAnim = g_subTime > g_catTime;
  const float rowE = ease_out(static_cast<float>(now - (useSubAnim ? g_subTime : g_catTime)) / 0.22f);
  const float rowsA = cA * rowE;
  const float slide = static_cast<float>(useSubAnim ? g_subDir : g_catDir) * 90.f * (1.f - rowE);
  if (g_sub >= 0 && g_sub < static_cast<int>(cur.opts.size())) {
    const std::string crumb = std::string(cur.name) + "  >  " + cur.opts[g_sub].label;
    const float ck = 1.25f * s;
    const ImVec2 cp = P(L.nameX + slide * 0.4f, 336.f);
    text(dl, cp, ck, rgba(170, 212, 255, 0.95f * rowsA), crumb.c_str());
  }
  const float listY1 = L.listY0 + L.pitch * L.rows;
  {
    const ImVec2 ca = ImVec2(0.f, P(0, L.listY0).y), cb = ImVec2(P(L.sbX0 - 6.f, 0).x, P(0, listY1).y);
    dl->PushClipRect(ca, cb, true);
    // Selection: a light blue translucent bar that breathes, as in the game's pause menu.
    {
      const float y = L.listY0 + L.pitch * (g_selY - g_scroll);
      const ImVec2 a = P(L.nameX - 34.f + slide, y + L.pitch * 0.07f), b = P(L.sbX0 - 22.f + slide, y + L.pitch * 0.93f);
      // No border and fainter: the selected row's letters carry the yellow outline instead.
      dl->AddRectFilled(a, b, rgba(70, 135, 255, (0.08f + 0.04f * pulse) * rowsA), 12.f * s);
    }
    const float kName = 1.65f * s, kValue = 1.65f * s;  // option text a bit smaller than the mockup (user)
    for (int i = 0; i < nrows; ++i) {
      Opt& opt = curOpts[i];
      const float top = L.listY0 + L.pitch * (static_cast<float>(i) - g_scroll);
      const float cy = top + L.pitch * 0.5f;
      if (cy < L.listY0 - L.pitch || cy > listY1 + L.pitch)
        continue;
      // Rows fade at the list's edges as they scroll out.
      float edge = 1.f;
      if (cy < L.listY0 + L.pitch * 0.5f)
        edge = clamp01(1.f - (L.listY0 + L.pitch * 0.5f - cy) / (L.pitch * 0.7f));
      else if (cy > listY1 - L.pitch * 0.5f)
        edge = clamp01(1.f - (cy - (listY1 - L.pitch * 0.5f)) / (L.pitch * 0.7f));
      const float a = rowsA * edge;
      if (a <= 0.01f)
        continue;
      const bool sel = i == g_row;
      const ImVec2 ra = P(L.nameX - 34.f, top), rb = P(L.sbX0 - 22.f, top + L.pitch);
      if (!g_closing && hover(ra, rb) && mouse.y >= ca.y && mouse.y < cb.y) {
        if (moved || click)
          g_row = i;
        if (click) {
          if (opt.kind == Kind::Submenu)
            pendingSub = i;
          else if (opt.kind == Kind::Toggle)
            change_row(opt, 1);
          else
            change_row(opt, mouse.x < P(L.valueCX, 0).x ? -1 : 1);
        }
      }
      if (opt.kind == Kind::Button) {  // its label centred across the row, no value
        const float k = kName, tw = text_w(opt.label, k);
        const ImVec2 tp((P(L.nameX - 34.f + slide, 0).x + P(L.sbX0 - 22.f + slide, 0).x - tw) * 0.5f,
                        P(0, cy).y - mid_off(k));
        if (sel)
          text_ol(dl, tp, k, rgba(255, 255, 255, a), opt.label, rgba(255, 205, 40, a));
        else
          text(dl, tp, k, rgba(255, 255, 255, a), opt.label);
        continue;
      }
      // Name: up to two lines; longer (mod folder names) gets smaller.
      {
        float k = kName;
        std::vector<std::string> lines = wrap(opt.label, k, L.nameW * s);
        while (lines.size() > 2 && k > kName * 0.66f) {
          k *= 0.92f;
          lines = wrap(opt.label, k, L.nameW * s);
        }
        const float lh = line_h(k);
        const int nl = std::min<int>(2, static_cast<int>(lines.size()));
        float y = P(0, cy).y - lh * (nl - 1) * 0.5f - mid_off(k);
        for (int l = 0; l < nl; ++l, y += lh) {
          const ImVec2 tp(P(L.nameX + slide, 0).x, y);
          if (sel)
            text_ol(dl, tp, k, rgba(255, 255, 255, a), lines[l].c_str(), rgba(255, 205, 40, a));
          else
            text(dl, tp, k, rgba(255, 255, 255, a), lines[l].c_str());
        }
      }
      // Value.
      const float kick = sel && now - g_kickTime < 0.15 ? 1.f - static_cast<float>(now - g_kickTime) / 0.15f : 0.f;
      if (opt.kind == Kind::Submenu) {
        const float cx = L.arrowR + slide;
        const float ar = 15.f;
        const ImVec2 tip = P(cx + 12.f, cy), u = P(cx - 8.f, cy - ar), d = P(cx - 8.f, cy + ar);
        const ImVec2 so(3.f * s, 3.f * s);
        const ImU32 ac = sel ? rgba(255, 224, 96, a) : rgba(200, 215, 245, 0.8f * a);
        ImVec2 pts[3] = {u, tip, d};
        ImVec2 ptsS[3] = {u + so, tip + so, d + so};
        dl->AddPolyline(ptsS, 3, rgba(0, 0, 10, 0.55f * a), ImDrawFlags_None, 4.f * s);
        dl->AddPolyline(pts, 3, ac, ImDrawFlags_None, 4.f * s);
      } else if (opt.kind == Kind::Slider) {
        const float f = static_cast<float>(opt.get() - opt.lo) / static_cast<float>(std::max(1, opt.hi - opt.lo));
        // The mockup's slider (shadow, thin rest of the line, thick filled part, handle), shortened
        // to leave room for the value in % at its right end.
        constexpr float kPctW = 120.f;  // room for "100 %"
        const float x0 = L.sliderX0 + slide, x1 = L.sliderX1 - kPctW + slide, xv = x0 + (x1 - x0) * f;
        const ImU32 white = rgba(255, 255, 255, a), shadow = rgba(0, 0, 10, 0.6f * a);
        const float so = 3.f * s;
        dl->AddRectFilled(P(x0, cy - 7.f) + ImVec2(so, so), P(xv, cy + 7.f) + ImVec2(so, so), shadow, 3.f * s);
        dl->AddLine(P(xv, cy) + ImVec2(so, so), P(x1, cy) + ImVec2(so, so), shadow, 3.f * s);
        dl->AddLine(P(xv, cy), P(x1, cy), rgba(255, 255, 255, 0.85f * a), 3.f * s);
        dl->AddRectFilled(P(x0, cy - 7.f), P(xv, cy + 7.f), white, 3.f * s);
        dl->AddRectFilled(P(x1 - 2.f, cy - 9.f), P(x1 + 1.f, cy + 9.f), rgba(255, 255, 255, 0.85f * a));
        const ImVec2 ha = P(xv - 7.f, cy - 22.f), hb = P(xv + 7.f, cy + 22.f);
        dl->AddRectFilled(ha + ImVec2(so, so), hb + ImVec2(so, so), shadow, 4.f * s);
        dl->AddRectFilled(ha, hb, sel ? rgba(255, 236, 140, a) : white, 4.f * s);
        const std::string vt = value_text(opt);
        const float k = kValue * 0.9f, tw = text_w(vt.c_str(), k);
        const ImVec2 vp(P(L.sliderX1 + slide, 0).x - tw, P(0, cy).y - mid_off(k));
        if (sel)
          text_ol(dl, vp, k, white, vt.c_str(), rgba(255, 205, 40, a));
        else
          text(dl, vp, k, white, vt.c_str());
      } else {
        const float ar = 17.f;  // arrow half height (base)
        const ImU32 ac = sel ? rgba(255, 255, 255, a) : rgba(255, 255, 255, 0.75f * a);
        for (int side = 0; side < 2; ++side) {
          const float dir = side ? 1.f : -1.f;
          const float push = (g_kickDir == (side ? 1 : -1)) ? kick * 7.f : 0.f;
          const float x = (side ? L.arrowR : L.arrowL) + slide + dir * push;
          const ImVec2 tip = P(x + dir * 13.f, cy), u = P(x - dir * 13.f, cy - ar), d = P(x - dir * 13.f, cy + ar);
          const ImVec2 so(3.f * s, 3.f * s);
          if (sel) {
            dl->AddTriangleFilled(tip + so, u + so, d + so, rgba(0, 0, 10, 0.55f * a));
            dl->AddTriangleFilled(tip, u, d, ac);
          } else {
            dl->AddTriangle(tip + so, u + so, d + so, rgba(0, 0, 10, 0.55f * a), 3.f * s);
            dl->AddTriangle(tip, u, d, ac, 3.f * s);
          }
        }
        const std::string vt = value_text(opt);
        float k = kValue;
        const float room = (L.arrowR - L.arrowL - 70.f) * s;
        const float tw0 = text_w(vt.c_str(), k);
        if (tw0 > room)
          k *= room / tw0;
        const float tw = text_w(vt.c_str(), k);
        const ImVec2 vp(P(L.valueCX + slide, 0).x - tw * 0.5f, P(0, cy).y - mid_off(k));
        if (sel)
          text_ol(dl, vp, k, rgba(255, 255, 255, a), vt.c_str(), rgba(255, 205, 40, a));
        else
          text(dl, vp, k, rgba(255, 255, 255, a), vt.c_str());
      }
    }
    dl->PopClipRect();
  }

  // ---- 7. Scroll bar (soft blue) ----
  {
    const ImVec2 ta = P(L.sbX0, L.sbY0), tb = P(L.sbX1, L.sbY1);
    dl->AddRectFilled(ta, tb, rgba(12, 25, 116, 0.78f * cA));
    const float vis = static_cast<float>(L.rows) / static_cast<float>(std::max(L.rows, nrows));
    const float maxFirst = static_cast<float>(std::max(0, nrows - L.rows));
    const float pos = maxFirst > 0.f ? g_scroll / maxFirst : 0.f;
    const float inset = 4.f * s, th = std::max((tb.y - ta.y - inset * 2.f) * vis, 60.f * s);
    const float y0 = ta.y + inset + (tb.y - ta.y - inset * 2.f - th) * pos;
    const ImVec2 ha(ta.x + inset, y0), hb(tb.x - inset, y0 + th);
    dl->AddRectFilled(ha, hb, rgba(55, 73, 204, cA));  // square and flat: no rounding, shadow or shine (user)
  }


  }

  // ---- 8. Button prompt: Back, in a pill ----
  {
    const ImU32 white = rgba(255, 255, 255, cA), shadow = rgba(0, 0, 10, 0.6f * cA);
    // ~0.7x of the first design (user 2026-11-30: prompts too big).
    const float r = 18.f * s, th = 2.5f * s, so = 2.f * s;
    const float ph = 54.f * s, pad = 13.f * s, gap = 10.f * s, ih = 40.f * s;
    const float aw = 35.f * s, ah = 22.f * s, ath = 4.5f * s;
    // Button art (or the outline icon until it loads); returns its width. measure: no drawing.
    auto icon = [&](ImVec2 c, bool help, bool measure) {
      const float w = btn_img(dl, style, help ? 2 : 3, c, ih, cA, measure);
      if (w > 0.f)
        return w;
      if (!measure) {
        face_icon(dl, c + ImVec2(so, so), r, style, help, shadow, th);
        face_icon(dl, c, r, style, help, white, th);
      }
      return face_icon(dl, ImVec2(), r, style, help, white, th, true);
    };
    // The back pill: right edge at xr (screen), centre at cy: [arrow][gap][button].
    auto pill = [&](float xr, float cy) {
      const float iw = icon(ImVec2(), false, true);
      const float w = pad + aw + gap + iw + pad;
      const ImVec2 a(xr - w, cy - ph * 0.5f), b(xr, cy + ph * 0.5f);
      dl->AddRectFilled(a, b, rgba(0, 0, 12, 0.45f * cA), ph * 0.5f);
      dl->AddRect(a, b, rgba(255, 255, 255, 0.30f * cA), ph * 0.5f, 0, 2.f * s);
      icon(ImVec2(b.x - pad - iw * 0.5f, cy), false, false);
      const ImVec2 aa(a.x + pad, cy - ah * 0.5f);
      back_arrow(dl, aa + ImVec2(so, so), aw, ah, shadow, ath);
      back_arrow(dl, aa, aw, ah, white, ath);
      if (click && hover(a, b)) {
        if (g_sub >= 0)
          pendingSubBack = true;
        else
          start_close();
      }
    };
    pill(P(L.promptR, 0).x, P(0, L.backY).y);
  }

  // ---- Notes: the selected option's note (both games), the mods restart warning ----
  if (!g_coop) {
    const Opt& opt = curOpts[g_row];
    if (opt.box != nullptr) {
      const float k = 1.3f * s;
      const std::vector<std::string> lines = wrap(opt.box, k, L.noteW * s);
      float y = P(0, 952.f).y;
      for (const std::string& l : lines) {
        text(dl, ImVec2(P(L.nameX, 0).x, y), k, rgba(225, 232, 255, 0.92f * cA), l.c_str());
        y += line_h(k);
      }
    }
    if (m.mods_restart != nullptr && m.mods_restart()) {
      const char* warn = T("Reinicia el juego para aplicar los cambios de mods");
      const float k = 1.3f * s;
      const float tw = text_w(warn, k), h = 46.f * s;
      const ImVec2 b = P(L.bw - 40.f, 30.f) + ImVec2(0.f, h), a(b.x - tw - 44.f * s, b.y - h);
      capsule(dl, a, b, rgba(170, 20, 20, 0.94f * cA), rgba(255, 220, 60, (0.63f + 0.37f * pulse) * cA), 3.f * s);
      text(dl, ImVec2(a.x + 22.f * s, (a.y + b.y) * 0.5f - mid_off(k)), k, rgba(255, 255, 255, cA), warn);
    }
  }

  toast(1.f);
  if (pendingSub >= 0)
    enter_sub(pendingSub);
  else if (pendingSubBack)
    exit_sub();
  if (changed && m.apply != nullptr)
    m.apply();
}

}  // namespace aurora::pcmenu

extern "C" {
void aurora_pcmenu_set_options_screen(bool visible) { aurora::pcmenu::g_optionsScreen = visible; }
// Open the menu on its first page (the game's PC hexagon). Any thread.
void aurora_pcmenu_request_open() { aurora::pcmenu::g_requestOpen = true; }
// 2P panel / Co-op menu (runtime coop.cpp).
void aurora_coop_set_state(const AuroraCoopState* state) {
  std::lock_guard lk{aurora::pcmenu::g_coopMutex};
  aurora::pcmenu::g_coopState = *state;
}
bool aurora_coop_take_assign(int32_t* p1, int32_t* p2) {
  if (!aurora::pcmenu::g_coopAssignReady.exchange(false))
    return false;
  *p1 = aurora::pcmenu::g_coopAssign[0];
  *p2 = aurora::pcmenu::g_coopAssign[1];
  return true;
}
bool aurora_coop_menu_open() { return aurora::pcmenu::g_coopMenu.load(); }
bool aurora_pcmenu_is_open() { return aurora::pcmenu::g_open; }
uint32_t aurora_pcmenu_take_sounds() { return aurora::pcmenu::g_sounds.exchange(0); }
// Short status line shown at the bottom left ("" hides it). Any thread.
void aurora_pcmenu_set_status(const char* text) {
  std::lock_guard lk{aurora::pcmenu::g_mutex};
  aurora::pcmenu::g_status = text != nullptr ? text : "";
}
// The runtime's art for the menu (runtime/src/menu_assets.cpp).
void aurora_pcmenu_set_assets(const AuroraMenuAssets* assets) { aurora::pcmenu::g_assets = assets; }
void aurora_pcmenu_invalidate_font() { aurora::pcmenu::g_fontGen.fetch_add(1, std::memory_order_release); }
// While the menu is up (not fading out): the game's 2D is not drawn in stages (runtime, gxcore).
bool aurora_pcmenu_hide_game_ui() { return aurora::pcmenu::g_open && !aurora::pcmenu::g_closing; }
}
