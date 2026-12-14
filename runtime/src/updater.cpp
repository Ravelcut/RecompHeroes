// Update check (GitHub latest release, 3 s max).
// Notas: docs/notas_codigo.md#updater
#include "platform.h"
#include "runtime.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifndef SH_VERSION
#define SH_VERSION "0.0.0"
#endif

namespace sh {
namespace {

constexpr const char* kLatestApi = "https://api.github.com/repos/projectarchangelrecomped/RecompHeroes/releases/latest";

// Only https URLs on GitHub's own hosts may serve an update package: the release page on github.com
// the asset API (api.github.com, used with "Accept: application/octet-stream") and the asset CDN
// (objects./release-assets.githubusercontent.com). Anything else is rejected.
bool IsAllowedDownloadUrl(const std::string& url) {
    static const char* kHosts[] = {"github.com", "api.github.com", "objects.githubusercontent.com",
                                   "release-assets.githubusercontent.com"};
    if (url.rfind("https://", 0) != 0)
        return false;
    const size_t path = url.find('/', 8);
    std::string host = url.substr(8, path == std::string::npos ? std::string::npos : path - 8);
    const size_t colon = host.find(':');
    if (colon != std::string::npos)
        host.erase(colon);  // ignore any :port
    for (char& c : host)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const char* h : kHosts)
        if (host == h)
            return true;
    return false;
}

// --- SHA-256 (FIPS 180-4) ----------------------------------------------------------------------
struct Sha256 {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t buf[64];
    size_t n = 0;
    uint64_t len = 0;
    static uint32_t R(uint32_t x, int k) { return (x >> k) | (x << (32 - k)); }
    void Block(const uint8_t* p) {
        static const uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = R(w[i - 15], 7) ^ R(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = R(w[i - 2], 17) ^ R(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t t1 = hh + (R(e, 6) ^ R(e, 11) ^ R(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
            const uint32_t t2 = (R(a, 2) ^ R(a, 13) ^ R(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void Add(const uint8_t* p, size_t sz) {
        len += sz;
        while (sz > 0) {
            const size_t k = std::min(sz, 64 - n);
            std::memcpy(buf + n, p, k);
            n += k; p += k; sz -= k;
            if (n == 64) { Block(buf); n = 0; }
        }
    }
    std::string Hex() {
        const uint64_t bits = len * 8;
        const uint8_t one = 0x80, zero = 0;
        Add(&one, 1);
        while (n != 56) Add(&zero, 1);
        uint8_t l[8];
        for (int i = 0; i < 8; ++i) l[i] = uint8_t(bits >> (56 - 8 * i));
        Add(l, 8);
        static const char* d = "0123456789abcdef";
        std::string s;
        for (uint32_t v : h)
            for (int i = 28; i >= 0; i -= 4) s += d[(v >> i) & 15];
        return s;
    }
};

std::string FileSha256(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    Sha256 sh;
    std::vector<char> b(1 << 16);
    while (f) {
        f.read(b.data(), static_cast<std::streamsize>(b.size()));
        sh.Add(reinterpret_cast<const uint8_t*>(b.data()), static_cast<size_t>(f.gcount()));
    }
    return sh.Hex();
}

// --- running curl ------------------------------------------------------------------------------
#ifdef _WIN32
std::wstring W(const std::string& s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), static_cast<int>(w.size()));
    if (!w.empty()) w.pop_back();
    return w;
}
std::wstring System32(const wchar_t* exe) {
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    return std::wstring(dir, n) + L"\\" + exe;
}
// Runs a command without a console window; stdout into *out. Exit code, or -1.
int Run(const std::wstring& cmd, std::string* out) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (out != nullptr && !CreatePipe(&rd, &wr, &sa, 0)) return -1;
    if (rd != nullptr) SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = nullptr;
    PROCESS_INFORMATION pi{};
    std::wstring line = cmd;
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        if (rd) CloseHandle(rd);
        if (wr) CloseHandle(wr);
        return -1;
    }
    if (wr) CloseHandle(wr);
    if (rd != nullptr) {
        char b[4096];
        DWORD got = 0;
        while (ReadFile(rd, b, sizeof b, &got, nullptr) && got > 0) out->append(b, got);
        CloseHandle(rd);
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return static_cast<int>(code);
}
std::string Q(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return "\"" + std::string(reinterpret_cast<const char*>(u.data()), u.size()) + "\"";
}
int Curl(const std::string& args, std::string* out) { return Run(L"\"" + System32(L"curl.exe") + L"\" " + W(args), out); }
#else
std::string Q(const std::filesystem::path& p) {
    std::string s = "'";
    for (char c : p.string()) s += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return s + "'";
}
int Curl(const std::string& args, std::string* out) {
    const std::string cmd = "curl " + args + (out ? "" : " >/dev/null") + " 2>/dev/null";
    FILE* f = popen(cmd.c_str(), "r");
    if (f == nullptr) return -1;
    char b[4096];
    size_t got;
    while ((got = std::fread(b, 1, sizeof b, f)) > 0)
        if (out) out->append(b, got);
    const int st = pclose(f);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
#endif

// --- the release JSON --------------------------------------------------------------------------
// The string value of "key" at or after pos (npos if none before `limit`).
std::string JsonStr(const std::string& j, const char* key, size_t pos, size_t limit = std::string::npos, size_t* at = nullptr) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k, pos);
    if (p == std::string::npos || p >= limit) return {};
    p += k.size();
    while (p < j.size() && (j[p] == ' ' || j[p] == ':' || j[p] == '\n' || j[p] == '\r' || j[p] == '\t')) ++p;
    if (p >= j.size() || j[p] != '"') return {};
    const size_t e = j.find('"', p + 1);
    if (e == std::string::npos) return {};
    if (at) *at = p;
    return j.substr(p + 1, e - p - 1);
}

std::vector<int> Version(const std::string& s) {
    std::vector<int> v;
    size_t i = (s.size() > 0 && (s[0] == 'v' || s[0] == 'V')) ? 1 : 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
        v.push_back(std::atoi(s.c_str() + i));
        while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
        if (i < s.size() && s[i] == '.') ++i;
    }
    while (v.size() < 3) v.push_back(0);
    return v;
}

const char* AssetName() {
#ifdef _WIN32
    return "SonicHeroes-PC.zip";
#else
    return std::getenv("APPIMAGE") != nullptr ? "SonicHeroes-x86_64.AppImage" : "SonicHeroes-Linux.tar.gz";
#endif
}

// The update script runs once this process has gone: package over the folder, then the new exe.
bool StartApply(const std::filesystem::path& dir, const std::filesystem::path& pkg, const char* exe) {
#ifdef _WIN32
    const unsigned long pid = GetCurrentProcessId();
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::filesystem::path script = std::filesystem::path(tmp) / L"SonicHeroes-update.cmd";
    std::ofstream f(script, std::ios::binary);
    if (!f) return false;
    const std::string p = std::to_string(pid);
    f << "@echo off\r\nchcp 65001 >nul\r\n"
      << ":w\r\ntasklist /fi \"PID eq " << p << "\" /nh | find \"" << p << "\" >nul && (timeout /t 1 /nobreak >nul & goto w)\r\n"
      << "tar -xf " << Q(pkg) << " -C " << Q(dir) << "\r\n"
      << "if not errorlevel 1 del " << Q(pkg) << "\r\n"
      << "start \"\" " << Q(dir / (std::string(exe) + ".exe")) << "\r\n"
      << "(goto) 2>nul & del \"%~f0\"\r\n";
    f.close();
    std::wstring cmd = L"\"" + System32(L"cmd.exe") + L"\" /c \"" + script.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, dir.wstring().c_str(), &si, &pi))
        return false;
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return true;
#else
    const std::string pid = std::to_string(getpid());
    std::string sh = "while kill -0 " + pid + " 2>/dev/null; do sleep 0.2; done; ";
    if (const char* img = std::getenv("APPIMAGE")) {
        const std::filesystem::path self = img;
        sh += "chmod +x " + Q(pkg) + " && mv -f " + Q(pkg) + " " + Q(self) + "; exec " + Q(self);
    } else {
        // --strip-components=1: up to 0.9.3 the tar held a SonicHeroes/ folder, from 0.9.4 on its files
        // are at the top under ./ (tools/package-linux.sh); both lose just that first part.
        sh += "tar -xzf " + Q(pkg) + " -C " + Q(dir) + " --strip-components=1 && rm -f " + Q(pkg) + "; exec " + Q(dir / exe);
    }
    const pid_t child = fork();
    if (child < 0) return false;
    if (child == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", sh.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    return true;
#endif
}

// Downloads the package, checks its SHA-256 and starts the script that applies it once this process
// has closed. 0 ok, 1 download failed, 2 rejected (non-GitHub URL, or missing/mismatched sha256
// digest), 3 could not start the update. Fail closed: only an https URL on a GitHub host plus a
// matching sha256 digest from the release JSON are accepted; anything else is rejected before the
// package is touched.
// `auth`: extra curl arguments. `exe`: started once applied.
int ApplyUpdate(const std::filesystem::path& exe_dir, const std::string& url, const std::string& digest,
                const char* asset = nullptr, const std::string& auth = {}, const char* exe = "SonicHeroes") {
    const std::filesystem::path pkg = exe_dir / (std::string(asset != nullptr ? asset : AssetName()) + ".download");
    std::error_code ec;
    std::filesystem::remove(pkg, ec);
    if (!IsAllowedDownloadUrl(url))
        return 2;
    if (Curl("-fsSL --retry 2 -A SonicHeroesRecomp " + auth + " -o " + Q(pkg) + " \"" + url + "\"", nullptr) != 0) {
        std::filesystem::remove(pkg, ec);
        return 1;
    }
    if (digest.rfind("sha256:", 0) != 0 || FileSha256(pkg) != digest.substr(7)) {
        std::filesystem::remove(pkg, ec);
        return 2;
    }
    return StartApply(exe_dir, pkg, exe) ? 0 : 3;
}


std::string ReleasePage(const std::string& tag) {
    return "https://github.com/projectarchangelrecomped/RecompHeroes/releases/tag/" + tag;
}
std::string Shown(const std::string& tag) { return tag.size() > 1 && (tag[0] == 'v' || tag[0] == 'V') ? tag.substr(1) : tag; }

}  // namespace

void UpdatePreview() {
    const std::vector<int> v = Version(SH_VERSION);
    const std::string next = std::to_string(v[0]) + "." + std::to_string(v[1]) + "." + std::to_string(v[2] + 1);
    static const char* names[] = {"Sí / Yes", "No", "No preguntar de nuevo / Don't ask again"};
    // The real window; Yes only pretends (2 s of "downloading"), the language is not saved.
    const int c = UpdateWindow(next, "https://github.com/projectarchangelrecomped/RecompHeroes/releases/latest",
                               [] { plat::SleepMs(2000); return std::getenv("SH_PREVIEW_FAIL") ? 1 : 0; }, true);
    if (std::getenv("SH_UPDATE_SHOT") != nullptr)
        return;  // offscreen render only
    const std::string msg = std::string("Preview: elegido \"") + names[c >= 0 && c <= 2 ? c : 1] +
                            "\".\nNo se descarga nada ni se cambia el ini.";
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Update preview", msg.c_str(), nullptr);
}

bool UpdateCheck(const std::filesystem::path& exe_dir) {
    // RecompLauncher installs and updates the game itself: no check while it started us. The ini
    // is not touched, so the game started by hand still checks.
    if (!g_settings.update_check || plat::HasEnv("SH_NO_UPDATE") || plat::FromRecompLauncher())
        return false;
    std::string json;
    if (Curl("-fsSL --max-time 3 -H \"Accept: application/vnd.github+json\" -A SonicHeroesRecomp " + std::string(kLatestApi), &json) != 0)
        return false;  // offline, rate limit...
    const std::string tag = JsonStr(json, "tag_name", 0);
    // Testing: SH_VERSION_OVERRIDE pretends an older build, SH_UPDATE_ANSWER (0 yes, 1 no, 2 never) answers the modal.
    const char* ver = std::getenv("SH_VERSION_OVERRIDE");
    if (tag.empty() || !(Version(tag) > Version(ver != nullptr && *ver ? ver : SH_VERSION)))
        return false;
    // The asset for this platform: its name, then its digest and URL (same JSON object).
    const std::string name = std::string("\"") + AssetName() + "\"";
    const size_t at = json.find(name);
    if (at == std::string::npos)
        return false;
    size_t url_at = std::string::npos;
    const std::string url = JsonStr(json, "browser_download_url", at, std::string::npos, &url_at);
    const std::string digest = JsonStr(json, "digest", at, url_at);
    if (url.empty() || !IsAllowedDownloadUrl(url))
        return false;
    auto apply = [&] { return ApplyUpdate(exe_dir, url, digest); };
    int choice;
    if (const char* answer = std::getenv("SH_UPDATE_ANSWER"); answer != nullptr && *answer) {
        choice = std::atoi(answer);
        if (choice == 0 && apply() != 0)
            return false;
    } else {
        choice = UpdateWindow(Shown(tag), ReleasePage(tag), apply, false);  // Yes: applied inside
    }
    if (choice == 2) {
        g_settings.update_check = false;
        SettingsSave();
    }
    return choice == 0;
}


}  // namespace sh
