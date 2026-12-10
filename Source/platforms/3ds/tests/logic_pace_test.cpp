// Host test of the logic pace (runtime/logic_pace.hpp): 30 ticks per second of
// real time, at most four per picture; tick-pace.txt's fixed count and its cap
// with a bounded debt.
#include "../runtime/logic_pace.hpp"
#include "../runtime/scene_scale.hpp"

#include <cassert>
#include <cstdio>

using dusk::native::LogicPace;
using dusk::native::PicturePace;

namespace {

constexpr std::uint64_t kHz = 30000;  // 1000 clock ticks per logic tick
constexpr std::uint64_t kTick = kHz / 30;

// Ticks given to pictures of the given lengths (clock ticks), from a clock at t0.
template <unsigned N>
void run(LogicPace& pace, const std::uint64_t (&lengths)[N], unsigned (&ticks)[N], std::uint64_t t0 = 100000) {
    std::uint64_t now = t0;
    for (unsigned i = 0; i < N; i++) {
        ticks[i] = pace.due(now);
        now += lengths[i];
    }
}

void testDefault() {
    LogicPace pace{.frequency = kHz};
    // Steady pictures of 1.5 ticks: 1 and 2 ticks alternate, 3 ticks per 2 pictures.
    const std::uint64_t steady[8] = {1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500};
    unsigned t[8];
    run(pace, steady, t);
    unsigned sum = 0;
    for (unsigned i = 1; i < 8; i++) sum += t[i];
    assert(t[0] == 1 && sum >= 10 && sum <= 11);
    // One 5-tick picture: the next carries 4 (the cap), the one after the tick left over.
    LogicPace hitch{.frequency = kHz};
    const std::uint64_t one[4] = {kTick, 5 * kTick, kTick, kTick};
    unsigned h[4];
    run(hitch, one, h);
    assert(h[0] == 1 && h[1] == 1 && h[2] == 4 && h[3] == 2);
    // A stall of more than eight ticks is not caught up.
    LogicPace stall{.frequency = kHz};
    const std::uint64_t pause[3] = {kTick, 20 * kTick, kTick};
    unsigned s[3];
    run(stall, pause, s);
    assert(s[2] == 1);
}

void testFixed() {
    LogicPace pace{.frequency = kHz};
    dusk::native::parseLogicPace("fixed=2", pace);
    const std::uint64_t mixed[5] = {100, 9 * kTick, kTick, 3 * kTick, 1};
    unsigned t[5];
    run(pace, mixed, t);
    for (unsigned n : t) assert(n == 2);
    LogicPace bad{.frequency = kHz};
    dusk::native::parseLogicPace("fixed=5 cap=0 debt=x", bad);
    assert(bad.fixed == 0 && bad.cap == LogicPace::maxTicks && bad.debtPictures == ~0u);
}

void testCapDebt() {
    // Pictures of 2.5 ticks with cap=2: the debt grows half a tick a picture;
    // with debt=3 it is dropped after the fourth capped picture in a row.
    LogicPace pace{.frequency = kHz};
    dusk::native::parseLogicPace("cap=2 debt=3", pace);
    assert(pace.cap == 2 && pace.debtPictures == 3);
    const std::uint64_t slow[12] = {2500, 2500, 2500, 2500, 2500, 2500, 2500, 2500, 2500, 2500, 2500, 2500};
    unsigned t[12];
    run(pace, slow, t);
    for (unsigned n : t) assert(n <= 2);
    assert(pace.dropped > 0 && pace.capped > 0);
    // Without a debt limit nothing is dropped (the stale rule still holds).
    LogicPace keep{.frequency = kHz};
    dusk::native::parseLogicPace("cap=2", keep);
    unsigned k[12];
    run(keep, slow, k);
    assert(keep.dropped == 0);
    // A single slow picture with cap=2: the owed ticks are paid by the next
    // pictures (no drop with debt=3), one tick at a time over the quick ones.
    LogicPace once{.frequency = kHz};
    dusk::native::parseLogicPace("cap=2 debt=3", once);
    const std::uint64_t hitch[6] = {kTick, 4 * kTick, kTick, kTick, kTick, kTick};
    unsigned h[6];
    run(once, hitch, h);
    assert(h[2] == 2 && h[3] == 2 && h[4] == 2 && once.dropped == 0);
}

void testPresentationPattern() {
    for (auto rate : {"30", "20", "15"}) {
        PicturePace pace;
        assert(dusk::native::parsePicturePace(rate, pace));
        const unsigned interval = 60 / unsigned(std::atoi(rate));
        std::uint32_t refresh = UINT32_MAX - 5; // Real VBlank counter wraps.
        std::uint64_t tick = 0;
        for (unsigned n = 0; n < 600 / interval; ++n) {
            const auto expected = interval == 2 ? 1 : interval == 4 ? 2 : 1 + n % 2;
            assert(pace.begin(refresh, tick) == expected);
            assert(pace.target(refresh + 1) == refresh + interval);
            pace.presented(refresh + interval, tick + 500 * interval, tick + 250, 500);
            refresh += interval;
            tick += 500 * interval;
        }
        assert(pace.elapsedRefreshes == 600 && pace.accountedTicks == 300 && pace.missedSlots == 0);
    }
    PicturePace invalid;
    assert(!dusk::native::parsePicturePace("20 extra", invalid) && !invalid.enabled());
    std::puts("presentation lock: 30=1, 20=1/2, 15=2 and 300 ticks in 600 refreshes at every rate");
}

void testPresentationHitches() {
    PicturePace pace;
    assert(dusk::native::parsePicturePace("20", pace));
    assert(pace.begin(100, 1000) == 1);
    assert(pace.target(104) == 106);
    pace.presented(106, 4000, 3000, 500);
    assert(pace.begin(106, 4000) == 3); // 2 normal ticks and the missed slot's 1 tick.
    pace.presented(109, 5500, 5200, 500);
    assert(pace.begin(109, 5500) == 2);
    assert(pace.target(400) == 400);
    pace.presented(400, 151000, 151000, 500);
    assert(pace.begin(400, 151000) == 1);
    pace.reset();
    assert(pace.begin(900, 200000) == 1 && pace.target(900) == 903);
}

void testAutomaticPresentationRate() {
    PicturePace pace;
    assert(dusk::native::parsePicturePace("auto", pace));
    std::uint32_t refresh = 0;
    std::uint64_t tick = 0;
    const auto picture = [&](unsigned work) {
        (void)pace.begin(refresh, tick);
        const auto target = pace.target(refresh + work / 500);
        const auto now = tick + (target - refresh) * 500;
        pace.presented(target, now, tick + work, 500);
        refresh = target;
        tick = now;
    };
    for (unsigned n = 0; n < 3; ++n) picture(1550);
    assert(pace.refreshes == 3);
    picture(1550);
    assert(pace.refreshes == 4);
    for (unsigned n = 0; n < 89; ++n) picture(1150);
    assert(pace.refreshes == 4);
    picture(1150);
    assert(pace.refreshes == 3);
    for (unsigned n = 0; n < 90; ++n) picture(650);
    assert(pace.refreshes == 2);
}

void testSceneScale() {
    dusk::native::SceneScale scale;
    for(unsigned n=0;n<7;++n)scale.observe(42);
    scale.observe(30);
    scale.observe(42);
    assert(!scale.reduced);
    for(unsigned n=0;n<7;++n)scale.observe(42);
    assert(scale.reduced);
    for(unsigned n=0;n<89;++n)scale.observe(20);
    scale.observe(26);
    assert(scale.reduced);
    for(unsigned n=0;n<90;++n)scale.observe(20);
    assert(!scale.reduced);
}

}  // namespace

int main() {
    testDefault();
    testFixed();
    testCapDebt();
    testPresentationPattern();
    testPresentationHitches();
    testAutomaticPresentationRate();
    testSceneScale();
    std::printf("logic pace tests passed\n");
    return 0;
}
