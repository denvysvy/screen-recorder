#pragma once
#include "profile.hpp"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

// Storage is owned by the session and outlives every queue and worker.
template<class T, size_t N>
class Pool {
    struct Slot {
        std::atomic<bool> used{};
        T value{};
    };
    struct Return {
        Slot* slot{};
        void operator()(T*) const noexcept { slot->used.store(false, std::memory_order_release); }
    };
    std::array<Slot,N> slots{};
    size_t cursor{}; // single acquiring thread; any thread can release
public:
    using Lease = std::unique_ptr<T,Return>;
    Lease take() {
        for (size_t i=0; i<N; ++i) {
            auto& slot = slots[cursor];
            cursor = (cursor+1)%N;
            if (!slot.used.exchange(true, std::memory_order_acquire))
                return Lease(&slot.value,Return{&slot});
        }
        return {};
    }
    template<class Init> void initialize(Init init) {
        for (auto& slot : slots) init(slot.value);
    }
};

enum class Push { accepted, replaced, ignored, closed };

template<class T, size_t N>
class Channel {
    static_assert(N >= 2);
    struct Entry {
        T item;
        Metric::Clock::time_point queued;
    };
    std::array<std::optional<Entry>,N> slots;
    size_t head{}, size{};
    uint64_t offers{}, occupancy{}, peak{};
    bool closed{};
    std::mutex mutex;
    std::condition_variable ready;
public:
    // Read only after joining workers. Sample depth immediately after each offer.
    double mean_depth() const { return offers ? double(occupancy)/offers : 0; }
    uint64_t peak_depth() const { return peak; }

    // Preserve the head (including PTS zero). An empty timing sample must
    // never evict a real update. Returning replaced counts only real losses.
    Push push(T item) {
        Push result = Push::accepted;
        {
            std::lock_guard lock(mutex);
            if (closed) return Push::closed;
            auto depth = std::min(N,size+1);
            ++offers;
            occupancy += depth;
            peak = std::max<uint64_t>(peak,depth);
            if (size == N) {
                if (!item.frame) return Push::ignored;
                auto& tail = slots[(head+N-1)%N];
                result = tail->item.frame ? Push::replaced : Push::ignored;
                --size;
            }
            slots[(head+size)%N].emplace(Entry{std::move(item),Metric::Clock::now()});
            ++size;
        }
        ready.notify_one();
        return result;
    }

    std::optional<T> pop(Metric& wait, Metric& latency) {
        std::unique_lock lock(mutex);
        if (!size && !closed) {
            Metric::Timer timer{wait};
            ready.wait(lock,[&]{return size || closed;});
        }
        if (!size) return {};
        auto& slot = slots[head];
        latency.since(slot->queued);
        std::optional<T> item(std::move(slot->item));
        slot.reset();
        head = (head+1)%N;
        --size;
        return item;
    }

    void close() {
        {
            std::lock_guard lock(mutex);
            closed = true;
        }
        ready.notify_all();
    }
};
