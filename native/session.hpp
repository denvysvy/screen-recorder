#pragma once
#include "engine.h"
#include "encoder.hpp"
#include <algorithm>
#include <mutex>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono;

struct Sample {
    int64_t tick;
    Frame frame;
};

template<class Capture>
class Recording {
    Capture capture;
    Encoder encoder;
    int fps;
    Clock::time_point epoch;
    RecorderStats stats{};
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<Sample> queue;
    std::atomic<bool> stopping{};
    bool done = false;
    int64_t last_tick = 0;
    std::exception_ptr capture_error, writer_error;
    std::thread producer, writer;

    Frame read(unsigned timeout) {
        Frame result;
        capture.grab(timeout, [&](auto data, int pitch, unsigned count) {
            ++stats.captured;
            if (count > 1) stats.coalesced += count - 1;
            result = encoder.convert(data, pitch);
        });
        return result;
    }

    void produce() noexcept {
        try {
            int64_t next = 1;
            while (!stopping) {
                std::this_thread::sleep_until(epoch + nanoseconds(next*1000000000LL/fps));
                if (stopping) break;
                auto us = duration_cast<microseconds>(Clock::now()-epoch).count();
                auto tick = std::max<int64_t>(next, (us*fps+500000)/1000000);
                stats.dropped += tick-next;
                next = tick+1;
                auto frame = read(0);
                last_tick = tick;
                {
                    std::lock_guard lock(mutex);
                    if (queue.size() >= 4) {
                        if (!frame) continue;
                        // Keep the first frame and the most recent desktop state.
                        if (queue.back().frame) ++stats.dropped;
                        queue.pop_back();
                    }
                    queue.push_back({tick, std::move(frame)});
                }
                ready.notify_one();
            }
        } catch (...) {
            capture_error = std::current_exception();
        }
        {
            std::lock_guard lock(mutex);
            done = true;
        }
        ready.notify_one();
    }

    void consume() noexcept {
        try {
            Frame last;
            int64_t pts = 0;
            for (;;) {
                std::unique_lock lock(mutex);
                ready.wait(lock, [&]{ return done || !queue.empty(); });
                if (queue.empty()) break;
                auto item = std::move(queue.front());
                queue.pop_front();
                lock.unlock();
                while (pts <= item.tick) {
                    if (pts == item.tick && item.frame) last = std::move(item.frame);
                    else ++stats.duplicated;
                    last->pts = pts++;
                    encoder.send(last.get(), stats.encoded);
                }
            }
            // A full queue may have suppressed the final static samples.
            while (pts <= last_tick) {
                last->pts = pts++;
                ++stats.duplicated;
                encoder.send(last.get(), stats.encoded);
            }
            encoder.finish(stats.encoded);
        } catch (...) {
            writer_error = std::current_exception();
            stopping = true;
        }
    }

public:
    Recording(const char* path, int x, int y, int w, int h, int rate)
        : capture(x,y,w,h), encoder(path,w,h,rate), fps(rate) {
        std::snprintf(stats.encoder, sizeof stats.encoder, "%s", encoder.name());
        auto limit = Clock::now()+seconds(1);
        Frame first;
        while (!first && Clock::now() < limit) first = read(50);
        if (!first) throw std::runtime_error("No initial desktop frame");
        queue.push_back({0,std::move(first)});
        epoch = Clock::now();
        producer = std::thread(&Recording::produce, this);
        try {
            writer = std::thread(&Recording::consume, this);
        } catch (...) {
            stopping = true;
            producer.join();
            throw;
        }
    }

    ~Recording() {
        stopping = true;
        if (producer.joinable()) producer.join();
        if (writer.joinable()) writer.join();
    }

    void stop(RecorderStats& out) {
        auto end = Clock::now();
        stopping = true;
        producer.join();
        writer.join();
        stats.elapsed_us = duration_cast<microseconds>(end-epoch).count();
        out = stats;
        if (writer_error) std::rethrow_exception(writer_error);
        if (capture_error) std::rethrow_exception(capture_error);
    }
};

}
