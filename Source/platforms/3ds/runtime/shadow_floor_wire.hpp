#pragma once
#include <bit>
#include <cstdint>

namespace dusk::native {
// Direct GX floor layout: three position floats, black RGBA8, two texture floats.
// The front end consumes or copies the block before the caller reuses it.
struct ShadowFloorBlock {
    static constexpr unsigned capacity = 60;
    std::uint32_t words[capacity][6];
    unsigned count = 0;

    static std::uint32_t big(std::uint32_t word) {
        if constexpr (std::endian::native == std::endian::little) return __builtin_bswap32(word);
        return word;
    }
    void append(float x, float y, float z, std::uint8_t alpha, float s, float t) {
        auto& vertex = words[count++];
        vertex[0] = big(std::bit_cast<std::uint32_t>(x));
        vertex[1] = big(std::bit_cast<std::uint32_t>(y));
        vertex[2] = big(std::bit_cast<std::uint32_t>(z));
        vertex[3] = big(alpha);
        vertex[4] = big(std::bit_cast<std::uint32_t>(s));
        vertex[5] = big(std::bit_cast<std::uint32_t>(t));
    }
    template<typename Write>
    void flush(Write write) {
        if (count) write(words, count * sizeof(words[0]));
        count = 0;
    }
};
}
