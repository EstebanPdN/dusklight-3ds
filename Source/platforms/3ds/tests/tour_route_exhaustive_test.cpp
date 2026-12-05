// Proof by exhaustion of the angle helpers of the automatic test's routes (runtime/tour_route.hpp,
// protocol.md item P06). Every input of a finite domain is tried; nothing is sampled except where
// a comment says so.
//
// - wrapAngle: for every int in [-2^20, 2^20] the result is in [-32768, 32767] and is the same
//   angle (congruent modulo 65536); wrapping twice changes nothing.
// - angleError: for all 2^32 (target, current) pairs of binary angles the error is in
//   [-32768, 32767] and current + error is target: the shortest signed turn.
// - degreesToAngle(angleToDegrees(a)) == a for all 65536 angles.
// - YawBuckets: every angle falls in one of the 12 buckets, within 15 degrees of its centre, and
//   every centre falls in its own bucket. Counterexample found 2026-12-03: four angles just
//   past a boundary (2731, 19115, -13653, -30037) fell in the bucket before (offset 2730 instead of 2730.67).
// - walkLeg: for every route length 1..4096 and every tick, the leg is one of the four, legs never
//   go back, and a route of four ticks or more uses all four.
// - worldStick: for all 65536 headings relative to the camera, at every 61st camera yaw (1075 of
//   65536, the only sampled domain) and at unwrapped headings up to three turns, the stick decoded
//   the way Link decodes it points within the stick's own rounding of the heading, its length is
//   the magnitude within that rounding, and it equals story::steer (the formula it copies).
//
// A failure prints the input. Build: clang++ -std=c++20 -O2 (the 2^32 loop takes a few seconds).
#include "../runtime/tour_route.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>

using namespace dusk::native::route;

namespace {

int failures = 0;

void fail(const char* what, long long a, long long b, long long c = 0) {
    if (++failures <= 20) std::printf("COUNTEREXAMPLE %s: %lld %lld %lld\n", what, a, b, c);
}

// story::steer (runtime/story_benchmark.hpp), copied so this test needs no game header.
void steer(float dx, float dz, float forwardX, float forwardZ, std::int16_t& x, std::int16_t& y) {
    const float distance = std::hypot(dx, dz);
    const float cameraLength = std::hypot(forwardX, forwardZ);
    if (!std::isfinite(distance) || distance < 1 || !std::isfinite(cameraLength) || cameraLength < 0.5f) return;
    const float scale = 150 / (distance * cameraLength);
    x = std::int16_t(std::clamp((dz * forwardX - dx * forwardZ) * scale, -150.0f, 150.0f));
    y = std::int16_t(std::clamp((dx * forwardX + dz * forwardZ) * scale, -150.0f, 150.0f));
}

void wrapProperties() {
    for (int a = -(1 << 20); a <= (1 << 20); ++a) {
        const int w = wrapAngle(a);
        if (w < -32768 || w > 32767) fail("wrapAngle out of range", a, w);
        if (((a - w) & 0xffff) != 0) fail("wrapAngle changed the angle", a, w);
        if (wrapAngle(w) != w) fail("wrapAngle not idempotent", a, w);
    }
}

unsigned long long errorProperties() {
    unsigned long long pairs = 0;
    for (int target = -32768; target <= 32767; ++target) {
        for (int current = -32768; current <= 32767; ++current) {
            const int e = angleError(target, current);
            if (e < -32768 || e > 32767 || wrapAngle(current + e) != target) fail("angleError", target, current, e);
        }
        pairs += 65536;
    }
    return pairs;
}

void degreeProperties() {
    for (int a = -32768; a <= 32767; ++a) {
        const float d = angleToDegrees(a);
        if (d < -180.0f || d >= 180.0f) fail("angleToDegrees out of range", a, (long long)(d * 1000));
        if (degreesToAngle(d) != a) fail("degrees round trip", a, degreesToAngle(d));
    }
}

void bucketProperties() {
    // within half a bucket (65536 / 24 = 2730.67 units, 15 degrees) of the bucket's exact centre
    // b * 65536 / 12; compared in units of 1/12 so no rounding enters the check
    for (int a = -32768; a <= 32767; ++a) {
        const unsigned b = YawBuckets::bucketOf(a);
        if (b >= YawBuckets::count) { fail("bucket out of range", a, b); continue; }
        long long gap = (long long)(a & 0xffff) * 12 - (long long)b * fullTurn;   // twelfths of a unit
        gap = ((gap % (12LL * fullTurn)) + 18LL * fullTurn) % (12LL * fullTurn) - 6LL * fullTurn;
        if (2 * std::llabs(gap) > (long long)fullTurn) fail("angle further than 15 degrees from its bucket centre", a, b);
    }
    for (unsigned b = 0; b < YawBuckets::count; ++b)
        if (YawBuckets::bucketOf(YawBuckets::centre(b)) != b) fail("centre outside its bucket", b, YawBuckets::bucketOf(YawBuckets::centre(b)));
}

void legProperties() {
    for (unsigned length = 1; length <= 4096; ++length) {
        int previous = 0;
        bool seen[4]{};
        for (unsigned tick = 0; tick < length + 64; ++tick) {
            const int leg = walkLeg(tick, length);
            int index = leg == 0 ? 0 : leg == 16384 ? 1 : leg == -16384 ? 2 : leg == -32768 ? 3 : -1;
            if (index < 0) { fail("walkLeg not one of the four legs", length, tick, leg); break; }
            if (index < previous) fail("walkLeg went back", length, tick, index);
            previous = index;
            if (tick < length) seen[index] = true;
        }
        if (length >= 4 && !(seen[0] && seen[1] && seen[2] && seen[3])) fail("walkLeg missed a leg", length, 0);
    }
}

// Decoded heading of a stick relative to the camera: x = -sin r, y = cos r (Link adds half a
// turn to JUT's atan2(padX, -padY), which gives the same heading).
void stickCheck(int yaw, int cameraYaw, float magnitude) {
    std::int16_t x = 0, y = 0;
    worldStick(yaw, cameraYaw, magnitude, x, y);
    const double length = std::hypot(double(x), double(y));
    // each component is truncated toward zero: at most one unit each
    if (length > magnitude + 1e-3 || length < magnitude - std::sqrt(2.0) - 1e-3) fail("stick length", yaw, cameraYaw, (long long)(length * 1000));
    const double decoded = std::atan2(-double(x), double(y));
    const double wanted = double(angleError(yaw, cameraYaw)) * 2 * M_PI / fullTurn;
    double gap = std::fabs(std::remainder(decoded - wanted, 2 * M_PI));
    const double limit = std::asin(std::sqrt(2.0) / (magnitude - std::sqrt(2.0))) + 1e-4;
    if (gap > limit) fail("stick heading", yaw, cameraYaw, (long long)(gap * 1e6));
    if (magnitude == 150.0f) {
        constexpr float toRadians = 6.28318530718f / float(fullTurn);
        std::int16_t sx = 0, sy = 0;
        // a target 1000 units away: steer() ignores targets closer than one unit, and a float unit
        // vector can measure 0.99999994
        steer(1000.0f * std::sin(yaw * toRadians), 1000.0f * std::cos(yaw * toRadians),
              std::sin(cameraYaw * toRadians), std::cos(cameraYaw * toRadians), sx, sy);
        if (std::abs(sx - x) > 1 || std::abs(sy - y) > 1) fail("worldStick differs from story::steer", yaw, cameraYaw, (sx - x) * 1000 + (sy - y));
    }
}

unsigned long long stickProperties() {
    unsigned long long checked = 0;
    for (const float magnitude : {70.0f, 110.0f, 150.0f}) {
        for (int camera = -32768; camera <= 32767; camera += 61) {
            for (int relative = -32768; relative <= 32767; ++relative) {
                stickCheck(camera + relative, camera, magnitude);
                ++checked;
            }
        }
        // headings the routes build without wrapping (spawn yaw + a leg), up to three turns
        for (int yaw = -3 * fullTurn; yaw <= 3 * fullTurn; yaw += 7) {
            stickCheck(yaw, 12345, magnitude);
            ++checked;
        }
    }
    return checked;
}

}  // namespace

int main() {
    wrapProperties();
    const auto pairs = errorProperties();
    degreeProperties();
    bucketProperties();
    legProperties();
    const auto sticks = stickProperties();
    std::printf("tour route exhaustive: wrapAngle 2097153 values, angleError %llu pairs, 65536 degree round trips, "
                "12 buckets, walkLeg 4096 lengths, worldStick %llu inputs: %d counterexamples\n",
                pairs, sticks, failures);
    return failures ? 1 : 0;
}
