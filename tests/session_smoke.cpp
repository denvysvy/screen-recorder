#include "session.hpp"
#include <iostream>
#include <vector>

struct Desktop {
    std::vector<uint8_t> pixels;
    int calls{};
    Desktop(int, int, int w, int h) : pixels(w*h*4) {}
    template<class Callback>
    void grab(unsigned, Callback callback) {
        ++calls;
        if (calls == 5) throw std::runtime_error("device lost");
        if (calls == 1 || calls == 3) callback(pixels.data(), 320*4, calls);
    }
};

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    Recording<Desktop> test(argv[1],0,0,320,180,60);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    RecorderStats stats{};
    try {
        test.stop(stats);
        return 1;
    } catch (const std::runtime_error& e) {
        if (std::string(e.what()) != "device lost") throw;
    }
    std::cout << stats.captured << " captures, " << stats.encoded
              << " packets, " << stats.duplicated << " duplicates\n";
    return stats.captured != 2 || stats.coalesced != 2 ||
           stats.encoded != 4 + stats.dropped || stats.duplicated != stats.encoded - 2;
}
