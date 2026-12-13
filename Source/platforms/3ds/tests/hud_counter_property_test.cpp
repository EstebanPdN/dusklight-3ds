// Property test (protocol item P56): the HUD pass's draw-time counters that
// the original advances once per drawn pass (++/--) under the HUD tape.
//
// Built by Tools/3ds/test_hud_counters.py, which copies the real code into
// hud_counter_extracted.inc (included below): from d_meter2_draw.cpp the
// light drops' block (field_0x756 and the sparkles field_0x62c/0x66c it
// starts), drawPikari, drawKanteraScreen with the oxygen blink
// (playOxygenBpkAnimation, field_0x558) and the alpha setters it calls, the
// step-only flag, the replay step and the P37 level-sound hooks; from
// d_msg_scrn_talk.cpp the spirit letters (field_0xf8, the halo delay
// field_0x35c, the halo frames) and their replay step; from m_Do_graphic.cpp
// the loops over the pass's entries; from game_clock.cpp the presentation
// and picture frames. The rest of the game is stubbed here.
//
// Every seed runs one random game (oxygen walking across 25 % and 50 %, the
// meters' alphas, the talk check, the light drops completed or lost, the
// spirit text typed and cleared, the meter or the talk window leaving the
// pass, 1-3 logic ticks per picture, random HUD tuning) on four HUDs in
// lockstep, with N = hud-tape pictures in 1..8 and hudchange on or off:
//  - reference: the pass drawn in every picture;
//  - P56: m_Do_graphic.cpp's rule. A picture is drawn (P37 catch-up
//    frames, picture frames for the stepped state), replayed periodically
//    (the replay step with that picture's state) or replayed keyed (only
//    after a pure drawn pass, while the pass would still be pure: nothing
//    stepped, the level sound started again);
//  - P37 (negative control): no step, every frame-scaled advance by the
//    catch-up, the old accumulation rule (no catch-up under hudchange);
//  - catch-up (negative control): the P37 pattern for the counters, every
//    replayed picture's step run at the next drawn pass with that pass's
//    state.
// Checked against the reference:
//  - at every drawn picture, the visible state: field_0x756, the 16 drop
//    sparkles and 16 loop sparkles, field_0x558 and the frame set on the
//    oxygen animation, the meter pane's alpha, the spirit letters' sparkles,
//    halo delays and halo frames;
//  - in every picture, the events: each change of field_0x756 (the ==
//    crossing of the wait for the last sparkle included), each sparkle
//    started, each wrap of the oxygen blink, each halo delay ending, each
//    sound started (level sounds included), in that picture;
//  - one difference is allowed and counted: a halo frame that wrapped in a
//    replayed picture (d_msg_scrn_light.cpp resets the frame to 0, so the
//    P37 catch-up of that frame-scaled animation loses the remainder: not a
//    counter, P37's approximation).
// The two negative controls must differ, or the test fails.
// The stubs and the HUD are in hud_counter_model.hpp (shared with P60). Here a
// picture is one step of the stepped state (picture frames = its frames), as
// in P56; since P60 the game paints with one tick's picture frames and steps
// the other ticks itself, which hud_tick_property_test.cpp checks.
#include "hud_counter_model.hpp"

namespace {

enum class Kind { drawn, periodic, keyed };
enum class Rule { reference, p56, p37, catchUp };

void runPicture(Hud& h, Rule rule, Kind kind, const Picture& p, bool hudchangeOn) {
    h.load();
    drawOutsidePass(p, h);
    if (rule == Rule::reference) kind = Kind::drawn;
    switch (kind) {
    case Kind::drawn:
        if (rule == Rule::catchUp) {
            // The counters' steps of the replayed pictures, at the draw.
            for (float f : h.skippedFrames) {
                dusk::game_clock::set_presentation_frames(f);
                nativeHudReplayStep();
            }
        }
        // P37's code had no picture frames: everything by the catch-up.
        drawPass(p, h, p.frames + h.skipped, rule == Rule::p37 ? p.frames + h.skipped : p.frames);
        h.skipped = 0.0f;
        h.skippedFrames.clear();
        break;
    case Kind::periodic:
        dusk::game_clock::set_presentation_frames(p.frames);
        if (rule == Rule::p56) {
            h.skipped += p.frames;
            nativeHudReplayStep();
        } else if (rule == Rule::catchUp) {
            h.skipped += p.frames;
            h.skippedFrames.push_back(p.frames);
        } else {
            // P37: no catch-up under hudchange; the noted level sound always.
            if (!hudchangeOn) h.skipped += p.frames;
            if (sHudLevelSound != 0) logEvent("level " + std::to_string(sHudLevelSound));
        }
        break;
    case Kind::keyed:
        dusk::game_clock::set_presentation_frames(p.frames);
        if (rule == Rule::p37) {
            if (sHudLevelSound != 0) logEvent("level " + std::to_string(sHudLevelSound));
        } else {
            nativeHudReplaySound();
        }
        break;
    }
    h.store();
}

// The pass would change nothing now (hudchange keys only such a recording).
bool passPure(Hud& h, const Picture& p) {
    Hud copy = h;
    copy.wire();
    copy.statics.talk = &copy.talk;
    sLogOn = false;
    copy.load();
    setList(p, copy);
    drawOutsidePass(p, copy);
    copy.store();
    const Visible before = visible(copy);
    const Statics beforeStatics = copy.statics;
    drawPass(p, copy, p.frames, p.frames);
    copy.store();
    sLogOn = true;
    setList(p, h);
    return visible(copy) == before && copy.statics.level == beforeStatics.level &&
           std::memcmp(copy.statics.halo, beforeStatics.halo, sizeof(beforeStatics.halo)) == 0;
}

// The counters, each with its events and its visible state.
enum Group { g756, g558, g35c, groupCount };
const char* const groupName[groupCount] = {"field_0x756 (light drops: sequence, drop and loop sparkles)",
                                           "field_0x558 (oxygen blink: frame, wraps, level sound)",
                                           "field_0x35c (spirit letters: halo delay, sparkles, halo frames)"};
Group groupOf(const std::string& e) {
    if (e.rfind("558", 0) == 0 || e.rfind("level", 0) == 0) return g558;
    if (e.rfind("delay", 0) == 0) return g35c;
    return g756;  // "756", "drop", and drawPikari's crossing sounds ("se", "vibration")
}
std::vector<std::string> only(const std::vector<std::string>& events, Group g) {
    std::vector<std::string> out;
    for (const auto& e : events)
        if (groupOf(e) == g) out.push_back(e);
    return out;
}
bool sameState(const Visible& a, const Visible& b, Group g, const bool* wrapped) {
    switch (g) {
    case g756:
        return a.c756 == b.c756 && !std::memcmp(a.drops, b.drops, sizeof(a.drops)) &&
               !std::memcmp(a.loops, b.loops, sizeof(a.loops));
    case g558:
        return a.c558 == b.c558 && a.bpkFrame[0] == b.bpkFrame[0] && a.bpkFrame[1] == b.bpkFrame[1] &&
               a.applied == b.applied && a.magicAlpha == b.magicAlpha;
    default:
        for (int i = 0; i < kLetters; i++)
            if (a.sparkle[i] != b.sparkle[i] || a.delay[i] != b.delay[i] || (!wrapped[i] && a.halo[i] != b.halo[i]))
                return false;
        return true;
    }
}

struct Totals {
    unsigned long long pictures = 0, drawn = 0, periodic = 0, keyed = 0, keyedWithSound = 0, compared = 0,
                       crossings = 0, haloWraps = 0;
    unsigned long long events[groupCount] = {}, wrong[4][groupCount] = {};
    unsigned long long p37Crossings = 0;
    unsigned failures = 0;
};

// Equal but for the halo frames of letters whose halo wrapped (to 0) since
// the last drawn picture: there the P37 catch-up of that frame-scaled
// animation loses the remainder the reference keeps (not a counter).
bool equalButWrappedHalos(const Visible& a, const Visible& b, const bool* wrapped) {
    Visible x = a;
    for (int i = 0; i < kLetters; i++)
        if (wrapped[i]) x.halo[i] = b.halo[i];
    return x == b;
}

bool runSeed(unsigned seed, Totals& t) {
    std::mt19937 r(seed);
    auto chance = [&](unsigned percent) { return r() % 100 < percent; };
    const unsigned N = 1 + r() % 8;
    const bool hudchangeOn = chance(50);
    // HUD tuning (the HIO): defaults, or random within the sliders.
    g_drawHIO = DrawHIO{};
    g_MsgObject_HIO_c = MsgHIO{};
    if (chance(50)) {
        g_drawHIO.mLightDrop.mPikariInterval = s16(1 + r() % 3);
        g_drawHIO.mLightDrop.field_0x54 = s16(int(r() % 61) - 30);
        g_drawHIO.mLightDrop.mDropPikariAnimSpeed_Completed = 0.2f + 0.1f * float(r() % 15);
        g_drawHIO.mLightDrop.mDropPikariAnimSpeed = 0.1f * float(1 + r() % 5);
        g_drawHIO.mLightDrop.mPikariLoopAnimSpeed = 0.1f * float(1 + r() % 5);
    }
    g_MsgObject_HIO_c.mPikariHaloDelay_spirit = s16(chance(30) ? 0 : r() % 20);
    g_MsgObject_HIO_c.mPikariAnmSpeed = 0.5f * float(1 + r() % 4);
    W = World{};
    W.oxygen = s32(r() % 101);

    static Hud hud[4];
    const Rule rules[4] = {Rule::reference, Rule::p56, Rule::p37, Rule::catchUp};
    for (Hud& h : hud) {
        h = Hud{};
        std::mt19937 rr(seed ^ 0x5eedu);
        h.init(rr);
    }
    bool ok = true;
    bool keyedAllowed = false;
    unsigned sinceDrawn = 0;
    // The inputs and the state a pure drawn pass keyed (hudchange replays
    // only while both are the same).
    std::string keyInputs;
    Visible keyVisible{};
    bool wrapped[4][kLetters] = {};
    // Idle stretches (nothing changes; the pass can be pure and keyed).
    unsigned idle = 0;
    bool idleSound = false;
    const f32 crossingFrom = f32(g_drawHIO.mLightDrop.mPikariInterval * 15 + 1);
    const unsigned pictures = 400;
    for (unsigned pic = 0; pic < pictures; ++pic) {
        // Logic (the same for the four HUDs).
        Picture p{};
        if (!idle && chance(3)) {
            idle = 20 + r() % 40;
            // The oxygen meter's level sound with its blink stopped (the
            // lantern's alpha leaves the meter pane at 0): a pure draw that
            // starts a sound.
            idleSound = chance(50);
            if (idleSound) W.oxygen = 30;
        }
        const bool idleNow = idle > 0;
        if (idle) --idle;
        p.frames = idleNow ? 1.0f : float(1 + (chance(70) ? 0 : r() % 3));
        p.meterInPass = idleNow || !chance(8);
        p.talkInPass = idleNow || !chance(10);
        if (!idleNow && chance(15)) W.oxygen = std::clamp(W.oxygen + int(r() % 21) - 12, 0, W.maxOxygen);
        if (!idleNow && chance(5)) W.talkNow = !W.talkNow;
        if (!idleNow && chance(5)) W.fukiKind = chance(85) ? 8 : 3;
        const bool dropsAlpha = idleNow ? false : !chance(10);
        const f32 meterAlpha[2] = {idleNow ? (idleSound ? 0.0f : 1.0f) : chance(85) ? 1.0f : chance(50) ? 0.0f : 0.4f,
                                   idleNow ? 1.0f : chance(85) ? 1.0f : chance(50) ? 0.0f : 0.6f};
        const int dropLogic = !idleNow && chance(3) ? (chance(60) ? 2 : 1) : 0;
        const int typed = idleNow ? -1 : chance(8) ? -1 : int(r() % 3);
        for (Hud& h : hud) {
            h.meter.mpLightDropParent->setAlphaRate(dropsAlpha ? 1.0f : 0.0f);
            h.meter.mMeterAlphaRate[1] = meterAlpha[0];
            h.meter.mMeterAlphaRate[2] = meterAlpha[1];
            // dMeter2Draw_c::drawLightDrop (logic, moveLightDrop): param 2 a
            // completed vessel, 1 a drop collected.
            if (dropLogic == 2) {
                h.meter.field_0x756 = 0;
                if (h.meter.field_0x62c[0] == 0.0f) h.meter.field_0x62c[0] = 18.0f;
            } else if (dropLogic == 1) {
                h.meter.field_0x756 = -1;
            }
            s16& n = h.letters();
            n = typed < 0 ? 0 : s16(std::min(kLetters, n + typed));
            for (int i = 0; i < kLetters; i++) h.chars[i].field_0x19 = u8(i & 1);
        }
        // The tape's decision for the P56 HUD (shared by the controls).
        char inputs[160];
        std::snprintf(inputs, sizeof(inputs), "%d %d %d %d %d %d %g %g %d %d %d %g", W.oxygen, W.maxOxygen,
                      int(W.talkNow), int(W.fukiKind), int(p.meterInPass), int(p.talkInPass), double(meterAlpha[0]),
                      double(meterAlpha[1]), int(dropsAlpha), int(hud[1].letters()), int(W.needDrops),
                      double(p.frames));
        Kind kind = Kind::drawn;
        if (N >= 2 && sinceDrawn + 1 < N && !chance(8)) kind = Kind::periodic;
        if (N >= 2 && hudchangeOn && keyedAllowed && chance(60)) {
            setList(p, hud[1]);
            hud[1].load();
            kind = keyInputs == inputs && visible(hud[1]) == keyVisible && passPure(hud[1], p) ? Kind::keyed
                                                                                               : Kind::drawn;
        }
        if (kind == Kind::drawn && hudchangeOn && N >= 2) {
            // A drawn pass under hudchange keys its recording if pure.
            setList(p, hud[1]);
            hud[1].load();
            keyedAllowed = passPure(hud[1], p);
            keyInputs = inputs;
            keyVisible = visible(hud[1]);
        } else if (kind == Kind::periodic) {
            keyedAllowed = false;
        }
        sinceDrawn = kind == Kind::drawn ? 0 : sinceDrawn + 1;
        ++t.pictures;
        ++(kind == Kind::drawn ? t.drawn : kind == Kind::periodic ? t.periodic : t.keyed);
        if (kind == Kind::keyed && hud[1].statics.level != 0) ++t.keyedWithSound;

        Visible before[4], after[4];
        std::vector<std::string> ev[4];
        for (int i = 0; i < 4; i++) {
            setList(p, hud[i]);
            before[i] = visible(hud[i]);
            hud[i].events.clear();
            runPicture(hud[i], rules[i], kind, p, hudchangeOn);
            after[i] = visible(hud[i]);
            ev[i] = hud[i].events;
            counterEvents(before[i], after[i], ev[i]);
            std::sort(ev[i].begin(), ev[i].end());
        }
        if (std::getenv("P56_TRACE") && unsigned(std::atoi(std::getenv("P56_TRACE"))) == seed)
            std::printf("trace %u kind=%d frames=%g talk=%d meter=%d letters=%d fuki=%d | ref halo0 %g delay0 %g | p56 halo0 %g delay0 %g owed0 %g\n",
                        pic, int(kind), double(p.frames), int(p.talkInPass), int(p.meterInPass), int(hud[0].letters()), W.fukiKind,
                        double(after[0].halo[0]), double(after[0].delay[0]), double(after[1].halo[0]), double(after[1].delay[0]),
                        double(hud[1].statics.halo[0]));
        // The == test of the wait for the last sparkle passed in this picture.
        const bool crossing = before[0].c756 == crossingFrom && after[0].c756 == crossingFrom + 1.0f;
        if (crossing) {
            ++t.crossings;
            if (before[2].c756 == crossingFrom && after[2].c756 == crossingFrom + 1.0f) ++t.p37Crossings;
        }
        for (const auto& e : ev[0]) ++t.events[groupOf(e)];
        for (int c = 0; c < 4; c++)
            for (int i = 0; i < kLetters; i++)
                if (after[c].halo[i] < before[c].halo[i]) wrapped[c][i] = true;
        bool anyWrapped[kLetters];
        for (int i = 0; i < kLetters; i++) anyWrapped[i] = wrapped[0][i] || wrapped[1][i];
        // P56 against the reference.
        if (ev[1] != ev[0]) {
            if (ok) {
                std::printf("COUNTEREXAMPLE seed=%u picture=%u N=%u hudchange=%d kind=%d: events differ\n", seed, pic,
                            N, int(hudchangeOn), int(kind));
                for (auto& e : ev[0]) std::printf("  reference %s\n", e.c_str());
                for (auto& e : ev[1]) std::printf("  p56       %s\n", e.c_str());
            }
            ok = false;
        }
        if (kind == Kind::drawn) {
            ++t.compared;
            if (!(after[1] == after[0])) {
                if (equalButWrappedHalos(after[1], after[0], anyWrapped)) {
                    ++t.haloWraps;
                    // Resynchronise the halo frames (P37's catch-up domain).
                    for (int i = 0; i < kLetters; i++)
                        hud[1].chars[i].field_0x14 = hud[0].chars[i].field_0x14 - hud[1].statics.halo[i];
                } else {
                    if (ok)
                        std::printf("COUNTEREXAMPLE seed=%u picture=%u N=%u hudchange=%d: visible state differs "
                                    "(756 %g/%g, 558 %g/%g)\n",
                                    seed, pic, N, int(hudchangeOn), after[1].c756, after[0].c756, after[1].c558,
                                    after[0].c558);
                    if (ok) printDifference(after[1], after[0]);
                    ok = false;
                }
            }
        }
        // Per counter: the pictures each HUD gets wrong (events in any picture,
        // the visible state at a drawn one). The controls are then put back
        // on the reference's state so that every picture is judged on its own.
        for (int c = 1; c < 4; c++) {
            bool controlWrapped[kLetters];
            for (int i = 0; i < kLetters; i++) controlWrapped[i] = wrapped[0][i] || wrapped[c][i];
            bool wrong = false;
            for (int g = 0; g < groupCount; g++) {
                const bool w = only(ev[c], Group(g)) != only(ev[0], Group(g)) ||
                               (kind == Kind::drawn && !sameState(after[c], after[0], Group(g), controlWrapped));
                if (w) ++t.wrong[c][g];
                wrong |= w;
            }
            if (c == 1) continue;
            if (wrong) {
                const auto keep = hud[c].skipped;
                const auto keepFrames = hud[c].skippedFrames;
                hud[c] = hud[0];
                hud[c].wire();
                hud[c].statics.talk = &hud[c].talk;
                hud[c].skipped = keep;
                hud[c].skippedFrames = keepFrames;
            }
        }
        // The halo frames of the reference are the judge for every HUD.
        if (kind == Kind::drawn) {
            for (int c = 1; c < 4; c++)
                for (int i = 0; i < kLetters; i++)
                    hud[c].chars[i].field_0x14 = hud[0].chars[i].field_0x14 - hud[c].statics.halo[i];
            std::memset(wrapped, 0, sizeof(wrapped));
        }
    }
    if (!ok) ++t.failures;
    return ok;
}
}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 2000;
    Totals t;
    for (unsigned seed = 1; seed <= seeds; ++seed) runSeed(seed, t);
    std::printf(
        "P56 HUD counters: seeds=%u pictures=%llu (drawn %llu, periodic replays %llu, keyed replays %llu, %llu "
        "of them with the level sound), drawn pictures compared %llu; P56 rule: %u seeds with a counterexample, "
        "halo frames resynchronised after a wrap (P37 catch-up, not a counter) %llu\n",
        seeds, t.pictures, t.drawn, t.periodic, t.keyed, t.keyedWithSound, t.compared, t.failures, t.haloWraps);
    bool controls = true;
    for (int g = 0; g < groupCount; g++) {
        std::printf("P56 %s: reference events %llu%s; pictures wrong: P56 %llu, negative controls P37 code %llu, "
                    "catch-up at the draw %llu\n",
                    groupName[g], t.events[g],
                    g == g756 ? (" (== crossings " + std::to_string(t.crossings) + ", P37 code fired " +
                                 std::to_string(t.p37Crossings) + " of them in their picture)")
                                    .c_str()
                              : "",
                    t.wrong[1][g], t.wrong[2][g], t.wrong[3][g]);
        if (t.wrong[2][g] == 0 || t.wrong[3][g] == 0) controls = false;
    }
    if (t.failures) return 1;
    if (!controls) {
        std::printf("NEGATIVE CONTROL FAILED: a control matched the reference for a counter\n");
        return 1;
    }
    return 0;
}
