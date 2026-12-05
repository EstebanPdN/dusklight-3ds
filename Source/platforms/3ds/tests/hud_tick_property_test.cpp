// Property test (protocol item P60): the HUD's draw-time counters advance by
// logic ticks, not by pictures.
//
// A picture slower than one logic tick carries k ticks (game_startup.cpp);
// only the first paints (f_pc_manager.cpp), with presentation_frames() = the
// ticks since the last paint. The original paints at every tick, so what a
// draw advances once per paint with ++/-- (the light drops' field_0x756 and
// the sparkles it starts, the oxygen blink field_0x558 and its level sound,
// the spirit letters' halo delay field_0x35c, their sparkles and owed halo
// frames) moved k times too slowly. P60: a paint counts one tick for that
// state (picture_frames() = 1) and every tick that skips its paint steps the
// entries the last paint drew (dMeter2Draw_hudTickStep: the P56 step, nothing
// drawn), before that tick's logic, where the original's paint falls.
//
// Built by Tools/3ds/test_hud_ticks.py on the real code that
// Tools/3ds/test_hud_counters.py copies into hud_counter_extracted.inc (the
// draws, the P56 replay step, the P60 tick step and paint marks, the HUD
// pass's entry loops) with the stubs of hud_counter_model.hpp.
//
// Every seed (xorshift32, fixed) runs one random game of about 600 logic
// ticks on three HUDs in lockstep, in pictures of k = 1..4 ticks (a quarter of
// the seeds k = 1 throughout), with the HUD tape at N = 1..8 pictures and
// hudchange on or off; the logic writes the counters' inputs at any tick
// (oxygen across 25 % and 50 %, alphas, the talk check, a vessel completed or a
// tear collected, letters typed and cleared), the meter and the talk window
// are shown or not and in the pass or not per picture (lists are entered at a
// picture's last tick), and the HUD tuning is random:
//  - reference: the original, a paint at every tick (one tick's frames);
//  - P60: f_pc_manager.cpp and m_Do_graphic.cpp's rule, as the runner checks
//    in the source text: paint at the first tick of a picture (drawn,
//    replayed periodically with the P56 step, or replayed keyed while the pass
//    is pure and its inputs are the key's), the tick step at the others;
//  - per picture (negative control): the code before P60, i.e. the paint's
//    picture frames equal to its ticks and no tick step.
// Checked at every tick against the reference: the state (field_0x756, the
// 16+16 sparkles, field_0x558, the oxygen animation frames, the meter pane's
// alpha, each letter's sparkle, delay and halo frame plus owed frames) and the
// events of that tick (each change of field_0x756, each sparkle started, each
// blink wrap, each delay ending, every sound, level sounds included). One
// difference is allowed and counted: a halo frame that wrapped since the last
// drawn paint (P37's frame-scaled catch-up loses the remainder, as in P56).
// With k = 1 throughout, the P60 HUD must equal the per-picture code at every
// tick (no change at one tick a picture). The negative control must be wrong
// for every counter, or the test fails. A failure prints
// "COUNTEREXAMPLE seed=..." and the program exits 1.
#include "hud_counter_model.hpp"

namespace {

struct Xorshift {
    u32 s;
    explicit Xorshift(u32 seed) : s(seed * 2654435761u ^ 0x9e3779b9u) {
        if (s == 0) s = 1;
    }
    u32 operator()() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
};

enum class Kind { drawn, periodic, keyed };
enum Rule { reference, p60, perPicture, ruleCount };

// What a picture's lists hold (entered at the previous picture's last tick).
struct Lists {
    bool meterShown, talkShown, meterInPass, talkInPass;
};
void setLists(const Lists& l, Hud& h) {
    auto& list = g_dComIfG_gameInfo.drawlist;
    dDlst_base_c** at = list.mp2DOpaTopDrawLists;
    if (l.meterShown && l.meterInPass) *at++ = &h.meter;
    if (l.talkShown && l.talkInPass) *at++ = &h.talk;
    list.mp2DOpaTopStart = at;
    sMeterClass.mpMeterDraw = &h.meter;
}

// A paint: f_pc_manager.cpp (frames, paint begin), the 2D list of every
// picture, then m_Do_graphic.cpp's HUD pass. `ticks` is the paint's frames
// (the ticks since the last paint); `picture` what f_pc_manager.cpp sets as
// picture frames (P60: 1; per picture: the ticks).
void paint(Hud& h, const Lists& l, Kind kind, float ticks, float picture) {
    h.load();
    setLists(l, h);
    dusk::game_clock::set_presentation_frames(ticks);
    dusk::game_clock::set_picture_frames(picture);
    dMeter2Draw_hudPaintBegin();
    if (l.meterShown && !l.meterInPass) drawMeter(h);
    if (l.talkShown && !l.talkInPass) drawTalk(h);
    const float hudFrames = dusk::game_clock::presentation_frames();
    const float tickFrames = dusk::game_clock::picture_frames();
    nativeHudPaintMark();
    if (kind == Kind::periodic) {
        h.skipped += hudFrames;
        nativeHudReplayStep();
    } else if (kind == Kind::keyed) {
        nativeHudReplaySound();
    } else {
        dusk::game_clock::set_presentation_frames(hudFrames + h.skipped);
        dusk::game_clock::set_picture_frames(tickFrames);
        h.skipped = 0.0f;
        dMeter2Draw_hudLevelSoundBegin();
        if (l.meterShown && l.meterInPass) drawMeter(h);
        if (l.talkShown && l.talkInPass) drawTalk(h);
        dusk::game_clock::set_presentation_frames(hudFrames);
        dusk::game_clock::set_picture_frames(tickFrames);
    }
    dusk::game_clock::set_presentation_frames(1.0f);
    h.store();
}
// A tick that skips its paint (P60 only).
void skippedPaint(Hud& h, const Lists& l) {
    h.load();
    setLists(l, h);
    dusk::game_clock::set_presentation_frames(1.0f);
    dMeter2Draw_hudTickStep();
    h.store();
}

// The pass would change nothing now (hudchange keys only such a recording).
bool passPure(const Hud& h, const Lists& l, float ticks) {
    static Hud copy;
    copy = h;
    copy.wire();
    copy.statics.talk = &copy.talk;
    sLogOn = false;
    const Visible before = visible(copy);
    const Statics beforeStatics = copy.statics;
    paint(copy, l, Kind::drawn, ticks, 1.0f);
    sLogOn = true;
    return visible(copy) == before && copy.statics.level == beforeStatics.level &&
           std::memcmp(copy.statics.halo, beforeStatics.halo, sizeof(beforeStatics.halo)) == 0;
}

enum Group { g756, g558, g35c, groupCount };
const char* const groupName[groupCount] = {"field_0x756 (light drops: sequence, drop and loop sparkles)",
                                           "field_0x558 (oxygen blink: frame, wraps, level sound)",
                                           "field_0x35c (spirit letters: halo delay, sparkles, halo frames)"};
Group groupOf(const std::string& e) {
    if (e.rfind("558", 0) == 0 || e.rfind("level", 0) == 0) return g558;
    if (e.rfind("delay", 0) == 0) return g35c;
    return g756;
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
    unsigned long long ticks = 0, pictures = 0, slowPictures = 0, skippedPaints = 0, drawn = 0, periodic = 0,
                       keyed = 0, haloWraps = 0, oneTickCompared = 0, crossings = 0;
    unsigned long long events[groupCount] = {}, wrong[ruleCount][groupCount] = {};
    unsigned failures = 0, oneTickSeeds = 0;
};

bool runSeed(u32 seed, Totals& t) {
    Xorshift r(seed);
    auto chance = [&](unsigned percent) { return r() % 100 < percent; };
    const unsigned N = 1 + r() % 8;
    const bool hudchangeOn = chance(50);
    const bool oneTick = chance(25);
    if (oneTick) ++t.oneTickSeeds;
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

    static Hud hud[ruleCount];
    for (Hud& h : hud) {
        h = Hud{};
        Xorshift rr(seed ^ 0x5eedu);
        h.init(rr);
    }
    const f32 crossingFrom = f32(g_drawHIO.mLightDrop.mPikariInterval * 15 + 1);
    bool ok = true;
    bool wrapped[ruleCount][kLetters] = {};
    float ticksSincePaint = 1.0f;
    unsigned sinceDrawn = 0, idle = 0, tick = 0;
    bool keyedAllowed = false, idleSound = false;
    std::string keyInputs;
    Visible keyVisible{};
    Lists lists{true, true, true, true};
    for (unsigned picture = 0; tick < 600; ++picture) {
        // The picture: its ticks, its lists, the tape's decision for its paint.
        if (!idle && chance(3)) {
            idle = 6 + r() % 15;
            idleSound = chance(50);
            if (idleSound) W.oxygen = 30;
        }
        const bool idleNow = idle > 0;
        if (idle) --idle;
        const unsigned k = oneTick ? 1 : chance(35) ? 1 : 2 + r() % 3;
        if (!idleNow) {
            lists.meterShown = !chance(8);
            lists.talkShown = !chance(8);
            lists.meterInPass = !chance(10);
            lists.talkInPass = !chance(12);
        }
        char inputs[200];
        std::snprintf(inputs, sizeof(inputs), "%d %d %d %d %d %d %d %d %g %g %g %d %g", W.oxygen, W.maxOxygen,
                      int(W.talkNow), int(W.fukiKind), int(lists.meterShown), int(lists.talkShown),
                      int(lists.meterInPass), int(lists.talkInPass), double(hud[p60].meter.mMeterAlphaRate[1]),
                      double(hud[p60].meter.mMeterAlphaRate[2]), double(hud[p60].meter.mpLightDropParent->getAlphaRate()),
                      int(hud[p60].letters()), double(ticksSincePaint));
        Kind kind = Kind::drawn;
        if (N >= 2 && sinceDrawn + 1 < N && !chance(8)) kind = Kind::periodic;
        if (N >= 2 && hudchangeOn && keyedAllowed && chance(60))
            kind = keyInputs == inputs && visible(hud[p60]) == keyVisible && passPure(hud[p60], lists, ticksSincePaint)
                       ? Kind::keyed
                       : Kind::drawn;
        if (kind == Kind::drawn && hudchangeOn && N >= 2) {
            keyedAllowed = passPure(hud[p60], lists, ticksSincePaint);
            keyInputs = inputs;
            keyVisible = visible(hud[p60]);
        } else if (kind == Kind::periodic) {
            keyedAllowed = false;
        }
        sinceDrawn = kind == Kind::drawn ? 0 : sinceDrawn + 1;
        ++t.pictures;
        if (k > 1) ++t.slowPictures;
        ++(kind == Kind::drawn ? t.drawn : kind == Kind::periodic ? t.periodic : t.keyed);

        for (unsigned j = 0; j < k; ++j, ++tick) {
            ++t.ticks;
            if (j) ++t.skippedPaints;
            Visible before[ruleCount], after[ruleCount];
            std::vector<std::string> ev[ruleCount];
            for (int c = 0; c < ruleCount; c++) {
                before[c] = visible(hud[c]);
                hud[c].events.clear();
                if (c == reference) {
                    paint(hud[c], lists, Kind::drawn, 1.0f, 1.0f);
                } else if (j == 0) {
                    paint(hud[c], lists, kind, ticksSincePaint, c == p60 ? 1.0f : ticksSincePaint);
                } else if (c == p60) {
                    skippedPaint(hud[c], lists);
                }
                after[c] = visible(hud[c]);
                ev[c] = hud[c].events;
                counterEvents(before[c], after[c], ev[c]);
                std::sort(ev[c].begin(), ev[c].end());
            }
            if (before[reference].c756 == crossingFrom && after[reference].c756 == crossingFrom + 1.0f) ++t.crossings;
            for (const auto& e : ev[reference]) ++t.events[groupOf(e)];
            for (int c = 0; c < ruleCount; c++)
                for (int i = 0; i < kLetters; i++)
                    if (after[c].halo[i] < before[c].halo[i]) wrapped[c][i] = true;

            // P60 against the reference, at every tick.
            bool anyWrapped[kLetters];
            for (int i = 0; i < kLetters; i++) anyWrapped[i] = wrapped[reference][i] || wrapped[p60][i];
            bool p60Wrong = ev[p60] != ev[reference];
            for (int g = 0; g < groupCount; g++)
                p60Wrong |= !sameState(after[p60], after[reference], Group(g), anyWrapped);
            if (p60Wrong) {
                if (ok) {
                    std::printf("COUNTEREXAMPLE seed=%u tick=%u picture=%u k=%u paint=%s N=%u hudchange=%d: P60 differs "
                                "from the reference\n",
                                seed, tick, picture, k, j ? "skipped" : kind == Kind::drawn ? "drawn"
                                                                       : kind == Kind::periodic ? "replayed" : "keyed",
                                N, int(hudchangeOn));
                    for (auto& e : ev[reference]) std::printf("  reference %s\n", e.c_str());
                    for (auto& e : ev[p60]) std::printf("  p60       %s\n", e.c_str());
                    printDifference(after[p60], after[reference]);
                }
                ok = false;
            }
            if (!(after[p60] == after[reference]) && !p60Wrong) ++t.haloWraps;
            // One tick a picture: P60 is the code before it, at every tick.
            if (oneTick) {
                ++t.oneTickCompared;
                if (!(after[p60] == after[perPicture]) || ev[p60] != ev[perPicture] ||
                    hud[p60].statics.level != hud[perPicture].statics.level ||
                    std::memcmp(hud[p60].statics.halo, hud[perPicture].statics.halo, sizeof(hud[p60].statics.halo))) {
                    if (ok)
                        std::printf("COUNTEREXAMPLE seed=%u tick=%u: one tick a picture, P60 differs from the code "
                                    "before it\n",
                                    seed, tick);
                    ok = false;
                }
            }
            // The control: wrong ticks per counter, then put back on the
            // reference so that every tick is judged on its own.
            bool controlWrapped[kLetters];
            for (int i = 0; i < kLetters; i++) controlWrapped[i] = wrapped[reference][i] || wrapped[perPicture][i];
            bool controlWrong = false;
            for (int g = 0; g < groupCount; g++) {
                const bool w = only(ev[perPicture], Group(g)) != only(ev[reference], Group(g)) ||
                               !sameState(after[perPicture], after[reference], Group(g), controlWrapped);
                if (w) ++t.wrong[perPicture][g];
                controlWrong |= w;
                if (p60Wrong &&
                    (only(ev[p60], Group(g)) != only(ev[reference], Group(g)) ||
                     !sameState(after[p60], after[reference], Group(g), anyWrapped)))
                    ++t.wrong[p60][g];
            }
            if (controlWrong && !oneTick) {
                const float keep = hud[perPicture].skipped;
                hud[perPicture] = hud[reference];
                hud[perPicture].wire();
                hud[perPicture].statics.talk = &hud[perPicture].talk;
                hud[perPicture].skipped = keep;
            }
            // A drawn paint resynchronises halo frames that wrapped (P37's domain).
            if (j == 0 && kind == Kind::drawn) {
                for (int c = 1; c < ruleCount; c++)
                    for (int i = 0; i < kLetters; i++)
                        hud[c].chars[i].field_0x14 = hud[reference].chars[i].field_0x14 - hud[c].statics.halo[i];
                std::memset(wrapped, 0, sizeof(wrapped));
            }

            // The tick's logic (the same for every HUD), after its paint.
            if (!idleNow && chance(6)) W.oxygen = std::clamp(W.oxygen + int(r() % 21) - 12, 0, W.maxOxygen);
            if (!idleNow && chance(2)) W.talkNow = !W.talkNow;
            if (!idleNow && chance(2)) W.fukiKind = chance(85) ? 8 : 3;
            const int dropsAlpha = idleNow ? 0 : chance(4) ? (chance(50) ? 1 : 2) : -1;
            const f32 meterAlpha[2] = {
                idleNow ? (idleSound ? 0.0f : 1.0f) : chance(4) ? (chance(50) ? 0.0f : 0.4f) : -1.0f,
                idleNow ? 1.0f : chance(4) ? (chance(50) ? 0.0f : 0.6f) : chance(6) ? 1.0f : -1.0f};
            const int dropLogic = !idleNow && chance(2) ? (chance(60) ? 2 : 1) : 0;
            const int typed = idleNow ? -1 : chance(2) ? -1 : int(r() % 2);
            for (Hud& h : hud) {
                if (dropsAlpha >= 0) h.meter.mpLightDropParent->setAlphaRate(dropsAlpha == 2 ? 0.0f : 1.0f);
                if (idleNow) h.meter.mpLightDropParent->setAlphaRate(0.0f);
                if (meterAlpha[0] >= 0.0f) h.meter.mMeterAlphaRate[1] = meterAlpha[0];
                if (meterAlpha[1] >= 0.0f) h.meter.mMeterAlphaRate[2] = meterAlpha[1];
                // dMeter2Draw_c::drawLightDrop (logic): 2 a completed vessel, 1 a tear collected.
                if (dropLogic == 2) {
                    h.meter.field_0x756 = 0;
                    if (h.meter.field_0x62c[0] == 0.0f) h.meter.field_0x62c[0] = 18.0f;
                } else if (dropLogic == 1) {
                    h.meter.field_0x756 = -1;
                }
                s16& n = h.letters();
                n = typed < 0 ? s16(0) : s16(std::min(kLetters, n + typed));
                for (int i = 0; i < kLetters; i++) h.chars[i].field_0x19 = u8(i & 1);
            }
        }
        ticksSincePaint = float(k);
    }
    if (!ok) ++t.failures;
    return ok;
}
}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 2000;
    Totals t;
    for (unsigned seed = 1; seed <= seeds; ++seed) runSeed(seed, t);
    std::printf("P60 HUD counters by logic tick: seeds=%u ticks=%llu pictures=%llu (%llu of several ticks, %llu "
                "skipped paints; paints drawn %llu, replayed %llu, keyed %llu); P60 rule: %u seeds with a "
                "counterexample, ticks that differ only in a halo frame that wrapped (P37 catch-up, not a counter) %llu; one tick "
                "a picture (%u seeds): %llu ticks identical to the code before P60\n",
                seeds, t.ticks, t.pictures, t.slowPictures, t.skippedPaints, t.drawn, t.periodic, t.keyed, t.failures,
                t.haloWraps, t.oneTickSeeds, t.oneTickCompared);
    bool controls = true;
    for (int g = 0; g < groupCount; g++) {
        std::printf("P60 %s: reference events %llu%s; ticks wrong: P60 %llu, negative control (per picture, the code "
                    "before P60) %llu\n",
                    groupName[g], t.events[g],
                    g == g756 ? (" (== crossings " + std::to_string(t.crossings) + ")").c_str() : "", t.wrong[p60][g],
                    t.wrong[perPicture][g]);
        if (t.wrong[perPicture][g] == 0) controls = false;
    }
    if (t.failures) return 1;
    if (!controls) {
        std::printf("NEGATIVE CONTROL FAILED: the per-picture code matched the reference for a counter\n");
        return 1;
    }
    return 0;
}
