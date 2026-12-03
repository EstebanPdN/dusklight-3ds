#include "scene_transition.hpp"
#include "entry_window.hpp"
#include "d/d_com_inf_game.h"
#include "f_pc/f_pc_create_iter.h"
#include "m_Do/m_Do_audio.h"
#include "m_Do/m_Do_graphic.h"
#include <3ds.h>
#include <cstdio>

extern "C" int duskNativeDvdPending;

namespace {
enum class State { idle, loading, warming };
State state = State::idle;
bool enabled = true;
// loading
std::uint64_t loadStart{}, lastProgress{};
unsigned minCreates{};
int lastDvd{};
// warming
dusk::native::CurtainWarmup warmup;
bool paintedWorld{};
std::uint64_t warmStart{};
unsigned transitions{};
float loadMs{};
const char* loadReason = "";

std::uint64_t now() { return svcGetSystemTick(); }
float ms(std::uint64_t ticks) { return float(ticks * 1000.0 / SYSCLOCK_ARM11); }

void* countCreate(void*, void* data) {
    ++*static_cast<unsigned*>(data);
    return nullptr; // keep iterating: count every pending create
}
unsigned pendingCreates() {
    unsigned count = 0;
    fpcCtIt_Judge(countCreate, &count);
    return count;
}
int pendingDvd() { return __atomic_load_n(&duskNativeDvdPending, __ATOMIC_ACQUIRE); }
}

namespace dusk::native {
void initializeSceneTransition(bool on) {
    enabled = on;
    OSReport("Native scene transitions: %s\n", on ? "curtain held until the zone is ready" :
             "original reveal (transition-hold-off.txt)");
}
bool transitionWarming() { return state == State::warming; }
bool transitionHeld() { return state != State::idle; }
bool transitionHoldEnabled() { return enabled; }

void sceneTransitionPaintedWorld() {
    if(state==State::warming)paintedWorld=true;
}

TransitionEvent sceneTransitionPictureEnd(float loopMs,unsigned long long frame) {
    if (state != State::warming) return TransitionEvent::none;
    const bool idleWork=paintedWorld&&pendingCreates()==0&&pendingDvd()==0;
    warmup.observe(paintedWorld,idleWork,loopMs);
    paintedWorld=false;
    if(warmup.pictures==1)return TransitionEvent::warmingStarted;
    const float elapsed=ms(now()-warmStart);
    if(!warmup.ready()&&!warmup.expired(elapsed))return TransitionEvent::none;
    OSReport("Native transition %u: load hold %.0f ms (%s), warm %u pictures / %.0f ms (%s), last picture %.1f ms, frame=%llu world=%u ready=%u\n",
             transitions, loadMs, loadReason, warmup.pictures, elapsed, warmup.ready()?"ready":"timeout",
             loopMs,frame,warmup.worldPictures,warmup.readyPictures);
    state = State::idle;
    return TransitionEvent::released;
}
}

extern "C" bool duskNativeTransitionMayOpen() {
    using namespace dusk::native;
    if (!enabled) return true;
    const std::uint64_t t = now();
    if (state != State::loading) {
        state = State::loading;
        loadStart = lastProgress = t;
        minCreates = ~0u;
        lastDvd = -1;
        ++transitions;
    }
    const unsigned creates = pendingCreates();
    const int dvd = pendingDvd();
    // Progress: fewer creates pending than ever in this hold, or the DVD
    // queue moved (spawners that keep re-creating do not count as progress).
    if (creates < minCreates || dvd != lastDvd) {
        if (creates < minCreates) minCreates = creates;
        lastDvd = dvd;
        lastProgress = t;
    }
    const bool player = dComIfGp_getPlayer(0) != nullptr && dComIfGp_roomControl_getStayNo() >= 0;
    const bool ready = creates == 0 && dvd == 0 && player;
    // A create can wait for something only a running scene provides: no
    // progress for a second (and no load in flight) lets the scene start.
    const bool stalled = dvd == 0 && ms(t - lastProgress) >= 1000.0f;
    const bool timeout = ms(t - loadStart) >= 10000.0f;
    if (!(ready || stalled || timeout)) return false;
    loadMs = ms(t - loadStart);
    loadReason = ready ? "ready" : timeout ? "timeout" : "stalled";
    if (!ready) {
        OSReport("Native transition %u: released while %u creates and %d DVD commands were pending (%s)\n", transitions,
                 creates, dvd, loadReason);
    }
    // Warm only behind an opaque curtain: a cut without a fade shows at once.
    JUTFader* fader = mDoGph_gInf_c::getFader();
    // The first pictures of the new zone are the expensive ones (Alpha 27: 167
    // draws in 306 ms): measure them, curtain or not (entry_window.hpp).
    entry::armEntryWindow(loadReason, loadMs, fader && fader->getStatus() == JUTFader::None);
    if (fader && fader->getStatus() == JUTFader::None) {
        state = State::warming;
        warmup = {};
        paintedWorld = false;
        warmStart = t;
        // The original loads the second sound bank when the fade-in ends,
        // while the zone is visible; it is idempotent, so start it now.
        if (mDoAud_zelAudio_c::isBgmSet()) mDoAud_load2ndDynamicWave();
    } else {
        state = State::idle;
        OSReport("Native transition %u: load hold %.0f ms (%s), no curtain to warm behind\n", transitions, loadMs,
                 loadReason);
    }
    return true;
}

extern "C" bool duskNativeCurtainHeld(const void* fader) {
    return dusk::native::transitionWarming() && fader == mDoGph_gInf_c::getFader();
}
