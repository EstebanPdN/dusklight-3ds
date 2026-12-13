// Property test of the world mip budget (runtime/world_mip_budget.hpp, the rule
// planWorldMips in gx_texture_pica.cpp runs; protocol item P23, I-MEM-12):
// world mip levels are made only while 1.5 MB of the linear heap stays free
// after the allocation, within their 2 MiB cap.
//
// For 32-bit (the console's std::size_t) and 64-bit widths, on reachable states
// (cacheAllocated <= cacheBudget <= 12 MiB, levels <= outputBytes, the
// resident levels already within the cap):
// 1. exhaustive over a grid of values around every threshold and the ends of
//    the width (13^6 states per width);
// 2. random states from a fixed seed, magnitudes mixed;
// and on every state the verdict must be exact against arithmetic that cannot
// wrap: `fits` exactly when resident + levels <= cap, outputBytes <= room in
// the cache and linearFree - padded(outputBytes) >= floor, where padded is
// the size libctru's linear allocator really takes (linearAlloc =
// linearMemAlign(size,0x80); MemPool::Allocate pads to 128 bytes); otherwise
// `cap` when the first two fail, else `linear`.
// 3. No `fits` state may leave the heap under the floor once the allocation
//    is padded (P54; before it, 1,658 states were up to 127 bytes under).
// 4. Negative control: three planted mutants (the floor checked before the
//    allocation instead of after; the cap refused at equality; the floor
//    checked against the size as asked, the rule before P54) must fail.
// Console-only: fragmentation (an allocation can fail with the floor free;
// planWorldMips then counts refusedAllocation and keeps one level).
#include "../runtime/world_mip_budget.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
namespace budget = dusk::native::world_mip_budget;
using Verdict = budget::Verdict;
using Wide = unsigned __int128;

std::uint64_t state = 0x9e3779b97f4a7c15ull;
std::uint64_t next() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

// What libctru's linear allocator takes for `bytes` (MemPool::Allocate).
Wide padded(Wide bytes) { return (bytes + 127) / 128 * 128; }
// The rule in arithmetic that cannot wrap.
Verdict oracle(Wide resident, Wide levels, Wide output, Wide cacheBudget, Wide cacheAllocated, Wide linearFree) {
    if (resident + levels > budget::byteCap || output > cacheBudget - cacheAllocated) return Verdict::cap;
    if (linearFree < padded(output) + budget::linearFloor) return Verdict::linear;
    return Verdict::fits;
}

// Planted mutants: the old shape of a wrong rule each.
template <class Size>
Verdict floorBeforeAllocation(Size r, Size l, Size o, Size b, Size a, Size f) {
    if (r + l > Size(budget::byteCap) || o > b - a) return Verdict::cap;
    if (f < Size(budget::linearFloor)) return Verdict::linear;
    return Verdict::fits;
}
template <class Size>
Verdict capAtEquality(Size r, Size l, Size o, Size b, Size a, Size f) {
    if (r + l >= Size(budget::byteCap) || o > b - a) return Verdict::cap;
    if (f < ((o + 127) & ~Size(127)) + Size(budget::linearFloor)) return Verdict::linear;
    return Verdict::fits;
}
// The rule before P54: the floor against the size as asked, not as allocated.
template <class Size>
Verdict unpaddedFloor(Size r, Size l, Size o, Size b, Size a, Size f) {
    if (r + l > Size(budget::byteCap) || o > b - a) return Verdict::cap;
    if (f < o + Size(budget::linearFloor)) return Verdict::linear;
    return Verdict::fits;
}

const char* name(Verdict v) { return v == Verdict::fits ? "fits" : v == Verdict::cap ? "cap" : "linear"; }

struct Tally { unsigned long long states{}, bad{}, roundedUnder{}, outside{}; };
// configureGxTextureCache refuses a cache budget over 12 MiB; under it the
// floor sum outputBytes + linearFloor cannot wrap (outputBytes <= budget).
constexpr unsigned long long maxCacheBudget = 12ull * 1024 * 1024;

template <class Size, class Rule>
void check(Rule rule, Size r, Size l, Size o, Size b, Size a, Size f, Tally& t, const char* label, bool print, const char* where,
           std::uint64_t seed) {
    // Reachable states only.
    if (a > b || l > o || r > Size(budget::byteCap)) return;
    const Verdict got = rule(r, l, o, b, a, f);
    const Verdict want = oracle(r, l, o, b, a, f);
    if (b > maxCacheBudget) { t.outside += got != want; return; }
    ++t.states;
    if (got != want) {
        if (print && ++t.bad <= 8)
            std::printf("COUNTEREXAMPLE %s %s width=%u seed=%llu resident=%llu levels=%llu output=%llu budget=%llu allocated=%llu linear_free=%llu: %s, want %s\n",
                        label, where, unsigned(sizeof(Size) * 8), static_cast<unsigned long long>(seed), static_cast<unsigned long long>(r),
                        static_cast<unsigned long long>(l), static_cast<unsigned long long>(o), static_cast<unsigned long long>(b),
                        static_cast<unsigned long long>(a), static_cast<unsigned long long>(f), name(got), name(want));
        else if (!print) ++t.bad;
    }
    // Under the floor once libctru pads the allocation (P54).
    if (got == Verdict::fits && Wide(f) < padded(o) + budget::linearFloor) {
        ++t.roundedUnder;
        if (print && t.roundedUnder <= 4)
            std::printf("COUNTEREXAMPLE %s under the floor after padding: width=%u output=%llu linear_free=%llu (%llu bytes taken)\n", label,
                        unsigned(sizeof(Size) * 8), static_cast<unsigned long long>(o), static_cast<unsigned long long>(f),
                        static_cast<unsigned long long>(padded(o)));
    }
}

template <class Size>
std::vector<Size> grid() {
    const Size max = Size(~Size(0));
    const Size cap = Size(budget::byteCap), floor = Size(budget::linearFloor);
    return {0, 1, 127, cap - 1, cap, cap + 1, floor - 1, floor, floor + 1, floor + cap, Size(4u << 20), Size(max - 1), max};
}

// Exhaustive grid plus random states, for one rule at one width.
template <class Size, class Rule>
Tally sweep(Rule rule, const char* label, bool print, unsigned long long randomStates, std::uint64_t seed) {
    Tally t;
    const auto g = grid<Size>();
    for (Size r : g) for (Size l : g) for (Size o : g) for (Size b : g) for (Size a : g) for (Size f : g)
        check<Size>(rule, r, l, o, b, a, f, t, label, print, "grid", 0);
    state = seed;
    const Size max = Size(~Size(0));
    auto value = [&]() -> Size {
        const unsigned shape = next() % 4;
        const std::uint64_t raw = next();
        if (shape == 0) return Size(raw % (4u << 20));                       // texture-sized
        if (shape == 1) return Size(budget::linearFloor + raw % 4096) - 2048; // near the floor
        if (shape == 2) return Size(budget::byteCap + raw % 4096) - 2048;     // near the cap
        return Size(raw & max);                                               // anything
    };
    for (unsigned long long n = 0; n < randomStates; ++n) {
        const Size b = Size(next() % 8 ? next() % (maxCacheBudget + 1) : std::uint64_t(value())), a = Size(next() % 2 ? 0 : (b ? next() % (std::uint64_t(b) + 1) : 0));
        const Size o = value(), l = Size(o ? next() % (std::uint64_t(o) + 1) : 0);
        const Size r = Size(next() % (budget::byteCap + 1));
        check<Size>(rule, r, l, o, b, a, value(), t, label, print, "random", seed);
    }
    return t;
}
}  // namespace

int main(int argc, char** argv) {
    const unsigned long long randomStates = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 2000000ull;
    const std::uint64_t seed = 0x5eed2023ull;
    const Tally t32 = sweep<std::uint32_t>(budget::judge<std::uint32_t>, "judge", true, randomStates, seed);
    const Tally t64 = sweep<std::uint64_t>(budget::judge<std::uint64_t>, "judge", true, randomStates, seed + 1);
    // Negative control: each planted mutant must disagree with the rule.
    const Tally m1 = sweep<std::uint32_t>(floorBeforeAllocation<std::uint32_t>, "mutant-floor-before", false, randomStates / 10, seed);
    const Tally m2 = sweep<std::uint32_t>(capAtEquality<std::uint32_t>, "mutant-cap-at-equality", false, randomStates / 10, seed);
    // The rule before P54, at both widths and with the full random count: the
    // states it lets under the floor once padded.
    Tally m3 = sweep<std::uint32_t>(unpaddedFloor<std::uint32_t>, "mutant-unpadded-floor", false, randomStates, seed);
    const Tally m3wide = sweep<std::uint64_t>(unpaddedFloor<std::uint64_t>, "mutant-unpadded-floor", false, randomStates, seed + 1);
    m3.bad += m3wide.bad; m3.roundedUnder += m3wide.roundedUnder;
    const bool controls = m1.bad && m2.bad && m3.bad && m3.roundedUnder;
    if (!controls)
        std::printf("COUNTEREXAMPLE negative control: a planted mutant passed (floor-before %llu, cap-at-equality %llu, unpadded-floor %llu disagreements, %llu under the floor)\n",
                    m1.bad, m2.bad, m3.bad, m3.roundedUnder);
    std::printf("outside the domain (cache budget over 12 MiB, refused by configureGxTextureCache): %llu states where the floor sum wraps\n",
                t32.outside + t64.outside);
    const unsigned long long under = t32.roundedUnder + t64.roundedUnder;
    const bool pass = !t32.bad && !t64.bad && !under && controls;
    std::printf("world-mip-budget: %llu states (32-bit %llu, 64-bit %llu; grid 13^6 and %llu random each, seed=%llu), %llu counterexamples, "
                "%llu fitting states under the 1.5 MB floor once libctru pads the allocation to 128 bytes; "
                "negative control: floor-before-allocation %llu and cap-at-equality %llu disagreements, the rule before P54 (unpadded floor) "
                "%llu disagreements and %llu fitting states under the floor; %s\n",
                t32.states + t64.states, t32.states, t64.states, randomStates, static_cast<unsigned long long>(seed), t32.bad + t64.bad, under,
                m1.bad, m2.bad, m3.bad, m3.roundedUnder, pass ? "pass" : "FAIL");
    return pass ? 0 : 1;
}
