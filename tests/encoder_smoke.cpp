#include "encoder.hpp"
#include <vector>
#include <iostream>

int main(int argc, char** argv) try {
    if (argc != 2) return 2;
    Profile profile;
    Encoder encoder(argv[1], 320, 180, 60, profile, 320, 180);
    int64_t count = 0;
    constexpr int stride = 320*4 + 64;
    std::vector<uint8_t> pixels(stride*180);
    for (int i = 0; i < 30; ++i) {
        pixels[i*4] = 255;
        Frame frame = encoder.convert(pixels.data(), stride);
        for (int j = 0; j < 2; ++j) {
            frame->pts = 2*i+j;
            encoder.send(frame.get(), count);
        }
    }
    encoder.finish(count);
    std::cout << encoder.name() << " packets=" << count << '\n';
    profile.print(std::cout);
    return count == 60 ? 0 : 1;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
