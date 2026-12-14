// Frame-time monitor: writes perf.log next to the game with every hitch (a game or render frame
// longer than kSpikeMs) and a one-line summary for each second that dropped below 58 fps, with
// what happened in it (pipelines compiled, texture upload, REL linked, game mode). Cheap: two
// clock reads per frame, output only on hitches.
#include "runtime.h"
#include "platform.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <time.h>
#endif

struct AuroraStatsPerf { uint32_t queued, created, draws, merged, vert, uni, idx, stor, tex; };
extern "C" const AuroraStatsPerf* aurora_get_stats();
extern "C" void sh_texture_perf_take(unsigned* count, double ms[3]);
extern "C" void dol_aurora_perf_take(double ms[2]);
extern "C" void dol_aurora_fence_perf_take(unsigned* count, double* total_ms, double* max_ms);
extern "C" void sh_pipeline_perf_take(unsigned* count, double* totalMs, double* maxMs);
extern "C" unsigned sh_uber_draws_take();  // draws drawn with the ubershader (hybrid mode)
extern "C" void dol_aurora_interp_perf_take(unsigned* n, double* ms, double* max, unsigned* slot, unsigned* blocked);
extern "C" void (*aurora_present_perf_hook)(double submit_ms, double present_ms, double gpu_ms);
extern "C" bool aurora_gpu_time_force;
extern "C" int aurora_display_refresh_hz(void);

namespace sh {
namespace {
// CPU seconds used by the calling thread / the whole process (perf.log SH_PERF_AVG).
void CpuSeconds(double& thread_s, double& process_s) {
#ifdef _WIN32
    FILETIME c, e, k, u;
    auto sec = [](const FILETIME& f) { return ((uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 1e-7; };
    thread_s = GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u) ? sec(k) + sec(u) : 0.0;
    process_s = GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u) ? sec(k) + sec(u) : 0.0;
#else
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    thread_s = ts.tv_sec + ts.tv_nsec * 1e-9;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    process_s = ts.tv_sec + ts.tv_nsec * 1e-9;
#endif
}
using Clock = std::chrono::steady_clock;
// SH_PERF_SPIKE_MS=<ms>: hitch threshold (default 25); SH_PERF_SECONDS=1: a summary line for every
// second (worst frame), not only the slow ones (A/B of menu transitions), here and in perf_bajones.log
// (with the average GPU time).
const double kSpikeMs = [] {
    const char* e = std::getenv("SH_PERF_SPIKE_MS");
    return e != nullptr && std::atof(e) > 0 ? std::atof(e) : 25.0;
}();
const bool g_every_second = std::getenv("SH_PERF_SECONDS") != nullptr;
const Clock::time_point g_t0 = Clock::now();
std::mutex g_mu;
FILE* g_file = nullptr;
std::atomic<uint32_t> g_last_created{0};
char g_rel[32] = "-";
double g_menu_ms = 0;  // SettingsUpdateFrame (PC menu, previews) of the previous present

double Now() { return std::chrono::duration<double>(Clock::now() - g_t0).count(); }

FILE* File() {
    if (g_file == nullptr) {
        g_file = std::fopen("perf.log", "w");
        if (g_file != nullptr)
            std::fprintf(g_file, "# t(s) hilo ms | pipes=compilados en el frame (en cola) tex=KB subidos | rel modo\n");
    }
    return g_file;
}

void Line(const char* fmt, ...) {
    std::lock_guard lock{g_mu};
    FILE* f = File();
    if (f == nullptr)
        return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fputc('\n', f);
    std::fflush(f);
}

struct Second {
    double start = 0, worst = 0;
    int frames = 0, hitches = 0;
    uint32_t pipes = 0;
};

void Track(Second& s, const char* who, double t, double ms, uint32_t pipes) {
    if (s.start == 0)
        s.start = t;
    ++s.frames;
    s.pipes += pipes;
    if (ms > s.worst)
        s.worst = ms;
    if (ms > kSpikeMs)
        ++s.hitches;
    if (t - s.start >= 1.0) {
        const double fps = s.frames / (t - s.start);
        if (fps < 58.0 || s.hitches > 0 || g_every_second)
            Line("%8.2f %s seg: %.0f fps, peor %.1f ms, %d tirones, pipes %u | %s", t, who, fps, s.worst, s.hitches,
                 s.pipes, g_rel);
        s = Second{};
        s.start = t;
    }
}

// ---- perf_bajones.log: drop profiler (SH_PERF_DROPS) ----
// Notas: docs/notas_codigo.md#perf-drop-profiler
struct DropEv {
    double t = 0;  // s (Now)
    char k = 0;    // 'P' present to the screen, 'R' render frame, 'G' game frame
    float v[8] = {};
    uint32_t u[4] = {};
};
constexpr size_t kDropRing = 4096;
std::mutex g_dmu;
DropEv g_dring[kDropRing];
uint64_t g_dhead = 0;
double g_dlast_present = 0;
bool g_drops = false;
std::mutex g_dfmu;
FILE* g_dfile = nullptr;
std::atomic<int> g_target_hz{60};

void DropPush(DropEv& e) {
    std::lock_guard lock{g_dmu};
    if (e.k == 'P') {
        e.v[0] = g_dlast_present != 0 ? float((e.t - g_dlast_present) * 1000.0) : 0.f;
        g_dlast_present = e.t;
    }
    g_dring[g_dhead++ % kDropRing] = e;
}

void DLine(const char* fmt, ...) {
    std::lock_guard lock{g_dfmu};
    if (g_dfile == nullptr)
        return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(g_dfile, fmt, ap);
    va_end(ap);
    std::fputc('\n', g_dfile);
}

void DFlush() {
    std::lock_guard lock{g_dfmu};
    if (g_dfile != nullptr)
        std::fflush(g_dfile);
}

// Submit thread, after each present to the screen.
void DropPresentHook(double submit_ms, double present_ms, double gpu_ms) {
    DropEv e;
    e.t = Now();
    e.k = 'P';
    e.v[1] = float(submit_ms);
    e.v[2] = float(present_ms);
    e.v[3] = float(gpu_ms);
    DropPush(e);
}

int DropTargetHz() {
    int hz = std::max(60, g_target_hz.load(std::memory_order_relaxed));
    if (g_settings.vsync == 0) {
        static int s_display = 0;
        static double s_asked = -10;
        if (Now() - s_asked > 5.0) {  // render (SDL) thread
            s_asked = Now();
            s_display = aurora_display_refresh_hz();
        }
        if (s_display >= 30 && s_display < hz)
            hz = s_display;
    }
    return hz;
}

void DropEvLine(const DropEv& e, double t1) {
    const double rel = (e.t - t1) * 1000.0;
    if (e.k == 'P')
        DLine("            %+7.1f pantalla   intervalo %5.1f | gpu %5.1f | submit %.1f present %.1f", rel, e.v[0],
              e.v[3], e.v[1], e.v[2]);
    else if (e.k == 'R')
        DLine("            %+7.1f render     parse %.1f present %.1f menu %.1f | interp %ux %.1f ms (peor %.1f) | "
              "pipes %u tex %u (%.1f ms) draws %u | sin hueco %u espera juego %u",
              rel, e.v[0], e.v[1], e.v[2], e.u[3] >> 20, e.v[4], e.v[5], e.u[0], e.u[1], e.v[3], e.u[2],
              (e.u[3] >> 10) & 0x3FFu, e.u[3] & 0x3FFu);
    else if (e.k == 'G')
        DLine("            %+7.1f juego      frame %5.1f ocupado %5.1f | dvd %u (%.1f ms) | vallas %.1f ms", rel, e.v[0],
              e.v[1], e.u[0], e.v[2], e.v[3]);
}

// Causes of a drop (bits), in the order they are written.
const char* const kDropCause[] = {"shaders",      "texturas",   "disco",         "present bloqueado", "gpu",
                                  "juego lento",  "sin frame del juego", "cpu render", "interpolado lento",
                                  "sin hueco de frame", "espera al juego", "submit", "ningun hilo ocupado"};
constexpr int kDropCauses = int(sizeof kDropCause / sizeof kDropCause[0]);

struct DropInfo {
    float gpu = -1, game_busy = 0, game_ms = 0, rcpu = 0, imax = 0, texms = 0, dvdms = 0, ims = 0;
    unsigned games = 0, pipes = 0, tex = 0, dvd = 0, slot = 0, blk = 0, inter = 0, draws = 0;
    const DropEv* lastg = nullptr;
    uint32_t mask = 0;
    char why[600] = {};
};

DropInfo DropStudy(const DropEv& p, const std::vector<DropEv>& hist, float norm, float target_ms) {
    DropInfo d;
    const float iv = p.v[0];
    const double t1 = p.t, t0 = p.t - iv / 1000.0, w0 = t0 - 0.020;
    for (const DropEv& e : hist) {
        if (e.k == 'P' && e.t >= t0 - 0.03 && e.t <= t1 + 0.06)  // GPU time is read back a few presents late
            d.gpu = std::max(d.gpu, e.v[3]);
        if (e.k == 'G' && e.t <= t1)
            d.lastg = &e;
        if (e.t < w0 || e.t > t1 + 0.002)
            continue;
        if (e.k == 'G') {
            ++d.games;
            d.game_ms = std::max(d.game_ms, e.v[0]);
            d.game_busy = std::max(d.game_busy, e.v[1]);
            d.dvd += e.u[0];
            d.dvdms += e.v[2];
        } else if (e.k == 'R') {
            d.rcpu = std::max(d.rcpu, e.v[0] + e.v[1] + e.v[2]);
            d.pipes += e.u[0];
            d.tex += e.u[1];
            d.texms += e.v[3];
            d.draws = std::max(d.draws, e.u[2]);
            d.inter += e.u[3] >> 20;
            d.ims += e.v[4];
            d.imax = std::max(d.imax, e.v[5]);
            d.slot += (e.u[3] >> 10) & 0x3FFu;
            d.blk += e.u[3] & 0x3FFu;
        }
    }
    int wn = 0;
    const auto add = [&](int bit, const char* fmt, auto... a) {
        d.mask |= 1u << bit;
        if (wn > 0 && wn < int(sizeof d.why) - 3)
            wn += std::snprintf(d.why + wn, sizeof d.why - wn, ", ");
        if (wn < int(sizeof d.why))
            wn += std::snprintf(d.why + wn, sizeof d.why - wn, fmt, a...);
    };
    if (d.pipes)
        add(0, "shaders compilados %u", d.pipes);
    if (d.texms > 2.f)
        add(1, "texturas nuevas %u (%.1f ms)", d.tex, d.texms);
    if (d.dvd)
        add(2, "disco %u lecturas (%.1f ms)", d.dvd, d.dvdms);
    if (p.v[2] > iv * 0.4f)
        add(3, "Present() bloqueado %.1f ms (GPU/compositor/vsync)", p.v[2]);
    if (d.gpu > std::max(target_ms, norm))
        add(4, "GPU %.1f ms (objetivo %.1f)", d.gpu, target_ms);
    if (d.game_busy > 16.7f)
        add(5, "juego lento: frame ocupado %.1f ms", d.game_busy);
    else if (d.games == 0 && iv > 20.f)
        add(6, "sin frame del juego en %.0f ms", iv);
    if (d.rcpu > target_ms)
        add(7, "CPU render %.1f ms (parse+present+menu)", d.rcpu);
    if (d.imax > target_ms)
        add(8, "interpolado lento %.1f ms", d.imax);
    if (d.slot)
        add(9, "sin hueco de frame %u (GPU/envio atrasados)", d.slot);
    if (d.blk)
        add(10, "interpolado esperando al juego %u", d.blk);
    if (p.v[1] > iv * 0.3f)
        add(11, "Submit %.1f ms", p.v[1]);
    if (wn == 0)
        add(12, "ningun hilo ocupado: SO/planificador, vsync perdido o compositor");
    return d;
}

void DropWrite(const DropEv& p, const std::vector<DropEv>& hist, float norm, int target, const char* tag) {
    const DropInfo d = DropStudy(p, hist, norm, 1000.f / float(target));
    const float iv = p.v[0];
    const double t1 = p.t, t0 = p.t - iv / 1000.0;
    DLine("%9.3f %s %5.1f ms (normal %.1f, objetivo %d fps) | %s modo %u | lider %.0f %.0f %.0f", t1, tag, iv, norm,
          target, g_rel, d.lastg ? d.lastg->u[2] : 99u, d.lastg ? d.lastg->v[4] : 0.f, d.lastg ? d.lastg->v[5] : 0.f,
          d.lastg ? d.lastg->v[6] : 0.f);
    DLine("          causa: %s", d.why);
    DLine("          gpu %.1f | submit %.1f present %.1f | render %.1f | interp %ux %.1f ms (peor %.1f) | "
          "juego %u frames, %.1f ms ocupado %.1f | draws %u",
          d.gpu, p.v[1], p.v[2], d.rcpu, d.inter, d.ims, d.imax, d.games, d.game_ms, d.game_busy, d.draws);
    for (const DropEv& e : hist)
        if (e.t >= t0 - 0.05 && e.t <= t1 + 0.0005)
            DropEvLine(e, t1);
}

// One present to the screen, at least 60 ms old. A drop: much longer than the usual interval (median of
// the last 240) and than the target's. Written in full: the worst drop of each second (at the end of the
// second, with the summary) and every hitch of 33 ms or more (4 a second at most).
void DropOne(const DropEv& p, const std::vector<DropEv>& hist) {
    static float s_ivs[240];
    static unsigned s_ivn = 0;
    static float s_norm = 0;
    static double s_sec = 0;
    static unsigned s_n = 0, s_drops = 0, s_gpu_n = 0, s_big = 0;
    static unsigned s_cause[kDropCauses] = {};
    static double s_gpu = 0;
    static float s_worst = 0;
    static std::vector<float> s_secivs;
    static DropEv s_wp;  // worst drop of this second (k = 0: none)
    static bool s_wp_written = false;
    const float iv = p.v[0];
    if (iv <= 0)
        return;
    s_ivs[s_ivn++ % 240] = iv;
    if (s_norm == 0 || s_ivn % 60 == 0) {
        float tmp[240];
        const unsigned n = std::min(s_ivn, 240u);
        std::copy(s_ivs, s_ivs + n, tmp);
        std::nth_element(tmp, tmp + n / 2, tmp + n);
        s_norm = tmp[n / 2];
    }
    if (s_sec == 0)
        s_sec = p.t;
    ++s_n;
    s_worst = std::max(s_worst, iv);
    s_secivs.push_back(iv);
    if (p.v[3] >= 0) {
        s_gpu += p.v[3];
        ++s_gpu_n;
    }
    const int target = DropTargetHz();
    const float target_ms = 1000.f / float(target);
    if (s_ivn >= 30 && iv > std::max({s_norm * 1.6f, s_norm + 3.f, target_ms * 1.6f})) {
        ++s_drops;
        const DropInfo d = DropStudy(p, hist, s_norm, target_ms);
        for (int i = 0; i < kDropCauses; ++i)
            s_cause[i] += (d.mask >> i) & 1u;
        const bool big = iv >= std::max(33.f, target_ms * 3.f);
        bool wrote = false;
        if (big && s_big < 4) {
            ++s_big;
            DropWrite(p, hist, s_norm, target, "TIRON");
            DFlush();
            wrote = true;
        }
        if (s_wp.k == 0 || iv > s_wp.v[0]) {
            s_wp = p;
            s_wp_written = wrote;
        }
    }
    if (p.t - s_sec >= 1.0) {
        if (s_wp.k != 0 && !s_wp_written)
            DropWrite(s_wp, hist, s_norm, target, "BAJON");
        unsigned gn = 0, rn = 0, pipes = 0, tex = 0, dvd = 0, slot = 0, blk = 0;
        float gbusy = 0, gmax = 0, rcpu = 0, rmax = 0, ims = 0;
        for (const DropEv& e : hist) {
            if (e.t < s_sec || e.t > p.t)
                continue;
            if (e.k == 'G') {
                ++gn;
                gbusy += e.v[1];
                gmax = std::max(gmax, e.v[1]);
                dvd += e.u[0];
            } else if (e.k == 'R') {
                ++rn;
                const float r = e.v[0] + e.v[1] + e.v[2];
                rcpu += r;
                rmax = std::max(rmax, r);
                ims += e.v[4];
                pipes += e.u[0];
                tex += e.u[1];
                slot += (e.u[3] >> 10) & 0x3FFu;
                blk += e.u[3] & 0x3FFu;
            }
        }
        const double span = p.t - s_sec;
        const double fps = s_n / span;
        if (fps < target * 0.95 || s_drops > 0 || g_every_second) {
            std::sort(s_secivs.begin(), s_secivs.end(), std::greater<float>());
            const float p99 = s_secivs[std::min<size_t>(s_secivs.size() - 1, s_secivs.size() / 100)];
            char causes[400] = "-";
            int cn = 0;
            for (int i = 0; i < kDropCauses; ++i)
                if (s_cause[i] != 0 && cn < int(sizeof causes) - 40)
                    cn += std::snprintf(causes + cn, sizeof causes - cn, "%s%s %u", cn ? ", " : "", kDropCause[i],
                                        s_cause[i]);
            DLine("%9.3f seg: %.0f fps de %d | juego %.0f fps | peor %.1f ms, 1%% %.1f | bajones %u: %s", p.t, fps,
                  target, gn / span, s_worst, p99, s_drops, causes);
            DLine("          medias: gpu %.1f | render %.1f (peor %.1f) | interp %.0f ms/s | juego ocupado %.1f (peor %.1f) | "
                  "pipes %u tex %u dvd %u | sin hueco %u espera juego %u | %s",
                  s_gpu_n ? s_gpu / s_gpu_n : -1.0, rn ? rcpu / rn : 0.f, rmax, ims / span, gn ? gbusy / gn : 0.f, gmax,
                  pipes, tex, dvd, slot, blk, g_rel);
            DFlush();
        }
        s_sec = p.t;
        s_n = s_drops = s_gpu_n = s_big = 0;
        std::fill_n(s_cause, kDropCauses, 0u);
        s_gpu = 0;
        s_worst = 0;
        s_secivs.clear();
        s_wp = DropEv{};
        s_wp_written = false;
    }
}

// Render thread, once per game frame presented: drains the events and looks at the presents to the
// screen at least 60 ms old (their GPU times are read back by then).
void DropAnalyze() {
    static std::vector<DropEv> hist;
    static uint64_t seen = 0;
    static double done_t = 0;
    {
        std::lock_guard lock{g_dmu};
        if (g_dhead - seen > kDropRing)
            seen = g_dhead - kDropRing;
        for (; seen < g_dhead; ++seen)
            hist.push_back(g_dring[seen % kDropRing]);
    }
    const double tnow = Now();
    for (const DropEv& p : hist)
        if (p.k == 'P' && p.t > done_t && p.t <= tnow - 0.06) {
            done_t = p.t;
            DropOne(p, hist);
        }
    // Keep 1.5 s: the worst drop of a second is written at its end, with the 50 ms before it.
    hist.erase(std::remove_if(hist.begin(), hist.end(), [&](const DropEv& e) { return e.t < tnow - 1.5; }),
               hist.end());
}
}  // namespace

void PerfDropsInit() {
    const char* e = std::getenv("SH_PERF_DROPS");
    g_drops = e != nullptr && *e != '0';
    if (!g_drops)
        return;
    g_dfile = plat::Fopen(plat::ExeDir() / "perf_bajones.log", "w");
    if (g_dfile == nullptr) {
        g_drops = false;
        return;
    }
    std::fprintf(g_dfile,
                 "# perf_bajones.log: cada present a pantalla mucho mas largo de lo normal (BAJON) con su causa probable\n"
                 "# y los eventos de los 50 ms anteriores (tiempos en ms relativos al bajon); 'seg:' = segundo por debajo\n"
                 "# del objetivo. pantalla = hilo de envio (Submit/Present, gpu = tiempo de GPU del frame), render = hilo\n"
                 "# render por frame del juego (parse = comandos GX, interp = frames intermedios), juego = frame del juego\n"
                 "# (ocupado = sin contar la espera del juego). t en segundos desde el arranque (como perf.log).\n");
    std::fflush(g_dfile);
    aurora_gpu_time_force = true;  // before the renderer starts: GPU timestamps on the device
    aurora_present_perf_hook = DropPresentHook;
}

void PerfTargetHz(int hz) {
    g_target_hz.store(hz, std::memory_order_relaxed);
    if (g_drops)
        DLine("%9.3f ---- objetivo %d fps", Now(), hz), DFlush();
}

void PerfRel(const char* what, const char* name) {
    std::snprintf(g_rel, sizeof g_rel, "%s", name);
    Line("%8.2f ---- %s %s", Now(), what, name);
    if (g_drops)
        DLine("%9.3f ---- %s %s", Now(), what, name), DFlush();
}

double g_game_last = 0;
int g_stall_dumps = 0;

// Game thread idle loop: true when no guest frame for 30 ms, then every 100 ms of the same stall
// (5 dumps at most) so a long wait shows how it evolves. Logs the stall length as a header.
bool PerfStallCheck() {
    if (g_game_last == 0 || g_stall_dumps >= 5)
        return false;
    const double ms = (Now() - g_game_last) * 1000.0;
    if (ms < 30.0 + 100.0 * g_stall_dumps)
        return false;
    ++g_stall_dumps;
    Line("%8.2f parada %.0f ms sin frame del juego, todos los hilos dormidos:", Now(), ms);
    return true;
}

void PerfText(const char* text) { Line("%8.2f        %s", Now(), text); }

double PerfSeconds() { return Now(); }

// Game thread, once per guest frame (GXCopyDisp).
void PerfGameFrame() {
    static double last = 0;
    static Second sec;
    const double t = Now();
    if (last != 0) {
        const double ms = (t - last) * 1000.0;
        // VI retraceCount (r13-0x60E4, bumped by the VI interrupt): a long frame spanning several
        // retraces with no GXCopyDisp = the game waiting on VI itself (VIWaitForRetrace loops).
        const uint32_t retrace = Read32(0x80432D60u - 0x60E4u);
        static uint32_t last_retrace = 0;
        static double last_idle = 0;
        const double idle = GuestIdleSeconds();
        uint32_t dvd_reads = 0;
        double dvd_ms = 0;
        DvdPerfTake(&dvd_reads, &dvd_ms);
        unsigned fences = 0;
        double fence_ms = 0, fence_max = 0;
        dol_aurora_fence_perf_take(&fences, &fence_ms, &fence_max);
        if (ms > kSpikeMs) {
            const uint32_t ms_ptr = Read32(0x8042C180u);
            Line("%8.2f juego  %6.1f ms | retraces %u | ocioso %.1f ms | dvd %u lect %.1f ms | vallas %u %.1f ms (peor %.1f) | %s modo %u action %u",
                 t, ms, retrace - last_retrace, (idle - last_idle) * 1000.0, dvd_reads, dvd_ms, fences, fence_ms,
                 fence_max, g_rel, ms_ptr ? Read32(ms_ptr + 0x38u) : 99u, Read32(0x8029C31Cu));
        }
        // SH_PERF_FENCES=1: every 60 guest frames, fence count and issue->done latency (steady state).
        static const bool fence_log = std::getenv("SH_PERF_FENCES") != nullptr;
        if (fence_log) {
            static unsigned acc_n = 0, acc_frames = 0;
            static double acc_ms = 0, acc_max = 0;
            acc_n += fences;
            acc_ms += fence_ms;
            if (fence_max > acc_max)
                acc_max = fence_max;
            if (++acc_frames == 60) {
                Line("%8.2f vallas 60 frames: %u, total %.1f ms, media %.3f ms, peor %.2f | %s", t, acc_n, acc_ms,
                     acc_n ? acc_ms / acc_n : 0.0, acc_max, g_rel);
                acc_n = acc_frames = 0;
                acc_ms = acc_max = 0;
            }
        }
        // SH_PERF_AVG=1: every second, the game thread's average busy time per frame (frame time
        // minus guest idle), to compare screens on slow CPUs (Steam Deck story select).
        static const bool avg_log = std::getenv("SH_PERF_AVG") != nullptr;
        if (avg_log) {
            static double a_start = 0, a_busy = 0, a_max = 0;
            static unsigned a_n = 0;
            const double busy = ms - (idle - last_idle) * 1000.0;
            a_busy += busy;
            a_max = busy > a_max ? busy : a_max;
            ++a_n;
            if (a_start == 0)
                a_start = t;
            if (t - a_start >= 1.0) {
                static double last_th = 0, last_pr = 0, last_t = 0;
                double th, pr;
                CpuSeconds(th, pr);
                const double span = last_t ? t - last_t : 0.0;
                Line("%8.2f media  juego %u frames, ocupado %.2f ms (peor %.2f) | cpu hilo %.0f%% proceso %.0f%% | %s", t,
                     a_n, a_busy / a_n, a_max, span > 0 ? (th - last_th) * 100.0 / span : 0.0,
                     span > 0 ? (pr - last_pr) * 100.0 / span : 0.0, g_rel);
                last_th = th;
                last_pr = pr;
                last_t = t;
                a_start = t;
                a_busy = a_max = 0;
                a_n = 0;
            }
        }
        if (g_drops) {
            DropEv e;
            e.t = t;
            e.k = 'G';
            e.v[0] = float(ms);
            e.v[1] = float(ms - (idle - last_idle) * 1000.0);
            e.v[2] = float(dvd_ms);
            e.v[3] = float(fence_ms);
            const uint32_t pl = Read32(0x802AD070u);  // leader
            if (pl >= 0x80000000u && pl < 0x81800000u) {
                uint32_t b[3] = {Read32(pl + 0x708u), Read32(pl + 0x70Cu), Read32(pl + 0x710u)};
                std::memcpy(&e.v[4], b, sizeof b);
            }
            e.u[0] = dvd_reads;
            const uint32_t ms_ptr = Read32(0x8042C180u);
            e.u[2] = ms_ptr ? Read32(ms_ptr + 0x38u) : 99u;
            DropPush(e);
        }
        last_retrace = retrace;
        last_idle = idle;
        Track(sec, "juego ", t, ms, 0);
    }
    last = t;
    g_game_last = t;
    g_stall_dumps = 0;
}

void PerfMenuMs(double ms) { g_menu_ms += ms; }

uint32_t PipelinesQueued() {
    const AuroraStatsPerf* st = aurora_get_stats();
    return st ? st->queued : 0;
}

// Render thread, once per presented frame.
void PerfPresent() {
    static double last = 0;
    static Second sec;
    const double t = Now();
    const AuroraStatsPerf* st = aurora_get_stats();
    const uint32_t created = st ? st->created : 0;
    const uint32_t pipes = created - g_last_created.exchange(created);
    unsigned ntex = 0;
    double tms[3] = {};
    sh_texture_perf_take(&ntex, tms);
    double rms[2] = {};
    dol_aurora_perf_take(rms);
    const double menu = g_menu_ms;
    g_menu_ms = 0;
    // Burst wall time: from the queue leaving 0 until it drains (frame resolution).
    static double q_start = 0;
    static uint32_t q_peak = 0;
    const uint32_t queued = st ? st->queued : 0;
    if (queued != 0) {
        if (q_start == 0)
            q_start = t;
        if (queued > q_peak)
            q_peak = queued;
    } else if (q_start != 0) {
        Line("%8.2f pipes  cola vaciada: pico %u, %.0f ms | %s", t, q_peak, (t - q_start) * 1000.0, g_rel);
        q_start = 0;
        q_peak = 0;
    }
    // Pipeline compiles finished (queue -> ready), flushed every 0.5 s while any land.
    static unsigned pn = 0, uber_draws = 0;
    static double ptotal = 0, pmax = 0, pstart = 0;
    uber_draws += sh_uber_draws_take();
    {
        unsigned n = 0;
        double total = 0, mx = 0;
        sh_pipeline_perf_take(&n, &total, &mx);
        if (n != 0) {
            if (pn == 0)
                pstart = t;
            pn += n;
            ptotal += total;
            if (mx > pmax)
                pmax = mx;
        }
        if (pn != 0 && t - pstart >= 0.5) {
            Line("%8.2f pipes  %u listos en %.0f ms | media %.1f ms, peor %.1f ms | cola %u | uber %u draws | %s", t,
                 pn, (t - pstart) * 1000.0, ptotal / pn, pmax, st ? st->queued : 0, uber_draws, g_rel);
            pn = 0;
            uber_draws = 0;
            ptotal = pmax = 0;
        }
    }
    if (g_drops) {
        unsigned in = 0, slot = 0, blk = 0;
        double ims = 0, imax = 0;
        dol_aurora_interp_perf_take(&in, &ims, &imax, &slot, &blk);
        DropEv e;
        e.t = t;
        e.k = 'R';
        e.v[0] = float(rms[0]);
        e.v[1] = float(rms[1]);
        e.v[2] = float(menu);
        e.v[3] = float(tms[0] + tms[1] + tms[2]);
        e.v[4] = float(ims);
        e.v[5] = float(imax);
        e.u[0] = pipes;
        e.u[1] = ntex;
        e.u[2] = st ? st->draws : 0;
        e.u[3] = std::min(in, 0xFFFu) << 20 | std::min(slot, 0x3FFu) << 10 | std::min(blk, 0x3FFu);
        DropPush(e);
        DropAnalyze();
    }
    if (last != 0) {
        const double ms = (t - last) * 1000.0;
        if (ms > kSpikeMs)
            Line("%8.2f render %6.1f ms | pipes=%u (%u) tex=%uKB draws=%u | texnuevas=%u decode %.1f repl %.1f subida %.1f | parse %.1f present %.1f menu %.1f ms | %s",
                 t, ms, pipes, st ? st->queued : 0, st ? st->tex / 1024u : 0, st ? st->draws : 0, ntex, tms[0], tms[1],
                 tms[2], rms[0], rms[1], menu, g_rel);
        Track(sec, "render", t, ms, pipes);
        static const bool avg_log = std::getenv("SH_PERF_AVG") != nullptr;
        if (avg_log) {
            static double a_start = 0, a_parse = 0, a_present = 0, a_menu = 0, a_max = 0;
            static unsigned a_n = 0, a_draws = 0, a_long = 0, a_short = 0;
            // Frame staging buffers (GPU-mapped, fixed size): peak use this second, % of capacity
            // (verts 24 MB, uniforms 12 MB, indices 8 MB, storage 8 MB). Near 100 = draws dropped.
            static double b_v = 0, b_u = 0, b_i = 0, b_s = 0;
            if (st) {
                b_v = std::max(b_v, st->vert * 100.0 / 25165824.0);
                b_u = std::max(b_u, st->uni * 100.0 / 12582912.0);
                b_i = std::max(b_i, st->idx * 100.0 / 8388608.0);
                b_s = std::max(b_s, st->stor * 100.0 / 8388608.0);
            }
            {  // pacing at 60 on a 180 Hz display: presents not 3 refreshes apart (judder)
                static long long s_slot = -1;
                const long long slot = static_cast<long long>(t * 180.0);
                a_long += (s_slot >= 0 && slot - s_slot != 3) ? 1u : 0u;
                s_slot = slot;
            }
            a_short += (ms < 14.0 || ms > 19.4) ? 1u : 0u;  // interval off 16.7 by >2.7 ms
            a_parse += rms[0];
            a_present += rms[1];
            a_menu += menu;
            a_max = rms[0] + rms[1] > a_max ? rms[0] + rms[1] : a_max;
            a_draws += st ? st->draws : 0;
            ++a_n;
            if (a_start == 0)
                a_start = t;
            if (t - a_start >= 1.0) {
                Line("%8.2f media  render %u presents (judder180 %u, off %u), parse %.2f present %.2f menu %.2f ms (peor %.2f), draws %u | buf v%.0f%% u%.0f%% i%.0f%% s%.0f%% | %s",
                     t, a_n, a_long, a_short, a_parse / a_n, a_present / a_n, a_menu / a_n, a_max, a_draws / a_n, b_v,
                     b_u, b_i, b_s, g_rel);
                b_v = b_u = b_i = b_s = 0;
                a_start = t;
                a_parse = a_present = a_menu = a_max = 0;
                a_n = a_draws = a_long = a_short = 0;
            }
        }
    }
    last = t;
}
}  // namespace sh
