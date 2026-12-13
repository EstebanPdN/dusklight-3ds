#include "gx_worker_sync.hpp"
#include "hud_tape.hpp"
#include "hud_change.hpp"
#include "gpu_canary.hpp"
#include "gpu_sync.hpp"
#include "gx_compact_cache.hpp"
#include "gx_framebuffer.hpp"
#include "gx_profile.hpp"
#include "gx_state_serial.hpp"
#include "gx_commands.hpp"
#include "gx_state.hpp"
#include "gx_stream.hpp"
#include "gx_target_extent.hpp"
#include "tape_context.hpp"
#include "kept_work.hpp"
#include "perf_features.hpp"
#include "screen_tape.hpp"
#include "screen_tape_scan.hpp"
#include "../gx_geometry_pica.hpp"
#include "../gx_pica.hpp"
#include "../gx_texture_pica.hpp"
#include <3ds.h>
#include <citro3d.h>
#include <dolphin/os.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cstdlib>
#include <cstring>
#include <new>

extern "C" {
extern char* fake_heap_start; // libctru: the libc heap, after the main stack it carves from the start
extern u32 __stacksize__;
}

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
    // Alpha 32 (item wheel freeze): the physical range of the retained
    // screens' vertex memory its draws may read (empty: none). A pass that
    // replayed a retained screen keeps that screen's words, which name the
    // screen's vertices by address (hudTapeScreenRewrite).
    std::uint32_t screenFirst{},screenEnd{};
} tape;
// Drawing side: the kept tape's words went into this frame's command list
// (runTape); cleared at the frame begin (pinHudTapeImages, worker idle).
bool sentThisFrame{};
// Report: retained screens written elsewhere (the tape ran in this frame and
// may read their old vertices) and tapes dropped before a screen was written
// over in place (hudTapeScreenRewrite).
std::uint64_t screenRewritesMoved{},screenRewriteDrops{};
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
    bool normalize{};                  // hudchange verify: started from a normalised context, its sum is published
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
// P38 (hud_change.hpp queuedReplayPromised): the promise for this picture,
// made at the frame begin (pinHudTapeImages: game thread, worker idle after
// the frame-end sync). `promise` is the game thread's alone (made there, read
// by queuedBegin); the replay job carries the promised picture to the drawing
// side. Only the state is shared: it goes made -> taken (the game thread
// queued a replay on it) or made -> withdrawn (the drawing side gave up a
// storage the tape reads, or dropped the tape, first): one atomic exchange
// each, so exactly one of the two wins.
enum : std::uint32_t {promiseNone,promiseMade,promiseTaken,promiseWithdrawn};
std::atomic<std::uint32_t> promiseState{};
struct Promise {std::uint32_t picture{};FramebufferHandle target{};gx::TargetExtent extent{};} promise{};
// Drawing side: a storage the tape reads was given up after the promise was
// taken (the texture cache had nothing else to give): the replay job checks
// the retire log again and is refused.
bool promiseBroken{};
// Report: promises made, withdrawn, broken (a queued replay refused on one:
// that picture had no HUD), replays the rule allowed but no promise covered
// (the pass was drawn and recorded instead), tapes dropped at the frame begin
// for a storage given up since their recording.
std::uint64_t promisesMade{},promisesWithdrawn{},promisesBroken{},unpromisedRecordings{},frameBeginStorageDrops{};
// Game side: a recording was queued and its end is still to be queued.
bool queuedRecording{};
// Game side: the picture of the tape a queued replay was decided on.
std::uint32_t queuedReplayPicture{};
// Game side: the picture of the tape a synced replay ran (read in beginSynced,
// behind its sync, so the game thread never reads `tape` outside one).
std::uint32_t syncedReplayPicture{};
// P37: the register bank words the pass changes. A replay used to leave the
// game thread's bank as it was before the pass, where a drawn pass leaves its
// own state: the passes after it (2D translucent list, 2D particles) and the
// retained screens' bank keys (screen_tape.hpp, P42) then started from
// another bank than in a drawn picture. The game thread collects the words
// at each recording (CommandProcessor::collectChanges, XF writes tracked so
// a word written with the value it held is listed too) and applies them to
// its bank at each replay of that recording (synced and queued alike; the
// queued worker's copy follows through the bank log). Cost: a recording
// copies the bank (~19 KiB) and compares it once; a replay applies the list
// (a few hundred words).
constexpr unsigned hudBankCapacity=2048;
gx::CommandRegisters* hudBankBefore{};
gx::BankWord* hudBankWords{};
unsigned hudBankCount{};
std::uint32_t hudBankPicture{~0u},hudBankOpenPicture{};
bool hudBankOpen{};
std::bitset<0x1058> hudXfWritten{};
std::bitset<0x1058>* hudXfOuter{};
std::uint64_t hudBankCollected{},hudBankApplied{},hudBankFailed{},hudBankWordsApplied{};
std::uint64_t queuedReplays{},queuedRecordings{};
// The words of the kept pass: allocated once on the game thread; a queued
// recording carries the pointer in its job.
u32* store{};
u32* gameStore(){if(!store)store=new(std::nothrow)u32[storeWords];return store;}
struct TapeJob {std::uint32_t kind{};std::uint32_t picture{};u32* words{};std::uint32_t normalize{};std::uint32_t promised{};std::uint32_t promisedPicture{};};
// hudchange (hud_tape.hpp): the game thread's decision for the pass about to
// begin. 0 the periodic tape, 1 record, 2 replay the tape recorded in picture
// keyedPicture if it is still the kept one (a recording otherwise).
int keyedDecision{};std::uint32_t keyedPicture{};
// C5 (I-HUD-17), verify mode: the key's picture of a recording made instead of
// a replay (~0u: none this picture), and whether that replay would have run
// (the key's tape still held: published and promised, or valid in its
// surroundings), decided where the replay would have been.
std::uint32_t verifyCheckPicture{~0u};bool verifyTapeHeld{};
// hudchange verify mode: recordings start from a normalised context and the
// drawing side publishes the sum of each one's words and vertices here, by
// picture (sum and kept first, then the picture with a release store). C5: a
// normalised recording that was not kept publishes kept=0 (hud_change.hpp
// resolveCheck: no tape, nothing to compare; it was counted late before).
bool keyedNormalize{};
// hud-change.txt verify with log: read at boot, before the drawing side runs.
bool hudChangeLogWords{};
struct SumSlot {std::atomic<std::uint32_t> picture{~0u},sum{},kept{};};
std::array<SumSlot,16> recordingSums{};
// Verify mode: state a recording sends whole but no pass sets starts equal in
// every recording (screen_tape_ctru.cpp normalizeContext does the same for the
// retained screens' verify mode).
void normalizeTapeContext(){
    std::memset(C3D_FVUnif[GPU_VERTEX_SHADER],0,sizeof(C3D_FVUnif[GPU_VERTEX_SHADER]));
    for(int stage=0;stage<6;++stage)C3D_TexEnvInit(C3D_GetTexEnv(stage));
    static C3D_Tex blank;static bool made;
    if(!made&&C3D_TexInit(&blank,8,8,GPU_RGBA8)){std::memset(blank.data,0,blank.size);made=true;}
    if(made)for(int unit=0;unit<3;++unit)C3D_TexBind(unit,&blank);
    invalidatePicaCommandState();
}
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
// The storages the tape reads, against the retire log since its recording (or
// its last check).
bool storageStill(unsigned* cause){
    if(tape.storageSerial==gxTextureStorageSerial)return true;
    struct Visit {const TapeImageList* images;bool hit,overflow;} visit{&tape.images,false,false};
    const bool logged=tape.imagesKnown&&gxTextureStorageRetiredSince(tape.storageSerial,[](const void* data,void* context){
        auto& v=*static_cast<Visit*>(context);
        if(v.images->mayRead(osConvertVirtToPhys(data)))v.hit=true;
    },&visit);
    if(!logged||visit.hit){if(cause)*cause=visit.hit?refusedImage:refusedLog;return false;}
    tape.storageSerial=gxTextureStorageSerial;
    return true;
}
// storageKept (P38): a replay on a promise nothing broke; its storages were
// checked and pinned at the frame begin and none was given up since, so the
// storages retired since are others.
bool sameSurroundings(unsigned* cause=nullptr,bool storageKept=false){
    if(tape.target!=activeFramebuffer()||std::memcmp(&tape.extent,&gx::currentTargetExtent,sizeof(tape.extent))){if(cause)*cause=refusedTarget;return false;}
    if(storageKept)tape.storageSerial=gxTextureStorageSerial;
    else if(!storageStill(cause))return false;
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
// P38: a promise not taken yet is withdrawn (the game thread then draws the pass).
void withdrawPromise(){
    std::uint32_t made=promiseMade;
    if(promiseState.compare_exchange_strong(made,promiseWithdrawn,std::memory_order_acq_rel))++promisesWithdrawn;
    else if(made==promiseTaken)promiseBroken=true;
}
void drop(){if(tape.valid){withdrawPromise();setValid(false);++stats.dropped;}}
// gxTexturePinGiveUpHook (drawing side): a pinned storage given up.
void pinGivenUp(const void* texture,const void* spare){
    if(!tape.valid)return;
    for(const void* data:{texture,spare})
        if(data&&(!tape.imagesKnown||tape.images.mayRead(osConvertVirtToPhys(data))))withdrawPromise();
}
// gxTexturePinHeldHook (drawing side): a storage a taken promise covers.
bool pinHeld(const void* data){
    return data&&promiseState.load(std::memory_order_acquire)==promiseTaken&&tape.valid&&
           (!tape.imagesKnown||tape.images.mayRead(osConvertVirtToPhys(data)));
}
// The words of the tape into the frame's command list. False: no room
// (reclaim, P38: a queued replay on a promise reclaims the arena first).
bool runTape(bool reclaim=false){
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(!buffer||size<offset||size-offset<tape.count+reserveWords){
        if(!reclaim||!platformEnsureGpuWords(tape.count+reserveWords)){++refusedBy[refusedRoom];return false;}
    }
    // A replay counts as a use of the images it reads (gxTextureTouchSlot).
    if(tape.imagesKnown)for(unsigned n=0;n<tape.images.count;++n)gxTextureTouchSlot(tape.images.slot[n],tape.images.data[n]);
    GPUCMD_AddRawCommands(tape.words,tape.count);
    sentThisFrame=true;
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
bool startRecording(std::uint64_t forPicture,bool normalize){
    if(!beginGxTapeGeometry())return false;
    setValid(false);
    platformHoldGpuChunks(true);
    if(normalize)normalizeTapeContext();
    // P19 for the HUD tape (C5, I-HUD-17): the blend constant no 2D draw reads
    // starts every recording at zero, so the whole effect group its first draw
    // sends does not carry the last faded actor's opacity (register 0x103).
    resetPicaBlendConstant();
    markContextChanged();
    recording.active=true;recording.picture=forPicture;recording.normalize=normalize;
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
// hudchange verify (drawing side). The PICA register of each word of a
// command run: a parameter, a header (register, byte mask, count of further
// parameters, consecutive flag), those parameters, padded to an even count.
// The vertex buffer places (attribute buffer base 0x200, their offsets
// 0x203 + 3n, the index buffer 0x227) differ between two recordings of one
// picture when a retained screen in the pass replays from its own buffer in
// one and records anew in the other: they are left out of the sum, and the
// vertices of the pass's own buffer are summed instead.
bool vertexPlace(std::uint32_t reg){return reg==0x200||reg==0x227||(reg>=0x203&&reg<=0x224&&(reg-0x203)%3==0);}
template<typename Word> void forEachWord(const u32* run,u32 count,Word&& word){
    for(u32 i=0;i+1<count;){
        const u32 header=run[i+1];
        const std::uint32_t reg=header&0xffff,extra=(header>>20)&0xff;const bool consecutive=header>>31;
        const u32 span=(2+extra+1)&~1u;
        for(u32 k=0;k<span&&i+k<count;++k){
            const u32 parameter=k==0?0:k-1;
            const bool isHeader=k==1,padding=k>1+extra;
            word(i+k,isHeader||padding?0xffffffffu:reg+(consecutive?parameter:0),isHeader);
        }
        i+=span;
    }
}
// The last normalised recording's words (log mode), for the first difference.
u32* verifyWords{};u32 verifyCount{};std::uint32_t verifyPicture{~0u};
void publishVerifySum(u32 count){
    hudchange::Sum sum;
    auto mix=[&](u32 w){hudchange::mixWord(sum,w);};
    mix(count);
    forEachWord(tape.words,count,[&](u32 at,std::uint32_t reg,bool){mix(vertexPlace(reg)?0x5eedu:tape.words[at]);});
    std::size_t budget{};const auto* memory=static_cast<const u32*>(gxTapeGeometryMemory(budget));
    if(memory){const std::size_t n=std::min(gxTapeGeometryLastUsed(),budget)/4;for(std::size_t i=0;i<n;++i)mix(memory[i]);}
    auto& slot=recordingSums[std::uint32_t(recording.picture)&15u];
    slot.sum.store(std::uint32_t(hudchange::finishSum(sum)),std::memory_order_relaxed);
    slot.kept.store(1,std::memory_order_relaxed);
    slot.picture.store(std::uint32_t(recording.picture),std::memory_order_release);
    if(!hudChangeLogWords)return;
    // Two recordings in a row: the register of the first word that differs.
    if(!verifyWords)verifyWords=new(std::nothrow)u32[storeWords];
    if(!verifyWords)return;
    if(verifyPicture+1==std::uint32_t(recording.picture)){
        u32 where=~0u;std::uint32_t whereReg=0;
        forEachWord(tape.words,std::min(count,verifyCount),[&](u32 at,std::uint32_t reg,bool){
            if(where==~0u&&!vertexPlace(reg)&&tape.words[at]!=verifyWords[at]){where=at;whereReg=reg;}});
        if(where==~0u&&count!=verifyCount){where=std::min(count,verifyCount);whereReg=0xfffffffeu;}
        if(where!=~0u){
            static std::array<std::uint32_t,24> seen;static unsigned reported;
            bool known=false;for(unsigned n=0;n<reported;++n)known|=seen[n]==whereReg;
            if(!known&&reported<seen.size()){
                seen[reported++]=whereReg;
                OSReport("Native HUD change verify words: picture %lu against %lu: words %lu/%lu, first difference at %lu register %03lx (%08lx/%08lx)\n",
                    static_cast<unsigned long>(recording.picture),static_cast<unsigned long>(verifyPicture),static_cast<unsigned long>(verifyCount),
                    static_cast<unsigned long>(count),static_cast<unsigned long>(where),static_cast<unsigned long>(whereReg),
                    static_cast<unsigned long>(where<verifyCount?verifyWords[where]:0),static_cast<unsigned long>(where<count?tape.words[where]:0));
            }
        }
    }
    std::memcpy(verifyWords,tape.words,count*sizeof(u32));verifyCount=count;verifyPicture=std::uint32_t(recording.picture);
}
// C5: a normalised recording refused or never started: no tape.
void publishVerifyNotKept(std::uint32_t forPicture){
    auto& slot=recordingSums[forPicture&15u];
    slot.sum.store(0,std::memory_order_relaxed);
    slot.kept.store(0,std::memory_order_relaxed);
    slot.picture.store(forPicture,std::memory_order_release);
}
// After the pass's last draw (flushed: the game thread's command stream had
// nothing pending; a job always comes after every draw issued before it).
void finishRecording(bool flushed){
    recording.active=false;
    // C5: verify mode learns of a refusal (hud_change.hpp resolveCheck).
    struct NotKept {bool on;std::uint32_t at;bool kept{};~NotKept(){if(on&&!kept)publishVerifyNotKept(at);}}
        notKept{recording.normalize,std::uint32_t(recording.picture)};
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
    // Alpha 32: where in the retained screens' vertex memory its draws may
    // read. Buffers not all known: the whole of it.
    tape.screenFirst=tape.screenEnd=0;
    {
        std::size_t bytes{};
        if(const void* const memory=gxScreenGeometryMemory(bytes);memory&&bytes){
            const std::uint32_t first=osConvertVirtToPhys(memory),end=first+std::uint32_t(bytes);
            if(first&&!refs.buffersComplete){tape.screenFirst=first;tape.screenEnd=end;}
            else if(first&&refs.draws){
                const std::uint32_t low=std::max(first,refs.lowestBuffer),high=std::min(end,refs.highestBuffer+1u);
                if(low<high){tape.screenFirst=low;tape.screenEnd=high;}
            }
        }
    }
    findImageSlots(tape.images);
    // Alpha 26: replayed in the next picture; pinned from here (this thread
    // draws), again at its frame begin (pinHudTapeImages), with keep.
    if(tape.imagesKnown&&features::on(features::Id::screenKeep))(void)pinTapeImages(tape.images);
    pinsUnlisted+=!tape.images.listed;
    setValid(true);++stats.recorded;
    notKept.kept=true;
    if(recording.normalize)publishVerifySum(count);
}
// Game side of the queued pass (duskHudTapeBegin while runs are deferred):
// 2 the replay is queued (skip the pass), 1 a recording is queued (draw the
// pass, then duskHudTapeEnd), 0 draw the pass (its draws are queued).
int queuedBegin(){
    ++picture;
    if(picturesPerRecording<2||gpuCanaryHudTapeRefused())return 0;
    const bool held=publishedValid.load(std::memory_order_acquire);
    const std::uint32_t heldPicture=publishedPicture.load(std::memory_order_relaxed);
    if(held&&(keyedDecision==2?heldPicture==keyedPicture:
              keyedDecision==0&&std::uint32_t(std::uint32_t(picture)-heldPicture)<picturesPerRecording)){
        // P38: with keep (pins), only on the drawing side's promise, taken
        // here; without one the pass is drawn and recorded (it has its HUD).
        // Keep off: the Alpha 25 rule (the drawing side may refuse).
        const bool keep=features::on(features::Id::screenKeep);
        std::uint32_t promisedPicture=0;
        bool replay=true;
        if(keep){
            const bool offered=promiseState.load(std::memory_order_acquire)==promiseMade;
            const bool sameTarget=promise.target==activeFramebuffer()&&!std::memcmp(&promise.extent,&gx::currentTargetExtent,sizeof(promise.extent));
            std::uint32_t made=promiseMade;
            replay=hudchange::queuedReplayPromised(offered,promise.picture,heldPicture,sameTarget)&&
                   promiseState.compare_exchange_strong(made,promiseTaken,std::memory_order_acq_rel);
            if(!replay)++unpromisedRecordings;
            promisedPicture=promise.picture;
        }
        if(replay){
            const TapeJob job{jobReplay,std::uint32_t(picture),nullptr,0,keep,promisedPicture};
            if(!queueGxJob(gxJobHudTape,&job,sizeof(job)))return 0;
            queuedReplayPicture=heldPicture;
            ++queuedReplays;return 2;
        }
    }
    // C5, verify mode: the replay this recording stands for would have run (the
    // test above for keyedDecision 2, the promise not taken).
    if(verifyCheckPicture!=~0u){
        const bool sameTarget=promise.target==activeFramebuffer()&&!std::memcmp(&promise.extent,&gx::currentTargetExtent,sizeof(promise.extent));
        verifyTapeHeld=held&&heldPicture==verifyCheckPicture&&
            (!features::on(features::Id::screenKeep)||
             hudchange::queuedReplayPromised(promiseState.load(std::memory_order_acquire)==promiseMade,promise.picture,heldPicture,sameTarget));
    }
    const TapeJob job{jobRecordBegin,std::uint32_t(picture),gameStore(),keyedNormalize};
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
std::uint32_t hudTapeCurrentPicture(){return std::uint32_t(picture);}
void dropHudTape(){drop();}
// Alpha 32, the item wheel freeze (console job ccc7dbd3, gpu-hang-01): with the
// ring open the meter leaves the HUD pass (d_meter2.cpp, 2DOpa instead of
// 2DOpaTop) and its retained screen was recorded again over its own vertices.
// The kept HUD tape still held that screen's older replay words and ran them
// in the same picture: 31 draws read the new vertex bytes as indices and the
// PICA stopped. Called by the retained screens just before a recording that
// would write over [at, at + bytes) of their vertex memory (drawing side:
// beginSynced after its sync, drawRecordingBegin). True: write in place (the
// tape, when it may read there, is dropped first). False: the tape's words
// already went into this frame's list and may read those vertices: the
// recording goes elsewhere and the old vertices stay as they are.
bool hudTapeScreenRewrite(std::size_t at,std::size_t bytes){
    if(tape.screenFirst>=tape.screenEnd)return true;
    std::size_t total{};
    const void* const memory=gxScreenGeometryMemory(total);
    if(!memory)return true;
    const std::uint32_t first=osConvertVirtToPhys(memory)+std::uint32_t(at),end=first+std::uint32_t(bytes);
    if(end<=tape.screenFirst||first>=tape.screenEnd)return true;
    if(sentThisFrame){++screenRewritesMoved;return false;}
    if(tape.valid){drop();++screenRewriteDrops;}
    return true;
}
void pinHudTapeImages(bool pin){
    sentThisFrame=false;
    promiseState.store(promiseNone,std::memory_order_relaxed);promiseBroken=false;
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
    if(!pinTapeImages(tape.images)){drop();++pinsLost;return;}
    // P38: a pin finds storage by its address, which a new image may have
    // taken since the recording: the retire log decides here, where a tape
    // that reads a storage given up is still recorded again in this picture.
    if(!storageStill(nullptr)){drop();++frameBeginStorageDrops;return;}
    // The promise (hud_change.hpp queuedReplayPromised): every storage the
    // tape reads checked and pinned (all of them listed).
    if(!tape.images.listed)return;
    gxTexturePinGiveUpHook=&pinGivenUp;gxTexturePinHeldHook=&pinHeld;
    promise={std::uint32_t(tape.picture),tape.target,tape.extent};++promisesMade;
    promiseState.store(promiseMade,std::memory_order_release);
}
bool dropHudTapeReading(std::uint32_t at){
    if(!tape.valid||(tape.imagesKnown&&!tape.images.mayRead(at)))return false;
    drop();return true;
}
HudTapeStatistics hudTapeStatistics(){auto out=stats;out.words=tape.valid?tape.count:0;out.queuedReplays=queuedReplays;out.queuedRecordings=queuedRecordings;return out;}
void reportHudTape(){
    hudchange::report();
    static std::uint64_t reported=~std::uint64_t(0);
    const std::uint64_t sum=stats.recorded+stats.replayed+stats.refusedSpan+stats.refusedState+stats.refusedGeometry+stats.refusedSize+stats.dropped+
        stats.queuedReplayFailures+queuedReplays+queuedRecordings;
    if(sum==reported)return;
    reported=sum;
    OSReport("Native HUD tape (%u pictures per recording): passes=%lu recorded=%llu replayed=%llu refused span=%llu state=%llu geometry=%llu size=%llu dropped=%llu words=%lu largest=%lu; "
        "queued (overlap) replays=%llu recordings=%llu replays refused on the drawing side=%llu\n",
        picturesPerRecording,static_cast<unsigned long>(picture),stats.recorded,stats.replayed,stats.refusedSpan,stats.refusedState,stats.refusedGeometry,stats.refusedSize,stats.dropped,
        static_cast<unsigned long>(tape.valid?tape.count:0),static_cast<unsigned long>(stats.largestWords),
        static_cast<unsigned long long>(queuedReplays),static_cast<unsigned long long>(queuedRecordings),
        static_cast<unsigned long long>(stats.queuedReplayFailures));
    OSReport("Native HUD tape replays refused by image given up/log short/pools/target/room/none %llu/%llu/%llu/%llu/%llu/%llu; "
             "pins lost %llu, images not known %llu, more images than listed %llu, pool drops %llu; promises (P38) made %llu withdrawn %llu "
             "broken %llu, recorded without one %llu, frame-begin storage drops %llu; bank words (P37) collected %llu applied %llu "
             "(%llu words) failed %llu\n",
        static_cast<unsigned long long>(refusedBy[refusedImage]),static_cast<unsigned long long>(refusedBy[refusedLog]),
        static_cast<unsigned long long>(refusedBy[refusedPools]),static_cast<unsigned long long>(refusedBy[refusedTarget]),
        static_cast<unsigned long long>(refusedBy[refusedRoom]),static_cast<unsigned long long>(refusedBy[refusedNone]),
        static_cast<unsigned long long>(pinsLost),static_cast<unsigned long long>(pinsUnknown),static_cast<unsigned long long>(pinsUnlisted),
        static_cast<unsigned long long>(poolDrops),static_cast<unsigned long long>(promisesMade),static_cast<unsigned long long>(promisesWithdrawn),
        static_cast<unsigned long long>(promisesBroken),static_cast<unsigned long long>(unpromisedRecordings),
        static_cast<unsigned long long>(frameBeginStorageDrops),static_cast<unsigned long long>(hudBankCollected),
        static_cast<unsigned long long>(hudBankApplied),static_cast<unsigned long long>(hudBankWordsApplied),
        static_cast<unsigned long long>(hudBankFailed));
    if(screenRewritesMoved||screenRewriteDrops)
        OSReport("Native HUD tape and retained screens (item wheel fix): screens written elsewhere %llu, tapes dropped before a screen rewrite %llu\n",
            static_cast<unsigned long long>(screenRewritesMoved),static_cast<unsigned long long>(screenRewriteDrops));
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
        // P38: on a promise (job.promised, keep on) nothing could refuse it
        // but a storage the tape reads given up after it was taken (the
        // texture cache had nothing else to give: promiseBroken) or a tape
        // longer than the arena: counted as broken promises.
        const bool promised=job.promised!=0;
        const bool kept=promised&&!promiseBroken&&tape.valid&&std::uint32_t(tape.picture)==job.promisedPicture;
        unsigned cause=refusedNone;
        if(!tape.valid||!contextUsable()||!sameSurroundings(&cause,kept)){++refusedBy[cause];drop();++stats.queuedReplayFailures;promisesBroken+=promised;return;}
        if(!runTape(promised)){++stats.queuedReplayFailures;promisesBroken+=promised;}
    }else if(job.kind==jobRecordBegin){
        // C5: a normalised recording the drawing side cannot start is not kept.
        const bool started=!recording.active&&contextUsable()&&(tape.words||(tape.words=job.words))&&
                           startRecording(job.picture,job.normalize!=0);
        if(!started&&job.normalize)publishVerifyNotKept(job.picture);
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
    if(keyedDecision==2?tape.valid&&std::uint32_t(tape.picture)==keyedPicture:
       keyedDecision==0&&tape.valid&&picture-tape.picture<picturesPerRecording){
        syncedReplayPicture=std::uint32_t(tape.picture);
        if(const int ran=replay())return ran;
    }
    // C5, verify mode: the replay this recording stands for would have run.
    if(verifyCheckPicture!=~0u)verifyTapeHeld=tape.valid&&std::uint32_t(tape.picture)==verifyCheckPicture&&sameSurroundings();
    // Record this pass.
    auto* stream=gx::commandStream();
    if(!stream||!stream->finish())return 0;
    if(!tape.words&&!(tape.words=gameStore()))return 0;
    return startRecording(picture,keyedNormalize)?1:0;
}
[[gnu::noinline]] void endSynced(){
    syncGxWorker();
    if(!recording.active)return;
    auto* stream=gx::commandStream();
    finishRecording(stream&&stream->finish());
}
}
}
namespace dusk::native {
namespace {
// P37 (game thread): see hudBankCapacity.
void hudBankBegin(){
    hudBankOpen=false;hudBankPicture=~0u;
    auto* stream=gx::commandStream();
    if(!stream||!stream->finish())return;
    if(!hudBankBefore)hudBankBefore=new(std::nothrow)gx::CommandRegisters;
    if(!hudBankWords)hudBankWords=new(std::nothrow)gx::BankWord[hudBankCapacity];
    if(!hudBankBefore||!hudBankWords)return;
    *hudBankBefore=stream->registers();
    hudXfOuter=stream->trackXfWrites(&hudXfWritten);
    hudBankOpen=true;hudBankOpenPicture=std::uint32_t(picture);
}
void hudBankEnd(){
    if(!hudBankOpen)return;
    hudBankOpen=false;
    auto* stream=gx::commandStream();
    if(!stream)return;
    const bool flushed=stream->finish();
    (void)stream->trackXfWrites(hudXfOuter,false);hudXfOuter=nullptr;
    bool ok=false;
    const unsigned count=flushed?stream->collectChanges(*hudBankBefore,{hudBankWords,hudBankCapacity},ok,&hudXfWritten):0;
    if(!ok){++hudBankFailed;return;}
    hudBankCount=count;hudBankPicture=hudBankOpenPicture;++hudBankCollected;
}
void hudBankReplay(std::uint32_t replayed){
    if(hudBankPicture!=replayed)return;
    auto* stream=gx::commandStream();
    if(!stream||!stream->finish()||!stream->applyChanges({hudBankWords,hudBankCount})){++hudBankFailed;return;}
    ++hudBankApplied;hudBankWordsApplied+=hudBankCount;
}
}
}
using namespace dusk::native;
extern "C" int duskHudTapeBegin(void){
    // Alpha 15: the painter's draws go on to the worker's queue through the
    // 2D passes (gx-overlap.txt 2): the replay and the recording are jobs.
    const bool queued=nativeRunsDeferred()&&!queuedRecording;
    const int result=queued?queuedBegin():beginSynced();
    // P37: the pass's bank words, collected at a recording, applied at a replay.
    if(result==1)hudBankBegin();
    else if(result==2)hudBankReplay(queued?queuedReplayPicture:syncedReplayPicture);
    return result;
}
extern "C" void duskHudTapeEnd(void){
    hudBankEnd();
    if(queuedRecording){
        queuedRecording=false;
        const TapeJob job{jobRecordEnd,std::uint32_t(picture),nullptr};
        if(queueGxJob(gxJobHudTape,&job,sizeof(job)))return;
        // Not queued: after the sync in endSynced this thread is the
        // drawing side and ends the recording itself.
    }
    endSynced();
}

// hudchange (hud_tape.hpp): the pass recorded when what it draws from changed.
// The decisions are hud_change.hpp's Core (tested on the host by
// tests/hud_change_property_test.cpp); this file adds the console's side: the
// GX modes, the switches, the statistics, the verify mode and the logs.
namespace dusk::native {
namespace {
using hudchange::Sum;using hudchange::mixWord;using hudchange::mixBytes;using hudchange::finishSum;
// Regions of one collection. The HUD of a field zone lists about 1,500 before
// they are merged (Alpha 25 report: 219 panes in the meter's screen, words by
// pane/material/TEV/texture 18,466/5,582/3,295/3,730).
constexpr unsigned regionCapacity=4096;
struct ChangeState {
    hudchange::Core core;
    // This picture.
    bool active{},verifying{};
    // Verify mode: recordings made instead of a replay (now) and the key's (kept).
    struct Pending {std::uint32_t now,kept;};
    std::array<Pending,8> pending{};unsigned pendingCount{};
    // Diagnostics (log): a copy of the listed bytes, the words and the
    // objects' sums when it was taken.
    std::uint8_t* snapshot{};bool snapshotValid{};std::uint32_t snapshotWords[64]{};unsigned snapshotWordCount{};
    std::uint64_t snapshotObjects[8]{},snapshotAmbient{};
    // C5: the parts of the ambient sum (log mode names the part that changed).
    hudchange::Surroundings surroundings{},snapshotSurroundings{};
} change;
const hudchange::Inputs& inputs(){return change.core.inputs;}
struct ChangeStatistics {
    std::uint64_t pictures{},replays{},recordChanged{},recordConfirm{},recordRefresh{},recordFirst{},recordLost{},recordVerify{},
        periodic{},pure{},impure{},drawnWithoutTape{},uncovered[hudchange::causeCount]{},verified{},verifyMismatches{},verifyLate{},
        regions{},bytes{},collections{},
        // C5: verify recordings not compared: the recording or the key's was
        // not kept (no tape), the key's tape was no longer held (the replay
        // would not have run: the pass is drawn then).
        verifyNotKept{},verifyNotHeld{};
} changeStats;
unsigned refreshPictures=150;bool verifyMode{},logChanges{},drawnWhenOff{};
// The main thread's stack (memory_peaks_ctru.cpp: libctru carves it from the
// start of the libc heap). Another thread's: the 32 KiB above its frame.
bool onStack(const void* data,std::size_t bytes){
    const auto at=reinterpret_cast<std::uintptr_t>(data);
    const auto frame=reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
    const std::uintptr_t top=reinterpret_cast<std::uintptr_t>(fake_heap_start),bottom=top-std::uintptr_t(__stacksize__);
    if(frame>=bottom&&frame<top)return at+bytes>bottom&&at<top;
    return at+bytes>frame&&at<frame+32*1024;
}
// What the pass draws from outside the listed bytes, the words and the objects
// (hud_change.hpp Surroundings): the GX mode words no pane sets (as the retained
// screens' measure takes them, J2DScreen.cpp nativeMeasureAmbient) and, since
// C5, the bank before the pass and the texture registration serial.
std::uint64_t ambientSum(){
    auto* stream=gx::commandStream();
    // A stream that cannot be flushed: a bank behind the draws issued; keyed on
    // nothing a later picture can equal (the pass is recorded).
    if(!stream||!stream->finish()){
        change.surroundings={0xdeadu,std::uint64_t(picture),0};
        return hudchange::surroundingsSum(change.surroundings);
    }
    const auto& r=stream->registers();
    change.surroundings={hudchange::gxModeSum(r),gx::screenBankKey(r),gx::textureRegistrationSerial()};
    return hudchange::surroundingsSum(change.surroundings);
}
bool allocateLists(){
    if(change.core.kept&&change.core.fresh)return true;
    auto* first=new(std::nothrow)HudChangeRegion[regionCapacity];auto* second=new(std::nothrow)HudChangeRegion[regionCapacity];
    if(!first||!second){delete[] first;delete[] second;return false;}
    change.core.attach(first,second,regionCapacity);
    return true;
}
// Verify mode: the sums of two recordings, once the drawing side published
// them (C5: or that one was not kept; hud_change.hpp resolveCheck).
hudchange::RecordingNote recordingNote(std::uint32_t at){
    auto& slot=recordingSums[at&15u];
    hudchange::RecordingNote note;
    note.seen=slot.picture.load(std::memory_order_acquire)==at;
    if(note.seen){note.kept=slot.kept.load(std::memory_order_relaxed)!=0;note.sum=slot.sum.load(std::memory_order_relaxed);}
    return note;
}
void checkPending(){
    unsigned kept=0;
    for(unsigned n=0;n<change.pendingCount;++n){
        const auto p=change.pending[n];
        switch(hudchange::resolveCheck(recordingNote(p.now),recordingNote(p.kept),std::uint32_t(std::uint32_t(picture)-p.now))){
        case hudchange::Check::equal:++changeStats.verified;continue;
        case hudchange::Check::mismatch:
            ++changeStats.verified;++changeStats.verifyMismatches;
            if(changeStats.verifyMismatches<=16)OSReport("Native HUD change verify mismatch: picture %lu recorded against the key's recording of picture %lu\n",
                static_cast<unsigned long>(p.now),static_cast<unsigned long>(p.kept));
            continue;
        case hudchange::Check::notKept:++changeStats.verifyNotKept;continue;
        // A slot taken by a later recording, or a sum that never came.
        case hudchange::Check::late:++changeStats.verifyLate;continue;
        case hudchange::Check::waiting:break;
        }
        change.pending[kept++]=p;
    }
    change.pendingCount=kept;
}
// Log mode: a copy of the listed bytes (512 KiB at most), taken before a
// recorded draw and after it, so that a change between pictures and a change
// made by the draw itself (an impure draw) can be named to the word.
constexpr std::size_t snapshotCapacity=512*1024;
std::uint64_t objectSum(unsigned n){Sum s;mixBytes(s,inputs().objects[n].data,inputs().objects[n].bytes);return finishSum(s);}
void takeSnapshot(const HudChangeRegion* regions,unsigned count){
    change.snapshotValid=false;
    if(!change.snapshot)change.snapshot=static_cast<std::uint8_t*>(std::malloc(snapshotCapacity));
    if(!change.snapshot)return;
    std::size_t at=0;
    for(unsigned n=0;n<count;++n){
        if(at+regions[n].bytes>snapshotCapacity)return;
        std::memcpy(change.snapshot+at,regions[n].data,regions[n].bytes);at+=regions[n].bytes;
    }
    change.snapshotWordCount=std::min(inputs().wordCount,64u);
    std::memcpy(change.snapshotWords,inputs().words,change.snapshotWordCount*4);
    for(unsigned n=0;n<inputs().objectCount&&n<8;++n)change.snapshotObjects[n]=objectSum(n);
    change.snapshotAmbient=inputs().ambient;
    change.snapshotSurroundings=change.surroundings;
    change.snapshotValid=true;
}
// One line per place (region and word offset), 64 lines for each kind.
void logDifference(const char* kind,const HudChangeRegion* regions,unsigned count){
    static std::array<std::uint64_t,64> seen;static unsigned reported,lines[2];
    const unsigned which=kind[0]=='i';
    if(!change.snapshotValid||lines[which]>=64)return;
    auto report=[&](std::uint64_t place,const char* what,unsigned n,const void* at,std::uint32_t bytes,std::uint32_t first,std::uint32_t offset,std::uint32_t was,std::uint32_t now){
        for(unsigned k=0;k<reported;++k)if(seen[k]==place)return;
        if(reported<seen.size())seen[reported++]=place;
        ++lines[which];
        OSReport("Native HUD change %s: %s %u at %p (%lu bytes, first word %08lx) offset %lu: %08lx -> %08lx (picture %lu)\n",kind,what,n,at,
            static_cast<unsigned long>(bytes),static_cast<unsigned long>(first),static_cast<unsigned long>(offset),
            static_cast<unsigned long>(was),static_cast<unsigned long>(now),static_cast<unsigned long>(picture));
    };
    std::size_t at=0;
    for(unsigned n=0;n<count;++n){
        const auto* now=static_cast<const std::uint8_t*>(regions[n].data);const auto* was=change.snapshot+at;
        if(std::memcmp(now,was,regions[n].bytes)){
            std::uint32_t offset=0;while(offset<regions[n].bytes&&now[offset]==was[offset])++offset;
            offset&=~3u;
            std::uint32_t w0=0,w1=0,first=0;
            std::memcpy(&w0,was+offset,std::min<std::uint32_t>(4,regions[n].bytes-offset));
            std::memcpy(&w1,now+offset,std::min<std::uint32_t>(4,regions[n].bytes-offset));
            if(regions[n].bytes>=4)std::memcpy(&first,now,4);
            report((std::uint64_t(reinterpret_cast<std::uintptr_t>(now))<<20)^offset^(std::uint64_t(which)<<63),"region",n,now,regions[n].bytes,first,offset,w0,w1);
            return;
        }
        at+=regions[n].bytes;
    }
    for(unsigned n=0;n<change.snapshotWordCount&&n<inputs().wordCount;++n)if(inputs().words[n]!=change.snapshotWords[n]){
        report(0xf0000000ull+n+(std::uint64_t(which)<<63),"word",n,nullptr,0,0,0,change.snapshotWords[n],inputs().words[n]);return;}
    for(unsigned n=0;n<inputs().objectCount&&n<8;++n)if(objectSum(n)!=change.snapshotObjects[n]){
        report(0xf1000000ull+n+(std::uint64_t(which)<<63),"object",n,inputs().objects[n].data,inputs().objects[n].bytes,0,0,0,0);return;}
    if(inputs().ambient!=change.snapshotAmbient){
        // C5: which part (0 GX modes, 1 the bank, 2 the texture registrations).
        const auto& was=change.snapshotSurroundings;const auto& now=change.surroundings;
        const unsigned part=now.gxModes!=was.gxModes?0:now.bank!=was.bank?1:2;
        static const char* parts[]{"GX modes","GX bank","texture registrations"};
        report(0xf2000000ull+part+(std::uint64_t(which)<<63),parts[part],0,nullptr,0,0,0,0,0);
    }
}
// The bytes each source collected in this collection, and its largest
// pieces (printed once, at the 300th collection).
struct SourceNote {const void* data;std::uint32_t bytes;unsigned source;};
std::array<std::uint64_t,hudchange::sourceCount> sourceBytes{};std::array<SourceNote,16> largest{};unsigned sourceReports{};
void noteSource(const void* data,std::size_t bytes){
    const unsigned from=hudchange::source<hudchange::sourceCount?hudchange::source:0;
    sourceBytes[from]+=bytes;
    unsigned smallest=0;
    for(unsigned n=1;n<largest.size();++n)if(largest[n].bytes<largest[smallest].bytes)smallest=n;
    if(bytes>largest[smallest].bytes)largest[smallest]={data,std::uint32_t(bytes),from};
}
void reportSources(unsigned regions,std::uint64_t merged){
    static const char* names[]{"measure","image","picture","entry"};
    OSReport("Native HUD change sources (collection %llu, %u regions, %llu bytes merged): measure %llu, image %llu, picture %llu, entry %llu bytes before merging\n",
        static_cast<unsigned long long>(changeStats.collections),regions,static_cast<unsigned long long>(merged),
        static_cast<unsigned long long>(sourceBytes[0]),static_cast<unsigned long long>(sourceBytes[1]),
        static_cast<unsigned long long>(sourceBytes[2]),static_cast<unsigned long long>(sourceBytes[3]));
    std::sort(largest.begin(),largest.end(),[](const SourceNote& l,const SourceNote& r){return l.bytes>r.bytes;});
    for(const auto& n:largest)if(n.bytes){
        std::uint32_t first=0;if(n.bytes>=4)std::memcpy(&first,n.data,4);
        OSReport("Native HUD change source: %s %p %lu bytes, first word %08lx\n",names[n.source],n.data,static_cast<unsigned long>(n.bytes),static_cast<unsigned long>(first));
    }
}
// The list a draw collected differs from the kept one: the first place.
void logListDifference(const HudChangeRegion* now,unsigned count,const HudChangeRegion* was,unsigned wasCount){
    static unsigned lines;
    if(lines>=32)return;
    unsigned n=0;
    while(n<count&&n<wasCount&&now[n].data==was[n].data&&now[n].bytes==was[n].bytes)++n;
    ++lines;
    OSReport("Native HUD change impure: the list changed at %u (kept %u regions, now %u): kept %p/%lu, now %p/%lu (picture %lu)\n",n,wasCount,count,
        n<wasCount?was[n].data:nullptr,static_cast<unsigned long>(n<wasCount?was[n].bytes:0),
        n<count?now[n].data:nullptr,static_cast<unsigned long>(n<count?now[n].bytes:0),static_cast<unsigned long>(picture));
}
}
namespace hudchange {
// The GX draws noteGxDraw saw outside a covered scope.
void takeGxDraws(){
    if(!uncoveredGxDraw)return;
    uncoveredGxDraw=false;
    if(!change.core.uncovered)++changeStats.uncovered[causeGxDraw];
    change.core.markUncovered();
}
void uncovered(unsigned cause){
    if(!coverage)return;
    if(!change.core.uncovered&&cause<causeCount)++changeStats.uncovered[cause];
    change.core.markUncovered();
}
unsigned source{};
void collect(const void* data,std::size_t bytes){
    if(!coverage||!data||!bytes||bytes>(1u<<20)||onStack(data,bytes))return;
    if(logChanges)noteSource(data,bytes);
    const bool wasOver=change.core.overflow;
    if(!change.core.collect(data,bytes)&&!wasOver)++changeStats.uncovered[causeOverflow];
}
// Only the game side touches this flag. A short message may leave a pre-talk
// recording young enough to replay, so force a fresh pass on the way out.
static bool afterLive{};
void livePicture(){
    ++picture;
    afterLive=true;
    change.core.forget();
    change.active=false;
    change.verifying=false;
    verifyCheckPicture=~0u;
    plainScreens=false;
}
bool begin(const std::uint32_t* words,unsigned count,const HudChangeRegion* objects,unsigned objectCount){
    const bool refresh=afterLive;
    afterLive=false;
    change.active=false;change.verifying=false;
    verifyCheckPicture=~0u;verifyTapeHeld=false;plainScreens=false;
    // The second painter makes the pass's GX calls on another thread: what
    // they read cannot be collected here.
    if(!features::on(features::Id::hudChange)||features::on(features::Id::secondPainter)||picturesPerRecording<2||!allocateLists()){
        change.core.forget();keyedNormalize=false;
        // hud-change.txt `drawn`: with the switch off (paint-ab.txt hudchange
        // and the STATS page's button), the pass is drawn in every picture,
        // as the game draws it: the same-frame comparison of the replays.
        keyedDecision=refresh||(drawnWhenOff&&!features::on(features::Id::hudChange))?1:0;
        return false;
    }
    static const unsigned keyProfile=registerGxNamedProfile("hud.change");
    GxNamedProfileScope timing(keyProfile);
    change.active=true;++changeStats.pictures;
    if(change.pendingCount)checkPending();
    keyedNormalize=verifyMode;
    const hudchange::Inputs in{words,count,objects,objectCount,ambientSum()};
    const auto d=change.core.begin(in,refreshPictures,verifyMode);
    keyedDecision=d.tape;
    auto& core=change.core;
    switch(d.cause){
    case Cause::periodic:++changeStats.periodic;return true;
    case Cause::replay:keyedPicture=d.keyPicture;return true;
    case Cause::verify:
        change.verifying=true;++changeStats.recordVerify;verifyCheckPicture=d.keyPicture;
        if(logChanges)takeSnapshot(core.kept,core.keptCount);
        return true;
    case Cause::refresh:++changeStats.recordRefresh;break;
    case Cause::first:++changeStats.recordFirst;break;
    case Cause::changed:++changeStats.recordChanged;if(logChanges)logDifference("between pictures",core.kept,core.keptCount);break;
    case Cause::confirm:++changeStats.recordConfirm;break;
    }
    // Before the draw: what it changes itself is named in end().
    if(logChanges)takeSnapshot(core.kept,core.keptCount);
    return true;
}
void startCollecting(int tapeResult){
    if(!change.active||tapeResult!=1)return;
    change.core.startCollecting(hudTapeCurrentPicture());
    uncoveredGxDraw=false;
    sourceBytes={};largest={};
    coverage=1;
    // C5: every recording of verify mode draws the retained screens in it plainly.
    plainScreens=verifyMode;
}
void stopCollecting(){coverage=0;plainScreens=false;takeGxDraws();}
bool replayKeyed(){return change.active&&keyedDecision==2;}
void end(int tapeResult){
    coverage=0;plainScreens=false;takeGxDraws();
    if(!change.active)return;
    change.active=false;
    if(tapeResult==2){
        if(keyedDecision==2)++changeStats.replays;
        change.core.end(tapeResult);
        return;
    }
    // The kept tape was dropped or refused on the way: the pass was drawn.
    if(keyedDecision==2)++changeStats.recordLost;
    auto& core=change.core;
    if(!core.collected){
        // Drawn without a recording: what it changed is not known.
        if(tapeResult==0)++changeStats.drawnWithoutTape;
        core.end(tapeResult);return;
    }
    static const unsigned keyProfile=registerGxNamedProfile("hud.change");
    GxNamedProfileScope timing(keyProfile);
    ++changeStats.collections;
    const std::uint32_t keyBefore=core.keyPicture;const unsigned keptBefore=core.keptCount;
    const auto e=core.end(tapeResult);
    // C5: compared only when the replay it stands for would have run; a full
    // list of checks loses this one (counted late: not compared).
    if(change.verifying){
        if(!verifyTapeHeld)++changeStats.verifyNotHeld;
        else if(change.pendingCount<change.pending.size())change.pending[change.pendingCount++]={core.recordedIn,keyBefore};
        else ++changeStats.verifyLate;
    }
    if(e.pure)++changeStats.pure;
    else{
        ++changeStats.impure;
        // The lists were swapped: the fresh one is now core.kept, the one
        // before it core.fresh.
        if(logChanges&&e.complete){
            if(e.sameList)logDifference("impure (in the draw)",core.kept,e.count);
            else logListDifference(core.kept,e.count,core.fresh,keptBefore);
        }
    }
    changeStats.regions=e.count;
    std::uint64_t bytes=0;for(unsigned n=0;n<e.count;++n)bytes+=core.kept[n].bytes;
    changeStats.bytes=bytes;
    if(logChanges)takeSnapshot(core.kept,e.count);
    if(logChanges&&(changeStats.collections==300||changeStats.collections==3000))reportSources(e.count,bytes);
}
void configure(const char* text){
    if(const char* at=std::strstr(text,"refresh=")){refreshPictures=unsigned(std::strtoul(at+8,nullptr,10));}
    verifyMode=std::strstr(text,"verify")!=nullptr;
    logChanges=std::strstr(text,"log")!=nullptr;
    hudChangeLogWords=verifyMode&&logChanges;
    drawnWhenOff=std::strstr(text,"drawn")!=nullptr;
    OSReport("Native HUD change: refresh every %u pictures%s%s%s (hud-change.txt)\n",refreshPictures,verifyMode?", verify":"",logChanges?", log":"",
             drawnWhenOff?", drawn in every picture while off":"");
}
void report(){
    const auto& s=changeStats;
    static std::uint64_t reported=~std::uint64_t(0);
    if(s.pictures==reported)return;
    reported=s.pictures;
    const auto u=[](std::uint64_t v){return static_cast<unsigned long long>(v);};
    // Two lines: the log cuts one line at about 500 characters.
    OSReport("Native HUD change: pictures=%llu replays=%llu recordings changed=%llu confirm=%llu refresh=%llu first=%llu tape-lost=%llu verify=%llu "
             "periodic=%llu drawn-without-tape=%llu\n",
        u(s.pictures),u(s.replays),u(s.recordChanged),u(s.recordConfirm),u(s.recordRefresh),u(s.recordFirst),u(s.recordLost),u(s.recordVerify),
        u(s.periodic),u(s.drawnWithoutTape));
    OSReport("Native HUD change checks: pure=%llu impure=%llu; not collected gx/screen/entry/overflow %llu/%llu/%llu/%llu; "
             "regions=%llu bytes=%llu; verify checks=%llu mismatches=%llu late=%llu not-kept=%llu key-tape-not-held=%llu\n",
        u(s.pure),u(s.impure),u(s.uncovered[causeGxDraw]),u(s.uncovered[causeScreen]),
        u(s.uncovered[causeEntry]),u(s.uncovered[causeOverflow]),u(s.regions),u(s.bytes),u(s.verified),u(s.verifyMismatches),u(s.verifyLate),
        u(s.verifyNotKept),u(s.verifyNotHeld));
}
}
}
