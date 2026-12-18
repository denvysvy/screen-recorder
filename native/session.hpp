#pragma once
#include "engine.h"
#include "buffers.hpp"
#include "encoder.hpp"
#include <cstdio>
#include <future>
#include <latch>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono;

struct Realtime {
    std::mutex mutex;
    std::condition_variable cv;
    bool cancelled{};
    void cancel() {
        std::lock_guard lock(mutex);
        cancelled = true;
        cv.notify_one();
    }
    Clock::time_point wait_until(Clock::time_point deadline) {
        std::unique_lock lock(mutex);
        cv.wait_until(lock,deadline,[&]{return cancelled;});
        return Clock::now();
    }
};

template<class Lease>
struct Sample {
    int64_t tick{};
    Lease frame;
    Clock::time_point acquired{};
};

template<class Capture, class Schedule = Realtime, class Codec = Encoder>
class Recording {
    using Textures = Pool<typename Capture::Surface,3>;
    // Four pending, one held by the writer, one being processed, one spare.
    using Frames = Pool<Frame,7>;
    using Raw = Sample<typename Textures::Lease>;
    using Processed = Sample<typename Frames::Lease>;

    Profile profile;
    Capture capture;
    std::unique_ptr<Codec> encoder;
    Textures textures;
    Frames frames;
    Frame scratch;
    const int source_width, source_height;
    typename Capture::Surface legacy_surface;
    Channel<Raw,3> raw;
    Channel<Processed,4> processed;
    const int fps;
    const bool serial;
    Schedule schedule;
    Clock::time_point epoch, last_attempt, capture_end;
    RecorderStats stats{};
    std::atomic<bool> stopping{};
    std::atomic<int64_t> stop_us{-1};
    void request_stop() {
        stopping = true;
        if constexpr (requires { schedule.cancel(); }) schedule.cancel();
    }
    std::latch capture_done{1};
    std::once_flag shutdown;
    int64_t last_tick{}, final_tick{-1};
    std::exception_ptr capture_error, processing_error, writer_error;
    std::thread producer, processor, writer;

    void enqueue(Processed sample) {
        auto result = processed.push(std::move(sample));
        if (result != Push::accepted) ++profile.processed_full;
        if (result == Push::replaced) ++profile.captured_discarded;
    }

    Processed convert(Raw& item) {
        Processed output{item.tick,{}};
        if (item.frame) {
            Metric::Timer work{profile.image_processing};
            output.frame = frames.take();
            if (!output.frame) throw std::logic_error("frame pool invariant");
            capture.read(serial ? legacy_surface : *item.frame,profile,serial,[&](auto data, int pitch) {
                if (scratch) {
                    Metric::Timer copy{profile.memcpy_cpu};
                    copy_rows(scratch->data[0],scratch->linesize[0],data,pitch,
                              source_width*4,source_height);
                } else {
                    encoder->convert_into(*output.frame,data,pitch);
                }
            });
            // Unmap has completed. Never let a queued frame retain mapped memory.
            item.frame.reset();
            profile.staging_lifetime.since(item.acquired);
            if (scratch)
                encoder->convert_into(*output.frame,scratch->data[0],scratch->linesize[0]);
        }
        return output;
    }

    // The initial sample is prepared synchronously before reporting startup
    // success. Later v2 samples carry only an exclusive staging lease.
    bool acquire(int64_t tick, bool initial) {
        Raw item{tick,textures.take(),Clock::now()};
        if (!item.frame) {
            ++profile.staging_full;
            return false;
        }
        bool fresh = false;
        capture.grab(serial ? legacy_surface : *item.frame,initial ? 50 : (serial ? 0 : 1),profile,serial,[&](unsigned count) {
            fresh = true;
            ++stats.captured;
            if (count > 1) stats.coalesced += count-1;
            if (serial || initial) enqueue(convert(item));
        });
        if (initial) return fresh;
        if (!fresh) {
            ++profile.idle_slots;
            item.frame.reset();
        }
        if (serial) {
            if (!fresh) enqueue({tick,{}});
        } else {
            auto result = raw.push(std::move(item));
            if (result != Push::accepted) ++profile.raw_full;
            if (result == Push::replaced) ++profile.raw_discarded;
        }
        return fresh;
    }

    void produce() noexcept {
        try {
            int64_t next = 1;
            while (!stopping) {
                last_attempt = schedule.wait_until(epoch + nanoseconds(next*1000000000LL/fps));
                if (stopping) break;
                auto elapsed = duration_cast<nanoseconds>(last_attempt-epoch).count();
                auto tick = std::max<int64_t>(next, (elapsed+1)*fps/1000000000LL);
                Metric::Timer timer{profile.capture_service};
                acquire(tick,false);
                profile.missed_slots += tick-next;
                next = tick+1;
                last_tick = tick;
            }
        } catch (...) {
            capture_error = std::current_exception();
        }
        capture_end = Clock::now();
        auto requested = stop_us.load();
        if (!capture_error && requested >= 0) {
            // Complete the timeline if a worker was descheduled before stop.
            int64_t end_tick = (requested*fps+999999)/1000000-1;
            if (end_tick > last_tick) {
                profile.missed_slots += end_tick-last_tick;
                last_tick = end_tick;
            }
        }
        if (serial) {
            final_tick = last_tick;
            processed.close();
        } else raw.close();
        capture_done.count_down();
    }

    void process() noexcept {
        try {
            while (auto sample = raw.pop(profile.raw_wait,profile.raw_latency)) {
                if (writer_failed()) break;
                Metric::Timer timer{profile.process_service};
                enqueue(convert(*sample));
            }
            // close/pop synchronizes publication of the final slot, even
            // when no lease remained for the last attempted capture.
            if (!writer_failed()) final_tick = last_tick;
        } catch (...) {
            processing_error = std::current_exception();
            request_stop();
        }
        processed.close();
    }

    std::atomic<bool> failed{};
    bool writer_failed() const { return failed.load(); }

    void consume() {
        typename Frames::Lease last;
        int64_t pts = 0;
        auto emit = [&](int64_t tick, typename Frames::Lease frame) {
            while (pts <= tick) {
                if (pts == tick && frame) last = std::move(frame);
                else ++stats.duplicated;
                (*last)->pts = pts++;
                encoder->send(last->get(), stats.encoded);
            }
        };
        while (auto item = processed.pop(profile.processed_wait,profile.processed_latency))
            emit(item->tick,std::move(item->frame));
        emit(final_tick,{});
        encoder->finish(stats.encoded);
    }

    void join() {
        if (producer.joinable()) producer.join();
        else raw.close();
        if (processor.joinable()) processor.join();
        else processed.close();
        if (writer.joinable()) writer.join();
    }

public:
    Recording(const char* path, int x, int y, int w, int h, int rate,
              bool legacy=false, bool gpu_timing=false, int out_w=0, int out_h=0,
              Conversion mode=Conversion::mapped)
        : capture(x,y,w,h,mode==Conversion::gpu ? rate : 0), source_width(w), source_height(h),
          fps(rate), serial(legacy) {
        profile.mode = mode;
        if (mode == Conversion::cpu) {
            scratch.reset(av_frame_alloc());
            if (!scratch) throw std::bad_alloc();
            scratch->format = AV_PIX_FMT_BGRA;
            scratch->width = w;
            scratch->height = h;
            avcheck(av_frame_get_buffer(scratch.get(),64),"aligned BGRA scratch");
        }
        if (serial) capture.prepare(legacy_surface,gpu_timing);
        else textures.initialize([&](auto& slot){ capture.prepare(slot,gpu_timing); });
        std::promise<void> startup;
        auto initialized = startup.get_future();
        writer = std::thread([this,path,w,h,out_w,out_h,start=std::move(startup)]() mutable {
            try {
                encoder = std::make_unique<Codec>(path,w,h,fps,profile,out_w?out_w:w,out_h?out_h:h);
                std::snprintf(stats.encoder,sizeof stats.encoder,"%s",encoder->name());
            } catch (...) {
                start.set_exception(std::current_exception());
                return;
            }
            start.set_value();
            try {
                consume();
            } catch (...) {
                writer_error = std::current_exception();
                failed = true;
                request_stop();
            }
        });
        try {
            initialized.get();
            auto limit = Clock::now()+seconds(1);
            while (!acquire(0,true))
                if (Clock::now() >= limit) throw std::runtime_error("No initial desktop frame");
            last_attempt = epoch = Clock::now();
            if (!serial) processor = std::thread(&Recording::process,this);
            producer = std::thread(&Recording::produce,this);
        } catch (...) {
            request_stop();
            join();
            throw;
        }
    }

    ~Recording() {
        request_stop();
        join();
    }

    void wait_for_capture_end() { capture_done.wait(); }

    void stop(RecorderStats& out) {
        std::call_once(shutdown,[&] {
            auto end = Clock::now();
            if constexpr (std::is_same_v<Schedule,Realtime>)
                stop_us = duration_cast<microseconds>(end-epoch).count();
            request_stop();
            join();
            if (capture_error) end = last_attempt;
            else if (writer_error || processing_error) end = std::min(end,capture_end);
            stats.elapsed_us = duration_cast<microseconds>(end-epoch).count();
            stats.dropped = profile.missed_slots + profile.staging_full +
                            profile.raw_discarded + profile.captured_discarded;
        });
        out = stats;
        if (writer_error) std::rethrow_exception(writer_error);
        if (processing_error) std::rethrow_exception(processing_error);
        if (capture_error) std::rethrow_exception(capture_error);
    }

    std::string report() const {
        std::ostringstream s;
        double seconds = std::max<int64_t>(1,stats.elapsed_us)/1e6;
        s << "pipeline=" << (serial?"serial":mode_name(profile.mode)) << " requested_fps=" << fps
          << " duration_s=" << seconds << " capture_fps=" << stats.captured/seconds
          << " delivered_updates_s=" << (stats.encoded-stats.duplicated)/seconds
          << " capture_timeouts=" << profile.timeouts << " pointer_only=" << profile.pointer_only
          << " no_update_slots=" << profile.idle_slots
          << " encoder_input=" << profile.input_format
          << " duplicate_percent=" << (stats.encoded ? 100.0*stats.duplicated/stats.encoded : 0)
          << " frame_buffers=" << profile.frame_allocations
          << " nv12_buffers=" << (profile.mode==Conversion::bgra ? 0 : profile.frame_allocations)
          << " raw_mean_depth=" << raw.mean_depth() << " raw_peak_depth=" << raw.peak_depth()
          << " processed_mean_depth=" << processed.mean_depth()
          << " processed_peak_depth=" << processed.peak_depth()
          << " discarded_raw=" << profile.raw_discarded
          << " missed_slots=" << profile.missed_slots << " staging_full=" << profile.staging_full
          << " queue_overflows=" << profile.raw_full+profile.processed_full
          << " raw_full=" << profile.raw_full << " processed_full=" << profile.processed_full
          << " discarded_processed=" << profile.captured_discarded
          << " map_retries=" << profile.map_retries << '\n';
        auto writer_ns = profile.submit.total + profile.receive.total + profile.mux.total;
        auto busiest = std::max({profile.capture_service.total,profile.process_service.total,writer_ns});
        s << "frame_budget_ms=" << 1000.0/fps
          << " highest_measured_worker_time="
          << (busiest == writer_ns ? "encoder_mux" :
              busiest == profile.process_service.total ? "processing" : "capture")
          << " capture_ms=" << profile.capture_service.total/1e6
          << " processing_ms=" << profile.process_service.total/1e6
          << " encoder_mux_ms=" << writer_ns/1e6 << '\n';
        profile.print(s);
        return s.str();
    }
};
}
