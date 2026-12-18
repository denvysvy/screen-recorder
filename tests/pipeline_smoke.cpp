#include "session.hpp"
#include <iostream>
#include <barrier>
#include <set>

static void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

static void buffers() {
    Metric wait, latency;
    Pool<int,3> pool;
    using Item = Sample<Pool<int,3>::Lease>;
    Channel<Item,2> q;
    auto first = pool.take(), second = pool.take(), third = pool.take();
    require(first && second && third && !pool.take(),"pool capacity");
    auto* recycled = second.get();
    require(q.push({0,std::move(first)}) == Push::accepted,"first");
    q.push({1,std::move(second)});
    require(q.push({2,{}}) == Push::ignored,"timeout eviction");
    require(q.push({3,std::move(third)}) == Push::replaced,"overflow");
    auto returned = pool.take();
    require(returned.get()==recycled,"evicted texture lease not released");
    returned.reset();
    q.close();
    require(q.pop(wait,latency)->tick==0 && q.pop(wait,latency)->tick==3,"FIFO under pressure");
    require(!q.pop(wait,latency) && q.push({4,{}})==Push::closed,"drain after close");

    std::set<int*> addresses;
    for (int i=0;i<100000;++i) {
        auto slot = pool.take();
        require(bool(slot),"leaked slot");
        addresses.insert(slot.get());
    }
    require(addresses.size()==3,"pool grew");
    Channel<Item,2> sync;
    std::barrier handoff(2);
    std::atomic<bool> valid{true};
    std::thread consumer([&]{
        for (int i=0;i<500;++i) {
            auto item = sync.pop(wait,latency);
            if (!item || *item->frame != i) valid = false;
            handoff.arrive_and_wait();
        }
        if (sync.pop(wait,latency)) valid = false;
    });
    for (int i=0;i<500;++i) {
        auto slot = pool.take();
        *slot = i;
        sync.push({i,std::move(slot)});
        handoff.arrive_and_wait();
    }
    sync.close();
    consumer.join();
    require(valid && latency.count==502,"handoff");
    Metric histogram;
    for (int i=1;i<=100;++i) histogram.add(i);
    require(histogram.count==100 && histogram.total==5050 && histogram.peak==100 &&
            histogram.p95()==95,"histogram");
}

struct Desktop {
    using Surface = uint8_t;
    Desktop(int,int,int,int,int) {}
    void prepare(Surface&,bool) {}
    template<class Send>
    void grab(Surface&,unsigned,Profile&,bool,Send send) { send(1); }
    template<class Convert>
    void read(Surface& slot,Profile&,bool,Convert convert) { convert(&slot,1); }
};

// Hold the next deadline until cancellation. No real clock is involved.
struct Paused {
    std::atomic<bool> cancelled{};
    void cancel() { cancelled = true; cancelled.notify_all(); }
    Clock::time_point wait_until(Clock::time_point deadline) {
        cancelled.wait(false);
        return deadline;
    }
};

struct Stub {
    static inline std::atomic<int> alive{}, flushed{};
    bool fail;
    Stub(const char* mode,int,int,int,Profile&,int,int) : fail(std::string(mode)=="fail") {
        if (std::string(mode)=="init") throw std::runtime_error("init error");
        ++alive;
    }
    ~Stub() { --alive; }
    const char* name() { return "synthetic"; }
    void convert_into(Frame& f,const uint8_t*,int) {
        f.reset(av_frame_alloc());
        if (!f) throw std::bad_alloc();
    }
    void send(AVFrame* f,int64_t& count) {
        if (fail) throw std::runtime_error("encode error");
        require(f->pts==count,"nonmonotonic PTS");
        ++count;
    }
    void finish(int64_t&) { ++flushed; }
};

// Pin the first asynchronous read until four deadlines have passed. All
// three staging leases are then in use, regardless of worker scheduling.
struct Pressure : Paused {
    static inline std::latch full{1};
    int wake{};
    Clock::time_point wait_until(Clock::time_point deadline) {
        if (++wake == 5) {
            full.count_down();
            return Paused::wait_until(deadline);
        }
        return deadline;
    }
};

struct SlowRead : Desktop {
    using Desktop::Desktop;
    int reads{};
    template<class Convert>
    void read(Surface& slot,Profile& profile,bool serial,Convert convert) {
        if (++reads == 2) Pressure::full.wait();
        Desktop::read(slot,profile,serial,convert);
    }
};

static void pressure() {
    Recording<SlowRead,Pressure,Stub> test("ok",0,0,2,2,60);
    Pressure::full.wait();
    RecorderStats s{};
    test.stop(s);
    require(s.captured==4 && s.encoded==5 && s.dropped==1 && s.duplicated==1 &&
            test.report().find("staging_full=1 ")!=std::string::npos,"staging pressure and tail PTS");
}

static void sessions() {
    using Test = Recording<Desktop,Paused,Stub>;
    for (int i=0;i<50;++i) {
        Test test("ok",0,0,2,2,60,i%2==0);
        std::barrier gate(2);
        RecorderStats a{},b{};
        std::thread other([&]{gate.arrive_and_wait(); test.stop(a);});
        gate.arrive_and_wait();
        test.stop(b);
        other.join();
        require(a.encoded==1 && b.encoded==1 && a.captured==1 && a.dropped==0 &&
                a.duplicated==0 && Stub::flushed==i+1,"concurrent shutdown");
    }
    for (auto mode : {"init","fail"}) {
        std::string message;
        try {
            Test test(mode,0,0,2,2,60);
            test.wait_for_capture_end();
            RecorderStats s{};
            test.stop(s);
        } catch (const std::runtime_error& e) { message=e.what(); }
        require(message==(std::string(mode)=="init"?"init error":"encode error"),"failure propagation");
    }
    require(Stub::alive==0 && Stub::flushed==50,"codec lifetime");
}

int main() try {
    buffers();
    sessions();
    pressure();
    std::cout << "pool, queue, handoff, profiling, repeated/concurrent stop and failures passed\n";
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
