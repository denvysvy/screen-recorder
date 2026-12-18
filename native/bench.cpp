#include <algorithm>
#include "engine.h"
#include <iostream>
#include <chrono>
#include <thread>
#include <string>

int main(int argc, char** argv) try {
    if (argc != 8) {
        std::cerr << "bench output.mp4 left top width height fps seconds\n";
        return 2;
    }
    int seconds = std::stoi(argv[7]);
    if (seconds <= 0) return 2;
    if (recorder_start(argv[1], std::stoi(argv[2]), std::stoi(argv[3]),
                       std::stoi(argv[4]), std::stoi(argv[5]), std::stoi(argv[6]))) {
        std::cerr << recorder_error() << '\n';
        return 1;
    }
    auto begin = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    RecorderStats s{};
    int result = recorder_stop(&s);
    double wall = std::chrono::duration<double>(std::chrono::steady_clock::now()-begin).count();
    std::cout << s.encoder << " captured=" << s.captured << " encoded=" << s.encoded
              << " dropped=" << s.dropped << " duplicated=" << s.duplicated
              << " coalesced=" << s.coalesced << " elapsed_us=" << s.elapsed_us
              << " capture/s=" << s.captured*1e6/std::max<int64_t>(1,s.elapsed_us)
              << " encoded/s including drain=" << s.encoded/wall << '\n';
    if (result) std::cerr << recorder_error() << '\n';
    return result;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 2;
}
