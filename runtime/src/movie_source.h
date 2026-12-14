#pragma once
// Native movie source (docs/re/movie_native.md): reads a movie file (Sofdec .sfd = MPEG-PS with MPEG-1 video and
// ADX audio; later any container FFmpeg knows) without the game's Sofdec, any size or bitrate. FFmpeg (LGPL, own
// minimal build) is loaded at run time; without it Available() is false and the game keeps Sofdec.
// Pull interface; the player runs it on its own thread.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace sh::movie {

// FFmpeg libraries found and loaded (once; thread-safe).
bool Available();

enum class SofdecColor { Untagged, Standard, Companded };  // SUDPS: absent, N, C

// One decoded picture, 4:2:0. Planes stay valid until the next NextVideo() or Close().
struct VideoFrame {
    double time = 0.0;  // seconds from the start of the clip
    int width = 0, height = 0;
    const std::uint8_t* y = nullptr;
    const std::uint8_t* cb = nullptr;
    const std::uint8_t* cr = nullptr;
    int y_stride = 0, c_stride = 0;
    int range = -1;  // as the file says: 0 limited (16-235), 1 full (0-255), -1 not said (MPEG-1, SFD)
    SofdecColor sofdec = SofdecColor::Untagged;
};

class Source {
public:
    Source();
    ~Source();
    Source(const Source&) = delete;
    Source& operator=(const Source&) = delete;

    // audio_track: index among the file's audio streams, -1 for none.
    bool Open(const std::filesystem::path& path, int audio_track = 0);
    void Close();

    int Width() const { return width_; }
    int Height() const { return height_; }
    double FrameRate() const { return fps_; }
    double Duration() const { return duration_; }
    int AudioRate() const { return audio_rate_; }
    int AudioChannels() const { return audio_channels_; }

    // Next picture in presentation order; false at the end of the clip.
    bool NextVideo(VideoFrame& out);
    // Interleaved s16 PCM decoded so far (reading video also decodes the audio packets it meets). Returns frames.
    std::size_t TakeAudio(std::int16_t* out, std::size_t frames);
    std::size_t AudioQueued() const { return audio_channels_ ? (pcm_.size() - pcm_pos_) / audio_channels_ : 0; }
    // Reads ahead until at least `frames` of audio are queued or the file ends.
    void FillAudio(std::size_t frames);
    bool Ended() const { return ended_ && video_done_; }
    bool InputEnded() const { return ended_; }  // whole file read (audio: nothing more to come)
    int Error() const { return error_; }  // last Open() failure: FFmpeg AVERROR, -2 no video, -3 no decoder

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
    int width_ = 0, height_ = 0, audio_rate_ = 0, audio_channels_ = 0;
    double fps_ = 0.0, duration_ = 0.0;
    bool ended_ = false, video_done_ = false;
    int error_ = 0;
    std::vector<std::int16_t> pcm_;
    std::size_t pcm_pos_ = 0;

    bool ReadPacket();  // one packet into its decoder; false at end of file
    void DrainAudio();
};

}  // namespace sh::movie
