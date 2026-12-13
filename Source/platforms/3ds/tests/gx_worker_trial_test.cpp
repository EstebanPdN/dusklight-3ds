// The worker's trial without it (runtime/gx_worker_ctru.cpp, extracted
// verbatim by Tools/3ds/test_gx_worker_trial.py): how long a trial lasts.
// A trial that is plainly lost ends after four judged pictures; one that may
// still win, or that has nothing to judge by, runs its thirty pictures.
#include "gx_worker_runtime.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>

extern "C" void OSReport(const char*, ...) {}
#ifndef SYSCLOCK_ARM11
#define SYSCLOCK_ARM11 268111856ULL
#endif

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
#include "gx_worker_trial_rests.inc"
#undef gxworker

namespace {
int failures = 0;
void expect(bool ok, const char* what, long a = 0, long b = 0) {
    if (ok) return;
    ++failures;
    std::printf("FAIL %s (%ld, %ld)\n", what, a, b);
}
void reset() {
    restfake::theQueue = {};
    testWants = true; testMeasuring = false; measuredRests = true;
    resting = false; trial = false; restPictures = lowPictures = probePictures = restLength = 0;
    picturesQueued = picturesByWorker = 0; quietPictures = quietLength = 0; withWorker = {}; resting_ = {};
    trialLeft = 0; trialTestEvery = trialTestPictures = 0; trials = trialsWon = rests = 0;
    holdGxWorkerTrials(false);
}
// One picture: `perDraw` ticks of painting a draw, `share` percent of the
// queued shapes drawn by the worker (nothing is queued while it rests).
void picture(unsigned perDraw, unsigned draws = 100, unsigned share = 30) {
    if (restfake::theQueue.accepting) {
        restfake::theQueue.c.queued += 100;
        restfake::theQueue.c.drawnByWorker += share;
    }
    gxWorkerPictureEnd(std::uint64_t(perDraw) * draws, draws);
}
// Paints with a low share until a trial starts; returns the pictures it took.
unsigned untilTrial(unsigned most = 5000, unsigned share = 30) {
    for (unsigned n = 1; n <= most; ++n) {
        picture(100, 100, share);
        if (gxWorkerResting()) return n;
    }
    return 0;
}
// Paints the trial at `perDraw`; returns its pictures.
unsigned trialPictures(unsigned perDraw, unsigned draws = 100) {
    unsigned n = 0;
    while (trial && n < 1000) { picture(perDraw, draws); ++n; }
    return n;
}

void run() {
    // A low share starts a trial once it lasted 24 pictures.
    reset();
    expect(untilTrial() == 24, "a low share starts the trial at its 24th picture", lowPictures, withWorker.pictures);
    expect(!restfake::theQueue.accepting, "the queue takes nothing during a trial");
    // Plainly lost (2.5 times slower): four pictures, and the worker draws again.
    const unsigned lost = trialPictures(250);
    expect(lost == 4, "a trial lost by 2.5 times ends after four pictures", lost);
    expect(!gxWorkerResting() && restfake::theQueue.accepting, "the worker draws again after a lost trial");
    expect(trials == 1 && trialsWon == 1 && rests == 0, "a lost trial is counted and starts no rest", long(trials), long(rests));
    // No new trial for 600 pictures, however low the share.
    unsigned quiet = 0;
    for (unsigned n = 0; n < 600; ++n) { picture(100); quiet += gxWorkerResting(); }
    expect(quiet == 0, "no trial in the 600 pictures after a lost one", quiet);

    // The lowest ratio that counts as plain: just over 1.25.
    reset(); untilTrial();
    const unsigned over = trialPictures(126);
    expect(over == 4, "1.26 times slower ends after four pictures", over);
    reset(); untilTrial();
    const unsigned edge = trialPictures(125);
    expect(edge == 30, "1.25 times slower runs the whole trial", edge);
    expect(!gxWorkerResting() && rests == 0, "and keeps the worker");

    // A trial that may win runs its length; one that wins starts the rest.
    reset(); untilTrial();
    const unsigned close = trialPictures(98);
    expect(close == 30, "a trial 2 % faster runs the whole trial", close);
    expect(!gxWorkerResting() && rests == 0, "and is no win inside the 4 % margin");
    reset(); untilTrial();
    const unsigned won = trialPictures(80);
    expect(won == 30, "a trial 20 % faster runs the whole trial", won);
    expect(resting && rests == 1 && !restfake::theQueue.accepting, "and the worker rests");
    unsigned rested = 0;
    while (resting && rested < 1000) { picture(80); ++rested; }
    expect(rested == 180 && restfake::theQueue.accepting, "the first rest is 180 pictures", rested);

    // Nothing to judge by (under 16 draws a picture): never an early end.
    reset(); untilTrial();
    const unsigned bare = trialPictures(250, 8);
    expect(bare == 30, "a trial without judged pictures runs its length", bare);
    expect(!gxWorkerResting() && rests == 0, "and keeps the worker");

    // The slow pictures come late: the end follows the mean of the trial.
    reset(); untilTrial();
    for (unsigned n = 0; n < 6; ++n) picture(100);
    expect(trial, "a trial level with the worker goes on");
    unsigned late = 6;
    while (trial && late < 1000) { picture(400); ++late; }
    expect(late > 6 && late < 30, "it ends early once its mean is plainly lost", late);

    // Test builds: a trial every 240 judged pictures with a full share.
    reset(); setGxWorkerTrialTest(240);
    const unsigned forcedAt = untilTrial(5000, 100);
    expect(forcedAt == 240, "the test switch starts a trial at the 240th picture", forcedAt);
    expect(trialPictures(250) == 4, "a forced trial ends as any other");
    expect(untilTrial(5000, 100) == 240, "and the next one comes 240 pictures later, inside the quiet time");
    // Without the switch a full share never starts one.
    reset();
    expect(untilTrial(3000, 100) == 0, "a full share starts no trial");
}
}
}

int main() {
    dusk::native::run();
    if (dusk::native::failures) { std::printf("gx worker trial: %d failed\n", dusk::native::failures); return 1; }
    std::printf("gx worker trial: all checks passed\n");
    return 0;
}
