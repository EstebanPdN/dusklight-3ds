#pragma once
// Routes of the automatic test's room cases (dev_console.cpp), as pure
// functions so that tests/tour_route_test.cpp runs them on the host.
//
// Game time: a room case counts its phases and every input it injects in
// original 30 Hz logic ticks, not pictures. The pad is read once per logic
// tick (pad_native.cpp PADRead under mDoCPd_c::read), so an input keyed to the
// tick is the same input at the same game moment whatever the picture rate.
// The feedback the closed-loop steering reads (Link's position, the camera's
// yaw) is sampled after every tick too (game_startup.cpp, TourTick), never
// once per picture: a controller fed once per picture would act on a state one
// or two ticks old depending on the picture rate, and a faster build would
// walk a different route.
//
// Headings are the game's binary angles (65536 = one turn, s16): Link's
// shape angle and the camera's controlled yaw (dCam_getControledAngleY).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dusk::native::route {
constexpr int fullTurn = 65536;
inline int wrapAngle(int a) { a &= 0xffff; return a >= 0x8000 ? a - 0x10000 : a; }
inline int degreesToAngle(float degrees) { return wrapAngle(int(std::lround(degrees * fullTurn / 360.0f))); }
inline float angleToDegrees(int a) { return float(wrapAngle(a)) * 360.0f / float(fullTurn); }
// Signed shortest turn from `current` to `target`.
inline int angleError(int target, int current) { return wrapAngle(target - current); }

// ---- camera steering ----
// A C-stick command toward an absolute camera yaw, learning how the game's
// camera answers (deterministic: the same answers give the same commands).
// Pulses: a push held for a few ticks, then no push until the camera has
// stopped (it may ease in and out and answer a few ticks late); what the yaw
// turned in all tells how far a unit of stick held for a tick turns it, and
// the ticks it went on turning after the push (`lag`).
// - Probe: the first pulse (`probeTicks` ticks at `probeStick` toward the
//   target as if the sign were +1) gives the sign and that response. A probe
//   that turned nothing is repeated at full stick, three times at most; then
//   the camera does not answer the stick here (`gaveUp`: a fixed camera).
// - Coarse, farther than `coarse` from the target: a held push toward the
//   target, proportional to the error of the yaw predicted `lag` ticks on
//   (while a push is held, at the rate it asks for: its turn may not show
//   yet), released when that prediction is within half the fine band or past the
//   target (never reversed: a reversal against a camera that answers at once
//   at a fixed speed was a limit cycle, emulator 2026-12-03); a push that
//   does not move the camera raises the smallest push.
// - Fine: one-tick pulses sized from the learned response, each refining it;
//   one that turned nothing raises the smallest push (the stick's dead zone).
//   The game's camera turns about 7.5 degrees a tick at any push past its dead
//   zone: the smallest push's turn (`floorStep`) bounds how close it can get,
//   so the band is half of it when that is wider than the tolerance.
// Done within the band with the camera stopped.
// L30b (console run 17353733, case 396, the wolf at Lake Hylia): the console's
// camera does not turn at one speed past a dead zone. Its turn a tick grows
// with the push (about 6 units at 44, 127 at 70, 451 at 95, 807 at 109, 1383 =
// 7.6 degrees from about 120 on, 0 below about 40) and it answers the same
// tick. A single "units a tick per unit of stick" (perStick) learned from a
// full push (11.0) asked pushes of error/(11.0*6): at 16 degrees from the view
// that is 44, which turns the camera 6 units and lets it fall back 6 the next
// tick, so the two views behind the spawn camera stopped 16.0 degrees short
// until turn_ticks. So every one-tick pulse now leaves a point of the
// camera's response (`curve`: push, what it turned), and a push is chosen by
// interpolating between the learned points (stickFor): a monotone response
// of any shape, dead zone included (`floor`: below it the camera did not turn).
// The coarse push is held only at a learned push (provenStick), otherwise the
// guess is measured first by a one-tick pulse; the coarse prediction asks the
// curve what a push turns (turnFor); a tick that turned at most `still` units
// counts as standing still; a push one above a learned push gives the
// smallest step (floorStep). With `linear` all of this is the rule before.
struct CameraSteer {
    static constexpr int probeTicks = 4, probeStick = 70, maxLag = 6, horizon = 6, coarse = 1820 /* 10 degrees */;
    static constexpr int curveSize = 16;
    // A tick that turned at most this little counts as standing still: the
    // console's camera creeps 5-8 units a tick for some 25 ticks after a push
    // and falls back 5-11 on the tick after one (the rule before L30b: 4).
    static constexpr int still = 16 /* 0.09 degrees */;
    int sign{1};
    bool known{};
    int probes{};
    bool linear{};         // the rule before L30b (perStick alone): the host tests' negative control
    float perStick{1.0f};  // yaw units a unit of stick turns per tick it is held
    // The learned response: pushes (ascending) and what they turned a tick.
    int curveCount{};
    std::uint8_t curveStick[curveSize]{};
    int curveTurn[curveSize]{};
    int floor{8};          // smallest push that turns the camera
    int floorStep{};       // what a one-tick pulse at the smallest push turned (0: not tried)
    int lag{1};            // ticks the camera goes on turning after a push ends
    int lastYaw{};
    int rate{};   // yaw change of the last tick
    int quiet{};  // consecutive ticks the camera hardly turned
    int held{};   // coarse push ticks since the camera last turned
    // The pulse in play: ticks of push left, then waiting for the camera to stop.
    bool pulsing{};
    int pushLeft{}, pushTicks{}, waited{}, pulseFrom{};
    std::int16_t pulseStick{}, lastStick{};
    bool haveLast{};
    void reset() { lastStick = 0; }
    void startPulse(int yaw, int stick, int ticks) {
        pulsing = true; pushLeft = pushTicks = ticks; waited = 0; pulseFrom = yaw; pulseStick = std::int16_t(stick);
    }
    // A point of the response: `stick` turned the camera `turn` a tick. The
    // same push replaces its point; a full table drops the nearest push.
    void learn(int stick, int turn) {
        int at = 0;
        while (at < curveCount && curveStick[at] < stick) ++at;
        if (at < curveCount && curveStick[at] == stick) { curveTurn[at] = turn; return; }
        if (curveCount == curveSize) {
            const int drop = at == curveCount ? at - 1 : at == 0 ? 0 :
                (stick - curveStick[at - 1] <= curveStick[at] - stick ? at - 1 : at);
            for (int i = drop; i + 1 < curveCount; ++i) { curveStick[i] = curveStick[i + 1]; curveTurn[i] = curveTurn[i + 1]; }
            --curveCount;
            if (drop < at) --at;
        }
        for (int i = curveCount; i > at; --i) { curveStick[i] = curveStick[i - 1]; curveTurn[i] = curveTurn[i - 1]; }
        curveStick[at] = std::uint8_t(stick); curveTurn[at] = turn; ++curveCount;
    }
    // The push expected to turn the camera `amount` in `ticks` ticks: between
    // the smallest learned push that turned at least that much a tick and the
    // push below it (or the dead zone's edge, floor - 1, that turned nothing),
    // linearly. Past the learned pushes: perStick's estimate (the rule before
    // L30b, also its whole rule with `linear`), at least one more than the
    // largest push that turned less.
    int stickFor(int amount, int ticks, int maximum) const {
        const int estimate = std::clamp(int(std::lround(double(amount) / (double(perStick) * ticks))), floor, maximum);
        if (linear) return estimate;
        const double turn = double(amount) / ticks;
        int lowStick = floor - 1, lowTurn = 0;
        for (int i = 0; i < curveCount; ++i) {
            const int s = curveStick[i], t = curveTurn[i];
            if (s > maximum) break;
            if (t < turn) { if (s > lowStick) { lowStick = s; lowTurn = t; } continue; }
            if (s <= lowStick + 1) return std::clamp(lowStick + 1, floor, maximum);
            const int stick = lowStick + int(std::ceil((turn - lowTurn) * double(s - lowStick) / double(t - lowTurn)));
            return std::clamp(stick, std::max(floor, lowStick + 1), s);
        }
        return std::clamp(std::max(estimate, lowStick + 1), floor, maximum);
    }
    // The coarse push, held: a learned push, not a guess between two (a guess
    // too small for a response that is not a straight line, the console's, is
    // a push that hardly turns the camera, and a held push teaches nothing:
    // only one-tick pulses are measured). The smallest learned push that
    // turned at least `turn` a tick, or the full push once learned; either
    // turning at most `coarse` a tick (a bigger step could jump across the
    // fine band). 0: none yet.
    int provenStick(double turn, int maximum) const {
        int full = 0;
        for (int i = 0; i < curveCount; ++i) {
            const int s = curveStick[i], t = curveTurn[i];
            if (s < floor || s > maximum || t > coarse) continue;
            if (t >= turn) return s;
            if (s == maximum) full = s;
        }
        return full;
    }
    // What a push of `stick` is expected to turn a tick, the other way round:
    // between the learned pushes around it (the dead zone's edge below them),
    // perStick's estimate past them (and with `linear`).
    int turnFor(int stick) const {
        const int estimate = int(std::lround(perStick * float(stick)));
        if (linear) return estimate;
        int lowStick = floor - 1, lowTurn = 0;
        for (int i = 0; i < curveCount; ++i) {
            const int s = curveStick[i], t = curveTurn[i];
            if (s <= stick) { if (s >= lowStick) { lowStick = s; lowTurn = t; } continue; }
            if (stick <= lowStick) return lowTurn;
            return lowTurn + int(std::lround(double(t - lowTurn) * double(stick - lowStick) / double(s - lowStick)));
        }
        return std::max(lowTurn, estimate);
    }
    // The band a view is reached in: the tolerance, or half the smallest
    // turn this camera makes when that is wider.
    int band(int tolerance) const { return std::max(tolerance, floorStep / 2 + 1); }
    // After a tick: what the pushes did.
    void observe(int yaw) {
        rate = haveLast ? wrapAngle(yaw - lastYaw) : 0;
        quiet = std::abs(rate) <= (linear ? 4 : still) ? quiet + 1 : 0;
        lastYaw = yaw; haveLast = true;
        // Coarse pushes that have not moved the camera for a while (held or
        // not in a row): below the dead zone.
        held = std::abs(rate) > (linear ? 4 : still) ? 0 : lastStick && !pulsing ? held + 1 : held;
        if (held >= 6 && quiet >= 3) { floor = std::min(floor * 3 / 2 + 1, 100); held = 0; }
        if (!pulsing || pushLeft || ++waited < 4 || quiet < 3) return;
        pulsing = false;
        const int moved = wrapAngle(yaw - pulseFrom), size = std::abs(pulseStick) * pushTicks;
        if (std::abs(moved) <= 16) {
            // A push that turned nothing: the dead zone reaches at least that
            // far (the curve rule knows the push; the rule before L30b grew
            // the smallest push by half).
            if (known) floor = std::min(linear ? floor * 3 / 2 + 1 : std::max(floor, std::abs(pulseStick) + 1), 100);
            return;
        }
        lag = std::clamp(waited - quiet, 0, maxLag);
        if (!known) { sign = (moved > 0) == (pulseStick > 0) ? 1 : -1; known = true; }
        perStick = std::clamp(float(std::abs(moved)) / float(size), 0.05f, 400.0f);
        if (pushTicks == 1 && std::abs(pulseStick) <= floor) floorStep = std::abs(moved);
        // The curve rule: a push one more than a learned push (or than the
        // dead zone's edge) that turned less: no push turns in between, so
        // the camera cannot be put nearer than that step (as floorStep above).
        if (!linear && pushTicks == 1) {
            const int below = std::abs(pulseStick) - 1;
            int belowTurn = below == floor - 1 ? 0 : -1;
            for (int i = 0; i < curveCount; ++i)
                if (curveStick[i] == below) belowTurn = curveTurn[i];
            if (belowTurn >= 0 && std::abs(moved) > belowTurn) floorStep = std::abs(moved) - belowTurn;
        }
        // A one-tick pulse that turned the way it was pushed: a point of the
        // response. Not the probe: four ticks against a camera that turns less
        // the farther it is from the body tell less than one.
        if (pushTicks == 1 && (moved > 0) == (pulseStick * sign > 0)) learn(std::abs(pulseStick), std::abs(moved));
    }
    // Where the yaw is heading: `lag` ticks on at the last rate, or, while a
    // push is held (its turn may not show yet), at the rate the push asks
    // for (the learned response, turnFor) when that is faster.
    int predicted(int yaw, int push = 0) const {
        const int asked = turnFor(std::abs(push));
        return wrapAngle(yaw + (push ? (push > 0 ? 1 : -1) * sign * std::max(std::abs(rate), asked) : rate) * lag);
    }
    // The probe found no answer to the stick.
    bool gaveUp() const { return !known && probes >= 3 && !pulsing; }
    // Stick for the next tick.
    std::int16_t command(int target, int yaw, int tolerance, int maximum = 140) {
        const int now = angleError(target, yaw);
        const int within = band(tolerance);
        const std::int16_t pushed = lastStick;
        lastStick = 0;
        if (pulsing) {
            if (pushLeft) { --pushLeft; lastStick = pulseStick; }
            return lastStick;
        }
        if (!known) {
            if (probes >= 3 || std::abs(now) <= within) return 0;
            // The second probe pushes the other way: a camera that cannot turn
            // toward the target from where it stands (at the end of its reach
            // around the wolf, or blocked by a wall) still shows its sign.
            const int stick = probes ? maximum : probeStick;
            const bool toward = probes++ != 1;
            startPulse(yaw, (now >= 0) == toward ? stick : -stick, probeTicks);
            --pushLeft; lastStick = pulseStick;
            return lastStick;
        }
        if (std::abs(now) > std::max(coarse, within)) {
            const int error = angleError(target, predicted(yaw, pushed));
            if ((error > 0) != (now > 0) || std::abs(error) <= within / 2) return 0;
            const int guess = std::clamp(stickFor(std::abs(error), horizon, maximum), floor, maximum);
            const int proven = linear ? guess : provenStick(double(std::abs(error)) / horizon, maximum);
            if (!proven) {
                // No learned push for this yet: measure the guess (a one-tick
                // pulse) once the camera has stopped.
                if (quiet < 3) return 0;
                startPulse(yaw, (now > 0 ? guess : -guess) * sign, 1);
                --pushLeft; lastStick = pulseStick;
                return lastStick;
            }
            lastStick = std::int16_t((now > 0 ? proven : -proven) * sign);
            return lastStick;
        }
        if (quiet < 3 || std::abs(now) <= within) return 0;
        const int magnitude = std::clamp(stickFor(std::abs(now), 1, maximum), floor, maximum);
        startPulse(yaw, (now > 0 ? magnitude : -magnitude) * sign, 1);
        --pushLeft; lastStick = pulseStick;
        return lastStick;
    }
    // Settled at the target: within the band and the camera stopped. Also
    // before any probe: a camera that already rests on the target (the wolf's,
    // after the body turn below) is there; it used to wait out turn_ticks.
    bool settled(int target, int yaw, int tolerance) const {
        return !pulsing && std::abs(angleError(target, yaw)) <= band(tolerance) && quiet >= 3;
    }
};

// ---- turning Link's body toward a view (L30) ----
// The wolf's camera does not stay where the C-stick put it: at rest it goes
// back behind the wolf (emulator 2026-12-03: every push turned it less, +2.5
// then +0.03 degrees, and it sprang back 14.6 degrees short of a quarter turn,
// PROC_WOLF_SERVICE_WAIT). Its rest is behind the body, so a view is reached
// by turning the body first: the circle pad toward the view's world heading
// (closed loop on Link's yaw, converted to the stick with the camera's yaw
// of the same tick) until Link faces it, then no input until the camera has
// stopped following, then the C-stick steering of what is left.
// Console run 17353733 (case 396, the wolf at Lake Hylia): there the camera
// hardly followed the body (about 0.7 degrees a tick while it turned 7.5) and
// stayed where it was put, so the C-stick does nearly all of the turn; the
// body turn still faces the wolf the view's way (CameraSteer L30b).
inline void worldStick(int yaw, int cameraYaw, float magnitude, std::int16_t& x, std::int16_t& y);
struct BodyTurn {
    static constexpr int aligned = 364 /* 2 degrees */, turnMost = 90, settleMost = 120;
    static constexpr float magnitude = 60.0f;  // a walk: the turn, few steps
    enum Stage : std::uint8_t { turning, settling, done };
    Stage stage{done};
    int ticks{}, facing{};
    void start(bool wanted) { stage = wanted ? turning : done; ticks = facing = 0; }
    bool finished() const { return stage == done; }
    // Circle pad of this tick; true while the body turn owns the pad (no
    // C-stick then). `cameraQuiet`: ticks the camera has not turned.
    bool command(int target, int linkYaw, int cameraYaw, int cameraQuiet, std::int16_t& x, std::int16_t& y) {
        if (stage == done) return false;
        ++ticks;
        if (stage == turning) {
            facing = std::abs(angleError(target, linkYaw)) <= aligned ? facing + 1 : 0;
            if (facing < 2 && ticks <= turnMost) { worldStick(target, cameraYaw, magnitude, x, y); return true; }
            stage = settling; ticks = 0;
        }
        if (cameraQuiet >= 3 || ticks > settleMost) { stage = done; return false; }
        return true;
    }
};
// One tick of a view's turn (dev_console.cpp stillProgramPad): the body turn
// when asked, then the camera steering. Returns the C-stick x.
inline std::int16_t viewTurnPad(CameraSteer& camera, BodyTurn& body, int target, int linkYaw, int cameraYaw, int tolerance,
                                std::int16_t& circleX, std::int16_t& circleY) {
    if (body.command(target, linkYaw, cameraYaw, camera.quiet, circleX, circleY)) { camera.lastStick = 0; return 0; }
    return camera.command(target, cameraYaw, tolerance);
}
// The turn is over: the body turn done and the camera settled on the view.
inline bool viewTurnDone(const CameraSteer& camera, const BodyTurn& body, int target, int cameraYaw, int tolerance) {
    return body.finished() && camera.settled(target, cameraYaw, tolerance);
}
// A held view is corrected only when it drifted past twice the band.
inline std::int16_t viewHoldPad(CameraSteer& camera, int target, int cameraYaw, int tolerance) {
    if (std::abs(angleError(target, cameraYaw)) > camera.band(tolerance) * 2) return camera.command(target, cameraYaw, tolerance);
    camera.lastStick = 0;
    return 0;
}
// A view counts as reached at the end of its hold (view-results.csv reached=1).
inline bool viewReached(const CameraSteer& camera, int target, int cameraYaw, int tolerance) {
    return std::abs(angleError(target, cameraYaw)) <= std::max(tolerance * 2, camera.band(tolerance));
}

// ---- walking along a world heading ----
// Circle pad values that walk Link along the world heading `yaw` with the
// camera at `cameraYaw` (forward of an angle a is (sin a, cos a), as
// observeTourPad's cameraForward). Same formula as story::steer.
inline void worldStick(int yaw, int cameraYaw, float magnitude, std::int16_t& x, std::int16_t& y) {
    constexpr float toRadians = 6.28318530718f / float(fullTurn);
    const float dx = std::sin(yaw * toRadians), dz = std::cos(yaw * toRadians);
    const float fx = std::sin(cameraYaw * toRadians), fz = std::cos(cameraYaw * toRadians);
    x = std::int16_t(std::clamp((dz * fx - dx * fz) * magnitude, -magnitude, magnitude));
    y = std::int16_t(std::clamp((dx * fx + dz * fz) * magnitude, -magnitude, magnitude));
}
// The walk phase's four legs, as headings relative to the spawn heading:
// forward, a quarter turn one way, a quarter turn the other way, back.
inline int walkLeg(unsigned tick, unsigned length) {
    const unsigned quarter = std::max(1u, length / 4);
    static constexpr int legs[4]{0, 16384, -16384, -32768};
    return legs[std::min(3u, tick / quarter)];
}

// ---- the action phase (L31) ----
// Whole slots of actionSlotTicks ticks, one action each, so that one ends
// before the next is asked: the emulator runs of 2026-12-03 started 0-1
// actions in 72 ticks (A every 20 ticks while walking into a wall, B every 12:
// a combo is one start). Eight kinds in turn, so that a wall, a missing sword
// or a door in one direction leaves the others: a roll (run up 10 ticks along
// a world heading relative to the spawn heading, then A), a cut (B), a back
// jump and a side hop (L held, the stick back or sideways, then A; the wolf
// does his own back jump and side step). The phase lasts at least
// action_slots slots (dev_console.cpp phaseFrames); ticks past the last whole
// slot stand still.
// L31b (console case 82, F_SP103: the 240-tick phase rolled and hopped Link
// about 950 units into an exit): each roll follows the one along the opposite
// heading, and every slot is planned at its first tick from where Link stands
// (actionPlan): farther than actionHomeRadius from the phase's first place the
// slot is a roll back toward it, nearer the slot's own action. (Turning a near
// roll toward that place was tried: after an event cut its run-up a few steps
// out, it turned the roll into the wall it had been rolling away from, and the
// simulated Link lost the slot; harness_rows_property_test.cpp I-TEST-20.) A
// back jump or a side hop goes where Link faces, so only the plan bounds them.
constexpr unsigned actionSlotTicks = 40;
enum ActionKey : unsigned { actionKeyA = 1, actionKeyB = 2, actionKeyL = 4 };
enum ActionKind : std::uint8_t { rollAhead, rollRight, rollLeft, rollBack, actionCut, actionBackJump, actionSideHop };
struct ActionInput {
    unsigned keys{};
    bool world{};      // the circle pad walks along `heading` (relative to the spawn heading)
    int heading{};
    float magnitude{};
    std::int16_t x{}, y{};  // otherwise these circle pad values (camera relative)
};
inline ActionKind actionKind(unsigned slot) {
    static constexpr ActionKind order[8]{rollAhead, actionCut, rollBack, actionBackJump, rollRight, actionSideHop, rollLeft, actionCut};
    return order[slot % 8];
}
// The tick of the action press within its slot (the test's spacing proof).
inline unsigned actionPressTick(ActionKind kind) { return kind == actionCut ? 12u : kind <= rollBack ? 10u : 8u; }
// A slot's action: its kind and, for a roll, the heading (relative to the spawn heading).
struct ActionPlan {
    ActionKind kind{};
    int heading{};
    bool home{};  // a roll back toward the phase's first place
};
inline int rollHeading(ActionKind kind) {
    static constexpr int headings[4]{0, 16384, -16384, -32768};
    return kind <= rollBack ? headings[kind] : 0;
}
inline ActionPlan scheduledPlan(unsigned slot) { const ActionKind kind = actionKind(slot); return {kind, rollHeading(kind), false}; }
constexpr float actionHomeRadius = 250.0f;
// The plan of a slot at its first tick: toX, toZ from Link to the phase's
// first place (world units), spawnYaw the spawn heading. A function of the
// slot and of that tick's sample only. `home` (relative to the spawn heading)
// points from Link to that place.
inline ActionPlan actionPlan(unsigned slot, float toX, float toZ, int spawnYaw) {
    ActionPlan plan = scheduledPlan(slot);
    const float distance = std::hypot(toX, toZ);
    if (!(distance > 1.0f)) return plan;  // at the place (or no position): the schedule
    const int home = wrapAngle(int(std::lround(std::atan2(toX, toZ) * 32768.0 / 3.14159265358979)) - spawnYaw);
    if (distance > actionHomeRadius) return {rollAhead, home, true};
    return plan;
}
inline ActionInput actionInput(unsigned tick, unsigned length, const ActionPlan& plan) {
    ActionInput in;
    const unsigned slot = tick / actionSlotTicks, t = tick % actionSlotTicks;
    if (slot >= length / actionSlotTicks) return in;
    const ActionKind kind = plan.kind;
    const unsigned press = actionPressTick(kind);
    const bool pressing = t >= press && t < press + 3;
    switch (kind) {
    case rollAhead: case rollRight: case rollLeft: case rollBack:
        if (t < press + 6) { in.world = true; in.heading = plan.heading; in.magnitude = 150.0f; }
        if (pressing) in.keys |= actionKeyA;
        break;
    case actionCut:
        if (pressing) in.keys |= actionKeyB;
        break;
    case actionBackJump: case actionSideHop:
        if (t < 20) in.keys |= actionKeyL;
        if (t >= press - 2 && t < press + 4) { if (kind == actionBackJump) in.y = -150; else in.x = 150; }
        if (pressing) in.keys |= actionKeyA;
        break;
    }
    return in;
}
// The schedule alone (no plan from Link's place).
inline ActionInput actionInput(unsigned tick, unsigned length) {
    return actionInput(tick, length, scheduledPlan(tick / actionSlotTicks));
}

// ---- in-run A/B ----
// Blocks alternate the build's own state (0) and the switch flipped (1):
// 0,1,0 or 0,1,0,1,0.
inline unsigned abState(unsigned block) { return block & 1u; }
// Per-block accumulation over the pictures of one block (the first `settle`
// pictures after a toggle are left out: a switch can act from the picture
// after the one it was set in).
struct AbBlock {
    static constexpr unsigned capacity = 256;
    float interval[capacity]{};
    unsigned pictures{}, ticks{}, firstFrame{}, lastFrame{};
    double seconds{}, intervalSum{}, exec{}, update{}, paint{}, draw{}, gpu{}, gpuWait{}, draws{};
    void add(unsigned frame, float intervalMs, float execMs, float updateMs, float paintMs, float drawMs, float gpuMs,
             float gpuWaitMs, unsigned drawCount, unsigned tickCount) {
        if (!pictures) firstFrame = frame;
        lastFrame = frame;
        if (pictures < capacity) interval[pictures] = intervalMs;
        ++pictures; ticks += tickCount;
        seconds += intervalMs / 1000.0; intervalSum += intervalMs;
        exec += execMs; update += updateMs; paint += paintMs; draw += drawMs; gpu += gpuMs; gpuWait += gpuWaitMs;
        draws += drawCount;
    }
    float mean(double sum) const { return pictures ? float(sum / pictures) : 0.0f; }
    float p95() {
        const unsigned n = std::min(pictures, capacity);
        if (!n) return 0.0f;
        const unsigned at = std::min(n - 1, unsigned(std::ceil(0.95 * n)) - 1);
        std::nth_element(interval, interval + at, interval + n);
        return interval[at];
    }
};

// ---- yaw sweep ----
// Picture times by camera heading relative to the spawn camera, in twelve
// 30-degree buckets centred on 0, 30, ... 330.
struct YawBuckets {
    static constexpr unsigned count = 12;
    double sum[count]{};
    unsigned pictures[count]{};
    // Nearest centre, exactly: round(a * 12 / 65536) mod 12. Adding a truncated half bucket (2730
    // instead of 2730.67) put four boundary angles in the wrong bucket (tests/tour_route_exhaustive_test.cpp).
    static unsigned bucketOf(int relativeYaw) {
        const unsigned a = unsigned(relativeYaw) & 0xffffu;
        return ((a * 2 * count + unsigned(fullTurn)) / (2u * unsigned(fullTurn))) % count;
    }
    static int centre(unsigned bucket) { return wrapAngle(int(bucket) * fullTurn / int(count)); }
    void add(int relativeYaw, float ms) { const auto b = bucketOf(relativeYaw); sum[b] += ms; ++pictures[b]; }
    float mean(unsigned b) const { return pictures[b] ? float(sum[b] / pictures[b]) : 0.0f; }
    // The bucket with the slowest mean among those with at least `least`
    // pictures; -1 when none has.
    int worst(unsigned least = 2) const {
        int found = -1;
        for (unsigned b = 0; b < count; ++b)
            if (pictures[b] >= least && (found < 0 || mean(b) > mean(unsigned(found)))) found = int(b);
        return found;
    }
};

// ---- coverage ----
// What each phase of a room case achieved. `coverage` in summary.csv is six
// characters in a fixed order: walk, action, items, target, menu, views.
// Upper case: the phase did its job; lower case: it ran and did not; '.':
// not applicable (no enemy in reach for the target phase, the menu phase or
// the views left out, items for the wolf).
struct Coverage {
    float walkDistance{};
    // targetTicks: logic ticks the target phase ran (held for its pictures: more than its length).
    unsigned actions{}, items{}, lockedPictures{}, targetPictures{}, targetTicks{}, viewsAsked{}, viewsReached{};
    bool enemySeen{}, menuOpened{}, menuClosed{}, menuPhase{}, wolf{};
    unsigned menuState() const { return !menuOpened ? 0u : menuClosed ? 1u : 2u; }
    void text(char out[7]) const {
        out[0] = walkDistance >= 150.0f ? 'W' : 'w';
        out[1] = actions ? 'A' : 'a';
        out[2] = wolf ? '.' : items ? 'I' : 'i';
        out[3] = !enemySeen ? '.' : lockedPictures * 10 >= std::max(1u, targetPictures) ? 'T' : 't';
        out[4] = !menuPhase ? '.' : menuOpened && menuClosed ? 'M' : 'm';
        out[5] = !viewsAsked ? '.' : viewsReached == viewsAsked ? 'V' : 'v';
        out[6] = 0;
    }
};

// ---- options ----
// A word of tour-options.txt / tour-auto.txt / the build's options: `key=`
// only at the start of the text or after a separator (the older keys use
// strstr and can match inside a longer word).
inline const char* findOption(const char* text, const char* key) {
    const std::size_t length = std::strlen(key);
    for (const char* at = text; (at = std::strstr(at, key)); at += length) {
        if (at == text || at[-1] == ' ' || at[-1] == '\n' || at[-1] == '\r' || at[-1] == '\t' || at[-1] == ';')
            return at + length;
    }
    return nullptr;
}
// The value of `key=` up to the next separator, copied into `out`.
inline bool optionWord(const char* text, const char* key, char* out, std::size_t capacity) {
    const char* at = findOption(text, key);
    if (!at || !capacity) return false;
    std::size_t n = 0;
    while (at[n] && at[n] != ' ' && at[n] != '\n' && at[n] != '\r' && at[n] != '\t' && at[n] != ';' && n + 1 < capacity) {
        out[n] = at[n]; ++n;
    }
    out[n] = 0;
    return true;
}
inline unsigned optionNumber(const char* text, const char* key, unsigned fallback) {
    const char* at = findOption(text, key);
    return at && *at >= '0' && *at <= '9' ? unsigned(std::strtoul(at, nullptr, 10)) : fallback;
}
// "12,40,88": up to `capacity` one-based case numbers, in the given order,
// duplicates dropped; returns how many.
inline unsigned parseCases(const char* list, unsigned* out, unsigned capacity) {
    unsigned count = 0;
    const char* at = list;
    while (*at && count < capacity) {
        char* end{};
        const unsigned long value = std::strtoul(at, &end, 10);
        if (end == at) break;
        if (value >= 1 && value <= 65535 && std::find(out, out + count, unsigned(value)) == out + count)
            out[count++] = unsigned(value);
        at = end;
        if (*at != ',') break;
        ++at;
    }
    return count;
}
}  // namespace dusk::native::route
