#include "engine.h"
#include "capture.hpp"
#include "encoder.hpp"
#include <mmsystem.h>
#include "session.hpp"

namespace {
struct Precision {
    bool active = timeBeginPeriod(1) == TIMERR_NOERROR;
    ~Precision() { if (active) timeEndPeriod(1); }
};

struct Session : Precision, Recording<Capture> {
    using Recording<Capture>::Recording;
};

// The caller must stop before unloading the DLL. Never join under the loader lock.
Session* current{};
std::mutex lifecycle;
thread_local char error[8192]{};
thread_local std::string report;

template<class Action>
int invoke(Action action) noexcept {
    error[0] = 0;
    try {
        std::lock_guard lock(lifecycle);
        report.clear();
        action();
        return 0;
    } catch (const std::exception& e) {
        std::snprintf(error, sizeof error, "%s", e.what());
    } catch (...) {
        std::snprintf(error, sizeof error, "Unknown recorder failure");
    }
    return 1;
}
}

int recorder_start(const char* path, int x, int y, int w, int h, int fps) {
    return recorder_start_ex(path,x,y,w,h,fps,0,0,0);
}

int recorder_start_ex(const char* path,int x,int y,int w,int h,int fps,
                      int flags,int out_w,int out_h) {
    return invoke([&]{
        if (current) throw std::runtime_error("Recording already active");
        if (!path || !*path || w < 2 || h < 2 || w > 16384 || h > 16384 ||
            w%2 || h%2 || fps < 1 || fps > 240)
            throw std::invalid_argument("Expected even dimensions and 1..240 fps");
        if ((flags & ~3) || ((out_w || out_h) && (out_w < 2 || out_h < 2 ||
            out_w > 16384 || out_h > 16384 || out_w%2 || out_h%2)))
            throw std::invalid_argument("Invalid flags or scaled dimensions");
        current = new Session(path,x,y,w,h,fps,flags&1,flags&2,out_w,out_h);
    });
}

int recorder_stop(RecorderStats* out) {
    return invoke([&]{
        if (!current || !out) throw std::runtime_error("Missing session or statistics");
        std::unique_ptr<Session> session(current);
        current = nullptr;
        try {
            session->stop(*out);
        } catch (...) {
            report = session->report();
            throw;
        }
        report = session->report();
    });
}

const char* recorder_error() { return error; }

const char* recorder_report() { return report.c_str(); }
