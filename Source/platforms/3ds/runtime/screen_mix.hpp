#pragma once
// The per-word mix of the retained screens' fingerprint (J2DScreen.cpp
// nativeMix and nativeMixBytes). No game types, so
// tests/screen_mix_property_test.cpp checks the code the game runs.
//
// A menu mixes about 100,000 words a picture, and a multiplying mix cost 13 ms
// of it, so each step is four ARM instructions, two of them taking a rotated
// operand, and no multiply:
//     eor t, word, b ; add a, t, a, ror #27 ; eor t, word, a ; add b, t, b, ror #19
// Each lane adds the other xored with the word, so the lanes are coupled
// through carries. The three-instruction variants tried (b adds a, a alone)
// kept rare cancelling patterns of 2 or 4 bits; this one showed none.
//
// Counterexample found 2026-12-03 (protocol item P36): the first mix had two
// independent linear lanes (a rotated left 5 then added, b rotated left 13
// then xored). Bit x of word i and bit x+20 of word i+4 flipped in opposite
// directions cancel in both (4x5 = 4x13 = 20 mod 32), and with rotations
// alone any bit and the same bit 32 words later always cancel: a stale screen
// replays. The property test flips every pair of bits within 40 and 64 words.
#include <cstdint>

namespace dusk::native::screen_mix {

inline constexpr std::uint32_t startA = 2166136261u;
inline constexpr std::uint32_t startB = 0x9e3779b9u;

inline void word(std::uint32_t& a, std::uint32_t& b, std::uint32_t w) {
    a = ((a << 5) | (a >> 27)) + (w ^ b);
    b = ((b << 13) | (b >> 19)) + (w ^ a);
}

}  // namespace dusk::native::screen_mix
