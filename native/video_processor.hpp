#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>
#include <stdexcept>
#include <string>

// This pair of GPU-only textures is reused in immediate-context command order.
// Each blit and copy to a leased staging texture precedes the next input copy.
class VideoProcessor {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11VideoContext1> video;
    Ptr<ID3D11VideoProcessor> processor;
    Ptr<ID3D11Texture2D> input, output;
    Ptr<ID3D11VideoProcessorInputView> in_view;
    Ptr<ID3D11VideoProcessorOutputView> out_view;
    UINT sequence{};

    static void require(HRESULT hr,const char* operation) {
        if (FAILED(hr)) throw std::runtime_error(std::string(operation)+" HRESULT "+std::to_string(hr));
    }
public:
    VideoProcessor(ID3D11Device* device, ID3D11DeviceContext* context, UINT w, UINT h, UINT rate) {
        if (!w || !h || w%2 || h%2) throw std::invalid_argument("NV12 needs even dimensions");
        Ptr<ID3D11VideoDevice> vd;
        require(device->QueryInterface(IID_PPV_ARGS(&vd)),"D3D11 video device");
        require(context->QueryInterface(IID_PPV_ARGS(&video)),"D3D11 video context 1");
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
        desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        desc.InputWidth = desc.OutputWidth = w;
        desc.InputHeight = desc.OutputHeight = h;
        desc.InputFrameRate = desc.OutputFrameRate = DXGI_RATIONAL{rate,1};
        desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        Ptr<ID3D11VideoProcessorEnumerator> formats;
        require(vd->CreateVideoProcessorEnumerator(&desc,&formats),"VP enumerator");
        constexpr auto bgra = DXGI_FORMAT_B8G8R8A8_UNORM;
        constexpr auto nv12 = DXGI_FORMAT_NV12;
        constexpr auto rgb = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        constexpr auto yuv = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
        UINT flags{}, device_flags{};
        auto supports = [&](DXGI_FORMAT format,UINT binding,UINT capability) {
            require(device->CheckFormatSupport(format,&device_flags),"D3D11 format query");
            require(formats->CheckVideoProcessorFormat(format,&flags),"VP format query");
            return (device_flags & D3D11_FORMAT_SUPPORT_TEXTURE2D) &&
                   (device_flags & binding) && (flags & capability);
        };
        if (!supports(bgra,D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT,D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)
            || !supports(nv12,D3D11_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT,D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT))
            throw std::runtime_error("Missing BGRA input or NV12 output capability");
        Ptr<ID3D11VideoProcessorEnumerator1> pairs;
        require(formats.As(&pairs),"VP format pair query interface");
        BOOL supported{};
        require(pairs->CheckVideoProcessorFormatConversion(bgra,rgb,nv12,yuv,&supported),
                "VP RGB full to BT.709 studio range");
        if (!supported) throw std::runtime_error("VP cannot convert full BGRA to studio BT.709 NV12");
        require(vd->CreateVideoProcessor(formats.Get(),0,&processor),"CreateVideoProcessor");
        D3D11_TEXTURE2D_DESC tex{};
        tex.Width = w;
        tex.Height = h;
        tex.MipLevels = tex.ArraySize = tex.SampleDesc.Count = 1;
        tex.Usage = D3D11_USAGE_DEFAULT;
        tex.Format = bgra;
        require(device->CreateTexture2D(&tex,nullptr,&input),"VP input texture");
        tex.Format = nv12;
        tex.BindFlags = D3D11_BIND_RENDER_TARGET;
        require(device->CreateTexture2D(&tex,nullptr,&output),"VP output texture");
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC in{};
        in.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        require(vd->CreateVideoProcessorInputView(input.Get(),formats.Get(),&in,&in_view),"VP input view");
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC out{};
        out.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        require(vd->CreateVideoProcessorOutputView(output.Get(),formats.Get(),&out,&out_view),"VP output view");
        auto* vp = processor.Get();
        RECT region{0,0,LONG(w),LONG(h)};
        video->VideoProcessorSetStreamFrameFormat(vp,0,D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        video->VideoProcessorSetStreamAutoProcessingMode(vp,0,FALSE);
        video->VideoProcessorSetStreamSourceRect(vp,0,TRUE,&region);
        video->VideoProcessorSetStreamDestRect(vp,0,TRUE,&region);
        video->VideoProcessorSetOutputTargetRect(vp,TRUE,&region);
        video->VideoProcessorSetStreamColorSpace1(vp,0,rgb);
        video->VideoProcessorSetOutputColorSpace1(vp,yuv);
    }

    ID3D11Texture2D* source() const { return input.Get(); }
    ID3D11Texture2D* blit() {
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = in_view.Get();
        stream.InputFrameOrField = sequence;
        require(video->VideoProcessorBlt(processor.Get(),out_view.Get(),sequence++,1,&stream),
                "VideoProcessorBlt");
        return output.Get();
    }
};
