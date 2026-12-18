#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

inline void check(HRESULT hr, const char* operation) {
    if (FAILED(hr))
        throw std::runtime_error(std::string(operation) + " HRESULT " + std::to_string(hr));
}

class Capture {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11Texture2D> staging;
    D3D11_BOX box{};
public:
    Capture(int x, int y, int w, int h) {
        ComPtr<IDXGIFactory1> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "factory");
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            auto hr = factory->EnumAdapters1(i, &adapter);
            if (hr == DXGI_ERROR_NOT_FOUND) break;
            check(hr, "adapter");
            for (UINT j = 0;; ++j) {
                ComPtr<IDXGIOutput> out;
                hr = adapter->EnumOutputs(j, &out);
                if (hr == DXGI_ERROR_NOT_FOUND) break;
                check(hr, "output");
                DXGI_OUTPUT_DESC d{};
                check(out->GetDesc(&d), "output description");
                auto r = d.DesktopCoordinates;
                if (!d.AttachedToDesktop || d.Rotation != DXGI_MODE_ROTATION_IDENTITY ||
                    x < r.left || y < r.top || x > r.right - w || y > r.bottom - h) continue;
                UINT l = x - r.left, t = y - r.top;
                box = {l,t,0,l+w,t+h,1};
                check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                    &device, nullptr, &context), "D3D11 device");
                ComPtr<IDXGIOutput1> output;
                check(out.As(&output), "DXGI 1.2");
                check(output->DuplicateOutput(device.Get(), &duplication), "DuplicateOutput");
                D3D11_TEXTURE2D_DESC desc{};
                desc.Width = w;
                desc.Height = h;
                desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
                desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                desc.Usage = D3D11_USAGE_STAGING;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                check(device->CreateTexture2D(&desc, nullptr, &staging), "staging texture");
                return;
            }
        }
        throw std::runtime_error("Region must fit one unrotated output");
    }

    template<class Convert>
    bool grab(UINT timeout, Convert convert) {
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        auto hr = duplication->AcquireNextFrame(timeout, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return false;
        check(hr, "AcquireNextFrame");
        struct Release {
            IDXGIOutputDuplication* dup;
            ~Release() { dup->ReleaseFrame(); }
        } release{duplication.Get()};
        if (!info.LastPresentTime.QuadPart) return false;
        ComPtr<ID3D11Texture2D> texture;
        check(resource.As(&texture), "desktop texture");
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (desc.Width < box.right || desc.Height < box.bottom ||
            desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
            throw std::runtime_error("Desktop mode changed");
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map");
        struct Unmap {
            ID3D11DeviceContext* ctx;
            ID3D11Texture2D* tex;
            ~Unmap() { ctx->Unmap(tex, 0); }
        } unmap{context.Get(), staging.Get()};
        convert(static_cast<const unsigned char*>(mapped.pData), int(mapped.RowPitch),
                info.AccumulatedFrames);
        return true;
    }
};
