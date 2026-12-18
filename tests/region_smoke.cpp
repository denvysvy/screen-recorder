#include "region.hpp"
#include <climits>
#include <iostream>

int main() {
    using namespace desktop;
    constexpr Rect internal{0,0,1920,1080};
    constexpr Rect external{-2560,-360,0,1080};
    static_assert(even_extent(1309) == 1308 && even_extent(743) == 742);
    static_assert(even_extent(1308) == 1308 && even_extent(2) == 2);
    constexpr auto w = even_extent(1309), h = even_extent(743);
    const auto edge = locate(external, -1309, 337, w, h);
    if (!edge || edge->x != 1251 || edge->y != 697 ||
        locate(external, -1307, 337, w, h) || locate(external, -1309, 339, w, h))
        return 1;
    const auto full = locate(internal,0,0,1920,1080);
    const auto crop = locate(external,-1920,0,1920,1080);
    if (!full || full->x || full->y || !crop || crop->x != 640 || crop->y != 360 ||
        locate(internal,-1920,0,1920,1080) || locate(external,0,0,1920,1080) ||
        locate(internal,-1,0,1920,1080) || locate(external,-1,0,1920,1080) ||
        locate(internal,0,1,1920,1080) || locate(internal,INT_MAX,0,1920,1080) ||
        locate(internal,0,INT_MAX,1920,1080)) {
        std::cerr << "Incorrect physical monitor containment or local offset\n";
        return 1;
    }
}
