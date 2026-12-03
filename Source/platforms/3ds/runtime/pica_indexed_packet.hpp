#pragma once
#include <cstdint>
#include <cstring>

namespace dusk::native::pica_indexed {
// Citro3D 1.7.1, drawElements.c after C3Di_UpdateContext.
inline constexpr unsigned primitive = 0x25e, restart = 0x25f, indexBuffer = 0x227;
inline constexpr unsigned vertexCount = 0x228, vertexOffset = 0x22a, geoStage = 0x229;
inline constexpr unsigned geoStage2 = 0x253, startDraw = 0x245, drawElements = 0x22f, vertexFunction = 0x231;
inline constexpr unsigned addressWord = 4, countWord = 6, triggerHeader = 17;
constexpr std::uint32_t header(unsigned reg, unsigned mask = 15) { return (mask << 16) | reg; }
inline constexpr std::uint32_t words[]{
    0x300, header(primitive, 2), 1, header(restart),
    0, header(indexBuffer), 0, header(vertexCount), 0, header(vertexOffset),
    0x100, header(geoStage, 2), 0x100, header(geoStage2, 2), 0, header(startDraw, 1),
    1, header(drawElements), 1, header(startDraw, 1), 0, header(geoStage, 2),
    0, header(geoStage2, 2), 1, header(vertexFunction), 0, header(primitive, 8), 0, header(primitive, 8),
};
inline constexpr unsigned count = sizeof(words) / sizeof(words[0]);
inline bool matches(const std::uint32_t* source) {
    return std::memcmp(source, words, 4 * sizeof(*source)) == 0 &&
           source[5] == words[5] && source[7] == words[7] &&
           std::memcmp(source + 8, words + 8, sizeof(words) - 8 * sizeof(*source)) == 0;
}
}
