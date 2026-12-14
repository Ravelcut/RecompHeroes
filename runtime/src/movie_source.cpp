// Native movie source on FFmpeg (libavformat/libavcodec/libavutil), loaded at run time so the game still starts
// (with Sofdec) when the libraries are missing. Headers: third_party/ffmpeg/include (FFmpeg 7.1, LGPL).
#include "movie_source.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace sh::movie {
namespace {

struct Api {
    int (*avformat_open_input)(AVFormatContext**, const char*, const AVInputFormat*, AVDictionary**);
    int (*avformat_find_stream_info)(AVFormatContext*, AVDictionary**);
    int (*av_read_frame)(AVFormatContext*, AVPacket*);
    void (*avformat_close_input)(AVFormatContext**);
    const AVCodec* (*avcodec_find_decoder)(enum AVCodecID);
    AVCodecContext* (*avcodec_alloc_context3)(const AVCodec*);
    int (*avcodec_parameters_to_context)(AVCodecContext*, const AVCodecParameters*);
    int (*avcodec_open2)(AVCodecContext*, const AVCodec*, AVDictionary**);
    int (*avcodec_send_packet)(AVCodecContext*, const AVPacket*);
    int (*avcodec_receive_frame)(AVCodecContext*, AVFrame*);
    void (*avcodec_free_context)(AVCodecContext**);
    AVPacket* (*av_packet_alloc)();
    void (*av_packet_free)(AVPacket**);
    void (*av_packet_unref)(AVPacket*);
    void (*av_packet_move_ref)(AVPacket*, AVPacket*);
    AVFrame* (*av_frame_alloc)();
    void (*av_frame_free)(AVFrame**);
    void (*av_log_set_level)(int);
};
Api g_api;
bool g_ok = false;

#ifdef _WIN32
using Lib = HMODULE;
Lib OpenLib(const char* name) { return LoadLibraryA(name); }
void* Sym(Lib l, const char* s) { return reinterpret_cast<void*>(GetProcAddress(l, s)); }
const char* const kFormat = "avformat-61.dll";
const char* const kCodec = "avcodec-61.dll";
const char* const kUtil = "avutil-59.dll";
#else
using Lib = void*;
Lib OpenLib(const char* name) { return dlopen(name, RTLD_NOW | RTLD_LOCAL); }
void* Sym(Lib l, const char* s) { return dlsym(l, s); }
const char* const kFormat = "libavformat.so.61";
const char* const kCodec = "libavcodec.so.61";
const char* const kUtil = "libavutil.so.59";
#endif

bool Load() {
    Lib util = OpenLib(kUtil);
    Lib codec = util ? OpenLib(kCodec) : nullptr;
    Lib format = codec ? OpenLib(kFormat) : nullptr;
    if (!format)
        return false;
    bool all = true;
    auto get = [&](Lib l, auto& fp, const char* name) {
        fp = reinterpret_cast<std::remove_reference_t<decltype(fp)>>(Sym(l, name));
        all = all && fp != nullptr;
    };
    get(format, g_api.avformat_open_input, "avformat_open_input");
    get(format, g_api.avformat_find_stream_info, "avformat_find_stream_info");
    get(format, g_api.av_read_frame, "av_read_frame");
    get(format, g_api.avformat_close_input, "avformat_close_input");
    get(codec, g_api.avcodec_find_decoder, "avcodec_find_decoder");
    get(codec, g_api.avcodec_alloc_context3, "avcodec_alloc_context3");
    get(codec, g_api.avcodec_parameters_to_context, "avcodec_parameters_to_context");
    get(codec, g_api.avcodec_open2, "avcodec_open2");
    get(codec, g_api.avcodec_send_packet, "avcodec_send_packet");
    get(codec, g_api.avcodec_receive_frame, "avcodec_receive_frame");
    get(codec, g_api.avcodec_free_context, "avcodec_free_context");
    get(codec, g_api.av_packet_alloc, "av_packet_alloc");
    get(codec, g_api.av_packet_free, "av_packet_free");
    get(codec, g_api.av_packet_unref, "av_packet_unref");
    get(codec, g_api.av_packet_move_ref, "av_packet_move_ref");
    get(util, g_api.av_frame_alloc, "av_frame_alloc");
    get(util, g_api.av_frame_free, "av_frame_free");
    get(util, g_api.av_log_set_level, "av_log_set_level");
    if (all)
        g_api.av_log_set_level(AV_LOG_ERROR);
    return all;
}

// libavformat's MPEG parser assembles a picture across PES boundaries. Carry its
// user-data marker through B-frame reordering, independently of audio read-ahead.
char s_sudpsN, s_sudpsC;
void* SofdecTag(const AVPacket& pkt) {
    constexpr char prefix[] = "\0\0\1\xb2<SUDPS_><000005>01A";
    constexpr size_t len = sizeof(prefix) - 1;
    if (pkt.size < int(len + 2))
        return nullptr;
    const std::string_view bytes(reinterpret_cast<const char*>(pkt.data), pkt.size);
    const auto pos = bytes.find(prefix, 0, len);
    if (pos == bytes.npos || bytes.size() - pos < len + 2 || bytes[pos + len + 1] != 'P')
        return nullptr;
    const char mode = bytes[pos + len];
    return mode == 'C' ? &s_sudpsC : mode == 'N' ? &s_sudpsN : nullptr;
}

AVCodecContext* OpenDecoder(AVStream* st) {
    const AVCodec* c = g_api.avcodec_find_decoder(st->codecpar->codec_id);
    if (!c)
        return nullptr;
    AVCodecContext* ctx = g_api.avcodec_alloc_context3(c);
    if (!ctx)
        return nullptr;
    if (g_api.avcodec_parameters_to_context(ctx, st->codecpar) < 0) {
        g_api.avcodec_free_context(&ctx);
        return nullptr;
    }
    if (ctx->codec_id == AV_CODEC_ID_MPEG1VIDEO || ctx->codec_id == AV_CODEC_ID_MPEG2VIDEO)
        ctx->flags |= AV_CODEC_FLAG_COPY_OPAQUE;
    if (g_api.avcodec_open2(ctx, c, nullptr) < 0) {
        g_api.avcodec_free_context(&ctx);
        return nullptr;
    }
    return ctx;
}

std::int16_t S16(float v) {
    const float s = v * 32768.0f;
    return static_cast<std::int16_t>(s < -32768.0f ? -32768 : s > 32767.0f ? 32767 : static_cast<int>(s));
}

}  // namespace

bool Available() {
    static std::once_flag once;
    std::call_once(once, [] { g_ok = Load(); });
    return g_ok;
}

struct Source::Impl {
    AVFormatContext* fmt = nullptr;
    AVCodecContext* vdec = nullptr;
    AVCodecContext* adec = nullptr;
    int vstream = -1, astream = -1;
    AVPacket* pkt = nullptr;
    std::deque<AVPacket*> vq;  // video packets read ahead (audio filling) not yet sent
    bool vflushed = false;
    AVFrame* vframe = nullptr;
    AVFrame* aframe = nullptr;
    double vtb = 0.0;
    std::int64_t vstart = 0;
    std::int64_t frame_index = 0;
    double last_time = 0.0;
    bool constant_rate = false;
};

Source::Source() : impl_(std::make_unique<Impl>()) {}
Source::~Source() { Close(); }

void Source::Close() {
    Impl& m = *impl_;
    if (g_ok) {
        if (m.vframe)
            g_api.av_frame_free(&m.vframe);
        if (m.aframe)
            g_api.av_frame_free(&m.aframe);
        if (m.pkt)
            g_api.av_packet_free(&m.pkt);
        for (AVPacket* q : m.vq)
            g_api.av_packet_free(&q);
        m.vq.clear();
        m.vflushed = false;
        if (m.vdec)
            g_api.avcodec_free_context(&m.vdec);
        if (m.adec)
            g_api.avcodec_free_context(&m.adec);
        if (m.fmt)
            g_api.avformat_close_input(&m.fmt);
    }
    m = Impl{};
    width_ = height_ = audio_rate_ = audio_channels_ = 0;
    fps_ = duration_ = 0.0;
    ended_ = video_done_ = false;
    pcm_.clear();
    pcm_pos_ = 0;
}

bool Source::Open(const std::filesystem::path& path, int audio_track) {
    Close();
    if (!Available())
        return false;
    Impl& m = *impl_;
    const std::u8string u8 = path.u8string();
    const std::string name(u8.begin(), u8.end());
    if (const int e = g_api.avformat_open_input(&m.fmt, name.c_str(), nullptr, nullptr); e < 0) {
        error_ = e;
        return false;
    }
    if (g_api.avformat_find_stream_info(m.fmt, nullptr) < 0) {
        Close();
        return false;
    }
    int audio_seen = 0;
    for (unsigned i = 0; i < m.fmt->nb_streams; i++) {
        const AVCodecParameters* p = m.fmt->streams[i]->codecpar;
        if (p->codec_type == AVMEDIA_TYPE_VIDEO && m.vstream < 0)
            m.vstream = static_cast<int>(i);
        else if (p->codec_type == AVMEDIA_TYPE_AUDIO && audio_seen++ == audio_track)
            m.astream = static_cast<int>(i);
    }
    if (m.vstream < 0 || !(m.vdec = OpenDecoder(m.fmt->streams[m.vstream]))) {
        error_ = m.vstream < 0 ? -2 : -3;
        Close();
        return false;
    }
    if (m.astream >= 0 && !(m.adec = OpenDecoder(m.fmt->streams[m.astream])))
        m.astream = -1;
    const AVStream* vs = m.fmt->streams[m.vstream];
    m.vtb = av_q2d(vs->time_base);
    m.vstart = vs->start_time != AV_NOPTS_VALUE ? vs->start_time : 0;
    m.constant_rate = std::strcmp(m.fmt->iformat->name, "mpeg") == 0;  // MPEG-PS (.sfd)
    width_ = m.vdec->width;
    height_ = m.vdec->height;
    // Sofdec streams report the field rate (59.94) as r_frame_rate; the decoder's rate is the picture rate.
    const AVRational r = m.vdec->framerate.num ? m.vdec->framerate : vs->avg_frame_rate;
    fps_ = r.num && r.den ? av_q2d(r) : 30.0;
    duration_ = m.fmt->duration > 0 ? double(m.fmt->duration) / AV_TIME_BASE : 0.0;
    if (m.adec) {
        audio_rate_ = m.adec->sample_rate;
        audio_channels_ = m.adec->ch_layout.nb_channels;
    }
    m.pkt = g_api.av_packet_alloc();
    m.vframe = g_api.av_frame_alloc();
    m.aframe = g_api.av_frame_alloc();
    return m.pkt && m.vframe && m.aframe;
}

// One packet into its decoder. At the end of the file both decoders get flushed (once).
bool Source::ReadPacket() {
    Impl& m = *impl_;
    if (ended_)
        return false;
    for (;;) {
        if (g_api.av_read_frame(m.fmt, m.pkt) < 0) {
            ended_ = true;  // the video decoder is flushed by NextVideo once its queue is sent
            if (m.adec) {
                g_api.avcodec_send_packet(m.adec, nullptr);
                DrainAudio();
            }
            return false;
        }
        const int s = m.pkt->stream_index;
        if (s == m.vstream) {
            // Queued: sent when the decoder takes it (a second packet before a receive gets EAGAIN).
            AVPacket* q = g_api.av_packet_alloc();
            if (q != nullptr) {
                g_api.av_packet_move_ref(q, m.pkt);
                if (m.vdec->flags & AV_CODEC_FLAG_COPY_OPAQUE)
                    q->opaque = SofdecTag(*q);
                m.vq.push_back(q);
            }
            g_api.av_packet_unref(m.pkt);
            return true;
        }
        if (s == m.astream) {
            g_api.avcodec_send_packet(m.adec, m.pkt);
            g_api.av_packet_unref(m.pkt);
            DrainAudio();
            return true;
        }
        g_api.av_packet_unref(m.pkt);
    }
}

void Source::DrainAudio() {
    Impl& m = *impl_;
    if (pcm_pos_ > 0 && pcm_pos_ * 2 > pcm_.size()) {
        pcm_.erase(pcm_.begin(), pcm_.begin() + static_cast<std::ptrdiff_t>(pcm_pos_));
        pcm_pos_ = 0;
    }
    while (g_api.avcodec_receive_frame(m.adec, m.aframe) >= 0) {
        const AVFrame* f = m.aframe;
        const int fch = f->ch_layout.nb_channels;
        const int ch = std::min(fch, audio_channels_);
        const std::size_t base = pcm_.size();
        pcm_.resize(base + static_cast<std::size_t>(f->nb_samples) * audio_channels_, 0);
        std::int16_t* o = pcm_.data() + base;
        for (int i = 0; i < f->nb_samples; i++)
            for (int c = 0; c < ch; c++) {
                std::int16_t v = 0;
                switch (f->format) {
                case AV_SAMPLE_FMT_S16P: v = reinterpret_cast<const std::int16_t*>(f->extended_data[c])[i]; break;
                case AV_SAMPLE_FMT_S16: v = reinterpret_cast<const std::int16_t*>(f->extended_data[0])[i * fch + c]; break;
                case AV_SAMPLE_FMT_FLTP: v = S16(reinterpret_cast<const float*>(f->extended_data[c])[i]); break;
                case AV_SAMPLE_FMT_FLT: v = S16(reinterpret_cast<const float*>(f->extended_data[0])[i * fch + c]); break;
                default: break;
                }
                o[static_cast<std::size_t>(i) * audio_channels_ + c] = v;
            }
    }
}

bool Source::NextVideo(VideoFrame& out) {
    Impl& m = *impl_;
    if (video_done_)
        return false;
    for (;;) {
        const int r = g_api.avcodec_receive_frame(m.vdec, m.vframe);
        if (r >= 0)
            break;
        if (r == AVERROR(EAGAIN)) {
            if (!m.vq.empty()) {
                AVPacket* q = m.vq.front();
                if (g_api.avcodec_send_packet(m.vdec, q) == AVERROR(EAGAIN))
                    continue;  // not taken (cannot happen after EAGAIN on receive)
                m.vq.pop_front();
                g_api.av_packet_free(&q);
                continue;
            }
            if (!ended_) {
                ReadPacket();
                continue;
            }
            if (!m.vflushed) {
                g_api.avcodec_send_packet(m.vdec, nullptr);
                m.vflushed = true;
                continue;
            }
        }
        video_done_ = true;  // AVERROR_EOF after the flush, or a broken stream
        return false;
    }
    const AVFrame* f = m.vframe;
    const std::int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
    // Sofdec timestamps repeat and jump (E0100, the intro): presentation index / rate, as the game counts frames.
    // Other files: their own timestamps, kept moving forward.
    const double step = fps_ > 0.0 ? 1.0 / fps_ : 0.0;
    double t = ts != AV_NOPTS_VALUE ? double(ts - m.vstart) * m.vtb : m.last_time + step;
    if (m.constant_rate)
        t = double(m.frame_index) * step;
    else if (m.frame_index > 0 && t <= m.last_time)
        t = m.last_time + step;
    m.last_time = t;
    m.frame_index++;
    out.time = t;
    out.width = f->width;
    out.height = f->height;
    out.y = f->data[0];
    out.cb = f->data[1];
    out.cr = f->data[2];
    out.y_stride = f->linesize[0];
    out.c_stride = f->linesize[1];
    out.sofdec = f->opaque == &s_sudpsC ? SofdecColor::Companded :
                 f->opaque == &s_sudpsN ? SofdecColor::Standard : SofdecColor::Untagged;
    // MPEG-1/2 cannot say it (FFmpeg reports limited for every one): unknown.
    const AVCodecID id = m.vdec->codec_id;
    out.range = id == AV_CODEC_ID_MPEG1VIDEO || id == AV_CODEC_ID_MPEG2VIDEO ? -1
              : f->color_range == AVCOL_RANGE_JPEG ? 1 : f->color_range == AVCOL_RANGE_MPEG ? 0 : -1;
    return true;
}

void Source::FillAudio(std::size_t frames) {
    while (!ended_ && AudioQueued() < frames)
        ReadPacket();
}

std::size_t Source::TakeAudio(std::int16_t* out, std::size_t frames) {
    const std::size_t n = std::min(frames, AudioQueued());
    std::copy_n(pcm_.data() + pcm_pos_, n * audio_channels_, out);
    pcm_pos_ += n * audio_channels_;
    return n;
}

}  // namespace sh::movie
