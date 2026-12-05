// Property test of the retained screens' fingerprint mix (runtime/screen_mix.hpp,
// protocol.md item P36): changing the words a screen reads must change its
// fingerprint, so a changed screen is never replayed from an old recording.
//
// 1. Every pair of bits within 40 words (and within 64 words for fewer bases)
//    is flipped, on bases of zeros, ones, sparse and random words: the two
//    running words never come back equal.
// 2. Random flips of 3 and 4 bits within 8 words: never equal.
// 3. Negative control: the first mix (two independent rotate lanes, 5 add and
//    13 xor) must fail check 1, which shows the check finds the bug it names.
//
// Not a proof: a 64-bit state over more than 64 bits of input has collisions.
// The claim is that no change of 2 bits (or 3-4 bits nearby) is among them.
// Fixed seeds; a counterexample prints COUNTEREXAMPLE with its seed and bits.
#include "../runtime/screen_mix.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace {

using u32 = std::uint32_t;
namespace mix = dusk::native::screen_mix;

u32 state = 1;
u32 next() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

struct Pair {
    u32 a, b;
    bool operator==(const Pair& o) const { return a == o.a && b == o.b; }
};

void oldWord(u32& a, u32& b, u32 w) {
    a = ((a << 5) | (a >> 27)) + w;
    b = ((b << 13) | (b >> 19)) ^ w;
}

template <bool Old>
Pair run(const u32* words, int count) {
    u32 a = mix::startA, b = mix::startB;
    for (int i = 0; i < count; ++i) {
        if (Old) oldWord(a, b, words[i]);
        else mix::word(a, b, words[i]);
    }
    return {a, b};
}

void base(u32* words, int count, int kind) {
    for (int i = 0; i < count; ++i) {
        const u32 r = next();
        words[i] = kind == 0 ? 0u : kind == 1 ? ~0u : kind == 2 ? (r & 0x01010101u) : kind == 3 ? (r & 0xffu) : r;
    }
}

// Flips every pair of bits of count words; returns the cancelling pairs.
template <bool Old>
long long pairs(int count, int bases, u32 seed, long long& tried, bool print) {
    long long found = 0;
    u32 words[64], changed[64];
    for (int n = 0; n < bases; ++n) {
        state = seed + u32(n) * 0x9e3779b9u;
        if (state == 0) state = 1;
        base(words, count, n % 5);
        const Pair reference = run<Old>(words, count);
        const int bits = count * 32;
        for (int p = 0; p < bits; ++p) {
            for (int q = p + 1; q < bits; ++q) {
                for (int i = 0; i < count; ++i) changed[i] = words[i];
                changed[p / 32] ^= 1u << (p % 32);
                changed[q / 32] ^= 1u << (q % 32);
                ++tried;
                if (run<Old>(changed, count) == reference) {
                    if (print && ++found <= 10)
                        std::printf("COUNTEREXAMPLE seed=%u base=%d words=%d: bit %d of word %d and bit %d of word %d cancel\n",
                                    seed, n, count, p % 32, p / 32, q % 32, q / 32);
                    else if (!print) ++found;
                }
            }
        }
    }
    return found;
}

long long nearby(long long trials, u32 seed, long long& tried) {
    long long found = 0;
    state = seed;
    u32 words[8], changed[8];
    for (long long t = 0; t < trials; ++t) {
        base(words, 8, (t & 1) ? 4 : int(t / 2 % 4));
        for (int i = 0; i < 8; ++i) changed[i] = words[i];
        const int flips = 3 + int(t >> 1 & 1);
        for (int k = 0; k < flips; ++k) {
            const u32 p = next() % 256;
            changed[p / 32] ^= 1u << (p % 32);
        }
        bool same = true;
        for (int i = 0; i < 8; ++i) same = same && changed[i] == words[i];
        if (same) continue;
        ++tried;
        if (run<false>(changed, 8) == run<false>(words, 8) && ++found <= 10)
            std::printf("COUNTEREXAMPLE seed=%u trial=%lld: %d flipped bits within 8 words cancel\n", seed, t, flips);
    }
    return found;
}

}  // namespace

int main(int argc, char** argv) {
    const int bases = argc > 1 ? std::atoi(argv[1]) : 10;
    long long tried40 = 0, tried64 = 0, triedNear = 0, triedOld = 0;
    const long long found40 = pairs<false>(40, bases, 0x5eed0001u, tried40, true);
    const long long found64 = pairs<false>(64, bases > 2 ? bases / 3 : 1, 0xc0ffee11u, tried64, true);
    const long long foundNear = nearby(2000000LL * bases / 10, 0x0dd5eedu, triedNear);
    const long long foundOld = pairs<true>(40, 1, 0x5eed0001u, triedOld, false);
    const bool controlOk = foundOld > 0;
    if (!controlOk) std::printf("COUNTEREXAMPLE negative control: the old two-lane mix showed no cancelling pair\n");
    const long long failures = found40 + found64 + foundNear + (controlOk ? 0 : 1);
    std::printf("screen mix property: pairs within 40 words=%lld, within 64 words=%lld, 3-4 bit flips=%lld, "
                "old mix cancelling pairs (control)=%lld of %lld, failures=%lld\n",
                tried40, tried64, triedNear, foundOld, triedOld, failures);
    return failures ? 1 : 0;
}
