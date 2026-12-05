#pragma once
#include <atomic>
#include <cstdint>

namespace dusk::native {
// Only the game thread writes this. DVD/background reads must never enter it.
// Clearing per picture also keeps nested process creation from double-counting:
// retain the longest single create call and its original profile ID.
struct TourLoadCost {
    std::uint64_t gameReadTicks{}, longestCreateTicks{}, dvdLockTicks{}, pathLookupTicks{};
    std::int16_t process{-1};
};
// Alpha 31 also links this object from its prebuilt disc backend.
static_assert(sizeof(TourLoadCost) == 40);
// The Farone item route records the longest enemy death effect in a picture.
struct DisappearCost {
    std::uint64_t total{}, drop{}, alertAndSearch{}, sound{}, particles{};
    std::uint32_t parameters{};
};
inline bool measureDisappearCost{};
inline std::uint64_t itemRenderJoinTicks{};
inline DisappearCost frameDisappearCost;
inline bool measureTourLoads{};
inline TourLoadCost tourLoadCost;
// The automatic test's per-picture counters (play-frames.csv tex_decodes,
// tex_decode_ms, sd_reads, sd_read_ms, creates; game_startup.cpp takes the
// differences once per submitted picture). Monotonic, relaxed: a texture
// decode can run on the thread that draws, an SD read on a loader thread.
// Counted only while harnessCountersOn (the test build sets it at boot; the
// public build never does).
struct HarnessCounters {
    std::atomic<std::uint32_t> texDecodes{}, sdReads{}, creates{};
    std::atomic<std::uint64_t> texDecodeTicks{}, sdReadTicks{};
};
inline bool harnessCountersOn{};
inline HarnessCounters harnessCounters;
#if defined(__3DS__)
std::uint64_t tourGameLoadStart();
void finishTourDvdLock(std::uint64_t start,const char* operation);
#endif
}
