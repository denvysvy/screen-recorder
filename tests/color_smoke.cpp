#include "encoder.hpp"
#include "modes.hpp"
#include <iostream>
#include <vector>
#include <cmath>
#ifdef _WIN32
#include "video_processor.hpp"
#include <dxgi1_2.h>
#endif

namespace {
constexpr int width=640, height=360, pitch=width*4+64;

void expect(bool ok,const char* why) {
    if (!ok) throw std::runtime_error(why);
}

void layouts() {
    constexpr AVPixelFormat wrong[]{AV_PIX_FMT_RGBA,AV_PIX_FMT_RGB0};
    constexpr AVPixelFormat packed[]{AV_PIX_FMT_BGR0,AV_PIX_FMT_BGRA};
    expect(packed_format(wrong,2)==AV_PIX_FMT_NONE,"accepted swapped RGB");
    expect(packed_format(packed,1)==AV_PIX_FMT_BGR0,"BGR0 fallback");
    expect(packed_format(packed,2)==AV_PIX_FMT_BGRA,"BGRA preference");
    for (auto mode : {Conversion::gpu,Conversion::bgra}) {
        int calls=0;
        auto active=open_mode(mode,[&](Conversion current) {
            if (++calls==1) throw std::runtime_error("simulated missing hardware");
            return current;
        });
        expect(active==Conversion::cpu && calls==2,"CPU retry");
    }
    alignas(64) uint8_t source[256]{}, dest[128]{};
    source[191]=57;
    copy_rows(dest,64,source,128,64,2);
    expect(dest[127]==57,"aligned streaming copy");
    uint8_t input[36]{}, y[32]{}, uv[16]{};
    for (unsigned i=0;i<36;++i) input[i]=uint8_t(i);
    copy_nv12(y,8,uv,8,input,6,4,4);
    expect(y[27]==21 && y[28]==0 && uv[0]==24 && uv[11]==33 && uv[12]==0,"padded NV12");
    try {
        copy_nv12(y,8,uv,8,input,3,4,4);
        throw std::runtime_error("short row accepted");
    } catch (const std::invalid_argument&) {}
}

std::vector<uint8_t> bars() {
    // Black, white, red, green, blue. Padding must not leak into the image.
    constexpr uint8_t colors[][4]={{0,0,0,255},{255,255,255,255},{0,0,255,255},
                                   {0,255,0,255},{255,0,0,255}};
    std::vector<uint8_t> image(pitch*height,123);
    for (int y=0;y<height;++y)
        for (int x=0;x<width;++x)
            std::memcpy(image.data()+y*pitch+4*x,colors[5*x/width],4);
    return image;
}

#ifdef _WIN32
Frame hardware(Encoder& encoder,const uint8_t* pixels,UINT adapter_index) {
    using Microsoft::WRL::ComPtr;
    auto check=[](HRESULT hr){if (FAILED(hr)) throw std::runtime_error("DXGI/D3D "+std::to_string(hr));};
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    check(factory->EnumAdapters1(adapter_index,&adapter));
    check(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
          D3D11_CREATE_DEVICE_BGRA_SUPPORT|D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
          nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
    VideoProcessor vp(device.Get(),context.Get(),width,height,60);
    context->UpdateSubresource(vp.source(),0,nullptr,pixels,pitch,0);
    auto* out=vp.blit();
    D3D11_TEXTURE2D_DESC desc{};
    out->GetDesc(&desc);
    desc.BindFlags=0;
    desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    desc.Usage=D3D11_USAGE_STAGING;
    ComPtr<ID3D11Texture2D> staging;
    check(device->CreateTexture2D(&desc,nullptr,&staging));
    context->CopyResource(staging.Get(),out);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));
    struct Unmap {
        ID3D11DeviceContext* ctx;
        ID3D11Resource* texture;
        ~Unmap(){ctx->Unmap(texture,0);}
    } unmap{context.Get(),staging.Get()};
    return encoder.convert(static_cast<const uint8_t*>(mapped.pData),int(mapped.RowPitch));
}
#endif

void verify(const char* path,bool bt709) {
    AVFormatContext* raw{};
    avcheck(avformat_open_input(&raw,path,nullptr,nullptr),"open color test");
    auto close=[](AVFormatContext* f){ avformat_close_input(&f); };
    std::unique_ptr<AVFormatContext,decltype(close)> input(raw,close);
    avcheck(avformat_find_stream_info(raw,nullptr),"probe");
    auto* stream=raw->streams[0];
    const auto* decoder=avcodec_find_decoder(AV_CODEC_ID_H264);
    expect(decoder && stream->codecpar->codec_id==AV_CODEC_ID_H264,"H.264 unavailable");
    Owned<AVCodecContext> ctx{avcodec_alloc_context3(decoder)};
    Owned<AVPacket> packet{av_packet_alloc()};
    Frame frame{av_frame_alloc()};
    if (!ctx || !packet || !frame) throw std::bad_alloc();
    avcheck(avcodec_parameters_to_context(ctx.get(),stream->codecpar),"parameters");
    avcheck(avcodec_open2(ctx.get(),decoder,nullptr),"decoder");
    int count=0;
    for (;;) {
        int status=av_read_frame(raw,packet.get());
        bool eof=status==AVERROR_EOF;
        if (!eof) avcheck(status,"read");
        avcheck(avcodec_send_packet(ctx.get(),eof?nullptr:packet.get()),"send packet");
        av_packet_unref(packet.get());
        for (;;) {
            status=avcodec_receive_frame(ctx.get(),frame.get());
            if (status==AVERROR_EOF || status==AVERROR(EAGAIN)) break;
            avcheck(status,"decode");
            expect(frame->format==AV_PIX_FMT_YUV420P && frame->width==width && frame->height==height,
                   "expected decoded 8-bit 4:2:0");
            expect(!av_compare_ts(frame->pts,stream->time_base,count,AVRational{1,60}),"PTS");
            expect(frame->colorspace==(bt709 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M) &&
                   frame->color_range==AVCOL_RANGE_MPEG,"incorrect range/matrix tags");
            constexpr int rec601[][3]={{16,128,128},{235,128,128},{81,90,240},{145,54,34},{41,240,110}};
            constexpr int rec709[][3]={{16,128,128},{235,128,128},{63,102,240},{173,42,26},{32,240,118}};
            for (int i=0;i<5;++i) {
                for (int plane=0;plane<3;++plane) {
                    const int factor=plane?2:1;
                    int x=(2*i+1)*width/10/factor, y=height/2/factor;
                    int value=frame->data[plane][y*frame->linesize[plane]+x];
                    int ref=bt709?rec709[i][plane]:rec601[i][plane];
                    if (std::abs(value-ref)>6)
                        throw std::runtime_error("bar "+std::to_string(i)+" plane "+std::to_string(plane)+
                              " expected "+std::to_string(ref)+" got "+std::to_string(value));
                }
            }
            ++count;
        }
        if (eof) break;
    }
    expect(count==12 && av_compare_ts(stream->duration,stream->time_base,12,AVRational{1,60})==0,
           "frame count or duration");
}
}

int main(int argc,char** argv) try {
    if (argc<2) return 2;
    layouts();
    std::string mode=argc>2?argv[2]:"cpu";
    if (mode!="cpu" && mode!="bgra" && mode!="gpu") return 2;
    Profile p;
    p.mode=mode=="gpu"?Conversion::gpu:mode=="bgra"?Conversion::bgra:Conversion::cpu;
    {
        Encoder encoder(argv[1],width,height,60,p,width,height);
        auto pixels=bars();
        Frame f;
        if (mode=="gpu") {
#ifdef _WIN32
            f=hardware(encoder,pixels.data(),argc>3?std::stoul(argv[3]):0);
#else
            throw std::runtime_error("GPU test needs Windows");
#endif
        } else {
            Frame aligned{av_frame_alloc()};
            if (!aligned) throw std::bad_alloc();
            aligned->format=AV_PIX_FMT_BGRA;
            aligned->width=width;
            aligned->height=height;
            avcheck(av_frame_get_buffer(aligned.get(),64),"aligned scratch");
            copy_rows(aligned->data[0],aligned->linesize[0],pixels.data(),pitch,width*4,height);
            f=encoder.convert(aligned->data[0],aligned->linesize[0]);
        }
        std::cout << encoder.name() << " input=" << p.input_format << '\n';
        int64_t count=0;
        for (int i=0;i<12;++i) {
            f->pts=i;
            encoder.send(f.get(),count);
        }
        encoder.finish(count);
        expect(count==12 && p.convert.count==(mode=="cpu"?1:0),"unexpected conversion or packet count");
    }
    verify(argv[1],mode!="cpu");
    std::cout << "color bars, yuv420p, PTS and duration passed\n";
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
