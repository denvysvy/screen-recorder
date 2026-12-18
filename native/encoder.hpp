#pragma once
#include <memory>
#include <stdexcept>
#include <string>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

inline void avcheck(int status, const char* op) {
    if (status >= 0) return;
    char msg[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(status, msg, sizeof msg);
    throw std::runtime_error(std::string(op) + ": " + msg);
}

struct Free {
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
    Owned<AVFormatContext> mux;
    Owned<AVCodecContext> codec;
    Owned<AVPacket> packet{av_packet_alloc()};
    Owned<SwsContext> scale;
    AVStream* stream{};
public:
    Encoder(const char* path, int w, int h, int fps) {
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
            c->width = w;
            c->height = h;
            c->time_base = {1, fps};
            c->framerate = {fps, 1};
            c->gop_size = 2*fps;
            c->max_b_frames = 0;
            c->pix_fmt = AV_PIX_FMT_NV12;
            c->bit_rate = int64_t(w)*h*fps/8;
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
        scale.reset(sws_getContext(w,h,AV_PIX_FMT_BGRA,w,h,codec->pix_fmt,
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

    Frame convert(const uint8_t* pixels, int stride) {
        Frame f{av_frame_alloc()};
        if (!f) throw std::bad_alloc();
        f->width = codec->width;
        f->height = codec->height;
        f->format = codec->pix_fmt;
        avcheck(av_frame_get_buffer(f.get(), 32), "NV12 buffer");
        const uint8_t* src[4]{pixels};
        int lines[4]{stride};
        if (sws_scale(scale.get(), src, lines, 0, f->height, f->data, f->linesize) != f->height)
            throw std::runtime_error("BGRA conversion failed");
        return f;
    }

    void send(AVFrame* f, int64_t& encoded) {
        avcheck(avcodec_send_frame(codec.get(), f), "encode");
        for (;;) {
            int status = avcodec_receive_packet(codec.get(), packet.get());
            if (status == AVERROR_EOF || (f && status == AVERROR(EAGAIN))) break;
            avcheck(status, "receive");
            packet->stream_index = stream->index;
            if (!packet->duration) packet->duration = 1;
            av_packet_rescale_ts(packet.get(), codec->time_base, stream->time_base);
            avcheck(av_interleaved_write_frame(mux.get(), packet.get()), "write");
            ++encoded;
        }
    }

    void finish(int64_t& encoded) {
        send(nullptr, encoded);
        avcheck(av_write_trailer(mux.get()), "trailer");
        avcheck(avio_closep(&mux->pb), "close");
    }
};
