// A simulated Link (or wolf) for the host property tests of the action phase
// (tour_route_property_test.cpp rows L31 and L31b-drift,
// harness_rows_property_test.cpp row I-TEST-20). What is known of the game,
// kept pessimistic:
//   - an action lasts 8-35 ticks and a press during one is lost;
//   - a roll needs a run-up (A after `runUp` ticks of a held run along one
//     heading) and a free heading: up to two of the four sides (ahead, right,
//     left, back of the spawn heading) have a wall right at the action
//     phase's first place (a straight wall across that side); a roll that
//     heads mostly into a wall Link stands at does not start, and no move
//     takes Link through a wall (a run, a roll or a hop stops at it);
//   - a cut needs the sword (the wolf: a bite);
//   - a back jump or side hop (L held, the stick back or sideways, then A)
//     always starts, but goes where Link faces, which the test does not know:
//     a random direction;
//   - during a game event (eventTick) input is ignored and Link stands: the
//     action and the run stop.
// Place in world units with the spawn heading along +z (heading 0 = +z,
// 16384 = +x, as the game's yaw): a run moves 23 units a tick (the console
// log's speed=23.0), a roll 250-450 units over its ticks, a back jump or side
// hop 100-350, a cut 0-40. The place uses its own random stream, so the action
// starts are those of the model without a place (L29-L31 report numbers).
#pragma once
#include "tour_route.hpp"
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace dusk::native::simlink {
using namespace dusk::native::route;
struct Random {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return unsigned(next() % n); }
    int between(int lo, int hi) { return lo + int(below(unsigned(hi - lo + 1))); }
    double unit() { return double(next() >> 11) / double(1ull << 53); }
};
inline Random seeded(std::uint64_t seed) { return Random{seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull}; }
// The pad of one tick in world terms: keys, and the stick as a world heading
// relative to the spawn heading (or camera-relative values with L held, where
// the camera stands behind Link).
struct Pad { unsigned keys; bool world; int heading; float magnitude; int x, y; };
inline Pad padOf(const ActionInput& in) { return {in.keys, in.world, in.heading, in.magnitude, in.x, in.y}; }
constexpr double twoPi = 6.283185307179586;
struct Link {
    bool sword;
    unsigned blocked;  // bit k: roll heading k (ahead, right, left, back) runs into a wall
    int runUp;         // ticks of a held run before A rolls
    Random random;
    Random motion{seeded(0x51ed)};
    int acting{}, running{}, runHeading{-1};
    unsigned lastKeys{};
    unsigned starts{};
    bool wasActing{};
    double x{}, z{}, vx{}, vz{};
    static constexpr double runSpeed = 23.0;
    static void along(int heading, double distance, double& dx, double& dz) {
        const double a = double(heading) * twoPi / 65536.0;
        dx = std::sin(a) * distance; dz = std::cos(a) * distance;
    }
    // Side k's direction (ahead +z, right +x, left -x, back -z) and Link's
    // distance along it; a walled side's wall stands at 0 (the first place).
    static constexpr double sideX[4]{0, 1, -1, 0}, sideZ[4]{1, 0, 0, -1};
    double along(unsigned k) const { return x * sideX[k] + z * sideZ[k]; }
    bool walled(int heading) const {
        double dx, dz;
        along(heading, 1.0, dx, dz);
        for (unsigned k = 0; k < 4; ++k)
            if ((blocked >> k & 1u) && dx * sideX[k] + dz * sideZ[k] > 0.5 && along(k) >= -1.0) return true;
        return false;
    }
    void move(double dx, double dz) {
        x += dx; z += dz;
        for (unsigned k = 0; k < 4; ++k)
            if ((blocked >> k & 1u) && along(k) > 0) { const double over = along(k); x -= over * sideX[k]; z -= over * sideZ[k]; }
    }
    void startMotion(double distance, int heading, int ticks) {
        double dx, dz;
        along(heading, distance, dx, dz);
        vx = dx / ticks; vz = dz / ticks;
    }
    void tick(const Pad& pad) {
        const unsigned pressed = pad.keys & ~lastKeys;
        lastKeys = pad.keys;
        const bool moving = pad.world && pad.magnitude >= 100.0f;
        if (moving && pad.heading == runHeading) ++running;
        else { running = moving ? 1 : 0; runHeading = moving ? pad.heading : -1; }
        if (acting > 0) {
            --acting;  // a press during an action is lost
            move(vx, vz);
            if (!acting) vx = vz = 0;
        } else {
            bool start = false;
            int kind = 0;  // 1 roll, 2 hop, 3 cut
            if (pressed & actionKeyA) {
                if ((pad.keys & actionKeyL) && (pad.y <= -100 || std::abs(pad.x) >= 100)) { start = true; kind = 2; }  // back jump, side hop
                else if (moving && running > runUp && !walled(pad.heading)) { start = true; kind = 1; }  // a roll, unless into a wall
            }
            if (!start && (pressed & actionKeyB) && sword) { start = true; kind = 3; }  // a cut (the wolf: a bite)
            if (start) {
                acting = random.between(8, 35);
                const int anywhere = int(motion.below(65536)) - 32768;
                if (kind == 1) startMotion(250.0 + 200.0 * motion.unit(), pad.heading, acting);
                else if (kind == 2) startMotion(100.0 + 250.0 * motion.unit(), anywhere, acting);
                else startMotion(40.0 * motion.unit(), anywhere, acting);
            } else if (moving && !walled(pad.heading)) {
                double dx, dz;
                along(pad.heading, runSpeed, dx, dz);
                move(dx, dz);
            }
        }
        const bool now = acting > 0;
        if (now && !wasActing) ++starts;
        wasActing = now;
    }
    // A tick of a game event: input ignored, Link stands.
    void eventTick(const Pad& pad) {
        lastKeys = pad.keys;
        acting = 0; running = 0; runHeading = -1; vx = vz = 0;
        wasActing = false;
    }
};
}  // namespace dusk::native::simlink
