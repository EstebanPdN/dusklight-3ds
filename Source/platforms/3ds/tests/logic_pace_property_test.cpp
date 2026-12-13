// Property tests of the logic pace and the picture-rate lock (runtime/logic_pace.hpp).
//
// Bugs and invariants they cover (docs/INVARIANTS.md):
// - Alpha 0 ran one logic tick per picture, so the game ran at 47 % of its speed on the console.
//   LogicPace must keep 30 logic ticks per second of real time while pictures are slower.
// - It must never run ahead of real time by more than the tick in progress (the loop waits
//   ahead() before a picture that comes early), never give a picture more than its cap, and drop
//   a stall (loading, HOME) instead of catching it up.
// - PicturePace (picture-rate.txt) must keep two refreshes per logic tick exactly when no slot
//   is missed, and conserve refreshes when slots are missed (up to its debt cap).
//
// Every property is checked over random sequences from fixed seeds; a failure prints the seed,
// the step and the state so it can be replayed.
#include "../runtime/logic_pace.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

using dusk::native::LogicPace;
using dusk::native::PicturePace;

namespace {

struct Random {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return unsigned(next() % n); }
};

int failures = 0;
// Counterexample I-PACE-1 (docs/INVARIANTS.md), fixed 2026-12-03: a picture shorter than one logic
// tick still carried a tick, so the game ran ahead of real time (round 1: 101-102 % game speed in
// light rooms). With wait=0 (the old behaviour) it is still counted here, not failed; with the
// wait the strong form is checked.
unsigned long long aheadPictures = 0, waits = 0;

void fail(const char* what, std::uint64_t seed, unsigned step, long long a, long long b) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE %s seed=%llu step=%u values=%lld %lld\n", what,
                    static_cast<unsigned long long>(seed), step, a, b);
}

constexpr std::uint64_t frequency = 268111856;  // the 3DS system tick
constexpr std::uint64_t period = frequency / 30;

// Pictures between 5 ms and maxMs long; occasionally a stall.
void logicPaceProperties(std::uint64_t seed, unsigned cap, unsigned maxMs, bool stalls, bool wait) {
    Random random{seed * 2654435761u + 1};
    LogicPace pace{};
    pace.frequency = frequency;
    pace.cap = cap;
    pace.waitForTick = wait;
    std::uint64_t now = std::uint64_t(random.next() % (1ull << 40)) + period * 64;
    const std::uint64_t start = now;
    std::uint64_t ticks = 0, sinceStall = now, ticksSinceStall = 0, fastPictures = 0;
    bool capped = false;
    for (unsigned step = 0; step < 4000; ++step) {
        // the loop: wait for the tick when the picture comes early (game_startup.cpp, pacedAt)
        const std::uint64_t hold = pace.ahead(now);
        if (hold > period) fail("waits longer than one tick", seed, step, (long long)hold, (long long)period);
        if (!wait && hold) fail("waits with wait=0", seed, step, (long long)hold, 0);
        if (hold) ++waits;
        now += hold;
        if (wait && pace.ahead(now) != 0) fail("still ahead after the wait", seed, step, (long long)pace.ahead(now), 0);
        const unsigned got = pace.due(now);
        if (got < 1 || got > cap) fail("ticks outside 1..cap", seed, step, got, cap);
        ticks += got;
        ticksSinceStall += got;
        // Never ahead of real time by more than the one tick in progress.
        const std::uint64_t realTicks = (now - sinceStall) / period;
        if (ticksSinceStall > realTicks + 1) {
            if (wait) fail("ahead of real time with the wait (I-PACE-1)", seed, step, (long long)ticksSinceStall, (long long)realTicks + 1);
            else ++aheadPictures;
        }
        // Bounded form: ahead by at most one tick per picture shorter than a tick.
        if (ticksSinceStall > realTicks + 1 + fastPictures) fail("ahead of real time by more than the fast pictures", seed, step, ticksSinceStall, realTicks + 1 + fastPictures);
        std::uint64_t ms;
        if (stalls && random.below(200) == 0) {
            ms = 400 + random.below(3000);  // a load or the HOME menu
            sinceStall = now + ms * (frequency / 1000);
            ticksSinceStall = 0;
            // the first picture after a stall pays one tick: the stall is not caught up
            now += ms * (frequency / 1000);
            const unsigned after = pace.due(now);
            if (after != 1) fail("stall caught up", seed, step, after, 1);
            ticks += after;
            ticksSinceStall = 1;
            sinceStall = now;
            fastPictures = 0;
            ms = 5 + random.below(maxMs - 5);
        } else {
            ms = 5 + random.below(maxMs - 5);
        }
        if (ms * 30 > 1000ull * cap) capped = true;
        if (ms * (frequency / 1000) < period) ++fastPictures;
        now += ms * (frequency / 1000);
    }
    // Behind real time by at most one picture's worth when no picture was slower than the cap.
    if (!capped && !stalls) {
        const std::uint64_t realTicks = (now - start) / period;
        if (ticks + cap + 1 < realTicks) fail("fell behind real time without a capped picture", seed, 0, ticks, realTicks);
    }
}

// The counter of the clock can be anchored again (wrap, a reset) without a burst of ticks.
void logicPaceClockGoesBack(std::uint64_t seed) {
    Random random{seed + 99};
    LogicPace pace{};
    pace.frequency = frequency;
    std::uint64_t now = period * 1000;
    for (unsigned step = 0; step < 500; ++step) {
        const unsigned got = pace.due(now);
        if (got < 1 || got > LogicPace::maxTicks) fail("ticks after the clock went back", seed, step, got, 0);
        if (random.below(50) == 0) now -= random.below(unsigned(period * 20));
        else now += period / 2 + random.below(unsigned(period * 3));
    }
}

// picture-rate.txt: refreshes per tick and conservation.
void picturePaceProperties(std::uint64_t seed, unsigned refreshes, bool misses) {
    Random random{seed * 7919 + 3};
    PicturePace pace{};
    pace.refreshes = refreshes;
    std::uint32_t now = random.next() & 0xffffffffu;  // the refresh counter may wrap
    std::uint64_t tick = 1;
    std::uint64_t ticks = 0, refreshesSeen = 0, lostToCap = 0;
    pace.begin(now, tick);
    pace.reset();
    unsigned pending = 0;  // half + debt carried by the pacer
    for (unsigned step = 0; step < 3000; ++step) {
        const unsigned beforeHalf = pace.half, beforeDebt = pace.debt;
        const unsigned got = pace.begin(now, tick);
        if (got > LogicPace::maxTicks) fail("picture lock: ticks above 4", seed, step, got, 4);
        if (pace.half > 1) fail("picture lock: half tick above one", seed, step, pace.half, 1);
        const unsigned due = refreshes + beforeHalf + beforeDebt;
        // what begin() did not pay stays carried; what is above the 4-tick cap stays as debt
        if (got * 2 + pace.half + pace.debt != due) fail("picture lock: refreshes not conserved in begin", seed, step, got * 2 + pace.half + pace.debt, due);
        ticks += got;
        unsigned elapsed = refreshes;
        if (misses && random.below(8) == 0) elapsed += 1 + random.below(2 * PicturePace::staleRefreshes);
        const unsigned debtBefore = pace.debt;
        now += elapsed;
        tick += 1000;
        pace.presented(now, tick, tick - 10, 4480000);
        if (elapsed > refreshes + PicturePace::staleRefreshes) {
            pending = 0;  // a stall re-anchors on purpose
            if (pace.debt || pace.half) fail("picture lock: stall kept debt", seed, step, pace.debt, pace.half);
            lostToCap = 0;
            ticks = 0;
            refreshesSeen = 0;
            continue;
        }
        refreshesSeen += elapsed;
        if (elapsed > refreshes) {
            const unsigned wanted = debtBefore + elapsed - refreshes;
            if (wanted > pace.debt) lostToCap += wanted - pace.debt;
        }
        if (pace.debt > PicturePace::staleRefreshes) fail("picture lock: debt above its cap", seed, step, pace.debt, PicturePace::staleRefreshes);
        pending = pace.half + pace.debt;
        // Conservation: two refreshes per tick, plus what is carried, plus what the debt cap dropped.
        // Each begin() pays the coming period; a missed slot adds its extra refreshes as debt.
        const std::uint64_t accounted = ticks * 2 + pending + lostToCap;
        const std::uint64_t expected = refreshesSeen;
        if (accounted != expected) {
            fail("picture lock: refreshes not conserved", seed, step, (long long)accounted, (long long)expected);
            return;
        }
    }
    if (!misses && pace.debt != 0) fail("picture lock: debt without a missed slot", seed, 0, pace.debt, 0);
}

// Without misses each mode has its fixed pattern: 30 -> 1, 20 -> 1,2,1,2, 15 -> 2.
void picturePacePattern() {
    for (unsigned refreshes = 2; refreshes <= 4; ++refreshes) {
        PicturePace pace{};
        pace.refreshes = refreshes;
        std::uint32_t now = 0xfffffff0u;
        unsigned total = 0;
        for (unsigned step = 0; step < 600; ++step) {
            const unsigned got = pace.begin(now, step);
            const unsigned expected = refreshes == 2 ? 1 : refreshes == 4 ? 2 : (step % 2 == 0 ? 1 : 2);
            if (got != expected) fail("picture lock: pattern", refreshes, step, got, expected);
            total += got;
            now += refreshes;
            pace.presented(now, step + 1, step, 4480000);
        }
        if (total * 2 != 600 * refreshes) fail("picture lock: two refreshes per tick", refreshes, 600, total * 2, 600 * refreshes);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 400;
    unsigned cases = 0;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        for (unsigned cap = 1; cap <= LogicPace::maxTicks; ++cap) {
            for (const bool wait : {true, false}) {
                logicPaceProperties(seed, cap, 33 * cap, false, wait);   // never slower than the cap
                logicPaceProperties(seed, cap, 300, false, wait);        // slower than the cap
                logicPaceProperties(seed, cap, 140, true, wait);         // with stalls
                cases += 3;
            }
        }
        logicPaceClockGoesBack(seed);
        for (unsigned refreshes = 2; refreshes <= 4; ++refreshes) {
            picturePaceProperties(seed, refreshes, false);
            picturePaceProperties(seed, refreshes, true);
            cases += 2;
        }
        ++cases;
    }
    picturePacePattern();
    {   // tick-pace.txt: wait=0 turns the wait off; anything else keeps it
        LogicPace a{}, b{}, c{};
        dusk::native::parseLogicPace("cap=2 wait=0", a);
        dusk::native::parseLogicPace("wait=1", b);
        dusk::native::parseLogicPace("wait=7 fixed=2", c);
        if (a.waitForTick || a.cap != 2 || !b.waitForTick || !c.waitForTick || c.fixed != 2)
            fail("tick-pace.txt wait= parsing", 0, 0, a.waitForTick, c.waitForTick);
        c.frequency = frequency; c.anchored = true; c.period = period; c.clock = 0;
        if (c.ahead(1) != 0) fail("a fixed pace waits", 0, 0, (long long)c.ahead(1), 0);
    }
    std::printf("logic pace properties: %u random cases, %d counterexamples; %llu waits for the tick; "
                "with wait=0 (old behaviour, I-PACE-1) %llu pictures ahead of real time\n",
                cases, failures, waits, aheadPictures);
    return failures ? 1 : 0;
}
