// Linux first-run launcher: a copy of the Windows one (installer.cpp), drawn with SDL3 + ImGui's draw
// list (ui_posix.h). The player picks the game language and their own Sonic Heroes disc image, which
// is checked, exported to game/ and verified (SHA-1 of main.dol and every REL the recompiled code was
// built from); then the shader cache is built once (--precompile). Same layout, art (launcher folder
// next to the executable, else Launcher.pak), texts, keys and test hooks (SH_LAUNCHER_SHOT etc.).
#include "runtime.h"
#include "platform.h"
#include "ui_posix.h"

#include "disc_export.hpp"

#include <SDL3/SDL.h>

#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace sh {
namespace {
namespace fs = std::filesystem;
using ui::Align;
using ui::Pt;
using ui::Rect;
using ui::Rgba;

// ------------------------------------------------------------------ text

constexpr int kLangCount = 5;  // order = IPL SRAM language code
const char* const kLangNames[kLangCount] = {"English", "Deutsch", "Français", "Español", "Italiano"};

struct Strings {
    const char *subtitle, *setup, *language, *language_note, *disc, *browse, *no_disc, *disc_ok,
        *disc_wrong,  // {} = game id found
        *disc_err,    // {} = reason
        *prepare, *exporting, *verifying,
        *verify_fail,  // {} = file
        *export_fail,  // {} = reason
        *done, *cancel, *footer, *pick_title, *shaders,
        *no_chooser;  // Linux only: no file dialog (no portal / zenity)
};

const Strings kStrings[kLangCount] = {
    {"Native PC recompilation", "Setup", "Language", "You can change it later in the pause menu Options.",
     "Game disc", "Browse…", "Select your own copy: ISO, RVZ, CISO, GCM, GCZ, WIA or nkit.iso.",
     "✓ Sonic Heroes (USA) · G9SE8P", "This image is {}. Sonic Heroes USA (G9SE8P) is required.",
     "Could not read the image: {}", "Begin", "Exporting game files", "Verifying game code",
     "{} does not match. Use an unmodified copy of the disc.", "Export failed: {}", "Ready! Starting…",
     "Cancel", "Esc: quit · Enter: continue", "Select your Sonic Heroes disc (USA)", "Preparing shaders",
     "No file chooser on this system (needs xdg-desktop-portal or zenity). Put your disc image in the "
     "SonicHeroes folder and press the folder button again, or start it with SH_DISC=/path/to/disc.rvz"},
    {"Native PC-Rekompilierung", "Einrichtung", "Sprache", "Später im Pausemenü unter Optionen änderbar.",
     "Spiel-Disc", "Durchsuchen…", "Wähle deine eigene Kopie: ISO, RVZ, CISO, GCM, GCZ, WIA oder nkit.iso.",
     "✓ Sonic Heroes (USA) · G9SE8P", "Dieses Abbild ist {}. Benötigt wird Sonic Heroes USA (G9SE8P).",
     "Abbild konnte nicht gelesen werden: {}", "Starten", "Spieldateien werden exportiert",
     "Spielcode wird geprüft", "{} stimmt nicht überein. Verwende eine unveränderte Kopie.",
     "Export fehlgeschlagen: {}", "Fertig! Starte…", "Abbrechen", "Esc: beenden · Enter: weiter",
     "Wähle deine Sonic-Heroes-Disc (USA)", "Shader werden vorbereitet",
     "Kein Dateiauswahldialog verfügbar (benötigt xdg-desktop-portal oder zenity). Lege dein Disc-Abbild in "
     "den SonicHeroes-Ordner und starte neu, oder starte mit SH_DISC=/pfad/zur/disc.rvz"},
    {"Recompilation native pour PC", "Configuration", "Langue", "Modifiable plus tard dans Options du menu pause.",
     "Disque du jeu", "Parcourir…", "Choisis ta propre copie : ISO, RVZ, CISO, GCM, GCZ, WIA ou nkit.iso.",
     "✓ Sonic Heroes (USA) · G9SE8P", "Cette image est {}. Sonic Heroes USA (G9SE8P) est requis.",
     "Impossible de lire l'image : {}", "Commencer", "Exportation des fichiers du jeu",
     "Vérification du code du jeu", "{} ne correspond pas. Utilise une copie non modifiée.",
     "L'exportation a échoué : {}", "Prêt ! Lancement…", "Annuler",
     "Échap : quitter · Entrée : continuer", "Choisis ton disque de Sonic Heroes (USA)", "Préparation des shaders",
     "Aucun sélecteur de fichiers sur ce système (il faut xdg-desktop-portal ou zenity). Mets ton image "
     "disque dans le dossier de SonicHeroes et relance, ou lance avec SH_DISC=/chemin/vers/disque.rvz"},
    {"Recompilación nativa para PC", "Configuración", "Idioma", "Puedes cambiarlo luego en Opciones del menú de pausa.",
     "Disco del juego", "Examinar…", "Elige tu propia copia: ISO, RVZ, CISO, GCM, GCZ, WIA o nkit.iso.",
     "✓ Sonic Heroes (USA) · G9SE8P", "Esta imagen es {}. Se necesita Sonic Heroes USA (G9SE8P).",
     "No se pudo leer la imagen: {}", "Empezar", "Exportando archivos del juego",
     "Verificando el código del juego", "{} no coincide. Usa una copia sin modificar del disco.",
     "La exportación falló: {}", "¡Listo! Iniciando…", "Cancelar",
     "Esc: salir · Enter: continuar", "Selecciona tu disco de Sonic Heroes (USA)", "Preparando shaders",
     "Este sistema no tiene selector de archivos (necesita xdg-desktop-portal o zenity). Pon tu imagen de "
     "disco en la carpeta de SonicHeroes y pulsa otra vez el botón de carpeta, o ábrelo con SH_DISC=/ruta/al/disco.rvz"},
    {"Ricompilazione nativa per PC", "Configurazione", "Lingua", "Puoi cambiarla dopo in Opzioni del menu di pausa.",
     "Disco del gioco", "Sfoglia…", "Scegli la tua copia: ISO, RVZ, CISO, GCM, GCZ, WIA o nkit.iso.",
     "✓ Sonic Heroes (USA) · G9SE8P", "Questa immagine è {}. Serve Sonic Heroes USA (G9SE8P).",
     "Impossibile leggere l'immagine: {}", "Inizia", "Esportazione dei file del gioco",
     "Verifica del codice del gioco", "{} non corrisponde. Usa una copia non modificata.",
     "Esportazione non riuscita: {}", "Pronto! Avvio…", "Annulla", "Esc: esci · Invio: continua",
     "Scegli il tuo disco di Sonic Heroes (USA)", "Preparazione degli shader",
     "Nessun selettore di file su questo sistema (serve xdg-desktop-portal o zenity). Metti l'immagine del "
     "disco nella cartella di SonicHeroes e riavvia, oppure avvia con SH_DISC=/percorso/al/disco.rvz"},
};

std::string Fmt(const char* pattern, const std::string& arg) {
    std::string s = pattern;
    if (const size_t at = s.find("{}"); at != std::string::npos)
        s.replace(at, 2, arg);
    return s;
}

// ------------------------------------------------------------------ verification

// Same list as the Windows installer: every executable module of the retail G9SE8P disc.
struct ExpectedFile {
    const char* path;
    const char* sha1;
};
const ExpectedFile kExpected[] = {
    {"sys/main.dol", "9214426b8a3fb1d6fe3dcff09bcc1a959e1e04a8"},
    {"files/advertiseD.rel", "0b28051533603c5f330b1af7e1959be8e73856ea"},
    {"files/autosaveD.rel", "120e89d6ca861f63ecf9c8f2d282bab5b500ab17"},
    {"files/movieD.rel", "6e2773a99ec5b05d5634d09521246e3e28bd6de9"},
    {"files/stage00D.rel", "3ef757fe69b177792cf6c3ee9fd54fb275df01ba"},
    {"files/stage01D.rel", "7c61a97a347c714cd72bdf6cab204b0749e946f2"},
    {"files/stage03D.rel", "9e1c377aa780e2bee876a14325263a6b2b541934"},
    {"files/stage05D.rel", "76a08d21162462b8c75b124aee8bb213db292bee"},
    {"files/stage07D.rel", "89b6ee655fa9bb07ca8ef9d30dc00befcc9295f2"},
    {"files/stage09D.rel", "836d0accf611530095e01d5f87c43d35bc87bc3c"},
    {"files/stage11D.rel", "79a86badbc61416b3efc14802c536eeaef6cf0aa"},
    {"files/stage13D.rel", "c86851d0e26cfb3b9c639c33babfc7768868fab4"},
    {"files/stage26D.rel", "e5585aec40ebb843bbd5c9a2d947abeda4acc048"},
    {"files/stage27D.rel", "06e4b2926228a64dd7ae81007c75fd9194c402c2"},
    {"files/stage28D.rel", "93b0dd05156fa2dee32a64930d354c9e985d7e4a"},
    {"files/stage31D.rel", "4c052149e2df1c88c29038dd20e7a53c863c1d09"},
    {"files/stage32D.rel", "27d8092da77c4fdb3b53381849966e91d9672e68"},
    {"files/stage33D.rel", "8456fb201666c6ea3bf200fcf2fe8dfd2e05ca50"},
    {"files/stage40D.rel", "efc22e14f102354f27547b3d68c1df6b5e63fce6"},
};

// ---- SHA-1 (FIPS 180-1), streaming.
struct Sha1 {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    uint8_t block[64];
    size_t used = 0;
    uint64_t bytes = 0;

    static uint32_t Rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }
    void Compress(const uint8_t* p) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
        for (int i = 16; i < 80; i++)
            w[i] = Rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20)
                f = (b & c) | (~b & d), k = 0x5A827999u;
            else if (i < 40)
                f = b ^ c ^ d, k = 0x6ED9EBA1u;
            else if (i < 60)
                f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDCu;
            else
                f = b ^ c ^ d, k = 0xCA62C1D6u;
            const uint32_t t = Rol(a, 5) + f + e + k + w[i];
            e = d, d = c, c = Rol(b, 30), b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    void Update(const uint8_t* p, size_t n) {
        bytes += n;
        while (n > 0) {
            const size_t take = std::min(n, sizeof block - used);
            std::memcpy(block + used, p, take);
            used += take, p += take, n -= take;
            if (used == sizeof block) {
                Compress(block);
                used = 0;
            }
        }
    }
    std::string Hex() {
        const uint64_t bits = bytes * 8;
        const uint8_t pad = 0x80, zero = 0;
        Update(&pad, 1);
        while (used != 56)
            Update(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; i++)
            len[i] = (uint8_t)(bits >> (56 - 8 * i));
        Update(len, 8);
        char hex[41];
        for (int i = 0; i < 20; i++)
            std::snprintf(hex + i * 2, 3, "%02x", (unsigned)(h[i / 4] >> (24 - 8 * (i % 4))) & 0xFF);
        return hex;
    }
};

std::string Sha1Hex(const fs::path& path) {
    FILE* f = plat::Fopen(path, "rb");
    if (!f)
        return {};
    Sha1 s;
    std::vector<uint8_t> buf(1 << 20);
    size_t n;
    while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0)
        s.Update(buf.data(), n);
    std::fclose(f);
    return s.Hex();
}

// Old game/ (only replaced after the new copy verified): a symlink loses just the link.
void RemoveGameDir(const fs::path& dir) {
    std::error_code ec;
    if (fs::is_symlink(dir, ec))
        fs::remove(dir, ec);
    else
        fs::remove_all(dir, ec);
}

// ------------------------------------------------------------------ launcher window
constexpr float kW = 1120.f, kH = 640.f;  // logical layout size

// Left side layout: logo on top; character1 left, character2 centre (drawn last, in front),
// character3 right. Images are fitted into their box keeping their proportions.
const Rect kTitleBox{130.f, 14.f, 340.f, 230.f};
const Rect kCharBox[3] = {{3.f, 245.f, 255.f, 340.f}, {130.f, 175.f, 340.f, 460.f}, {300.f, 215.f, 300.f, 400.f}};
const char* const kCharStem[3] = {"character1", "character2", "character3"};

enum class Phase { Setup, Exporting, Verifying, Shaders, Done };
enum Target { kNone, kLangPrev, kLangNext, kBrowse, kPrepare, kCancel, kFullscreen, kClose };

struct Launcher {
    fs::path game_dir;
    ui::Canvas c;
    float scale = 1.f;
    bool fullscreen = false;
    float ox = 0.f, oy = 0.f;
    int view_w = (int)kW, view_h = (int)kH;  // device pixels
    float LX(float px) const { return (px - ox) / scale; }
    float LY(float py) const { return (py - oy) / scale; }
    int lang = 0;
    bool installed = false;
    bool running = true;
    bool shot = false;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point launch_at{};

    // Disc selection.
    fs::path image;
    fs::path preset_image;  // --disc
    bool disc_ok = false;
    std::string disc_status;
    int status_kind = 0;  // 0 hint, 1 ok, 2 error
    bool status_long = false;  // the no-chooser message: more lines

    // File dialog (asynchronous; its callback may come from another thread).
    std::mutex dlg_m;
    bool dialog_open = false, dialog_done = false, dialog_failed = false;
    fs::path dialog_result;

    // Worker.
    std::atomic<Phase> phase{Phase::Setup};
    std::atomic<uint32_t> done{0}, total{0};
    std::atomic<bool> cancel{false}, worker_done{false};
    std::mutex m;
    std::string current, failure;
    std::thread worker;
    bool closing = false;

    // Input.
    Target hover = kNone, pressed = kNone;
    Rect targets[kClose + 1];
    SDL_Cursor* arrow = nullptr;
    SDL_Cursor* hand = nullptr;

    // Artwork (empty: placeholder box; no background: the animated one).
    ui::Image bg, title, chars[3];

    const Strings& S() const { return kStrings[lang]; }
    float Time() const {
        return shot ? 0.f : std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count();
    }

    void LoadArt(const fs::path& dir) {
        // <stem>.png / .jpg / .jpeg in the folder, else Launcher.pak. SH_NO_CUSTOM=1: pak only.
        const bool no_folder = std::getenv("SH_NO_CUSTOM") != nullptr;
        auto load = [&](const char* stem, ui::Image& out) {
            std::error_code ec;
            for (const char* ext : {".png", ".jpg", ".jpeg"})
                if (!no_folder && fs::exists(dir / (std::string(stem) + ext), ec) &&
                    ui::LoadImageFile(dir / (std::string(stem) + ext), out))
                    return;
            std::vector<uint8_t> bytes;
            for (const char* ext : {".png", ".jpg", ".jpeg"})
                if (LauncherPakFile(std::string(stem) + ext, bytes) && ui::DecodeImage(bytes, out)) {
                    Log("launcher: %s desde Launcher.pak (%dx%d)", stem, out.w, out.h);
                    return;
                }
        };
        load("background", bg);
        load("title", title);
        for (int i = 0; i < 3; i++)
            load(kCharStem[i], chars[i]);
    }

    void SetDiscStatus() {
        status_long = false;
        if (image.empty()) {
            disc_ok = false;
            status_kind = 0;
            disc_status = S().no_disc;
            return;
        }
        std::string error;
        heroes::DiscInfo info;
        if (!heroes::ReadDiscInfo(image, &info, &error)) {
            disc_ok = false;
            status_kind = 2;
            disc_status = Fmt(S().disc_err, error);
        } else if (info.game_id != "G9SE8P") {
            disc_ok = false;
            status_kind = 2;
            disc_status = Fmt(S().disc_wrong, info.game_id + " (" + info.title + ")");
        } else {
            disc_ok = true;
            status_kind = 1;
            disc_status = S().disc_ok;
        }
    }

    void SetLanguage(int l) {
        const bool no_chooser = status_long;
        lang = (l + kLangCount) % kLangCount;
        SetDiscStatus();  // re-localize the status line
        if (no_chooser && image.empty())
            ShowNoChooser();
    }

    void ShowNoChooser() {
        status_kind = 2;
        status_long = true;
        disc_status = S().no_chooser;
    }

    static fs::path FallbackImage() {
        if (const char* env = std::getenv("SH_DISC"); env != nullptr && *env)
            return env;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(plat::ExeDir(), ec)) {
            std::string ext = e.path().extension().string();
            for (char& ch : ext)
                ch = (char)std::tolower((unsigned char)ch);
            if (e.is_regular_file(ec) && (ext == ".iso" || ext == ".gcm" || ext == ".rvz" || ext == ".ciso" ||
                                          ext == ".gcz" || ext == ".wia" || ext == ".tgc" || ext == ".nfs"))
                return e.path();
        }
        return {};
    }

    void Browse() {
        if (dialog_open)
            return;
        static const SDL_DialogFileFilter kFilters[] = {
            {"GameCube (*.iso;*.rvz;*.ciso;*.gcm;*.gcz;*.wia)", "iso;rvz;ciso;gcm;gcz;wia;tgc;nfs"},
            {"*.*", "*"},
        };
        dialog_open = true;
        SDL_ShowOpenFileDialog(
            [](void* user, const char* const* files, int) {
                auto* self = static_cast<Launcher*>(user);
                std::lock_guard lk(self->dlg_m);
                if (files == nullptr)  // no dialog could be shown (files[0] == nullptr: cancelled)
                    self->dialog_failed = true;
                else if (files[0] != nullptr)
                    self->dialog_result = fs::path(files[0]);
                self->dialog_done = true;
            },
            this, c.Window(), kFilters, 2, nullptr, false);
    }

    void PollDialog() {
        std::lock_guard lk(dlg_m);
        if (!dialog_done)
            return;
        dialog_open = dialog_done = false;
        if (dialog_failed) {
            dialog_failed = false;
            Log("instalador: sin selector de archivos (%s)", SDL_GetError());
            // No dialog (no portal / zenity, e.g. WSL): SH_DISC or an image next to the executable.
            image = FallbackImage();
            if (image.empty())
                ShowNoChooser();
            else
                SetDiscStatus();
        } else if (!dialog_result.empty()) {
            image = dialog_result;
            dialog_result.clear();
            SetDiscStatus();
        }
    }

    void Prepare() {
        if (!disc_ok || phase != Phase::Setup)
            return;
        g_settings.language = lang;
        SettingsSave();
        cancel = false;
        done = 0;
        total = 0;
        phase = Phase::Exporting;
        if (worker.joinable())
            worker.join();
        worker_done = false;
        worker = std::thread([this] {
            Work();
            worker_done = true;
        });
    }

    void Fail(const std::string& why) {
        std::lock_guard lk(m);
        failure = why;
    }

    void Work() {
        fs::path staging = game_dir;
        staging += ".partial";
        std::error_code ec;
        fs::remove_all(staging, ec);
        std::string error;
        const bool ok = heroes::ExportDisc(image, staging, "G9SE8P",
                                           [&](uint32_t d, uint32_t t, const std::string& path) {
                                               done = d;
                                               total = t;
                                               {
                                                   std::lock_guard lk(m);
                                                   current = path;
                                               }
                                               return !cancel.load();
                                           },
                                           &error);
        if (!ok) {
            fs::remove_all(staging, ec);
            Fail(cancel ? std::string() : Fmt(kStrings[lang].export_fail, error));
            return;
        }
        phase = Phase::Verifying;
        total = (uint32_t)std::size(kExpected);
        done = 0;
        for (const ExpectedFile& e : kExpected) {
            if (cancel)
                break;
            {
                std::lock_guard lk(m);
                current = e.path;
            }
            if (Sha1Hex(staging / e.path) != e.sha1) {
                fs::remove_all(staging, ec);
                Fail(Fmt(kStrings[lang].verify_fail, e.path));
                return;
            }
            ++done;
        }
        if (cancel) {
            fs::remove_all(staging, ec);
            Fail({});
            return;
        }
        RemoveGameDir(game_dir);
        fs::rename(staging, game_dir, ec);
        if (ec) {
            Fail(Fmt(kStrings[lang].export_fail, ec.message()));
            return;
        }
        Log("installed game data from %s", image.string().c_str());
        phase = Phase::Shaders;
        PrecompileShaders();
        phase = Phase::Done;
    }

    // Builds the shader cache once in a child "SonicHeroes --precompile"; progress comes as
    // "done total" lines on its stdout. Cancel / close / 5 minutes end it.
    void PrecompileShaders() {
        const std::string exe = (plat::ResourceDir() / "SonicHeroes").string();
        if (!fs::exists(exe))
            return;
        int fds[2];
        if (pipe(fds) != 0)
            return;
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&fa, fds[0]);
        char a0[] = "SonicHeroes", a1[] = "--precompile";
        char* argv[] = {a0, a1, nullptr};
        pid_t pid = 0;
        const bool started = posix_spawn(&pid, exe.c_str(), &fa, nullptr, argv, environ) == 0;
        posix_spawn_file_actions_destroy(&fa);
        close(fds[1]);
        if (!started) {
            close(fds[0]);
            return;
        }
        done = 0;
        total = 0;
        {
            std::lock_guard lk(m);
            current.clear();
        }
        const auto start = std::chrono::steady_clock::now();
        std::string pending;
        char buf[256];
        for (;;) {
            if (cancel || std::chrono::steady_clock::now() - start > std::chrono::minutes(5)) {
                kill(pid, SIGKILL);
                break;
            }
            pollfd p{fds[0], POLLIN, 0};
            if (poll(&p, 1, 100) <= 0)
                continue;
            const ssize_t got = read(fds[0], buf, sizeof buf);
            if (got <= 0)
                break;  // child gone
            pending.append(buf, (size_t)got);
            size_t nl;
            while ((nl = pending.find('\n')) != std::string::npos) {
                unsigned d = 0, t = 0;
                if (std::sscanf(pending.c_str(), "%u %u", &d, &t) == 2) {
                    total = t;
                    done = d;
                }
                pending.erase(0, nl + 1);
            }
        }
        close(fds[0]);
        int status = 0;
        waitpid(pid, &status, 0);
        Log("precompile: terminado (estado %d, %u/%u)", status, done.load(), total.load());
    }

    void OnWorkerDone() {
        if (worker.joinable())
            worker.join();
        worker_done = false;
        if (closing) {
            running = false;
            return;
        }
        if (phase == Phase::Done) {
            launch_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(900);
            return;
        }
        std::string why;
        {
            std::lock_guard lk(m);
            why = failure;
            failure.clear();
        }
        phase = Phase::Setup;
        if (!why.empty()) {
            status_kind = 2;
            status_long = false;
            disc_status = why;
        }
    }

    bool Busy() const { return phase == Phase::Exporting || phase == Phase::Verifying || phase == Phase::Shaders; }

    void Close() {
        if (Busy()) {
            cancel = true;
            closing = true;  // window goes away once the worker has cleaned up
            return;
        }
        running = false;
    }

    void Activate(Target t) {
        if (dialog_open && t != kClose)
            return;  // the file dialog is modal on Windows
        switch (t) {
        case kLangPrev: if (phase == Phase::Setup) SetLanguage(lang - 1); break;
        case kLangNext: if (phase == Phase::Setup) SetLanguage(lang + 1); break;
        case kBrowse: if (phase == Phase::Setup) Browse(); break;
        case kPrepare: Prepare(); break;
        case kCancel:
            if (Busy())
                cancel = true;
            break;
        case kFullscreen: SetFullscreen(!fullscreen); break;
        case kClose: Close(); break;
        default: break;
        }
    }

    Target HitTest(float x, float y) const {
        for (int t = kLangPrev; t <= kClose; t++)
            if (targets[t].Contains(x, y))
                return (Target)t;
        return kNone;
    }

    // ---- painting ----

    void Button(Target id, const Rect& r, const std::string& label, float size, bool enabled, bool primary) {
        targets[id] = enabled ? r : Rect();
        const bool hot = enabled && hover == id;
        const bool down = hot && pressed == id;
        const Rect b = down ? r.Offset(0, 1.5f) : r;
        if (primary) {
            c.FillRoundGrad(b, 14.f, {b.x, b.y}, {b.x, b.B()},
                            enabled ? (hot ? Rgba(255, 226, 90) : Rgba(255, 208, 40)) : Rgba(120, 130, 160),
                            enabled ? (hot ? Rgba(255, 150, 30) : Rgba(240, 120, 10)) : Rgba(80, 90, 120));
            c.StrokeRound(b, 14.f, Rgba(255, 255, 255, enabled ? 200 : 70), 2.f);
            c.Text(label, size, true, enabled ? Rgba(40, 20, 0) : Rgba(200, 205, 220), b, Align::Center);
        } else {
            c.FillRound(b, 10.f, hot ? Rgba(255, 255, 255, 70) : Rgba(255, 255, 255, 34));
            c.StrokeRound(b, 10.f, Rgba(255, 255, 255, hot ? 200 : 110), 1.5f);
            c.Text(label, size, true, Rgba(255, 255, 255, enabled ? 255 : 110), b, Align::Center);
        }
    }

    // Bare icon (no box): draw(rect, colour, width). Brighter with a soft glow on hover.
    template <class F>
    void IconButton(Target id, const Rect& r, bool enabled, float width, F draw) {
        targets[id] = enabled ? r : Rect();
        const bool hot = enabled && hover == id;
        const Rect b = hot && pressed == id ? r.Offset(0, 1.5f) : r;
        if (hot)
            draw(b, Rgba(140, 200, 255, 70), width + 5.f);
        draw(b, Rgba(255, 255, 255, !enabled ? 90 : hot ? 255 : 215), width);
    }

    void Folder(const Rect& r, ui::Color col) {
        const float w = 24.f, h = 18.f;
        const float x = r.x + (r.w - w) / 2, y = r.y + (r.h - h) / 2;
        c.FillRound({x, y, w * 0.45f, 6.f}, 2.f, col);
        c.FillRound({x, y + 3.f, w, h - 3.f}, 2.5f, col);
        c.FillRect({x, y + 6.f, w, 1.5f}, Rgba(10, 24, 72, 90));
    }

    // Image fitted into r keeping aspect, or a placeholder box naming the expected file.
    void Art(ui::Image& img, const Rect& r, const char* file) {
        if (img) {
            const float s = std::min(r.w / img.w, r.h / img.h);
            const float w = img.w * s, h = img.h * s;
            c.DrawImage(img, {r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h});
            return;
        }
        c.FillRound(r, 14.f, Rgba(255, 255, 255, 34));
        c.Line({r.x + 12, r.y + 12}, {r.R() - 12, r.B() - 12}, Rgba(255, 255, 255, 50), 2.f);
        c.Line({r.R() - 12, r.y + 12}, {r.x + 12, r.B() - 12}, Rgba(255, 255, 255, 50), 2.f);
        c.StrokeDashed(c.RoundPts(r, 14.f), Rgba(255, 255, 255, 170), 2.5f, 7.5f, 2.5f);
        c.FillRound({r.x + r.w / 2 - 82, r.y + r.h / 2 - 28, 164, 56}, 10.f, Rgba(10, 20, 60, 150));
        c.Text("PLACEHOLDER", 20.f, true, Rgba(255, 255, 255), {r.x, r.y + r.h / 2 - 26, r.w, 30}, Align::Center);
        c.Text(file, 13.f, false, Rgba(200, 215, 255), {r.x, r.y + r.h / 2 + 4, r.w, 22}, Align::Center);
    }

    // Default background: blue gradient, diagonal light bands (moving with t) and a glow behind the art.
    void DefaultBackground(const Rect& v, float t) {
        const float sx = v.w / kW, sy = v.h / kH;
        auto P = [&](float x, float y) { return Pt{v.x + x * sx, v.y + y * sy}; };
        c.FillPolyGrad(ui::Canvas::RectPts(v), P(0, 0), P(0, kH), Rgba(28, 92, 210), Rgba(8, 22, 84));
        const float shift = std::fmod(t * 22.f, 160.f);
        for (float x = -kH - 160.f + shift; x < kW + 160.f; x += 160.f)
            c.FillPoly({P(x, kH), P(x + 60.f, kH), P(x + 60.f + kH, 0.f), P(x + kH, 0.f)}, Rgba(255, 255, 255, 14));
        const Pt g0 = P(40.f, 150.f), g1 = P(560.f, 610.f);
        c.FillRadial({g0.x, g0.y, g1.x - g0.x, g1.y - g0.y}, Rgba(120, 190, 255, 90), Rgba(120, 190, 255, 0));
    }

    void Paint() {
        const float t = Time();
        for (Rect& r : targets)
            r = Rect();
        c.Begin();

        // Background over the visible logical area.
        const Rect view{-ox / scale, -oy / scale, view_w / scale, view_h / scale};
        if (bg) {
            const float s = std::max(view.w / bg.w, view.h / bg.h);  // cover
            const float bw = bg.w * s, bh = bg.h * s;
            Art(bg, {view.x + (view.w - bw) / 2, view.y + (view.h - bh) / 2, bw, bh}, "background.png");
        } else {
            DefaultBackground(view, t);
        }

        // Static logo; floating characters (left): vertical bob only; Sonic (character2) drawn last, on top.
        Art(title, kTitleBox, "title.png");
        const char* names[3] = {"character1.png", "character2.png", "character3.png"};
        for (int i : {0, 2, 1}) {
            const float dy = std::sin(t * 1.6f + i * 2.1f) * 8.f;
            Art(chars[i], kCharBox[i].Offset(0, dy), names[i]);
        }

        // Right panel.
        const Rect panel{600.f, 56.f, 476.f, 528.f};
        c.FillRound(panel.Offset(6, 8), 22.f, Rgba(0, 0, 30, 70));
        c.FillRound(panel, 22.f, Rgba(10, 24, 72, 210));
        c.StrokeRound(panel, 22.f, Rgba(255, 255, 255, 90), 1.5f);
        c.FillPolyGrad(ui::Canvas::RectPts({panel.x + 28.f, panel.y + 74.f, 64.f, 4.f}), {panel.x, 0},
                       {panel.R(), 0}, Rgba(255, 208, 40), Rgba(255, 120, 20));
        const float x = panel.x + 28.f, w = panel.w - 56.f;
        c.Text(S().setup, 30.f, true, Rgba(255, 255, 255), {x, panel.y + 22.f, w, 44.f});

        const bool setup = phase == Phase::Setup;
        // Language selector.
        float y = panel.y + 100.f;
        c.Text(S().language, 14.f, true, Rgba(170, 195, 255), {x, y, w, 20.f});
        y += 24.f;
        {
            c.FillRound({x, y, w, 46.f}, 12.f, Rgba(255, 255, 255, 26));
            auto chevron = [this](bool left) {
                return [this, left](const Rect& r, ui::Color col, float width) {
                    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2, dx = left ? -4.5f : 4.5f;
                    c.Stroke({{cx - dx, cy - 9.f}, {cx + dx, cy}, {cx - dx, cy + 9.f}}, false, col, width, true);
                };
            };
            IconButton(kLangPrev, {x + 2.f, y, 44.f, 46.f}, setup, 3.f, chevron(true));
            IconButton(kLangNext, {x + w - 46.f, y, 44.f, 46.f}, setup, 3.f, chevron(false));
            c.Text(kLangNames[lang], 20.f, true, Rgba(255, 255, 255), {x + 46.f, y, w - 92.f, 46.f}, Align::Center);
        }
        y += 50.f;
        c.Text(S().language_note, 12.5f, false, Rgba(170, 185, 225), {x, y, w, 18.f});

        // Disc selector.
        y += 38.f;
        c.Text(S().disc, 14.f, true, Rgba(170, 195, 255), {x, y, w, 20.f});
        y += 24.f;
        {
            const float bw = 54.f;
            c.FillRound({x, y, w - bw - 8.f, 46.f}, 12.f, Rgba(255, 255, 255, 26));
            const std::string shown = image.empty() ? "—" : image.filename().string();
            c.Text(shown, 15.f, false, Rgba(235, 240, 255), {x + 14.f, y, w - bw - 30.f, 46.f}, Align::Near, Align::Center,
                   true);
            Rect fb{x + w - bw, y, bw, 46.f};
            Button(kBrowse, fb, "", 15.f, setup && !dialog_open, false);
            if (hover == kBrowse && pressed == kBrowse)
                fb = fb.Offset(0, 1.5f);
            Folder(fb, Rgba(255, 255, 255, setup ? 235 : 110));
        }
        y += 54.f;
        {
            const ui::Color col = status_kind == 1 ? Rgba(110, 235, 140) : status_kind == 2 ? Rgba(255, 120, 110)
                                                                                         : Rgba(170, 185, 225);
            c.Text(disc_status, 13.5f, true, col, {x, y, w, status_long ? 130.f : 40.f}, Align::Near, Align::Near, false,
                   true);
        }

        // Action area.
        y = panel.y + panel.h - 150.f;
        const Phase ph = phase;
        if (ph == Phase::Setup) {
            Button(kPrepare, {x, panel.B() - 28.f - 58.f, w, 58.f}, S().prepare, 22.f, disc_ok, true);
        } else {
            const uint32_t d = done, n = total;
            float frac = n ? (float)d / (float)n : 0.f;
            if (ph == Phase::Done)
                frac = 1.f;
            std::string file;
            {
                std::lock_guard lk(m);
                file = current;
            }
            const char* head = ph == Phase::Exporting ? S().exporting
                               : ph == Phase::Verifying ? S().verifying
                               : ph == Phase::Shaders   ? S().shaders
                                                        : S().done;
            char pct[32];
            std::snprintf(pct, sizeof pct, "%d%%", (int)(frac * 100.f + 0.5f));
            c.Text(head, 16.f, true, Rgba(255, 255, 255), {x, y, w - 60.f, 24.f});
            c.Text(pct, 16.f, true, Rgba(255, 214, 60), {x, y, w, 24.f}, Align::Far);
            const Rect track{x, y + 32.f, w, 22.f};
            c.FillRound(track, 11.f, Rgba(255, 255, 255, 30));
            if (frac > 0.f) {
                const Rect fill{track.x, track.y, std::max(22.f, track.w * frac), track.h};
                c.FillRoundGrad(fill, 11.f, {fill.x, 0}, {fill.x + track.w, 0}, Rgba(255, 220, 60), Rgba(255, 120, 20));
                // Moving sheen, clipped to the fill: two halves (0 -> 110 -> 0 alpha).
                const float sx = fill.x + std::fmod(t * 260.f, fill.w + 80.f) - 40.f;
                const std::vector<Pt> shape = c.RoundPts(fill, 11.f);
                for (int half = 0; half < 2; half++) {
                    const float a = half == 0 ? sx - 40.f : sx, b = half == 0 ? sx : sx + 40.f;
                    std::vector<Pt> poly = Clip(Clip(shape, a, false), b, true);
                    c.FillPolyGrad(poly, {a, 0}, {b, 0}, Rgba(255, 255, 255, half == 0 ? 0 : 110),
                                   Rgba(255, 255, 255, half == 0 ? 110 : 0), false);
                }
            }
            if (ph != Phase::Done) {
                char count[48];
                std::snprintf(count, sizeof count, "%u / %u", d, n);
                c.Text(file, 12.5f, false, Rgba(170, 185, 225), {x, y + 60.f, w - 90.f, 20.f}, Align::Near, Align::Center,
                       true);
                c.Text(count, 12.5f, false, Rgba(170, 185, 225), {x, y + 60.f, w, 20.f}, Align::Far);
                Button(kCancel, {x + w - 140.f, y + 92.f, 140.f, 40.f}, S().cancel, 15.f, !cancel, false);
            }
        }

        // Window chrome.
        IconButton(kFullscreen, {kW - 90.f, 10.f, 36.f, 36.f}, true, 2.5f, [this](const Rect& r, ui::Color col, float width) {
            // Four corners: pointing out (enter) or in (leave fullscreen).
            const float cx = r.x + r.w / 2, cy = r.y + r.h / 2, d = 8.f, a = 4.f;
            for (int sx : {-1, 1})
                for (int sy : {-1, 1}) {
                    const float px = cx + sx * d, py = cy + sy * d;
                    std::vector<Pt> pts = {{px - sx * a, py}, {px, py}, {px, py - sy * a}};
                    if (fullscreen) {
                        const float ix = cx + sx * (d - a), iy = cy + sy * (d - a);
                        pts = {{ix + sx * a, iy}, {ix, iy}, {ix, iy + sy * a}};
                    }
                    c.Stroke(pts, false, col, width, true);
                }
        });
        IconButton(kClose, {kW - 48.f, 10.f, 36.f, 36.f}, true, 2.5f, [this](const Rect& r, ui::Color col, float width) {
            const float cx = r.x + r.w / 2, cy = r.y + r.h / 2, d = 7.5f;
            c.Line({cx - d, cy - d}, {cx + d, cy + d}, col, width, true);
            c.Line({cx + d, cy - d}, {cx - d, cy + d}, col, width, true);
        });
        c.End();
    }

    // Convex polygon clipped to x >= at (keep_left false) or x <= at (keep_left true).
    static std::vector<Pt> Clip(const std::vector<Pt>& in, float at, bool keep_left) {
        std::vector<Pt> out;
        auto inside = [&](const Pt& p) { return keep_left ? p.x <= at : p.x >= at; };
        for (size_t i = 0; i < in.size(); i++) {
            const Pt& a = in[i];
            const Pt& b = in[(i + 1) % in.size()];
            if (inside(a))
                out.push_back(a);
            if (inside(a) != inside(b) && b.x != a.x) {
                const float t = (at - a.x) / (b.x - a.x);
                out.push_back({at, a.y + (b.y - a.y) * t});
            }
        }
        return out;
    }

    // Layout scale / offset from the window's pixel size.
    void Relayout() {
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(c.Window(), &pw, &ph);
        if (pw <= 0 || ph <= 0)
            return;
        view_w = pw;
        view_h = ph;
        if (fullscreen) {
            scale = std::min(pw / kW, ph / kH);
            ox = std::round((pw - kW * scale) / 2);
            oy = std::round((ph - kH * scale) / 2);
        } else {
            scale = pw / kW;
            ox = oy = 0.f;
        }
        c.SetTransform(scale, ox, oy);
    }

    void SetFullscreen(bool on) {
        if (on == fullscreen)
            return;
        fullscreen = on;
        SDL_SetWindowFullscreen(c.Window(), on);
        SDL_SyncWindow(c.Window());
        hover = pressed = kNone;
        Relayout();
    }

    Target TargetAt(float wx, float wy) const {
        const float d = c.PixelDensity();
        return HitTest(LX(wx * d), LY(wy * d));
    }

    static SDL_HitTestResult HitTestCb(SDL_Window*, const SDL_Point* p, void* user) {
        auto* self = static_cast<Launcher*>(user);
        return !self->fullscreen && self->TargetAt((float)p->x, (float)p->y) == kNone ? SDL_HITTEST_DRAGGABLE
                                                                                     : SDL_HITTEST_NORMAL;
    }

    void OnEvent(const SDL_Event& e) {
        switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            Close();
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED:
            Relayout();
            break;
        case SDL_EVENT_MOUSE_MOTION: {
            const Target t = TargetAt(e.motion.x, e.motion.y);
            if (t != hover) {
                hover = t;
                SDL_SetCursor(t == kNone ? arrow : hand);
            }
            break;
        }
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            hover = pressed = kNone;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT)
                pressed = hover = TargetAt(e.button.x, e.button.y);
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT) {
                const Target t = TargetAt(e.button.x, e.button.y);
                const Target p = pressed;
                pressed = kNone;
                if (t != kNone && t == p)
                    Activate(t);
            }
            break;
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_ESCAPE)
                fullscreen ? SetFullscreen(false) : Close();
            else if (e.key.key == SDLK_F11)
                SetFullscreen(!fullscreen);
            else if (e.key.key == SDLK_RETURN || e.key.key == SDLK_KP_ENTER)
                disc_ok ? Prepare() : Activate(kBrowse);
            else if (e.key.key == SDLK_LEFT)
                Activate(kLangPrev);
            else if (e.key.key == SDLK_RIGHT)
                Activate(kLangNext);
            break;
        default:
            break;
        }
    }

    // Tests: SH_LAUNCHER_SHOT=out.png renders one frame offscreen (no display needed) and quits.
    // SH_LAUNCHER_LANG=n, SH_LAUNCHER_HOVER=n (Target),
    // SH_LAUNCHER_STATE=ok|wrong|error|nochooser|exporting|verifying|shaders|done (as installer.cpp).
    bool Shot() {
        const char* out = std::getenv("SH_LAUNCHER_SHOT");
        if (out == nullptr || !*out)
            return false;
        shot = true;
        c.shape_offset = 0.5f;
        c.SetTransform(1.f, 0.f, 0.f);
        if (const char* v = std::getenv("SH_LAUNCHER_LANG"))
            SetLanguage(std::atoi(v));
        if (const char* v = std::getenv("SH_LAUNCHER_HOVER"))
            hover = Target(std::atoi(v));
        const std::string st = std::getenv("SH_LAUNCHER_STATE") ? std::getenv("SH_LAUNCHER_STATE") : "";
        if (!st.empty() && st != "setup" && st != "nochooser") {
            image = "Sonic Heroes (USA).rvz";
            disc_ok = true;
            status_kind = 1;
            disc_status = S().disc_ok;
        }
        if (st == "nochooser") {
            ShowNoChooser();
        } else if (st == "wrong") {
            image = "Other Game.iso";
            disc_ok = false;
            status_kind = 2;
            disc_status = Fmt(S().disc_wrong, "GSAE01 (Sonic Adventure 2 Battle)");
        } else if (st == "error") {
            status_kind = 2;
            disc_status = Fmt(S().verify_fail, "sys/main.dol");
        } else if (st == "exporting") {
            phase = Phase::Exporting, done = 412, total = 1063, current = "files/stage03D.rel";
        } else if (st == "verifying") {
            phase = Phase::Verifying, done = 7, total = 19, current = "files/stage05D.rel";
        } else if (st == "shaders") {
            phase = Phase::Shaders, done = 120, total = 300;
        } else if (st == "done") {
            phase = Phase::Done;
        }
        Paint();
        if (!c.SavePng(out))
            Log("launcher: no se pudo guardar %s (%s)", out, SDL_GetError());
        return true;
    }

    std::vector<float> FontSizes() const {
        return {12.5f, 13.f, 13.5f, 14.f, 15.f, 16.f, 20.f, 22.f, 30.f};
    }

    bool Run() {
        lang = std::clamp(g_settings.language, 0, kLangCount - 1);
        if (!preset_image.empty())
            image = preset_image;
        SetDiscStatus();
        std::vector<uint8_t> ttf;
        LauncherPakFile("Nunito-SemiBold.ttf", ttf);
        if (std::getenv("SH_LAUNCHER_SHOT") != nullptr) {
            LoadArt(plat::ExeDir() / "launcher");
            if (!c.OpenOffscreen((int)kW, (int)kH))
                return false;
            c.SetFont(ttf, FontSizes());
            Shot();
            return false;
        }
        if (!c.OpenWindow("Sonic Heroes", (int)kW, (int)kH)) {
            Log("instalador: no se pudo abrir la ventana (%s)", SDL_GetError());
            plat::ErrorBox("Sonic Heroes", "Could not open the setup window.");
            return false;
        }
        // HiDPI X11 desktops (no pixel density): size the window by the display scale, like Windows DPI.
        const float cs = SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(c.Window()));
        if (c.PixelDensity() < 1.05f && cs > 1.05f)
            SDL_SetWindowSize(c.Window(), (int)(kW * cs), (int)(kH * cs));
        SDL_SetWindowPosition(c.Window(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        c.shape_offset = 0.5f;
        Relayout();
        c.SetFont(ttf, FontSizes());
        LoadArt(plat::ExeDir() / "launcher");
        SDL_SetWindowHitTest(c.Window(), HitTestCb, this);
        arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
        hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
        Paint();
        SDL_ShowWindow(c.Window());
        SDL_RaiseWindow(c.Window());
        if (!preset_image.empty())
            Prepare();  // no-op unless it's the right disc
        while (running) {
            SDL_Event e;
            if (SDL_WaitEventTimeout(&e, 16)) {
                OnEvent(e);
                while (running && SDL_PollEvent(&e))
                    OnEvent(e);
            }
            PollDialog();
            if (worker_done)
                OnWorkerDone();
            if (launch_at != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= launch_at) {
                installed = true;
                running = false;
            }
            if (running)
                Paint();
        }
        if (worker.joinable())
            worker.join();
        SDL_SetCursor(SDL_GetDefaultCursor());
        if (arrow != nullptr)
            SDL_DestroyCursor(arrow);
        if (hand != nullptr)
            SDL_DestroyCursor(hand);
        return installed;
    }
};

}  // namespace

// Menu entry + icon (#85 Linux): file managers (Dolphin), the menu and the panel show the recomp's
// logo without Gear Lever / AppImageLauncher. Writes sonicheroes.png to the hicolor icon theme,
// sonicheroes.desktop to the applications dir and "Sonic Heroes.desktop" next to the game, only when
// missing or different (the AppImage or folder moved). StartupWMClass matches the window's app id.
namespace {
std::string DesktopQuote(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '`' || c == '$' || c == '\\')
            o += '\\';
        o += c;
    }
    return o + "\"";
}

bool WriteIfDifferent(const fs::path& p, const std::string& text, bool exec) {
    std::error_code ec;
    if (std::FILE* f = std::fopen(p.c_str(), "rb")) {
        std::string old;
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;)
            old.append(buf, n);
        std::fclose(f);
        if (old == text)
            return false;
    }
    fs::create_directories(p.parent_path(), ec);
    std::FILE* f = std::fopen(p.c_str(), "wb");
    if (f == nullptr)
        return false;
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
    if (exec)
        fs::permissions(p, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                        fs::perm_options::add, ec);
    return true;
}
}  // namespace

void EnsureLinuxShortcuts() {
    // RecompLauncher has its own library entry, and writes nothing outside the game's folder.
    if (plat::HasEnv("SH_NO_SHORTCUTS") || plat::FromRecompLauncher())
        return;
    const char* home = std::getenv("HOME");
    if (home == nullptr || *home == '\0')
        return;
    const char* xdg = std::getenv("XDG_DATA_HOME");
    const fs::path data = (xdg != nullptr && *xdg == '/') ? fs::path(xdg) : fs::path(home) / ".local" / "share";
    std::error_code ec;
    fs::path exe;
    if (const char* a = std::getenv("APPIMAGE"); a != nullptr && *a != '\0')
        exe = a;
    else
        exe = fs::read_symlink("/proc/self/exe", ec);
    if (exe.empty())
        return;
    const fs::path icon = data / "icons" / "hicolor" / "256x256" / "apps" / "sonicheroes.png";
    std::vector<uint8_t> png;
    if (PakFile("icon.png", png) && !png.empty())
        WriteIfDifferent(icon, std::string(png.begin(), png.end()), false);
    const std::string entry = "[Desktop Entry]\n"
                              "Type=Application\n"
                              "Name=Sonic Heroes\n"
                              "Comment=Sonic Heroes recomp (PC nativo)\n"
                              "Exec=" + DesktopQuote(exe.string()) + "\n"
                              "Path=" + plat::ExeDir().string() + "\n"
                              "Icon=" + icon.string() + "\n"
                              "StartupWMClass=sonicheroes\n"
                              "Categories=Game;\n"
                              "Terminal=false\n";
    bool changed = WriteIfDifferent(data / "applications" / "sonicheroes.desktop", entry, true);
    changed |= WriteIfDifferent(plat::ExeDir() / "Sonic Heroes.desktop", entry, true);
    if (changed)
        Log("accesos directos: %s y %s", (data / "applications" / "sonicheroes.desktop").c_str(),
            (plat::ExeDir() / "Sonic Heroes.desktop").c_str());
}

bool RunInstaller(const fs::path& game_dir, const fs::path& disc) {
    Launcher launcher;
    launcher.game_dir = game_dir;
    launcher.preset_image = disc;
    return launcher.Run();
}

}  // namespace sh
