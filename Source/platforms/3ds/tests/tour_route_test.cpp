// Host test of runtime/tour_route.hpp (Tools/3ds/test_zone_harness.py builds
// and runs it): angles, the camera steering's learned sign and settling, the
// world-heading stick, the walk legs, the A/B block statistics, the yaw
// buckets, the coverage letters, the option words and the play-frames.csv
// harness columns (frame_telemetry.hpp: as many values as names).
#include "tour_route.hpp"
#include "frame_telemetry.hpp"
#include <cstdio>
#include <cstring>

using namespace dusk::native::route;
static int failures;
static void expect(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}

// A camera whose yaw follows the stick `lag` ticks late, easing toward a
// turn rate of stick*gain/4 units per tick (`ease` 1: at once), ignoring a
// stick below `dead` (negative gain: the stick turns it the other way).
// With `fixed`, any push past the dead zone turns it `fixed` units a tick
// (the game's camera: about 7.5 degrees a tick, at once; emulator 2026-12-03).
struct FakeCamera {
    int yaw{};
    int gain{};
    int lag{};
    float ease{1.0f};
    int dead{};
    int fixed{};
    float rate{};
    std::int16_t queue[8]{};
    void tick(std::int16_t stick) {
        for (int i = 7; i > 0; --i) queue[i] = queue[i - 1];
        queue[0] = stick;
        const int in = std::abs(queue[lag]) < dead ? 0 : queue[lag];
        const float wanted = fixed ? float(in > 0 ? fixed : in < 0 ? -fixed : 0) : float(in) * float(gain) / 4.0f;
        rate += (wanted - rate) * ease;
        yaw = wrapAngle(yaw + int(rate));
    }
};

static int steerTo(FakeCamera& camera, int target, int ticks, CameraSteer& steer) {
    for (int t = 0; t < ticks; ++t) {
        camera.tick(steer.command(target, camera.yaw, 364));
        steer.observe(camera.yaw);
        if (steer.settled(target, camera.yaw, 364)) return t;
    }
    return -1;
}

int main() {
    // Angles.
    expect(wrapAngle(0x18000) == -0x8000, "wrap past a turn");
    expect(degreesToAngle(90.0f) == 16384 && degreesToAngle(-90.0f) == -16384, "degrees to angle");
    expect(std::abs(angleToDegrees(16384) - 90.0f) < 1e-3f, "angle to degrees");
    expect(angleError(-32000, 32000) == 1536, "shortest turn across the wrap");

    // Steering: cameras that turn either way, slow or fast, late, easing,
    // with a dead zone: the sign and response are learned and every view is
    // reached and settled within 300 ticks (a camera whose smallest turn is
    // wider than the tolerance band cannot be, and is not asked here).
    // Fixed-speed cameras (`fixed` units a tick past the dead zone) settle
    // within half their step when that is wider than the tolerance, and the
    // final error is checked against the camera itself, not the steering's
    // own band.
    {
        int cases = 0, reached = 0, slowest = 0, slowestFixed = 0;
        const auto run = [&](FakeCamera camera, int bound, bool fixedSpeed) {
            CameraSteer steer;
            bool all = true;
            for (int target : {16384, -32768, -16384, 3000}) {
                steer.reset();
                const int at = steerTo(camera, target, 300, steer);
                ++cases;
                if (at < 0 || std::abs(angleError(target, camera.yaw)) > bound) { all = false; continue; }
                ++reached;
                (fixedSpeed ? slowestFixed : slowest) = std::max(fixedSpeed ? slowestFixed : slowest, at);
            }
            if (!all)
                std::printf("camera gain %d fixed %d lag %d ease %.2f dead %d: a view not reached\n", camera.gain, camera.fixed,
                            camera.lag, camera.ease, camera.dead);
            expect(((camera.fixed ? camera.fixed : camera.gain) > 0) == (steer.sign > 0), "steer learned the sign");
        };
        for (int gain : {8, 16, 40, 80, -8, -40, -80})
            for (int lag : {0, 1, 2, 3})
                for (float ease : {1.0f, 0.5f, 0.25f})
                    for (int dead : {0, 20, 40}) {
                        if (std::abs(gain) * dead / 4 > 364 * 2) continue;
                        run(FakeCamera{0, gain, lag, ease, dead}, 364, false);
                    }
        for (int fixed : {1365, -1365, 700, 2000})
            for (int lag : {0, 1, 2})
                for (float ease : {1.0f, 0.5f})
                    for (int dead : {0, 20})
                        run(FakeCamera{0, 0, lag, ease, dead, fixed}, std::max(364, std::abs(fixed) / 2 + 1), true);
        std::printf("steering: %d of %d views settled, slowest %d ticks (fixed-speed cameras %d)\n", reached, cases, slowest,
                    slowestFixed);
        expect(reached == cases, "every view settled");
    }
    // The game's camera as seen in the emulator (7.5 degrees a tick at once):
    // a view in a few dozen ticks, no back-and-forth while holding it.
    {
        FakeCamera camera{0, 0, 0, 1.0f, 10, 1365};
        CameraSteer steer;
        const int at = steerTo(camera, 16384 + 500, 300, steer);
        int flips = 0, last = 0;
        for (int t = 0; t < 60; ++t) {
            const auto stick = std::abs(angleError(16384 + 500, camera.yaw)) > 2 * steer.band(364)
                ? steer.command(16384 + 500, camera.yaw, 364) : std::int16_t(0);
            if (stick && last && (stick > 0) != (last > 0)) ++flips;
            if (stick) last = stick;
            camera.tick(stick);
            steer.observe(camera.yaw);
        }
        std::printf("game-like camera: a quarter turn settled in %d ticks, band %.1f degrees\n", at,
                    angleToDegrees(steer.band(364)));
        expect(at > 0 && at < 60 && flips == 0, "a fixed-speed camera settles without a limit cycle");
    }
    // Deterministic: the same answers give the same commands.
    {
        FakeCamera a{100, -17, 2, 0.5f, 20}, b{100, -17, 2, 0.5f, 20};
        CameraSteer sa, sb;
        bool same = true;
        for (int t = 0; t < 300; ++t) {
            const auto x = sa.command(-16384, a.yaw, 364), y = sb.command(-16384, b.yaw, 364);
            same = same && x == y;
            a.tick(x); b.tick(y); sa.observe(a.yaw); sb.observe(b.yaw);
        }
        expect(same && a.yaw == b.yaw, "steering is deterministic");
    }
    // A camera that never turns: the probe gives up after three pulses.
    {
        FakeCamera camera{0, 0, 0};
        CameraSteer steer;
        expect(steerTo(camera, 16384, 300, steer) < 0 && !steer.known && steer.probes == 3 && steer.gaveUp(),
               "a fixed camera is not steered");
    }

    // World-heading stick: the camera behind Link, a heading straight ahead
    // pushes up; a heading to the camera's right pushes right (story::steer's
    // convention: x = dz*fx - dx*fz).
    {
        std::int16_t x{}, y{};
        worldStick(0, 0, 150.0f, x, y);
        expect(x == 0 && y == 150, "ahead is up");
        worldStick(-32768, 0, 150.0f, x, y);
        expect(x == 0 && y == -150, "behind is down");
        worldStick(16384, 0, 150.0f, x, y);
        expect(x == -150 && y == 0, "a quarter turn is sideways");
        // The same world heading with the camera turned: a different stick,
        // the same direction in the world.
        worldStick(16384, 16384, 150.0f, x, y);
        expect(x == 0 && y == 150, "heading equals the camera: up");
    }

    // Walk legs.
    expect(walkLeg(0, 200) == 0 && walkLeg(50, 200) == 16384 && walkLeg(100, 200) == -16384 && walkLeg(199, 200) == -32768,
           "walk legs");
    expect(walkLeg(5, 3) == -32768, "walk legs with a tiny phase");

    // A/B blocks.
    expect(abState(0) == 0 && abState(1) == 1 && abState(2) == 0 && abState(3) == 1 && abState(4) == 0, "A/B states");
    {
        AbBlock block;
        for (unsigned i = 0; i < 100; ++i) block.add(10 + i, float(i + 1), 1, 2, 3, 4, 5, 6, 400 + i, 2);
        expect(block.pictures == 100 && block.ticks == 200 && block.firstFrame == 10 && block.lastFrame == 109, "block counts");
        expect(std::abs(block.mean(block.intervalSum) - 50.5f) < 1e-3f, "block mean");
        expect(block.p95() == 95.0f, "block p95");
        expect(std::abs(block.mean(block.draws) - 449.5f) < 1e-3f, "block draws");
        expect(std::abs(block.seconds - 5.05) < 1e-6, "block seconds");
        AbBlock empty;
        expect(empty.p95() == 0.0f && empty.mean(empty.intervalSum) == 0.0f, "empty block");
        AbBlock full;
        for (unsigned i = 0; i < AbBlock::capacity + 40; ++i) full.add(i, 1.0f, 0, 0, 0, 0, 0, 0, 0, 1);
        expect(full.pictures == AbBlock::capacity + 40 && full.p95() == 1.0f, "block past its capacity");
    }

    // Yaw buckets.
    expect(YawBuckets::bucketOf(0) == 0 && YawBuckets::bucketOf(degreesToAngle(14.0f)) == 0 &&
           YawBuckets::bucketOf(degreesToAngle(16.0f)) == 1 && YawBuckets::bucketOf(degreesToAngle(-14.0f)) == 0 &&
           YawBuckets::bucketOf(degreesToAngle(-16.0f)) == 11 && YawBuckets::bucketOf(degreesToAngle(180.0f)) == 6,
           "bucket of a heading");
    expect(YawBuckets::centre(3) == 16384 && YawBuckets::centre(6) == -32768, "bucket centres");
    {
        YawBuckets b;
        expect(b.worst() == -1, "no worst without pictures");
        for (unsigned i = 0; i < YawBuckets::count; ++i) {
            b.add(YawBuckets::centre(i), 30.0f + float(i == 7) * 20.0f);
            b.add(YawBuckets::centre(i), 30.0f);
        }
        b.add(YawBuckets::centre(2), 500.0f);  // one picture only: below `least`
        expect(b.worst(4) == -1 && b.worst(2) == 2, "worst counts its pictures");
        YawBuckets c;
        for (unsigned i = 0; i < YawBuckets::count; ++i)
            for (int k = 0; k < 3; ++k) c.add(YawBuckets::centre(i), 30.0f + float(i == 7) * 20.0f);
        expect(c.worst() == 7, "worst bucket");
    }

    // Coverage letters.
    {
        Coverage c;
        char text[7];
        c.text(text);
        expect(!std::strcmp(text, "wai..."), "coverage of nothing");
        c.walkDistance = 300; c.actions = 4; c.items = 2; c.enemySeen = true; c.targetPictures = 150; c.lockedPictures = 15;
        c.menuPhase = true; c.menuOpened = c.menuClosed = true; c.viewsAsked = 4; c.viewsReached = 4;
        c.text(text);
        expect(!std::strcmp(text, "WAITMV"), "coverage of everything");
        c.lockedPictures = 14; c.menuClosed = false; c.viewsReached = 3; c.wolf = true;
        c.text(text);
        expect(!std::strcmp(text, "WA.tmv") && c.menuState() == 2, "coverage partly");
    }

    // Options.
    {
        const char* text = "mode=everything first=88 ab=shadow,logic:crrall views=4\nsubviews=9 cases=12,40,12,88 x_views=3";
        expect(optionNumber(text, "views=", 0) == 4, "views= only at a word start");
        expect(optionNumber(text, "missing=", 7) == 7, "missing option");
        char word[64];
        expect(optionWord(text, "ab=", word, sizeof(word)) && !std::strcmp(word, "shadow,logic:crrall"), "ab words");
        expect(optionWord(text, "cases=", word, sizeof(word)) && !std::strcmp(word, "12,40,12,88"), "cases word");
        unsigned cases[4]{};
        expect(parseCases(word, cases, 4) == 3 && cases[0] == 12 && cases[1] == 40 && cases[2] == 88, "cases parsed, repeats dropped");
        unsigned few[2]{};
        expect(parseCases("5,6,7", few, 2) == 2 && few[1] == 6, "cases capacity");
        expect(parseCases("0,x", few, 2) == 0, "no valid case");
        char tiny[4];
        expect(optionWord(text, "mode=", tiny, sizeof(tiny)) && !std::strcmp(tiny, "eve"), "word truncated to its buffer");
    }

    // play-frames.csv's harness columns: one value per name, and the widest
    // record fits the forge port's 192-byte buffer.
    {
        const auto fields = [](const char* text) { int n = 1; for (; *text; ++text) n += *text == ','; return n; };
        dusk::native::HarnessPicture h;
        char out[256];
        dusk::native::formatHarnessColumns(out, sizeof(out), h);
        expect(out[0] == ',' && fields(dusk::native::harnessColumnNames) == 18 && fields(out + 1) == 18, "harness columns match their names");
        h.abBlock = 4; h.abState = 1; h.flags = 7; h.hudRecords = 255; h.syncCause = 9; h.view = 5;
        h.recMiss = h.tapeMiss = h.texDecodes = h.sdReads = h.creates = h.syncStalls = 65535;
        h.texDecode10us = h.sdRead10us = h.syncStall10us = h.routeTick = 65535;
        const int widest = dusk::native::formatHarnessColumns(out, sizeof(out), h);
        expect(widest < 192 && fields(out + 1) == 18, "the widest harness record fits");
    }

    std::printf(failures ? "fail\n" : "pass\n");
    return failures ? 1 : 0;
}
