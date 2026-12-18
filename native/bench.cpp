#include <algorithm>
#include "engine.h"
#include "usage.hpp"
#include <iostream>
#include <chrono>
#include <thread>
#include <string>

int main(int argc, char** argv) try {
    if (argc != 8 && argc != 9 && argc != 11) {
        std::cerr << "bench output.mp4 left top width height fps seconds [serial|v2|cpu|bgra|gpu] [out_width out_height]\n";
        return 2;
    }
    int seconds = std::stoi(argv[7]);
    if (seconds <= 0) return 2;
    std::string mode = argc > 8 ? argv[8] : "v2";
    int flags = mode=="serial" ? REC_SERIAL : mode=="cpu" ? REC_CPU : mode=="gpu" ? REC_GPU :
                mode=="bgra" ? REC_BGRA : mode=="v2" ? 0 : -1;
    if (flags<0) return 2;
    Usage usage;
    if (recorder_start_ex(argv[1], std::stoi(argv[2]), std::stoi(argv[3]),
                       std::stoi(argv[4]), std::stoi(argv[5]), std::stoi(argv[6]),
                       flags | REC_TIMESTAMPS, argc==11 ? std::stoi(argv[9]) : 0,
                       argc==11 ? std::stoi(argv[10]) : 0)) {
        std::cerr << recorder_error() << '\n';
        return 1;
    }
    usage.begin();
    auto begin = std::chrono::steady_clock::now();
    for (int i=1;i<seconds;++i) {
        std::this_thread::sleep_until(begin+std::chrono::seconds(i));
        usage.sample();
    }
    std::this_thread::sleep_until(begin+std::chrono::seconds(seconds));
    RecorderStats s{};
    int result = recorder_stop(&s);
    double wall = std::chrono::duration<double>(std::chrono::steady_clock::now()-begin).count();
    usage.print();
    std::cout << s.encoder << " captured=" << s.captured << " encoded=" << s.encoded
              << " dropped=" << s.dropped << " duplicated=" << s.duplicated
              << " coalesced=" << s.coalesced << " elapsed_us=" << s.elapsed_us
              << " encoded_fps_including_drain=" << s.encoded/wall
              << " wall_s=" << wall << '\n' << recorder_report();
    if (result) std::cerr << recorder_error() << '\n';
    return result;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 2;
}
