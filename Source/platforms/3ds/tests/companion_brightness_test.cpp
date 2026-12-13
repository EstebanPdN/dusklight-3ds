#include "../runtime/companion_brightness.hpp"
#include "../runtime/companion_bridge.hpp"
#include <cassert>
#include <cstdio>
using namespace dusk::companion;
using Light = CompanionBrightness;

int main() {
    beginFrame();
    assert(!playerHasControl());
    notePlayerControl();
    assert(playerHasControl());
    beginFrame();
    assert(!playerHasControl());

    Light b;
    const auto play = [&]{ return b.update(false, false, 0, true, false); };
    auto resume = [&] {
        for (unsigned i = 1; i < Light::confirmFrames; ++i) assert(play() == Light::dim);
        for (int i=0; i<12; ++i) {
            const int previous = b.level;
            const int level = play();
            assert(level >= previous && level <= Light::bright);
        }
        assert(b.level == Light::bright);
    };
    resume();
    // An ordinary pause menu can stay lit.
    assert(b.update(false, false, 0, false, true) == Light::bright);
    for (int repeat=0; repeat<4; ++repeat) {
        for (int a=0; a<=255; ++a) assert(b.update(false, false, a, false, true)==Light::bright);
        for (int a=255; a>=0; --a) assert(b.update(false, false, a, true, true)==Light::bright);
        for (int a=0; a<=255; ++a) assert(b.update(false, false, a, false, true)==Light::bright);
        // The game releases pause at full black, then reveals the world.
        for (int a=255; a>=0; --a) assert(b.update(false, false, a, a<255, false)==Light::bright);
    }
    assert(b.update(false, false, 255, false, true)==Light::bright);
    assert(b.update(true, false, 255, false, false)==Light::dim);
    resume();
    for (int i=0; i<10; ++i) b.update(false, true, 0, false, false);
    assert(b.level == Light::dim);
    for (unsigned gap=0; gap<Light::confirmFrames; ++gap) {
        for (unsigned i=0; i<gap; ++i) assert(play() == Light::dim);
        // A second event picks up after a temporary release of the camera.
        assert(b.update(false, true, 0, true, false) == Light::dim);
    }
    for (int a=0; a<=255; ++a) assert(b.update(true, false, a, true, false)==Light::dim);
    for (int a=255; a>0; --a) assert(b.update(false, false, a, true, false)==Light::dim);
    for (int i=0; i<200; ++i) assert(b.update(false, false, 0, false, false)==Light::dim);
    assert(b.update(false, false, 0, true, true)==Light::dim);
    resume();
    assert(b.update(false, false, 255, true, false)==Light::dim);
    for (int cycle=0; cycle<100; ++cycle) {
        for (int a=255; a>0; --a) assert(b.update(false, false, a, true, false)==Light::dim);
        assert(b.update(true, false, 0, true, false)==Light::dim);
    }
    resume();
    std::puts("PASS: idle input, chained events, camera gaps, load handoffs, fades and pauses");
}
