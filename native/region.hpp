#pragma once
#include <cstdint>
#include <optional>

namespace desktop {
// NV12 needs even extents. Never expand a crop beyond the requested pixels.
constexpr int even_extent(int pixels) {
    return pixels - pixels % 2;
}

struct Rect {
    int64_t left, top, right, bottom;
};

struct Offset {
    unsigned x, y;
};

inline std::optional<Offset> locate(Rect output, int x, int y, int width, int height) {
    if (width <= 0 || height <= 0 || x < output.left || y < output.top ||
        int64_t(x) + width > output.right || int64_t(y) + height > output.bottom)
        return std::nullopt;
    return Offset{static_cast<unsigned>(x - output.left), static_cast<unsigned>(y - output.top)};
}
}
