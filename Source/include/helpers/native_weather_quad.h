#ifndef HELPERS_NATIVE_WEATHER_QUAD_H
#define HELPERS_NATIVE_WEATHER_QUAD_H

#include <bit>
#include <cstdint>
#include <dolphin/gx.h>
#include <dolphin/mtx.h>

// Payload of a GX_QUADS vertex list with direct XYZ/F32, RGBA8 and ST/S16.
// GXBegin still owns VAT, primitive assembly, and any pending state writes.
struct NativeWeatherQuad {
    template <class Point>
    void set(const Point (&corners)[4], GXColor color) {
        const auto rgba = colorWord(color);
        for (unsigned i = 0; i < 4; ++i) {
            setCorner(i, corners[i].x, corners[i].y, corners[i].z, rgba);
        }
    }

    template <class Point>
    void setTranslated(const Point (&corners)[4], GXColor color, const Vec& offset) {
        const auto rgba = colorWord(color);
        for (unsigned i = 0; i < 4; ++i) {
            setCorner(i, corners[i].x + offset.x, corners[i].y + offset.y, corners[i].z + offset.z, rgba);
        }
    }

private:
    struct Vertex {
        std::uint32_t x, y, z, rgba, st;
    };
    Vertex vertices[4];

    static constexpr std::uint32_t wire(std::uint32_t word) {
        if constexpr (std::endian::native == std::endian::little) {
            return __builtin_bswap32(word);
        }
        return word;
    }

    static std::uint32_t colorWord(GXColor color) {
        return wire((std::uint32_t(color.r) << 24) | (std::uint32_t(color.g) << 16) |
                    (std::uint32_t(color.b) << 8) | color.a);
    }

    void setCorner(unsigned i, float x, float y, float z, std::uint32_t rgba) {
        constexpr std::uint32_t uv[] = {0, 0x00ff0000, 0x00ff00ff, 0x000000ff};
        vertices[i] = {wire(std::bit_cast<std::uint32_t>(x)), wire(std::bit_cast<std::uint32_t>(y)),
                       wire(std::bit_cast<std::uint32_t>(z)), rgba, wire(uv[i])};
    }
};

static_assert(sizeof(NativeWeatherQuad) == 4 * 20);

#endif
