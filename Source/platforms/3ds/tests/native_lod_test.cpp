// Host check of the level-of-detail rules' arithmetic and of lod.txt
// (include/d/d_native_lod.h, the part shared by every target).
//   clang++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I Source/include \
//       Source/platforms/3ds/tests/native_lod_test.cpp -o native_lod_test && ./native_lod_test
#include "d/d_native_actor_fade.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>

using namespace dNativeLod;

static bool near(float a, float b) { return std::fabs(a - b) < 1e-3f * (1.0f + std::fabs(b)); }

static void actorTransitions() {
    struct Point { float x, y, z; };
    struct Node { Point m_position; };
    const Point eye{0, 0, 0};
    const Node route[] = {{{0, 0, 0}}, {{400, 50, 0}}, {{1, 0, 0}}};
    // Ending next to the starting point must not fade the walker on the outward leg.
    assert(walkerDepartureOpacity(eye, route, 3, 0, 1, 0, 5) == 255);
    assert(walkerDepartureOpacity(eye, route, 3, 0, -1, 0, 5) == 0);
    assert(walkerDepartureOpacity(eye, route, 3, 2, 1, 0, 5) == 0);
    assert(walkerDepartureOpacity(eye, route, 3, -1, 1, 0, 5) == 255);
    const Point nearEnd{91, 50, 0};
    assert(walkerDepartureOpacity(nearEnd, route, 3, 2, 1, 90, 5) == 128);
    assert(walkerDepartureOpacity(nearEnd, route, 3, 2, 1, 9, 5) == 0);
    unsigned prior = 0;
    for (unsigned i = 0; i <= walkerArrivalTicks; ++i) {
        const unsigned opacity = risingOpacity(i, 0, walkerArrivalTicks);
        assert(opacity >= prior && opacity - prior <= 24);
        prior = opacity;
    }
    assert(prior == 255);

    // Bridge planks disappear only on the distant, rear side of both gates.
    assert(rearDistanceOpacity(2000, -1, 2000, .3f) == 0);
    assert(rearDistanceOpacity(1400, -1, 2000, .3f) == 255);
    assert(rearDistanceOpacity(3000, 600, 2000, .3f) == 255);
    assert(rearDistanceOpacity(2000, 300, 2000, .3f) == 128);
    unsigned previous = 255;
    for (int distance = 1400; distance <= 2010; distance += 5) {
        const unsigned opacity = rearDistanceOpacity(distance, -100, 2000, .3f);
        assert(opacity <= previous && previous - opacity <= 4);
        previous = opacity;
    }

    const Point lo{-400, -10, -10}, hi{400, 10, 10};
    const Config cfg;
    for (int z = 5000; z <= 6010; z += 5) {
        const float view[3][4] = {{2,0,0,0}, {0,3,0,0}, {0,0,1,float(z)}};
        const float yaw[3][4] = {{0,0,-1,float(-z)}, {0,3,0,0}, {2,0,0,0}};
        const float distance = actorBoxDistance(view, lo, hi);
        assert(distance == z - 10 && actorBoxDistance(yaw, lo, hi) == distance);
        if (z == 6010) {
            // The old enclosing-sphere distance still showed this wide tree at rejection.
            assert(actorOpacity(800, z - 800.f, cfg, 6000) > 0);
            assert(fadeRamp(distance, 6000, farBand(cfg)) == 0);
        }
    }
    // A small stage clip distance can finish the fade before the density cutoff.
    assert(tuftVisualOpacity(cfg, 1260, 255, 1260) == 0);
    assert(tuftVisualOpacity(cfg, 1165.5f, 255, 1260) == 128);
    assert(tuftVisualOpacity(cfg, 1165.5f, 85, 1260) == 85);
    assert(tuftVisualOpacity(cfg, 1165.5f, 200, 1.e9f) == 200);
}

// Rule "fade" in time (timedOpacity): random actors, pictures and rule values. Invariants:
//   1. the opacity shown never moves more than fadeStepPerPicture per picture elapsed;
//   2. a target the rules hold for long enough is reached (within 255 / step + 1 pictures);
//   3. a target that moves no faster than the step is followed exactly (walking, turning);
//   4. a jump (event start or end, lock-on) is never shown in one picture;
//   5. a new actor, or one unseen for more than staleFadePictures, shows the rules' value at once.
// Negative control: the plain value (the step before 2026-12-05) breaks 4.
static void timedFadeProperty() {
    static TimedFade table[fadeSlots];
    unsigned rng = 12345;
    const auto next = [&rng] { rng = rng * 1103515245u + 12345u; return rng >> 8; };
    bool jumps = false;
    for (unsigned round = 0; round < 200; ++round) {
        for (auto& slot : table) slot = TimedFade{};
        const unsigned id = next();
        unsigned phase = 1000 + next() % 1000, target = next() % 256;
        unsigned shown = timedOpacity(id, target, phase, table);
        assert(shown == target);                                     // 5: new actor
        unsigned held = 0;
        for (unsigned picture = 0; picture < 400; ++picture) {
            const unsigned gap = next() % 50 == 0 ? 1 + next() % 40 : 1;  // pictures not drawn
            phase += gap;
            const unsigned roll = next() % 100;
            const unsigned old = target;
            if (roll < 4) { target = next() % 2 ? 255 : 0; jumps = true; }  // event or lock-on
            else if (roll < 60) { const int d = int(next() % 25) - 12; target = unsigned(std::max(0, std::min(255, int(target) + d))); }
            held = target == old ? held + 1 : 0;
            const unsigned now = timedOpacity(id, target, phase, table);
            const unsigned moved = now > shown ? now - shown : shown - now;
            if (gap > staleFadePictures) assert(now == target);          // 5: unseen for long
            else {
                assert(moved <= fadeStepPerPicture * gap);                // 1
                if (roll < 4 && gap == 1 && (old > target ? old - target : target - old) > fadeStepPerPicture &&
                    shown == old) assert(now != target);                  // 4
                if (shown == old && (old > target ? old - target : target - old) <= fadeStepPerPicture)
                    assert(now == target);                                // 3
            }
            if (held > 255 / fadeStepPerPicture + 1) assert(now == target); // 2
            shown = now;
        }
    }
    assert(jumps);
    // The same picture twice (two draws of one actor) does not step twice.
    for (auto& slot : table) slot = TimedFade{};
    assert(timedOpacity(7, 0, 50, table) == 0);
    assert(timedOpacity(7, 255, 51, table) == fadeStepPerPicture);
    assert(timedOpacity(7, 255, 51, table) == fadeStepPerPicture);
    // Eight actors on one home slot: a ninth gets the rules' value (no slot), never a stale one.
    for (auto& slot : table) slot = TimedFade{};
    unsigned crowd[9], found = 0;
    for (unsigned id = 1; found < 9; ++id)
        if (((id * 2654435761u) >> 23) == 3) crowd[found++] = id;
    for (unsigned i = 0; i < 8; ++i) timedOpacity(crowd[i], 0, 10, table);
    assert(timedOpacity(crowd[8], 200, 10, table) == 200);
    // Negative control: the plain value jumps in one picture.
    const auto plain = [](unsigned, unsigned target, unsigned, TimedFade*) { return target; };
    assert(plain(1, 255, 2, table) - plain(1, 0, 1, table) > fadeStepPerPicture);
    // The far-only rules during an event: size and hard distance off, the far band kept.
    const Config c;
    const Config only = farOnlyConfig(c);
    assert(actorOpacity(50.0f, 4000.0f, c) == 0 && actorOpacity(50.0f, 4000.0f, only) == 255);
    assert(actorOpacity(50.0f, 5900.0f, only, 6000.0f) < 255 && actorOpacity(50.0f, 6000.0f, only, 6000.0f) == 0);
    std::printf("timed fade: 200 random actors x 400 pictures, 0 counterexamples\n");
}

int main() {
    actorTransitions();
    timedFadeProperty();
    // Defaults and presets.
    Config c;
    // Rule "reach" (behind `fade`): an actor's size limit ends at 1.15 of
    // the distance where Alpha 23 hid it. The stone of radius 50 (old limit
    // 1500) is whole to 1207 units and gone at 1725; the grass is not moved.
    assert(c.reach == 1.15f);
    assert(actorOpacity(50.0f, 1207.0f, c) == 255 && actorOpacity(50.0f, 1725.0f, c) == 0);
    assert(actorOpacity(50.0f, 1466.0f, c) > 100 && actorOpacity(50.0f, 1466.0f, c) < 160);
    assert(foliageDensity(c, 600.0f) == 1.0f && foliageDensity(c, 2800.0f) == 0.0f);
    {
        Config r = c;
        assert(parseConfig("reach=0.75", r) == 0 && r.reach == 0.75f);
        assert(actorOpacity(50.0f, 787.0f, r) == 255 && actorOpacity(50.0f, 1125.0f, r) == 0);
        assert(parseConfig("reach=0.1", r) == 1 && r.reach == 0.75f);
        assert(parseConfig("reach=1", r) == 0 && r.reach == 1.0f);
    }
    // The rest of this test is written at the distances of Alpha 23.
    c.reach = 1.0f;
    assert(c.drawFar == 6000.0f && c.bgPixels == 6.0f && c.actorPixels == 8.0f);
    assert(c.partPixels == 0.0f && c.shadowDepth == 1400.0f && c.skin && c.census);
    assert(c.grass[0] == 600.0f && c.grass[1] == 1400.0f && c.grass[2] == 2800.0f);
    Config none = c;
    assert(parseConfig("none", none) == 0);
    assert(none.partPixels == 0.0f && none.bgPixels == 0.0f && none.actorPixels == 0.0f);
    assert(none.shadowDepth == 2000.0f && !none.skin && none.grass[2] == 0.0f && none.drawFar > 1.0e8f);
    Config zero = c;
    assert(parseConfig("0\n", zero) == 0 && zero.partPixels == 0.0f && !zero.skin);
    Config a13 = c;
    assert(parseConfig("alpha13", a13) == 0);
    assert(a13.partPixels == 0.0f && a13.shadowDepth == 1400.0f && !a13.skin);
    assert(a13.grass[0] == 600.0f && a13.grass[1] == 1400.0f && a13.grass[2] == 2800.0f);
    assert(a13.bgPixels == 6.0f && a13.actorPixels == 8.0f && a13.drawFar == 6000.0f);

    // key=value words, in order, after a preset; bad words are counted and ignored.
    Config k = c;
    assert(parseConfig("alpha13 parts=2.5\r\nshadow=1250 grass=400,900,1800 skin=1 census=0", k) == 0);
    assert(k.partPixels == 2.5f && k.shadowDepth == 1250.0f && k.skin && !k.census);
    assert(k.grass[0] == 400.0f && k.grass[1] == 900.0f && k.grass[2] == 1800.0f);
    Config bad = c;
    assert(parseConfig("parts=99 shadow=500 grass=900,400,100 grass=300 skin=2 what far=10 x=", bad) == 8);
    assert(bad.partPixels == 0.0f && bad.shadowDepth == 1400.0f && bad.grass[0] == 600.0f && bad.skin);
    assert(bad.drawFar == 6000.0f);
    Config off = c;
    assert(parseConfig("grass=0 shadow=0 parts=0 skin=0", off) == 0);
    assert(off.grass[0] == 0.0f && off.grass[2] == 0.0f && off.shadowDepth == 2000.0f && !off.skin);

    // Pixels per unit from cot(fovy): 60 degrees -> 120 / tan(30) = 207.85.
    const float cot60 = 1.0f / std::tan(60.0f * 3.14159265f / 180.0f);
    assert(near(pixelsPerUnit(cot60), 207.846f));
    const float cot45 = 1.0f / std::tan(45.0f * 3.14159265f / 180.0f);
    assert(near(pixelsPerUnit(cot45), 120.0f / std::tan(22.5f * 3.14159265f / 180.0f)));
    assert(pixelsPerUnit(NAN) == 208.0f);

    // A villager's eyes (box half diagonal 8.5) at 1.5 px on a 60 degree
    // camera: hidden past 8.5 * 207.85 / 1.5 = 1178 units of depth.
    const float k60 = pixelsPerUnit(cot60);
    assert(!partTooSmall(8.5f, 1170.0f, k60, 1.5f));
    assert(partTooSmall(8.5f, 1190.0f, k60, 1.5f));
    assert(!partTooSmall(8.5f, 5000.0f, k60, 0.0f));   // rule off
    assert(!partTooSmall(8.5f, 0.5f, k60, 1.5f));      // reaches the camera plane
    assert(!partTooSmall(0.0f, 5000.0f, k60, 1.5f));   // unknown size: kept
    assert(!partTooSmall(NAN, 5000.0f, k60, 1.5f));

    // Grass steps: full, half, quarter, none; a 0 step is off.
    int shown[4] = {};
    const float depths[4] = {400.0f, 800.0f, 1500.0f, 3000.0f};
    for (int d = 0; d < 4; ++d)
        for (int i = 0; i < 1000; ++i) shown[d] += !foliageHidden(c, depths[d], i);
    assert(shown[0] == 1000 && shown[1] == 500 && shown[2] == 250 && shown[3] == 0);
    for (int i = 0; i < 64; ++i) assert(!foliageHidden(none, 1.0e6f, i));

    // Levels of detail: the coarsest level under the limit; going coarser
    // needs 0.8 of it (no flicker at the edge); 0 when nothing fits or off.
    {
        const float error[3] = {2.0f, 5.0f, 12.0f};
        const float limit = c.levelPixels;
        assert(limit == 0.75f && c.shadowLevelPixels == 0.75f && c.shadowPixels == 16.0f);
        assert(none.levelPixels == 0.0f && none.shadowLevelPixels == 0.0f && none.shadowPixels == 0.0f);
        // Error 12 at a villager 4500 units away: 12 * 208 / 4500 = 0.55 px.
        assert(chooseLevel(error, 3, k60 / 4500.0f, limit, 0) == 3);
        assert(chooseLevel(error, 3, k60 / 1000.0f, limit, 0) == 1);   // 2 * 0.208 = 0.42 px, 5 * 0.208 = 1.04 px
        assert(chooseLevel(error, 3, k60 / 300.0f, limit, 0) == 0);    // close: drawn whole
        assert(chooseLevel(error, 3, k60 / 4500.0f, 0.0f, 0) == 0);    // rule off
        assert(chooseLevel(error, 3, NAN, limit, 0) == 0);
        assert(chooseLevel(error, 2, k60 / 1.0e6f, limit, 0) == 2);    // never past its own levels
        // Hysteresis: level 1 at 2 units needs 2 * ppu <= 0.6 to be taken,
        // and is kept until 2 * ppu > 0.75.
        const float edge = 0.7f / 2.0f;                                // 0.7 px for level 1
        assert(chooseLevel(error, 3, edge, limit, 0) == 0);            // coming closer from whole: stays whole
        assert(chooseLevel(error, 3, edge, limit, 1) == 1);            // kept once taken
        assert(chooseLevel(error, 3, 0.8f / 2.0f, limit, 1) == 0);     // past the limit: back to whole
        // Shadow blobs by size: half-width 0.4 * 600 = 240 units at depth
        // 3000 is 16.6 px (kept), at 3200 15.6 px (blob).
        assert(!shadowTooSmall(600.0f, 3000.0f, k60, 16.0f));
        assert(shadowTooSmall(600.0f, 3200.0f, k60, 16.0f));
        assert(!shadowTooSmall(600.0f, 0.5f, k60, 16.0f));             // reaches the camera
        assert(!shadowTooSmall(600.0f, 1.0e5f, k60, 0.0f));            // rule off
        Config words;
        assert(parseConfig("levels=1.5 shadowlevels=0.5 shadowpx=24", words) == 0);
        assert(words.levelPixels == 1.5f && words.shadowLevelPixels == 0.5f && words.shadowPixels == 24.0f);
        assert(parseConfig("levels=9", words) == 1 && words.levelPixels == 1.5f);
        assert(c.demoLevelPixels == 0.0f);
        assert(parseConfig("demolevels=0.75", words) == 0 && words.demoLevelPixels == 0.75f);
        assert(parseConfig("demolevels=1", words) == 1 && words.demoLevelPixels == 0.75f);
        assert(parseConfig("none", words) == 0 && words.demoLevelPixels == 0.0f);
    }

    // Rule "fade": the ramp is 1 before its band, 0 from the limit on,
    // smooth and never increasing between; band 0 is the step.
    {
        assert(c.actorFade == 0.3f && c.actorFar == 3500.0f);
        assert(none.actorFade == 0.0f && none.actorFar >= 1.0e9f);
        assert(fadeRamp(100.0f, 1000.0f, 0.3f) == 1.0f);
        assert(fadeRamp(700.0f, 1000.0f, 0.3f) == 1.0f);       // the band starts at 700
        assert(fadeRamp(1000.0f, 1000.0f, 0.3f) == 0.0f);
        assert(fadeRamp(5000.0f, 1000.0f, 0.3f) == 0.0f);
        assert(near(fadeRamp(850.0f, 1000.0f, 0.3f), 0.5f));   // the middle of the band
        assert(fadeRamp(999.0f, 1000.0f, 0.0f) == 1.0f && fadeRamp(1000.0f, 1000.0f, 0.0f) == 0.0f);
        assert(fadeRamp(-50.0f, 1000.0f, 0.3f) == 1.0f);       // the camera inside the volume
        assert(fadeRamp(NAN, 1000.0f, 0.3f) == 0.0f && fadeRamp(500.0f, 0.0f, 0.3f) == 1.0f);
        float last = 1.0f, steepest = 0.0f;
        for (int d = 650; d <= 1050; ++d) {
            const float o = fadeRamp(float(d), 1000.0f, 0.3f);
            assert(o >= 0.0f && o <= 1.0f && o <= last);
            steepest = std::fmax(steepest, last - o);
            last = o;
        }
        // One unit of distance never moves the opacity by more than 1.5 / 300
        // (the steepest point of the smooth step over a 300 unit band).
        assert(steepest <= 1.5f / 300.0f + 1e-4f);

        // The owner's stone: radius 50 at 8 px is gone at 1500 units and
        // starts to fade at 1050 (band 0.3); the hard distance does not
        // reach it.
        assert(actorOpacity(50.0f, 1000.0f, c) == 255);
        assert(actorOpacity(50.0f, 1500.0f, c) == 0);
        const unsigned mid = actorOpacity(50.0f, 1275.0f, c);
        assert(mid > 120 && mid < 136);
        // Ordinary props keep the hard distance. NPCs use the far plane only.
        const auto npc = farOnlyConfig(c);
        for (float radius : {284.f, 346.f}) {
            assert(actorOpacity(radius, 5100.f, npc, 6000.f) == 255);
            assert(actorOpacity(radius, 5550.f, npc, 6000.f) == 128);
            assert(actorOpacity(radius, 6000.f, npc, 6000.f) == 0);
        }
        assert(actorOpacity(346.0f, 2450.0f, c) == 255);
        assert(actorOpacity(346.0f, 2975.0f, c) == 128);
        assert(actorOpacity(346.0f, 3500.0f, c) == 0);
        // Scenery that is an actor (radius above the 400–440 transition) keeps the size rule only.
        assert(actorOpacity(1000.0f, 5000.0f, c) == 255);
        assert(actorOpacity(1000.0f, 30000.0f, c) == 0);
        // The hard distance alone, and the size rule off.
        Config hard = c;
        assert(parseConfig("actor=0 actorfar=3000 fade=0.25", hard) == 0);
        assert(hard.actorFar == 3000.0f && hard.actorFade == 0.25f);
        assert(actorOpacity(5.0f, 2200.0f, hard) == 255 && actorOpacity(5.0f, 3000.0f, hard) == 0);
        assert(actorOpacity(400.0f, 2625.0f, hard) == 128 && actorOpacity(401.0f, 2625.0f, hard) >= 128 &&
               actorOpacity(401.0f, 2625.0f, hard) <= 130 &&
               actorOpacity(440.0f, 2625.0f, hard) == 255);
        // Every rule off: always drawn.
        assert(actorOpacity(1.0f, 1.0e8f, none) == 255);
        Config noFar = c;
        assert(parseConfig("actorfar=0", noFar) == 0 && noFar.actorFar >= 1.0e9f);
        assert(parseConfig("fade=0.95 actorfar=100", noFar) == 2 && noFar.actorFade == 0.3f);
        // Band 0: the step of the "actor" rule at the same limit.
        Config step = c;
        assert(parseConfig("fade=0", step) == 0);
        assert(actorOpacity(50.0f, 1499.0f, step) == 255 && actorOpacity(50.0f, 1500.0f, step) == 0);

        // Hysteresis: a model drawn opaque stays opaque until its opacity
        // falls 8 under 255; a faded one follows the opacity up to 255.
        assert(fadeWithHysteresis(255, 255) == 255);
        assert(fadeWithHysteresis(250, 255) == 255);
        assert(fadeWithHysteresis(247, 255) == 255);
        assert(fadeWithHysteresis(246, 255) == 246);
        assert(fadeWithHysteresis(250, 246) == 250);
        assert(fadeWithHysteresis(255, 250) == 255);
        assert(fadeWithHysteresis(3, 255) == 3);
        assert(fadeWithHysteresis(0, 255) == 0);
        // Walking slowly into the band and back: the opaque/faded path
        // changes once each way, at two different distances.
        unsigned state = 255, changes = 0;
        float enter = 0.0f, leave = 0.0f;
        for (int pass = 0; pass < 2; ++pass)
            for (int i = 0; i <= 400; ++i) {
                const float d = pass == 0 ? 1000.0f + i * 0.5f : 1200.0f - i * 0.5f;
                const unsigned next = fadeWithHysteresis(actorOpacity(50.0f, d, c), state);
                if ((next == 255) != (state == 255)) {
                    ++changes;
                    (pass == 0 ? enter : leave) = d;
                }
                state = next;
            }
        assert(changes == 2 && enter > leave + 10.0f);
    }

    // Rule "farfade" (Alpha 25): an actor fades over the last 15 % before the
    // distance where the clipper's far plane cuts it; anything the clipper
    // cuts (near edge's depth along the view past the far plane) is already
    // at opacity 0, whatever the direction it is seen in.
    {
        assert(farBand(c) == 0.15f);
        // Scenery-sized (radius 1000): whole to 5100 of a 6000 far plane, gone at 6000.
        assert(actorOpacity(1000.0f, 5100.0f, c, 6000.0f) == 255);
        assert(actorOpacity(1000.0f, 5550.0f, c, 6000.0f) == 128);
        assert(actorOpacity(1000.0f, 6000.0f, c, 6000.0f) == 0);
        // Without a far plane: Alpha 24.
        assert(actorOpacity(1000.0f, 5999.0f, c) == 255);
        // A stone (size limit 1725) under a 1100 stage cull distance: the far plane comes first.
        assert(actorOpacity(50.0f, 935.0f, c, 1100.0f) == 255 && actorOpacity(50.0f, 1100.0f, c, 1100.0f) == 0);
        assert(actorOpacity(50.0f, 1050.0f, c, 1100.0f) < 128 && actorOpacity(50.0f, 1050.0f, c) == 255);
        // A villager under a 30000 far (cull factor 5 of 6000): Alpha 24's distance rules.
        assert(actorOpacity(346.0f, 2975.0f, c, 30000.0f) == actorOpacity(346.0f, 2975.0f, c));
        // Clip agreement: a sphere at direction (cos a, sin a) from the camera,
        // distance d to its centre, radius r; the clipper cuts it when the near
        // edge's depth d cos a - r passes the far plane.
        const float far = 6000.0f;
        for (float r = 10.0f; r < 3000.0f; r *= 1.7f)
            for (float a = 0.0f; a < 1.2f; a += 0.05f)
                for (float d = r + 1.0f; d < 3.0f * far; d += 37.0f) {
                    const bool clipped = d * std::cos(a) - r > far;
                    if (clipped) assert(actorOpacity(r, d - r, c, far) == 0);
                }
        // Monotone toward the far plane.
        unsigned last = 255;
        for (float d = 4000.0f; d <= 6100.0f; d += 5.0f) {
            const unsigned o = actorOpacity(1000.0f, d, c, 6000.0f);
            assert(o <= last);
            last = o;
        }
    }

    // Rule "bg" by distance (switch bgdist, Alpha 25): a room shape of radius
    // 50 is hidden past 2000 units (6 px by 240 x radius / distance) and,
    // once hidden, comes back only nearer than 1600 (1.25 x 6 px).
    {
        assert(!roomShapeSmall(50.0f, 1999.0f, 6.0f, false) && roomShapeSmall(50.0f, 2001.0f, 6.0f, false));
        assert(roomShapeSmall(50.0f, 1700.0f, 6.0f, true) && !roomShapeSmall(50.0f, 1599.0f, 6.0f, true));
        assert(!roomShapeSmall(50.0f, 1.0e6f, 0.0f, true));  // bg=0: never
        assert(!roomShapeSmall(50.0f, -10.0f, 6.0f, true));  // reaches the camera
        // Walking away and back slowly: the state changes once each way, at
        // two distances 400 units apart (no flicker at the limit).
        bool hidden = false;
        int changes = 0;
        float away = 0.0f, back = 0.0f;
        for (int pass = 0; pass < 2; ++pass)
            for (int i = 0; i <= 2000; ++i) {
                const float d = pass == 0 ? 1000.0f + i : 3000.0f - i;
                const bool next = roomShapeSmall(50.0f, d, 6.0f, hidden);
                if (next != hidden) {
                    ++changes;
                    (pass == 0 ? away : back) = d;
                }
                hidden = next;
            }
        assert(changes == 2 && away > 2000.0f && away < 2002.0f && back <= 1600.0f && back > 1598.0f);
        // Turning the camera does not change the distance: the same shape at
        // the same place seen at any angle gets the same answer (the depth
        // measure of tooSmall does not: 2001 units ahead it is hidden, at 60
        // degrees to the side its depth is about 1000 and it is drawn).
        for (float a = 0.0f; a < 1.2f; a += 0.1f) assert(roomShapeSmall(50.0f, 2001.0f, 6.0f, false));
    }

    // Rule "fade" for grass: the share kept falls without a step; 1500
    // tufts (a room's grass) thin about as the share says, and a tuft that
    // is thinned at a distance stays thinned farther away.
    {
        assert(foliageDensity(c, 500.0f) == 1.0f && foliageDensity(c, 600.0f) == 1.0f);
        assert(near(foliageDensity(c, 1400.0f), 0.35f) && foliageDensity(c, 2800.0f) == 0.0f);
        assert(near(foliageDensity(c, 1000.0f), 0.675f) && near(foliageDensity(c, 2100.0f), 0.175f));
        assert(foliageDensity(none, 1.0e6f) == 1.0f);
        float last = 1.0f;
        for (int d = 0; d <= 3000; d += 5) {
            const float k = foliageDensity(c, float(d));
            assert(k <= last && last - k <= 0.65f * 5.0f / 800.0f + 1e-5f);
            last = k;
        }
        const float distances[4] = {550.0f, 1000.0f, 1400.0f, 2100.0f};
        for (float d : distances) {
            int kept = 0;
            for (int i = 0; i < 1500; ++i) kept += !foliageThinned(c, d, i);
            assert(std::fabs(kept / 1500.0f - foliageDensity(c, d)) < 0.04f);
        }
        for (int i = 0; i < 1500; ++i)
            for (int d = 600; d < 2800; d += 50)
                assert(!foliageThinned(c, float(d), i) || foliageThinned(c, float(d + 50), i));
        for (int i = 0; i < 64; ++i) assert(!foliageThinned(none, 1.0e6f, i));
        for (int i = 0; i < 1500; ++i) {
            unsigned previous = 255, intermediate = 0;
            for (int d = 0; d <= 2800; d += 5) {
                const unsigned opacity = grassOpacity(c, float(d), i);
                assert(opacity <= previous && previous - opacity < 20);
                intermediate += opacity > 0 && opacity < 255;
                previous = opacity;
            }
            assert(previous == 0 && intermediate > 20);
            assert(grassOpacity(none, 1.0e6f, i) == 255);
        }
    }

    // Rule "fade" for shadows: the blob share reaches 1 exactly where the
    // step rules make a blob, and 0 a band before.
    {
        assert(shadowBlobShare(0.0f, 0.4f, 0.0f, 0.0f) == 0.0f);
        assert(shadowBlobShare(0.3f, 0.4f, 0.0f, 0.0f) == 0.0f);
        assert(near(shadowBlobShare(0.35f, 0.4f, 0.0f, 0.0f), 0.5f));
        assert(shadowBlobShare(0.4f, 0.4f, 0.0f, 0.0f) > 0.999f && shadowBlobShare(0.41f, 0.4f, 0.0f, 0.0f) == 1.0f);
        assert(shadowBlobShare(0.0f, 1.0f, 20.0f, 16.0f) == 0.0f);
        assert(near(shadowBlobShare(0.0f, 1.0f, 18.0f, 16.0f), 0.5f));
        assert(shadowBlobShare(0.0f, 1.0f, 16.0f, 16.0f) == 1.0f);
        assert(shadowBlobShare(0.0f, 1.0f, 18.0f, 0.0f) == 0.0f);      // shadowpx off
        assert(near(shadowBlobShare(0.375f, 0.4f, 19.0f, 16.0f), 0.75f) && near(shadowBlobShare(0.31f, 0.4f, 19.0f, 16.0f), 0.25f)); // the larger of the two
        // The step rule agrees: shadowTooSmall from 16 px down is share 1.
        const float k60b = pixelsPerUnit(1.0f / std::tan(60.0f * 3.14159265f / 180.0f));
        for (float depth = 2000.0f; depth < 4000.0f; depth += 10.0f) {
            const float px = 0.4f * 600.0f * k60b / depth;
            if (shadowTooSmall(600.0f, depth, k60b, 16.0f)) assert(shadowBlobShare(0.0f, 1.0f, px, 16.0f) == 1.0f);
        }
    }

    std::printf("native_lod_test: ok\n");
    return 0;
}
