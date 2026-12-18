#pragma once
#include "profile.hpp"
#include "pixels.hpp"
#include <memory>
#include <stdexcept>
#include <string>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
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

inline AVPixelFormat packed_format(const AVPixelFormat* formats,int count) {
    if (formats) {
        for (auto wanted : {AV_PIX_FMT_BGRA,AV_PIX_FMT_BGR0})
            for (int i=0;i<count;++i)
                if (formats[i]==wanted) return wanted;
    }
    return AV_PIX_FMT_NONE;
}

inline AVPixelFormat nvenc_input(const AVCodec* codec) {
    const void* formats{};
    int count{};
    if (!codec || avcodec_get_supported_config(nullptr,codec,AV_CODEC_CONFIG_PIX_FORMAT,
                                               0,&formats,&count)<0)
        return AV_PIX_FMT_NONE;
    return packed_format(static_cast<const AVPixelFormat*>(formats),count);
}

class Encoder {
    // AVBufferPool also covers surfaces held by an asynchronous codec.
    // Only the processing stage requests new buffers. This is a hard ceiling,
    // including the codec's in-flight references, not a preallocation.
    static AVBufferRef* allocate(void* opaque, size_t bytes) {
        auto& profile = *static_cast<Profile*>(opaque);
        if (profile.frame_allocations >= 64) return nullptr;
        auto* ref = av_buffer_alloc(bytes);
        if (ref) ++profile.frame_allocations;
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
    AVPixelFormat format = AV_PIX_FMT_NV12;
public:
    Encoder(const char* path, int w, int h, int fps, Profile& metrics, int out_w, int out_h) : profile(metrics), source_h(h), width(out_w), height(out_h) {
        const bool direct = profile.mode==Conversion::bgra;
        const bool gpu = profile.mode==Conversion::gpu;
        if ((direct || gpu) && (out_w!=w || out_h!=h))
            throw std::runtime_error("Hardware conversion requires native crop size");
        if (direct) {
            format = nvenc_input(avcodec_find_encoder_by_name("h264_nvenc"));
            if (format==AV_PIX_FMT_NONE)
                throw std::runtime_error("NVENC does not advertise BGRA or BGR0");
        }
        profile.input_format = av_get_pix_fmt_name(format);
        int bytes = av_image_get_buffer_size(format, width, height, 32);
        avcheck(bytes, "encoder buffer size");
        buffers.reset(av_buffer_pool_init2(size_t(bytes)+AV_INPUT_BUFFER_PADDING_SIZE,
                                           &profile,allocate,nullptr));
        if (!buffers) throw std::bad_alloc();
        if (!packet) throw std::bad_alloc();
        AVFormatContext* raw{};
        avcheck(avformat_alloc_output_context2(&raw, nullptr, "mp4", path), "mp4");
        mux.reset(raw);
        std::string failures;
        for (auto name : {"h264_nvenc", "h264_amf", "h264_qsv", "libx264"}) {
            if ((direct || gpu) && std::string(name)!="h264_nvenc") break;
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
            c->pix_fmt = format;
            if (profile.mode!=Conversion::mapped) {
                c->color_range = AVCOL_RANGE_MPEG;
                // Match the default swscale RGB -> YUV coefficients on the
                // CPU path. The video processor uses a BT.709 matrix.
                c->colorspace = profile.mode==Conversion::cpu ? AVCOL_SPC_SMPTE170M : AVCOL_SPC_BT709;
                c->color_primaries = AVCOL_PRI_BT709;
                c->color_trc = AVCOL_TRC_BT709;
            }
            if (direct && av_opt_find(c->priv_data,"rgb_mode",nullptr,0,0))
                avcheck(av_opt_set(c->priv_data,"rgb_mode","yuv420",0),"NVENC rgb_mode");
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
        if (!direct && !gpu) {
            scale.reset(sws_getContext(w,h,AV_PIX_FMT_BGRA,out_w,out_h,format,
                                       SWS_FAST_BILINEAR,nullptr,nullptr,nullptr));
            if (!scale) throw std::runtime_error("swscale initialization");
        }
        stream = avformat_new_stream(mux.get(), nullptr);
        if (!stream) throw std::runtime_error("Stream initialization");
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
        f->format = format;
        if (profile.mode!=Conversion::mapped) {
            const bool packed = profile.mode==Conversion::bgra;
            f->color_range = packed ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
            f->colorspace = packed ? AVCOL_SPC_RGB :
                (profile.mode==Conversion::cpu ? AVCOL_SPC_SMPTE170M : AVCOL_SPC_BT709);
            f->color_primaries = AVCOL_PRI_BT709;
            f->color_trc = AVCOL_TRC_BT709;
        }
        // The asynchronous codec can retain a buffer after send_frame.
        // Recycle only when its final FFmpeg reference has been released.
        if (!av_frame_is_writable(f.get())) {
            av_buffer_unref(&f->buf[0]);
            f->buf[0] = av_buffer_pool_get(buffers.get());
            if (!f->buf[0]) throw std::runtime_error("Encoder pool exhausted or allocation failed");
            avcheck(av_image_fill_arrays(f->data, f->linesize, f->buf[0]->data,
                                         format, width, height, 32), "encoder layout");
        }
        if (!scale) {
            Metric::Timer copy{profile.memcpy_cpu};
            if (format==AV_PIX_FMT_NV12)
                copy_nv12(f->data[0],f->linesize[0],f->data[1],f->linesize[1],
                          pixels,stride,width,height);
            else
                copy_rows(f->data[0],f->linesize[0],pixels,stride,width*4,height);
            return;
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
