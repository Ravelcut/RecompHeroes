// custom\ folder next to the executable: our own art (PC Settings title and icon, button icons) as
// editable PNG files. A file that exists is used as is (any size: it is drawn over the same area).
// Else the recomp's default art in SonicHeroes.pak (next to the exe, shipped with it: only our own
// drawings, no game data) is used; else it is generated at run time and written to custom\, ready
// to edit. Delete a file to get the default back. The PC Settings title is cut from the player's
// own disc.
#include "runtime.h"
#include "pak.h"
#include "platform.h"

#ifdef _WIN32
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#pragma comment(lib, "ole32.lib")  // CreateStreamOnHGlobal
#else
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_surface.h>
#endif

#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>

namespace sh {
namespace {

std::filesystem::path CustomDir() {
    static const std::filesystem::path dir = plat::ExeDir() / "custom";
    return dir;
}

// SH_NO_CUSTOM=1 (automated tests): ignore custom\ and cache\ (read the pak / generate, write nothing).
bool IgnoreCustom() {
    static const bool ignore = plat::HasEnv("SH_NO_CUSTOM");
    return ignore;
}

// custom/ (art over the pak) is a developer tool. The release exe never reads it, whatever the
// ini says: a custom/ left by an older build hid the updated pak art after updates.
bool UseCustom() {
    if (IgnoreCustom())
        return false;
    static const bool logged = [] {
        std::error_code ec;
        if (std::filesystem::is_directory(CustomDir(), ec))
            Log("custom: carpeta ignorada");
        return true;
    }();
    (void)logged;
    return false;
}

#ifndef SH_VERSION
#define SH_VERSION "dev"
#endif

// Files earlier versions generated into custom\ (pure caches, never meant to be edited): moved once
// to custom\_generado_antiguo\ (not deleted) so they can't hide newer art or carry old bugs.
void MoveOldGenerated() {
    std::error_code ec;
    const auto old = CustomDir() / "_generado_antiguo";
    for (const char* name : {"hd_font_accents.png", "menu_text"}) {
        const auto src = CustomDir() / name;
        if (!std::filesystem::exists(src, ec))
            continue;
        std::filesystem::create_directories(old, ec);
        auto dst = old / name;
        for (int i = 2; std::filesystem::exists(dst, ec); ++i)
            dst = old / (std::string(name) + "." + std::to_string(i));
        std::filesystem::rename(src, dst, ec);
        Log("custom: %s generado por una version anterior -> _generado_antiguo%s", name, ec ? " (fallo)" : "");
    }
}

// cache\ next to the exe: what the game builds from the player's disc (menu text, accents, button
// art the pak lacks). custom\ is only for the player's own files. The cache is rebuilt whenever the
// version changes: an update never keeps files made by an older build.
std::filesystem::path CacheDir() {
    static const std::filesystem::path dir = [] {
        // RecompLauncher: {data}/cache/generated, beside aurora's shader caches in {data}/cache/shaders
        // (UserDataDir): this folder is emptied on every new version.
        const auto c = plat::LauncherGameDir().empty() ? plat::ExeDir() / "cache"
                                                       : plat::LauncherGameDir() / "cache" / "generated";
        const auto stamp = c / "version.txt";
        std::string have;
        {
            std::ifstream f(stamp);
            std::getline(f, have);
        }
        if (have != SH_VERSION && !IgnoreCustom()) {
            std::error_code ec;
            std::filesystem::remove_all(c, ec);  // only ever holds generated files
            std::filesystem::create_directories(c, ec);
            std::ofstream(stamp) << SH_VERSION << "\n";
            MoveOldGenerated();
            Log("cache: nueva version %s, cache rehecha", SH_VERSION);
        }
        return c;
    }();
    return dir;
}


#ifndef _WIN32
// PNG decode through SDL (Linux: the pak and custom/ hold PNG; JPEG is only in the Windows launcher).
bool DecodePng(const std::vector<uint8_t>& png, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    SDL_Surface* src = SDL_LoadPNG_IO(SDL_IOFromConstMem(png.data(), png.size()), true);
    if (src == nullptr)
        return false;
    SDL_Surface* s = SDL_ConvertSurface(src, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(src);
    if (s == nullptr)
        return false;
    w = (uint32_t)s->w, h = (uint32_t)s->h;
    rgba.resize(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; y++)
        std::memcpy(&rgba[size_t(y) * w * 4], static_cast<const uint8_t*>(s->pixels) + size_t(y) * s->pitch, size_t(w) * 4);
    SDL_DestroySurface(s);
    return true;
}

bool SavePng(const std::filesystem::path& path, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    SDL_Surface* s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_RGBA32,
                                           const_cast<uint8_t*>(rgba.data()), (int)(w * 4));
    if (s == nullptr)
        return false;
    const bool ok = SDL_SavePNG(s, path.c_str());
    SDL_DestroySurface(s);
    return ok;
}
#else
void EnsureGdiplus() {
    static std::once_flag once;
    std::call_once(once, [] {
        ULONG_PTR token = 0;
        Gdiplus::GdiplusStartupInput in;
        Gdiplus::GdiplusStartup(&token, &in, nullptr);
    });
}
#endif

// SonicHeroes.pak (assets/pak/) and Launcher.pak (assets/launcher/): obfuscated, zstd-compressed
// files (format in pak.cpp, built by tools/make_pak.py).
PakFiles ReadPak(const char* file) {
        PakFiles files;
        std::ifstream in(plat::ResourceDir() / file, std::ios::binary | std::ios::ate);
        if (!in)
            return files;
        std::vector<uint8_t> all(size_t(in.tellg()));
        in.seekg(0);
        in.read(reinterpret_cast<char*>(all.data()), std::streamsize(all.size()));
        if (!ParsePak(all, files))
            Log("%s: formato no valido o dañado", file);
        Log("%s: %zu archivos", file, files.size());
        return files;
}

const PakFiles& Pak() {
    static const PakFiles pak = ReadPak("SonicHeroes.pak");
    return pak;
}

#ifdef _WIN32
// PNG bytes in memory -> RGBA8.
bool DecodePng(const std::vector<uint8_t>& png, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, png.size());
    if (mem == nullptr)
        return false;
    std::memcpy(GlobalLock(mem), png.data(), png.size());
    GlobalUnlock(mem);
    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(mem, TRUE, &stream) != S_OK) {
        GlobalFree(mem);
        return false;
    }
    EnsureGdiplus();
    bool ok = false;
    {
        Gdiplus::Bitmap bmp(stream);
        w = bmp.GetWidth(), h = bmp.GetHeight();
        Gdiplus::BitmapData bd;
        Gdiplus::Rect all(0, 0, (INT)w, (INT)h);
        if (bmp.GetLastStatus() == Gdiplus::Ok && w != 0 && h != 0 &&
            bmp.LockBits(&all, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) == Gdiplus::Ok) {
            rgba.assign(size_t(w) * h * 4, 0);
            for (uint32_t y = 0; y < h; y++) {
                const auto* row = (const uint8_t*)bd.Scan0 + y * bd.Stride;
                for (uint32_t x = 0; x < w; x++) {
                    uint8_t* d = &rgba[(size_t(y) * w + x) * 4];
                    d[0] = row[x * 4 + 2], d[1] = row[x * 4 + 1], d[2] = row[x * 4 + 0], d[3] = row[x * 4 + 3];
                }
            }
            bmp.UnlockBits(&bd);
            ok = true;
        }
    }
    stream->Release();
    return ok;
}
#endif

}  // namespace

bool LoadFileRgba(const std::filesystem::path& path, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);

// The player's custom\ file, else the pak's, else one the game generated earlier (cache\).
bool CustomLoad(const std::string& name, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    std::error_code ec;
    if (UseCustom() && std::filesystem::is_regular_file(CustomDir() / name, ec))
        return LoadFileRgba(CustomDir() / name, rgba, w, h);
    const auto& pak = Pak();
    if (const auto it = pak.find(name); it != pak.end())
        return DecodePng(it->second, rgba, w, h);
    if (!IgnoreCustom() && std::filesystem::is_regular_file(CacheDir() / name, ec))
        return LoadFileRgba(CacheDir() / name, rgba, w, h);
    return false;
}

bool LoadFileRgba(const std::filesystem::path& path, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
#ifndef _WIN32
    std::ifstream f(path, std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return !bytes.empty() && DecodePng(bytes, rgba, w, h);
#else
    EnsureGdiplus();
    Gdiplus::Bitmap bmp(path.c_str());
    if (bmp.GetLastStatus() != Gdiplus::Ok || bmp.GetWidth() == 0 || bmp.GetHeight() == 0)
        return false;
    w = bmp.GetWidth();
    h = bmp.GetHeight();
    Gdiplus::BitmapData bd;
    Gdiplus::Rect all(0, 0, (INT)w, (INT)h);
    if (bmp.LockBits(&all, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok)
        return false;
    rgba.assign(size_t(w) * h * 4, 0);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t* row = (const uint8_t*)bd.Scan0 + y * bd.Stride;
        for (uint32_t x = 0; x < w; x++) {
            uint8_t* d = &rgba[(size_t(y) * w + x) * 4];
            d[0] = row[x * 4 + 2];
            d[1] = row[x * 4 + 1];
            d[2] = row[x * 4 + 0];
            d[3] = row[x * 4 + 3];
        }
    }
    bmp.UnlockBits(&bd);
    return true;
#endif
}

// RGBA8 to a PNG file (Linux SDL, Windows GDI+).
bool SavePngFile(const std::filesystem::path& path, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0 || rgba.size() < size_t(w) * h * 4)
        return false;
#ifndef _WIN32
    return SavePng(path, rgba, w, h);
#else
    EnsureGdiplus();
    Gdiplus::Bitmap bmp((INT)w, (INT)h, PixelFormat32bppARGB);
    Gdiplus::BitmapData bd;
    Gdiplus::Rect all(0, 0, (INT)w, (INT)h);
    if (bmp.LockBits(&all, Gdiplus::ImageLockModeWrite, PixelFormat32bppARGB, &bd) != Gdiplus::Ok)
        return false;
    for (uint32_t y = 0; y < h; y++) {
        uint8_t* row = (uint8_t*)bd.Scan0 + y * bd.Stride;
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t* s = &rgba[(size_t(y) * w + x) * 4];
            row[x * 4 + 0] = s[2];
            row[x * 4 + 1] = s[1];
            row[x * 4 + 2] = s[0];
            row[x * 4 + 3] = s[3];
        }
    }
    bmp.UnlockBits(&bd);
    static const CLSID kPng = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
    return bmp.Save(path.c_str(), &kPng, nullptr) == Gdiplus::Ok;
#endif
}

void CustomSave(const std::string& name, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0 || rgba.size() < size_t(w) * h * 4 || IgnoreCustom())
        return;
    const auto path = CacheDir() / name;  // generated: cache\, never custom\ (the player's)
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (std::filesystem::exists(path, ec))
        return;
    if (SavePngFile(path, rgba, w, h))
        Log("cache: %s generado (copialo a custom\\ para editarlo)", name.c_str());
}

namespace {

// HD menu words of one language: HDMenus_<lang>.pak next to the exe, apart from SonicHeroes.pak so the
// game reads at startup only the small pak, and of these only the language it shows, one layer at a
// time when the game loads that texture. "menu_words/<lang>/..." -> that language's pak (nullptr: not
// a menu word, or no such pak: then SonicHeroes.pak, which held them before).
PakReader* MenuWordsPak(const std::string& name) {
    static const char* const kLangs[2] = {"en", "es"};  // the languages shipped (menu_words.cpp kLangDir)
    static PakReader paks[2];
    static bool ok[2];
    static std::once_flag once[2];
    if (name.compare(0, 11, "menu_words/") != 0 || name.size() < 14 || name[13] != '/')
        return nullptr;
    for (int i = 0; i < 2; i++) {
        if (name.compare(11, 2, kLangs[i]) != 0)
            continue;
        std::call_once(once[i], [i] {
            const std::string file = std::string("HDMenus_") + kLangs[i] + ".pak";
            ok[i] = paks[i].Open(plat::ResourceDir() / file);
            if (ok[i])
                Log("%s: %zu archivos (se leen al usarlos)", file.c_str(), paks[i].Count());
        });
        return ok[i] ? &paks[i] : nullptr;
    }
    return nullptr;
}

}  // namespace

bool PakFile(const std::string& name, std::vector<uint8_t>& bytes) {
    if (PakReader* mw = MenuWordsPak(name))
        return mw->Read(name, bytes);
    const auto it = Pak().find(name);
    if (it == Pak().end())
        return false;
    bytes = it->second;
    return true;
}

bool PakLoad(const std::string& name, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    if (PakReader* mw = MenuWordsPak(name)) {
        std::vector<uint8_t> png;
        return mw->Read(name, png) && DecodePng(png, rgba, w, h);
    }
    const auto it = Pak().find(name);
    return it != Pak().end() && DecodePng(it->second, rgba, w, h);
}

bool LauncherPakFile(const std::string& name, std::vector<uint8_t>& bytes) {
    static const PakFiles pak = ReadPak("Launcher.pak");
    const auto it = pak.find(name);
    if (it == pak.end())
        return false;
    bytes = it->second;
    return true;
}

// Generated data of any kind in cache\ (e.g. hd_font.cpp's learned letters).
bool CacheRead(const std::string& name, std::vector<uint8_t>& bytes) {
    if (IgnoreCustom())
        return false;
    std::ifstream f(CacheDir() / name, std::ios::binary);
    if (!f)
        return false;
    bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !bytes.empty();
}

void CacheWrite(const std::string& name, const std::vector<uint8_t>& bytes) {
    if (IgnoreCustom())
        return;
    const auto path = CacheDir() / name, tmp = CacheDir() / (name + ".tmp");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size())))
            return;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);  // whole file or none
}

// Generated file the game keeps adding to (not a player edit): rewritten each time.
void CustomReplace(const std::string& name, const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    if (IgnoreCustom())
        return;
    std::error_code ec;
    std::filesystem::remove(CacheDir() / name, ec);
    CustomSave(name, rgba, w, h);
}

}  // namespace sh
