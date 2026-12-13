#pragma once
#include <cstdint>
// Zone transitions with the curtain closed until the zone is ready (Alpha 12).
//
// The original reveals a new zone as soon as the play scene's own create is
// done: rooms, actors, archives and the second sound bank are still loading,
// and every first draw (texture conversion, material plans, stored geometry)
// happens while the zone is visible. On the console that was a freeze of about
// a second right after the fade opened (Alpha 11, F_SP103 -> F_SP104: 354,
// 161 and >= 655 ms pictures). Two stages keep it behind the curtain:
//   loading: the overlap does not send its "out" request (the new scene stays
//            paused exactly as the original pauses it) until nothing is being
//            created and the DVD thread has no command left; a create that
//            makes no progress for 1 s, or 10 s in all, releases it;
//   warming: the scene runs one logic tick per picture and draws, while the
//            screen fader stays opaque and frozen and the sound is paused; it
//            ends after three consecutive world pictures meet the 50 ms
//            budget with no pending creates or reads, or after 45 pictures / 4 s.
// Then the original fade-in plays its full length, the game clock is reset
// (no catch-up ticks) and the sound resumes. SD switch transition-hold-off.txt
// restores the original behaviour.
namespace dusk::native {
// Main thread, before the game starts.
void initializeSceneTransition(bool enabled);
// Game thread, when the picture's ticks are chosen: one tick per picture.
bool transitionWarming();
// Loading or warming (the automatic test must not measure these pictures).
bool transitionHeld();
// The curtain hold is on (not transition-hold-off.txt).
bool transitionHoldEnabled();
enum class TransitionEvent { none, warmingStarted, released };
// The loading stage's decision (duskNativeTransitionMayOpen), pure so the host
// test (tests/pace_threads_property_test.cpp, I-LOAD-12) runs this code.
// Progress: fewer creates pending than ever in this hold, or the DVD queue
// moved (spawners that keep re-creating do not count as progress). Release:
// ready (nothing created, no DVD command, a player in a room), stalled (no
// progress for 1 s and no DVD command), or 10 s in all; in that order.
struct CurtainLoadHold {
    enum class Release { hold, ready, timeout, stalled };
    std::uint64_t frequency{}, start{}, lastProgress{};
    unsigned minCreates{~0u};
    int lastDvd{-1};
    float ms(std::uint64_t ticks) const { return float(ticks * 1000.0 / double(frequency)); }
    void begin(std::uint64_t t) { start = lastProgress = t; minCreates = ~0u; lastDvd = -1; }
    Release observe(std::uint64_t t, unsigned creates, int dvd, bool player) {
        if (creates < minCreates || dvd != lastDvd) {
            if (creates < minCreates) minCreates = creates;
            lastDvd = dvd;
            lastProgress = t;
        }
        const bool ready = creates == 0 && dvd == 0 && player;
        // A create can wait for something only a running scene provides: no
        // progress for a second (and no load in flight) lets the scene start.
        const bool stalled = dvd == 0 && ms(t - lastProgress) >= 1000.0f;
        const bool timeout = ms(t - start) >= 10000.0f;
        return ready ? Release::ready : timeout ? Release::timeout : stalled ? Release::stalled : Release::hold;
    }
};
struct CurtainWarmup {
    unsigned pictures{}, worldPictures{}, readyPictures{};
    void observe(bool paintedWorld,bool idle,float loopMs){
        ++pictures;
        worldPictures+=paintedWorld;
        readyPictures=paintedWorld&&idle&&loopMs>0.0f&&loopMs<=50.0f?readyPictures+1:0;
    }
    bool ready() const { return readyPictures>=3; }
    bool expired(float elapsedMs) const { return pictures>=45||elapsedMs>=4000.0f; }
};
// Called by the painter after the new scene's camera and background pass.
void sceneTransitionPaintedWorld();
// Game thread, once per picture after its telemetry sample.
TransitionEvent sceneTransitionPictureEnd(float loopMs,unsigned long long frame);
}
// Original code hooks (C linkage, weak-free: always linked on 3DS).
extern "C" bool duskNativeTransitionMayOpen();
extern "C" bool duskNativeCurtainHeld(const void* fader);
