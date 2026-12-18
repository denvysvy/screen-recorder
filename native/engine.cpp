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
char error[512]{};

template<class Action>
int invoke(Action action) noexcept {
    error[0] = 0;
    try {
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
    return invoke([&]{
        if (current) throw std::runtime_error("Recording already active");
        if (!path || !*path || w < 2 || h < 2 || w > 16384 || h > 16384 ||
            w%2 || h%2 || fps < 1 || fps > 240)
            throw std::invalid_argument("Expected even dimensions and 1..240 fps");
        current = new Session(path,x,y,w,h,fps);
    });
}

int recorder_stop(RecorderStats* out) {
    return invoke([&]{
        if (!current || !out) throw std::runtime_error("Missing session or statistics");
        std::unique_ptr<Session> session(current);
        current = nullptr;
        session->stop(*out);
    });
}

const char* recorder_error() { return error; }
