// Host test of the entry window telemetry (runtime/entry_window.hpp): exclusive
// time of nested scopes without double counting, the window's open and close
// rules, which pictures it keeps, and the log lines' length and schema.
#include "../runtime/entry_window.hpp"
#include "../runtime/scene_transition.hpp"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

using namespace dusk::native::entry;

namespace {

// Scopes nested the way the painter nests them: command > texture > decode,
// with a sibling submit, closed in order. Every tick belongs to one part.
void testExclusiveNesting() {
    Stack s;
    assert(s.push());                  // command (100)
    assert(s.push());                  //   texture (60)
    assert(s.push());                  //     decode (45)
    assert(s.pop(45) == 45);
    assert(s.pop(60) == 15);           // texture exclusive = 60 - 45
    assert(s.push());                  //   submit (10)
    assert(s.pop(10) == 10);
    assert(s.pop(100) == 100 - 60 - 10);
    // The parts add up to the outer scope: 45 + 15 + 10 + 30 = 100.
    assert(s.depth == 0);
}

void testDepthLimit() {
    Stack s;
    for (unsigned n = 0; n < maxDepth; n++) assert(s.push());
    assert(!s.push());                 // refused: its time stays with the parent
    for (unsigned n = 0; n < maxDepth; n++) s.pop(1);
    assert(s.depth == 0);
}

void testThreadTable() {
    table = {};
    windowOn = true;
    markGameThread();
    // command (100) { texture (60) { decode (45) }, sync wait span 20, takeover 30 with a command inside (12) }
    assert(stack.push());                                        // command
    assert(stack.push()); assert(stack.push());                  // texture, decode
    scopeEnd(2, 45);
    scopeEnd(1, 60);
    const auto wait = spanOpen();
    spanClose(wait, partSyncWait, 20);
    const auto takeover = spanOpen();
    assert(stack.push());                                        // a draw the game thread makes in the worker's place
    scopeEnd(0, 12);
    spanClose(takeover, partSyncTakeover, 30);
    scopeEnd(0, 100);                                            // the outer command
    const auto& t = table.ticks[0];
    assert(t[2] == 45 && t[1] == 15 && t[partSyncWait] == 20 && t[partSyncTakeover] == 18);
    // 45 + 15 + 20 + 18 + 12 (inner command) + outer command exclusive.
    // The outer is 100 - 60 (texture) - 20 (wait) - 30 (takeover with its draw) = -10 ?
    // The spans lay outside texture here: 60 + 20 + 30 = 110 > 100, so the outer clamps at zero.
    assert(t[0] == 12 + 0);
    stack.gameThread = false;
    assert(stack.push());
    scopeEnd(0, 7);
    assert(table.ticks[1][0] == 7 && table.ticks[0][0] == 12);   // other threads keep their own row
    // Off: a span marks nothing.
    windowOn = false;
    const auto off = spanOpen();
    assert(!off.on);
    table = {};
}

Picture picture(unsigned frame, float loop, unsigned draws, unsigned index) {
    Picture p;
    p.frame = frame; p.index = index; p.loop = loop; p.draws = std::uint16_t(draws);
    p.ticks = 1; p.room = 1;
    std::snprintf(p.stage, sizeof(p.stage), "F_SP104");
    p.seg[segExec] = loop * 0.9f; p.seg[segPace] = 0.01f;
    p.game[13] = loop * 0.8f; p.game[0] = loop * 0.05f;
    p.close();
    return p;
}

void testClose() {
    Picture p = picture(1, 100, 10, 1);
    // rest and unscoped complete the partition.
    assert(p.seg[segRest] > 9.98f && p.seg[segRest] < 9.99f);   // 100 - 90 - 0.01
    float sum = 0;
    for (float g : p.game) sum += g;
    assert(std::abs(sum + p.unscoped - p.loop) < 1e-3f);
    // Overfull marks never make negative time.
    Picture over; over.loop = 10; over.seg[segExec] = 12; over.close();
    assert(over.seg[segRest] == 0 && over.unscoped == 10);
}

void testWindowRules() {
    Window w;
    assert(!w.open() && !w.add(picture(1, 100, 1, 1)));
    // The Alpha 27 case: quiet small pictures, a 317 ms spike with 167 draws, then quiet again.
    w.arm(5, "ready", 0, false);
    unsigned frame = 3810;
    bool closed = false;
    for (unsigned n = 0; n < 8 && !closed; n++) closed = w.add(picture(frame++, 34, 5, n));
    assert(!closed && w.open());
    closed = w.add(picture(frame++, 317.45f, 167, 8));      // 3818 here, the spike
    assert(!closed && w.spikes() == 1 && w.worstFrame() == frame - 1);
    for (unsigned n = 0; n < 7 && !closed; n++) closed = w.add(picture(frame++, 33, 160, 9 + n));
    assert(!closed);                                         // 7 quiet after the spike: not yet
    closed = w.add(picture(frame++, 33, 160, 16));
    assert(closed && w.reason() == Close::afterSpike && !w.open());
    const Picture* kept[keptCapacity];
    const unsigned n = w.kept(kept);
    // Two first drawn (the first two with draws) and the one spike, oldest first.
    assert(n == 3);
    assert(kept[0]->frame < kept[1]->frame && kept[1]->frame < kept[2]->frame);
    assert(kept[2]->loop == 317.45f);
    assert(w.firstDrawFrame() == 3810);

    // No spike: settles after the minimum number of pictures with a quiet run.
    w.arm(6, "ready", 0, true);
    closed = false;
    unsigned seen = 0;
    while (!closed && seen < 200) closed = w.add(picture(100 + seen, 33, 150, seen)), seen++;
    assert(w.reason() == Close::settled && seen == 40);

    // Never settling: capped by pictures, and by milliseconds.
    w.arm(7, "room", 0, false);
    seen = 0; closed = false;
    while (!closed && seen < 500) closed = w.add(picture(seen, 60, 150, seen)), seen++;
    assert(w.reason() == Close::cap && seen == 120);
    w.arm(8, "room", 0, false);
    closed = w.add(picture(1, 9000, 150, 1));
    assert(closed && w.reason() == Close::cap);

    // Re-arming while open closes it first.
    w.arm(9, "ready", 0, false);
    assert(w.abandon() && w.reason() == Close::rearmed && !w.abandon());
}

void testKeepWorst() {
    Config config;
    Window w(config);
    w.arm(1, "ready", 0, false);
    // Partial pictures are never "first drawn"; 12 spikes: only the 6 worst stay.
    w.add(picture(1, 30, 50, 0));
    for (unsigned n = 0; n < 12; n++) w.add(picture(10 + n, 100 + float(n) * 10, 100, n + 1));
    const Picture* kept[keptCapacity];
    const unsigned n = w.kept(kept);
    assert(n <= keptCapacity);
    // The first two drawn (frames 1 and 10) are pinned; the six worst of the rest are 160..210.
    assert(n == 8 && kept[0]->frame == 1 && kept[1]->frame == 10);
    unsigned worst = 0;
    for (unsigned i = 2; i < n; i++) { assert(kept[i]->loop >= 160.0f); worst++; }
    assert(worst == 6);
}

void testText() {
    Window w;
    w.arm(5, "ready", 0, false);
    Picture p = picture(3819, 317.45f, 167, 21);
    p.stage[0] = 'F'; p.partial = false; p.warming = true;
    p.seg[segExec] = 306.04f;
    p.game[0] = 120.5f; p.game[1] = 30.2f; p.game[2] = 22.8f; p.game[3] = 40.1f; p.game[4] = 3.3f; p.game[5] = 1.0f;
    p.game[13] = 80.0f; p.game[14] = 4.0f; p.game[15] = 6.0f; p.game[partSyncWait] = 2.0f; p.game[partSyncTakeover] = 1.5f;
    p.bg[0] = 90.1f; p.bg[1] = 20.5f; p.bg[3] = 33.3f;
    p.gpuBegin = 0.3f; p.gpuIdle = 258.94f; p.gpuBusy = 43.44f; p.gpuJobs = 17; p.syncs = 12; p.takeovers = 3;
    p.binds = 85; p.conversions = 24; p.decodedKb = 1536; p.evictions = 2;
    p.close();
    std::vector<std::string> lines;
    formatPicture(5, p, [&](const char* text) { lines.emplace_back(text); });
    assert(lines.size() >= 4);
    for (const auto& line : lines) {
        assert(line.size() <= 240 && line.rfind("Native entry ", 0) == 0);
        assert(line.find(" w=5 ") != std::string::npos);
    }
    assert(lines[0].find("f=3819") != std::string::npos && lines[0].find("fl=w") != std::string::npos);
    assert(lines[0].find("exec=306.04") != std::string::npos);
    // Prefixes are complete (not cut by a buffer): window, picture, flags, loop and the group label.
    assert(lines[0].find(" loop=317.45 | main: pace=") != std::string::npos);
    for (const auto& line : lines) assert(line.find(" f=3819") != std::string::npos);
    bool labels = false;
    for (const auto& line : lines) labels |= line.find("(exclusive; with unscoped = loop):") != std::string::npos;
    assert(labels);
    bool game = false, bg = false, gpu = false;
    for (const auto& line : lines) {
        game |= line.find("Native entry game") == 0 && line.find("syncwait=2.00") != std::string::npos;
        bg |= line.find("Native entry bg") == 0 && line.find("vtx=33.30") != std::string::npos;
        gpu |= line.find("Native entry gpu") == 0 && line.find("conv=24") != std::string::npos;
    }
    assert(game && bg && gpu);
    // A long list continues on a second line that names its window and picture again.
    for (auto& g : p.game) g = 123.45f;
    lines.clear();
    formatPicture(5, p, [&](const char* text) { lines.emplace_back(text); });
    unsigned gameLines = 0;
    for (const auto& line : lines) if (line.find("Native entry game w=5 f=3819") == 0) { gameLines++; assert(line.size() <= 240); }
    assert(gameLines >= 2);

    w.add(p);
    w.arm(5, "ready", 0, false);
    for (unsigned n = 0; n < 130; n++) w.add(picture(n, 60, 100, n));
    lines.clear();
    formatSummary(w, 3, "F_SP104", 1, [&](const char* text) { lines.emplace_back(text); });
    assert(lines.size() >= 3);  // the bg line is left out when no other thread charged anything
    for (const auto& line : lines) assert(line.size() <= 240 && line.rfind("Native entry window 5 ", 0) == 0);
    assert(lines[0].find("reason=cap") != std::string::npos && lines[0].find("pictures=120") != std::string::npos);
    for (const auto& line : lines) std::puts(line.c_str());
}

}  // namespace

int main() {
    {
        dusk::native::CurtainWarmup warm;
        for(float ms:{15.0f,33.0f,46.9f})warm.observe(false,true,ms);
        assert(!warm.ready());
        for(float ms:{353.0f,418.0f,86.0f,48.0f,47.0f})warm.observe(true,true,ms);
        assert(!warm.ready());
        warm.observe(true,false,40.0f);
        for(float ms:{50.0f,48.0f,49.0f})warm.observe(true,true,ms);
        assert(warm.ready());
        warm={};
        for(unsigned n=0;n<44;++n)warm.observe(true,true,80.0f);
        assert(!warm.ready()&&!warm.expired(3999.0f)&&warm.expired(4000.0f));
        warm.observe(true,true,80.0f);
        assert(warm.expired(3999.0f));
    }
    testExclusiveNesting();
    testDepthLimit();
    testThreadTable();
    testClose();
    testWindowRules();
    testKeepWorst();
    {
        Window w;
        w.arm(1,"room",0,false);
        w.add(picture(1,35,12,0));w.add(picture(2,37,12,1));
        w.add(picture(3,53,40,2));
        for(unsigned i=4;i<15;++i)w.add(picture(i,100+i,90,i));
        const Picture* kept[keptCapacity];
        const auto n=w.kept(kept);
        assert(n==keptCapacity && w.firstSlowFrame()==3 && kept[2]->frame==3);
    }
    testText();
    std::puts("entry_window_test ok");
}
