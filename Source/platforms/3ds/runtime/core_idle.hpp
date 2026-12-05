#pragma once
// Per-core idle counters of the automatic test (tour word idle_cores=, L29).
//
// One counting thread per asked core, at the lowest priority (0x3F): it runs
// only when nothing else on its core wants to, and reads the system tick in a
// loop. Two reads closer than gapTicks apart mean it kept the core (the core
// was idle); a longer gap means another thread held the core meanwhile. Busy
// = 1 - idle / wall time, per phase of a room case (report.txt [cores],
// summary.csv core*_busy_pct).
//
// Off unless asked: no thread exists and nothing runs per picture; the test
// reads the counters only when a room case begins and when its phase changes.
// Core 1 is refused: an application thread there spends the share of the
// core APT_SetAppCpuTimeLimit grants, which the audio mixer may need.
// The thread yields every 16 reads (svcSleepThread(0)) so that a thread of the
// same priority on its core is not starved (game priority 31 maps to 0x3F).
//
// The arithmetic below is header-only so that tests/tour_route_property_test.cpp
// runs it on the host; core_idle_ctru.cpp owns the threads.
#include <algorithm>
#include <cstdint>

namespace dusk::native::coreidle {
constexpr unsigned maxCores = 4;
// 4096 ticks of the 268 MHz system clock: 15.3 us. A preemption shorter than
// that counts as idle (an interrupt, the kernel's own work).
constexpr std::uint64_t gapTicks = 4096;
// Published in units of 256 ticks (0.95 us): a 32-bit counter wraps after
// about 68 minutes, far longer than any phase; readers take differences.
constexpr unsigned unitShift = 8;
inline float gapMicroseconds() { return float(gapTicks) * 1e6f / 268111856.0f; }

// The counting loop's sum.
struct Clock {
    std::uint64_t last{}, idle{};
    bool started{};
    // After each read of the system tick: the idle units so far.
    std::uint32_t step(std::uint64_t now) {
        if (started) {
            const std::uint64_t gap = now - last;
            if (gap < gapTicks) idle += gap;
        }
        started = true;
        last = now;
        return std::uint32_t(idle >> unitShift);
    }
};

// Wall time and idle time per label (the room case's phases), between marks.
struct Book {
    static constexpr unsigned labels = 16;
    std::uint64_t wall[labels]{}, idle[labels][maxCores]{};
    std::uint32_t lastUnits[maxCores]{};
    std::uint64_t lastWall{};
    unsigned label{}, cores{};  // cores: bit n = core n counted
    bool open{};
    // A room case begins: everything from zero, time from now is `first`'s.
    void begin(std::uint64_t now, const std::uint32_t* units, unsigned mask, unsigned first) {
        *this = Book{};
        cores = mask;
        lastWall = now;
        for (unsigned c = 0; c < maxCores; ++c) lastUnits[c] = units[c];
        label = first;
        open = true;
    }
    // The time since the last mark goes to the current label; from now on to `next`.
    void mark(std::uint64_t now, const std::uint32_t* units, unsigned next) {
        if (!open) return;
        if (label < labels) {
            wall[label] += now - lastWall;
            for (unsigned c = 0; c < maxCores; ++c)
                if (cores >> c & 1u) idle[label][c] += std::uint64_t(std::uint32_t(units[c] - lastUnits[c])) << unitShift;
        }
        lastWall = now;
        for (unsigned c = 0; c < maxCores; ++c) lastUnits[c] = units[c];
        label = next;
    }
    std::uint64_t wallOf(unsigned first, unsigned last) const {
        std::uint64_t w = 0;
        for (unsigned l = first; l <= last && l < labels; ++l) w += wall[l];
        return w;
    }
    // Busy percent of `core` over labels first..last; -1 without time or not counted.
    float busy(unsigned core, unsigned first, unsigned last) const {
        if (core >= maxCores || !(cores >> core & 1u)) return -1.0f;
        std::uint64_t w = 0, i = 0;
        for (unsigned l = first; l <= last && l < labels; ++l) { w += wall[l]; i += idle[l][core]; }
        if (!w) return -1.0f;
        return 100.0f * float(1.0 - double(std::min(i, w)) / double(w));
    }
};

// The counting threads (core_idle_ctru.cpp). start: one thread per core of
// `mask` not yet running (core 1 refused); returns the cores whose thread
// runs. read: the idle units of every core (0 where none runs). stop: every
// thread asked to end and freed once its kernel handle was signalled.
unsigned start(unsigned mask);
unsigned running();
void read(std::uint32_t units[maxCores]);
void stop();
}  // namespace dusk::native::coreidle
