// I-HUD-4 (docs/INVARIANTS.md): the HUD tape's refusal and drop rules (runtime/hud_tape.hpp).
//
// Tools/3ds/test_hud_rows.py copies runtime/hud_tape_ctru.cpp, without its #include lines, into
// hud_tape_extracted.inc; this file compiles that text unchanged against the stubs below (the
// frame's command buffer, the span, copy and texture-storage serials with their retire log, the
// target and its extent, the resident pools, the tape geometry buffer, the worker queue). So the
// shipped decisions run, not a copy of them.
//
// Random pictures from fixed seeds: each picture may move the span, copy, retire or re-house a
// texture storage (one the tape reads or another), lose the retire log, change the target or its
// extent, restart the pools, overflow the tape geometry, draw a pass larger than the store, leave
// no room in the command buffer, release a storage the tape reads, or lose a pinned storage. An
// independent oracle written from the rules decides for every picture what duskHudTapeBegin must
// answer and whether a kept tape stays valid; the test checks the answer, the tape's validity, the
// counters, and that a replay appends exactly the recorded words. Half the seeds run the queued
// path (the painter's draws deferred to the worker: the replay and both ends of a recording are
// jobs, run here in queue order on the same thread).
//
// The rules (as the code guarantees them; the row's wording is corrected in the report):
//  recording refused (the pass is only drawn), first cause first:
//   span   the run is not one unbroken span (span serial moved, buffer changed, nothing added, a
//          stream not flushed),
//   state  a copy, a texture storage given up or re-housed, or a target change inside the pass,
//   geometry the tape geometry buffer overflowed,
//   size   more words than the 40 Ki-word store;
//  a kept tape is replayed while it is fewer than N pictures old, unless
//   the target or its extent changed (dropped),
//   a storage was given up since and the retire log is short, the tape's images are not known,
//          or one given up is an image the tape may read (dropped; otherwise kept),
//   the resident pools restarted and the tape reads a buffer outside its own and the retained
//          screens' vertex memory (dropped; checked at the frame begin too),
//   the game releases a storage the tape may read (dropped at once),
//   with keep on, a pinned storage is gone at the frame begin (dropped),
//   the command buffer has no room (not run, not dropped: the pass is recorded again).
//  P38, queued with keep (pins): at the frame begin a pinned tape is checked against the retire
//  log too (dropped when a storage it reads was given up: a pin finds storage by address) and,
//  with all its images listed, promised. The game thread queues a replay only on the promise (and
//  with the target and extent it draws to now), otherwise it draws and records the pass; a
//  storage the tape reads given up between the frame begin and the decision withdraws the promise.
//  A replay on a promise skips the retire log and reclaims the command buffer when it is short;
//  only a storage it reads given up after the promise was taken (the texture cache had nothing
//  else to give) refuses it: a broken promise, counted. Keep off: the Alpha 25 rule (the game side
//  trusts what was published, the drawing side checks).
//  A copy into a storage the tape reads does not drop it: a replay reads the same storage the
//  drawn pass would read.
#include <cstddef>  // hud_tape.hpp uses std::size_t without including it
#include "../runtime/hud_tape.hpp"
#include "../runtime/hud_change.hpp"
#include "../runtime/screen_tape_scan.hpp"
#include <array>
#include <atomic>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <span>
#include <vector>

using u32 = std::uint32_t;

// ---- Stubs of what hud_tape_ctru.cpp calls ----
namespace stub {
constexpr u32 bufferWords = 64 * 1024 + 256;
u32 buffer[bufferWords];
u32 offset = 0, size = bufferWords;
u32 spanSerial = 1;
bool geometryBegins = true, geometryOverflow = false, finishOk = true, deferred = false;
std::uint32_t indexEpoch = 1, cacheEpoch = 1;
struct Cache { std::uint32_t epoch; } cache{1};
// Storage serial and its retire log (gx_texture_pica.cpp gxTextureStorageRetiredSince).
std::uint32_t storageSerial = 1, logFirst = 1;
struct Retired { std::uint32_t serial, at; };
std::vector<Retired> retired;
std::vector<std::uint32_t> pinsGone;  // storages a pin finds gone
bool keptScan = false;
unsigned jobsRun = 0;
// P38: a pinned storage given up on the drawing side right before the next replay job runs
// (after the game thread took the promise), and the command buffer reclaims.
std::uint32_t giveUpBeforeReplay = 0;
unsigned reclaims = 0;
bool heldBeforeGiveUp = false;
}  // namespace stub

extern "C" std::uint32_t osConvertVirtToPhys(const void* p) { return std::uint32_t(reinterpret_cast<std::uintptr_t>(p)); }
extern "C" void GPUCMD_GetBuffer(u32** buffer, u32* size, u32* offset) { *buffer = stub::buffer; *size = stub::size; *offset = stub::offset; }
extern "C" void GPUCMD_AddRawCommands(const u32* words, u32 count) {
    std::memcpy(stub::buffer + stub::offset, words, count * sizeof(u32));
    stub::offset += count;
}
extern "C" void OSReport(const char*, ...) {}
// libctru's main stack bounds (hudchange's stack test; not used by the periodic tape).
extern "C" char* fake_heap_start;
char* fake_heap_start = nullptr;
extern "C" u32 __stacksize__;
u32 __stacksize__ = 0;
// Citro3D, used by the hudchange verify mode's normalised context (off here).
enum { GPU_VERTEX_SHADER = 0, GPU_RGBA8 = 0 };
float C3D_FVUnif[2][96][4];
struct C3D_TexEnv {};
C3D_TexEnv texEnvs[6];
C3D_TexEnv* C3D_GetTexEnv(int stage) { return &texEnvs[stage]; }
void C3D_TexEnvInit(C3D_TexEnv*) {}
struct C3D_Tex { void* data; u32 size; };
bool C3D_TexInit(C3D_Tex*, int, int, int) { return false; }
void C3D_TexBind(int, C3D_Tex*) {}
struct OSThread {};
OSThread gameThread;
OSThread* OSGetCurrentThread() { return &gameThread; }

namespace dusk::native {
using FramebufferHandle = std::uint32_t;
FramebufferHandle target = 1;
FramebufferHandle activeFramebuffer() { return target; }
OSThread* platformGpuOwner() { return &gameThread; }
namespace gx {
struct TargetExtent { std::uint32_t width, height; };
TargetExtent currentTargetExtent{400, 240};
struct Registers {
    std::bitset<256> bpValid;
    std::array<u32, 256> bp{};
    std::bitset<0x1058> xfValid;
    std::array<u32, 0x1058> xf{};
    u32 bpMask = 0xffffff;
};
// P37: the pass's bank words (hudBankBegin/End/Replay). The stub bank changes only through the
// pass: a recording lists one word per draw, a replay applies the list of its own recording.
using CommandRegisters = Registers;
struct BankWord { std::uint16_t kind, index; std::uint32_t value; };
struct CommandStream {
    Registers bank;
    std::bitset<0x1058>* tracking = nullptr;
    unsigned applied = 0, appliedWords = 0;
    bool finish() { return stub::finishOk; }
    const Registers& registers() const { return bank; }
    std::bitset<0x1058>* trackXfWrites(std::bitset<0x1058>* written, bool clear = true) {
        auto* previous = tracking; tracking = written; if (written && clear) written->reset(); return previous;
    }
    unsigned collectChanges(const Registers&, std::span<BankWord> out, bool& ok, const std::bitset<0x1058>* = nullptr) const {
        ok = !out.empty(); if (ok) out[0] = {0, 0, 1}; return ok ? 1 : 0;
    }
    bool applyChanges(std::span<const BankWord> words) { ++applied; appliedWords += unsigned(words.size()); return true; }
} stream;
CommandStream* commandStream() { return &stream; }
stub::Cache* staticCompactCache() { return &stub::cache; }
// C5 (hudchange's key, off here): the bank key and the texture registration serial.
std::uint64_t screenBankKey(const Registers&) { return 0; }
std::uint64_t textureRegistrationSerial() { return 1; }
}  // namespace gx
std::uint32_t gxTextureStorageSerial = 1, gxCopySerial = 1, gxPicaStateSerial = 0;
bool gxTextureStorageRetiredSince(std::uint32_t serial, void (*visit)(const void*, void*), void* context) {
    if (serial < stub::logFirst) return false;
    for (const auto& r : stub::retired)
        if (r.serial > serial) visit(reinterpret_cast<const void*>(std::uintptr_t(r.at)), context);
    return true;
}
std::uint32_t residentIndexEpoch() { return stub::indexEpoch; }
const void* gxTapeGeometryMemory(std::size_t& bytes) { bytes = 0x10000; return reinterpret_cast<const void*>(std::uintptr_t(0x1000000)); }
const void* gxScreenGeometryMemory(std::size_t& bytes) { bytes = 0x10000; return reinterpret_cast<const void*>(std::uintptr_t(0x2000000)); }
bool beginGxTapeGeometry() { return stub::geometryBegins; }
std::size_t gxTapeGeometryLastUsed() { return 0; }
void invalidatePicaCommandState() {}
// P19/C5: the blend constant at a recording's start (gx_pica.cpp).
void resetPicaBlendConstant() {}
bool endGxTapeGeometry() { return !stub::geometryOverflow; }
void platformHoldGpuChunks(bool) {}
std::uint32_t platformGpuSpanSerial() { return stub::spanSerial; }
void platformMarkGpuRawDraws() {}
void gpuCanaryHudTapeList() {}
bool gpuCanaryHudTapeRefused() { return false; }
bool tapeContextUsable() { return true; }
void tapeMarkContextChanged() {}
unsigned registerGxNamedProfile(const char*) { return 0; }
struct GxNamedProfileScope { explicit GxNamedProfileScope(unsigned) {} };
namespace features {
// hudChange (the key-driven HUD tape) and secondPainter ship off; this test covers the periodic tape.
enum class Id { keptWork, screenKeep, hudChange, secondPainter };
bool keep = false;
bool on(Id id) { return id == Id::screenKeep ? keep : id == Id::keptWork ? stub::keptScan : false; }
}  // namespace features
namespace kept {
inline bool floorEnabled = true, notesEnabled = true, verify = false;
void configureKeptWork();
}  // namespace kept
void findImageSlots(TapeImageList& images) { for (unsigned n = 0; n < images.count; ++n) images.slot[n] = -1; }
bool pinTapeImages(const TapeImageList& images) {
    for (const auto at : stub::pinsGone) if (images.mayRead(at)) return false;
    return true;
}
void gxTextureTouchSlot(std::int16_t, const void*) {}
void (*gxTexturePinGiveUpHook)(const void* texture, const void* spare) = nullptr;
bool (*gxTexturePinHeldHook)(const void* data) = nullptr;
bool platformEnsureGpuWords(std::uint32_t words) {
    if (stub::size >= stub::offset && stub::size - stub::offset >= words) return true;
    if (words > stub::bufferWords) return false;
    stub::offset = 0; stub::size = stub::bufferWords; ++stub::reclaims;
    return true;
}
// A pinned storage given up (gx_texture_pica.cpp retire): the storage serial and log, then the hook.
void giveUpPinned(std::uint32_t at) {
    ++gxTextureStorageSerial;
    stub::retired.push_back({gxTextureStorageSerial, at});
    if (gxTexturePinGiveUpHook) gxTexturePinGiveUpHook(reinterpret_cast<const void*>(std::uintptr_t(at)), nullptr);
}
enum GxJob : unsigned { gxJobHudTape = 7 };
void runHudTapeJob(const void* arguments, std::size_t bytes);
bool queueGxJob(unsigned kind, const void* arguments, std::size_t bytes) {
    if (kind != gxJobHudTape) return false;
    ++stub::jobsRun;
    if (stub::giveUpBeforeReplay && *static_cast<const std::uint32_t*>(arguments) == 1) {  // jobReplay
        const auto at = stub::giveUpBeforeReplay;
        stub::giveUpBeforeReplay = 0;
        stub::heldBeforeGiveUp = gxTexturePinHeldHook && gxTexturePinHeldHook(reinterpret_cast<const void*>(std::uintptr_t(at)));
        giveUpPinned(at);
    }
    runHudTapeJob(arguments, bytes);  // a synchronous worker: the job runs in its place in the queue
    return true;
}
void syncGxWorker() {}
bool nativeRunsDeferred() { return stub::deferred; }
}  // namespace dusk::native

#include "hud_tape_extracted.inc"

namespace {
using namespace dusk::native;
struct Random {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return unsigned(next() % n); }
};

int failures = 0;
void fail(const char* what, std::uint64_t seed, unsigned picture, long long a, long long b) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE I-HUD-4 %s seed=%llu picture=%u values=%lld %lld\n", what,
                    static_cast<unsigned long long>(seed), picture, a, b);
}

// PICA register writes of a pass (screen_tape_scan.hpp): one header word and the value.
void put(std::vector<u32>& words, u32 reg, u32 value) { words.push_back(value); words.push_back(0x000f0000u | reg); }

// The oracle's tape.
struct Model {
    bool valid = false;
    std::uint64_t picture = 0;
    std::vector<u32> words;
    std::uint32_t storageSerial = 0, indexEpoch = 0, cacheEpoch = 0;
    FramebufferHandle target = 0;
    gx::TargetExtent extent{};
    TapeImageList images{};
    bool imagesKnown = false, ownGeometry = false;
};

struct Counts {
    std::uint64_t recorded = 0, replayed = 0, refusedSpan = 0, refusedState = 0, refusedGeometry = 0, refusedSize = 0,
                  dropped = 0, queuedFailures = 0, pictures = 0, roomRefusals = 0, keptAcrossRetire = 0, keptAcrossPools = 0,
                  releaseDrops = 0, pinDrops = 0, frameBeginStorageDrops = 0, promised = 0, withdrawn = 0, unpromised = 0,
                  brokenPromises = 0, reclaimedReplays = 0, promisedReplays = 0, bankApplied = 0;
} total;

const std::uint32_t images[] = {0x18000000, 0x18010000, 0x18020000, 0x18030000, 0x18040000, 0x18050000, 0x18060000, 0x18070000};

// What the oracle says of the surroundings of a kept tape (sameSurroundings), with its updates.
bool surroundingsHold(Model& m) {
    if (m.target != target || std::memcmp(&m.extent, &gx::currentTargetExtent, sizeof m.extent)) return false;
    if (m.storageSerial != gxTextureStorageSerial) {
        if (!m.imagesKnown || m.storageSerial < stub::logFirst) return false;
        for (const auto& r : stub::retired) if (r.serial > m.storageSerial && m.images.mayRead(r.at)) return false;
        m.storageSerial = gxTextureStorageSerial;
        ++total.keptAcrossRetire;
    }
    if (m.indexEpoch != stub::indexEpoch || m.cacheEpoch != stub::cache.epoch) {
        if (!m.ownGeometry) return false;
        m.indexEpoch = stub::indexEpoch; m.cacheEpoch = stub::cache.epoch;
        ++total.keptAcrossPools;
    }
    return true;
}

void retire(std::uint32_t at) {
    ++gxTextureStorageSerial;
    stub::retired.push_back({gxTextureStorageSerial, at});
}

void runSeed(std::uint64_t seed) {
    Random r{seed * 0x2545f4914f6cdd1dull + 11};
    // Fresh state for the extracted code and the stubs.
    tape = Tape{}; tape.words = nullptr; recording = Recording{}; stats = HudTapeStatistics{};
    picture = 0; queuedRecording = false; queuedReplays = queuedRecordings = 0;
    publishedValid.store(false); publishedPicture.store(0);
    refusedBy = {}; pinsLost = pinsUnknown = pinsUnlisted = poolDrops = 0;
    promiseState.store(promiseNone); promiseBroken = false;
    promisesMade = promisesWithdrawn = promisesBroken = unpromisedRecordings = frameBeginStorageDrops = 0;
    gxTexturePinGiveUpHook = nullptr; gxTexturePinHeldHook = nullptr; stub::giveUpBeforeReplay = 0;
    stub::deferred = seed % 2 == 0;
    stub::keptScan = r.below(2) == 0;
    features::keep = r.below(3) != 0;
    const unsigned pictures = 2 + r.below(6);
    setHudTapePictures(pictures);
    Model m;
    std::uint64_t pic = 0;
    // P37: the picture of the last recording whose bank words the game thread collected.
    std::uint64_t lastCollected = ~0ull;
    unsigned expectApplied = 0;
    hudBankPicture = ~0u; hudBankOpen = false; gx::stream.applied = 0;
    const HudTapeStatistics before = hudTapeStatistics();
    std::uint64_t expectRecorded = 0, expectReplayed = 0, expectSpan = 0, expectState = 0, expectGeometry = 0, expectSize = 0,
                  expectQueuedFailures = 0, expectBroken = 0, expectPromises = 0, expectWithdrawn = 0, expectUnpromised = 0,
                  expectFrameBeginDrops = 0;
    for (unsigned step = 0; step < 600; ++step) {
        ++total.pictures;
        // ---- Between pictures: events the game makes ----
        stub::offset = 0;  // a new frame's command list
        stub::size = stub::bufferWords;
        stub::geometryBegins = true; stub::geometryOverflow = false; stub::finishOk = true;
        stub::pinsGone.clear();
        if (r.below(12) == 0) retire(images[r.below(8)]);
        if (r.below(14) == 0) retire(0x19000000 + 0x1000 * r.below(64));  // a storage no pass reads
        if (r.below(60) == 0) { stub::logFirst = gxTextureStorageSerial + 1; stub::retired.clear(); retire(0x19500000); }  // the log was cut
        if (r.below(40) == 0) ++target;
        if (r.below(40) == 0) gx::currentTargetExtent.width ^= 16;
        if (r.below(16) == 0) ++stub::indexEpoch;
        if (r.below(20) == 0) ++stub::cache.epoch;
        if (r.below(25) == 0) ++gxCopySerial;  // a copy outside the pass: no rule
        if (r.below(30) == 0) stub::pinsGone.push_back(images[r.below(8)]);
        // A released storage the tape may read (pinnedStorageReleased -> dropHudTapeReading).
        if (r.below(25) == 0) {
            const std::uint32_t at = r.below(2) ? images[r.below(8)] : 0x19800000u;
            const bool expectDrop = m.valid && (!m.imagesKnown || m.images.mayRead(at));
            const bool dropped = dropHudTapeReading(at);
            if (dropped != expectDrop) fail("dropHudTapeReading answer", seed, step, dropped, expectDrop);
            if (expectDrop) { m.valid = false; ++total.releaseDrops; }
        }
        // ---- Frame begin: pinHudTapeImages (screen_tape_ctru.cpp pinImages) ----
        {
            bool keepTape = m.valid;
            if (keepTape && (m.indexEpoch != stub::indexEpoch || m.cacheEpoch != stub::cache.epoch)) {
                if (!m.ownGeometry) keepTape = false;
                else { m.indexEpoch = stub::indexEpoch; m.cacheEpoch = stub::cache.epoch; ++total.keptAcrossPools; }
            }
            if (keepTape && features::keep && m.imagesKnown && !pinTapeImages(m.images)) keepTape = false;
            if (m.valid && !keepTape) { m.valid = false; ++total.pinDrops; }
            // P38: the retire log since the recording, then the promise.
            if (m.valid && features::keep && m.imagesKnown && m.storageSerial != gxTextureStorageSerial) {
                bool hit = m.storageSerial < stub::logFirst;
                for (const auto& r : stub::retired) if (r.serial > m.storageSerial && m.images.mayRead(r.at)) hit = true;
                if (hit) { m.valid = false; ++expectFrameBeginDrops; }
                else { m.storageSerial = gxTextureStorageSerial; ++total.keptAcrossRetire; }
            }
            pinHudTapeImages(features::keep);
            if (tape.valid != m.valid) fail("validity after the frame begin pins", seed, step, tape.valid, m.valid);
        }
        bool promised = m.valid && features::keep && m.imagesKnown && m.images.listed;
        expectPromises += promised;
        if (promised != (promiseState.load() == promiseMade)) fail("promise at the frame begin", seed, step, promiseState.load(), promised);
        // ---- Between the frame begin and the pass: a pinned storage given up on the drawing side ----
        if (r.below(20) == 0) {
            const std::uint32_t at = images[r.below(8)];
            if (promised && m.images.mayRead(at)) { promised = false; ++expectWithdrawn; }
            giveUpPinned(at);
        }
        // After the decision, before the replay job (the texture cache had nothing else to give).
        const bool giveUpAfterTake = r.below(25) == 0;
        const std::uint32_t lateAt = images[r.below(8)];
        // ---- The pass ----
        ++pic;
        const bool noRoom = r.below(30) == 0;
        if (noRoom) stub::size = stub::offset + (m.valid ? u32(m.words.size()) : 0) + 100;  // less than the 16 Ki reserve
        int expect;
        bool expectRecord = false;
        if (m.valid && pic - m.picture < pictures) {
            if (stub::deferred && features::keep) {
                // P38: on the promise only, with the target and extent drawn to now.
                const bool sameTarget = m.target == target && !std::memcmp(&m.extent, &gx::currentTargetExtent, sizeof m.extent);
                if (promised && sameTarget) {
                    expect = 2;
                    if (giveUpAfterTake && m.images.mayRead(lateAt)) {
                        // Broken: the job reads the retire log again and refuses (and drops) the tape.
                        stub::giveUpBeforeReplay = lateAt;
                        m.valid = false; ++expectQueuedFailures; ++expectBroken;
                    } else {
                        if (giveUpAfterTake) stub::giveUpBeforeReplay = lateAt;  // another storage: not read
                        m.storageSerial = gxTextureStorageSerial + (giveUpAfterTake ? 1 : 0);
                        if (noRoom) ++total.reclaimedReplays;
                        ++expectReplayed; ++total.promisedReplays;
                    }
                } else {
                    ++expectUnpromised;
                    expect = 1; expectRecord = true;
                }
            } else if (stub::deferred) {
                // Queued, keep off: the game side trusts what was published; the drawing side checks.
                expect = 2;
                if (!surroundingsHold(m)) { m.valid = false; ++expectQueuedFailures; }
                else if (noRoom) { ++expectQueuedFailures; ++total.roomRefusals; }
                else ++expectReplayed;
            } else if (!surroundingsHold(m)) {
                m.valid = false;
                expect = 1; expectRecord = true;
            } else if (noRoom) {
                ++total.roomRefusals;
                expect = 1; expectRecord = true;
            } else {
                expect = 2; ++expectReplayed;
            }
        } else {
            expect = 1; expectRecord = true;
        }
        const bool geometryRefused = !stub::deferred && expectRecord && r.below(40) == 0;
        if (geometryRefused) { stub::geometryBegins = false; expect = 0; expectRecord = false; }
        if (expectRecord) m.valid = false;  // startRecording invalidates the tape
        const u32 offsetBefore = stub::offset;
        const unsigned reclaimsBefore = stub::reclaims;
        stub::heldBeforeGiveUp = false;
        const bool lateGiveUp = stub::giveUpBeforeReplay != 0;
        const int got = duskHudTapeBegin();
        if (stub::giveUpBeforeReplay) { stub::giveUpBeforeReplay = 0; fail("no replay job ran after the promise was taken", seed, step, got, 0); }
        if (lateGiveUp && m.images.mayRead(lateAt) != stub::heldBeforeGiveUp && expect == 2)
            fail("a storage of a taken promise is not held (gxTexturePinHeldHook)", seed, step, stub::heldBeforeGiveUp, 0);
        const u32 replayAt = stub::reclaims != reclaimsBefore ? 0 : offsetBefore;
        if (stub::deferred && got == 1 && !stub::geometryBegins) fail("queued recording with no geometry", seed, step, got, 0);
        if (got != expect) { fail("duskHudTapeBegin answer", seed, step, got, expect); return; }
        if (got == 2 && lastCollected == m.picture) ++expectApplied;
        if (gx::stream.applied != expectApplied) { fail("P37 bank words applied at a replay", seed, step, gx::stream.applied, expectApplied); return; }
        if (got == 2) {
            const bool ran = stub::offset != replayAt || stub::reclaims != reclaimsBefore;
            if (ran && (stub::offset - replayAt != m.words.size() ||
                        std::memcmp(stub::buffer + replayAt, m.words.data(), m.words.size() * sizeof(u32))))
                fail("a replay did not send exactly the recorded words", seed, step, stub::offset - replayAt, long(m.words.size()));
            if (stub::deferred && !m.valid && ran) fail("a queued replay ran after its surroundings changed", seed, step, 0, 0);
        } else {
            // Draw the pass: texture writes, buffers, draws; sometimes an event inside it.
            std::vector<u32> words;
            TapeImageList seen{};
            bool jump = false, outside = false;
            const unsigned draws = 1 + r.below(6);
            const bool huge = r.below(50) == 0;
            for (unsigned d = 0; d < draws; ++d) {
                const std::uint32_t image = images[r.below(8)];
                put(words, tapeRegTexture0 + (d % 3 == 1 ? 0x10 : d % 3 == 2 ? 0x18 : 0), image >> 3);
                seen.add(image);
                const bool here = r.below(20) != 0;
                const std::uint32_t base = here ? (r.below(2) ? 0x1000000u : 0x2000000u) : 0x3000000u;
                if (!here) outside = true;
                put(words, tapeRegBufferBase, base >> 3);
                put(words, tapeRegBuffer0Offset, 0x100 * r.below(16));
                put(words, tapeRegDrawArrays, 1);
            }
            if (r.below(40) == 0) { put(words, tapeRegCommandBuffers, 0); jump = true; }
            if (huge) words.resize(41 * 1024, 0);
            if (words.size() % 2) words.push_back(0);
            const bool spanMoves = r.below(30) == 0, copies = r.below(30) == 0, storage = r.below(30) == 0,
                       targetMoves = r.below(60) == 0, overflow = r.below(30) == 0, unflushed = !stub::deferred && r.below(60) == 0;
            std::memcpy(stub::buffer + stub::offset, words.data(), words.size() * sizeof(u32));
            stub::offset += u32(words.size());
            if (spanMoves) ++stub::spanSerial;
            if (copies) ++gxCopySerial;
            if (storage) retire(0x19400000 + r.below(8));
            if (targetMoves) ++target;
            if (overflow) stub::geometryOverflow = true;
            if (unflushed) stub::finishOk = false;
            duskHudTapeEnd();
            stub::finishOk = true;
            if (got == 1) lastCollected = unflushed ? ~0ull : pic;
            if (got == 1) {
                if (unflushed || spanMoves) ++expectSpan;
                else if (copies || storage || targetMoves) ++expectState;
                else if (overflow) ++expectGeometry;
                else if (words.size() > 40 * 1024) ++expectSize;
                else {
                    ++expectRecorded;
                    m.valid = true; m.picture = pic; m.words = words;
                    m.storageSerial = gxTextureStorageSerial; m.indexEpoch = stub::indexEpoch; m.cacheEpoch = stub::cache.epoch;
                    m.target = target; m.extent = gx::currentTargetExtent;
                    m.images = seen; m.imagesKnown = !jump; m.ownGeometry = !jump && !outside;
                }
            }
        }
        if (tape.valid != m.valid) { fail("tape validity after the pass", seed, step, tape.valid, m.valid); return; }
        if (m.valid && (tape.count != m.words.size() || std::memcmp(tape.words, m.words.data(), m.words.size() * sizeof(u32))))
            fail("kept words differ from the pass", seed, step, tape.count, long(m.words.size()));
        if (m.valid && (tape.imagesKnown != m.imagesKnown || tape.ownGeometry != m.ownGeometry))
            fail("kept tape's image or geometry notes", seed, step, tape.imagesKnown * 2 + tape.ownGeometry, m.imagesKnown * 2 + m.ownGeometry);
    }
    const auto after = hudTapeStatistics();
    if (after.recorded - before.recorded != expectRecorded) fail("recorded count", seed, 0, long(after.recorded - before.recorded), long(expectRecorded));
    if (after.replayed - before.replayed != expectReplayed) fail("replayed count", seed, 0, long(after.replayed - before.replayed), long(expectReplayed));
    if (after.refusedSpan - before.refusedSpan != expectSpan) fail("refused span count", seed, 0, long(after.refusedSpan - before.refusedSpan), long(expectSpan));
    if (after.refusedState - before.refusedState != expectState) fail("refused state count", seed, 0, long(after.refusedState - before.refusedState), long(expectState));
    if (after.refusedGeometry - before.refusedGeometry != expectGeometry) fail("refused geometry count", seed, 0, long(after.refusedGeometry - before.refusedGeometry), long(expectGeometry));
    if (after.refusedSize - before.refusedSize != expectSize) fail("refused size count", seed, 0, long(after.refusedSize - before.refusedSize), long(expectSize));
    if (after.queuedReplayFailures - before.queuedReplayFailures != expectQueuedFailures)
        fail("queued replay failures", seed, 0, long(after.queuedReplayFailures - before.queuedReplayFailures), long(expectQueuedFailures));
    if (promisesBroken != expectBroken) fail("broken promises", seed, 0, long(promisesBroken), long(expectBroken));
    if (promisesMade != expectPromises) fail("promises made", seed, 0, long(promisesMade), long(expectPromises));
    if (stub::deferred && promisesWithdrawn < expectWithdrawn) fail("promises withdrawn", seed, 0, long(promisesWithdrawn), long(expectWithdrawn));
    if (unpromisedRecordings != expectUnpromised) fail("recordings without a promise", seed, 0, long(unpromisedRecordings), long(expectUnpromised));
    if (frameBeginStorageDrops != expectFrameBeginDrops) fail("frame-begin storage drops", seed, 0, long(frameBeginStorageDrops), long(expectFrameBeginDrops));
    // With keep, a queued picture without a HUD is a broken promise, nothing else.
    if (stub::deferred && features::keep && after.queuedReplayFailures - before.queuedReplayFailures != expectBroken)
        fail("a queued picture without a HUD that is not a broken promise", seed, 0, long(after.queuedReplayFailures - before.queuedReplayFailures), long(expectBroken));
    total.frameBeginStorageDrops += expectFrameBeginDrops; total.promised += expectPromises; total.withdrawn += expectWithdrawn;
    total.unpromised += expectUnpromised; total.brokenPromises += expectBroken; total.bankApplied += expectApplied;
    total.recorded += expectRecorded; total.replayed += expectReplayed; total.refusedSpan += expectSpan; total.refusedState += expectState;
    total.refusedGeometry += expectGeometry; total.refusedSize += expectSize; total.queuedFailures += expectQueuedFailures;
}
}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 200;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) runSeed(seed);
    if (!total.refusedSpan || !total.refusedState || !total.refusedGeometry || !total.refusedSize || !total.keptAcrossRetire ||
        !total.keptAcrossPools || !total.releaseDrops || !total.pinDrops || !total.queuedFailures || !total.roomRefusals ||
        !total.frameBeginStorageDrops || !total.withdrawn || !total.unpromised || !total.brokenPromises || !total.reclaimedReplays) {
        std::printf("COUNTEREXAMPLE I-HUD-4 the generator missed a rule (span %llu state %llu geometry %llu size %llu kept-retire %llu "
                    "kept-pools %llu release %llu pin %llu queued %llu room %llu frame-begin storage %llu withdrawn %llu unpromised %llu "
                    "broken %llu reclaimed %llu)\n",
                    (unsigned long long)total.refusedSpan, (unsigned long long)total.refusedState, (unsigned long long)total.refusedGeometry,
                    (unsigned long long)total.refusedSize, (unsigned long long)total.keptAcrossRetire, (unsigned long long)total.keptAcrossPools,
                    (unsigned long long)total.releaseDrops, (unsigned long long)total.pinDrops, (unsigned long long)total.queuedFailures,
                    (unsigned long long)total.roomRefusals, (unsigned long long)total.frameBeginStorageDrops, (unsigned long long)total.withdrawn,
                    (unsigned long long)total.unpromised, (unsigned long long)total.brokenPromises, (unsigned long long)total.reclaimedReplays);
        ++failures;
    }
    std::printf("I-HUD-4 HUD tape: %u seeds, %llu pictures (half queued): %llu recorded, %llu replayed with the recorded words, refused "
                "span %llu state %llu geometry %llu size %llu; kept across a retire %llu and a pool restart %llu; dropped by a release %llu, "
                "at the frame begin %llu; queued replays refused on the drawing side %llu, no room %llu; P38 (keep): %llu promises, "
                "%llu queued replays on one (%llu after a reclaim), %llu withdrawn, %llu recorded without one, %llu frame-begin storage drops, "
                "pictures without a HUD %llu, all broken promises (a storage given up after the promise was taken); P37 bank words "
                "applied at %llu replays; %d counterexamples\n",
                seeds, (unsigned long long)total.pictures, (unsigned long long)total.recorded, (unsigned long long)total.replayed,
                (unsigned long long)total.refusedSpan, (unsigned long long)total.refusedState, (unsigned long long)total.refusedGeometry,
                (unsigned long long)total.refusedSize, (unsigned long long)total.keptAcrossRetire, (unsigned long long)total.keptAcrossPools,
                (unsigned long long)total.releaseDrops, (unsigned long long)total.pinDrops, (unsigned long long)total.queuedFailures,
                (unsigned long long)total.roomRefusals, (unsigned long long)total.promised, (unsigned long long)total.promisedReplays,
                (unsigned long long)total.reclaimedReplays, (unsigned long long)total.withdrawn, (unsigned long long)total.unpromised,
                (unsigned long long)total.frameBeginStorageDrops, (unsigned long long)total.brokenPromises,
                (unsigned long long)total.bankApplied, failures);
    return failures ? 1 : 0;
}
