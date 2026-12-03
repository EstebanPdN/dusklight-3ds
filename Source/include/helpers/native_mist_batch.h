#ifndef HELPERS_NATIVE_MIST_BATCH_H
#define HELPERS_NATIVE_MIST_BATCH_H

#include "native_weather_quad.h"

#include <array>

namespace dusk::native::mist {

constexpr unsigned capacity = 128;
constexpr unsigned side = 32;
constexpr unsigned fraction = 6;
constexpr std::uint16_t invalid = 0xffff;

inline bool sameColor(GXColor a, GXColor b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

// The palette is immutable and uses the two actual tint curves. A sum is a
// unique index on a monotone RGB curve. Every float transition can be found
// by binary search over positive IEEE binary32 values in [0, 1]. Lookups
// still compare all four emitted bytes before admitting a quad.
constexpr std::array<std::array<unsigned, 3>, 2> tint{{{80, 130, 155}, {120, 140, 165}}};

constexpr unsigned texel(unsigned at) {
    const auto x = at % side, y = at / side;
    return 32 + 64 * ((y / 4) * (side / 4) + x / 4) + 2 * ((y % 4) * 4 + x % 4);
}

constexpr unsigned index(GXColor c, bool lantern) {
    return unsigned(c.r) + c.g + c.b + unsigned(lantern) * (side * side / 2);
}

consteval auto makePalette() {
    std::array<std::uint8_t, 32 + side * side * 4> bti{};
    bti[0] = GX_TF_RGBA8;
    bti[3] = bti[5] = side;
    bti[24] = 1;
    bti[31] = 32;
    for (unsigned lantern = 0; lantern < tint.size(); ++lantern) {
        const auto& rgb = tint[lantern];
        auto insert = [&](std::uint32_t bits) {
            const auto f = std::bit_cast<float>(bits);
            const GXColor c{std::uint8_t(f * float(rgb[0])), std::uint8_t(f * float(rgb[1])),
                            std::uint8_t(f * float(rgb[2])), 255};
            const unsigned slot = texel(index(c, lantern));
            bti[slot] = c.a;
            bti[slot + 1] = c.r;
            bti[slot + 32] = c.g;
            bti[slot + 33] = c.b;
        };
        insert(0);
        for (auto multiplier : rgb) {
            for (unsigned value = 1; value <= multiplier; ++value) {
                std::uint32_t lo = 0, hi = std::bit_cast<std::uint32_t>(1.0f);
                while (lo < hi) {
                    const auto mid = lo + (hi - lo) / 2;
                    if (std::bit_cast<float>(mid) * float(multiplier) < float(value)) lo = mid + 1;
                    else hi = mid;
                }
                insert(lo);
            }
        }
    }
    return bti;
}

inline constexpr auto palette = makePalette();

inline std::uint16_t lookup(GXColor c, bool lantern) {
    const unsigned at = index(c, lantern);
    if (at >= side * side || (at / (side * side / 2) != unsigned(lantern)) || c.a != 255) return invalid;
    const unsigned slot = texel(at);
    return palette[slot] == c.a && palette[slot + 1] == c.r &&
        palette[slot + 32] == c.g && palette[slot + 33] == c.b ? std::uint16_t(at) : invalid;
}

struct Batch {
    unsigned count;
    std::array<NativeWeatherQuad, capacity> quads;
    std::array<GXColor, capacity> colors;
    std::array<std::uint16_t, capacity> selectors;
};

// True after the ordinary worker has copied this batch. A refusal leaves it
// to the caller's original GX submission. The render thread can also fall
// back to those exact runs if the palette draw cannot be prepared.
bool queue(Batch& batch);

} // namespace dusk::native::mist
#endif
