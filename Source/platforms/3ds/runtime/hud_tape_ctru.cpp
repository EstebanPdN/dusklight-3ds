#include "gx_worker_sync.hpp"
#include "hud_tape.hpp"
#include "gpu_canary.hpp"
#include "gpu_sync.hpp"
#include "gx_compact_cache.hpp"
#include "gx_framebuffer.hpp"
#include "gx_profile.hpp"
#include "gx_state_serial.hpp"
#include "gx_stream.hpp"
#include "gx_target_extent.hpp"
#include "tape_context.hpp"
#include "kept_work.hpp"
#include "perf_features.hpp"
#include "screen_tape.hpp"
#include "screen_tape_scan.hpp"
#include "../gx_geometry_pica.hpp"
#include "../gx_texture_pica.hpp"
#include <3ds.h>
#include <citro3d.h>
#include <dolphin/os.h>
#include <array>
#include <atomic>
#include <cstring>
#include <new>

namespace dusk::native {
namespace {
// Words kept from one pass. The in-game HUD is about 20,000; file select and
// the collection screens are several times that and stay out.
constexpr u32 storeWords=40*1024;
// Command words left for the rest of the frame after a replay
// (platformPrepareGpuDraw keeps 8192 before every draw).
constexpr u32 reserveWords=16*1024;

struct Tape {
    u32* words{};
    u32 count{};
    bool valid{};
    std::uint64_t picture{};           // the picture it was recorded in
    std::uint32_t storageSerial{};     // gxTextureStorageSerial at the recording
    std::uint32_t indexEpoch{},cacheEpoch{};
    gx::TargetExtent extent{};
    FramebufferHandle target{};
    // Alpha 26: what its words read (screen_tape_scan.hpp), noted when it was
    // kept: the images, whether all are known, and whether every buffer is in
    // the tape's or the retained screens' own vertex memory.
    TapeImageList images{};
    bool imagesKnown{},ownGeometry{};
} tape;
// Three since 2026-12-01 (was two): a recording costs the painter about
// 13 ms on the console (forge.test, D_SB10 and Faron Woods), so pictures
// alternated around 30 and 43 ms and a scene that fit in 33 ms between
// recordings still lost every other vsync. The HUD now follows the game at
// 10 Hz instead of 15. hud-tape.txt still selects 1 to 8.
// 4 since 2026-12-02 (3 since 2026-12-01, 2 before): a recording costs ~15 ms of
// painter; the room 084 menu return went 24.95 -> 27.72 FPS with 4.
unsigned picturesPerRecording=4;
std::uint64_t picture{};
// The recording in progress.
struct Recording {
    bool active{};
    std::uint64_t picture{};           // the picture it records
    u32* buffer{};u32 offset{};
    std::uint32_t spanSerial{},copySerial{},storageSerial{};
    FramebufferHandle target{};
} recording;
HudTapeStatistics stats{};
// Alpha 15 (gx-overlap.txt 2): the HUD pass while the painter's draws go to
// the second-core worker's queue (runs deferred through the 2D passes). The
// tape, the recording and `stats` are then the drawing side's state, moved
// with the queue like the copy of the register bank: the replay and both ends
// of a recording are jobs that the thread that draws runs in their place
// (runHudTapeJob). The game thread decides from its own picture count and
// from what the drawing side published when a tape became valid or was
// dropped; it never reads `tape` or `recording` without a sync.
std::atomic<bool> publishedValid{};
std::atomic<std::uint32_t> publishedPicture{};
// Game side: a recording was queued and its end is still to be queued.
bool queuedRecording{};
std::uint64_t queuedReplays{},queuedRecordings{};
// The words of the kept pass: allocated once on the game thread; a queued
// recording carries the pointer in its job.
u32* store{};
u32* gameStore(){if(!store)store=new(std::nothrow)u32[storeWords];return store;}
struct TapeJob {std::uint32_t kind{};std::uint32_t picture{};u32* words{};};
enum : std::uint32_t {jobReplay=1,jobRecordBegin,jobRecordEnd};

bool contextUsable(){return tapeContextUsable();}
void markContextChanged(){tapeMarkContextChanged();}
std::uint32_t cacheEpoch(){const auto* cache=gx::staticCompactCache();return cache?cache->epoch:0;}
// Drawing side from here to runHudTapeJob.
void setValid(bool valid){
    tape.valid=valid;
    if(valid)publishedPicture.store(std::uint32_t(tape.picture),std::memory_order_relaxed);
    publishedValid.store(valid,std::memory_order_release);
}
// Why a replay could not run (the report): storage given up that the tape may
// read, the texture log too short, a pool restarted that it may read, the
// target or extent changed, no room in the command buffer, no tape.
enum : unsigned {refusedImage,refusedLog,refusedPools,refusedTarget,refusedRoom,refusedNone,refusalCauses};
std::array<std::uint64_t,refusalCauses> refusedBy{};
// Alpha 26 image pins (pinHudTapeImages): tapes dropped at a frame begin for a
// storage gone, kept tapes with their images not known (not pinned), and
// recordings with more images than their list holds (only those listed pinned).
std::uint64_t pinsLost{},pinsUnknown{},pinsUnlisted{};
// Tapes dropped at a frame begin for a pool they may read restarting there.
std::uint64_t poolDrops{};
// Alpha 26: a texture storage given up anywhere or a pool restarted between
// the recording and its replay refused the replay, and a queued replay
// refused on the drawing side left the HUD out of that picture (story step
// 018 in the emulator: four in one cutscene). As the retained screens'
// recordings (screen_tape_ctru.cpp sameSurroundings), the tape is kept when
// none of the storages given up since is one its words read, and when its
// buffers are all in its own and the retained screens' vertex memory.
bool sameSurroundings(unsigned* cause=nullptr){
    if(tape.target!=activeFramebuffer()||std::memcmp(&tape.extent,&gx::currentTargetExtent,sizeof(tape.extent))){if(cause)*cause=refusedTarget;return false;}
    if(tape.storageSerial!=gxTextureStorageSerial){
        struct Visit {const TapeImageList* images;bool hit,overflow;} visit{&tape.images,false,false};
        const bool logged=tape.imagesKnown&&gxTextureStorageRetiredSince(tape.storageSerial,[](const void* data,void* context){
            auto& v=*static_cast<Visit*>(context);
            if(v.images->mayRead(osConvertVirtToPhys(data)))v.hit=true;
        },&visit);
        if(!logged||visit.hit){if(cause)*cause=visit.hit?refusedImage:refusedLog;return false;}
        tape.storageSerial=gxTextureStorageSerial;
    }
    if(tape.indexEpoch!=residentIndexEpoch()||tape.cacheEpoch!=cacheEpoch()){
        if(!tape.ownGeometry){if(cause)*cause=refusedPools;return false;}
        tape.indexEpoch=residentIndexEpoch();tape.cacheEpoch=cacheEpoch();
    }
    return true;
}
// The tape's vertex memory and the retained screens' (the screens a recorded
// pass replayed): the only buffers a kept tape may read across a pool event.
unsigned ownRegions(TapeRegion (&regions)[2]){
    unsigned n=0;
    for(const bool screens:{false,true}){
        std::size_t bytes{};
        const void* const memory=screens?gxScreenGeometryMemory(bytes):gxTapeGeometryMemory(bytes);
        if(!memory||!bytes)continue;
        const std::uint32_t first=osConvertVirtToPhys(memory);
        if(first)regions[n++]={first,first+std::uint32_t(bytes)};
    }
    return n;
}
void drop(){if(tape.valid){setValid(false);++stats.dropped;}}
// The words of the tape into the frame's command list. False: no room.
bool runTape(){
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(!buffer||size<offset||size-offset<tape.count+reserveWords){++refusedBy[refusedRoom];return false;}
    // A replay counts as a use of the images it reads (gxTextureTouchSlot).
    if(tape.imagesKnown)for(unsigned n=0;n<tape.images.count;++n)gxTextureTouchSlot(tape.images.slot[n],tape.images.data[n]);
    GPUCMD_AddRawCommands(tape.words,tape.count);
    platformMarkGpuRawDraws();
    gpuCanaryHudTapeList();
    markContextChanged();
    // Other draws ran on the PICA: shape replays must not continue across it.
    ++gxPicaStateSerial;
    ++stats.replayed;
    return true;
}
// 2: the tape ran. 0: it cannot run here (dropped when it never can again).
int replay(){
    unsigned cause=refusedNone;
    if(!sameSurroundings(&cause)){++refusedBy[cause];drop();return 0;}
    auto* stream=gx::commandStream();
    if(!stream||!stream->finish())return 0;
    return runTape()?2:0;
}
// A recording of the pass starts at the command list's current place.
bool startRecording(std::uint64_t forPicture){
    if(!beginGxTapeGeometry())return false;
    setValid(false);
    platformHoldGpuChunks(true);
    markContextChanged();
    recording.active=true;recording.picture=forPicture;
    u32 size{};GPUCMD_GetBuffer(&recording.buffer,&size,&recording.offset);
    recording.spanSerial=platformGpuSpanSerial();
    recording.copySerial=gxCopySerial;recording.storageSerial=gxTextureStorageSerial;recording.target=activeFramebuffer();
    return true;
}
// The recording owns every word being scanned. A reference scan can ignore
// unrelated register groups even when the HUD, vertex buffers or textures move.
TapeReferences hudReferences(const u32* words, u32 count, const TapeRegion* regions, unsigned regionCount) {
    static const unsigned timer = registerGxNamedProfile("hud.references");
    GxNamedProfileScope timing(timer);
    if (!features::on(features::Id::keptWork) || !kept::notesEnabled)
        return scanTapeReferences(words, count, regions, regionCount);

    auto refs = scanTapeReferences<true>(words, count, regions, regionCount);
    if (kept::verify) {
        const auto full = scanTapeReferences(words, count, regions, regionCount);
        static unsigned checks, mismatches;
        ++checks;
        if (!(refs == full)) {
            ++mismatches;
            refs = full;
        }
        if ((checks % 32) == 0 || mismatches)
            OSReport("Native HUD reference checks=%u mismatches=%u\n", checks, mismatches);
    }
    return refs;
}
// After the pass's last draw (flushed: the game thread's command stream had
// nothing pending; a job always comes after every draw issued before it).
void finishRecording(bool flushed){
    recording.active=false;
    // The list that carries this pass, kept or not: its state was sent whole.
    gpuCanaryHudTapeList();
    platformHoldGpuChunks(false);
    const bool geometry=endGxTapeGeometry();
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    // The words of this pass are one unbroken run of the frame's span.
    if(!flushed||buffer!=recording.buffer||offset<=recording.offset||platformGpuSpanSerial()!=recording.spanSerial){++stats.refusedSpan;return;}
    // A texture retired or re-housed, a copy or a target change in the pass.
    if(gxCopySerial!=recording.copySerial||gxTextureStorageSerial!=recording.storageSerial||activeFramebuffer()!=recording.target){++stats.refusedState;return;}
    if(!geometry){++stats.refusedGeometry;return;}
    const u32 count=offset-recording.offset;
    if(count>stats.largestWords)stats.largestWords=count;
    if(count>storeWords){++stats.refusedSize;return;}
    std::memcpy(tape.words,buffer+recording.offset,count*sizeof(u32));
    tape.count=count;tape.picture=recording.picture;tape.storageSerial=gxTextureStorageSerial;
    tape.indexEpoch=residentIndexEpoch();tape.cacheEpoch=cacheEpoch();
    tape.extent=gx::currentTargetExtent;tape.target=activeFramebuffer();
    TapeRegion regions[2]{};
    const unsigned regionCount=ownRegions(regions);
    const auto refs=hudReferences(tape.words,count,regions,regionCount);
    tape.images=refs.images;tape.imagesKnown=refs.imagesComplete;tape.ownGeometry=refs.buffersComplete&&refs.buffersInRegions;
    findImageSlots(tape.images);
    // Alpha 26: replayed in the next picture; pinned from here (this thread
    // draws), again at its frame begin (pinHudTapeImages), with keep.
    if(tape.imagesKnown&&features::on(features::Id::screenKeep))(void)pinTapeImages(tape.images);
    pinsUnlisted+=!tape.images.listed;
    setValid(true);++stats.recorded;
}
// Game side of the queued pass (duskHudTapeBegin while runs are deferred):
// 2 the replay is queued (skip the pass), 1 a recording is queued (draw the
// pass, then duskHudTapeEnd), 0 draw the pass (its draws are queued).
int queuedBegin(){
    ++picture;
    if(picturesPerRecording<2||gpuCanaryHudTapeRefused())return 0;
    if(publishedValid.load(std::memory_order_acquire)&&
       std::uint32_t(std::uint32_t(picture)-publishedPicture.load(std::memory_order_relaxed))<picturesPerRecording){
        const TapeJob job{jobReplay,std::uint32_t(picture),nullptr};
        if(!queueGxJob(gxJobHudTape,&job,sizeof(job)))return 0;
        ++queuedReplays;return 2;
    }
    const TapeJob job{jobRecordBegin,std::uint32_t(picture),gameStore()};
    if(!job.words||!queueGxJob(gxJobHudTape,&job,sizeof(job)))return 0;
    queuedRecording=true;++queuedRecordings;
    return 1;
}
}
void setHudTapePictures(unsigned pictures){
    picturesPerRecording=pictures<1?1:pictures>8?8:pictures;
    if(picturesPerRecording==1)setValid(false);
}
unsigned hudTapePictures(){return picturesPerRecording;}
void dropHudTape(){drop();}
void pinHudTapeImages(bool pin){
    if(!tape.valid)return;
    // The resident index pool and the resident compact vertex cache restart
    // only at a frame begin (gx_geometry_pica.cpp beginGxGeometryFrame): a
    // tape that may read them is dropped here, before the game thread
    // decides, rather than refused on the drawing side (the village in the
    // emulator: two pictures without the HUD in 1,300).
    if(tape.indexEpoch!=residentIndexEpoch()||tape.cacheEpoch!=cacheEpoch()){
        if(!tape.ownGeometry){drop();++poolDrops;return;}
        tape.indexEpoch=residentIndexEpoch();tape.cacheEpoch=cacheEpoch();
    }
    if(!pin)return;
    if(!tape.imagesKnown){++pinsUnknown;return;}
    if(!pinTapeImages(tape.images)){drop();++pinsLost;}
}
bool dropHudTapeReading(std::uint32_t at){
    if(!tape.valid||(tape.imagesKnown&&!tape.images.mayRead(at)))return false;
    drop();return true;
}
HudTapeStatistics hudTapeStatistics(){auto out=stats;out.words=tape.valid?tape.count:0;out.queuedReplays=queuedReplays;out.queuedRecordings=queuedRecordings;return out;}
void reportHudTape(){
    static std::uint64_t reported=~std::uint64_t(0);
    const std::uint64_t sum=stats.recorded+stats.replayed+stats.refusedSpan+stats.refusedState+stats.refusedGeometry+stats.refusedSize+stats.dropped+
        stats.queuedReplayFailures+queuedReplays+queuedRecordings;
    if(sum==reported)return;
    reported=sum;
    OSReport("Native HUD tape (%u pictures per recording): recorded=%llu replayed=%llu refused span=%llu state=%llu geometry=%llu size=%llu dropped=%llu words=%lu largest=%lu; "
        "queued (overlap) replays=%llu recordings=%llu replays refused on the drawing side=%llu\n",
        picturesPerRecording,stats.recorded,stats.replayed,stats.refusedSpan,stats.refusedState,stats.refusedGeometry,stats.refusedSize,stats.dropped,
        static_cast<unsigned long>(tape.valid?tape.count:0),static_cast<unsigned long>(stats.largestWords),
        static_cast<unsigned long long>(queuedReplays),static_cast<unsigned long long>(queuedRecordings),
        static_cast<unsigned long long>(stats.queuedReplayFailures));
    OSReport("Native HUD tape replays refused by image given up/log short/pools/target/room/none %llu/%llu/%llu/%llu/%llu/%llu; "
             "pins lost %llu, images not known %llu, more images than listed %llu, pool drops %llu\n",
        static_cast<unsigned long long>(refusedBy[refusedImage]),static_cast<unsigned long long>(refusedBy[refusedLog]),
        static_cast<unsigned long long>(refusedBy[refusedPools]),static_cast<unsigned long long>(refusedBy[refusedTarget]),
        static_cast<unsigned long long>(refusedBy[refusedRoom]),static_cast<unsigned long long>(refusedBy[refusedNone]),
        static_cast<unsigned long long>(pinsLost),static_cast<unsigned long long>(pinsUnknown),static_cast<unsigned long long>(pinsUnlisted),
        static_cast<unsigned long long>(poolDrops));
}
void kept::configureKeptWork() {
    char text[96]{};
    if (auto* file = std::fopen("sdmc:/3ds/DuskLight/kept.txt", "rb")) {
        (void)std::fread(text, 1, sizeof(text)-1, file);
        std::fclose(file);
    }
    floorEnabled = !std::strstr(text, "floor=0");
    notesEnabled = !std::strstr(text, "notes=0");
    verify = std::strstr(text, "verify") != nullptr;
    OSReport("Native shadow floor batching=%d HUD reference scan=%d verify=%d (features kept)\n",
             floorEnabled, notesEnabled, verify);
}
// gxJobHudTape (gx_worker_sync.hpp): run by the thread that draws, in the
// job's place in the queue (every draw issued before it is drawn).
void runHudTapeJob(const void* arguments,std::size_t bytes){
    TapeJob job;
    if(bytes!=sizeof(job))return;
    std::memcpy(&job,arguments,sizeof(job));
    if(job.kind==jobReplay){
        // The game thread skipped the pass: the tape is this picture's HUD.
        // Refused here (the surroundings changed after the game thread
        // looked, or no room): this picture has no HUD, the tape is dropped
        // and the next picture records. Counted in the report.
        unsigned cause=refusedNone;
        if(!tape.valid||!contextUsable()||!sameSurroundings(&cause)){++refusedBy[cause];drop();++stats.queuedReplayFailures;return;}
        if(!runTape())++stats.queuedReplayFailures;
    }else if(job.kind==jobRecordBegin){
        if(recording.active||!contextUsable())return;
        if(!tape.words)tape.words=job.words;
        if(tape.words)(void)startRecording(job.picture);
    }else if(job.kind==jobRecordEnd){
        if(recording.active)finishRecording(true);
    }
}
}

namespace dusk::native {
namespace {
// The pass with the GPU on this thread (the shared-state audit takes these
// two as barriers: syncGxWorker() is their first statement).
[[gnu::noinline]] int beginSynced(){
    // The pass starts behind everything queued for the second-core worker,
    // and ends (below) with every shape issued inside it drawn: a recording
    // holds the whole pass (gx_worker_sync.hpp).
    syncGxWorker();
    ++picture;
    if(picturesPerRecording<2||recording.active||platformGpuOwner()!=OSGetCurrentThread()||gpuCanaryHudTapeRefused()||!contextUsable()||
       nativeRunsDeferred())return 0;
    if(tape.valid&&picture-tape.picture<picturesPerRecording){
        if(const int ran=replay())return ran;
    }
    // Record this pass.
    auto* stream=gx::commandStream();
    if(!stream||!stream->finish())return 0;
    if(!tape.words&&!(tape.words=gameStore()))return 0;
    return startRecording(picture)?1:0;
}
[[gnu::noinline]] void endSynced(){
    syncGxWorker();
    if(!recording.active)return;
    auto* stream=gx::commandStream();
    finishRecording(stream&&stream->finish());
}
}
}
using namespace dusk::native;
extern "C" int duskHudTapeBegin(void){
    // Alpha 15: the painter's draws go on to the worker's queue through the
    // 2D passes (gx-overlap.txt 2): the replay and the recording are jobs.
    if(nativeRunsDeferred()&&!queuedRecording)return queuedBegin();
    return beginSynced();
}
extern "C" void duskHudTapeEnd(void){
    if(queuedRecording){
        queuedRecording=false;
        const TapeJob job{jobRecordEnd,std::uint32_t(picture),nullptr};
        if(queueGxJob(gxJobHudTape,&job,sizeof(job)))return;
        // Not queued: after the sync in endSynced this thread is the
        // drawing side and ends the recording itself.
    }
    endSynced();
}
