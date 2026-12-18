#include "session.hpp"
#include <iostream>
#include <vector>

struct Desktop {
    using Surface = std::vector<uint8_t>;
    int calls{};
    Desktop(int, int, int, int, int) {}
    void prepare(Surface& pixels,bool) { pixels.resize(320*180*4); }
    template<class Callback>
    void grab(Surface& pixels,unsigned,Profile& profile,bool,Callback callback) {
        ++calls;
        if (calls == 5) throw std::runtime_error("device lost");
        if (calls == 3) std::fill(pixels.begin(), pixels.end(), 255);
        if (calls == 1 || calls == 3) callback(calls);
        else ++profile.timeouts;
    }
    template<class Callback>
    void read(Surface& pixels,Profile&,bool,Callback callback) {
        callback(pixels.data(),320*4);
    }
};

// The second wake can miss three slots. The last wake is always late,
// but its grab fails and must never commit a slot or count any drops.
template<int Gap>
struct Script {
    int wake{};
    Clock::time_point wait_until(Clock::time_point deadline) {
        ++wake;
        int late = wake == 2 ? Gap : wake == 4 ? 3 : 0;
        return deadline + nanoseconds(late * 1000000000LL / 60);
    }
};

void verify_video(const char* path, int gap, int scale) {
    AVFormatContext* raw{};
    avcheck(avformat_open_input(&raw, path, nullptr, nullptr), "reopen MP4");
    auto close = [](AVFormatContext* p){ avformat_close_input(&p); };
    std::unique_ptr<AVFormatContext, decltype(close)> input(raw, close);
    avcheck(avformat_find_stream_info(raw, nullptr), "read streams");
    int index = av_find_best_stream(raw, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    avcheck(index, "video stream");
    auto stream = raw->streams[index];
    if (stream->codecpar->width != 320*scale || stream->codecpar->height != 180*scale)
        throw std::runtime_error("Incorrect output dimensions");
    auto decoder = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!decoder) throw std::runtime_error("Missing H.264 decoder");
    Owned<AVCodecContext> ctx{avcodec_alloc_context3(decoder)};
    Owned<AVPacket> packet{av_packet_alloc()};
    Frame frame{av_frame_alloc()};
    if (!ctx || !packet || !frame) throw std::bad_alloc();
    avcheck(avcodec_parameters_to_context(ctx.get(), stream->codecpar), "parameters");
    avcheck(avcodec_open2(ctx.get(), decoder, nullptr), "decoder");
    int frames = 0;
    for (;;) {
        int status = av_read_frame(raw, packet.get());
        bool eof = status == AVERROR_EOF;
        if (!eof) avcheck(status, "read packet");
        avcheck(avcodec_send_packet(ctx.get(), eof ? nullptr : packet.get()), "decode");
        av_packet_unref(packet.get());
        for (;;) {
            status = avcodec_receive_frame(ctx.get(), frame.get());
            if (status == AVERROR_EOF || status == AVERROR(EAGAIN)) break;
            avcheck(status, "receive frame");
            int y = frame->data[0][0];
            std::cout << "frame=" << frames << " pts=" << frame->pts
                      << " time_base=" << stream->time_base.num << '/'
                      << stream->time_base.den << " Y=" << y << '\n';
            if (av_compare_ts(frame->pts, stream->time_base, frames, AVRational{1,60}) ||
                (frames < 2+gap ? y > 40 : y < 210))
                throw std::runtime_error("Unexpected PTS or repeated image");
            ++frames;
        }
        if (eof) break;
    }
    if (frames != 4+gap) throw std::runtime_error("Unexpected decoded frame count");
}

template<int Gap>
void run(const std::string& path, bool serial=false, int scale=1, Conversion mode=Conversion::mapped) {
    RecorderStats s{};
    std::string error;
    {
        Recording<Desktop, Script<Gap>> test(path.c_str(),0,0,320,180,60,serial,false,320*scale,180*scale,mode);
        test.wait_for_capture_end();
        try {
            test.stop(s);
        } catch (const std::runtime_error& e) {
            error = e.what();
        }
        if (mode==Conversion::cpu) {
            auto profile = test.report();
            for (auto expected : {"pipeline=cpu ", "cpu_memcpy 2 ", "ram_bgra_to_nv12 2 ",
                                  "staging_lifetime 2 ", "raw_peak_depth="})
                if (profile.find(expected)==std::string::npos)
                    throw std::runtime_error(std::string("missing measurement: ")+expected);
        }
    }
    std::cout << "gap=" << Gap << " encoder=" << s.encoder << " captured=" << s.captured
              << " encoded=" << s.encoded << " dropped=" << s.dropped
              << " duplicated=" << s.duplicated << " coalesced=" << s.coalesced
              << " elapsed_us=" << s.elapsed_us << " error=" << error << '\n';
    if (error != "device lost" || !s.encoder[0] || s.captured != 2 || s.coalesced != 2 ||
        s.dropped != Gap || s.encoded != 4+Gap || s.duplicated != 2+Gap ||
        s.elapsed_us != (7+Gap)*1000000/60)
        throw std::runtime_error("Unexpected session statistics or device error");
    verify_video(path.c_str(), Gap, scale);
}

int main(int argc, char** argv) try {
    if (argc != 2) return 2;
    run<0>(argv[1]);
    run<3>(std::string(argv[1]) + ".gap.mp4");
    run<3>(std::string(argv[1]) + ".serial.mp4",true);
    run<0>(std::string(argv[1]) + ".scaled.mp4",false,2);
    run<3>(std::string(argv[1]) + ".cpu.mp4",false,1,Conversion::cpu);
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
