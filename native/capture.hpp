#pragma once
#include "region.hpp"
#include "profile.hpp"
#include "video_processor.hpp"
#include <memory>
#include <mutex>
#include <thread>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <cstdio>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

inline std::string dx_error(HRESULT hr) {
    std::ostringstream s;
    s << "HRESULT 0x" << std::hex << static_cast<unsigned>(hr);
    switch (hr) {
    case DXGI_ERROR_ACCESS_LOST: s << " desktop or display mode changed"; break;
    case DXGI_ERROR_DEVICE_REMOVED: s << " device removed"; break;
    case DXGI_ERROR_DEVICE_RESET: s << " device reset"; break;
    case DXGI_ERROR_NOT_CURRENTLY_AVAILABLE: s << " duplication session limit reached"; break;
    case DXGI_ERROR_UNSUPPORTED: s << " unsupported display mode or driver"; break;
    case E_ACCESSDENIED: s << " desktop access denied"; break;
    case E_INVALIDARG: s << " invalid argument or adapter mismatch"; break;
    }
    return s.str();
}

inline void check(HRESULT hr, const char* operation) {
    if (FAILED(hr)) throw std::runtime_error(std::string(operation) + " " + dx_error(hr));
}

namespace desktop {
// Avoid changing process-wide DPI awareness in a PyWebView host. Older
// Windows 10 releases can still use physical EnumDisplaySettingsEx values.
struct DpiScope {
    using SetContext = DPI_AWARENESS_CONTEXT (WINAPI*)(DPI_AWARENESS_CONTEXT);
    SetContext set = reinterpret_cast<SetContext>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    DPI_AWARENESS_CONTEXT previous{};
    const char* mode = "unchanged";
    DpiScope() {
        if (!set) return;
        previous = set(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        if (previous) mode = "per-monitor-v2";
        else {
            previous = set(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
            if (previous) mode = "per-monitor";
        }
    }
    ~DpiScope() { if (previous) set(previous); }
};

inline std::string utf8(const wchar_t* name) {
    int n = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
    if (!n) return "<unknown>";
    std::string result(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, name, -1, result.data(), n, nullptr, nullptr);
    result.pop_back();
    return result;
}

inline std::string bounds(Rect r) {
    std::ostringstream s;
    s << '[' << r.left << ',' << r.top << " .. " << r.right << ',' << r.bottom
      << ") " << r.right-r.left << 'x' << r.bottom-r.top;
    return s.str();
}

inline const char* rotation(DXGI_MODE_ROTATION value) {
    switch (value) {
    case DXGI_MODE_ROTATION_IDENTITY: return "0";
    case DXGI_MODE_ROTATION_ROTATE90: return "90";
    case DXGI_MODE_ROTATION_ROTATE180: return "180";
    case DXGI_MODE_ROTATION_ROTATE270: return "270";
    default: return "unspecified";
    }
}

struct Candidate {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    Offset offset;
    std::string label;
};

inline std::vector<Candidate> enumerate(int x, int y, int w, int h, std::ostringstream& log) {
    ComPtr<IDXGIFactory1> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    std::vector<Candidate> matches;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        auto hr = factory->EnumAdapters1(i, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr)) {
            log << "EnumAdapters1(" << i << ") " << dx_error(hr) << '\n';
            break;
        }
        DXGI_ADAPTER_DESC1 gpu{};
        hr = adapter->GetDesc1(&gpu);
        auto label = "GPU[" + std::to_string(i) + "] " +
                     (FAILED(hr) ? dx_error(hr) : utf8(gpu.Description));
        log << label << '\n';
        for (UINT j = 0;; ++j) {
            ComPtr<IDXGIOutput> out;
            hr = adapter->EnumOutputs(j, &out);
            if (hr == DXGI_ERROR_NOT_FOUND) {
                if (!j) log << "  no outputs\n";
                break;
            }
            if (FAILED(hr)) {
                log << "  EnumOutputs(" << j << ") " << dx_error(hr) << '\n';
                break;
            }
            DXGI_OUTPUT_DESC d{};
            hr = out->GetDesc(&d);
            if (FAILED(hr)) {
                log << "  output[" << j << "] GetDesc " << dx_error(hr) << '\n';
                continue;
            }
            auto name = "output[" + std::to_string(j) + "] " + utf8(d.DeviceName);
            auto r = d.DesktopCoordinates;
            Rect physical{r.left,r.top,r.right,r.bottom};
            log << "  " << name << " attached=" << d.AttachedToDesktop
                << " rotation=" << rotation(d.Rotation) << " DXGI=" << bounds(physical);
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            bool have_mode = EnumDisplaySettingsExW(d.DeviceName, ENUM_CURRENT_SETTINGS, &mode, 0)
                && (mode.dmFields & DM_POSITION) && mode.dmPelsWidth && mode.dmPelsHeight;
            if (have_mode) {
                int64_t left = mode.dmPosition.x, top = mode.dmPosition.y;
                physical = {left, top, left+mode.dmPelsWidth, top+mode.dmPelsHeight};
                log << " physical=" << bounds(physical);
            } else log << " using DXGI bounds";
            auto offset = locate(physical, x,y,w,h);
            if (!d.AttachedToDesktop) log << " detached";
            else if ((d.Rotation != DXGI_MODE_ROTATION_IDENTITY &&
                      d.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED) ||
                     (have_mode && mode.dmDisplayOrientation != DMDO_DEFAULT))
                log << " rotated capture unsupported";
            else if (!offset) log << " outside";
            else {
                log << " candidate";
                matches.push_back({adapter,out,*offset,label + " " + name});
            }
            log << '\n';
        }
    }
    return matches;
}
}

class Capture {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    D3D11_TEXTURE2D_DESC staging_desc{};
    std::unique_ptr<VideoProcessor> vp;
    std::mutex immediate;
    D3D11_BOX box{};

    void open(const desktop::Candidate& target, UINT w, UINT h, UINT gpu_rate) {
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> ctx;
        check(D3D11CreateDevice(target.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT | (gpu_rate ? D3D11_CREATE_DEVICE_VIDEO_SUPPORT : 0), nullptr, 0, D3D11_SDK_VERSION,
            &dev, nullptr, &ctx), "D3D11CreateDevice");
        ComPtr<IDXGIOutput1> output;
        check(target.output.As(&output), "IDXGIOutput1");
        ComPtr<IDXGIOutputDuplication> dup;
        check(output->DuplicateOutput(dev.Get(), &dup), "DuplicateOutput");
        DXGI_OUTDUPL_DESC desktop_mode{};
        dup->GetDesc(&desktop_mode);
        auto [l,t] = target.offset;
        if (desktop_mode.Rotation > DXGI_MODE_ROTATION_IDENTITY ||
            uint64_t(l)+w > desktop_mode.ModeDesc.Width || uint64_t(t)+h > desktop_mode.ModeDesc.Height)
            throw std::runtime_error("Duplication surface " + std::to_string(desktop_mode.ModeDesc.Width)
                + "x" + std::to_string(desktop_mode.ModeDesc.Height) + " rotation="
                + desktop::rotation(desktop_mode.Rotation) + " cannot supply the requested region");
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (gpu_rate) {
            vp = std::make_unique<VideoProcessor>(dev.Get(),ctx.Get(),w,h,gpu_rate);
            desc.Format = DXGI_FORMAT_NV12;
        }
        staging_desc = desc;
        device = std::move(dev);
        context = std::move(ctx);
        duplication = std::move(dup);
        box = {l,t,0,l+w,t+h,1};
    }

public:
    Capture(int x, int y, int w, int h, UINT gpu_rate=0) {
        desktop::DpiScope dpi;
        std::ostringstream log;
        log << "DXGI requested physical pixels "
            << desktop::bounds({x,y,int64_t(x)+w,int64_t(y)+h}) << " DPI=" << dpi.mode << '\n';
        auto matches = desktop::enumerate(x,y,w,h,log);
        for (const auto& target : matches) {
            try {
                open(target,w,h,gpu_rate);
                log << "Selected " << target.label << " local=" << box.left << ',' << box.top
                    << " CPU readback; encoder device selected independently by FFmpeg\n";
                std::fputs(log.str().c_str(), stderr);
                return;
            } catch (const std::runtime_error& e) {
                log << target.label << ": " << e.what() << '\n';
            }
        }
        throw std::runtime_error((matches.empty()
            ? "No attached unrotated output contains the region. Use physical desktop coordinates on one monitor.\n"
            : "Cannot initialize duplication on matching outputs.\n") + log.str());
    }

    struct Surface {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11Query> disjoint, start, end;
        Metric::Clock::time_point submitted;
    };

    void prepare(Surface& slot, bool timestamps) {
        check(device->CreateTexture2D(&staging_desc, nullptr, &slot.texture), "staging texture");
        if (!timestamps) return;
        D3D11_QUERY_DESC query{D3D11_QUERY_TIMESTAMP,0};
        if (FAILED(device->CreateQuery(&query,&slot.start)) ||
            FAILED(device->CreateQuery(&query,&slot.end))) return;
        query.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        device->CreateQuery(&query,&slot.disjoint); // optional on some drivers
    }

    template<class Submitted>
    void grab(Surface& slot, UINT timeout, Profile& p, bool serial, Submitted submitted) {
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        HRESULT hr;
        {
            Metric::Timer timer{p.acquire};
            hr = duplication->AcquireNextFrame(timeout, &info, &resource);
        }
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            ++p.timeouts;
            return;
        }
        check(hr, "AcquireNextFrame");
        struct Release {
            IDXGIOutputDuplication* dup;
            ~Release() { dup->ReleaseFrame(); }
        } release{duplication.Get()};
        if (!info.LastPresentTime.QuadPart) {
            ++p.pointer_only;
            return;
        }
        ComPtr<ID3D11Texture2D> texture;
        check(resource.As(&texture), "desktop texture");
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (desc.Width < box.right || desc.Height < box.bottom ||
            desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
            throw std::runtime_error("Desktop mode changed");
        {
            std::lock_guard lock(immediate);
            Metric::Timer timer{p.copy_submit};
            slot.submitted = Metric::Clock::now();
            if (slot.disjoint) {
                context->Begin(slot.disjoint.Get());
                context->End(slot.start.Get());
            }
            context->CopySubresourceRegion(vp ? vp->source() : slot.texture.Get(),
                                           0,0,0,0,texture.Get(),0,&box);
            if (vp) {
                Metric::Timer blit{p.vp_submit};
                context->CopyResource(slot.texture.Get(),vp->blit());
            }
            if (slot.disjoint) {
                context->End(slot.end.Get());
                context->End(slot.disjoint.Get());
            }
            // Nonblocking Map does not guarantee submission of pending copies.
            if (!serial) context->Flush();
        }
        submitted(info.AccumulatedFrames);
    }

    template<class Convert>
    void read(Surface& slot, Profile& p, bool serial, Convert convert) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        for (;;) {
            HRESULT hr;
            {
                std::lock_guard lock(immediate);
                Metric::Timer timer{p.map};
                hr = context->Map(slot.texture.Get(), 0, D3D11_MAP_READ,
                                  serial ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
            }
            if (hr != DXGI_ERROR_WAS_STILL_DRAWING) {
                check(hr,"staging Map");
                break;
            }
            ++p.map_retries;
            if (Metric::Clock::now()-slot.submitted > std::chrono::seconds(5))
                throw std::runtime_error("Staging readback timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        // Successful Map synchronizes completion. The exclusive lease protects
        // this texture while the context submits work on other slots.
        Metric::Timer lifetime{p.mapped_lifetime};
        struct Unmap {
            Capture& owner;
            Surface& slot;
            Profile& p;
            ~Unmap() {
                std::lock_guard lock(owner.immediate);
                Metric::Timer timer{p.unmap};
                owner.context->Unmap(slot.texture.Get(), 0);
            }
        } unmap{*this,slot,p};
        p.readback.since(slot.submitted);
        if (slot.disjoint) {
            std::lock_guard lock(immediate);
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};
            UINT64 a{}, b{};
            auto get = [&](ID3D11Query* query, auto& data) {
                return context->GetData(query, &data, sizeof(data), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
            };
            if (get(slot.disjoint.Get(),d) && !d.Disjoint && d.Frequency &&
                get(slot.start.Get(),a) && get(slot.end.Get(),b) && b>=a)
                p.gpu_copy.add(uint64_t(double(b-a)*1e9/d.Frequency));
        }
        convert(static_cast<const uint8_t*>(mapped.pData), int(mapped.RowPitch));
    }
};
