// P65: a stalled forge.test run always returns to the receiver.
//
// Host model of the freeze guard (runtime/freeze_guard_ctru.cpp) with real
// threads: a game thread, the guard (polling the tick heartbeat every 0.5 s),
// the last-resort thread of the fix (the real runtime/last_resort.hpp plan:
// arm, earliest, expired, resultLine), the forge.test port's job watchdog
// and, as the injected fault, a stuck thread that holds one resource forever
// (a deadlocked worker), or an exit step that never returns.
//
// Resources are what the console's report and exit paths wait on (judged in
// Tools/3ds/test_freeze_last_resort.py against the source):
//   stdout   newlib's stdout FILE lock (printf of the bottom-screen lines)
//   gsp      the GSP service (GSPGPU_FlushDataCache)
//   malloc   newlib's malloc lock (the malloc probe; fopen)
//   log      the native log lock (nativeLogTail tries 200 x 1 ms; logText waits)
//   fs       the FS module (the SD probe, fopen/fsync/rename, the result file)
//   sfp      newlib's sfp lock (fopen, fclose)
//   aptLock  libctru's APT lock (aptSendCommand, svcWaitSynchronization U64_MAX)
//   aptEvent libctru's APT event thread (aptExit joins it, threadJoin U64_MAX)
// The last resort uses none of them but the FS module, and that one only
// through its writer with a 3 s bound; its jump uses srv and the APT module
// (system modules, not process locks: not injected; see the P65 report).
//
// Families (fixed = with the last resort; today = without it):
//   report   the game thread stops in a tick while a stuck thread holds R:
//            fixed reaches the receiver within 20 + 0.5 + 25 + 3 s;
//   exit     the exit's step k never returns (plain), or holds R: fixed
//            within 50 + 3 s of the exit's start;
//   job      the game keeps ticking, the port's watchdog runs ft_abort at the
//            job limit while R is held: fixed within limit + 30 + 3 s;
//   healthy  a normal exit (and a slow one of 25 s): fixed ends through the
//            normal path, the last resort never fires.
// Today's code is the negative control: each scenario's expected outcome
// (blocked for good, or ended and how) follows from the analysis and is
// checked too.
//
//   freeze-last-resort-property-test [--ms N] [--jobs J] [--seeds S] --exit-steps a,b,...
// prints one JSON object; exit 1 on any failure.
#include "../runtime/last_resort.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace lr = dusk::native::last_resort;

namespace {
double msPerSecond = 10.0;  // real milliseconds per model second

// The console's constants (freeze_guard_ctru.cpp; the runner checks them).
struct Constants {
    double stop = 20, exiting = 30, report = 25, exit = 50, jobMargin = 30, writer = 3, leaveWait = 15;
    double mallocWait = 3, sdWait = 5, tailWait = 0.2, poll = 0.5;
    double jobLimit = 40;  // the model's forge.test job limit
    double slack = 1.0;    // scheduling slack of the host, model seconds, plus hostTimerMs below
} K;
// A timed wait of the host overshoots by up to about 10 ms (macOS timer
// coalescing); the last resort makes two (its deadline, the writer).
constexpr double hostTimerMs = 30.0;

struct Rng {
    unsigned s;
    unsigned next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    double uniform(double a, double b) { return a + (b - a) * double(next() % 10000) / 10000.0; }
};

enum Stage { OUTSIDE, LOOPSTART, EXECUTE, EXITING };

struct World {
    std::mutex m;
    std::condition_variable cv;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    bool ended = false, teardown = false;
    double endAt = -1;
    std::string how, cause;
    std::map<std::string, int> held;
    double now() const {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / msPerSecond;
    }
    bool dead() const { return ended || teardown; }
    // Waits until pred() (true) or the process ended / teardown / timeout (false).
    template <class P> bool waitUntil(std::unique_lock<std::mutex>& l, double seconds, P pred) {
        auto ok = [&] { return pred() || dead(); };
        if (seconds < 0) cv.wait(l, ok);
        else cv.wait_for(l, std::chrono::microseconds((long long)(seconds * msPerSecond * 1000.0)), ok);
        return !dead() && pred();
    }
    bool sleep(double seconds) {
        std::unique_lock<std::mutex> l(m);
        waitUntil(l, seconds, [] { return false; });
        return !dead();
    }
    void blockForever() {
        std::unique_lock<std::mutex> l(m);
        waitUntil(l, -1, [] { return false; });
    }
    bool acquire(const std::string& r, int who, double bound = -1) {
        std::unique_lock<std::mutex> l(m);
        if (!waitUntil(l, bound, [&] { return held[r] == 0 || held[r] == who; })) return false;
        held[r] = who;
        return true;
    }
    void release(const std::string& r, int who) {
        std::lock_guard<std::mutex> g(m);
        if (held[r] == who) held[r] = 0;
        cv.notify_all();
    }
    // One use of a resource: wait for it, then give it back.
    bool use(const std::string& r, int who, double bound = -1) {
        if (!acquire(r, who, bound)) return false;
        release(r, who);
        return true;
    }
    void end(const char* h, const char* c) {
        std::lock_guard<std::mutex> g(m);
        if (!ended) { ended = true; endAt = now(); how = h; cause = c; }
        cv.notify_all();
    }
};

struct Scenario {
    std::string family;
    bool fixed = true;
    std::string resource;  // held forever by a stuck thread
    int exitStep = -1;     // exit: the step that never returns
    bool holdAtStep = false;
    bool slowExit = false;
    unsigned seed = 1;
};

struct Outcome {
    bool ended = false;
    std::string how, cause;
    double at = -1, reference = 0, bound = 0;
};

const char* causeName(unsigned cause) {
    switch (cause) {
    case lr::causeReport: return "last resort: report";
    case lr::causeExit: return "last resort: exit";
    case lr::causeJobTimeout: return "last resort: job limit";
    case lr::causeNow: return "last resort: now";
    }
    return "last resort: ?";
}

struct Process {
    World w;
    Scenario sc;
    const std::vector<std::string>* exitSteps;
    Rng rng;
    std::atomic<unsigned> heartbeat{0};
    std::atomic<int> stage{OUTSIDE};
    lr::Plan plan{};
    bool wake = false, guardStop = false, guardFinished = false;
    double stallAt = -1, exitAt = -1;
    char runId[40] = "0123456789abcdef0123456789abcdef";
    char result[256]{};

    std::uint32_t nowMs() { return std::uint32_t(w.now() * 1000.0); }
    void arm(unsigned cause, double seconds, const char* text) {
        if (!sc.fixed) return;
        if (lr::arm(plan, cause, nowMs(), std::uint32_t(seconds * 1000.0), text)) {
            std::lock_guard<std::mutex> g(w.m);
            wake = true;
            w.cv.notify_all();
        }
    }
    void leaveNow(const char* text) {
        if (!sc.fixed) return;
        arm(lr::causeNow, 0, text);
        w.sleep(K.leaveWait);
    }

    // ---- The last resort (fixed only): plan + kernel waits + bounded writer + jump ----
    void lastResortMain() {
        for (;;) {
            unsigned cause = 0;
            const std::uint32_t due = lr::earliest(plan, cause), now = nowMs();
            if (lr::expired(due, now)) {
                lr::resultLine(result, sizeof(result), runId, plan.text[cause]);
                w.use("fs", 900, K.writer);  // the writer thread, waited for 3 s at most
                if (w.dead()) return;
                w.end("receiver", causeName(cause));  // srv + APT IPC, svcExitProcess
                return;
            }
            std::unique_lock<std::mutex> l(w.m);
            w.waitUntil(l, due ? lr::remaining(due, now) / 1000.0 : -1.0, [&] { return wake; });
            wake = false;
            if (w.dead()) return;
        }
    }

    // ---- libctru's aptExit (chainload path) and the port's ft_abort ----
    bool aptExit(int who) {
        for (int i = 0; i < 4; ++i)
            if (!w.use("aptLock", who)) return false;  // aptSendCommand x4
        return w.use("aptEvent", who);                  // threadJoin(aptEventHandlerThread, U64_MAX)
    }
    bool ftAbort(int who, const char* cause) {
        // record(): fopen (sfp, malloc, FS), fprintf, fflush + fsync (FS), fclose (sfp), rename (FS)
        for (const char* r : {"sfp", "malloc", "fs", "fs", "sfp", "fs"})
            if (!w.use(r, who)) return false;
        if (!aptExit(who)) return false;
        w.end("receiver", cause);  // svcExitProcess after the chainload
        return false;
    }

    // ---- report(): the order of freeze_guard_ctru.cpp (the runner checks it) ----
    bool report(int who) {
        arm(lr::causeReport, K.report, "Freeze: report blocked");               // armLastResort
        for (int i = 0; i < 5; ++i) if (!w.use("stdout", who)) return false;     // screenLine 1-5
        if (!w.use("gsp", who)) return false;                                    // flushScreen
        const bool heap = w.use("malloc", who, K.mallocWait);                    // waitHelper(mallocProbe, 3)
        if (w.dead()) return false;
        w.use("log", who, K.tailWait);                                           // nativeLogTail (200 x 1 ms)
        if (w.dead()) return false;
        const bool sd = w.use("fs", who, K.sdWait);                              // waitHelper(sdWriter, 5)
        if (w.dead()) return false;
        if (!w.use("stdout", who)) return false;                                 // screenLine 5
        if (!w.use("log", who)) return false;                                    // logText(summary)
        if (!sd) {
            if (!w.use("stdout", who) || !w.use("gsp", who)) return false;      // screenLine 6, flushScreen
            leaveNow("Freeze: SD stopped");                                      // freezeGuardLeaveNow
            return !w.dead();                                                    // today: the console stays
        }
        if (!w.use("stdout", who) || !w.use("gsp", who)) return false;          // screenLine 6, flushScreen
        if (heap) return ftAbort(who, "report: ft_abort");                       // ft_abort(summary)
        leaveNow("Freeze: heap held");                                           // freezeGuardLeaveNow
        if (w.dead()) return false;
        if (!aptExit(who)) return false;                                         // aptSetChainloader; aptExit
        w.end("receiver", "report: aptExit");                                    // svcExitProcess
        return false;
    }
    void guardMain() {
        const int who = 2;
        unsigned last = heartbeat;
        double lastChange = w.now();
        bool reported = false;
        for (;;) {
            {
                std::unique_lock<std::mutex> l(w.m);
                w.waitUntil(l, K.poll, [&] { return guardStop; });
                if (w.dead()) return;
                if (guardStop) break;
            }
            const unsigned now = heartbeat;
            const int st = stage;
            const double t = w.now();
            if (now != last || st == OUTSIDE) { last = now; lastChange = t; reported = false; continue; }
            const double limit = sc.fixed && st == EXITING ? K.exiting : K.stop;
            if (!reported && t - lastChange >= limit) {
                reported = true;
                if (!report(who)) return;
            }
        }
        std::lock_guard<std::mutex> g(w.m);
        guardFinished = true;
        w.cv.notify_all();
    }
    void forgeWatchdog() {
        if (!w.sleep(K.jobLimit)) return;
        ftAbort(4, "port watchdog: ft_abort");
    }
    void stuckHolder() {
        if (sc.resource.empty() || sc.holdAtStep) return;
        w.acquire(sc.resource, 5);
        w.blockForever();
    }
    void tickFor(double seconds) {
        const double until = w.now() + seconds;
        while (w.now() < until) {
            ++heartbeat;
            stage = EXECUTE;
            if (!w.sleep(1.0 / 30)) return;
        }
    }
    void gameMain() {
        const int who = 1;
        tickFor(rng.uniform(1.0, 3.0));
        if (w.dead()) return;
        if (sc.family == "report") {
            stallAt = w.now();
            w.blockForever();
            return;
        }
        if (sc.family == "job") {
            for (;;) { ++heartbeat; if (!w.sleep(1.0 / 30)) return; }
        }
        // The frame loop broke after freezeGuardStage(loopStart).
        stage = LOOPSTART;
        exitAt = w.now();
        if (sc.fixed) {
            arm(lr::causeExit, K.exit, "exit did not end");  // freezeGuardExitBegin
            stage = EXITING;
        }
        const auto& steps = *exitSteps;
        for (int i = 0; i < int(steps.size()); ++i) {
            const bool stop = steps[i] == "freezeGuardStop";
            if (i == sc.exitStep) {
                if (stop) {  // stuck in the join of a guard: the stage is outside already
                    stage = OUTSIDE;
                    std::lock_guard<std::mutex> g(w.m);
                    guardStop = true;
                    w.cv.notify_all();
                }
                if (sc.holdAtStep && !sc.resource.empty()) w.acquire(sc.resource, who);
                w.blockForever();
                return;
            }
            if (stop) {
                stage = OUTSIDE;
                std::unique_lock<std::mutex> l(w.m);
                guardStop = true;
                w.cv.notify_all();
                if (!w.waitUntil(l, -1, [&] { return guardFinished; })) return;  // svcWaitSynchronization(U64_MAX)
                continue;
            }
            // slowExit: a healthy exit of 25 s before the guard stops (SD writes in
            // the shutdown), longer than the guard's 20 s.
            const int stopIndex = int(std::find(steps.begin(), steps.end(), "freezeGuardStop") - steps.begin());
            if (!w.sleep(sc.slowExit ? (i < stopIndex ? 25.0 / double(stopIndex) : 0.02) : rng.uniform(0.02, 0.2))) return;
        }
        if (!aptExit(who)) return;  // main returns: __appExit, libctru's chainload to the receiver
        w.end("receiver", "normal exit");
    }

    Outcome run(double horizon) {
        if (sc.fixed) {
            arm(lr::causeJobTimeout, K.jobLimit + K.jobMargin, "job limit passed");
        }
        std::vector<std::thread> threads;
        threads.emplace_back([this] { stuckHolder(); });
        threads.emplace_back([this] { gameMain(); });
        threads.emplace_back([this] { guardMain(); });
        if (sc.fixed) threads.emplace_back([this] { lastResortMain(); });
        if (sc.family == "job") threads.emplace_back([this] { forgeWatchdog(); });
        {
            std::unique_lock<std::mutex> l(w.m);
            w.waitUntil(l, horizon, [] { return false; });
        }
        Outcome o;
        {
            std::lock_guard<std::mutex> g(w.m);
            o.ended = w.ended;
            o.how = w.how;
            o.cause = w.cause;
            o.at = w.endAt;
            w.teardown = true;
            w.cv.notify_all();
        }
        for (auto& t : threads) t.join();
        return o;
    }
};

struct Expect {
    bool ended;
    std::string cause;  // prefix; empty: any
};

// Today's code, from the analysis (P65 report): which injected faults leave
// the console silent for good.
Expect expectToday(const Scenario& sc, int stopIndex) {
    const std::string& r = sc.resource;
    if (sc.family == "healthy") return {true, sc.slowExit ? "report" : "normal exit"};
    if (sc.family == "report") {
        // The malloc probe answers "stuck": the report skips ft_abort and aptExit works.
        if (r == "malloc") return {true, "report: aptExit"};
        return {false, ""};
    }
    if (sc.family == "job") return {false, ""};  // ft_abort waits on every resource it uses
    // exit
    if (sc.exitStep >= stopIndex) return {false, ""};  // the guard is stopped (or stuck in its join)
    if (!sc.holdAtStep || r.empty()) return {true, "report: ft_abort"};
    if (r == "malloc") return {true, "report: aptExit"};
    return {false, ""};
}

double fixedBound(const Scenario& sc) {
    if (sc.family == "report") return K.stop + K.poll + K.report + K.writer;
    if (sc.family == "exit") return K.exit + K.writer;
    if (sc.family == "job") return K.jobLimit + K.jobMargin + K.writer;
    return 1e9;
}

std::string json(const std::string& s) {
    std::string o = "\"";
    for (char c : s) { if (c == '"' || c == '\\') o += '\\'; o += c; }
    return o + "\"";
}
}

int main(int argc, char** argv) {
    unsigned seeds = 2, jobs = std::max(2u, std::min(8u, std::thread::hardware_concurrency() / 2));
    std::vector<std::string> exitSteps;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--ms") && i + 1 < argc) msPerSecond = std::atof(argv[++i]);
        else if (!std::strcmp(argv[i], "--jobs") && i + 1 < argc) jobs = unsigned(std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--seeds") && i + 1 < argc) seeds = unsigned(std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--exit-steps") && i + 1 < argc) {
            std::string all = argv[++i];
            for (std::size_t at = 0; at <= all.size();) {
                const std::size_t comma = std::min(all.find(',', at), all.size());
                if (comma > at) exitSteps.push_back(all.substr(at, comma - at));
                at = comma + 1;
            }
        }
    }
    const auto stopIt = std::find(exitSteps.begin(), exitSteps.end(), "freezeGuardStop");
    if (exitSteps.empty() || stopIt == exitSteps.end()) {
        std::printf("{\"error\": \"--exit-steps must list the exit path with freezeGuardStop\"}\n");
        return 2;
    }
    const int stopIndex = int(stopIt - exitSteps.begin());

    const std::vector<std::string> reportResources{"stdout", "gsp", "malloc", "log", "fs", "sfp", "aptLock", "aptEvent"};
    const std::vector<std::string> holdResources{"stdout", "malloc", "log", "fs", "sfp", "aptLock", "aptEvent"};
    const std::vector<std::string> jobResources{"sfp", "malloc", "fs", "aptLock", "aptEvent"};
    std::vector<Scenario> all;
    for (bool fixed : {true, false}) {
        for (unsigned seed = 1; seed <= seeds + 1; ++seed)
            for (const auto& r : reportResources) all.push_back({"report", fixed, r, -1, false, false, seed});
        for (unsigned seed = 1; seed <= seeds; ++seed) {
            for (int k = 0; k < int(exitSteps.size()); ++k) all.push_back({"exit", fixed, "", k, false, false, seed});
            for (const auto& r : holdResources)
                for (int k : {0, stopIndex - 1, stopIndex + 1})
                    if (k >= 0 && k < int(exitSteps.size())) all.push_back({"exit", fixed, r, k, true, false, seed});
            for (const auto& r : jobResources) all.push_back({"job", fixed, r, -1, false, false, seed});
            all.push_back({"healthy", fixed, "", -1, false, false, seed});
            all.push_back({"healthy", fixed, "", -1, false, true, seed});
        }
    }

    std::vector<Outcome> outcomes(all.size());
    std::atomic<std::size_t> next{0};
    std::vector<std::thread> workers;
    for (unsigned j = 0; j < jobs; ++j)
        workers.emplace_back([&] {
            for (std::size_t i; (i = next++) < all.size();) {
                Process p;
                p.sc = all[i];
                p.exitSteps = &exitSteps;
                p.rng.s = 2463534242u ^ (all[i].seed * 2654435761u) ^ unsigned(i);
                const double horizon = (all[i].family == "job" ? K.jobLimit : 3.0) + fixedBound(all[i]) + 12.0;
                Outcome o = p.run(all[i].family == "healthy" ? 60.0 : horizon);
                o.reference = all[i].family == "report" ? p.stallAt : all[i].family == "job" ? 0.0 : p.exitAt;
                o.bound = fixedBound(all[i]);
                outcomes[i] = o;
            }
        });
    for (auto& t : workers) t.join();

    struct Tally { unsigned scenarios = 0, failures = 0, blocked = 0, ended = 0; double worst = 0; };
    std::map<std::string, Tally> tally;
    std::vector<std::string> failures;
    for (std::size_t i = 0; i < all.size(); ++i) {
        const auto& sc = all[i];
        const auto& o = outcomes[i];
        Tally& t = tally[sc.family + (sc.fixed ? "/fixed" : "/today")];
        ++t.scenarios;
        (o.ended ? t.ended : t.blocked) += 1;
        std::string why;
        if (sc.fixed) {
            if (sc.family == "healthy") {
                if (!o.ended || o.cause != "normal exit") why = "healthy exit did not end normally";
            } else {
                const double took = o.at - o.reference;
                if (!o.ended || o.how != "receiver") why = "never reached the receiver";
                else if (took > o.bound + K.slack + hostTimerMs / msPerSecond) why = "reached the receiver too late";
                if (o.ended) t.worst = std::max(t.worst, took);
            }
        } else {
            const Expect e = expectToday(sc, stopIndex);
            if (e.ended != o.ended) why = e.ended ? "today's code was expected to end" : "today's code was expected to block";
            else if (e.ended && o.cause.rfind(e.cause, 0) != 0) why = "today's code ended another way";
        }
        if (!why.empty()) {
            ++t.failures;
            char line[400];
            std::snprintf(line, sizeof(line), "%s %s resource=%s step=%d(%s) hold=%d seed=%u: %s (ended=%d how=%s cause=%s at=%.1f ref=%.1f bound=%.1f)",
                          sc.family.c_str(), sc.fixed ? "fixed" : "today", sc.resource.c_str(), sc.exitStep,
                          sc.exitStep >= 0 ? exitSteps[sc.exitStep].c_str() : "-", int(sc.holdAtStep), sc.seed, why.c_str(),
                          int(o.ended), o.how.c_str(), o.cause.c_str(), o.at, o.reference, o.bound);
            failures.push_back(line);
        }
    }
    unsigned failed = 0;
    std::printf("{\"ms_per_model_second\": %.2f, \"exit_steps\": %zu, \"guard_stop_index\": %d, \"families\": {", msPerSecond,
                exitSteps.size(), stopIndex);
    bool first = true;
    for (const auto& [name, t] : tally) {
        failed += t.failures;
        std::printf("%s\"%s\": {\"scenarios\": %u, \"failures\": %u, \"reached_receiver\": %u, \"silent_for_good\": %u, \"worst_seconds\": %.1f}",
                    first ? "" : ", ", name.c_str(), t.scenarios, t.failures, t.ended, t.blocked, t.worst);
        first = false;
    }
    std::printf("}, \"failures\": [");
    for (std::size_t i = 0; i < failures.size() && i < 20; ++i) std::printf("%s%s", i ? ", " : "", json(failures[i]).c_str());
    std::printf("], \"failed\": %u}\n", failed);
    return failed ? 1 : 0;
}
