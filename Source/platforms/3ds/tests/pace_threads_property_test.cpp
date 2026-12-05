// Property tests of the picture pace, the curtain hold and the worker rests
// (docs/INVARIANTS.md, protocol item P22). Built and run by
// Tools/3ds/test_pace_threads.py, which first copies the production
// statements this file runs out of the sources (pace_threads_extracted.hpp,
// pace_threads_rests.inc): a statement that changes or disappears fails the
// runner, and a statement that changes meaning fails a property here.
//
// Rows:
//   I-PACE-7   exhaustive: tick roles and presentation frames of every picture
//              sequence of up to 6 pictures of 1-4 ticks, with and without
//              draw-every-tick.txt;
//   I-PACE-8   exhaustive model of the collision set over the tick schedule:
//              no pass meets a collider of a deleted actor; with the scene
//              logic once per picture (tick-logic-off.txt) it does, unless
//              fopAc_Delete removes the actor's colliders;
//   I-PACE-10  the picture loop around a transition (fixed seeds): one tick per
//              warming picture, the reset before the first visible tick, and
//              no catch-up ticks after it;
//   I-LOAD-12  CurtainLoadHold and CurtainWarmup (scene_transition.hpp) against
//              an oracle that keeps the whole history (fixed seeds);
//   I-THR-10   measured_dump.hpp with the worker's rest machine (gx_worker_ctru.cpp
//              text): a burst measurement never shares a picture with a rest
//              or a trial; the still phase never rests;
//   I-THR-20   every interleaving of the SD writer's "running" record with a
//              final record (exhaustive over a step model of the protocol),
//              and the real session_record.hpp with the other thread's path
//              injected at each of its Io calls, plus every order of final
//              records; the code before P39 is the negative control.
//
// A failure prints a COUNTEREXAMPLE line with its seed and exits 1. A known,
// documented counterexample is printed as KNOWN and counted, not failed.
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "pace_threads_extracted.hpp"
#include "logic_pace.hpp"
#include "scene_transition.hpp"
#include "measured_dump.hpp"
#include "session_record.hpp"

namespace {
struct Random {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return unsigned(next() % n); }
};
int failures = 0;
unsigned long long cases = 0, known = 0;
void fail(const char* row, const char* what, std::uint64_t seed, unsigned step, long long a, long long b) {
    if (++failures <= 30)
        std::printf("COUNTEREXAMPLE %s %s seed=%llu step=%u values=%lld %lld\n", row, what,
                    static_cast<unsigned long long>(seed), step, a, b);
}
}

// ---- stand-ins the production statements and measured_dump.hpp call --------
extern "C" void OSReport(const char*, ...) {}
#ifndef SYSCLOCK_ARM11
#define SYSCLOCK_ARM11 268111856ULL
#endif
namespace dusk::game_clock { unsigned resets = 0; void reset() { ++resets; } }
namespace dusk::native {
void flagNextFrameTelemetry(std::uint8_t) {}
void platformSetGpuDiagnostics(bool, bool) {}
bool gxWorkerDrawing() { return true; }
}
extern "C" volatile std::uint32_t duskGxOwnerTiming = 0;
extern "C" void duskGxOwnerTimesTake(std::uint32_t*, std::uint16_t*, std::uint32_t*, std::uint16_t*) {}

// The worker's rest machine, verbatim (gx_worker_ctru.cpp), against a queue
// stand-in that keeps the counters the machine reads.
namespace dusk::native {
namespace restfake {
using Mode = dusk::native::gxworker::Mode;
struct Counters { std::uint64_t queued{}, drawnByWorker{}; };
struct FakeQueue {
    Mode mode_{Mode::threaded};
    bool accepting{true};
    Counters c{};
    Mode mode() const { return mode_; }
    void accept(bool on) { accepting = on && mode_ != Mode::off; }
    const Counters& counters() const { return c; }
};
using Queue = FakeQueue;
FakeQueue theQueue;
FakeQueue& queue() { return theQueue; }
}
bool threadRunning = true;
#define gxworker restfake
#include "pace_threads_rests.inc"
#undef gxworker
}

// ======================= I-PACE-7 ==========================================
namespace pace7 {
// The production statements, with the loop's variables as parameters.
void pictureFrames(unsigned previousTicks, unsigned ticks, bool drawEveryTick, float& duskNativePaintTicks,
                   float& duskNativeDrawTicks) { PT_PICTURE_FRAMES }
void tickRoles(unsigned tick, unsigned ticks, bool drawEveryTick, bool& duskNativeTickPaint, bool& duskNativeTickDraw) {
    PT_TICK_ROLES
}
// One sequence: pictures[i] ticks each. fpcM_Management (f_pc_manager.cpp,
// its shape is held by the source gate): a painting tick paints with
// set_presentation_frames(paint ticks) and advances the fader once inside the
// painter; a tick that does not paint advances the fader itself; a drawing
// tick enters the lists with set_presentation_frames(draw ticks).
void sequence(const unsigned* pictures, unsigned count, bool drawEveryTick, std::uint64_t id) {
    unsigned previousTicks = 1;  // game_startup.cpp: unsigned previousTicks=1;
    float paintFramesSum = 0, drawFramesSum = 0;
    unsigned ticksSum = 0, faderAdvances = 0;
    for (unsigned p = 0; p < count; ++p) {
        const unsigned ticks = pictures[p];
        float paintTicks = 0, drawTicks = 0;
        pictureFrames(previousTicks, ticks, drawEveryTick, paintTicks, drawTicks);
        unsigned paints = 0, draws = 0, firstPaint = ~0u, lastDraw = ~0u;
        for (unsigned tick = 0; tick < ticks; ++tick) {
            bool paint = false, draw = false;
            tickRoles(tick, ticks, drawEveryTick, paint, draw);
            if (paint) { ++paints; firstPaint = tick; paintFramesSum += paintTicks; }
            ++faderAdvances;  // painter's control() or the skipped paint's advance()
            if (draw) { ++draws; lastDraw = tick; drawFramesSum += drawTicks; }
        }
        ++cases;
        if (paints != 1 || firstPaint != 0) fail("I-PACE-7", "not exactly one painting tick, the first", id, p, paints, firstPaint);
        if (!drawEveryTick && (draws != 1 || lastDraw != ticks - 1)) fail("I-PACE-7", "not exactly one drawing tick, the last", id, p, draws, lastDraw);
        if (drawEveryTick && draws != ticks) fail("I-PACE-7", "draw-every-tick: a tick without lists", id, p, draws, ticks);
        // The paint shows the previous picture's lists: it stands for the ticks between the two paints.
        if (p && paintTicks != float(previousTicks)) fail("I-PACE-7", "paint frames differ from the ticks since the last paint", id, p, (long long)paintTicks, previousTicks);
        ticksSum += ticks;
        previousTicks = ticks;  // game_startup.cpp: previousTicks=ticks;
    }
    // Over the run, draw-time animations advance by the ticks run, the paints
    // by the ticks run before the last picture (plus the first paint's 1), and
    // the fader once per tick.
    if (drawFramesSum != float(ticksSum)) fail("I-PACE-7", "draw frames != ticks", id, count, (long long)drawFramesSum, ticksSum);
    if (paintFramesSum != float(1 + ticksSum - pictures[count - 1])) fail("I-PACE-7", "paint frames != ticks shown", id, count, (long long)paintFramesSum, ticksSum);
    if (faderAdvances != ticksSum) fail("I-PACE-7", "fader advances != ticks", id, count, faderAdvances, ticksSum);
}
void run() {
    unsigned pictures[6];
    for (unsigned length = 1; length <= 6; ++length) {
        unsigned total = 1;
        for (unsigned i = 0; i < length; ++i) total *= 4;
        for (unsigned code = 0; code < total; ++code) {
            unsigned c = code;
            for (unsigned i = 0; i < length; ++i) { pictures[i] = 1 + c % 4; c /= 4; }
            for (int every = 0; every < 2; ++every) sequence(pictures, length, every, code * 16 + length * 2 + unsigned(every));
        }
    }
}
}

// ======================= I-PACE-8 ==========================================
namespace pace8 {
// Actors register colliders while they execute (cCcS::Set); the pass
// (dCcS::Move in dScnPly_DrawLogicBefore) visits and clears them; deletions
// (fpcDt_Handler) come before the executes of a tick. A collider of an actor
// deleted after its registration and before the pass is stale: the pass would
// call through freed memory (console Alpha 7, zone 57).
struct Result { unsigned stale{}, passes{}, ticks{}, logicRuns{}; };
// schedule: per tick, the bit set of actors deleted at its start (0-3 actors);
// a deleted actor is created again at once (a spawner): it registers again.
Result run(const std::vector<unsigned>& ticksPerPicture, const std::vector<unsigned>& deletions, bool drawEveryTick,
           bool tickLogic, bool removeOnDelete, bool sceneDraws) {
    Result r;
    struct Entry { unsigned actor, generation; };
    std::vector<Entry> set;
    unsigned generation[3]{};
    unsigned t = 0;
    for (unsigned ticks : ticksPerPicture) {
        for (unsigned tick = 0; tick < ticks; ++tick, ++t) {
            ++r.ticks;
            bool paint = false, draw = false;
            pace7::tickRoles(tick, ticks, drawEveryTick, paint, draw);
            const unsigned del = deletions[t % deletions.size()];
            for (unsigned a = 0; a < 3; ++a) if (del >> a & 1) {
                ++generation[a];  // fopAc_Delete; nativeRemoveColliders when on
                if (removeOnDelete) std::erase_if(set, [&](const Entry& e) { return e.actor == a; });
            }
            for (unsigned a = 0; a < 3; ++a) set.push_back({a, generation[a]});  // execute: cCcS::Set
            // f_pc_manager.cpp: a drawing tick runs dScnPly_Draw (when the scene
            // draws at all); a tick that does not draw runs dScnPly_LogicOnlyDraw.
            const bool pass = sceneDraws && (draw || tickLogic);
            if (pass) {
                ++r.logicRuns; ++r.passes;
                for (const auto& e : set) r.stale += e.generation != generation[e.actor];
                set.clear();
            }
        }
    }
    return r;
}
void runAll() {
    // Exhaustive: 1-3 pictures of 1-4 ticks, every deletion pattern of three
    // actors over a 2-tick cycle, every switch.
    unsigned staleOld = 0;
    for (unsigned pictures = 1; pictures <= 3; ++pictures) {
        unsigned total = 1;
        for (unsigned i = 0; i < pictures; ++i) total *= 4;
        for (unsigned code = 0; code < total; ++code) {
            std::vector<unsigned> tpp;
            unsigned c = code;
            for (unsigned i = 0; i < pictures; ++i) { tpp.push_back(1 + c % 4); c /= 4; }
            for (unsigned d = 0; d < 64; ++d) {
                const std::vector<unsigned> deletions{d & 7, d >> 3};
                for (unsigned flags = 0; flags < 16; ++flags) {
                    const bool every = flags & 1, logic = flags & 2, remove = flags & 4, draws = flags & 8;
                    const auto r = run(tpp, deletions, every, logic, remove, draws);
                    ++cases;
                    // Shipped: tick logic on (default), the scene draws.
                    if (logic && draws && r.logicRuns != r.ticks) fail("I-PACE-8", "scene logic not once per tick", code, d, r.logicRuns, r.ticks);
                    if (logic && r.stale) fail("I-PACE-8", "stale collider with the logic on every tick", code, d, r.stale, flags);
                    if (remove && r.stale) fail("I-PACE-8", "stale collider although deletion removes them", code, d, r.stale, flags);
                    if (!logic && !remove && draws) staleOld += r.stale;
                }
            }
        }
    }
    // Sensitivity: the old order (tick-logic-off.txt, no removal) must show the Alpha 7 bug.
    if (!staleOld) fail("I-PACE-8", "model cannot reproduce the Alpha 7 stale collider", 0, 0, 0, 0);
    std::printf("I-PACE-8 model: the Alpha 7 order (logic once per picture, no removal) meets %u stale colliders over the same domain\n", staleOld);
}
}

// ======================= I-PACE-10 and I-LOAD-12 ===========================
namespace transition {
using dusk::native::CurtainLoadHold;
using dusk::native::CurtainWarmup;
using dusk::native::LogicPace;
using dusk::native::PicturePace;
constexpr std::uint64_t frequency = SYSCLOCK_ARM11;
constexpr std::uint64_t msTicks = frequency / 1000;

// The loop's statements around the tick choice, in the loop's order.
struct Loop {
    LogicPace& logicPace;
    PicturePace& picturePace;
    bool player{}, held{}, warming{}, realSpeed{true}, resetTiming{};
    std::uint32_t refreshCounter{};
    std::uint64_t now{};
    const void* daPy_getPlayerActorClass() const { return player ? this : nullptr; }
    bool transitionHeld() const { return held; }
    bool transitionWarming() const { return warming; }
    std::uint32_t C3D_FrameCounter(int) const { return refreshCounter; }
    std::uint64_t gxProfileTick() const { return now; }
    std::uint64_t pacedAt() const { return now; }  // the wait itself is I-PACE-1 (logic_pace_property_test.cpp)
    void reportPicturePace() {}
    unsigned picture() {
        PT_LOCK_PICTURE
        PT_TIMING_RESET
        PT_LOCK_END
        PT_TICK_CHOICE
        return ticks;
    }
};

// Oracle of the loading hold: the full history of one hold.
struct Observation { std::uint64_t t; unsigned creates; int dvd; bool player; };
CurtainLoadHold::Release oracle(std::uint64_t start, const std::vector<Observation>& history) {
    const auto& last = history.back();
    // the last observation that made progress
    unsigned least = ~0u; int dvd = -1; std::uint64_t progress = start;
    for (const auto& o : history) {
        if (o.creates < least || o.dvd != dvd) progress = o.t;
        least = std::min(least, o.creates); dvd = o.dvd;
    }
    const auto ms = [](std::uint64_t ticks) { return float(ticks * 1000.0 / double(frequency)); };
    if (last.creates == 0 && last.dvd == 0 && last.player) return CurtainLoadHold::Release::ready;
    if (ms(last.t - start) >= 10000.0f) return CurtainLoadHold::Release::timeout;
    if (last.dvd == 0 && ms(last.t - progress) >= 1000.0f) return CurtainLoadHold::Release::stalled;
    return CurtainLoadHold::Release::hold;
}

void loadHold(std::uint64_t seed) {
    Random random{seed * 0x9E3779B97F4A7C15ull + 5};
    CurtainLoadHold hold{frequency};
    std::uint64_t t = random.next() % (1ull << 40);
    hold.begin(t);  // the first call begins the hold and observes at the same time
    bool first = true;
    std::vector<Observation> history;
    unsigned creates = random.below(40);
    int dvd = int(random.below(4));
    const unsigned style = random.below(4);  // 0 loads finish, 1 spawner stuck, 2 DVD stuck, 3 no player
    for (unsigned step = 0; step < 2000; ++step) {
        // a call per tick of the overlap: 33 ms apart, sometimes a long picture
        if (!first) t += (random.below(10) ? 33 : 100 + random.below(900)) * msTicks;
        first = false;
        if (style == 0) { if (creates && random.below(3) == 0) --creates; if (dvd && random.below(5) == 0) --dvd; }
        if (style == 1) { if (random.below(4) == 0) creates = 2 + random.below(3); if (dvd && random.below(5) == 0) --dvd; }
        if (style == 2) { if (creates && random.below(3) == 0) --creates; }
        if (style == 3 && creates && random.below(3) == 0) --creates;
        if (style != 2 && dvd && random.below(5) == 0) --dvd;
        const bool player = style != 3;
        history.push_back({t, creates, dvd, player});
        const auto got = hold.observe(t, creates, dvd, player);
        const auto want = oracle(hold.start, history);
        ++cases;
        if (got != want) { fail("I-LOAD-12", "hold decision differs from the history oracle", seed, step, int(got), int(want)); return; }
        // The bound: released at the latest on the first call 10 s after the hold began.
        if (got == CurtainLoadHold::Release::hold && hold.ms(t - hold.start) >= 10000.0f)
            fail("I-LOAD-12", "held past 10 s", seed, step, (long long)hold.ms(t - hold.start), 10000);
        // Never released while work is pending, unless stalled without DVD work or timed out.
        if (got != CurtainLoadHold::Release::hold && got != CurtainLoadHold::Release::timeout && dvd != 0)
            fail("I-LOAD-12", "released with DVD work before 10 s", seed, step, dvd, int(got));
        if (got != CurtainLoadHold::Release::hold) return;
    }
    fail("I-LOAD-12", "never released", seed, 0, 0, 0);
}

// One transition through the loop: pictures before, the hold, the warm-up and
// the first visible pictures. scene_transition.cpp's glue: warming starts on
// the release when the fader is opaque; sceneTransitionPictureEnd returns
// warmingStarted on the warm-up's first picture, released when ready() or
// expired() on a later one (the source gate holds those statements).
void throughTransition(std::uint64_t seed) {
    Random random{seed * 31337 + 11};
    LogicPace logicPace{};
    logicPace.frequency = frequency;
    PicturePace picturePace{};
    picturePace.refreshes = random.below(3) ? 0 : 2 + random.below(3);  // picture-rate.txt
    Loop loop{logicPace, picturePace};
    loop.player = true;
    loop.realSpeed = random.below(8) != 0;
    loop.now = (random.next() % (1ull << 36)) + frequency;
    const bool curtain = random.below(6) != 0;
    enum class State { idle, loading, warming } state = State::idle;
    CurtainWarmup warmup;
    std::uint64_t warmStart = 0;
    unsigned warmPictures = 0, step = 0, resetsAtRelease = 0;
    bool released = false, afterRelease = false;
    const unsigned holdPictures = random.below(40);
    for (; step < 400; ++step) {
        loop.held = state != State::idle;
        loop.warming = state == State::warming;
        const unsigned resetsBefore = dusk::game_clock::resets;
        const bool resetPending = loop.resetTiming;
        const unsigned ticks = loop.picture();
        ++cases;
        if (ticks < 1 || ticks > LogicPace::maxTicks) fail("I-PACE-10", "ticks outside 1..4", seed, step, ticks, 0);
        if (state == State::warming && ticks != 1) fail("I-PACE-10", "a warming picture carries more than one tick", seed, step, ticks, 1);
        if (afterRelease) {
            // The first visible picture: the clock was reset before its ticks,
            // and it carries the ticks of an ordinary picture, no catch-up.
            if (!resetPending || dusk::game_clock::resets != resetsBefore + 1) fail("I-PACE-10", "no reset before the fade-in's first tick", seed, step, resetPending, dusk::game_clock::resets - resetsBefore);
            const unsigned ordinary = picturePace.enabled() ? std::min(picturePace.refreshes / 2, LogicPace::maxTicks) : 1;
            if (loop.realSpeed && ticks > std::max(1u, ordinary)) fail("I-PACE-10", "catch-up ticks after the curtain", seed, step, ticks, ordinary);
            ++resetsAtRelease;
            afterRelease = false;
            break;
        }
        // the picture's ticks; the overlap's request runs inside one of them
        if (state == State::idle && step >= 3 && !released) state = State::loading;
        if (state == State::loading && step >= 3 + holdPictures) {
            if (curtain) { state = State::warming; warmup = {}; warmStart = loop.now; warmPictures = 0; }
            else { state = State::idle; released = true; }
        }
        // picture time: warm-up pictures are the expensive ones
        const unsigned pictureMs = state == State::warming ? 20 + random.below(200) : 17 + random.below(60);
        loop.now += pictureMs * msTicks;
        loop.refreshCounter += std::max(1u, pictureMs / 17);
        if (picturePace.enabled() && loop.player && !loop.held) picturePace.presented(loop.refreshCounter, loop.now, loop.now, frequency / 60);
        // sceneTransitionPictureEnd
        if (state == State::warming) {
            ++warmPictures;
            warmup.observe(random.below(4) != 0, random.below(3) != 0, float(pictureMs));
            const float elapsed = float((loop.now - warmStart) * 1000.0 / double(frequency));
            if (warmup.pictures > 1 && (warmup.ready() || warmup.expired(elapsed))) {
                if (warmPictures > 45) fail("I-LOAD-12", "warming past 45 pictures", seed, step, warmPictures, 45);
                if (elapsed - float(pictureMs) >= 4000.0f && warmPictures > 2) fail("I-LOAD-12", "warming past the first picture end after 4 s", seed, step, (long long)elapsed, warmPictures);
                state = State::idle; released = true; loop.resetTiming = true; afterRelease = true;
            } else if (warmPictures >= 45 || (warmPictures >= 2 && elapsed >= 4000.0f)) {
                fail("I-LOAD-12", "warming not ended at its bound", seed, step, warmPictures, (long long)elapsed);
            }
        } else if (released && !curtain && state == State::idle) {
            break;  // no curtain: the original reveal, nothing to check
        }
    }
    if (curtain && !resetsAtRelease) fail("I-PACE-10", "transition never revealed", seed, step, 0, 0);
}

// Sensitivity: without the reset, a short warm-up is caught up on the first visible picture.
unsigned catchUpWithoutReset() {
    LogicPace pace{};
    pace.frequency = frequency;
    std::uint64_t now = frequency * 100;
    (void)pace.due(now);
    now += 130 * msTicks;  // three warm pictures of ~43 ms ran one tick each, outside due()
    return pace.due(now);
}

// After a reset the paces give an ordinary picture's ticks, whatever they carried (exhaustive).
void afterReset() {
    for (unsigned refreshes = 1; refreshes <= 8; ++refreshes)
        for (unsigned half = 0; half <= 1; ++half)
            for (unsigned debt = 0; debt <= PicturePace::staleRefreshes; ++debt) {
                PicturePace p{};
                p.refreshes = refreshes; p.half = half; p.debt = debt; p.anchored = true;
                p.reset();
                const unsigned got = p.begin(12345, 1);
                ++cases;
                if (got != std::min(refreshes / 2, LogicPace::maxTicks)) fail("I-PACE-10", "picture lock carries debt across the reset", refreshes, half * 100 + debt, got, refreshes / 2);
            }
    for (unsigned gap = 0; gap < 2000; gap += 7) {
        LogicPace pace{};
        pace.frequency = frequency;
        std::uint64_t now = frequency * 50;
        (void)pace.due(now);
        now += gap * msTicks;
        pace.reset();
        ++cases;
        if (pace.due(now) != 1) fail("I-PACE-10", "logic pace carries ticks across the reset", gap, 0, 0, 1);
    }
}
}

// ======================= I-THR-10 ==========================================
namespace thr10 {
using namespace dusk::native;
unsigned long long restPictures_ = 0, burstPictures_ = 0, dumpRested_ = 0, bursts_ = 0;
// One run: pictures with random worker shares, measurement requests (the
// automatic test and measure-at.txt: request()), dumps (advance with a dump
// asked for), the still phase (wantGxWorker(on, true)) and abandoned
// measurements, in the loop's order: gxWorkerPictureEnd, request,
// advance (game_startup.cpp), then the automatic test (dev_console.cpp).
void run(std::uint64_t seed, bool measuredRests) {
    Random random{seed * 0x2545F4914F6CDD1Dull + 17};
    // fresh state
    measured::state = {};
    measured::compareCount = measured::compareAt = 0;
    restfake::theQueue = {};
    setGxWorkerMeasuredRests(measuredRests);
    wantGxWorker(true, false);
    resting = false; trial = false; restPictures = lowPictures = probePictures = restLength = 0;
    picturesQueued = picturesByWorker = 0; quietPictures = quietLength = 0; withWorker = {}; resting_ = {};
    holdGxWorkerTrials(false);
    bool dumpAsked = false, still = false;
    unsigned lowRun = 0, restsSeen = 0, burstPictures = 0, dumpPicturesRested = 0;
    for (unsigned step = 0; step < 6000; ++step) {
        // a picture: the worker draws a low share in long runs (the mixer)
        if (lowRun == 0 && random.below(40) == 0) lowRun = 20 + random.below(200);
        const unsigned queued = 16 + random.below(200);
        const unsigned byWorker = lowRun ? random.below(queued / 3 + 1) : queued / 2 + random.below(queued / 2 + 1);
        if (lowRun) --lowRun;
        if (restfake::theQueue.accepting) { restfake::theQueue.c.queued += queued; restfake::theQueue.c.drawnByWorker += byWorker; }
        const bool restingBefore = gxWorkerResting();
        const bool activeBefore = measured::active();
        const bool burst = activeBefore && !measured::state.forDump;
        gxWorkerPictureEnd(1000 + random.below(4000) * (restfake::theQueue.accepting ? 2 : 1), 20 + random.below(300));
        restsSeen += gxWorkerResting();
        ++cases;
        if (burst) {
            ++burstPictures;
            if (restingBefore || gxWorkerResting()) fail("I-THR-10", "a burst measurement shares a picture with a rest or trial", seed, step, restingBefore, gxWorkerResting());
        }
        if (still && gxWorkerResting()) fail("I-THR-10", "the still phase rests", seed, step, resting, trial);
        if (still && !restfake::theQueue.accepting) fail("I-THR-10", "the still phase does not queue", seed, step, 0, 0);
        // requests (measure-at.txt / the automatic test)
        if (random.below(30) == 0) {
            const bool wasIdle = measured::state.stage == measured::Stage::idle;
            const bool restNow = gxWorkerResting();
            const bool taken = measured::request({4 + random.below(8), random.below(2) ? 0u : 6u, 2, random.below(4) == 0, 0}, "seed");
            if (taken && (restNow || !wasIdle)) fail("I-THR-10", "request taken while resting or measuring", seed, step, restNow, wasIdle);
            bursts_ += taken;
            if (!taken && wasIdle && !restNow) fail("I-THR-10", "request refused with nothing in the way", seed, step, 0, 0);
        }
        if (!dumpAsked && random.below(400) == 0) dumpAsked = true;
        FrameTelemetryInput picture{};
        picture.frame = step + 1;
        if (measured::active() && measured::state.forDump) dumpPicturesRested += gxWorkerResting();
        if (measured::advance(picture, 0, dumpAsked)) { measured::finish(); dumpAsked = false; }
        // the automatic test: the still phase and zones that end
        if (random.below(500) == 0) { still = !still; wantGxWorker(true, still); }
        if (random.below(700) == 0) measured::abandon();
        if (!measured::active() && measured::state.stage != measured::Stage::ready && trialsHeld)
            fail("I-THR-10", "trials still held after the measurement ended", seed, step, 0, 0);
    }
    restPictures_ += restsSeen; burstPictures_ += burstPictures; dumpRested_ += dumpPicturesRested;
}
}

// ======================= I-THR-20 ==========================================
namespace thr20 {
// The SD writer (gpuCanaryWriteSessionRecord) and a final path
// (gpuCanarySessionFatal, the hang record, gpuCanarySessionEnd) on two cores,
// in time steps of 1 ms. Exhaustive over the final path's start relative to
// the writer's and over which thread acts first inside a step.
//
// shipped (runtime/session_record.hpp, transliterated statement by
// statement): writer: lock (blocking); if a "running" record waits and the
// session is not final, write it (one FS call of `writeMs`; the record lands
// at its end) and, if a final record was published meanwhile, write that
// again (another FS call); unlock. Final path: claim the session (the final
// flag); publish its text; try the lock up to `tries` times, sleeping 1 ms
// after each failure (finalWaitTries: 300); write the final record (lands at
// once); unlock if taken.
//
// old (negative control, the code before P39): the same without the
// published text and the writer's second write. A write that outlasts the
// bounded wait lands after the final record (P22 counterexample).
unsigned long long unsafeShipped = 0, unsafeOld = 0;
bool simulate(unsigned writeMs, unsigned tries, unsigned offset, bool finalFirst, bool shipped) {
    bool locked = false, final = false, ready = false, fowns = false;
    int record = 0;  // last landed: 1 running, 2 final
    int wpc = 0, wleft = 0, fpc = 0, ftries = 0;
    for (unsigned time = 0; time < 6 * (writeMs + tries + offset + 8); ++time) {
        for (int turn = 0; turn < 2; ++turn) {
            const bool finalTurn = (turn == 0) == finalFirst;
            if (!finalTurn) {
                switch (wpc) {
                case 0: if (!locked) { locked = true; wpc = 1; } break;
                case 1: if (!final) { wleft = int(writeMs); wpc = 2; } else wpc = 5; break;
                case 2: if (--wleft == 0) { record = 1; wpc = shipped ? 3 : 5; } break;  // old: unlock next
                case 3: if (ready) { wleft = int(writeMs); wpc = 4; } else wpc = 5; break;
                case 4: if (--wleft == 0) { record = 2; wpc = 5; } break;
                case 5: locked = false; wpc = 6; break;
                }
            } else if (time >= offset) {
                switch (fpc) {
                case 0: final = true; fpc = shipped ? 1 : 2; break;  // old: no published text
                case 1: ready = true; fpc = 2; break;
                case 2: if (!locked) { locked = true; fowns = true; fpc = 3; } else if (++ftries >= int(tries)) fpc = 3; break;
                case 3: record = 2; fpc = 4; break;
                case 4: if (fowns) locked = false; fpc = 5; break;
                }
            }
        }
        if (wpc == 6 && fpc == 5) break;
    }
    if (wpc != 6 || fpc != 5) fail("I-THR-20", "step model did not finish", writeMs, tries, offset, finalFirst);
    return record != 2;
}

// The real Records (runtime/session_record.hpp) on one host thread with a
// simulated session lock and SD slot. The other thread's whole path runs
// inside one of this thread's Io calls ("injected"): a final path inside the
// writer's lock, before its write or while the write is in flight (the FS
// call outlasting the bounded wait), or the writer between a final path's
// claim and its wait. Sequences of up to three final records (fatal error,
// GPU hang, clean end) in every order, with running writes between them.
struct Sim {
    bool locked = false;
    int owner = -1;  // 0 writer, 1 final path
    int thread = 0;  // the thread making the current Io call
    std::vector<std::string> landed;
    int events = 0, hookAt = -1;
    void (*hook)(Sim&, void*) = nullptr;
    void* hookArg = nullptr;
    unsigned sleeps = 0;
    void point() {
        if (thread == 0 && events++ == hookAt && hook) {
            thread = 1;
            hook(*this, hookArg);
            thread = 0;
        }
    }
};
struct SimIo {
    Sim* sim = nullptr;
    bool tryLock() const {
        sim->point();
        if (sim->locked) return false;
        sim->locked = true;
        sim->owner = sim->thread;
        return true;
    }
    void lock() const {
        sim->point();
        if (sim->locked) fail("I-THR-20", "simulated lock would block forever", 0, 0, sim->owner, sim->thread);
        sim->locked = true;
        sim->owner = sim->thread;
    }
    void unlock() const {
        sim->point();
        if (!sim->locked || sim->owner != sim->thread) fail("I-THR-20", "unlock of a lock not held", 0, 0, sim->owner, sim->thread);
        sim->locked = false;
        sim->owner = -1;
    }
    void sleepMs() const { ++sim->sleeps; }
    void write(const char* text) const {
        sim->point();  // the FS call starts
        sim->point();  // in flight
        sim->landed.emplace_back(text);
    }
};
using Shipped = dusk::native::session_record::Records<SimIo>;

// The code before P39 (gpu_canary_ctru.cpp), the negative control.
struct Old {
    SimIo io;
    std::atomic<bool> sessionFinal{false};
    void finalSessionWrite(const char* record) {
        bool locked = false;
        for (unsigned n = 0; n < dusk::native::session_record::finalWaitTries && !(locked = io.tryLock()); ++n) io.sleepMs();
        io.write(record);
        if (locked) io.unlock();
    }
    bool finish(int kind, const char* record) {
        if (kind == 0) {  // gpuCanarySessionFatal
            if (sessionFinal.exchange(true, std::memory_order_acq_rel)) return false;
        } else {          // the hang record, gpuCanarySessionEnd
            sessionFinal.store(true, std::memory_order_release);
        }
        finalSessionWrite(record);
        return true;
    }
    void writeRunning(char* pending) {
        io.lock();
        if (pending[0] && !sessionFinal.load(std::memory_order_acquire)) io.write(pending);
        pending[0] = 0;
        io.unlock();
    }
};

const char* const kFinalText[3] = {"ended fatal core2: data abort\n", "ended (GPU hang recorded) core2\n", "ended\n"};
struct Adapter {
    Shipped* shipped;
    Old* old;
    bool finish(int kind) { return shipped ? shipped->finish(kFinalText[kind]) : old->finish(kind, kFinalText[kind]); }
    void writeRunning() {
        char pending[64];
        std::snprintf(pending, sizeof(pending), "running frame=60 stage=play\n");
        shipped ? shipped->writeRunning(pending) : old->writeRunning(pending);
    }
};
struct HookFinal { Adapter* a; int kind; bool claimed; };
void runFinal(Sim&, void* arg) { auto* h = static_cast<HookFinal*>(arg); h->claimed = h->a->finish(h->kind); }
struct HookWriter { Adapter* a; bool ran; };
// The writer cannot start inside the final path while that path holds the lock:
// it would run after the unlock, which the run after the final path covers.
void runWriter(Sim& sim, void* arg) {
    auto* h = static_cast<HookWriter*>(arg);
    if (sim.locked) return;
    h->ran = true;
    h->a->writeRunning();
}

// One run; returns true when the slot ends with a record other than the first final one.
bool injected(bool shipped, int scenario, int at, int kind, unsigned* events) {
    Sim sim;
    SimIo io{&sim};
    Shipped records(io);
    Old old;
    old.io = io;
    Adapter a{shipped ? &records : nullptr, shipped ? nullptr : &old};
    bool claimed = true;
    if (scenario == 0) {
        // A final path inside the writer's Io call number `at` (or after it).
        HookFinal h{&a, kind, false};
        sim.hook = runFinal;
        sim.hookArg = &h;
        sim.hookAt = at;
        a.writeRunning();
        if (at >= sim.events) runFinal(sim, &h);
        *events = unsigned(sim.events);
        claimed = h.claimed;
    } else {
        // The writer inside the final path's Io call number `at`, where it can run (lock free).
        HookWriter h{&a, false};
        sim.hook = runWriter;
        sim.hookArg = &h;
        sim.hookAt = at;
        claimed = a.finish(kind);
        if (!h.ran) a.writeRunning();
        *events = unsigned(sim.events);
    }
    if (!claimed) fail("I-THR-20", "the only final record was refused", unsigned(scenario), at, kind, shipped);
    if (sim.locked) fail("I-THR-20", "the session lock is left taken", unsigned(scenario), at, kind, shipped);
    return sim.landed.empty() || sim.landed.back() != kFinalText[kind];
}

// Final records in every order (subsets of fatal, hang, end), a running write before each.
bool sequence(bool shipped, const int* kinds, int count) {
    Sim sim;
    SimIo io{&sim};
    Shipped records(io);
    Old old;
    old.io = io;
    Adapter a{shipped ? &records : nullptr, shipped ? nullptr : &old};
    bool bad = false;
    for (int k = 0; k < count; ++k) {
        a.writeRunning();
        const bool claimed = a.finish(kinds[k]);
        if (shipped && claimed != (k == 0)) bad = true;  // only the first claims
    }
    a.writeRunning();
    return bad || sim.landed.empty() || sim.landed.back() != kFinalText[kinds[0]];
}

unsigned long long injections = 0, injectedUnsafeOld = 0, orders = 0, ordersUnsafeOld = 0;
void realCode() {
    for (int shipped = 1; shipped >= 0; --shipped) {
        for (int scenario = 0; scenario < 2; ++scenario)
            for (int kind = 0; kind < 3; ++kind)
                for (int at = 0;; ++at) {
                    unsigned events = 0;
                    const bool bad = injected(shipped, scenario, at, kind, &events);
                    if (shipped) {
                        ++injections;
                        ++cases;
                        if (bad) fail("I-THR-20", "real Records: the last record is not the final one (injection)", unsigned(scenario), at, kind, 0);
                    } else {
                        injectedUnsafeOld += bad;
                    }
                    if (at > int(events)) break;
                }
        int kinds[3];
        for (int mask = 1; mask < 8; ++mask) {
            int pool[3], n = 0;
            for (int k = 0; k < 3; ++k) if (mask >> k & 1) pool[n++] = k;
            std::sort(pool, pool + n);
            do {
                std::copy(pool, pool + n, kinds);
                const bool bad = sequence(shipped, kinds, n);
                if (shipped) {
                    ++orders;
                    ++cases;
                    if (bad) fail("I-THR-20", "real Records: a later final record replaced the first", unsigned(mask), 0, kinds[0], n);
                } else {
                    ordersUnsafeOld += bad;
                }
            } while (std::next_permutation(pool, pool + n));
        }
    }
}

void run() {
    unsigned long long configurations = 0;
    for (unsigned tries = 1; tries <= 12; ++tries) {
        for (unsigned writeMs = 1; writeMs <= 20; ++writeMs) {
            unsigned badShipped = 0, badOld = 0;
            for (unsigned offset = 0; offset <= writeMs + tries + 4; ++offset)
                for (int first = 0; first < 2; ++first) {
                    badShipped += simulate(writeMs, tries, offset, first, true);
                    badOld += simulate(writeMs, tries, offset, first, false);
                    ++cases;
                }
            ++configurations;
            if (badShipped) {
                ++unsafeShipped;
                fail("I-THR-20", "a running record lands after the final one (step model)", tries, writeMs, badShipped, 0);
            }
            unsafeOld += badOld != 0;
        }
    }
    realCode();
    // Negative control: the old protocol must show both documented gaps.
    if (!unsafeOld || !injectedUnsafeOld || !ordersUnsafeOld)
        fail("I-THR-20", "negative control: the old protocol shows no gap", 0, 0, (long long)unsafeOld, (long long)ordersUnsafeOld);
    std::printf("I-THR-20 shipped (session_record.hpp): %llu unsafe configurations of %llu (step model), %llu injections and "
                "%llu final orders of the real Records, the first final record lands last in all; negative control (old "
                "protocol): %llu unsafe configurations of %llu, %llu unsafe injections, %llu of %llu orders end with a later "
                "final record or a running one\n",
                unsafeShipped, configurations, injections, orders, unsafeOld, configurations, injectedUnsafeOld,
                ordersUnsafeOld, orders);
}
}

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 200;
    pace7::run();
    const auto pace7Cases = cases;
    pace8::runAll();
    const auto pace8Cases = cases - pace7Cases;
    unsigned long long before = cases;
    for (unsigned seed = 1; seed <= seeds * 5; ++seed) transition::loadHold(seed);
    const auto loadCases = cases - before;
    before = cases;
    for (unsigned seed = 1; seed <= seeds * 5; ++seed) transition::throughTransition(seed);
    transition::afterReset();
    const auto transitionCases = cases - before;
    const unsigned catchUp = transition::catchUpWithoutReset();
    if (catchUp < 2) fail("I-PACE-10", "model cannot show the catch-up the reset prevents", 0, 0, catchUp, 2);
    before = cases;
    for (unsigned seed = 1; seed <= seeds; ++seed) thr10::run(seed, seed & 1);
    const auto thr10Cases = cases - before;
    std::printf("I-THR-10 coverage: %llu pictures rested or in a trial, %llu bursts over %llu pictures, %llu dump pictures shared with a rest (counted as worker_rested)\n",
                thr10::restPictures_, thr10::bursts_, thr10::burstPictures_, thr10::dumpRested_);
    before = cases;
    thr20::run();
    const auto thr20Cases = cases - before;
    std::printf("pace-threads properties: I-PACE-7 %llu pictures (exhaustive, sequences up to 6); I-PACE-8 %llu schedules (exhaustive); "
                "I-LOAD-12 %llu hold decisions (%u seeds); I-PACE-10/I-LOAD-12 %llu transition pictures (%u seeds, without the reset a "
                "short warm-up is caught up with %u ticks); I-THR-10 %llu pictures (%u seeds); I-THR-20 %llu interleavings and real-code runs "
                "(exhaustive, %llu known); %d counterexamples\n",
                pace7Cases, pace8Cases, loadCases, seeds * 5, transitionCases, seeds * 5, catchUp, thr10Cases, seeds,
                thr20Cases, known, failures);
    return failures ? 1 : 0;
}
