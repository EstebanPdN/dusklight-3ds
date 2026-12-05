#pragma once
#include "gpu_sync.hpp"
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>

namespace dusk::native {
// Console frame telemetry. The render owner records to RAM. During story
// tests the SD worker writes captured zone histories while the game continues.
//   sdmc:/3ds/DuskLight/perf-summary.csv  one row per stage and room, with a loop-time histogram
//   sdmc:/3ds/DuskLight/frames.csv        the most recent frames, one row each
//   frame-seconds-<timestamp>-<suffix>.csv   durable segments, batch per elapsed second
// Tick columns are totals except worst_ticks and create_max_ticks. The first
// picture uses loopTicks, subsequent intervals are submission to submission.
// The close receipt reports pictures observed and lost. Without it the file
// is a recoverable prefix. Tools/3ds/report_frame_seconds.py reads either.
// All inputs are native system ticks measured by the render owner.
// The automatic test's record of one picture: forge.test writes it as the
// trailing columns of play-frames.csv (DUSK_HARNESS_COLUMNS below; names in
// harnessColumnNames). Counters are this picture's share of running totals
// that already exist (no SD write, no lock); times are in 10 us units (655 ms
// at most). Diagnostic builds only fill it (game_startup.cpp, dev_console.cpp).
struct HarnessPicture {
    std::uint16_t recMiss{},tapeMiss{},texDecodes{},sdReads{},creates{},syncStalls{};
    std::uint16_t texDecode10us{},sdRead10us{},syncStall10us{};
    std::uint16_t routeTick{};                 // logic ticks since the room case's phases began
    std::uint8_t hudRecords{},syncCause{0xff}; // gxworker::SyncCause with the most wait (0xff none)
    std::uint8_t flags{};                      // 1 target locked, 2 message window, 4 game paused (menu)
    std::int8_t abBlock{-1},abState{-1},view{-1};
};
#define DUSK_HARNESS_COLUMNS 1
inline constexpr const char* harnessColumnNames=
    "ab_block,ab_state,target_locked,rec_miss,tape_miss,tex_decodes,tex_decode_ms,sd_reads,sd_read_ms,creates,"
    "sync_stalls,sync_stall_ms,sync_cause,hud_records,route_tick,view,talk,paused";
// The values of harnessColumnNames for one picture, comma first (",1,0,...").
inline int formatHarnessColumns(char* out,std::size_t capacity,const HarnessPicture& h){
    static constexpr const char* causes[]{"draw","gpu","painterEnd","ringFull","other","frameEnd","heap","deletion","creation","vertex"};
    return std::snprintf(out,capacity,",%d,%d,%u,%u,%u,%u,%.2f,%u,%.2f,%u,%u,%.2f,%s,%u,%u,%d,%u,%u",
        int(h.abBlock),int(h.abState),unsigned(h.flags&1u),unsigned(h.recMiss),unsigned(h.tapeMiss),unsigned(h.texDecodes),
        h.texDecode10us/100.0,unsigned(h.sdReads),h.sdRead10us/100.0,unsigned(h.creates),unsigned(h.syncStalls),
        h.syncStall10us/100.0,h.syncCause<sizeof(causes)/sizeof(*causes)?causes[h.syncCause]:"-",unsigned(h.hudRecords),
        unsigned(h.routeTick),int(h.view),unsigned(h.flags>>1&1u),unsigned(h.flags>>2&1u));
}
struct FrameTelemetryInput {
    std::uint64_t frame{},submitTick{};
    // Actor-driven demos record the submitted picture number here.
    std::uint32_t demoFrame{},linearFree{},gameHeapFree{};
    // Bits 0/1/2: demo camera, running event, pending or held transition.
    std::uint8_t sceneFlags{};
    std::uint64_t loopTicks{},executionTicks{},paintTicks{},updateTicks{},drawTicks{};
    std::uint64_t paceTicks{},audioMixTicks{};
    GpuFrameTelemetry gpu{};
    float gpuTailMilliseconds{};
    std::uint32_t draws{};
    const char* stage{};
    int room{};
    // Original 30 Hz logic ticks run for this picture (real-speed scheduling).
    std::uint32_t ticks{1};
    std::uint16_t playerProc{0xffff}, equippedItem{0xffff};
    std::uint32_t abilityTicks{}; // confirmed during simulation ticks leading to this picture
    HarnessPicture harness{};
};
// Legacy diagnostics are excluded from the legacy zone statistics. Capture
// flags annotate measured intervals without excluding samples.
constexpr std::uint8_t telemetryDiagnosticFrame=1;
constexpr std::uint8_t telemetryCaptureOwner=2;
constexpr std::uint8_t telemetryCaptureWriter=4;
constexpr std::uint8_t telemetryFullDump=8;
// Main thread, before the first frame. A failed allocation disables recording.
void initializeFrameTelemetry();
// Test-mode attribution of the following samples: zone 0 means ordinary play.
void setFrameTelemetryTag(std::uint16_t zone,std::uint8_t phase);
// Optional controller label, e.g. "story-play", "room-idle", "foliage-ab".
// Copied immediately (23 identifier characters). Step identifies loads before
// the legacy zone tag is installed. Clear with nullptr, 0 on leaving the test.
void setFrameTelemetryActivity(const char* activity, unsigned step, bool diagnostic=false);
// Marks the next recorded sample (only that one) with the given flags.
void flagNextFrameTelemetry(std::uint8_t flags);
void recordFrameTelemetry(const FrameTelemetryInput&);
// Main thread only, outside any GPU frame. Returns false if nothing was written.
bool writeFrameTelemetry(bool includeFrames);
// Statistics of the unflagged retained samples of one zone; phase -1 takes all.
struct TelemetryStats {
    std::uint32_t frames{},flagged{},saturated{};
    float loopMean{},loopP50{},loopP95{},loopP99{},loopMax{};
    float execMean{},execP95{},execMax{};
    float paint{},update{},draw{},pace{},gpuWait{},gpuTail{},audio{},draws{};
    // The GPU's own busy and idle time (frames.csv gpu_busy_ms, gpu_idle_ms).
    float gpuBusy{},gpuIdle{};
    std::uint32_t over34{},over40{},over50{};
};
// phase: a phase number; -1 every phase; -2-N every phase except N.
// excluded: with phase -1, a bit per phase number left out.
bool frameTelemetryStats(std::uint16_t zone,int phase,TelemetryStats& out,std::uint32_t excluded=0,
                         std::uint8_t excludedFlags=telemetryDiagnosticFrame);
// Appends the retained samples of one zone as CSV rows (with a header).
bool writeFrameTelemetryZone(std::FILE* file,std::uint16_t zone);
// Render owner copies the zone history. The SD writer only accesses that copy.
bool queueZoneFrameCsv(const char* path, std::uint16_t zone);
bool writePendingZoneFrameCsv();
// The most recent samples as CSV text (header included) in a caller buffer;
// returns the bytes written. No allocation, no file.
std::size_t formatRecentFrameTelemetry(char* out,std::size_t capacity,unsigned frames);
// Owned recent-history copies for the manual benchmark writer. Copy on the
// render thread, format on the writer thread.
struct FrameTelemetryRow {
    std::uint32_t frame;
    std::uint16_t loop,execution,paint,update,draw,pace,gpuBegin,gpuEnd,gpuComplete,present,gpuTail,audio;
    std::uint16_t gpuLists,gpuCopies,gpuIdle,gpuLongest;
    std::uint8_t gpuJobs;
    std::uint16_t draws,zone;
    std::uint8_t chunks,completes,reclaims;
    std::int8_t room;
    std::uint8_t phase,flags,ticks;
    char stage[8];
};
std::size_t copyRecentFrameTelemetry(std::span<FrameTelemetryRow> out);
bool writeFrameTelemetryRows(std::FILE*,std::span<const FrameTelemetryRow>);

// Samples lost because a stage/room summary table was full, and samples whose
// 16-bit time fields saturated (a stall longer than 655 ms).
std::uint32_t frameTelemetryDropped();
std::uint32_t frameTelemetrySaturated();
}
