#pragma once
#include "profile.hpp"
#include <memory>
#include <stdexcept>
#include <string>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

inline void avcheck(int status, const char* op) {
    if (status >= 0) return;
    char msg[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(status, msg, sizeof msg);
    throw std::runtime_error(std::string(op) + ": " + msg);
}

struct Free {
    void operator()(AVBufferPool* p) const { av_buffer_pool_uninit(&p); }
    void operator()(AVFrame* p) const { av_frame_free(&p); }
    void operator()(AVPacket* p) const { av_packet_free(&p); }
    void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
    void operator()(SwsContext* p) const { sws_freeContext(p); }
    void operator()(AVFormatContext* p) const {
        if (p->pb) avio_closep(&p->pb);
        avformat_free_context(p);
    }
};
template<class T> using Owned = std::unique_ptr<T, Free>;
using Frame = Owned<AVFrame>;

class Encoder {
    // AVBufferPool also covers surfaces held by an asynchronous codec.
    // Only the processing stage requests new buffers. This is a hard ceiling,
    // including the codec's in-flight references, not a preallocation.
    static AVBufferRef* allocate(void* opaque, size_t bytes) {
        auto& profile = *static_cast<Profile*>(opaque);
        if (profile.nv12_allocations >= 64) return nullptr;
        auto* ref = av_buffer_alloc(bytes);
        if (ref) ++profile.nv12_allocations;
        return ref;
    }
    Owned<AVBufferPool> buffers;
    Owned<AVFormatContext> mux;
    Owned<AVCodecContext> codec;
    Owned<AVPacket> packet{av_packet_alloc()};
    Owned<SwsContext> scale;
    AVStream* stream{};
    Profile& profile;
    const int source_h, width, height;
public:
    Encoder(const char* path, int w, int h, int fps, Profile& metrics, int out_w, int out_h) : profile(metrics), source_h(h), width(out_w), height(out_h) {
        int bytes = av_image_get_buffer_size(AV_PIX_FMT_NV12, width, height, 32);
        avcheck(bytes, "NV12 size");
        buffers.reset(av_buffer_pool_init2(size_t(bytes)+AV_INPUT_BUFFER_PADDING_SIZE,
                                           &profile,allocate,nullptr));
        if (!buffers) throw std::bad_alloc();
        if (!packet) throw std::bad_alloc();
        AVFormatContext* raw{};
        avcheck(avformat_alloc_output_context2(&raw, nullptr, "mp4", path), "mp4");
        mux.reset(raw);
        std::string failures;
        for (auto name : {"h264_nvenc", "h264_amf", "h264_qsv", "libx264"}) {
            auto impl = avcodec_find_encoder_by_name(name);
            if (!impl) continue;
            Owned<AVCodecContext> c{avcodec_alloc_context3(impl)};
            if (!c) throw std::bad_alloc();
            c->width = out_w;
            c->height = out_h;
            c->time_base = {1, fps};
            c->framerate = {fps, 1};
            c->gop_size = 2*fps;
            c->max_b_frames = 0;
            c->pix_fmt = AV_PIX_FMT_NV12;
            c->bit_rate = int64_t(out_w)*out_h*fps/8;
            c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            if (std::string(name) == "libx264") {
                av_opt_set(c->priv_data, "preset", "veryfast", 0);
                av_opt_set(c->priv_data, "tune", "zerolatency", 0);
            }
            int result = avcodec_open2(c.get(), impl, nullptr);
            if (result >= 0) {
                codec = std::move(c);
                break;
            }
            failures += std::string(name) + "=" + std::to_string(result) + " ";
        }
        if (!codec) throw std::runtime_error("No usable H.264 encoder " + failures);
        scale.reset(sws_getContext(w,h,AV_PIX_FMT_BGRA,out_w,out_h,codec->pix_fmt,
                                   SWS_FAST_BILINEAR,nullptr,nullptr,nullptr));
        stream = avformat_new_stream(mux.get(), nullptr);
        if (!stream || !scale) throw std::runtime_error("Stream or swscale initialization");
        stream->time_base = codec->time_base;
        stream->avg_frame_rate = codec->framerate;
        avcheck(avcodec_parameters_from_context(stream->codecpar, codec.get()), "parameters");
        avcheck(avio_open(&mux->pb, path, AVIO_FLAG_WRITE), "open output");
        avcheck(avformat_write_header(mux.get(), nullptr), "header");
    }
    const char* name() const { return codec->codec->name; }

    void convert_into(Frame& f, const uint8_t* pixels, int stride) {
        if (!f) f.reset(av_frame_alloc());
        if (!f) throw std::bad_alloc();
        f->width = width;
        f->height = height;
        f->format = AV_PIX_FMT_NV12;
        // The asynchronous codec can retain a buffer after send_frame.
        // Recycle only when its final FFmpeg reference has been released.
        if (!av_frame_is_writable(f.get())) {
            av_buffer_unref(&f->buf[0]);
            f->buf[0] = av_buffer_pool_get(buffers.get());
            if (!f->buf[0]) throw std::runtime_error("NV12 pool exhausted or allocation failed");
            avcheck(av_image_fill_arrays(f->data, f->linesize, f->buf[0]->data,
                                         AV_PIX_FMT_NV12, width, height, 32), "NV12 layout");
        }
        const uint8_t* src[4]{pixels};
        int lines[4]{stride};
        Metric::Timer timing{profile.convert};
        if (sws_scale(scale.get(), src, lines, 0, source_h, f->data, f->linesize) != f->height)
            throw std::runtime_error("BGRA conversion failed");
    }
    Frame convert(const uint8_t* pixels, int stride) {
        Frame f;
        convert_into(f,pixels,stride);
        return f;
    }

    void send(AVFrame* f, int64_t& encoded) {
        {
            Metric::Timer timing{profile.submit};
            avcheck(avcodec_send_frame(codec.get(), f), "encode");
        }
        for (;;) {
            int status;
            {
                Metric::Timer timing{profile.receive};
                status = avcodec_receive_packet(codec.get(), packet.get());
            }
            if (status == AVERROR_EOF || (f && status == AVERROR(EAGAIN))) break;
            avcheck(status, "receive");
            packet->stream_index = stream->index;
            if (!packet->duration) packet->duration = 1;
            av_packet_rescale_ts(packet.get(), codec->time_base, stream->time_base);
            Metric::Timer timing{profile.mux};
            avcheck(av_interleaved_write_frame(mux.get(), packet.get()), "write");
            ++encoded;
        }
    }

    void finish(int64_t& encoded) {
        send(nullptr, encoded);
        Metric::Timer timing{profile.finalize};
        avcheck(av_write_trailer(mux.get()), "trailer");
        avcheck(avio_closep(&mux->pb), "close");
    }
};
