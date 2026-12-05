// Property tests of the harness invariants (docs/INVARIANTS.md, protocol item
// P26). Built and run by Tools/3ds/test_harness_rows.py, which first copies the
// production statements this file runs out of the sources (hr_*.inc): a
// statement that changes or disappears fails the runner, and a statement that
// changes meaning fails a property here. The runner also builds this file once
// per row with a planted mutant and requires that row to fail.
//
// Rows:
//   I-TEST-5   the one-draw stage in F_SP117 room 3: every stage name of the
//              room table x rooms -1..64 x one-draw-everywhere.txt x plans
//              (gpu stage or not, dump or not) through the real measured_dump.hpp,
//              and walk-ins between rooms 2 and 3 at every picture of a
//              measurement (P46: the rule is decided again every picture);
//   I-TEST-6   measured::keep (verbatim) with a writer of any length: a
//              measurement is kept whole or counted as refused (fixed seeds
//              and every length around the space left);
//   I-TEST-8   warpWaitedTooLong at 1-240 pictures a second with stalls: the
//              test gives up exactly when 150 s have passed;
//   I-TEST-9   applyTravelLoadout and the travel request (verbatim) over
//              random scene sequences: each request is applied once, at the
//              next PLAY_SCENE phase_00, with the latest values;
//   I-TEST-10  the resume decision after a restart (verbatim), exhaustive over
//              its inputs: after a recorded GPU stop the test resumes at the
//              next zone and never retries the stopped one;
//   I-TEST-11  developerWarp's title pools (verbatim): the four pools the
//              title scene owns survive dComIfGp_itemDataInit;
//   I-TEST-13  the route clock (phaseFrames, routePhase, the phase advance of
//              stepTour and the pad's route time, verbatim): by induction over
//              every reachable (phase, tick) and picture size 1-4, the phase
//              and tick of every logic tick do not depend on how ticks group
//              into pictures; route=pictures is the negative control.
//              With target_pictures (L31) the target phase is held until it
//              had that many pictures, so its length depends on the picture
//              rate by design: over random picture sizes 1-6 the tick labels
//              stay consecutive (every tick of a phase, in order, never a
//              later phase's label in a picture whose phase is then held),
//              the phase has its pictures or reached its 900-tick bound,
//              and it is longer than its ticks only while pictures were
//              missing. Mutants: the pad carrying out of a held target phase,
//              and stepTour counting the picture differently from the pad.
//   I-TEST-20  a game event inside a route phase does not eat the phase
//              (L31b; the row's own comment above its namespace). Negative
//              control: event_hold=0, the rule before L31b, and case 211.
//   I-TEST-13-START  the room case's start in logic ticks (P64, verbatim:
//              the boundary functions, the pad's and the tick sample's
//              boundary statements, stepTour and its load and settle cases):
//              over random worlds and pictures of 1-4 ticks, route tick 0 is
//              the per-tick oracle's, a fixed count of ticks after arrival;
//              with one tick a picture it is the tick of the code before P64.
//              Negative control: that code (arrival and settle end per picture).
//
// A failure prints COUNTEREXAMPLE <row> ... seed=... and exits 1. A known,
// documented counterexample prints KNOWN and is counted, not failed.
// Usage: harness-rows [ROW]   (only that row; used by the negative controls)
#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#ifndef SYSCLOCK_ARM11
#define SYSCLOCK_ARM11 268111856ULL
#endif

extern "C" void OSReport(const char*, ...) {}
#include "measured_dump.hpp"
#include "tour_route.hpp"
#include "simulated_link.hpp"

namespace {
struct Random {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return unsigned(next() % n); }
};
Random seeded(std::uint64_t seed) { return Random{seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull}; }
int failures = 0;
unsigned long long known = 0;
void fail(const char* row, const std::string& what, std::uint64_t seed) {
    if (++failures <= 40) std::printf("COUNTEREXAMPLE %s %s seed=%llu\n", row, what.c_str(), static_cast<unsigned long long>(seed));
}
std::string format(const char* fmt, ...) {
    char text[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    return text;
}
}

// ---- stand-ins measured_dump.hpp calls ---------------------------------------
namespace dusk::native {
bool oneDrawNow = false;
void flagNextFrameTelemetry(std::uint8_t) {}
void platformSetGpuDiagnostics(bool, bool oneDrawPerList) { oneDrawNow = oneDrawPerList; }
bool gxWorkerDrawing() { return true; }
bool gxWorkerResting() { return false; }
void holdGxWorkerTrials(bool) {}
}
extern "C" volatile std::uint32_t duskGxOwnerTiming = 0;
extern "C" void duskGxOwnerTimesTake(std::uint32_t*, std::uint16_t*, std::uint32_t*, std::uint16_t*) {}

// ======================= I-TEST-5 ==========================================
namespace row5 {
namespace measured = dusk::native::measured;
struct Status { const char* stage; int room; };
bool everywhere = false;
bool oneDrawEverywhere() { return everywhere; }
#include "hr_one_draw_stop.inc"
// serviceDevConsole's first statement (dev_console.cpp), once per picture.
void service(const Status& status) {
    (void)status;  // unused by a planted mutant
#include "hr_one_draw_set.inc"
}
const char* const stages[]{
#include "hr_stages.inc"
};
struct Outcome { unsigned oneDrawInStop{}; unsigned oneDraw{}; bool leftOutLine{}; bool complete{}; bool gpuLines{}; };
bool stopRoom(const Status& s) { return s.stage && std::string_view(s.stage) == "F_SP117" && s.room == 3; }
// One measurement from its request to its end; the player may walk into
// `moveTo` before picture `moveAt` (the pictures before the gpu stage).
Outcome measure(const measured::Plan& plan, bool forDump, Status where, const Status* moveTo, unsigned moveAt) {
    using namespace dusk::native;
    Outcome out;
    measured::pendingBytes = 0;
    measured::pendingRefused = 0;
    oneDrawNow = false;
    service(where);
    measured::begin(plan, forDump, "zone=1 phase=still");
    FrameTelemetryInput picture{};
    Status at = where;
    for (unsigned n = 0; n < 400; ++n) {
        if (moveTo && n == moveAt) { at = *moveTo; service(at); }
        picture.frame = n + 1;
        if (oneDrawNow) { ++out.oneDraw; if (stopRoom(at) && !everywhere) ++out.oneDrawInStop; }
        const bool done = measured::advance(picture, 0, forDump);
        if (forDump ? done : measured::state.stage == measured::Stage::idle) { out.complete = true; break; }
        service(at);
    }
    std::string text;
    if (forDump) {
        static char buffer[64 * 1024];
        if (std::FILE* file = fmemopen(buffer, sizeof(buffer), "w")) {
            measured::write(file);
            const long length = std::ftell(file);
            std::fclose(file);
            text.assign(buffer, std::size_t(std::max(0L, length)));
        }
        measured::finish();
        if (oneDrawNow) out.complete = false;  // the dump's end must restore ordinary lists
    } else {
        text.assign(measured::pending, measured::pendingBytes);
    }
    out.leftOutLine = text.find("one_draw_lists=left out") != std::string::npos;
    // Any trace of the one-draw stage in the text (its pictures or its owner times).
    out.gpuLines = text.find("stage=gpu ") != std::string::npos || text.find("stage=settle ") != std::string::npos ||
                   text.find("[measure gpu owners]") != std::string::npos;
    if (text.find("[measure]") == std::string::npos) out.complete = false;
    return out;
}
// Walk-ins (P46): the player crosses between F_SP117 rooms 2 and 3 at every
// picture of a measurement after its first. Into the stop room: no one-draw
// picture there, and the measurement is either whole (the crossing came after
// its last one-draw picture) or has no gpu stage at all and says so, like one
// begun in room 3. Out of the stop room: the stage stays left out (begin()).
unsigned long long walkIns() {
    namespace measured = dusk::native::measured;
    everywhere = false;
    unsigned long long cases = 0;
    const Status two{"F_SP117", 2}, three{"F_SP117", 3};
    const measured::Plan plans[]{measured::dumpPlan, {8, 2, 2, false, 0}, {8, 0, 1, true, 0}, {8, 2, 0, false, 0}};
    for (const auto& plan : plans)
    for (int dump = 0; dump < 2; ++dump) {
        const unsigned total = measured::picturesOf(plan), before = 4 + plan.processes + plan.sections;
        const unsigned oneDrawEnd = before + plan.gpu + (dump && plan.gpu ? 1u : 0u);  // first picture after the one-draw ones
        for (unsigned at = 1; at < total; ++at) {
            ++cases;
            const auto in = measure(plan, dump != 0, two, &three, at);
            const bool dropped = plan.gpu && at < oneDrawEnd;
            const unsigned want = !plan.gpu ? 0u : dropped ? (at > before ? at - before : 0u) : oneDrawEnd - before;
            if (!in.complete || in.oneDrawInStop || in.oneDraw != want || in.leftOutLine != dropped ||
                in.gpuLines != (plan.gpu && !dropped))
                fail("I-TEST-5", format("walk-in room 2 -> 3 at picture %u of %u (gpu=%u dump=%d): %u one-draw pictures in room 3, "
                     "%u in all (want %u), left-out line %d (want %d), gpu lines %d, complete %d", at, total, plan.gpu, dump,
                     in.oneDrawInStop, in.oneDraw, want, int(in.leftOutLine), int(dropped), int(in.gpuLines), int(in.complete)), cases);
            ++cases;
            const auto out = measure(plan, dump != 0, three, &two, at);
            if (!out.complete || out.oneDraw || out.leftOutLine != (plan.gpu != 0) || out.gpuLines)
                fail("I-TEST-5", format("walk-out room 3 -> 2 at picture %u of %u (gpu=%u dump=%d): %u one-draw pictures, "
                     "left-out line %d, gpu lines %d, complete %d", at, total, plan.gpu, dump, out.oneDraw, int(out.leftOutLine),
                     int(out.gpuLines), int(out.complete)), cases);
        }
    }
    return cases;
}
unsigned long long run() {
    unsigned long long cases = 0;
    const measured::Plan plans[]{{12, 6, 3, false, 0}, {8, 2, 0, false, 0}, {8, 0, 1, true, 0}};
    for (const char* stage : stages) {
        for (int room = -1; room <= 64; ++room) {
            for (int e = 0; e < 2; ++e) {
                everywhere = e != 0;
                for (const auto& plan : plans) {
                    for (int dump = 0; dump < 2; ++dump) {
                        const Status where{stage, room};
                        const auto out = measure(plan, dump != 0, where, nullptr, 0);
                        ++cases;
                        const bool stop = stopRoom(where) && !everywhere;
                        const unsigned want = stop || !plan.gpu ? 0u : plan.gpu + (dump ? 1u : 0u);
                        if (!out.complete || out.oneDraw != want || out.leftOutLine != (stop && plan.gpu != 0))
                            fail("I-TEST-5", format("%s room %d everywhere=%d gpu=%u dump=%d: %u one-draw pictures (want %u), "
                                 "left-out line %d, complete %d", stage, room, int(everywhere), plan.gpu, dump, out.oneDraw, want,
                                 int(out.leftOutLine), int(out.complete)), cases);
                    }
                }
            }
        }
    }
    return cases;
}
}

// ======================= I-TEST-6 ==========================================
namespace row6 {
char pending[sizeof(dusk::native::measured::pending)];
std::size_t pendingBytes{};
unsigned pendingRefused{};
std::string next;
Random* chunks = nullptr;
void fakeWrite(std::FILE* file) {
    std::size_t at = 0;
    while (at < next.size()) {
        const std::size_t chunk = std::min<std::size_t>(1 + chunks->below(3000), next.size() - at);
        std::fwrite(next.data() + at, 1, chunk, file);
        at += chunk;
    }
}
#define HR_KEEP_WRITE(file) fakeWrite(file)
#include "hr_keep.inc"
#undef HR_KEEP_WRITE
std::string textOf(std::size_t length, std::uint64_t seed) {
    std::string text(length, 'x');
    Random r = seeded(seed);
    for (auto& c : text) c = char('a' + r.below(26));
    if (length) text[0] = '\n';
    return text;
}
bool keepOne(std::size_t length, std::uint64_t seed, unsigned long long& cases) {
    next = textOf(length, seed);
    const std::size_t before = pendingBytes;
    const unsigned refusedBefore = pendingRefused;
    std::string kept(pending, pendingBytes);
    keep();
    ++cases;
    const bool whole = pendingBytes == before + length && pendingRefused == refusedBefore &&
                       std::memcmp(pending + before, next.data(), length) == 0;
    const bool refused = pendingBytes == before && pendingRefused == refusedBefore + 1;
    const bool earlierIntact = std::memcmp(pending, kept.data(), before) == 0;
    if ((!whole && !refused) || !earlierIntact) {
        fail("I-TEST-6", format("space %zu, measurement of %zu bytes: kept %zu bytes, refused %u -> %u, earlier intact %d",
             sizeof(pending) - before, length, pendingBytes - before, refusedBefore, pendingRefused, int(earlierIntact)), seed);
        return false;
    }
    return true;
}
unsigned long long run() {
    unsigned long long cases = 0;
    for (std::uint64_t seed = 1; seed <= 400; ++seed) {
        Random r = seeded(seed);
        chunks = &r;
        pendingBytes = 0;
        pendingRefused = 0;
        // A zone's measurements: the first 22-28 KB, then 4-5 KB each, with some
        // much longer ones (a busy room's sections), until the buffer refuses.
        for (unsigned m = 0; m < 60; ++m) {
            std::size_t length = m == 0 ? 22000 + r.below(6000) : 4000 + r.below(1200);
            if (r.below(10) == 0) length = r.below(140 * 1024);
            if (!keepOne(length, seed * 1000 + m, cases)) break;
        }
    }
    // Every length around the space left, at several fill levels.
    Random r = seeded(99);
    chunks = &r;
    const std::size_t total = sizeof(pending);
    for (std::size_t space : {std::size_t(12 * 1024), std::size_t(12 * 1024 + 1), std::size_t(12 * 1024 + 7), std::size_t(13000),
                              std::size_t(20000), std::size_t(65536), total}) {
        for (std::size_t length : {std::size_t(0), std::size_t(1), space / 2, space - 3, space - 2, space - 1, space,
                                   space + 1, space + 2, space + 100, space * 2}) {
            pendingBytes = total - space;
            pendingRefused = 0;
            std::memset(pending, 'p', pendingBytes);
            keepOne(length, space * 7 + length, cases);
        }
    }
    chunks = nullptr;
    return cases;
}
}

// ======================= I-TEST-8 ==========================================
namespace row8 {
std::uint64_t now = 0;
std::uint64_t svcGetSystemTick() { return now; }
struct { std::uint64_t zoneTick; unsigned waitFrames; } tour;
#include "hr_seconds.inc"
#include "hr_warp_waited.inc"
unsigned long long run() {
    unsigned long long pictures = 0;
    const unsigned rates[]{1, 2, 5, 10, 15, 20, 24, 25, 30, 40, 50, 60, 90, 120, 240};
    for (unsigned rate : rates) {
        for (std::uint64_t seed = 1; seed <= 40; ++seed) {
            Random r = seeded(seed * 1000 + rate);
            now = (std::uint64_t(r.below(1u << 30)) << 8) + r.below(1000);
            tour.zoneTick = now;
            tour.waitFrames = 0;
            const std::uint64_t limit = 150ull * SYSCLOCK_ARM11;
            for (unsigned n = 0; n < 200000; ++n) {
                std::uint64_t step = SYSCLOCK_ARM11 / rate;
                step = step * (70 + r.below(61)) / 100;              // jitter
                if (r.below(500) == 0) step += r.below(3) * SYSCLOCK_ARM11;  // a stall of up to 2 s more
                now += std::max<std::uint64_t>(1, step);
                ++tour.waitFrames;  // as the warp branch does before it asks
                const bool given = warpWaitedTooLong();
                ++pictures;
                const bool due = now - tour.zoneTick >= limit;
                if (given != due) {
                    fail("I-TEST-8", format("%u pictures a second: gave up=%d after %.3f s (%u pictures)", rate, int(given),
                         double(now - tour.zoneTick) / SYSCLOCK_ARM11, tour.waitFrames), seed);
                    break;
                }
                if (given) break;
            }
        }
    }
    return pictures;
}
}

// ======================= I-TEST-9 ==========================================
namespace row9 {
namespace story { enum class Checkpoint : std::uint8_t { none, opening, ordon, grove }; }
#include "hr_pending_travel.inc"
struct Applied { int kind; int form; std::uint32_t seed; story::Checkpoint checkpoint; unsigned initsBefore; };
std::vector<Applied> applied;
unsigned inits = 0;
void dComIfGs_init() { ++inits; }
void storyCheckpoint(story::Checkpoint checkpoint, int form) { applied.push_back({1, form, 0, checkpoint, inits}); }
void developerLoadout(int form, std::uint32_t seed) { applied.push_back({2, form, seed, story::Checkpoint::none, inits}); }
#include "hr_apply_travel.inc"
// developerWarp's request, with its locals.
void request(bool developerSession, bool clearSave, int form, std::uint32_t seed, story::Checkpoint checkpoint) {
    struct { std::uint32_t seed; story::Checkpoint checkpoint; } zone{seed, checkpoint};
#include "hr_set_travel.inc"
}
unsigned long long run() {
    unsigned long long events = 0;
    for (std::uint64_t seed = 1; seed <= 3000; ++seed) {
        Random r = seeded(seed);
        pendingTravel = {};
        applied.clear();
        inits = 0;
        bool have = false;
        struct { bool active, clearSave; int form; std::uint32_t seed; story::Checkpoint checkpoint; } last{};
        for (unsigned e = 0; e < 40; ++e) {
            const unsigned kind = r.below(10);
            ++events;
            if (kind < 3) {
                // A travel request (developerWarp): the session flag after its own update.
                const bool clearSave = r.below(2), session = clearSave || r.below(2);
                const auto checkpoint = r.below(3) == 0 ? story::Checkpoint(1 + r.below(3)) : story::Checkpoint::none;
                const int form = int(r.below(2));
                const std::uint32_t value = std::uint32_t(r.next());
                request(session || checkpoint != story::Checkpoint::none, clearSave, form, value, checkpoint);
                last = {session || checkpoint != story::Checkpoint::none, clearSave, form, value, checkpoint};
                have = true;
            } else if (kind < 6) {
                // d_s_play phase_00 of a PLAY_SCENE, called again while resetGame() is not done.
                const std::size_t before = applied.size();
                const unsigned initsBefore = inits;
                const unsigned calls = 1 + r.below(3);
                for (unsigned c = 0; c < calls; ++c) applyTravelLoadout();
                const std::size_t want = have && last.active ? 1 : 0;
                if (applied.size() - before != want) {
                    fail("I-TEST-9", format("phase_00 x%u applied %zu loadouts, want %zu", calls, applied.size() - before, want), seed);
                    break;
                }
                if (want) {
                    const auto& a = applied.back();
                    const bool story = last.checkpoint != story::Checkpoint::none;
                    const unsigned wantInits = story || last.clearSave ? 1u : 0u;
                    if (a.kind != (story ? 1 : 2) || a.form != last.form || (story ? a.checkpoint != last.checkpoint : a.seed != last.seed) ||
                        inits - initsBefore != wantInits || a.initsBefore != initsBefore + wantInits)
                        fail("I-TEST-9", format("phase_00 applied kind %d form %d (want %d form %d), save cleared %u times (want %u)",
                             a.kind, a.form, story ? 1 : 2, last.form, inits - initsBefore, wantInits), seed);
                }
                have = false;
            }
            // Otherwise a picture of the running scene: nothing calls applyTravelLoadout (the
            // runner's gate: its one call site is d_s_play.cpp phase_00 of a PLAY_SCENE).
        }
    }
    return events;
}
}

// ======================= I-TEST-10 =========================================
namespace row10 {
#include "hr_tour_mode.inc"
#include "hr_resume_point.inc"
namespace story { constexpr unsigned stepCount = 3; }
enum { tourIdle, tourWarp };
struct DevGameStatus {};
struct { unsigned cases[32]{}, caseCount{}; } harness;
struct {
    char dir[64]{};
    int mode{}, state{};
    unsigned index{}, finished{}, failures{}, storyFirst{}, limit{};
    bool roomRetry{};
} tour;
unsigned entryCount = 0, entriesOfMode = 8;
constexpr char statePath[] = "sdmc:/3ds/DuskLight/harness-rows-state.txt";
struct Model { bool gpuStop, archiveOk, writeOk; } model;
struct Log { std::vector<std::pair<unsigned, std::string>> summaries; int resumedAt = -1; std::string ended; bool unlinked = false; } log;
#include "hr_has_story.inc"
#include "hr_story_zone.inc"
#include "hr_listed_after.inc"
#include "hr_last_zone.inc"
#include "hr_number.inc"
void buildEntries(int mode) { entryCount = mode == modeStory ? story::stepCount : entriesOfMode; }
bool gpuCanaryPreviousStartStoppedGpu() { return model.gpuStop; }
bool archiveInterruptedRoom() { return model.archiveOk; }
bool writeState(ResumePoint = inZone) { return model.writeOk; }
void restoreElapsed(const char*) {}
void resumeBootZone() { log.resumedAt = int(tour.index); tour.state = tourWarp; }
void endTour(const char* why) { log.ended = why; tour.state = tourIdle; }
void summaryFailure(unsigned index, const char* status) { log.summaries.push_back({index, status}); }
void appendStoryResult(unsigned, const char*, const DevGameStatus&) {}
int unlink(const char*) { log.unlinked = true; return 0; }
void resume(const char* text) {
#include "hr_resume.inc"
}
unsigned long long run() {
    unsigned long long cases = 0, gpuStops = 0;
    const int modes[]{modeMain, modeStages, modeRooms, modeRandom, modeStory, modeEverything};
    const std::vector<std::vector<unsigned>> lists{{}, {2, 5, 7}, {7, 2}, {4}};
    for (int mode : modes)
    for (const auto& list : lists)
    for (unsigned limit : {0u, 3u})
    for (unsigned storyFirst : {0u, 2u})
    for (unsigned failed = 0; failed <= 9; ++failed)
    for (int point : {int(inZone), int(nextUntested), int(afterRoomResult)})
    for (int bits = 0; bits < 32; ++bits) {
        model = {bool(bits & 1), bool(bits & 2), bool(bits & 4)};
        const bool roomRetry = bits & 8, dir = bits & 16;
        harness = {};
        for (unsigned i = 0; i < list.size(); ++i) harness.cases[i] = list[i];
        harness.caseCount = unsigned(list.size());
        tour = {};
        std::snprintf(tour.dir, sizeof(tour.dir), "%s", dir ? "sdmc:/3ds/DuskLight/tour/001" : "");
        tour.mode = mode;
        tour.limit = limit;
        log = {};
        char text[160];
        std::snprintf(text, sizeof(text), "story_first=%u\nnext=%u\nresume=%d\nfinished=%u\nroom_retry=%d\n", storyFirst, failed,
                      point, failed, int(roomRetry));
        resume(text);
        ++cases;
        const unsigned last = lastZone();
        if (!dir || failed >= last || point != inZone) continue;  // not the crash path
        // The crash path: what happens to the zone that was running.
        const unsigned after = harness.caseCount ? std::min(listedAfter(failed), last) : failed + 1;
        const bool retry = !model.gpuStop && mode == modeEverything && !storyZone(failed) && !roomRetry && model.archiveOk && model.writeOk;
        const std::string seedText = format("mode=%d cases=%zu limit=%u failed=%u gpuStop=%d room_retry=%d archive=%d write=%d",
                                            mode, list.size(), limit, failed, int(model.gpuStop), int(roomRetry),
                                            int(model.archiveOk), int(model.writeOk));
        if (model.gpuStop) {
            ++gpuStops;
            const bool recorded = log.summaries.size() == 1 && log.summaries[0].first == failed && log.summaries[0].second == "gpu-stop";
            const bool moved = after < last ? log.resumedAt == int(after) : (log.resumedAt < 0 && log.ended == "complete after a crash");
            if (!recorded || !moved || tour.roomRetry || log.resumedAt == int(failed))
                fail("I-TEST-10", seedText + format(": resumed at %d (want %u of %u), summaries %zu, retry %d", log.resumedAt, after,
                     last, log.summaries.size(), int(tour.roomRetry)), cases);
        } else if (retry) {
            if (log.resumedAt != int(failed) || !tour.roomRetry || !log.summaries.empty())
                fail("I-TEST-10", seedText + format(": the interrupted room is not retried once (resumed at %d)", log.resumedAt), cases);
        } else {
            const bool recorded = log.summaries.size() == 1 && log.summaries[0].first == failed && log.summaries[0].second == "crash-or-reset";
            const bool moved = after < last ? log.resumedAt == int(after) : log.ended == "complete after a crash";
            if (!recorded || !moved)
                fail("I-TEST-10", seedText + format(": crash not recorded or not moved on (resumed at %d)", log.resumedAt), cases);
        }
    }
    std::printf("I-TEST-10 resume: %llu restarts (exhaustive: 6 modes x 4 case lists x limits x story starts x zones 0-9 x 3 resume "
                "points x 32 switch states), %llu of them a recorded GPU stop on the crash path\n", cases, gpuStops);
    return cases;
}
}

// ======================= I-TEST-11 =========================================
namespace row11 {
struct Play {
    void* msg{}; void* sub[2]{}; void* object{};
    void* getMsgExpHeap() { return msg; }
    void* getSubExpHeap2D(int i) { return sub[i]; }
    void* getMsgObjectClass() { return object; }
    void setMsgExpHeap(void* p) { msg = p; }
    void setSubExpHeap2D(int i, void* p) { sub[i] = p; }
    void setMsgObjectClass(void* p) { object = p; }
};
struct { Play play; } g_dComIfG_gameInfo;
// The file menu's item init: the whole item block, pools included, is cleared.
void dComIfGp_itemDataInit() { g_dComIfG_gameInfo.play = Play{}; }
void travelFromTitle() {
#include "hr_title_pools.inc"
}
unsigned long long run() {
    unsigned long long cases = 0;
    for (std::uint64_t seed = 1; seed <= 2000; ++seed) {
        Random r = seeded(seed);
        auto pointer = [&] { return reinterpret_cast<void*>(std::uintptr_t(r.next() | 8u) & ~std::uintptr_t(7)); };
        auto& play = g_dComIfG_gameInfo.play;
        play = {pointer(), {pointer(), pointer()}, pointer()};
        const Play before = play;
        travelFromTitle();
        ++cases;
        if (play.msg != before.msg || play.sub[0] != before.sub[0] || play.sub[1] != before.sub[1] || play.object != before.object)
            fail("I-TEST-11", "a title pool was cleared by the travel from the title", seed);
    }
    return cases;
}
}

// ======================= I-TEST-13 =========================================
namespace row13 {
namespace route = dusk::native::route;
#include "hr_tour_mode.inc"
#include "hr_phase_struct.inc"
#include "hr_phases.inc"
struct { int mode; int scale; unsigned phase, phaseFrame; bool died, moved; } tour;
struct { bool ticks; unsigned targetTicks, menuTicks, tickScale, targetPictures, actionSlots; } harness;
struct {
    bool held, haveTick;
    struct { bool locked; } tick;
    struct { unsigned targetPictures, lockedPictures; } coverage;
    unsigned pictureHeld, stalled;  // L31b: no event here (I-TEST-20 has them)
} caseRun;
bool menuPhaseOn = true;
struct Status { unsigned ticks; };
using DevGameStatus = Status;
#include "hr_phase_frames.inc"
#include "hr_target_held.inc"
#include "hr_route_phase.inc"
#include "hr_note_coverage.inc"
unsigned padTickOffset = 0;
const bool capturingIdle = false;          // the idle dump of a directed one-zone run only
bool roomMeasuresPending() { return false; }  // still phase only
bool stillProgram(const Status&) { return false; }
struct Tick { unsigned phase, tick; bool operator==(const Tick&) const = default; };
// The pad of one picture: devConsoleVirtualPad's route time for every logic tick.
void pad(unsigned ticks, std::vector<Tick>& out) {
    for (unsigned offset = 0; offset < ticks; ++offset) {
        padTickOffset = offset;
#include "hr_pad_route.inc"
        out.push_back({phase, tick});
    }
    padTickOffset = 0;
}
// stepTour's tourRun case after the picture (the phase clock and its carry).
void advance(const Status& status) {
#include "hr_advance_from.inc"
#include "hr_advance_stalled.inc"
#include "hr_advance_target.inc"
#include "hr_advance_note.inc"
#include "hr_advance_held.inc"
#include "hr_advance_to.inc"
#include "hr_advance_ended.inc"
#include "hr_advance_still.inc"
#include "hr_advance_target_hold.inc"
#include "hr_advance_hold.inc"
    if (ended) {
#include "hr_advance_length.inc"
#include "hr_advance_carry.inc"
#include "hr_advance_next.inc"
        if (tour.phase == phaseCount) return;
#include "hr_advance_floor.inc"
    }
}
struct State { unsigned phase, frame; bool held; bool operator==(const State&) const = default; };
State state() { return {tour.phase, tour.phaseFrame, caseRun.held}; }
void set(const State& s) { tour.phase = s.phase; tour.phaseFrame = s.frame; caseRun.held = s.held; caseRun.coverage = {}; caseRun.pictureHeld = 0; }
// Every reachable state before the still phase, every picture size: one
// picture of k ticks equals k pictures of one tick (same tick labels, same
// state after). By induction every grouping of a case's ticks then gives the
// same phase and tick to every logic tick of the idle..items phases.
unsigned long long check(bool ticks, unsigned long long& mismatches, unsigned long long& configs) {
    unsigned long long checks = 0;
    harness.ticks = ticks;
    for (int mode : {int(modeEverything), int(modeRooms)})
    for (int scale : {10, 40, 100, 250, 400})
    for (unsigned tickScale : {25u, 150u, 400u})
    for (unsigned targetTicks : {12u, 300u, 600u})
    for (unsigned actionSlots : {0u, 6u}) {
        tour.mode = mode;
        tour.scale = scale;
        harness.tickScale = tickScale;
        harness.targetTicks = targetTicks;
        harness.menuTicks = 0;
        harness.actionSlots = actionSlots;
        harness.targetPictures = 0;  // the picture hold is the property below
        ++configs;
        for (unsigned p = 0; p < stillPhase; ++p) {
            for (unsigned f = 0; f < phaseFrames(p); ++f) {
                for (unsigned k = 1; k <= 4; ++k) {
                    const State start{p, f, false};
                    std::vector<Tick> grouped, single;
                    set(start);
                    pad(k, grouped);
                    advance({k});
                    const State afterGrouped = state();
                    set(start);
                    for (unsigned i = 0; i < k; ++i) { pad(1, single); advance({1}); }
                    const State afterSingle = state();
                    ++checks;
                    if (grouped != single || !(afterGrouped == afterSingle)) {
                        ++mismatches;
                        if (ticks)
                            fail("I-TEST-13", format("mode %d scale %d tick_scale %u target %u: phase %u tick %u, a picture of %u ticks "
                                 "labels its first tick %u/%u and ends in %u/%u; one tick a picture gives %u/%u and %u/%u", mode, scale,
                                 tickScale, targetTicks, p, f, k, grouped[0].phase, grouped[0].tick, afterGrouped.phase, afterGrouped.frame,
                                 single[0].phase, single[0].tick, afterSingle.phase, afterSingle.frame), checks);
                    }
                }
            }
        }
    }
    return checks;
}
// The target phase held for its pictures (L31): whole room cases with random
// picture sizes. Returns the ticks checked.
unsigned long long holds(unsigned long long& cases, unsigned long long& heldCases, unsigned long long& capped) {
    unsigned long long ticksChecked = 0;
    harness.ticks = true;
    tour.died = tour.moved = false;
    caseRun.haveTick = false;
    for (std::uint64_t seed = 1; seed <= 3000; ++seed) {
        auto r = seeded(seed);
        static constexpr int scales[]{10, 40, 100, 250, 400};
        static constexpr unsigned pictures[]{1, 2, 50, 150, 400, 1000};
        tour.mode = r.below(2) ? int(modeEverything) : int(modeRooms);
        tour.scale = scales[r.below(5)];
        harness.tickScale = 25 + r.below(376);
        harness.targetTicks = 12 + r.below(600);
        harness.menuTicks = 0;
        harness.actionSlots = r.below(3) * 6;
        harness.targetPictures = pictures[r.below(6)];
        // Ticks per picture: steady 1, 1-2, 1-4, or a slow room of 3-6.
        const unsigned kind = r.below(4), low = kind == 3 ? 3 : 1, high = kind == 0 ? 1 : kind == 1 ? 2 : kind == 2 ? 4 : 6;
        set({0, 0, false});
        std::vector<Tick> labels;
        unsigned targetPictures = 0, targetTicks = 0, lengthOfTarget = phaseFrames(targetPhase);
        bool problem = false;
        for (unsigned picture = 0; tour.phase < stillPhase && picture < 100000; ++picture) {
            const unsigned k = low + r.below(high - low + 1);
            const unsigned countedBefore = caseRun.coverage.targetPictures;
            // A tick past the length belongs to the target phase only while it is held for
            // pictures: held by the last picture (then it had fewer than asked), or this
            // picture will still leave it short.
            const bool justified = caseRun.held ? countedBefore < harness.targetPictures : countedBefore + 1 < harness.targetPictures;
            const std::size_t first = labels.size();
            const bool targetPicture = tour.phase == targetPhase;
            pad(k, labels);
            advance({k});
            if (targetPicture) ++targetPictures;
            for (std::size_t i = first; i < labels.size(); ++i) {
                ++ticksChecked;
                const Tick want = i == 0 ? Tick{0, 0} : labels[i - 1].phase == labels[i].phase ? Tick{labels[i].phase, labels[i - 1].tick + 1}
                                                                                                : Tick{labels[i - 1].phase + 1, 0};
                if (!(labels[i] == want) && !problem) {
                    problem = true;
                    fail("I-TEST-13", format("hold: target_pictures %u target %u ticks, %u-%u ticks a picture: tick %zu labelled %u/%u after %u/%u",
                                             harness.targetPictures, lengthOfTarget, low, high, i, labels[i].phase, labels[i].tick,
                                             i ? labels[i - 1].phase : 0u, i ? labels[i - 1].tick : 0u), seed);
                }
                if (labels[i].phase == targetPhase) {
                    ++targetTicks;
                    // Past its length only while pictures were missing, and within the bound: the hold
            // ends in the first picture that starts 900 ticks past the length, whose own ticks
            // are still the phase's (at most two pictures of `high` ticks past it).
                    if (labels[i].tick >= lengthOfTarget && (!justified || labels[i].tick >= lengthOfTarget + 900 + 2 * high - 1)
                        && !problem) {
                        problem = true;
                        fail("I-TEST-13", format("hold: target tick %u of %u with %u pictures before its picture (asked %u)", labels[i].tick,
                                                 lengthOfTarget, countedBefore, harness.targetPictures), seed);
                    }
                }
            }
        }
        ++cases;
        if (tour.phase < stillPhase && !problem) { problem = true; fail("I-TEST-13", "hold: the case never reached the still phase", seed); }
        // The phase had its pictures, or it ran to its bound.
        const bool bound = targetTicks >= lengthOfTarget + 900;
        if (targetPictures < harness.targetPictures && !bound && !problem)
            fail("I-TEST-13", format("hold: %u target pictures of %u asked in %u ticks (length %u)", targetPictures, harness.targetPictures,
                                     targetTicks, lengthOfTarget), seed);
        if (targetPictures != caseRun.coverage.targetPictures && !problem)
            fail("I-TEST-13", format("hold: %u pictures in the phase, coverage counted %u", targetPictures, caseRun.coverage.targetPictures), seed);
        heldCases += targetTicks > lengthOfTarget;
        capped += bound;
    }
    harness.targetPictures = 0;
    return ticksChecked;
}
unsigned long long holdTicks = 0, holdCases = 0, holdHeld = 0, holdCapped = 0;
unsigned long long run(unsigned long long& pictureMismatches, unsigned long long& configs) {
    unsigned long long mismatches = 0, ignored = 0;
    holdTicks = holds(holdCases, holdHeld, holdCapped);
    const auto checks = check(true, mismatches, configs);
    // Negative control: route=pictures (Alpha 31) keys the inputs to pictures.
    check(false, pictureMismatches, ignored);
    if (!pictureMismatches) fail("I-TEST-13", "negative control: route=pictures gave the same tick labels", 0);
    return checks;
}
}

// ======================= I-TEST-13-START (P64) ===================================
// The room case's start counted in logic ticks: arrival tested after every
// tick of the load, the settle in ticks, the route begun with the tick after
// the settle's end, inside a picture too (dev_console.cpp, verbatim: the
// boundary functions, devConsolePadTick's boundary, devConsoleTourTick's
// pending tick, stepTour and its load and settle cases). A world is the game
// state per logic tick (scene, player, stage change, room, curtain, arrival
// event, a player gap); the load's end is random in ticks, and the curtain's
// release may only fall at the end of a one-tick picture after warming began
// (scene_transition.cpp), so a grouping can move it, as wall time does.
// Properties, for random pictures of 1-4 ticks: the first route tick is the
// one a per-tick oracle gives; the load's, settle's and route's tick labels
// count up from 0 without a gap; the logged arrival and route ticks are the
// oracle's; route tick 0 is 20 + settle ticks after arrival without an event,
// and the same count after arrival for every grouping of a world whose events
// follow the release. With one tick a picture (real-speed-off.txt) the start
// is the one of the code before P64, and route=pictures equals that code for
// every grouping. Negative control: the code before P64 (per-picture arrival
// and settle end) misses the oracle under groupings.
namespace row13s {
#include "hr_tour_state.inc"
struct ZoneStage { const char* stage; };
struct ZoneRoom { std::uint8_t room; };
const ZoneStage zoneStages[]{{"D_MN01"}};
const ZoneRoom zoneRooms[]{{3}};
struct Entry { unsigned stage, room; } entry{0, 0};
const Entry& current() { return entry; }
struct {
    int state, scale;
    unsigned index, phase, phaseFrame, waitFrames, stableFrames, diedPhase, menuPictures, blockedDoorInputs, routeStart;
    unsigned arrivalEventPictures, eventPictures;
    bool moved, died, invalidPosition;
    std::uint64_t zoneTick, loadTicks;
    std::size_t logMark;
    std::uint32_t loadLogicTick, arrivalLogicTick, routeLogicTick;
} tour;
struct { bool ticks; unsigned tickScale; } harness;
struct TourTick {
    const char* stage; int room; bool valid, playScene, playerReady, nextStage, transitionHeld, eventRunning, dialogue;
    std::uint32_t logicTick;
};
struct { TourTick tick; bool haveTick; } caseRun;
struct Status {
    const char* stage; int room; bool playScene, playerReady, stageChanging, transitionHeld, eventRunning, dialogueActive;
    unsigned ticks;
};
using DevGameStatus = Status;
#include "hr_settle_clock.inc"
constexpr unsigned arrivalDialogueMost = 900, arrivalEventMost = 450;  // dev_console.cpp's bounds
struct { void (*refillLife)(); } hooks;
constexpr bool harnessBuilt = true;
unsigned begins = 0, files = 0, restarts = 0;
bool storyZone(unsigned) { return false; }
std::uint64_t svcGetSystemTick() { return 0; }
std::uint64_t seconds(std::uint64_t) { return 0; }
std::size_t nativeLogPosition() { return 0; }
void beginCaseRun() { ++begins; }
void beginCaseFiles(const Status&) { ++files; }
void captureScheduledTourPicture(const Status&) {}
void noteSceneChange(const Status&) {}
void restartAfterStuckZone(const char*) { ++restarts; }
#include "hr_case_view.inc"
#include "hr_case_active.inc"
#include "hr_load_arrived.inc"
#include "hr_settle_length.inc"
#include "hr_settle_done.inc"
#include "hr_enter_settle.inc"
#include "hr_start_route.inc"
#include "hr_case_clock.inc"
bool stepTourPicture(const Status& status);
#include "hr_step_tour.inc"
// The picture's step: the load and settle cases verbatim; the run's clock in
// its first phase (route ticks past 12 are not checked: phaseFrames >= 12).
bool stepTourPicture(const Status& status) {
    if (tour.state == tourIdle) return false;
    switch (tour.state) {
#include "hr_load_settle.inc"
    case tourRun: tour.phaseFrame += status.ticks; return false;
    default: return false;
    }
}
unsigned padTickOffset = 0;
void devConsolePadTick(unsigned offset) {
    padTickOffset = offset;
#include "hr_pad_boundary.inc"
}
void devConsoleTourTick(const TourTick& t) {
    caseRun.tick = t;
    caseRun.haveTick = true;
#include "hr_tick_pending.inc"
}
// The clock statements of the code before P64 (dev_console.cpp at L32, stepTour's
// tourLoad and tourSettle cases): arrival once a picture, held 20 pictures, the
// settle's end tested at the picture's end, the route from the next picture.
void oldStep(const Status& status) {
    const auto& e = current(); const auto& z = zoneStages[e.stage]; const auto& r = zoneRooms[e.room];
    if (tour.state == tourLoad) {
        ++tour.waitFrames;
        const bool there=!std::strncmp(status.stage,z.stage,8);
        const bool arrived=status.playScene&&status.playerReady&&!status.stageChanging&&!status.transitionHeld&&
            (there?status.room==int(r.room)||tour.waitFrames>300:tour.waitFrames>450);
        tour.stableFrames=arrived&&tour.waitFrames>=20?tour.stableFrames+1:0;
        if(tour.stableFrames>=20){tour.state=tourSettle;tour.waitFrames=0;settleClock={};}
    } else if (tour.state == tourSettle) {
        const unsigned settle=std::max(15u,45u*unsigned(tour.scale)/100u)*(harness.ticks?harness.tickScale:100u)/100u;
        ++settleClock.pictures;tour.waitFrames+=harness.ticks?status.ticks:1u;
        if(tour.waitFrames<settle){settleClock.reachedAt=settleClock.pictures;return;}
        if(status.eventRunning&&tour.waitFrames<settle+(status.dialogueActive?arrivalDialogueMost:arrivalEventMost))return;
        tour.phase=tour.phaseFrame=0;tour.state=tourRun;
    } else if (tour.state == tourRun) {
        tour.phaseFrame += status.ticks;
    }
}

// The game per logic tick g (1 = the first tick after the warp was accepted).
struct World {
    unsigned stageUntil, player, curtainFrom, warmAfter, releaseWanted, roomFrom;
    bool curtain, moved;
    unsigned gapAfter, gapLength, eventAfter, eventLength;  // after the release (0: none)
    bool dialogue;
    unsigned release;  // the tick after whose picture the curtain lifts (this grouping's)
    bool playerAt(unsigned g) const {
        return g >= player && !(gapLength && g >= release + gapAfter && g < release + gapAfter + gapLength);
    }
    // held as a tick sample sees it (inside the tick) or as the picture's end does (after the release)
    bool heldAt(unsigned g, bool pictureEnd) const {
        if (g < curtainFrom) return false;
        if (!curtain) return g < release;  // a cut: the load hold ends inside a tick
        return pictureEnd ? g < release : g <= release;
    }
    bool eventAt(unsigned g) const { return eventLength && g >= release + eventAfter && g < release + eventAfter + eventLength; }
    int roomAt(unsigned g) const { return moved || g < roomFrom ? 2 : 3; }
};
TourTick sample(const World& w, unsigned g) {
    TourTick t{};
    t.stage = "D_MN01"; t.room = w.roomAt(g); t.nextStage = g < w.stageUntil; t.logicTick = g;
    t.playerReady = w.playerAt(g); t.playScene = t.playerReady; t.transitionHeld = w.heldAt(g, false);
    t.valid = t.playScene;
    if (t.valid) { t.eventRunning = w.eventAt(g); t.dialogue = t.eventRunning && w.dialogue; }
    return t;
}
Status statusAfter(const World& w, unsigned g, unsigned ticks) {
    Status s{};
    s.stage = "D_MN01"; s.room = w.roomAt(g); s.stageChanging = g < w.stageUntil;
    s.playerReady = w.playerAt(g); s.playScene = s.playerReady; s.transitionHeld = w.heldAt(g, true);
    s.eventRunning = s.playScene && w.eventAt(g); s.dialogueActive = s.eventRunning && w.dialogue;
    s.ticks = ticks;
    return s;
}

World make(Random& r) {
    World w{};
    w.stageUntil = 3 + r.below(40);
    w.player = w.stageUntil + 25 + r.below(120);
    w.curtain = r.below(5) != 0;
    w.curtainFrom = 1 + r.below(w.stageUntil);
    w.warmAfter = w.player + r.below(60);
    w.releaseWanted = w.warmAfter + 1 + r.below(90);  // the load's end, in ticks
    w.roomFrom = r.below(4) ? w.player : w.player + r.below(400);
    w.moved = r.below(12) == 0;  // the room never matches: arrival after 300 ticks of load
    w.gapLength = r.below(4) == 0 ? 1 + r.below(6) : 0;
    w.gapAfter = r.below(40);
    w.eventLength = r.below(3) == 0 ? 1 + r.below(150) : 0;
    w.eventAfter = r.below(80);
    w.dialogue = r.below(2) != 0;
    w.release = w.releaseWanted;
    return w;
}
unsigned long long midStarts = 0, midSettles = 0;  // states begun inside a picture
struct Oracle { unsigned arrival, settleFirst, start; };
// The start from the game state per tick alone. A boundary reads the picture's
// end only where the curtain lifts, which is always a picture's end.
Oracle oracle(const World& w) {
    Oracle o{};
    unsigned stable = 0, g = 1;
    for (; g < 6000; ++g) {
        const bool arrived = w.playerAt(g) && g >= w.stageUntil && !w.heldAt(g, true) && (w.roomAt(g) == 3 || g > 300);
        stable = arrived && g >= 20 ? stable + 1 : 0;
        if (stable == 1) o.arrival = g;
        if (stable >= 20) break;
    }
    o.settleFirst = g + 1;
    const unsigned settle = settleLength();
    for (unsigned c = 1; g < 12000; ++c) {
        ++g;
        const bool event = w.playerAt(g) && w.eventAt(g);
        if (c >= settle && !(event && c < settle + (w.dialogue ? arrivalDialogueMost : arrivalEventMost))) { o.start = g + 1; break; }
    }
    return o;
}
struct Run {
    unsigned start, settleFirst, pictures, multi;
    bool labels;
    std::uint32_t arrivalLogged, routeLogged;
    unsigned files, begins, routeStartLeft;
};
// One room case from the accepted warp to 16 route ticks. grouping null: one
// tick a picture. Pictures from warming's start to the release have one tick.
Run simulate(World& w, Random* grouping, bool old) {
    const int scale = tour.scale;
    tour = {};
    tour.scale = scale;
    tour.state = tourLoad;
    caseRun = {};
    settleClock = {};
    caseTickPending = false;
    begins = files = 0;
    w.release = w.releaseWanted;
    Run out{};
    out.labels = true;
    unsigned g = 0, settleLabel = 0, routeLabel = 0;
    bool inSettle = false, inRun = false;
    while (g < 12000 && routeLabel < 16) {
        const unsigned first = g + 1;
        const unsigned k = w.curtain && first > w.warmAfter && first <= w.release ? 1 : grouping ? 1 + grouping->below(4) : 1;
        if (w.curtain && first <= w.warmAfter && first + k - 1 >= w.warmAfter) w.release = std::max(w.releaseWanted, first + k);
        ++out.pictures;
        out.multi += k > 1;
        for (unsigned o = 0; o < k; ++o) {
            const int was = tour.state;
            if (!old) devConsolePadTick(o);
            if (tour.state != was) (tour.state == tourRun ? midStarts : midSettles) += 1;
            // The pad's labels of this tick (devConsoleVirtualPad): the settle's for its message windows, the route's.
            const unsigned tick = g + 1;
            if (tour.state == tourSettle) {
                if (!inSettle) { inSettle = true; out.settleFirst = tick; }
                if (tour.waitFrames + o != settleLabel++) out.labels = false;
            } else if (tour.state == tourRun) {
                if (!inRun) { inRun = true; out.start = tick; }
                if (tour.phaseFrame + o != routeLabel++) out.labels = false;
            }
            g = tick;
            if (!old) devConsoleTourTick(sample(w, g));
        }
        if (!old) devConsolePadTick(0);
        const Status s = statusAfter(w, g, k);
        if (old) oldStep(s);
        else stepTour(s);
    }
    out.arrivalLogged = tour.arrivalLogicTick;
    out.routeLogged = tour.routeLogicTick;
    out.files = files;
    out.begins = begins;
    out.routeStartLeft = tour.routeStart;
    return out;
}
unsigned long long runs = 0, oldMisses = 0, oldRuns = 0, picturesRuns = 0, constantRuns = 0, anchoredRuns = 0, multiPictures = 0;
bool check(const Run& got, const Oracle& want, const char* what, std::uint64_t seed) {
    std::string problem;
    if (got.start != want.start) problem = format("route tick 0 at tick %u, the oracle's %u", got.start, want.start);
    else if (got.settleFirst != want.settleFirst) problem = format("settle from tick %u, the oracle's %u", got.settleFirst, want.settleFirst);
    else if (!got.labels) problem = "the pad's settle or route labels skip or repeat a tick";
    else if (got.arrivalLogged != want.arrival || got.routeLogged != want.start)
        problem = format("logged arrival %u and route %u, the oracle's %u and %u", unsigned(got.arrivalLogged), unsigned(got.routeLogged),
                         want.arrival, want.start);
    else if (got.files != 1 || got.begins != 1 || got.routeStartLeft) problem = format("files %u, begins %u, route start left %u", got.files,
                                                                                        got.begins, got.routeStartLeft);
    if (problem.empty()) return true;
    fail("I-TEST-13-START", std::string(what) + ": " + problem, seed);
    return false;
}
void runAll() {
    for (std::uint64_t seed = 1; seed <= 2000; ++seed) {
        auto r = seeded(seed);
        static constexpr int scales[]{10, 40, 100, 250};
        static constexpr unsigned tickScales[]{25, 100, 150, 400};
        tour.scale = scales[r.below(4)];
        harness.tickScale = tickScales[r.below(4)];
        const World world = make(r);
        harness.ticks = true;
        // One tick a picture (real-speed-off.txt): the oracle's start, and the start of the code before P64.
        World one = world;
        const Run single = simulate(one, nullptr, false);
        const Oracle o = oracle(one);
        ++runs;
        if (!check(single, o, "one tick a picture", seed)) continue;
        World before = world;
        if (simulate(before, nullptr, true).start != o.start)
            fail("I-TEST-13-START", format("one tick a picture: route tick 0 at %u, the code before P64 at another tick", o.start), seed);
        const bool anchored = !world.moved && world.roomFrom == world.player;  // everything after arrival follows the release
        const bool plain = anchored && !world.eventLength && !world.gapLength;
        const unsigned fromArrival = o.start - o.arrival;
        if (plain && fromArrival != 20 + settleLength())
            fail("I-TEST-13-START", format("route tick 0 %u ticks after arrival, not 20 + %u", fromArrival, settleLength()), seed);
        for (unsigned i = 0; i < 10; ++i) {
            const std::uint64_t groupingSeed = seed * 64 + i + 1;
            auto grouping = seeded(groupingSeed);
            World w = world;
            const Run got = simulate(w, &grouping, false);
            const Oracle want = oracle(w);
            ++runs;
            multiPictures += got.multi;
            if (!check(got, want, format("pictures of 1-4 ticks (grouping %llu)", static_cast<unsigned long long>(groupingSeed)).c_str(), seed))
                continue;
            if (anchored) {
                ++anchoredRuns;
                if (got.start - want.arrival != fromArrival)
                    fail("I-TEST-13-START", format("grouping %llu: route tick 0 %u ticks after arrival, %u with one tick a picture",
                                                   static_cast<unsigned long long>(groupingSeed), got.start - want.arrival, fromArrival), seed);
            }
            constantRuns += plain;
            // Negative control: the code before P64 with the same pictures.
            auto again = seeded(groupingSeed);
            World b = world;
            const Run old = simulate(b, &again, true);
            ++oldRuns;
            if (old.start != oracle(b).start) ++oldMisses;
        }
        // route=pictures counts pictures as before P64, for any grouping.
        harness.ticks = false;
        for (unsigned i = 0; i < 2; ++i) {
            const std::uint64_t groupingSeed = seed * 64 + 32 + i;
            auto grouping = seeded(groupingSeed), again = seeded(groupingSeed);
            World a = world, b = world;
            const Run got = simulate(a, &grouping, false);
            const Run old = simulate(b, &again, true);
            ++picturesRuns;
            if (got.start != old.start)
                fail("I-TEST-13-START", format("route=pictures, grouping %llu: route tick 0 at %u, the code before P64 at %u",
                                               static_cast<unsigned long long>(groupingSeed), got.start, old.start), seed);
        }
        harness.ticks = true;
    }
    if (!oldMisses) fail("I-TEST-13-START", "negative control: the code before P64 always met the oracle under groupings", 0);
}
}

// ======================= I-TEST-20 (L31b) =====================================
// A game event inside a route phase does not eat the phase (dev_console.cpp,
// verbatim: the route clock and its advance, the event hold's functions, the
// pad's and the tick sample's hold statements and the action count). A world
// is a route of logic ticks with events (seeded starts and lengths, some that
// never end) and a simulated Link (simulated_link.hpp: he stands during an
// event); the pad plays the shipped action slots with the plan from Link's
// place (tour_route.hpp actionPlan). Pictures of 1-6 ticks. Properties:
//   - every camera, walk, action, target and items phase gets at least its
//     length of ticks in which Link is free (no event in the sample before or
//     after the tick), unless its hold reached the cap (the phase's held and
//     replayed ticks at the cap, or the same event refused earlier): then
//     event_hold_capped names the phase where the cap was reached;
//   - a phase holds at most the cap (the action phase: the cap + one slot);
//     the report's per-phase counts equal the held ticks; the route reaches
//     the still phase within its lengths + 900 (target pictures) + 5 x (cap +
//     one slot);
//   - with the action phase not capped and at least 6 slots (L31's length),
//     at least 3 actions are counted;
//   - without target_pictures, the labels (phase, tick, held) of every tick
//     and the actions are the same for every grouping as for one tick a
//     picture (I-TEST-13 with events).
// Negative control: event_hold=0 (the rule before L31b, event ticks counted)
// on the same worlds, which must give a phase short of free ticks and fewer
// than 3 actions, and the console's case 211 (Lakebed Temple: an event from
// walk tick 25 for 463 ticks): 0 actions before, at least 3 now.
namespace row20 {
namespace route = dusk::native::route;
namespace simlink = dusk::native::simlink;
#include "hr_tour_mode.inc"
#include "hr_tour_state.inc"
#include "hr_phase_struct.inc"
#include "hr_phases.inc"
struct { int mode; int scale; int state; unsigned phase, phaseFrame; bool died, moved; } tour;
struct { bool ticks; unsigned targetTicks, menuTicks, tickScale, targetPictures, actionSlots, eventHold; } harness;
struct TourTick { bool valid, eventRunning, acting, locked; };
struct {
    bool held, haveTick;
    TourTick tick;
    struct { unsigned targetPictures, lockedPictures, actions; } coverage;
    unsigned pictureHeld, stalled, holdTicks[phaseCount], replayTicks;
    std::uint32_t holdCapped;
    bool lastHeld, holdSpent, wasActing;
} caseRun;
bool menuPhaseOn = true;
constexpr bool harnessBuilt = true;
struct Status { unsigned ticks; };
using DevGameStatus = Status;
#include "hr_phase_frames.inc"
#include "hr_target_held.inc"
#include "hr_route_phase.inc"
#include "hr_note_coverage.inc"
#include "hr_event_hold.inc"
unsigned padTickOffset = 0;
const bool capturingIdle = false;
bool roomMeasuresPending() { return false; }
bool stillProgram(const Status&) { return false; }
void advance(const Status& status) {
#include "hr_advance_from.inc"
#include "hr_advance_stalled.inc"
#include "hr_advance_target.inc"
#include "hr_advance_note.inc"
#include "hr_advance_held.inc"
#include "hr_advance_to.inc"
#include "hr_advance_ended.inc"
#include "hr_advance_still.inc"
#include "hr_advance_target_hold.inc"
#include "hr_advance_hold.inc"
    if (ended) {
#include "hr_advance_length.inc"
#include "hr_advance_carry.inc"
#include "hr_advance_next.inc"
        if (tour.phase == phaseCount) return;
#include "hr_advance_floor.inc"
    }
}
struct Label { unsigned phase, tick; bool held; bool operator==(const Label&) const = default; };
// devConsoleVirtualPad's room route: route time, then the event hold.
void padTick(Label& out) {
#include "hr_pad_route.inc"
    out = {phase, tick, true};
#include "hr_pad_hold.inc"
    out = {phase, tick, false};
}
// devConsoleTourTick: route time and hold before the sample is kept, then the action count.
Label tourTick(const TourTick& t) {
    auto& run = caseRun;
    auto& c = run.coverage;
#include "hr_pad_route.inc"
#include "hr_tick_hold.inc"
    run.tick = t;
    run.haveTick = true;
#include "hr_tick_actions.inc"
    return {phase, tick, held};
}

struct Event { std::uint64_t start, length; };
struct World {
    int mode, scale;
    unsigned tickScale, targetTicks, targetPictures, actionSlots, eventHold;
    std::vector<Event> events;
    bool sword; unsigned blocked; int runUp;
    std::uint64_t seed;
    unsigned low, high;  // ticks a picture
    bool on(std::uint64_t j) const {
        for (const auto& e : events) if (j >= e.start && j - e.start < e.length) return true;
        return false;
    }
};
struct Run {
    std::vector<Label> labels;
    std::vector<std::uint8_t> eventAt;  // E(j): the sample after tick j shows the event
    unsigned actions{}, holdTicks[phaseCount]{}, replay{};
    std::uint32_t capped{};
    bool reachedStill{};
    std::uint64_t ticks{};
};
// One room case's route from idle to the still phase. `grouping` 0: one tick a picture.
Run simulate(const World& w, std::uint64_t grouping) {
    tour = {};
    tour.mode = w.mode; tour.scale = w.scale; tour.state = tourRun;
    harness = {true, w.targetTicks, 0, w.tickScale, w.targetPictures, w.actionSlots, w.eventHold};
    caseRun = {};
    caseRun.haveTick = true;
    caseRun.tick = {true, false, false, false};  // the settle's last sample: no event
    simlink::Link link{w.sword, w.blocked, w.runUp, simlink::seeded(w.seed ^ 0xabcdef)};
    link.motion = simlink::seeded(w.seed * 977);
    Random pictures = seeded(grouping);
    // The action phase's plan (dev_console.cpp harnessMovement): its first place and the slot's plan.
    bool anchorSet = false;
    double anchorX = 0, anchorZ = 0;
    unsigned planSlot = ~0u;
    route::ActionPlan plan{};
    Run r;
    const std::uint64_t most = 200000;
    while (tour.phase < stillPhase && r.ticks < most) {
        const unsigned k = grouping ? w.low + pictures.below(w.high - w.low + 1) : 1;
        for (unsigned o = 0; o < k; ++o) {
            padTickOffset = o;
            Label pad{};
            padTick(pad);
            simlink::Pad input{};
            if (!pad.held && pad.phase == actionPhase) {
                if (!anchorSet) { anchorSet = true; anchorX = link.x; anchorZ = link.z; }
                const unsigned slot = pad.tick / route::actionSlotTicks, n = phaseFrames(actionPhase);
                if (pad.tick % route::actionSlotTicks == 0 || planSlot != slot) {
                    planSlot = slot;
                    plan = route::actionPlan(slot, float(anchorX - link.x), float(anchorZ - link.z), 0);
                }
                input = simlink::padOf(route::actionInput(pad.tick, n, plan));
            }
            const std::uint64_t j = r.ticks++;
            const bool event = w.on(j);
            if (event) link.eventTick(input); else link.tick(input);
            const Label label = tourTick({true, event, link.acting > 0, false});
            // The same route time; the pad gives no input only on ticks whose clock waits (the clock
            // also waits on an event's first tick, which the pad could not know).
            if (label.phase != pad.phase || label.tick != pad.tick || (pad.held && !label.held))
                fail("I-TEST-20", format("tick %llu: the pad labelled %u/%u%s, the tick sample %u/%u%s",
                static_cast<unsigned long long>(j), pad.phase, pad.tick, pad.held ? " held" : "", label.phase, label.tick,
                label.held ? " held" : ""), w.seed);
            r.labels.push_back(label);
            r.eventAt.push_back(event);
        }
        padTickOffset = 0;
        advance({k});
    }
    r.reachedStill = tour.phase >= stillPhase;
    r.actions = caseRun.coverage.actions;
    for (unsigned p = 0; p < phaseCount; ++p) r.holdTicks[p] = caseRun.holdTicks[p];
    r.replay = caseRun.replayTicks;
    r.capped = caseRun.holdCapped;
    return r;
}
constexpr unsigned firstHeld = 1, lastHeld = 5;  // camera..items (dev_console.cpp eventHoldPhases)
struct Verdict { bool shortPhase{}, fewActions{}, other{}; std::string why; };
// The properties of one run (see above). `cap` 0: the rule before L31b (no property but the counts).
Verdict judge(const World& w, const Run& r) {
    Verdict v;
    const unsigned cap = w.eventHold;
    auto note = [&](bool& flag, const std::string& why) { if (!flag) { flag = true; if (v.why.empty()) v.why = why; } };
    if (!r.reachedStill) { note(v.other, "the route never reached the still phase"); return v; }
    unsigned free[phaseCount]{}, held[phaseCount]{};
    bool excused[phaseCount]{};
    // Continuous runs of the event (by the samples) and the ones a cap refused.
    std::vector<int> refusedRun(r.labels.size() + 1, 0);
    int runId = 0, refused = -1;
    for (std::size_t j = 0; j < r.labels.size(); ++j) {
        const bool before = j ? r.eventAt[j - 1] != 0 : false, after = r.eventAt[j] != 0;
        if (after && !before) ++runId;
        const int current = before || after ? runId : -1;
        const auto& l = r.labels[j];
        if (l.held) { ++held[l.phase]; continue; }
        if (!before && !after) { ++free[l.phase]; continue; }
        if (l.phase < firstHeld || l.phase > lastHeld || !cap) continue;
        // An event tick that did not wait: the phase's budget is spent, or a cap refused this event before.
        const unsigned budget = held[l.phase] + (l.phase == actionPhase ? r.replay : 0u);
        if (budget >= cap) { excused[l.phase] = true; refused = current; continue; }
        if (refused == current && current >= 0) { excused[l.phase] = true; continue; }
        note(v.other, format("tick %zu of %s: the event ran and the phase's clock went on (%u of %u held)", j, phases[l.phase].name,
                             held[l.phase], cap));
    }
    (void)refusedRun;
    unsigned long long longest = 0;
    for (unsigned p = 0; p < stillPhase; ++p) longest += phaseFrames(p);
    longest += 900 + 6 + 5ull * (cap + route::actionSlotTicks);
    if (r.ticks > longest) note(v.other, format("the route took %llu ticks (bound %llu)", static_cast<unsigned long long>(r.ticks), longest));
    for (unsigned p = firstHeld; p <= lastHeld; ++p) {
        if (held[p] != r.holdTicks[p]) note(v.other, format("%s: %u held ticks, the report says %u", phases[p].name, held[p], r.holdTicks[p]));
        if (cap && held[p] > cap) note(v.other, format("%s: %u held ticks past the cap %u", phases[p].name, held[p], cap));
        if (!excused[p] && free[p] < phaseFrames(p))
            note(v.shortPhase, format("%s: %u ticks with Link free of %u", phases[p].name, free[p], phaseFrames(p)));
        if (excused[p] && !(r.capped & ((2u << p) - 1u))) note(v.other, format("%s capped but event_hold_capped names no phase up to it", phases[p].name));
    }
    if (cap && r.replay > cap + route::actionSlotTicks) note(v.other, format("%u replayed action ticks", r.replay));
    if (!excused[actionPhase] && phaseFrames(actionPhase) >= 6 * route::actionSlotTicks && r.actions < 3)
        note(v.fewActions, format("%u actions in %u action ticks", r.actions, phaseFrames(actionPhase)));
    return v;
}
World randomWorld(std::uint64_t seed) {
    auto r = seeded(seed);
    static constexpr int scales[]{10, 40, 100, 250, 400};
    static constexpr unsigned pictures[]{0, 0, 1, 150, 400};
    World w{};
    w.seed = seed;
    w.mode = r.below(2) ? int(modeEverything) : int(modeRooms);
    w.scale = scales[r.below(5)];
    w.tickScale = 25 + r.below(376);
    w.targetTicks = 12 + r.below(600);
    w.actionSlots = 6 + r.below(13);
    w.targetPictures = pictures[r.below(5)];
    w.eventHold = r.below(4) ? 600 : 50 + r.below(1200);
    // The route's length without events, to place them.
    tour.mode = w.mode; tour.scale = w.scale;
    harness = {true, w.targetTicks, 0, w.tickScale, w.targetPictures, w.actionSlots, w.eventHold};
    unsigned span = 0;
    for (unsigned p = 0; p < stillPhase; ++p) span += phaseFrames(p);
    for (unsigned n = r.below(5); n; --n) {
        const unsigned kind = r.below(10);
        const std::uint64_t length = kind < 4 ? 1 + r.below(40) : kind < 9 ? 40 + r.below(700) : (1ull << 40);
        w.events.push_back({r.below(span + 200), length});
    }
    w.blocked = 0;
    for (unsigned walls = r.below(3); walls; --walls) w.blocked |= 1u << r.below(4);
    w.sword = r.below(2) != 0;
    w.runUp = 2 + int(r.below(8));
    const unsigned kind = r.below(4);
    w.low = kind == 3 ? 3 : 1;
    w.high = kind == 0 ? 1 : kind == 1 ? 2 : kind == 2 ? 4 : 6;
    return w;
}
// Short events again and again through the action phase (the slots' run-ups cut over and over), without the
// sword: a slot cut by an event must be played again (the rewind) for 3 actions.
World choppy(std::uint64_t seed) {
    auto r = seeded(seed ^ 0xc40b);
    World w{};
    w.seed = seed;
    w.mode = int(modeEverything); w.scale = 250; w.tickScale = 150; w.targetTicks = 300; w.actionSlots = 6; w.targetPictures = 0;
    w.eventHold = 600;
    tour.mode = w.mode; tour.scale = w.scale;
    harness = {true, w.targetTicks, 0, w.tickScale, w.targetPictures, w.actionSlots, w.eventHold};
    const unsigned actionStart = phaseFrames(0) + phaseFrames(1) + phaseFrames(2);
    const unsigned period = 45 + r.below(36), length = 1 + r.below(4);
    for (unsigned at = actionStart + r.below(period); at < actionStart + 900; at += period) w.events.push_back({at, length});
    w.blocked = 0;
    for (unsigned walls = 1 + r.below(2); walls; --walls) w.blocked |= 1u << r.below(4);
    w.sword = false;
    w.runUp = 2 + int(r.below(8));
    w.low = 1 + r.below(3); w.high = w.low + r.below(4);
    return w;
}
// The console's case 211 (runs bd2b7749, 7367b275): Lakebed Temple, protocol scale 250, a camera event
// from walk tick 25 (route tick 250) for 463 ticks, pictures of 3-4 ticks.
World case211(std::uint64_t seed) {
    World w{};
    w.seed = seed;
    w.mode = int(modeEverything); w.scale = 250; w.tickScale = 150; w.targetTicks = 300; w.actionSlots = 6; w.targetPictures = 150;
    w.eventHold = 600;
    w.events = {{250, 463}};
    auto r = seeded(seed ^ 211);
    w.blocked = 0;
    for (unsigned walls = r.below(3); walls; --walls) w.blocked |= 1u << r.below(4);
    w.sword = r.below(2) != 0;
    w.runUp = 2 + int(r.below(8));
    w.low = 3; w.high = 4;
    return w;
}
unsigned long long cases = 0, ticks = 0, heldTicks = 0, cappedCases = 0, groupings = 0, oldShort = 0, oldFew = 0, oldCases = 0;
unsigned long long choppyCases = 0, oldChoppyFew = 0;
unsigned case211Old = ~0u, case211New = 0, case211Walk = 0, choppyFewest = ~0u;
void run() {
    for (std::uint64_t seed = 1; seed <= 3000; ++seed) {
        World w = randomWorld(seed);
        const Run r = simulate(w, seed * 7919 + 1);
        ++cases;
        ticks += r.ticks;
        for (unsigned p = 0; p < phaseCount; ++p) heldTicks += r.holdTicks[p];
        cappedCases += r.capped != 0;
        const Verdict v = judge(w, r);
        if (v.shortPhase || v.fewActions || v.other) fail("I-TEST-20", v.why, seed);
        // Grouping: without target_pictures the route is a function of the ticks.
        if (!w.targetPictures) {
            const Run single = simulate(w, 0);
            ++groupings;
            // The ticks before the still phase (a picture's ticks past the items phase's end are the still phase's).
            const auto routeTicks = [](const Run& run) {
                std::size_t n = 0;
                while (n < run.labels.size() && run.labels[n].phase < stillPhase) ++n;
                return n;
            };
            const std::size_t length = routeTicks(r);
            std::size_t at = 0;
            while (at < length && at < single.labels.size() && single.labels[at] == r.labels[at]) ++at;
            if (routeTicks(single) != length || at < length || single.actions != r.actions)
                fail("I-TEST-20", format("pictures of %u-%u ticks: tick %zu labelled %u/%u%s, one tick a picture %u/%u%s; actions %u and %u",
                                         w.low, w.high, at, at < r.labels.size() ? r.labels[at].phase : 0u, at < r.labels.size() ? r.labels[at].tick : 0u,
                                         at < r.labels.size() && r.labels[at].held ? " held" : "",
                                         at < single.labels.size() ? single.labels[at].phase : 0u, at < single.labels.size() ? single.labels[at].tick : 0u,
                                         at < single.labels.size() && single.labels[at].held ? " held" : "", r.actions, single.actions), seed);
        }
        // Negative control: the rule before L31b on the same world.
        World old = w;
        old.eventHold = 0;
        const Run o = simulate(old, seed * 7919 + 1);
        const Verdict ov = judge(old, o);
        ++oldCases;
        oldShort += ov.shortPhase;
        oldFew += ov.fewActions;
    }
    for (std::uint64_t seed = 1; seed <= 2000; ++seed) {
        World w = choppy(seed);
        const Run r = simulate(w, seed * 31 + 7);
        ++cases; ++choppyCases;
        ticks += r.ticks;
        const Verdict v = judge(w, r);
        if (v.shortPhase || v.fewActions || v.other) fail("I-TEST-20", "short events again and again: " + v.why, seed);
        choppyFewest = std::min(choppyFewest, r.actions);
        World old = w;
        old.eventHold = 0;
        oldChoppyFew += judge(old, simulate(old, seed * 31 + 7)).fewActions;
    }
    for (std::uint64_t seed = 1; seed <= 200; ++seed) {
        World w = case211(seed);
        const Run r = simulate(w, seed);
        const Verdict v = judge(w, r);
        ++cases;
        if (v.shortPhase || v.fewActions || v.other) fail("I-TEST-20", "case 211: " + v.why, seed);
        case211New = seed == 1 ? r.actions : std::min(case211New, r.actions);
        case211Walk = r.holdTicks[2];
        World old = w;
        old.eventHold = 0;
        const Run o = simulate(old, seed);
        case211Old = std::min(case211Old, o.actions);
        if (o.actions >= 3) fail("I-TEST-20", format("negative control: case 211 under the old rule gave %u actions", o.actions), seed);
    }
    if (!oldShort || !oldFew) fail("I-TEST-20", format("negative control: the old rule left %llu phases short and %llu cases below 3 actions",
                                                       oldShort, oldFew), 0);
}
}

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    auto want = [&](const char* row) { return only.empty() || only == row; };
    std::string summary = "harness rows:";
    if (want("I-TEST-5")) {
        const auto cases = row5::run();
        const auto walks = row5::walkIns();
        std::printf("I-TEST-5 one-draw stop room: %llu measurements (%zu stage names x rooms -1..64 x one-draw-everywhere x "
                    "3 plans x burst/dump), %llu walk-ins and walk-outs (rooms 2 and 3 at every picture, 4 plans x burst/dump), "
                    "real measured_dump.hpp\n", cases, sizeof(row5::stages) / sizeof(*row5::stages), walks);
        summary += format(" I-TEST-5 %llu measurements, %llu walk-ins;", cases, walks);
    }
    if (want("I-TEST-6")) {
        const auto cases = row6::run();
        std::printf("I-TEST-6 keep: %llu measurements kept or refused (400 seeds and 77 boundary lengths)\n", cases);
        summary += format(" I-TEST-6 %llu keeps;", cases);
    }
    if (want("I-TEST-8")) {
        const auto pictures = row8::run();
        std::printf("I-TEST-8 warp wait: %llu refused-warp pictures at 1-240 pictures a second (600 runs)\n", pictures);
        summary += format(" I-TEST-8 %llu pictures;", pictures);
    }
    if (want("I-TEST-9")) {
        const auto events = row9::run();
        std::printf("I-TEST-9 travel loadout: %llu scene events (3000 seeds)\n", events);
        summary += format(" I-TEST-9 %llu events;", events);
    }
    if (want("I-TEST-10")) {
        const auto cases = row10::run();
        summary += format(" I-TEST-10 %llu restarts;", cases);
    }
    if (want("I-TEST-11")) {
        const auto cases = row11::run();
        std::printf("I-TEST-11 title pools: %llu travels from the title (2000 seeds)\n", cases);
        summary += format(" I-TEST-11 %llu travels;", cases);
    }
    if (want("I-TEST-13")) {
        unsigned long long pictureMismatches = 0, configs = 0;
        const auto checks = row13::run(pictureMismatches, configs);
        std::printf("I-TEST-13 route clock: %llu (state, picture size) checks over %llu option sets (induction: every grouping); "
                    "negative control route=pictures: %llu mismatches\n", checks, configs, pictureMismatches);
        std::printf("I-TEST-13 target hold (L31): %llu ticks of %llu room cases (picture sizes 1-6), %llu held past their ticks, "
                    "%llu at the 900-tick bound\n", row13::holdTicks, row13::holdCases, row13::holdHeld, row13::holdCapped);
        summary += format(" I-TEST-13 %llu checks, route=pictures %llu mismatches, hold %llu ticks;", checks, pictureMismatches,
                          row13::holdTicks);
    }
    if (want("I-TEST-13-START")) {
        using namespace row13s;
        runAll();
        std::printf("I-TEST-13-START case start (P64): %llu room cases (2000 worlds x one tick a picture and 10 groupings of 1-4 ticks, "
                    "%llu multi-tick pictures; %llu routes and %llu settles begun inside a picture): route tick 0 on the oracle's tick; %llu without an arrival event or gap 20 + settle ticks after "
                    "arrival; %llu the same count after arrival as one tick a picture; route=pictures equals the code before P64 in %llu; "
                    "negative control (the code before P64): %llu of %llu groupings miss the oracle\n",
                    runs, multiPictures, midStarts, midSettles, constantRuns, anchoredRuns, picturesRuns, oldMisses, oldRuns);
        summary += format(" I-TEST-13-START %llu cases, before-P64 %llu of %llu missed;", runs, oldMisses, oldRuns);
    }
    if (want("I-TEST-20")) {
        using namespace row20;
        run();
        std::printf("I-TEST-20 event hold (L31b): %llu room cases (3000 random worlds of 0-4 events, 1-6 ticks a picture; %llu with "
                    "short events again and again through the action phase, no sword; 200 of case 211), %llu ticks, %llu held, %llu "
                    "random cases capped; %llu groupings equal to one tick a picture; repeated events: at least %u actions (old rule: %llu "
                    "below 3); case 211: walk held %u ticks, at least %u actions (old rule: at most %u); negative control (event_hold=0, "
                    "the old rule): %llu of %llu random cases with a phase short of free ticks, %llu below 3 actions\n", cases, choppyCases,
                    ticks, heldTicks, cappedCases, groupings, choppyFewest, oldChoppyFew, case211Walk, case211New, case211Old, oldShort,
                    oldCases, oldFew);
        summary += format(" I-TEST-20 %llu cases, old rule %llu short and %llu below 3;", cases, oldShort, oldFew);
    }
    summary += format(" %llu known, %d counterexamples", known, failures);
    std::printf("%s\n", summary.c_str());
    return failures ? 1 : 0;
}
