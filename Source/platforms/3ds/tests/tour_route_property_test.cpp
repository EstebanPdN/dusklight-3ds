// Property tests of the harness items L29-L31 (protocol.md), on the shipped
// headers: runtime/tour_route.hpp (the action slots, the view turn with the
// body first) and runtime/core_idle.hpp (the idle counters' arithmetic).
// Built and run by Tools/3ds/test_zone_harness.py (case tour_route_properties,
// clang++ with ASan/UBSan). Fixed-seed xorshift; a failure prints
// COUNTEREXAMPLE <row> ... seed=N and the program exits 1. Each row has a
// negative control that must fail the same property:
//   L31  the action phase's slots against a simulated Link (an action lasts
//        8-35 ticks, a press during one is lost, a roll needs a run-up and a
//        free heading, a cut needs the sword): at least 3 action starts with
//        up to two of four roll headings blocked and no sword. Control: the
//        pattern before L31 (A every 20 ticks while walking ahead, B every 12).
//   L31b the action phase stays near its first place (actionPlan, console
//        case 82): the farthest the simulated Link goes stays within a bound
//        of one slot's reach past actionHomeRadius. Control: the schedule
//        without the plan.
//   L30  view turns against a simulated wolf camera (the C-stick reaches only
//        so far from the body and springs back behind it at rest; it chases
//        the body while the body turns): 4 of 4 views. Control: view_body=0.
//   L30b the console's wolf camera (run 17353733, case 396): a push turns it
//        by a curve, not one speed past a dead zone, it falls back a little
//        after a push and creeps on after a pulse; fitted to the run and
//        random around it, pictures of 1-2 ticks: 4 of 4 views. Control: the
//        steering before L30b (CameraSteer::linear), which gives the
//        console's 2 of 4 with views 2 and 3 16.0 degrees short.
//   L29  the counting loop's sum and the per-phase book, with the 32-bit
//        counter wrapping: exact against a 64-bit truth. Control: the book's
//        difference taken without the 32-bit wrap.
//
// Usage: tour-route-properties [ROW]   (only that row)
#include "tour_route.hpp"
#include "core_idle.hpp"
#include "simulated_link.hpp"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace dusk::native::route;
namespace coreidle = dusk::native::coreidle;
namespace simlink = dusk::native::simlink;

namespace {
struct Random {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return unsigned(next() % n); }
    int between(int lo, int hi) { return lo + int(below(unsigned(hi - lo + 1))); }
    double unit() { return double(next() >> 11) / double(1ull << 53); }
};
Random seeded(std::uint64_t seed) { return Random{seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull}; }
int failures = 0;
void fail(const char* row, const std::string& what, std::uint64_t seed) {
    if (++failures <= 30) std::printf("COUNTEREXAMPLE %s %s seed=%llu\n", row, what.c_str(), static_cast<unsigned long long>(seed));
}
std::string format(const char* fmt, ...) {
    char text[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    return text;
}
constexpr double pi = 3.14159265358979323846;
}

// ======================= L31: the action phase ==============================
namespace l31 {
// The pad and the simulated Link: simulated_link.hpp (shared with
// harness_rows_property_test.cpp I-TEST-20).
using simlink::Pad;
using simlink::Link;
using Pattern = Pad (*)(unsigned tick, unsigned length);
Pad shipped(unsigned tick, unsigned length) { return simlink::padOf(actionInput(tick, length)); }
// The action phase before L31 (dev_console.cpp harnessMovement, 2026-12-03).
Pad before(unsigned f, unsigned n) {
    const auto pulse = [&](unsigned period, unsigned offset) { return (f + period - offset) % period < 3; };
    Pad pad{};
    if (f * 2 < n) { pad.world = true; pad.heading = 0; pad.magnitude = 150.0f; if (pulse(20, 6)) pad.keys |= actionKeyA; }
    else if (pulse(12, 0)) pad.keys |= actionKeyB;
    return pad;
}
unsigned simulate(Pattern pattern, unsigned length, Link link) {
    for (unsigned t = 0; t < length; ++t) link.tick(pattern(t, length));
    // The phase ends; what started counts (dev_console counts starts in the phase).
    return link.starts;
}
struct Result { unsigned long long runs, below3; };
Result sweep(Pattern pattern, unsigned firstLength, unsigned lastLength, unsigned seeds, bool report) {
    Result r{};
    for (unsigned seed = 1; seed <= seeds; ++seed) {
        auto random = seeded(seed);
        // Up to two of the four roll headings blocked, the sword or not.
        unsigned blocked = 0;
        for (unsigned walls = random.below(3); walls; --walls) blocked |= 1u << random.below(4);
        Link link{random.below(2) != 0, blocked, random.between(2, 9), simlink::seeded(seed ^ 0xabcdef)};
        for (unsigned length = firstLength; length <= lastLength; length += 40) {
            const unsigned n = simulate(pattern, length, link);
            ++r.runs;
            if (n < 3) {
                ++r.below3;
                if (report) fail("L31", format("length %u, sword %d, blocked %x, run-up %d: %u action starts", length, int(link.sword),
                                               blocked, link.runUp, n), seed);
            }
        }
    }
    return r;
}
void run(std::string& summary) {
    // The slots: one press each, at least 36 ticks between presses (an action
    // of up to 35 ticks ends before the next press), nothing pressed past the
    // last whole slot, the same input for the same tick.
    unsigned minGap = ~0u, slotsSeen = 0;
    for (unsigned length = 6 * actionSlotTicks; length <= 2000; length += 7) {
        int lastPress = -1000;
        unsigned presses = 0, lastKeys = 0;
        for (unsigned t = 0; t < length; ++t) {
            const auto in = actionInput(t, length);
            const unsigned pressed = in.keys & ~lastKeys & (actionKeyA | actionKeyB);
            lastKeys = in.keys;
            if (pressed) {
                if (lastPress >= 0) minGap = std::min(minGap, unsigned(int(t) - lastPress));
                lastPress = int(t);
                ++presses;
                if (t % actionSlotTicks != actionPressTick(actionKind(t / actionSlotTicks)))
                    fail("L31", format("length %u: a press at tick %u, not at its slot's press tick", length, t), length);
            }
            if (t >= length / actionSlotTicks * actionSlotTicks && (in.keys || in.world || in.x || in.y))
                fail("L31", format("length %u: input at tick %u past the last whole slot", length, t), length);
        }
        if (presses != length / actionSlotTicks) fail("L31", format("length %u: %u presses for %u slots", length, presses, length / actionSlotTicks), length);
        slotsSeen += presses;
    }
    if (minGap < 36) fail("L31", format("two presses only %u ticks apart", minGap), 0);
    // The simulated Link, every phase length from 6 slots to 18 (240-720 ticks).
    const auto shippedResult = sweep(shipped, 6 * actionSlotTicks, 18 * actionSlotTicks, 4000, true);
    // Negative control: the pattern before L31 at the emulator runs' 72 ticks
    // and at the protocol's 180.
    const auto old72 = sweep(before, 72, 72, 4000, false), old180 = sweep(before, 180, 180, 4000, false);
    if (!old72.below3) fail("L31", "negative control: the old pattern gave 3 actions in every 72-tick run", 0);
    std::printf("L31 action slots: %u presses checked, closest %u ticks apart; simulated Link %llu runs (4000 seeds x 13 lengths, "
                "8-35 tick actions, up to 2 of 4 headings walled, sword or not): %llu below 3 actions; negative control, "
                "the old pattern: %llu of %llu runs below 3 at 72 ticks, %llu of %llu at 180\n",
                slotsSeen, minGap, shippedResult.runs, shippedResult.below3, old72.below3, old72.runs, old180.below3, old180.runs);
    summary += format(" L31 %llu runs, %llu below 3 (old pattern %llu of %llu);", shippedResult.runs, shippedResult.below3,
                      old72.below3, old72.runs);
}
}

// ======================= L31b: the action phase stays near its start ========
// Console case 82 (F_SP103 room 0, run c8fbeffa): in the 240-tick action
// phase the rolls and hops carried Link about 950 units into an exit. Each
// slot is now planned at its first tick from where Link stands
// (tour_route.hpp actionPlan): farther than actionHomeRadius from the phase's
// first place, a roll back toward it; nearer, the slot's own action.
// Property over the simulated Link (simulated_link.hpp,
// places and walls included), 4000 seeds x 13 lengths (6-18 slots): the
// farthest Link goes from the phase's first place is at most
//   actionHomeRadius + reach,  reach = 16 ticks of run-up x 23 units + 450,
// the most one slot moves him (the stick is held to the press + 6, then the
// longest roll; a hop or a cut moves less and has no run-up). Why: a slot
// that begins within the radius moves Link at most `reach` (an action still
// running when the next slot begins is its own slot's); one that begins
// farther runs and rolls along the line back to the place, so it ends no
// farther than it began or than `reach` past the place. And at least 3
// actions as before (L31). Negative control: the schedule without the plan
// (the L31 pattern, slots in turn) goes past that bound.
namespace drift {
using simlink::Link;
constexpr double longestRoll = 450.0, runUp = 16 * simlink::Link::runSpeed;
constexpr double bound = double(actionHomeRadius) + runUp + longestRoll;
struct Result { unsigned long long runs, below3, beyond; double worst, sum; std::vector<double> maxima; };
Result sweep(bool planned, bool report) {
    Result r{};
    for (unsigned seed = 1; seed <= 4000; ++seed) {
        auto random = seeded(seed);
        unsigned blocked = 0;
        for (unsigned walls = random.below(3); walls; --walls) blocked |= 1u << random.below(4);
        const Link start{random.below(2) != 0, blocked, random.between(2, 9), simlink::seeded(seed ^ 0xabcdef)};
        for (unsigned length = 6 * actionSlotTicks; length <= 18 * actionSlotTicks; length += 40) {
            Link link = start;
            link.motion = simlink::seeded(seed * 131 + length);
            ActionPlan plan{};
            double farthest = 0;
            for (unsigned t = 0; t < length; ++t) {
                const unsigned slot = t / actionSlotTicks;
                if (t % actionSlotTicks == 0)
                    plan = planned ? actionPlan(slot, float(-link.x), float(-link.z), 0) : scheduledPlan(slot);
                link.tick(simlink::padOf(actionInput(t, length, plan)));
                farthest = std::max(farthest, std::hypot(link.x, link.z));
            }
            ++r.runs;
            r.maxima.push_back(farthest);
            r.sum += farthest;
            r.worst = std::max(r.worst, farthest);
            if (link.starts < 3) {
                ++r.below3;
                if (report) fail("L31b", format("length %u, sword %d, blocked %x, run-up %d: %u action starts", length, int(link.sword),
                                                blocked, link.runUp, link.starts), seed);
            }
            if (farthest > bound) {
                ++r.beyond;
                if (report) fail("L31b", format("length %u, blocked %x: Link %.0f units from the phase's first place (bound %.0f)", length,
                                                blocked, farthest, bound), seed);
            }
        }
    }
    std::sort(r.maxima.begin(), r.maxima.end());
    return r;
}
double quantile(const Result& r, double q) { return r.maxima.empty() ? 0.0 : r.maxima[std::size_t(q * double(r.maxima.size() - 1))]; }
void run(std::string& summary) {
    // The plan's own rule, over a grid of places: farther than the radius a roll
    // toward the place; nearer, the slot's own action.
    unsigned long long places = 0;
    for (int ix = -40; ix <= 40; ++ix)
        for (int iz = -40; iz <= 40; ++iz)
            for (unsigned slot = 0; slot < 8; ++slot) {
                const float toX = float(ix) * 7.3f, toZ = float(iz) * 7.3f;
                const auto plan = actionPlan(slot, toX, toZ, 0);
                const double distance = std::hypot(toX, toZ);
                ++places;
                if (distance <= actionHomeRadius) {
                    const auto own = scheduledPlan(slot);
                    if (plan.kind != own.kind || plan.heading != own.heading || plan.home)
                        fail("L31b", format("slot %u at %.1f units: not the slot's own action", slot, distance), slot);
                    continue;
                }
                double dx, dz;
                simlink::Link::along(plan.heading, 1.0, dx, dz);
                const double toward = (dx * toX + dz * toZ) / distance;
                if (plan.kind != rollAhead || !plan.home || toward < 0.9999)
                    fail("L31b", format("slot %u at %.1f units: not a roll home (it heads %.4f toward the place)", slot, distance, toward), slot);
            }
    const auto planned = sweep(true, true), old = sweep(false, false);
    if (!old.beyond) fail("L31b", "negative control: the schedule without the plan stayed within the bound in every run", 0);
    std::printf("L31b action drift: %llu places x slots of the plan's rule; simulated Link %llu runs (4000 seeds x 13 lengths, places "
                "and walls): farthest from the phase's first place max %.0f, p95 %.0f, median %.0f, mean %.0f units (bound %.0f), "
                "%llu beyond, %llu below 3 actions; negative control, the schedule without the plan: max %.0f, p95 %.0f, median %.0f, "
                "mean %.0f, %llu of %llu runs beyond the bound\n",
                places, planned.runs, planned.worst, quantile(planned, 0.95), quantile(planned, 0.5), planned.sum / double(planned.runs),
                bound, planned.beyond, planned.below3, old.worst, quantile(old, 0.95), quantile(old, 0.5), old.sum / double(old.runs),
                old.beyond, old.runs);
    summary += format(" L31b drift max %.0f of bound %.0f, %llu beyond (no plan: %llu of %llu beyond, max %.0f);", planned.worst, bound,
                      planned.beyond, old.beyond, old.runs, old.worst);
}
}

// ======================= L30: wolf views =====================================
namespace l30 {
// A camera that rests behind the body: the C-stick turns it at a fixed speed
// past its dead zone, ever less the farther it is from behind the body (at
// most `reach` away), and without a push it goes back behind the body after
// `springDelay` ticks; while the body turns it follows it (`chase`).
// L30b, the console's camera (run 17353733, case 396): `graded` turns it
// step * ((push - dead) / (full - dead))^power a tick (not one speed past the
// dead zone), `recoil` units back on the first tick after a push, then
// `creep` units a tick on for `creepTicks` ticks.
struct World {
    double camera;  // yaw, binary angle units (not wrapped)
    int body;
    int turnRate, step, reach, springDelay, dead, sign, lag;
    double spring, chase;
    bool graded{};
    int full{140};
    double power{1.0};
    int recoil{}, creep{}, creepTicks{};
    int idle{}, lastDir{};
    std::int16_t queue[4]{};
    int cameraYaw() const { return wrapAngle(int(std::lround(camera))); }
    double response(int in) const {
        if (!graded) return step;
        return step * std::min(1.0, std::pow(double(std::abs(in) - dead) / double(full - dead), power));
    }
    void tick(std::int16_t cstick, std::int16_t circleX, std::int16_t circleY) {
        for (int i = 3; i > 0; --i) queue[i] = queue[i - 1];
        queue[0] = cstick;
        const int in = std::abs(queue[lag]) <= dead ? 0 : queue[lag];
        bool turning = false;
        if (std::hypot(double(circleX), double(circleY)) > 20.0) {
            // worldStick's inverse: heading = camera + atan2(-x, y).
            const int heading = wrapAngle(cameraYaw() + int(std::lround(std::atan2(-double(circleX), double(circleY)) * 32768.0 / pi)));
            const int turn = std::clamp(angleError(heading, body), -turnRate, turnRate);
            body = wrapAngle(body + turn);
            turning = turn != 0;
        }
        double off = double(angleError(cameraYaw(), body));
        // Opposite the body it swings back one way (no balance point at 180 degrees).
        if (std::abs(off) > 30000.0) off = std::abs(off);
        if (in) {
            idle = 0;
            const double dir = (in > 0 ? 1.0 : -1.0) * sign;
            double move = dir * response(in);
            if ((off > 0) == (dir > 0)) move *= std::max(0.0, 1.0 - std::abs(off) / reach);  // less the farther out
            camera += move;
            lastDir = dir > 0 ? 1 : -1;
        } else {
            ++idle;
            if (turning) camera -= off * chase;
            else if (idle > springDelay) camera -= off * spring;
            if (lastDir && idle == 1) camera -= lastDir * recoil;
            else if (lastDir && idle <= creepTicks + 1) camera += lastDir * creep;
        }
    }
};
World randomWorld(Random& r) {
    World w{};
    w.body = wrapAngle(int(r.next()));
    w.turnRate = r.between(600, 3000);
    // Up to 9 degrees a tick (the game's: 7.5). A camera that turns more than
    // the coarse threshold (10 degrees) in one tick is outside the steering
    // (a known limit of CameraSteer, not of the body turn).
    w.step = r.between(700, 1640);
    const bool limited = r.below(5) != 0;
    w.reach = limited ? r.between(degreesToAngle(55.0f), degreesToAngle(100.0f)) : 32768;
    w.spring = r.below(4) ? 0.02 + 0.23 * r.unit() : 0.0;
    w.springDelay = r.between(0, 40);
    w.chase = 0.03 + 0.27 * r.unit();
    w.dead = r.between(0, 30);
    w.sign = r.below(2) ? 1 : -1;
    w.lag = r.between(0, 2);
    w.camera = double(w.body + r.between(-w.reach / 2, w.reach / 2));
    return w;
}
// The still program's four views (dev_console.cpp stillProgram and
// stillProgramPad): spawn camera + 0/90/180/270 degrees, a turn of at most
// 240 ticks, a hold of 100. The pad steers every tick; the program decides at
// the end of a picture (`pictures`: 1 or 2 ticks each at random, as the
// console's 30 Hz logic at 20-30 pictures a second; none: one tick each).
// `linear`: the steering before L30b. `errors`: each view's final error
// (reached minus target, as view-results.csv error_deg).
unsigned views(World w, bool body, unsigned& slowest, unsigned& atLimit, bool linear = false, Random* pictures = nullptr,
               float* errors = nullptr) {
    CameraSteer camera;
    camera.linear = linear;
    camera.observe(w.cameraYaw());
    const int spawn = w.cameraYaw();
    unsigned reached = 0;
    const auto picture = [&] { return pictures && pictures->below(2) ? 2 : 1; };
    for (int v = 0; v < 4; ++v) {
        const int target = wrapAngle(spawn + v * 16384);
        BodyTurn turn;
        camera.reset();
        turn.start(body);
        unsigned ticks = 0;
        for (bool done = false; !done && ticks < 240;) {
            for (int k = picture(); k > 0; --k, ++ticks) {
                std::int16_t x = 0, y = 0;
                const auto c = viewTurnPad(camera, turn, target, w.body, w.cameraYaw(), 364, x, y);
                w.tick(c, x, y);
                camera.observe(w.cameraYaw());
            }
            done = viewTurnDone(camera, turn, target, w.cameraYaw(), 364);
        }
        slowest = std::max(slowest, ticks);
        atLimit += ticks >= 240;
        for (int t = 0; t < 100;)
            for (int k = picture(); k > 0; --k, ++t) {
                w.tick(viewHoldPad(camera, target, w.cameraYaw(), 364), 0, 0);
                camera.observe(w.cameraYaw());
            }
        reached += viewReached(camera, target, w.cameraYaw(), 364);
        if (errors) errors[v] = angleToDegrees(angleError(w.cameraYaw(), target));
    }
    return reached;
}
void run(std::string& summary) {
    unsigned long long worlds = 0, short4 = 0, controlShort = 0, limitedWorlds = 0;
    unsigned slowest = 0, ignored = 0, atLimit = 0, ignoredLimit = 0;
    for (unsigned seed = 1; seed <= 20000; ++seed) {
        auto r = seeded(seed);
        const World w = randomWorld(r);
        ++worlds;
        const unsigned got = views(w, true, slowest, atLimit);
        if (got != 4) {
            ++short4;
            fail("L30", format("turn %d step %d reach %.1f spring %.3f delay %d chase %.3f dead %d sign %d lag %d: %u of 4 views",
                               w.turnRate, w.step, angleToDegrees(w.reach), w.spring, w.springDelay, w.chase, w.dead, w.sign, w.lag, got), seed);
        }
        // Negative control: the C-stick alone, on cameras that spring back
        // and reach less than a quarter turn from the body.
        if (w.reach < degreesToAngle(86.0f) && w.spring > 0) {
            ++limitedWorlds;
            if (views(w, false, ignored, ignoredLimit) != 4) ++controlShort;
        }
    }
    if (!controlShort) fail("L30", "negative control: the C-stick alone reached 4 of 4 views on every springing camera", 0);
    std::printf("L30 wolf views: %llu simulated cameras (reach 55-100 degrees or none, spring back 0-0.25 a tick after 0-40 ticks, "
                "chase 0.03-0.3, dead zone 0-30, either sign, 0-2 ticks late): %llu below 4 of 4 views, slowest turn %u ticks, %u of %llu "
                "turns ended at turn_ticks (reached during the hold); negative control view_body=0: %llu of %llu springing cameras below 4 of 4\n",
                worlds, short4, slowest, atLimit, worlds * 4, controlShort, limitedWorlds);
    summary += format(" L30 %llu cameras, %llu below 4/4 (view_body=0: %llu of %llu);", worlds, short4, controlShort, limitedWorlds);
}

// L30b: the console's camera (run 17353733, tree build b1203d-tree, case 396
// F_SP115 room 0, the wolf, view_body=1). What the route log shows, replayed
// through the steering: the wolf's body reached every view (within 1.6
// degrees); the camera hardly followed it (about 0.7 degrees a tick while the
// body turned 7.5) and did not spring back at rest; a push turned it the same
// tick, by a curve (about 6 units a tick at 44, 127 at 70, 263 at 83, 451 at
// 95, 807 at 109, 1383 from about 120 on), with 5-11 units back on the next
// tick and a creep of 5-8 units a tick after a pulse. The views behind the
// spawn camera stopped 16.0 degrees short: see tour_route.hpp CameraSteer.
// The fitted camera (`fitted`) and random cameras around it: graded response
// (dead zone 25-55, full 100-140, power 1.5-3.5, top speed 4-9 degrees a
// tick), recoil 0-12, creep 0-9 for 0-30 ticks, chase 0.003-0.05, no spring
// (cameras that spring back: row L30), 0-1 tick late, either sign, reach
// 60-100 degrees or none, pictures of 1-2 ticks. All four views must be reached; negative control:
// the steering before L30b (`linear`) on the same cameras, and on the fitted
// one the console's own result (2 of 4, views 2 and 3 about 16 degrees short).
World fitted() {
    World w{};
    w.body = degreesToAngle(48.94f);
    w.camera = double(degreesToAngle(49.10f));
    w.turnRate = 1365;  // 7.5 degrees a tick
    w.step = 1385;
    w.graded = true;
    w.dead = 38;
    w.full = 125;
    w.power = 2.6;  // 103 units a tick at 70, 250 at 83, 461 at 95, 817 at 109 (console: 127, 263, 451, 807)
    w.reach = 32768;
    w.spring = 0.0;
    w.springDelay = 0;
    w.chase = 0.009;
    w.sign = 1;
    w.lag = 0;
    w.recoil = 6;
    w.creep = 5;
    w.creepTicks = 5;
    return w;
}
World randomConsole(Random& r) {
    World w{};
    w.body = wrapAngle(int(r.next()));
    w.turnRate = r.between(900, 2000);
    w.step = r.between(728, 1640);
    w.graded = true;
    w.dead = r.between(25, 55);
    w.full = r.between(100, 140);
    w.power = 1.5 + 2.0 * r.unit();
    w.reach = r.below(3) ? r.between(degreesToAngle(60.0f), degreesToAngle(100.0f)) : 32768;
    w.spring = 0.0;  // the console's camera stayed where it was put (springing cameras: row L30)
    w.chase = 0.003 + 0.047 * r.unit();
    w.sign = r.below(2) ? 1 : -1;
    w.lag = r.between(0, 1);
    w.recoil = r.between(0, 12);
    w.creep = r.between(0, 9);
    w.creepTicks = r.between(0, 30);
    w.camera = double(w.body + r.between(-w.reach / 4, w.reach / 4));
    return w;
}
void run30b(std::string& summary) {
    // The fitted camera: the console's result with the old steering, 4 of 4 with the new.
    float before[4]{}, after[4]{};
    unsigned slowest = 0, atLimit = 0, ignored = 0, ignoredLimit = 0;
    const unsigned fittedBefore = views(fitted(), true, ignored, ignoredLimit, true, nullptr, before);
    const unsigned fittedAfter = views(fitted(), true, slowest, atLimit, false, nullptr, after);
    if (fittedAfter != 4)
        fail("L30b", format("fitted console camera: %u of 4 views (%.1f %.1f %.1f %.1f)", fittedAfter, after[0], after[1], after[2], after[3]), 0);
    if (fittedBefore == 4)
        fail("L30b", "negative control: the steering before L30b reached 4 of 4 views on the fitted console camera", 0);
    // The same camera at the console's picture rate (1-2 ticks a picture), 200 groupings.
    unsigned groupedAfter = 0, groupedBefore = 0;
    for (unsigned g = 1; g <= 200; ++g) {
        auto a = seeded(g), b = seeded(g);
        groupedAfter += views(fitted(), true, slowest, atLimit, false, &a) == 4;
        groupedBefore += views(fitted(), true, ignored, ignoredLimit, true, &b) == 4;
    }
    if (groupedAfter != 200) fail("L30b", format("fitted console camera, 1-2 ticks a picture: %u of 200 groupings 4 of 4", groupedAfter), 0);
    unsigned long long worlds = 0, short4 = 0, controlShort = 0;
    for (unsigned seed = 1; seed <= 20000; ++seed) {
        auto r = seeded(seed ^ 0x30b30bull);
        const World w = randomConsole(r);
        auto pictures = seeded(seed * 7 + 1);
        ++worlds;
        float errors[4]{};
        const unsigned got = views(w, true, slowest, atLimit, false, &pictures, errors);
        if (got != 4) {
            ++short4;
            fail("L30b", format("step %d dead %d full %d power %.2f reach %.1f spring %.3f chase %.3f recoil %d creep %d/%d sign %d lag %d: "
                                "%u of 4 views (%.1f %.1f %.1f %.1f)",
                                w.step, w.dead, w.full, w.power, angleToDegrees(w.reach), w.spring, w.chase, w.recoil, w.creep,
                                w.creepTicks, w.sign, w.lag, got, errors[0], errors[1], errors[2], errors[3]), seed);
        }
        auto again = seeded(seed * 7 + 1);
        if (views(w, true, ignored, ignoredLimit, true, &again) != 4) ++controlShort;
    }
    if (!controlShort) fail("L30b", "negative control: the steering before L30b reached 4 of 4 views on every console-like camera", 0);
    std::printf("L30b console camera: fitted to run 17353733 case 396: %u of 4 views (errors %.1f %.1f %.1f %.1f degrees), "
                "4 of 4 in %u of 200 groupings of 1-2 ticks a picture; "
                "negative control, the steering before L30b: %u of 4 (errors %.1f %.1f %.1f %.1f; console: 2 of 4, -1.8 -0.1 -16.0 -16.0), "
                "4 of 4 in %u of 200 groupings; %llu random console-like cameras (graded push, dead zone 25-55, recoil 0-12, creep 0-9 for 0-30 ticks, chase 0.003-0.05, "
                "pictures of 1-2 ticks): %llu below 4 of 4, slowest turn %u ticks, %u turns at turn_ticks; negative control: %llu of %llu "
                "below 4 of 4\n",
                fittedAfter, after[0], after[1], after[2], after[3], groupedAfter, fittedBefore, before[0], before[1], before[2], before[3],
                groupedBefore, worlds,
                short4, slowest, atLimit, controlShort, worlds);
    summary += format(" L30b fitted %u/4 (before %u/4), %llu console cameras, %llu below 4/4 (before L30b: %llu);", fittedAfter,
                      fittedBefore, worlds, short4, controlShort);
}
}

// ======================= L29: idle counters ==================================
namespace l29 {
// The book's difference without the 32-bit wrap (the negative control).
struct NoWrapBook : coreidle::Book {
    void mark(std::uint64_t now, const std::uint32_t* units, unsigned next) {
        if (!open) return;
        if (label < labels) {
            wall[label] += now - lastWall;
            for (unsigned c = 0; c < coreidle::maxCores; ++c)
                if (cores >> c & 1u) idle[label][c] += (std::uint64_t(units[c]) - lastUnits[c]) << coreidle::unitShift;
        }
        lastWall = now;
        for (unsigned c = 0; c < coreidle::maxCores; ++c) lastUnits[c] = units[c];
        label = next;
    }
};
template <class B>
unsigned long long check(std::uint64_t seed, bool report, unsigned long long& reads) {
    auto r = seeded(seed);
    // Two counted cores; each core's counting thread reads the tick in runs
    // of short steps (it had the core) and is preempted for long gaps.
    const unsigned mask = r.below(2) ? 0x5u : 0x1u | (1u << r.between(2, 3));
    coreidle::Clock clocks[coreidle::maxCores];
    std::uint64_t truthIdle[coreidle::maxCores]{}, at[coreidle::maxCores]{};
    std::uint32_t units[coreidle::maxCores]{};
    // Start near the 32-bit wrap of the units half of the time.
    const std::uint64_t start = 1000 + (r.below(2) ? ((std::uint64_t(0xffffffffu) - r.below(400000)) << coreidle::unitShift) : 0);
    // How often another thread takes the core: never, sometimes, mostly.
    const unsigned preempt = 1u << r.below(5);  // one read in 1, 2, 4, 8 or 16
    for (unsigned c = 0; c < coreidle::maxCores; ++c)
        if (mask >> c & 1u) {
            clocks[c].idle = start;  // as if it had counted that long already
            clocks[c].last = 0; clocks[c].started = true;
            units[c] = clocks[c].step(0);
            truthIdle[c] = start;
        }
    B book;
    book.begin(0, units, mask, 0);
    std::uint64_t now = 0, labelStart = 0, wallTruth[coreidle::Book::labels]{}, idleTruth[coreidle::Book::labels][coreidle::maxCores]{},
                  idleAtMark[coreidle::maxCores]{};
    for (unsigned c = 0; c < coreidle::maxCores; ++c) idleAtMark[c] = truthIdle[c] >> coreidle::unitShift;
    unsigned label = 0;
    unsigned long long problems = 0;
    for (unsigned phase = 0; phase < 12; ++phase) {
        const std::uint64_t until = now + 1000 + r.below(8000000);  // up to 30 ms of the 268 MHz clock
        for (unsigned c = 0; c < coreidle::maxCores; ++c) {
            if (!(mask >> c & 1u)) continue;
            while (at[c] < until) {
                std::uint64_t gap;
                if (!r.below(preempt) && r.below(4)) gap = coreidle::gapTicks + r.below(300000);  // preempted
                else if (!r.below(16)) gap = coreidle::gapTicks - 1 + r.below(2);                   // the boundary
                else gap = 40 + r.below(unsigned(coreidle::gapTicks) / 4);                          // its own reads
                at[c] += gap;
                if (gap < coreidle::gapTicks) truthIdle[c] += gap;
                units[c] = clocks[c].step(at[c]);
                ++reads;
                if (units[c] != std::uint32_t(truthIdle[c] >> coreidle::unitShift)) {
                    ++problems;
                    if (report) fail("L29", format("core %u: the loop's units %u, truth %llu", c, units[c],
                                                   static_cast<unsigned long long>(truthIdle[c] >> coreidle::unitShift)), seed);
                }
            }
        }
        // The mark lands after every core's last read before it.
        now = until;
        for (unsigned c = 0; c < coreidle::maxCores; ++c) now = std::max(now, at[c]);
        const unsigned next = (label + 1 + r.below(3)) % coreidle::Book::labels;
        book.mark(now, units, next);
        wallTruth[label] += now - labelStart;
        for (unsigned c = 0; c < coreidle::maxCores; ++c)
            if (mask >> c & 1u) {
                const std::uint64_t u = truthIdle[c] >> coreidle::unitShift;
                idleTruth[label][c] += (u - idleAtMark[c]) << coreidle::unitShift;
                idleAtMark[c] = u;
            }
        labelStart = now;
        label = next;
    }
    for (unsigned l = 0; l < coreidle::Book::labels; ++l) {
        if (book.wall[l] != wallTruth[l]) {
            ++problems;
            if (report) fail("L29", format("label %u: wall %llu, truth %llu", l, static_cast<unsigned long long>(book.wall[l]),
                                           static_cast<unsigned long long>(wallTruth[l])), seed);
        }
        for (unsigned c = 0; c < coreidle::maxCores; ++c) {
            if (book.idle[l][c] != idleTruth[l][c]) {
                ++problems;
                if (report) fail("L29", format("label %u core %u: idle %llu, truth %llu", l, c, static_cast<unsigned long long>(book.idle[l][c]),
                                               static_cast<unsigned long long>(idleTruth[l][c])), seed);
            }
            const float busy = book.busy(c, l, l);
            const bool counted = mask >> c & 1u;
            if (counted && wallTruth[l]) {
                const double want = 100.0 * (1.0 - double(std::min(idleTruth[l][c], wallTruth[l])) / double(wallTruth[l]));
                if (!(busy >= 0.0f && busy <= 100.0f) || std::abs(busy - want) > 0.01) {
                    ++problems;
                    if (report) fail("L29", format("label %u core %u: busy %.3f, want %.3f", l, c, busy, want), seed);
                }
            } else if (busy != -1.0f) {
                ++problems;
                if (report) fail("L29", format("label %u core %u: busy %.3f without time or not counted", l, c, busy), seed);
            }
        }
    }
    return problems;
}
void run(std::string& summary) {
    unsigned long long reads = 0, problems = 0, controlProblems = 0, controlReads = 0;
    for (std::uint64_t seed = 1; seed <= 400; ++seed) problems += check<coreidle::Book>(seed, true, reads);
    for (std::uint64_t seed = 1; seed <= 400; ++seed) controlProblems += check<NoWrapBook>(seed, false, controlReads);
    if (!controlProblems) fail("L29", "negative control: the book without the 32-bit wrap was not caught", 0);
    // The boundary itself: a gap of gapTicks is another thread's, one less is the loop's.
    coreidle::Clock c;
    c.step(0); c.step(coreidle::gapTicks - 1); c.step(2 * coreidle::gapTicks - 1);
    if (c.idle != coreidle::gapTicks - 1) fail("L29", format("boundary: idle %llu", static_cast<unsigned long long>(c.idle)), 0);
    std::printf("L29 idle counters: %llu loop reads (400 seeds, half starting at the 32-bit wrap, 12 marks each, 2 cores): "
                "%llu mismatches against the 64-bit truth; gap %.1f us; negative control (no 32-bit wrap): %llu mismatches\n",
                reads, problems, coreidle::gapMicroseconds(), controlProblems);
    summary += format(" L29 %llu reads, %llu mismatches (no-wrap control %llu);", reads, problems, controlProblems);
}
}

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    std::string summary = "tour route properties:";
    if (only.empty() || only == "L31") l31::run(summary);
    if (only.empty() || only == "L31b") drift::run(summary);
    if (only.empty() || only == "L30") l30::run(summary);
    if (only.empty() || only == "L30b") l30::run30b(summary);
    if (only.empty() || only == "L29") l29::run(summary);
    summary += format(" %d counterexamples", failures);
    std::printf("%s\n", summary.c_str());
    return failures ? 1 : 0;
}
