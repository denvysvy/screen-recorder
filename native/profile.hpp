#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <sstream>

// One owner per metric until all workers join. 16 subdivisions per power
// of two. No samples, locks or heap allocations on the measurement path.
struct Metric {
    using Clock = std::chrono::steady_clock;
    uint64_t count{}, total{}, peak{};
    std::array<uint64_t, 64*16> bins{};
    void add(uint64_t ns) {
        ++count;
        total += ns;
        peak = std::max(peak, ns);
        unsigned shift = ns < 32 ? 0 : unsigned(std::bit_width(ns))-5;
        ++bins[shift*16+(ns>>shift)];
    }
    void since(Clock::time_point start) {
        add(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());
    }
    uint64_t p95() const {
        if (!count) return 0;
        uint64_t n = count - count/20;
        for (size_t i=0; i<bins.size(); ++i) {
            if (n <= bins[i]) {
                unsigned shift = i < 32 ? 0 : unsigned(i/16)-1;
                return std::min(peak, ((uint64_t(i-shift*16)+1)<<shift)-1);
            }
            n -= bins[i];
        }
        return peak;
    }
    struct Timer {
        Metric& metric;
        Clock::time_point start = Clock::now();
        ~Timer() { metric.since(start); }
    };
    void print(std::ostream& out, const char* name) const {
        out << name << ' ' << count << ' ' << (count ? total/1e6/count : 0)
            << ' ' << p95()/1e6 << ' ' << peak/1e6 << ' ' << total/1e6 << '\n';
    }
};

enum class Conversion { mapped, cpu, bgra, gpu };

inline const char* mode_name(Conversion mode) {
    switch (mode) {
    case Conversion::cpu: return "cpu";
    case Conversion::bgra: return "bgra";
    case Conversion::gpu: return "gpu";
    default: return "v2";
    }
}

struct Profile {
    Conversion mode = Conversion::mapped;
    const char* input_format = "nv12";
    Metric image_processing, staging_lifetime, mapped_lifetime, vp_submit;
    Metric capture_service, process_service, acquire, copy_submit, gpu_copy, map, unmap, readback, memcpy_cpu, convert,
           raw_wait, raw_latency, processed_wait, processed_latency, submit, receive, mux, finalize;
    uint64_t timeouts{}, pointer_only{}, staging_full{}, raw_full{}, processed_full{},
             missed_slots{}, raw_discarded{}, captured_discarded{}, map_retries{}, idle_slots{}, frame_allocations{};
    void print(std::ostream& out) const {
        out << "stage count mean_ms p95_ms max_ms total_ms\n" << std::fixed << std::setprecision(5);
        capture_service.print(out,"capture_service");
        process_service.print(out,"processing_service");
        acquire.print(out,"dxgi_acquire");
        copy_submit.print(out,"copy_submit");
        gpu_copy.print(out,mode==Conversion::gpu ? "gpu_copy_and_vp" : "gpu_copy");
        map.print(out,"map");
        unmap.print(out,"unmap");
        readback.print(out,"readback_until_mapped");
        memcpy_cpu.print(out,"cpu_memcpy");
        convert.print(out,mode==Conversion::cpu ? "ram_bgra_to_nv12" : "bgra_to_nv12");
        image_processing.print(out,"image_processing");
        staging_lifetime.print(out,"staging_lifetime");
        mapped_lifetime.print(out,"mapped_lifetime");
        vp_submit.print(out,"video_processor_submit");
        raw_wait.print(out,"raw_consumer_wait");
        raw_latency.print(out,"raw_queue_latency");
        processed_wait.print(out,"processed_consumer_wait");
        processed_latency.print(out,"processed_queue_latency");
        submit.print(out,"encoder_submit");
        receive.print(out,"packet_receive");
        mux.print(out,"mux_write");
        finalize.print(out,"trailer_close");
    }
};
