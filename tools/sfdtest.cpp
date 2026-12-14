// sfdtest: decodes .sfd files with the native movie source (runtime/src/movie_source.cpp) and reports
// size, frame rate, frames, video and audio length and decode time per frame. Optional: --ppm <frame> <dir>
// writes that frame of each file as PPM, --wav <dir> writes the audio.
//   sfdtest [--ppm N dir] [--wav dir] file.sfd ...
#include "../runtime/src/movie_source.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

void WritePpm(const std::filesystem::path& p, const sh::movie::VideoFrame& f) {
    std::FILE* o = std::fopen(p.string().c_str(), "wb");
    if (!o)
        return;
    std::fprintf(o, "P6\n%d %d\n255\n", f.width, f.height);
    std::vector<unsigned char> row(static_cast<size_t>(f.width) * 3);
    for (int y = 0; y < f.height; y++) {
        for (int x = 0; x < f.width; x++) {
            const int Y = f.y[y * f.y_stride + x] - 16;
            const int U = f.cb[(y / 2) * f.c_stride + x / 2] - 128;
            const int V = f.cr[(y / 2) * f.c_stride + x / 2] - 128;
            auto c = [](int v) { return static_cast<unsigned char>(std::clamp(v >> 8, 0, 255)); };
            row[x * 3 + 0] = c(298 * Y + 409 * V + 128);
            row[x * 3 + 1] = c(298 * Y - 100 * U - 208 * V + 128);
            row[x * 3 + 2] = c(298 * Y + 516 * U + 128);
        }
        std::fwrite(row.data(), 1, row.size(), o);
    }
    std::fclose(o);
}

void WriteWav(const std::filesystem::path& p, const std::vector<int16_t>& pcm, int rate, int ch) {
    std::FILE* o = std::fopen(p.string().c_str(), "wb");
    if (!o)
        return;
    auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, o); };
    auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, o); };
    const uint32_t bytes = static_cast<uint32_t>(pcm.size() * 2);
    std::fwrite("RIFF", 1, 4, o); u32(36 + bytes); std::fwrite("WAVEfmt ", 1, 8, o);
    u32(16); u16(1); u16(static_cast<uint16_t>(ch)); u32(rate); u32(rate * ch * 2); u16(static_cast<uint16_t>(ch * 2)); u16(16);
    std::fwrite("data", 1, 4, o); u32(bytes);
    std::fwrite(pcm.data(), 2, pcm.size(), o);
    std::fclose(o);
}

}  // namespace

int main(int argc, char** argv) {
    if (!sh::movie::Available()) {
        std::printf("FFmpeg no disponible\n");
        return 2;
    }
    int ppm_frame = -1;
    std::filesystem::path ppm_dir, wav_dir;
    int fails = 0;
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--ppm") && i + 2 < argc) {
            ppm_frame = std::atoi(argv[++i]);
            ppm_dir = argv[++i];
            continue;
        }
        if (!std::strcmp(argv[i], "--wav") && i + 1 < argc) {
            wav_dir = argv[++i];
            continue;
        }
        const std::filesystem::path file = argv[i];
        sh::movie::Source src;
        const auto t0 = std::chrono::steady_clock::now();
        if (!src.Open(file)) {
            std::printf("%s: no se abre (%d)\n", file.filename().string().c_str(), src.Error());
            fails++;
            continue;
        }
        int frames = 0;
        double last = 0.0, worst_ms = 0.0, dec_ms = 0.0, prev_time = -1.0;
        int non_monotonic = 0;
        int ymin = 255, ymax = 0;
        double worst_frac = 0.0;
        long long below16 = 0, above235 = 0, ysamples = 0;
        std::vector<int16_t> pcm, chunk(4096 * 8);
        sh::movie::VideoFrame f;
        for (;;) {
            const auto a = std::chrono::steady_clock::now();
            const bool ok = src.NextVideo(f);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
            if (!ok)
                break;
            dec_ms += ms;
            worst_ms = std::max(worst_ms, ms);
            if (f.time <= prev_time)
                non_monotonic++;
            prev_time = f.time;
            {  // worst frame for the player's range test (sampled 1/4 x 1/4)
                long long o = 0, n = 0;
                for (int y = 0; y < f.height; y += 4)
                    for (int x = 0; x < f.width; x += 4) {
                        const int v = f.y[size_t(y) * f.y_stride + x];
                        o += v < 8, n++;
                    }
                worst_frac = std::max(worst_frac, n ? 100.0 * o / n : 0.0);
            }
            for (int y = 0; y < f.height; y += 2)  // luma range: limited (16-235) or full (0-255)
                for (int x = 0; x < f.width; x += 2) {
                    const int v = f.y[size_t(y) * f.y_stride + x];
                    ymin = std::min(ymin, v), ymax = std::max(ymax, v);
                    below16 += v < 16, above235 += v > 235, ysamples++;
                }
            if (frames == ppm_frame && !ppm_dir.empty())
                WritePpm(ppm_dir / (file.stem().string() + ".ppm"), f);
            frames++;
            last = f.time;
            while (size_t n = src.TakeAudio(chunk.data(), 4096))
                pcm.insert(pcm.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n * src.AudioChannels()));
        }
        src.FillAudio(SIZE_MAX);
        while (size_t n = src.TakeAudio(chunk.data(), 4096))
            pcm.insert(pcm.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(n * src.AudioChannels()));
        const double total = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const int ch = src.AudioChannels() ? src.AudioChannels() : 1;
        const double audio_s = src.AudioRate() ? double(pcm.size() / ch) / src.AudioRate() : 0.0;
        std::printf("  luma %d-%d, peor fotograma %.2f%% fuera, <16 %.2f%%, >235 %.2f%%\n", ymin, ymax, worst_frac, 100.0 * below16 / std::max(1LL, ysamples), 100.0 * above235 / std::max(1LL, ysamples));
        std::printf("%-14s %dx%d %.3f fps  %5d fotogramas  video %.2f s  audio %d Hz %dch %.2f s (contenedor %.2f s)"
                    "  decod %.2f ms/fot (peor %.1f)  total %.0f ms  fuera de orden %d\n",
                    file.filename().string().c_str(), src.Width(), src.Height(), src.FrameRate(), frames,
                    frames ? last + 1.0 / src.FrameRate() : 0.0, src.AudioRate(), src.AudioChannels(), audio_s,
                    src.Duration(),
                    frames ? dec_ms / frames : 0.0, worst_ms, total, non_monotonic);
        if (!wav_dir.empty() && !pcm.empty())
            WriteWav(wav_dir / (file.stem().string() + ".wav"), pcm, src.AudioRate(), ch);
        if (frames == 0)
            fails++;
    }
    return fails ? 1 : 0;
}
