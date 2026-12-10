#include "gx_worker_sync.hpp"
#include "screen_tape.hpp"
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
#include "perf_features.hpp"
#include "screen_tape_scan.hpp"
#include "../gx_geometry_pica.hpp"
#include "../gx_pica.hpp"
#include "../gx_texture_pica.hpp"
#include <3ds.h>
#include <citro3d.h>
#include <dolphin/os.h>
#include <algorithm>
#include <atomic>
#include <bitset>
#include <array>
#include <cstring>
#include <new>
#include <span>

namespace dusk::native {
namespace {
// Kept recordings. One owner (a screen, or a child subtree of a split pane)
// keeps at most two: a blinking cursor alternates between two fingerprints.
// A third state is recorded over the older of the two, in the same command
// words and vertex bytes when it fits, so a pane that changes in every
// picture does not fill the store. A split file select holds about 100.
constexpr unsigned tapeSlots=256,tapesPerOwner=2;
// Command words of every kept recording (file select: about 70,000 in five
// screens) and the bank words they changed. Both are filled front to back and
// start again together with the geometry buffer (recycle).
constexpr u32 poolWords=224*1024;
constexpr unsigned bankPoolWords=24*1024,bankWordsPerTape=1536;
// Command words left for the rest of the frame after a replay
// (platformPrepareGpuDraw keeps 8192 before every draw).
constexpr u32 reserveWords=16*1024;
// An owner recorded this many times in a row without one replay changes in
// every picture: the caller splits it or lets it rest (duskScreenTapeEnd).
constexpr unsigned missesBeforeRest=4,restDraws=24;

struct Tape {
    const void* owner{};
    std::uint32_t a{},b{};              // fingerprint
    u32 first{},count{},capacity{};     // command words in the pool
    u32 bankFirst{},bankCount{},bankCapacity{}; // changed bank words in the bank pool
    std::size_t geometryAt{},geometryCapacity{}; // its vertices in the geometry buffer
    bool valid{},volatileScreen{};
    std::uint32_t storageSerial{},indexEpoch{},cacheEpoch{};
    gx::TargetExtent extent{};
    FramebufferHandle target{};
    std::uint64_t used{};               // order of use (least recently used gives way)
    std::uint32_t usedFrame{};          // the frame it was last replayed or recorded in
    // Alpha 25, a recording made by the thread that draws (queued jobs, see
    // jobBegin): `pending` and `bankFailed` are the game thread's (the slot
    // was claimed in this picture; its bank words did not fit), `result` the
    // drawing side's answer (0 none, 1 kept, 2 a rewritable image was bound).
    // The game thread reads `result` only at the next frame begin, when the
    // worker is idle (resolveQueuedRecordings).
    bool pending{},bankFailed{};
    std::uint8_t result{};
    // Alpha 25 (features::Id::screenKeep), written with the words: what they
    // read (screen_tape_scan.hpp): the mask of their images, and whether every
    // buffer is in the retained screens' geometry buffer. A recording that
    // knows them stays exact across the texture storage and pool events that
    // do not touch them.
    std::uint64_t imageMask{};
    bool imagesKnown{},ownGeometry{};
    // Alpha 26: the image addresses themselves (screen_tape_scan.hpp).
    TapeImageList images{};
    // Alpha 26, game thread: its storages are pinned for this picture
    // (pinImages, endSynced); with keep, a valid recording that is not is
    // recorded again rather than queued for a replay that could be refused.
    bool pinned{};
    // P42 (I-HUD-6): gx::screenBankKey of the bank before the recording. A
    // recording is found (and replayed) only under the key of the bank as it
    // is now: a replay then leaves the bank a fresh draw would leave
    // (tests/hud_rows_bank_test.cpp).
    std::uint64_t bankKey{};
};
// The slots live in store memory too (allocated with the pools).
std::span<Tape> tapes{};
u32* words{};u32 wordsUsed{};
gx::BankWord* bankWords{};unsigned bankUsed{};
// The bank before the recording in progress and the list of what it changed
// (store memory, not static: the executable's static size stays as it is,
// see main.cpp).
gx::CommandRegisters* bankBefore{};
gx::BankWord* bankChanged{};
bool storageFailed{},recyclePending{};
ScreenTapeMode mode=ScreenTapeMode::on;
std::uint64_t useClock{};
std::uint32_t frameSerial{1};
// Owners that keep changing (see missesBeforeRest).
struct Heat {const void* owner{};std::uint8_t misses{},rest{},level{};};
std::array<Heat,512> heats{};
// The recording in progress.
struct Recording {
    bool active{},volatileTexture{};
    const void* owner{};std::uint32_t a{},b{};
    u32* buffer{};u32 offset{};
    std::uint32_t spanSerial{},copySerial{},storageSerial{};
    FramebufferHandle target{};
    Tape* slot{};                       // the slot this recording goes to
    bool inPlace{};                     // its vertices go over the slot's old ones
    const Tape* verify{};               // verify mode: the recording this draw is compared with
    bool queued{},sameOwner{};          // Alpha 25: made by the drawing side's jobs (jobBegin)
    std::uint64_t bankKey{};            // P42: the key of the bank before it (game thread)
} recording;
ScreenTapeStatistics stats{};
// Screens drawn as plain runs while the painter's draws were queued for the
// second-core worker (duskScreenTapeBegin): the game thread's count.
std::uint64_t plainWhileQueued{};
bool queuedPlain{}; // setScreenTapeQueuedPlain (gx-overlap.txt 1 or 2)
// Alpha 15, while the painter's draws go to the second-core worker's queue
// (gx-overlap.txt 2): a screen with a valid recording is a queued replay. The
// game thread decides from its slot table (which only it writes: recordings
// stay on this thread, after a sync, with the queue's runs suspended for that
// screen) and applies the recording's bank words to its own bank; the thread
// that draws appends the command words in the job's place (runScreenTapeJob)
// after checking the epochs it owns. A refused job leaves that screen out of
// one picture; the game thread then drops every recording (re-recorded).
// Alpha 25: the two ends of a queued recording are jobs of the same kind
// (jobBegin, drawRecordingBegin, drawRecordingEnd).
enum : std::uint32_t {jobReplay,jobRecordBegin,jobRecordEnd};
enum : std::uint8_t {jobInPlace=1,jobSameOwner=2,jobVerify=4,jobNormalize=8,jobKeep=16};
struct ScreenJob {
    const u32* words{};u32 first{},count{};std::uint32_t storageSerial{},indexEpoch{},cacheEpoch{};
    std::uint32_t kind{jobReplay};
    const void* owner{};std::uint16_t slot{};std::uint8_t flags{};
};
std::atomic<std::uint32_t> jobRefusals{},jobReplays{};
// By RefusalCause: the drawing side's, added to the game thread's at the
// next frame begin (worker idle), as drawingStats.
std::array<std::uint32_t,7> drawingRefusedBy{},refusedBy{};
std::uint32_t seenRefusals{};
std::uint64_t queuedReplays{},suspendedRecordings{};
// tapeContextUsable() answered true on a synced begin (its first answer reads
// Citro3D's context, which belongs to the thread that draws).
bool contextKnownUsable{};
// Game thread: a synced recording is open (beginSynced to endSynced), or a
// queued one (jobBegin to jobEnd) with its slot (null: a verification of the
// kept recording `queuedVerify`) and owner. The game thread asks these, never
// `recording`, which the drawing side writes during a queued recording.
bool syncedOpen{},queuedOpen{};
Tape* queuedSlot{};const Tape* queuedVerify{};const void* queuedOwner{};
std::uint64_t queuedRecordings{};
// The drawing side's counts of its queued recordings and its wish for a
// recycle (a full pool or geometry buffer); the game thread adds them to its
// own at the next frame begin, when the worker is idle.
ScreenTapeStatistics drawingStats{};
bool drawingRecycle{};
int jobBegin(const void* screen,std::uint32_t a,std::uint32_t b,int recordable);
int jobEnd();
void resolveQueuedRecordings();
// A recording made while the queue's runs were suspended (duskScreenTapeEnd
// resumes them).
bool screenSuspended{};
// Images the game can rewrite whose content is in a fingerprint taken in this
// picture (screenTapeTextureSum).
struct MeasuredImage {gx::TextureHandle handle;std::uint32_t picture;};
std::array<MeasuredImage,96> measuredImages{};

// Alpha 25 diagnostics (game thread only), emptied by each report: the screens
// drawn since the last report with their time, and the owners that were
// recorded with the worker syncs those recordings cost. A message window cost
// 14-19 ms of a console picture with no line saying which screen or why.
struct ScreenCount {
    const void* screen{};std::uint64_t tag{},measureTicks{},totalTicks{},walkTicks{};std::uint32_t plainPanes{};
    std::uint32_t draws{},panes{},drawn{},words{},childrenPlain{},runs{},runsReplayed{},runsRecorded{},whole[5]{},wordsBy[5]{},lookups{},sums{},timedDraws{};
};
struct OwnerCount {const void* owner{};std::uint64_t tag{};std::uint32_t begins{},replays{},records{},plain{},syncs{},changed{};std::uint32_t a{},b{};};
std::array<ScreenCount,48> screenCounts{};
std::array<OwnerCount,96> ownerCounts{};
// Children of split panes drawn plainly (duskScreenTapeNotePlainChild).
struct PlainChild {const void* child{};std::uint64_t tag{};std::uint32_t draws{},panes{},drawn{},unrecordable{};};
std::array<PlainChild,64> plainChildren{};
std::uint32_t countsSince{};
// Syncs with the worker that a begin made while the painter's runs were queued.
std::uint32_t beginSyncs{};
// Kept recordings dropped by what changed around them (texture storage,
// resident indices, compact cache, target, extent), and queued replays the
// drawing side refused (jobRefusals) at the last report.
std::array<std::uint32_t,5> droppedBy{};
std::uint32_t refusalsReported{};
// Counts of the recordings whose references were noted, of those that know
// their images and keep their buffers in their own geometry buffer, and of
// replays and frame begins that kept a recording across a texture storage or
// pool event (features::Id::screenKeep). The drawing side's are added at
// frame begin as its other counts.
struct KeepCounts {std::uint32_t noted{},imagesKnown{},ownGeometry{},keptStorage{},keptPools{},unknownWhy[3]{},unlisted{};} keepCounts{},drawingKeepCounts{};
// Alpha 26 image pins (pinImages), game thread, emptied by each report:
// valid recordings recorded again for want of a pin (keep), recordings dropped
// at a frame begin for a pin lost (storage gone), recordings and HUD tapes
// dropped because the game released a storage they read (pinnedStorageReleased),
// and such releases on the worker, where the slots are not that thread's.
struct PinCounts {std::uint32_t notPinned{},lost{},releasedDrops{},releasedOnWorker{};} pinCounts{};
GxTexturePinStatistics pinsReported{};
ScreenCount* screenCountOf(const void* screen){
    const auto at=reinterpret_cast<std::uintptr_t>(screen);
    for(std::size_t n=0,i=((at>>4)^(at>>12))%screenCounts.size();n<screenCounts.size();++n,i=(i+1)%screenCounts.size()){
        auto& entry=screenCounts[i];
        if(entry.screen==screen)return &entry;
        if(!entry.screen){entry.screen=screen;return &entry;}
    }
    return nullptr;
}
OwnerCount* ownerCountOf(const void* owner){
    const auto at=reinterpret_cast<std::uintptr_t>(owner);
    for(std::size_t n=0,i=((at>>4)^(at>>12))%ownerCounts.size();n<ownerCounts.size();++n,i=(i+1)%ownerCounts.size()){
        auto& entry=ownerCounts[i];
        if(entry.owner==owner)return &entry;
        if(!entry.owner){entry.owner=owner;return &entry;}
    }
    return nullptr;
}
// What a begin of `owner` with this fingerprint ended in (0 plain, 1 recording,
// 2 replay) and whether it needed a sync with the worker.
void countBegin(const void* owner,std::uint32_t a,std::uint32_t b,int result,bool synced){
    auto* c=ownerCountOf(owner);
    if(!c)return;
    ++c->begins;
    if(c->begins>1&&(c->a!=a||c->b!=b))++c->changed;
    c->a=a;c->b=b;
    if(result==2)++c->replays;else if(result==1)++c->records;else ++c->plain;
    if(synced)++c->syncs;
}
void reportCounts(){
    const std::uint32_t pictures=frameSerial-countsSince;
    countsSince=frameSerial;
    if(!pictures)return;
    const double per=1.0/double(pictures),msPerTick=1000.0/double(SYSCLOCK_ARM11);
    auto tagText=[](std::uint64_t tag,char (&text)[9]){
        unsigned n=0;
        for(int shift=56;shift>=0;shift-=8){const char c=char(tag>>shift);if(c>=0x20&&c<0x7f)text[n++]=c;}
        text[n]=0;
    };
    // The ten screens of the period by time, then the eight owners by recordings.
    std::array<ScreenCount*,screenCounts.size()> screens{};std::size_t screenCount=0;
    for(auto& s:screenCounts)if(s.screen&&s.draws)screens[screenCount++]=&s;
    const std::size_t shown=std::min<std::size_t>(screenCount,10);
    std::partial_sort(screens.begin(),screens.begin()+shown,screens.begin()+screenCount,
        [](const ScreenCount* x,const ScreenCount* y){return x->totalTicks!=y->totalTicks?x->totalTicks>y->totalTicks:x->draws>y->draws;});
    for(std::size_t n=0;n<shown;++n){
        const auto* s=screens[n];
        char text[9];tagText(s->tag,text);
        const double timed=s->timedDraws?1.0/s->timedDraws:0.0;
        OSReport("Native retained screens screen %p %s: %.2f draws, panes %.0f drawn %.0f words %.0f, measure %.3f total %.3f ms a profiled draw; "
                 "whole p/r/R/-/s %lu/%lu/%lu/%lu/%lu; children plain %.1f runs %.1f replayed %.1f recorded %.1f (per picture of %lu)\n",
            s->screen,text,s->draws*per,double(s->panes)/s->draws,double(s->drawn)/s->draws,double(s->words)/s->draws,
            double(s->measureTicks)*msPerTick*timed,double(s->totalTicks)*msPerTick*timed,
            static_cast<unsigned long>(s->whole[0]),static_cast<unsigned long>(s->whole[1]),static_cast<unsigned long>(s->whole[2]),
            static_cast<unsigned long>(s->whole[3]),static_cast<unsigned long>(s->whole[4]),
            s->childrenPlain*per,s->runs*per,s->runsReplayed*per,s->runsRecorded*per,static_cast<unsigned long>(pictures));
        const double d=1.0/s->draws;
        OSReport("Native retained screens screen %p words by pane/material/tev/texture/text %.0f/%.0f/%.0f/%.0f/%.0f, image lookups %.1f, pixel sums %.1f, "
                 "plain panes %.1f per draw, walk %.3f ms a profiled draw\n",
            s->screen,s->wordsBy[0]*d,s->wordsBy[1]*d,s->wordsBy[2]*d,s->wordsBy[3]*d,s->wordsBy[4]*d,s->lookups*d,s->sums*d,
            s->plainPanes*d,double(s->walkTicks)*msPerTick*timed);
    }
    std::array<OwnerCount*,ownerCounts.size()> owners{};std::size_t ownerCount=0;
    for(auto& o:ownerCounts)if(o.owner&&o.records)owners[ownerCount++]=&o;
    const std::size_t named=std::min<std::size_t>(ownerCount,8);
    std::partial_sort(owners.begin(),owners.begin()+named,owners.begin()+ownerCount,
        [](const OwnerCount* x,const OwnerCount* y){return x->records>y->records;});
    for(std::size_t n=0;n<named;++n){
        const auto* o=owners[n];
        char text[9];tagText(o->tag,text);
        OSReport("Native retained screens recorded owner %p %s: begins %.2f replays %.2f records %.2f plain %.2f syncs %.2f new fingerprints %.2f "
                 "per picture of %lu\n",o->owner,text,o->begins*per,o->replays*per,o->records*per,o->plain*per,o->syncs*per,o->changed*per,
            static_cast<unsigned long>(pictures));
    }
    // The six children drawn plainly the most panes, with their size.
    std::array<PlainChild*,plainChildren.size()> plain{};std::size_t plainCount=0;
    for(auto& c:plainChildren)if(c.child&&c.draws)plain[plainCount++]=&c;
    const std::size_t listed=std::min<std::size_t>(plainCount,6);
    std::partial_sort(plain.begin(),plain.begin()+listed,plain.begin()+plainCount,
        [](const PlainChild* x,const PlainChild* y){return x->drawn!=y->drawn?x->drawn>y->drawn:x->draws>y->draws;});
    for(std::size_t n=0;n<listed;++n){
        const auto* c=plain[n];
        char text[9];tagText(c->tag,text);
        OSReport("Native retained screens plain child %p %s: %.2f draws per picture, panes %.1f drawn %.1f, not recordable in %lu\n",
            c->child,text,c->draws*per,double(c->panes)/c->draws,double(c->drawn)/c->draws,static_cast<unsigned long>(c->unrecordable));
    }
    plainChildren={};
    const std::uint32_t refusals=jobRefusals.load(std::memory_order_acquire);
    OSReport("Native retained screens dropped by storage/indices/cache/target/extent %lu/%lu/%lu/%lu/%lu, queued replays refused %lu "
             "(images unknown/log short/image given up/pools/room/words/keep off %lu/%lu/%lu/%lu/%lu/%lu/%lu), in %lu pictures\n",
        static_cast<unsigned long>(droppedBy[0]),static_cast<unsigned long>(droppedBy[1]),static_cast<unsigned long>(droppedBy[2]),
        static_cast<unsigned long>(droppedBy[3]),static_cast<unsigned long>(droppedBy[4]),static_cast<unsigned long>(refusals-refusalsReported),
        static_cast<unsigned long>(refusedBy[0]),static_cast<unsigned long>(refusedBy[1]),static_cast<unsigned long>(refusedBy[2]),
        static_cast<unsigned long>(refusedBy[3]),static_cast<unsigned long>(refusedBy[4]),static_cast<unsigned long>(refusedBy[5]),
        static_cast<unsigned long>(refusedBy[6]),static_cast<unsigned long>(pictures));
    refusedBy={};
    {const auto pins=gxTexturePinStatistics();
     OSReport("Native 2D image pins: %.1f a picture, gone %llu; pinned evicted as last choice %llu, VRAM moves held %llu, "
              "released by the game %llu (drops before %lu, on the worker %lu); re-recorded unpinned %lu, pin lost %lu\n",
         double(pins.pinned-pinsReported.pinned)*per,static_cast<unsigned long long>(pins.missing-pinsReported.missing),
         static_cast<unsigned long long>(pins.forced-pinsReported.forced),static_cast<unsigned long long>(pins.movesHeld-pinsReported.movesHeld),
         static_cast<unsigned long long>(pins.released-pinsReported.released),static_cast<unsigned long>(pinCounts.releasedDrops),
         static_cast<unsigned long>(pinCounts.releasedOnWorker),static_cast<unsigned long>(pinCounts.notPinned),static_cast<unsigned long>(pinCounts.lost));
     pinsReported=pins;pinCounts={};}
    refusalsReported=refusals;
    OSReport("Native retained screens references: recordings noted %lu (images known %lu, own geometry %lu; images unknown by partial write/jump/cut "
             "%lu/%lu/%lu; more images than listed %lu); kept across storage events %lu, pool events %lu\n",
        static_cast<unsigned long>(keepCounts.noted),static_cast<unsigned long>(keepCounts.imagesKnown),static_cast<unsigned long>(keepCounts.ownGeometry),
        static_cast<unsigned long>(keepCounts.unknownWhy[0]),static_cast<unsigned long>(keepCounts.unknownWhy[1]),static_cast<unsigned long>(keepCounts.unknownWhy[2]),
        static_cast<unsigned long>(keepCounts.unlisted),static_cast<unsigned long>(keepCounts.keptStorage),static_cast<unsigned long>(keepCounts.keptPools));
    keepCounts={};
    screenCounts={};ownerCounts={};droppedBy={};
}
std::uint32_t cacheEpoch(){const auto* cache=gx::staticCompactCache();return cache?cache->epoch:0;}
// gxTextureStorageSerial at the last frame begin (resolveQueuedRecordings).
std::uint32_t housekeptSerial{};
}
// Thread that draws: the texture cache slot holding each listed image now.
void findImageSlots(TapeImageList& images){
    for(unsigned n=0;n<images.count;++n){images.slot[n]=-1;images.data[n]=nullptr;}
    const unsigned slots=gxTextureSlotCount();
    for(unsigned slot=0;slot<slots;++slot){
        const void* const data=gxTextureSlotData(slot);
        if(!data)continue;
        const std::uint32_t at=osConvertVirtToPhys(data);
        for(unsigned n=0;n<images.count;++n)if(images.at[n]==at){images.slot[n]=std::int16_t(slot);images.data[n]=data;}
    }
}
bool pinTapeImages(const TapeImageList& images){
    // An address no slot held when the words were kept is not the cache's
    // storage (borrowed VRAM pixels): the cache never frees it.
    for(unsigned n=0;n<images.count;++n)if(images.data[n]&&!gxTexturePinStorage(images.slot[n],images.data[n]))return false;
    return true;
}
namespace {
// The drawing side: what the words of a recording read (screen_tape_scan.hpp).
void noteReferences(Tape& t,const u32* run,u32 count,KeepCounts& counts){
    const auto refs=scanTapeReferences(run,count);
    t.imageMask=refs.imageMask;t.images=refs.images;t.imagesKnown=refs.imagesComplete;t.ownGeometry=false;
    findImageSlots(t.images);
    std::size_t bytes{};
    if(const void* memory=gxScreenGeometryMemory(bytes);memory&&refs.buffersComplete){
        const std::uint32_t first=osConvertVirtToPhys(memory),end=first+std::uint32_t(bytes);
        t.ownGeometry=first&&(!refs.draws||(refs.lowestBuffer>=first&&refs.highestBuffer<end));
    }
    ++counts.noted;counts.imagesKnown+=t.imagesKnown;counts.ownGeometry+=t.ownGeometry;counts.unlisted+=!t.images.listed;
    for(unsigned n=0;n<3;++n)counts.unknownWhy[n]+=refs.unknownWhy>>n&1u;
}
// Thread that draws: a replay counts as a use of the images it reads.
void touchImages(const TapeImageList& images){
    for(unsigned n=0;n<images.count;++n)gxTextureTouchSlot(images.slot[n],images.data[n]);
}
// The physical addresses of the storages given up since a serial (the
// texture cache's log); `complete` false: the log does not reach back that
// far, or there were more than this holds.
struct RetiredImages {std::array<std::uint32_t,256> at{};unsigned count{};bool overflow{},complete{};};
RetiredImages retiredSince(std::uint32_t serial){
    RetiredImages out;
    const bool logged=gxTextureStorageRetiredSince(serial,[](const void* data,void* context){
        auto& r=*static_cast<RetiredImages*>(context);
        if(r.count<r.at.size())r.at[r.count++]=osConvertVirtToPhys(data);else r.overflow=true;
    },&out);
    out.complete=logged&&!out.overflow;
    return out;
}
bool readsAny(const Tape& t,const RetiredImages& retired){
    for(unsigned n=0;n<retired.count;++n)if(t.images.mayRead(retired.at[n]))return true;
    return false;
}
// Why a queued replay was refused on the drawing side (the report): images
// not known, the cache's log too short, one of its images given up, a pool it
// may read restarted, no room in the command buffer, no words, or a storage
// or pool event with keep off (the Alpha 25 rule, the reference measurement).
enum RefusalCause : unsigned {refusedUnknown,refusedLog,refusedImage,refusedPools,refusedRoom,refusedWords,refusedKeepOff,refusalCauses};
// Thread that draws: no storage the recording may read was given up since it
// was made (or last checked). `cause` says why not.
bool imagesStill(const Tape& t,unsigned* cause=nullptr){
    if(!t.imagesKnown){if(cause)*cause=refusedUnknown;return false;}
    const auto retired=retiredSince(t.storageSerial);
    if(!retired.complete){if(cause)*cause=refusedLog;return false;}
    if(readsAny(t,retired)){if(cause)*cause=refusedImage;return false;}
    return true;
}
// keep (features::Id::screenKeep): a texture storage or pool event that the
// recording's references show it does not read leaves it exact. Thread that
// draws.
bool sameSurroundings(const Tape& t,bool keep=false){
    bool storage=t.storageSerial==gxTextureStorageSerial,index=t.indexEpoch==residentIndexEpoch(),cache=t.cacheEpoch==cacheEpoch();
    const bool target=t.target==activeFramebuffer(),extent=!std::memcmp(&t.extent,&gx::currentTargetExtent,sizeof(t.extent));
    if(keep&&!storage&&imagesStill(t)){storage=true;++keepCounts.keptStorage;}
    if(keep&&(!index||!cache)&&t.ownGeometry){index=cache=true;++keepCounts.keptPools;}
    droppedBy[0]+=!storage;droppedBy[1]+=!index;droppedBy[2]+=!cache;droppedBy[3]+=!target;droppedBy[4]+=!extent;
    return storage&&index&&cache&&target&&extent;
}
// Alpha 26, image pins. A queued replay is decided on the game thread and
// checked on the drawing side when the worker reaches it; an eviction, an
// idle spare released or a move to VRAM in between (the worker binding the
// images of earlier draws) refused it, and the screen or the HUD was missing
// from that picture. Pinned storage stays (gx_texture_pica.hpp
// gxTexturePinStorage), so the game thread knows at its decision that the
// replay can run: at each frame begin, the worker idle, every pin of the last
// picture goes and the storages of the recordings used in the last
// `pinPictures` pictures (the ones a queued replay of this picture may read:
// a screen inside the HUD pass is drawn every second picture) and of the HUD
// tape are pinned again. A recording with a storage gone is dropped here.
// With features::Id::screenKeep (keep off: no pins, the Alpha 25 rule).
constexpr std::uint32_t pinPictures=32;
void pinnedStorageReleased(const void* data);
void pinImages(){
    gxTexturePinnedReleaseHook=&pinnedStorageReleased;
    gxTextureUnpinAll();
    const bool keep=features::on(features::Id::screenKeep);
    for(auto& t:tapes){
        t.pinned=false;
        if(!keep||!t.valid||!t.imagesKnown||frameSerial-t.usedFrame>pinPictures)continue;
        t.pinned=pinTapeImages(t.images);
        if(!t.pinned){t.valid=false;++stats.dropped;++pinCounts.lost;}
    }
    pinHudTapeImages(keep);
}
// gxTexturePinnedReleaseHook: the game releases an image a recording to be
// replayed reads (texture resources, font pages, EFB copy images). On the
// game thread (its callers sync with the worker first) the recordings that
// may read it are dropped now, before a replay of them is decided, and so is
// the HUD tape (this thread draws now). On the worker (a queued EFB copy gave
// its image up) the slots are the game thread's: counted only; a replay
// queued behind it that reads it is refused there.
void pinnedStorageReleased(const void* data){
    if(drawingQueuedShape()){++pinCounts.releasedOnWorker;return;}
    const std::uint32_t at=osConvertVirtToPhys(data);
    if(dropHudTapeReading(at))++pinCounts.releasedDrops;
    for(auto& t:tapes)if(t.valid&&(!t.imagesKnown||t.images.mayRead(at))){t.valid=false;t.pinned=false;++stats.dropped;++pinCounts.releasedDrops;}
}
bool storage(){
    if(words&&bankWords&&bankBefore&&bankChanged&&!tapes.empty())return true;
    if(storageFailed)return false;
    if(tapes.empty())if(auto* slots=new(std::nothrow)Tape[tapeSlots])tapes={slots,tapeSlots};
    if(!words)words=new(std::nothrow)u32[poolWords];
    if(!bankWords)bankWords=new(std::nothrow)gx::BankWord[bankPoolWords];
    if(!bankBefore)bankBefore=new(std::nothrow)gx::CommandRegisters;
    if(!bankChanged)bankChanged=new(std::nothrow)gx::BankWord[bankWordsPerTape];
    if(!words||!bankWords||!bankBefore||!bankChanged||tapes.empty()){
        storageFailed=true;
        OSReport("Native retained screens: no memory for the store, screens are drawn every picture\n");
        return false;
    }
    return true;
}
Heat& heatOf(const void* owner){
    const auto at=reinterpret_cast<std::uintptr_t>(owner);
    auto& h=heats[((at>>4)^(at>>11))%heats.size()];
    if(h.owner!=owner)h={owner,0,0,0};
    return h;
}
// P42: begins whose screen had a valid recording of the same fingerprint but
// under another bank key (drawn and recorded instead of replayed), game thread.
std::uint64_t bankKeyMisses{};
Tape* find(const void* owner,std::uint32_t a,std::uint32_t b,std::uint64_t key){
    bool otherKey=false;
    for(auto& t:tapes)if(t.owner==owner&&t.a==a&&t.b==b){
        if(t.bankKey==key)return &t;
        otherKey|=t.valid;
    }
    bankKeyMisses+=otherKey;
    return nullptr;
}
// P42: the XF words a recording's draw writes (trackXfWrites), and the set of
// the recording around it (a screen inside a recorded HUD pass), which gets
// them too when this one ends.
std::bitset<0x1058> xfWritten{};
std::bitset<0x1058>* xfOuter{};
void startXfTracking(gx::CommandStream& stream){xfOuter=stream.trackXfWrites(&xfWritten);}
void stopXfTracking(gx::CommandStream* stream){
    if(!stream)return;
    (void)stream->trackXfWrites(xfOuter,false);
    if(xfOuter)*xfOuter|=xfWritten;
    xfOuter=nullptr;
}
// P42: the key of the game thread's bank as it is now, its held words in.
// False: the stream cannot finish (the screen is drawn plain, as before).
bool bankKeyNow(std::uint64_t& key){
    auto* stream=gx::commandStream();
    if(!stream||!stream->finish())return false;
    key=gx::screenBankKey(stream->registers());
    return true;
}
// The slot a new recording of `owner` takes: its own older recording once it
// has tapesPerOwner (never one used in this frame: its commands are queued),
// else a free slot, else the least recently used one of all. Null: none now.
Tape* claim(const void* owner){
    Tape* own=nullptr;unsigned owned=0;
    Tape* free=nullptr;Tape* oldest=nullptr;
    for(auto& t:tapes){
        if(!t.owner){if(!free)free=&t;continue;}
        if(t.owner==owner){
            ++owned;
            if(t.usedFrame!=frameSerial&&(!own||t.used<own->used))own=&t;
        }else if(t.usedFrame!=frameSerial&&(!oldest||t.used<oldest->used))oldest=&t;
    }
    if(owned>=tapesPerOwner)return own;
    return free?free:oldest;
}
// 2: the recording ran. 0: it cannot run here.
int replay(Tape& t){
    auto* stream=gx::commandStream();
    if(!stream||!stream->finish())return 0;
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(!buffer||size<offset||size-offset<t.count+reserveWords)return 0;
    if(!stream->applyChanges({bankWords+t.bankFirst,t.bankCount}))return 0;
    if(t.count){
        if(t.imagesKnown)touchImages(t.images);
        GPUCMD_AddRawCommands(words+t.first,t.count);
        platformMarkGpuRawDraws();
        gpuCanaryHudTapeList();
        tapeMarkContextChanged();
        // Other draws ran on the PICA: shape replays must not continue across it.
        ++gxPicaStateSerial;
    }
    t.used=++useClock;t.usedFrame=frameSerial;
    ++stats.replayed;stats.bankWords+=t.bankCount;
    return 2;
}
// Verify mode: state a recording sends whole but no pane sets (uniform rows of
// other draws, unused combiner stages) starts equal in every recording, so
// that two recordings of an unchanged screen are equal word for word. The
// renderer's own copies are dropped with it. (Texture units stay: Citro3D
// reads the texture of units 1 and 2 when it binds them, so they cannot be
// emptied; a unit no pane uses keeps what the 3D scene bound there.)
void normalizeContext(){
    std::memset(C3D_FVUnif[GPU_VERTEX_SHADER],0,sizeof(C3D_FVUnif[GPU_VERTEX_SHADER]));
    for(int stage=0;stage<6;++stage)C3D_TexEnvInit(C3D_GetTexEnv(stage));
    // One texture of its own on the three units (Citro3D reads the texture it
    // binds, so a unit cannot be emptied): a unit no pane uses then sends the
    // same words in every recording.
    static C3D_Tex blank;static bool made;
    if(!made&&C3D_TexInit(&blank,8,8,GPU_RGBA8)){std::memset(blank.data,0,blank.size);made=true;}
    if(made)for(int unit=0;unit<3;++unit)C3D_TexBind(unit,&blank);
    invalidatePicaCommandState();
}
// Verify mode: the PICA register a word of a command run belongs to, and for
// float uniform data the uniform row (-1 otherwise). A command is a parameter,
// a header (register, byte mask, count of further parameters, consecutive
// flag) and those parameters, padded to an even count of words.
struct WordPlace {std::uint32_t reg{};std::int32_t row{-1};bool header{};std::uint32_t key{};};
WordPlace describeWord(const u32* run,u32 count,u32 where){
    WordPlace place;
    std::uint32_t uniformRow=0,uniformWords=0;bool wide=false;
    for(u32 i=0;i+1<count;){
        const u32 header=run[i+1];
        const std::uint32_t reg=header&0xffff,extra=(header>>20)&0xff;const bool consecutive=header>>31;
        const u32 span=(2+extra+1)&~1u;
        if(reg==0x2c0){uniformRow=run[i]&0xff;wide=run[i]>>31;uniformWords=0;}
        const bool data=reg>=0x2c1&&reg<=0x2c8&&!consecutive;
        if(where>=i&&where<i+span){
            const u32 at=where-i;
            place.header=at==1;
            const u32 parameter=at==0?0:at-1; // 0: the first, then the ones after the header
            place.reg=reg+(consecutive&&at>1?parameter:0);
            if(data&&at!=1)place.row=std::int32_t(uniformRow+(uniformWords+parameter)/(wide?4u:3u));
            break;
        }
        if(data){uniformWords+=1+extra;}
        i+=span;
    }
    place.key=(place.reg<<16)^std::uint32_t(place.row&0xffff)^(place.header?0x80000000u:0);
    return place;
}
// Two recordings of one screen differ only in where their vertices are: every
// other word must be equal, and those differ by the distance of the two
// places in the geometry buffer.
bool sameWords(const u32* kept,const u32* now,u32 count,std::size_t keptAt,std::size_t nowAt,u32& where){
    const u32 delta=u32(nowAt-keptAt);
    for(u32 i=0;i<count;++i)if(kept[i]!=now[i]&&now[i]-kept[i]!=delta){where=i;return false;}
    return true;
}
// Verify mode: the words of a fresh recording of a screen against the kept
// recording that would have been replayed instead (counted in `s`).
void verifyRecording(const Tape& kept,const u32* now,u32 count,std::size_t nowAt,ScreenTapeStatistics& s){
    ++s.verified;
    u32 where{};
    const bool same=sameWords(words+kept.first,now,std::min(count,kept.count),kept.geometryAt,nowAt,where);
    if(!recording.volatileTexture&&count==kept.count&&same)return;
    if(same)where=std::min(count,kept.count);
    // One line per place (register and uniform row), 16 places.
    const auto place=describeWord(now,count,where);
    static std::array<std::uint32_t,16> places;static unsigned reported;
    bool known=false;
    for(unsigned n=0;n<reported;++n)known|=places[n]==place.key;
    if(++s.verifyMismatches&&!known&&reported<places.size()){
        places[reported++]=place.key;
        OSReport("Native retained screens verify mismatch: owner=%p words kept=%lu now=%lu first difference at %lu (%08lx/%08lx) "
                 "register %03lx%s uniform row %ld\n",
            recording.owner,static_cast<unsigned long>(kept.count),static_cast<unsigned long>(count),static_cast<unsigned long>(where),
            static_cast<unsigned long>(where<kept.count?words[kept.first+where]:0),
            static_cast<unsigned long>(where<count?now[where]:0),
            static_cast<unsigned long>(place.reg),place.header?" (header)":"",static_cast<long>(place.row));
    }
}
}
bool screenTapeTextureSum(const gx::Texture& texture,std::uint64_t& sum){
    // The sum reads the texture cache's record of the image, which belongs to
    // the thread that draws (gx_worker_sync.hpp).
    syncGxWorker();
    // Hashed again for every pane that shows it: the game may write between
    // two screens of one picture.
    if(!gxTextureSourceSum(texture,sum))return false;
    MeasuredImage* place=nullptr;
    for(auto& image:measuredImages){
        if(image.picture==frameSerial&&image.handle==texture.handle)return true;
        if(!place&&image.picture!=frameSerial)place=&image;
    }
    if(!place)return false;
    *place={texture.handle,frameSerial};return true;
}
bool walkTiming{};
void setScreenTapeWalkTiming(bool on){walkTiming=on;}
bool screenTapeWalkTiming(){return walkTiming;}
void setScreenTapeMode(ScreenTapeMode value){
    mode=value;
    if(mode==ScreenTapeMode::off)for(auto& t:tapes)t.valid=false;
}
ScreenTapeMode screenTapeMode(){return mode;}
ScreenTapeStatistics screenTapeStatistics(){
    auto out=stats;
    for(const auto& t:tapes)if(t.valid){++out.tapes;out.words+=t.count;}
    out.geometryBytes=std::uint32_t(gxScreenGeometryUsed());
    return out;
}
void reportScreenTape(){
    static std::uint64_t reported=~std::uint64_t(0);
    const auto s=screenTapeStatistics();
    const std::uint64_t sum=s.begins+s.replayed+s.recorded+s.dropped+s.recycled+s.verified+s.verifyMismatches+s.notes[duskScreenNoteChildren]+plainWhileQueued+queuedReplays;
    if(sum==reported)return;
    reported=sum;
    OSReport("Native retained screens (%s): draws=%llu replayed=%llu recorded=%llu in-place=%llu plain=%llu volatile=%llu refused span=%llu "
             "state=%llu geometry=%llu size=%llu dropped=%llu recycled=%llu\n",
        mode==ScreenTapeMode::off?"off":mode==ScreenTapeMode::verify?"verify":"on",s.begins,s.replayed,s.recorded,s.inPlace,s.plain,
        s.volatileScreens,s.refusedSpan,s.refusedState,s.refusedGeometry,s.refusedSize,s.dropped,s.recycled);
    OSReport("Native retained screens store: kept=%lu words=%lu (pool %lu of %lu) largest=%lu geometry=%lu of %lu bytes bank words replayed=%llu "
             "verified=%llu mismatches=%llu bank key misses=%llu\n",
        static_cast<unsigned long>(s.tapes),static_cast<unsigned long>(s.words),static_cast<unsigned long>(wordsUsed),
        static_cast<unsigned long>(poolWords),static_cast<unsigned long>(s.largestWords),static_cast<unsigned long>(s.geometryBytes),
        static_cast<unsigned long>(gxScreenGeometryCapacity()),s.bankWords,s.verified,s.verifyMismatches,
        static_cast<unsigned long long>(bankKeyMisses));
    if(plainWhileQueued||queuedReplays||suspendedRecordings)
        OSReport("Native retained screens while runs were queued (gx-overlap): replays queued %llu (drawn %lu, refused on the drawing side %lu), "
            "recorded after a sync %llu, drawn as queued runs %llu\n",
            static_cast<unsigned long long>(queuedReplays),static_cast<unsigned long>(jobReplays.load(std::memory_order_relaxed)),
            static_cast<unsigned long>(jobRefusals.load(std::memory_order_relaxed)),static_cast<unsigned long long>(suspendedRecordings),
            static_cast<unsigned long long>(plainWhileQueued));
    OSReport("Native retained screens panes: split screens=%llu children=%llu in runs=%llu changed lately=%llu not recordable=%llu "
             "base changes=%llu left out=%llu\n",
        s.notes[duskScreenNoteSplitScreens],s.notes[duskScreenNoteChildren],s.notes[duskScreenNoteInRun],s.notes[duskScreenNoteUnsettled],
        s.notes[duskScreenNoteUnrecordable],s.notes[duskScreenNoteBaseChanged],s.notes[duskScreenNoteOverflow]);
    reportCounts();
}
void setScreenTapeQueuedPlain(bool on){queuedPlain=on;}
void beginScreenTapeFrame(){
    ++frameSerial;
    resolveQueuedRecordings();
    if(recyclePending&&!recording.active){
        recyclePending=false;
        for(auto& t:tapes)t={};
        wordsUsed=0;bankUsed=0;
        recycleGxScreenGeometry();
        // A HUD tape of a pass that replayed screens points at these vertices.
        dropHudTape();
        ++stats.recycled;
    }
    pinImages();
}
}

using namespace dusk::native;
extern "C" unsigned duskScreenTapePicture(void){return frameSerial;}
extern "C" void duskScreenTapeNote(unsigned which){if(which<duskScreenNoteCount)++stats.notes[which];}
extern "C" void duskScreenTapeNoteDraw(const DuskScreenTapeDraw* draw){
    auto* c=dusk::native::screenCountOf(draw->screen);
    if(!c)return;
    c->tag=draw->tag;++c->draws;c->panes+=draw->panes;c->drawn+=draw->drawn;c->words+=draw->words;
    c->measureTicks+=draw->measureTicks;c->totalTicks+=draw->totalTicks;c->timedDraws+=draw->timed!=0;
    c->plainPanes+=draw->plainPanes;c->walkTicks+=draw->walkTicks;
    for(unsigned n=0;n<5;++n)c->wordsBy[n]+=draw->wordsBy[n];
    c->lookups+=draw->imageLookups;c->sums+=draw->pixelSums;
    c->childrenPlain+=draw->childrenPlain;c->runs+=draw->runs;c->runsReplayed+=draw->runsReplayed;c->runsRecorded+=draw->runsRecorded;
    ++c->whole[draw->whole<0?3:draw->whole==3?4:draw->whole>2?3:draw->whole];
}
extern "C" void duskScreenTapeNotePlainChild(const void* child,unsigned long long tag,unsigned panes,unsigned drawn,int recordable){
    auto& table=dusk::native::plainChildren;
    const auto at=reinterpret_cast<std::uintptr_t>(child);
    for(std::size_t n=0,i=((at>>4)^(at>>12))%table.size();n<table.size();++n,i=(i+1)%table.size()){
        auto& entry=table[i];
        if(entry.child&&entry.child!=child)continue;
        entry.child=child;entry.tag=tag;++entry.draws;entry.panes+=panes;entry.drawn+=drawn;entry.unrecordable+=!recordable;
        return;
    }
}
extern "C" void duskScreenTapeNoteOwnerTag(const void* owner,unsigned long long tag){
    if(auto* c=dusk::native::ownerCountOf(owner))c->tag=tag;
}
namespace dusk::native {
namespace {
int beginSynced(const void* screen,unsigned long fingerprintA,unsigned long fingerprintB,int recordable);
int endSynced();
// Alpha 26, game thread: with keep, a queued replay only of a recording whose
// storages are pinned for this picture (no eviction, spare release or move
// can refuse it on the drawing side); the others are recorded again.
bool replayPinned(const Tape& t){return t.pinned||!features::on(features::Id::screenKeep);}
// Game side of a queued replay: the job first (it comes after every draw
// issued so far), then the recording's bank words into this thread's bank
// (the next record carries them to the worker's copy), as replay() does.
bool queuedReplay(Tape& t){
    auto* stream=gx::commandStream();
    if(!stream||!stream->finish())return false;
    ScreenJob job{words,t.first,t.count,t.storageSerial,t.indexEpoch,t.cacheEpoch};
    job.slot=std::uint16_t(&t-tapes.data());
    if(features::on(features::Id::screenKeep))job.flags=jobKeep;
    if(!queueGxJob(gxJobScreenTape,&job,sizeof(job)))return false;
    if(!stream->applyChanges({bankWords+t.bankFirst,t.bankCount}))
        OSPanic(__FILE__,__LINE__,"Native retained screen: bank words of a queued replay refused");
    t.used=++useClock;t.usedFrame=frameSerial;
    ++stats.replayed;++queuedReplays;stats.bankWords+=t.bankCount;
    return true;
}
// duskScreenTapeBegin while runs are queued: 2 replay queued, 0 draw the
// screen as plain queued runs, 1 recorded here (after a sync, runs suspended).
int queuedBegin(const void* screen,unsigned long fingerprintA,unsigned long fingerprintB,int recordable){
    // A job the drawing side refused: every recording is made again.
    if(const auto refusals=jobRefusals.load(std::memory_order_acquire);refusals!=seenRefusals){
        seenRefusals=refusals;
        for(auto& t:tapes)if(t.valid){t.valid=false;++stats.dropped;}
    }
    if(mode==ScreenTapeMode::off||!screen||syncedOpen||queuedOpen||gpuCanaryHudTapeRefused()||!storage()){
        ++stats.begins;++stats.plain;++plainWhileQueued;return 0;
    }
    // Verify mode, or Citro3D's context not checked yet (the first screen):
    // the synced path below decides.
    if(mode==ScreenTapeMode::on&&contextKnownUsable){
        ++stats.begins;
        if(!(recordable&1)){++stats.volatileScreens;++plainWhileQueued;return 0;}
        std::uint64_t key{};
        if(!bankKeyNow(key)){++stats.plain;++plainWhileQueued;return 0;}
        Tape* same=find(screen,std::uint32_t(fingerprintA),std::uint32_t(fingerprintB),key);
        if(same&&same->volatileScreen){++stats.volatileScreens;++plainWhileQueued;return 0;}
        if(same&&same->valid){
            // The target and the extent are this thread's; the drawing side
            // checks the texture storage and the resident pools in the job.
            if(same->target!=activeFramebuffer()||std::memcmp(&same->extent,&gx::currentTargetExtent,sizeof(same->extent))){
                ++droppedBy[same->target!=activeFramebuffer()?3:4];
                same->valid=false;++stats.dropped;
            }else if(!replayPinned(*same)){same->valid=false;++stats.dropped;++pinCounts.notPinned;}
            else if(queuedReplay(*same)){auto& h=heatOf(screen);h.misses=0;h.level=0;return 2;}
            else{++stats.plain;++plainWhileQueued;return 0;}
        }
        auto& heat=heatOf(screen);
        if(heat.rest){--heat.rest;++stats.plain;++plainWhileQueued;return 0;}
        if(recyclePending){++stats.plain;++plainWhileQueued;return 0;}
        --stats.begins; // counted again by the synced begin
    }
    // Recorded here: the queue is drawn, this screen's runs are drawn on this
    // thread (into the recording), the queue takes them again after it.
    ++beginSyncs;
    syncGxWorker();
    suspendNativeRuns(true);
    const int result=beginSynced(screen,fingerprintA,fingerprintB,recordable);
    if(result==1){screenSuspended=true;++suspendedRecordings;}
    else suspendNativeRuns(false);
    return result;
}
}
}
extern "C" int duskScreenTapeBegin(const void* screen,unsigned long fingerprintA,unsigned long fingerprintB,int recordable){
    // The painter's draws go to the second-core worker's queue right now
    // (late runs, or the 2D passes with gx-overlap.txt 2): the screen is
    // drawn as plain runs that follow the queue, with no sync (a sync here
    // handed every queued shape to the game thread and the result was the
    // same plain draw). Its counts are the game thread's.
    using namespace dusk::native;
    // C5 (I-HUD-17): inside a HUD pass collected in hudchange verify mode the
    // screen is drawn plainly, after its measure collected what it reads
    // (hud_tape.hpp plainScreens): every such recording then sends the same
    // words for an unchanged screen, whatever its own tape's history.
    if(hudchange::plainScreens)return 0;
    const bool queued=queuedPlain&&nativeRunsDeferred();
    const auto syncsBefore=beginSyncs;
    // Alpha 25: recorded by the drawing side (jobBegin) once Citro3D's
    // context was found usable, unless the screen binds rewritable images.
    const bool jobs=queued&&contextKnownUsable&&!(recordable&2)&&features::on(features::Id::screenJobs);
    const int result=jobs?jobBegin(screen,std::uint32_t(fingerprintA),std::uint32_t(fingerprintB),recordable):
        queued?queuedBegin(screen,fingerprintA,fingerprintB,recordable):beginSynced(screen,fingerprintA,fingerprintB,recordable);
    countBegin(screen,std::uint32_t(fingerprintA),std::uint32_t(fingerprintB),result,beginSyncs!=syncsBefore);
    return result;
}
namespace dusk::native {
namespace {
// The shared-state audit takes this one as a barrier: syncGxWorker() first.
[[gnu::noinline]] int beginSynced(const void* screen,unsigned long fingerprintA,unsigned long fingerprintB,int recordable){
    // As the HUD tape: a screen starts behind everything queued for the
    // second-core worker and ends with its own shapes drawn.
    syncGxWorker();
    ++stats.begins;
    // Inside a HUD tape recording too: the words of a replay or of a new
    // recording are then part of that pass.
    if(mode==ScreenTapeMode::off||!screen||recording.active||queuedOpen||platformGpuOwner()!=OSGetCurrentThread()||
       gpuCanaryHudTapeRefused()||!tapeContextUsable()||!storage()||nativeRunsDeferred()){++stats.plain;return 0;}
    contextKnownUsable=true;
    if(!(recordable&1)){++stats.volatileScreens;return 0;}
    const auto a=std::uint32_t(fingerprintA),b=std::uint32_t(fingerprintB);
    recording.verify=nullptr;
    if(!bankKeyNow(recording.bankKey)){++stats.plain;return 0;}
    Tape* same=find(screen,a,b,recording.bankKey);
    if(same){
        if(same->volatileScreen){++stats.volatileScreens;return 0;}
        if(same->valid){
            if(!sameSurroundings(*same,features::on(features::Id::screenKeep))){same->valid=false;++stats.dropped;}
            else if(mode==ScreenTapeMode::verify)recording.verify=same;
            else{
                if(const int ran=replay(*same)){auto& h=heatOf(screen);h.misses=0;h.level=0;return ran;}
                // No room in the command buffer for it here: drawn, and kept.
                ++stats.plain;return 0;
            }
        }
    }
    auto& heat=heatOf(screen);
    if(heat.rest){--heat.rest;++stats.plain;return 0;}
    auto* stream=gx::commandStream();
    if(!stream||!stream->finish()||recyclePending){++stats.plain;return 0;}
    // Where the recording goes. A verification keeps the recording it checks
    // and uses no slot; a dropped recording of the same fingerprint gives its
    // own slot; otherwise the owner's older recording or a free slot.
    Tape* slot=recording.verify?nullptr:same&&same->usedFrame!=frameSerial?same:claim(screen);
    if(!recording.verify&&!slot){++stats.plain;return 0;}
    // Its old vertices are written over when they are not in this frame's
    // command lists and the region is a real one.
    // Alpha 32: and not under a HUD tape that already ran this frame with the
    // old words of this screen (hudTapeScreenRewrite; the item wheel freeze).
    const bool inPlace=slot&&slot->owner==screen&&slot->usedFrame!=frameSerial&&slot->geometryCapacity>=256&&
        hudTapeScreenRewrite(slot->geometryAt,slot->geometryCapacity);
    if(!(inPlace?beginGxScreenGeometry(slot->geometryAt,slot->geometryCapacity):beginGxScreenGeometry())){
        if(!inPlace)recyclePending=true;
        ++stats.plain;return 0;
    }
    // From here the slot's old recording is gone: its vertices may be written over.
    if(slot)slot->valid=false;
    if(mode==ScreenTapeMode::verify)normalizeContext();
    // P19: the blend constant no pane reads starts every recording equal.
    resetPicaBlendConstant();
    platformHoldGpuChunks(true);
    tapeMarkContextChanged();
    recording.active=true;recording.volatileTexture=false;
    recording.owner=screen;recording.a=a;recording.b=b;recording.slot=slot;recording.inPlace=inPlace;
    u32 size{};GPUCMD_GetBuffer(&recording.buffer,&size,&recording.offset);
    recording.spanSerial=platformGpuSpanSerial();
    recording.copySerial=gxCopySerial;recording.storageSerial=gxTextureStorageSerial;recording.target=activeFramebuffer();
    recording.queued=false;
    *bankBefore=stream->registers();
    startXfTracking(*stream);
    syncedOpen=true;
    return 1;
}
}
}
extern "C" int duskScreenTapeEnd(void){
    if(dusk::native::queuedOpen)return dusk::native::jobEnd();
    const int result=dusk::native::endSynced();
    // A recording made while the painter's runs went to the queue: they go
    // there again from here.
    if(dusk::native::screenSuspended){dusk::native::screenSuspended=false;dusk::native::suspendNativeRuns(false);}
    return result;
}
namespace dusk::native {
namespace {
// The shared-state audit takes this one as a barrier: syncGxWorker() first.
[[gnu::noinline]] int endSynced(){
    syncGxWorker();
    if(!recording.active)return 0;
    recording.active=false;syncedOpen=false;
    auto* stream=gx::commandStream();
    const bool flushed=stream&&stream->finish();
    stopXfTracking(stream);
    // The list that carries this screen, kept or not: its state was sent whole.
    gpuCanaryHudTapeList();
    platformHoldGpuChunks(false);
    std::size_t geometryAt{},geometryBytes{};
    const bool geometry=endGxScreenGeometry(geometryAt,geometryBytes);
    auto& heat=heatOf(recording.owner);
    // A recording that was not replayed since the last one: after a few in a
    // row (kept or refused) the caller is told the owner keeps changing.
    auto missed=[&]{if(++heat.misses>=missesBeforeRest){heat.misses=0;return 1;}return 0;};
    Tape* const slot=recording.slot;
    // A slot whose old vertices were written over holds nothing any more; the
    // region stays its own for the next recording of this owner.
    auto abandon=[&]{if(slot&&recording.inPlace){slot->valid=false;slot->volatileScreen=false;slot->a=slot->b=0;}};
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    // The words of this screen are one unbroken run of the frame's span.
    if(!flushed||buffer!=recording.buffer||offset<recording.offset||platformGpuSpanSerial()!=recording.spanSerial){abandon();++stats.refusedSpan;return missed();}
    // A texture retired or re-housed, a copy or a target change in the screen.
    if(gxCopySerial!=recording.copySerial||gxTextureStorageSerial!=recording.storageSerial||activeFramebuffer()!=recording.target){abandon();++stats.refusedState;return missed();}
    if(!geometry){
        // Over the end of the buffer (ask for a recycle) or of the reused
        // region (the next recording of this owner takes a new one).
        abandon();++stats.refusedGeometry;
        if(recording.inPlace)slot->geometryCapacity=0;else recyclePending=true;
        return missed();
    }
    const u32 count=offset-recording.offset;
    if(count>stats.largestWords)stats.largestWords=count;
    if(const Tape* kept=recording.verify){
        recording.verify=nullptr;
        verifyRecording(*kept,buffer+recording.offset,count,geometryAt,stats);
        return 0;
    }
    auto& t=*slot;
    // What the slot keeps for itself across recordings: its regions.
    const bool own=t.owner==recording.owner;
    const u32 oldFirst=own?t.first:0,oldCapacity=own?t.capacity:0,oldBankFirst=own?t.bankFirst:0,oldBankCapacity=own?t.bankCapacity:0;
    const std::size_t oldGeometryAt=own?t.geometryAt:0,oldGeometryCapacity=own?t.geometryCapacity:0;
    t={};
    t.owner=recording.owner;t.a=recording.a;t.b=recording.b;t.bankKey=recording.bankKey;t.used=++useClock;t.usedFrame=frameSerial;
    t.first=oldFirst;t.capacity=oldCapacity;t.bankFirst=oldBankFirst;t.bankCapacity=oldBankCapacity;
    if(recording.inPlace){t.geometryAt=oldGeometryAt;t.geometryCapacity=oldGeometryCapacity;}
    else{t.geometryAt=geometryAt;t.geometryCapacity=geometryBytes;}
    if(recording.volatileTexture){
        // Known for this fingerprint: not recorded again until it changes.
        t.volatileScreen=true;++stats.volatileScreens;return 0;
    }
    // The changed bank words: into the slot's own run when they fit, else a new one.
    bool bankOkay=false;
    const unsigned bankCount=stream->collectChanges(*bankBefore,{bankChanged,bankWordsPerTape},bankOkay,&xfWritten);
    if(!bankOkay){++stats.refusedState;return missed();}
    if(bankCount>t.bankCapacity){
        if(bankCount>bankPoolWords-bankUsed){++stats.refusedSize;recyclePending=true;return 0;}
        t.bankFirst=bankUsed;t.bankCapacity=bankCount;bankUsed+=bankCount;
    }
    if(count>t.capacity){
        if(count>poolWords-wordsUsed){++stats.refusedSize;recyclePending=true;return 0;}
        t.first=wordsUsed;t.capacity=count;wordsUsed+=count;
    }else if(own)++stats.inPlace;
    // An empty screen (every pane hidden) is a valid, empty recording.
    std::memcpy(words+t.first,buffer+recording.offset,count*sizeof(u32));
    std::memcpy(bankWords+t.bankFirst,bankChanged,bankCount*sizeof(gx::BankWord));
    t.count=count;t.bankCount=bankCount;
    t.storageSerial=gxTextureStorageSerial;t.indexEpoch=residentIndexEpoch();t.cacheEpoch=cacheEpoch();
    t.extent=gx::currentTargetExtent;t.target=activeFramebuffer();
    t.imagesKnown=t.ownGeometry=false;
    // Noted whatever the switch says now: a recording made while it was off
    // (a measurement without it) is replayed after it is back on.
    noteReferences(t,words+t.first,count,keepCounts);
    // Valid from here, in this picture too: its storages are pinned now (this
    // thread draws after the sync), as the frame begin pins the others.
    t.pinned=features::on(features::Id::screenKeep)&&t.imagesKnown&&pinTapeImages(t.images);
    t.valid=true;
    ++stats.recorded;
    return missed();
}
// Alpha 25: recordings made by the thread that draws. With the painter's
// draws queued for the second-core worker (gx-overlap.txt 2), a screen to be
// recorded used to sync first (queuedBegin): the game thread then drew every
// shape still queued in the worker's place, 5.9 ms a picture in the owner's
// Alpha 24 dialogue zone (F_SP117 room 1) and 1.2 ms on average in his 24
// rooms (sync site queuedBegin, `Native GX worker sync sites`). Here the
// screen is drawn as queued runs between two jobs, as the HUD tape records
// its pass: the drawing side opens the recording in the first
// (drawRecordingBegin), the screen's runs follow it in the queue, and the
// second keeps the words (drawRecordingEnd). The game thread keeps what it
// owns in the slot: owner, fingerprint, use, target, extent and the bank
// words, which it collects itself from its own bank (the runs carry the same
// words to the worker's copy). The drawing side answers in `result`, which
// the game thread reads at the next frame begin (resolveQueuedRecordings);
// the recording is replayed from the picture after it, as a synced one.
// Screens that bind an image the game can rewrite keep the synced path (its
// check needs this picture's measured images, the game thread's table).
// features::Id::screenJobs; off: the synced recording of Alpha 15.
int jobBegin(const void* screen,std::uint32_t a,std::uint32_t b,int recordable){
    if(const auto refusals=jobRefusals.load(std::memory_order_acquire);refusals!=seenRefusals){
        seenRefusals=refusals;
        for(auto& t:tapes)if(t.valid){t.valid=false;++stats.dropped;}
    }
    ++stats.begins;
    if(mode==ScreenTapeMode::off||!screen||syncedOpen||queuedOpen||gpuCanaryHudTapeRefused()||!storage()){
        ++stats.plain;++plainWhileQueued;return 0;
    }
    if(!(recordable&1)){++stats.volatileScreens;++plainWhileQueued;return 0;}
    std::uint64_t key{};
    if(!bankKeyNow(key)){++stats.plain;++plainWhileQueued;return 0;}
    Tape* same=find(screen,a,b,key);
    if(same&&same->volatileScreen){++stats.volatileScreens;++plainWhileQueued;return 0;}
    const Tape* verify=nullptr;
    if(same&&same->valid){
        // The target and the extent are this thread's; the drawing side
        // checks the texture storage and the resident pools in the job.
        if(same->target!=activeFramebuffer()||std::memcmp(&same->extent,&gx::currentTargetExtent,sizeof(same->extent))){
            ++droppedBy[same->target!=activeFramebuffer()?3:4];
            same->valid=false;++stats.dropped;
        }else if(!replayPinned(*same)){same->valid=false;++stats.dropped;++pinCounts.notPinned;}
        else if(mode==ScreenTapeMode::verify)verify=same;
        else if(queuedReplay(*same)){auto& h=heatOf(screen);h.misses=0;h.level=0;return 2;}
        else{++stats.plain;++plainWhileQueued;return 0;}
    }
    auto& heat=heatOf(screen);
    if(!verify&&heat.rest){--heat.rest;++stats.plain;++plainWhileQueued;return 0;}
    auto* stream=gx::commandStream();
    if(!stream||!stream->finish()||recyclePending){++stats.plain;++plainWhileQueued;return 0;}
    // The slot as beginSynced chooses it; a slot claimed in this picture is
    // never one a queued replay of this picture reads.
    Tape* slot=verify?nullptr:same&&same->usedFrame!=frameSerial?same:claim(screen);
    if(!verify&&!slot){++stats.plain;++plainWhileQueued;return 0;}
    const bool sameOwner=slot&&slot->owner==screen;
    ScreenJob job{};
    job.kind=jobRecordBegin;job.owner=screen;
    job.slot=std::uint16_t((verify?verify:slot)-tapes.data());
    job.flags=std::uint8_t((sameOwner&&slot->usedFrame!=frameSerial?jobInPlace:0)|(sameOwner?jobSameOwner:0)|(verify?jobVerify:0)|
                           (mode==ScreenTapeMode::verify?jobNormalize:0));
    if(!queueGxJob(gxJobScreenTape,&job,sizeof(job))){++stats.plain;++plainWhileQueued;return 0;}
    if(slot){
        // From here the slot's old recording is gone (the drawing side may
        // write its vertices over); its bank run stays its owner's.
        const u32 bankFirst=sameOwner?slot->bankFirst:0,bankCapacity=sameOwner?slot->bankCapacity:0;
        slot->owner=screen;slot->a=a;slot->b=b;slot->bankKey=key;slot->valid=false;slot->volatileScreen=false;
        slot->bankFirst=bankFirst;slot->bankCapacity=bankCapacity;slot->bankCount=0;
        slot->used=++useClock;slot->usedFrame=frameSerial;slot->target=activeFramebuffer();slot->extent=gx::currentTargetExtent;
        slot->pending=true;slot->bankFailed=false;slot->result=0;
    }
    queuedOpen=true;queuedSlot=slot;queuedVerify=verify;queuedOwner=screen;
    *bankBefore=stream->registers();
    startXfTracking(*stream);
    ++queuedRecordings;
    return 1;
}
// The end of a queued recording on the game thread: its bank words, then the
// job that keeps the words. As endSynced, 1 when the owner was recorded
// several times in a row without a replay.
int jobEnd(){
    queuedOpen=false;
    auto* stream=gx::commandStream();
    const bool flushed=stream&&stream->finish();
    stopXfTracking(stream);
    Tape* const slot=queuedSlot;
    queuedSlot=nullptr;queuedVerify=nullptr;
    if(slot){
        bool bankOkay=false;
        const unsigned bankCount=flushed?stream->collectChanges(*bankBefore,{bankChanged,bankWordsPerTape},bankOkay,&xfWritten):0;
        if(!bankOkay)slot->bankFailed=true;
        else if(bankCount>slot->bankCapacity&&bankCount>bankPoolWords-bankUsed){slot->bankFailed=true;recyclePending=true;}
        else{
            if(bankCount>slot->bankCapacity){slot->bankFirst=bankUsed;slot->bankCapacity=bankCount;bankUsed+=bankCount;}
            std::memcpy(bankWords+slot->bankFirst,bankChanged,bankCount*sizeof(gx::BankWord));
            slot->bankCount=bankCount;
        }
    }
    ScreenJob job{};job.kind=jobRecordEnd;
    // Not queued (the queue stopped accepting): after a sync this thread is
    // the drawing side and ends the recording itself.
    if(!queueGxJob(gxJobScreenTape,&job,sizeof(job))){syncGxWorker();runScreenTapeJob(&job,sizeof(job));}
    if(!slot)return 0;
    auto& heat=heatOf(queuedOwner);
    if(++heat.misses>=missesBeforeRest){heat.misses=0;return 1;}
    return 0;
}
// Drawing side: the first job of a queued recording (jobBegin).
void drawRecordingBegin(const ScreenJob& job){
    const bool verifying=job.flags&jobVerify;
    Tape* const slot=verifying?nullptr:&tapes[job.slot];
    if(recording.active||!tapeContextUsable()){++drawingStats.plain;return;}
    if(slot&&!(job.flags&jobSameOwner)){slot->first=slot->capacity=0;slot->geometryAt=slot->geometryCapacity=0;}
    // Its old vertices are written over when they are not in this frame's
    // command lists and the region is a real one (as beginSynced).
    // Alpha 32: hudTapeScreenRewrite as beginSynced (the item wheel freeze).
    const bool inPlace=slot&&(job.flags&jobInPlace)&&slot->geometryCapacity>=256&&
        hudTapeScreenRewrite(slot->geometryAt,slot->geometryCapacity);
    if(!(inPlace?beginGxScreenGeometry(slot->geometryAt,slot->geometryCapacity):beginGxScreenGeometry())){
        if(!inPlace)drawingRecycle=true;
        ++drawingStats.plain;return;
    }
    if(job.flags&jobNormalize)normalizeContext();
    resetPicaBlendConstant(); // P19, as beginSynced
    platformHoldGpuChunks(true);
    tapeMarkContextChanged();
    recording.active=true;recording.queued=true;recording.volatileTexture=false;
    recording.owner=job.owner;recording.slot=slot;recording.inPlace=inPlace;recording.sameOwner=job.flags&jobSameOwner;
    recording.verify=verifying?&tapes[job.slot]:nullptr;
    u32 size{};GPUCMD_GetBuffer(&recording.buffer,&size,&recording.offset);
    recording.spanSerial=platformGpuSpanSerial();
    recording.copySerial=gxCopySerial;recording.storageSerial=gxTextureStorageSerial;recording.target=activeFramebuffer();
}
// Drawing side: the second job; every run of the screen was drawn before it.
// The checks are endSynced's.
void drawRecordingEnd(){
    if(!recording.active||!recording.queued)return;
    recording.active=false;recording.queued=false;
    // The list that carries this screen, kept or not: its state was sent whole.
    gpuCanaryHudTapeList();
    platformHoldGpuChunks(false);
    std::size_t geometryAt{},geometryBytes{};
    const bool geometry=endGxScreenGeometry(geometryAt,geometryBytes);
    Tape* const slot=recording.slot;
    const Tape* const kept=recording.verify;
    recording.verify=nullptr;
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(buffer!=recording.buffer||offset<recording.offset||platformGpuSpanSerial()!=recording.spanSerial){++drawingStats.refusedSpan;return;}
    if(gxCopySerial!=recording.copySerial||gxTextureStorageSerial!=recording.storageSerial||activeFramebuffer()!=recording.target){++drawingStats.refusedState;return;}
    if(!geometry){
        ++drawingStats.refusedGeometry;
        if(recording.inPlace)slot->geometryCapacity=0;else drawingRecycle=true;
        return;
    }
    const u32 count=offset-recording.offset;
    if(count>drawingStats.largestWords)drawingStats.largestWords=count;
    if(kept){verifyRecording(*kept,buffer+recording.offset,count,geometryAt,drawingStats);return;}
    if(!recording.inPlace){slot->geometryAt=geometryAt;slot->geometryCapacity=geometryBytes;}
    if(recording.volatileTexture){slot->result=2;++drawingStats.volatileScreens;return;}
    if(count>slot->capacity){
        if(count>poolWords-wordsUsed){++drawingStats.refusedSize;drawingRecycle=true;return;}
        slot->first=wordsUsed;slot->capacity=count;wordsUsed+=count;
    }else if(recording.sameOwner)++drawingStats.inPlace;
    std::memcpy(words+slot->first,buffer+recording.offset,count*sizeof(u32));
    slot->count=count;
    slot->storageSerial=gxTextureStorageSerial;slot->indexEpoch=residentIndexEpoch();slot->cacheEpoch=cacheEpoch();
    slot->imagesKnown=slot->ownGeometry=false;
    noteReferences(*slot,words+slot->first,count,drawingKeepCounts);
    slot->result=1;
    ++drawingStats.recorded;
}
// Frame begin, the worker idle: the drawing side's answers become the game
// thread's slots and counts.
void resolveQueuedRecordings(){
    for(auto& t:tapes){
        if(!t.pending)continue;
        t.pending=false;
        if(t.result==1&&!t.bankFailed)t.valid=true;
        else if(t.result==2){t.volatileScreen=true;++stats.volatileScreens;}
        t.result=0;
    }
    stats.recorded+=drawingStats.recorded;stats.inPlace+=drawingStats.inPlace;stats.plain+=drawingStats.plain;
    stats.refusedSpan+=drawingStats.refusedSpan;stats.refusedState+=drawingStats.refusedState;
    stats.refusedGeometry+=drawingStats.refusedGeometry;stats.refusedSize+=drawingStats.refusedSize;
    stats.verified+=drawingStats.verified;stats.verifyMismatches+=drawingStats.verifyMismatches;
    stats.largestWords=std::max(stats.largestWords,drawingStats.largestWords);
    drawingStats={};
    if(drawingRecycle){drawingRecycle=false;recyclePending=true;}
    keepCounts.noted+=drawingKeepCounts.noted;keepCounts.imagesKnown+=drawingKeepCounts.imagesKnown;
    keepCounts.ownGeometry+=drawingKeepCounts.ownGeometry;keepCounts.keptStorage+=drawingKeepCounts.keptStorage;
    keepCounts.keptPools+=drawingKeepCounts.keptPools;keepCounts.unlisted+=drawingKeepCounts.unlisted;
    for(unsigned n=0;n<3;++n)keepCounts.unknownWhy[n]+=drawingKeepCounts.unknownWhy[n];
    drawingKeepCounts={};
    for(unsigned n=0;n<refusedBy.size();++n)refusedBy[n]+=drawingRefusedBy[n];
    drawingRefusedBy={};
    // A texture storage or pool event since a recording was made: the ones it
    // does not touch are carried over now (later checks are the quick ones),
    // the others dropped here rather than refused in a queued replay, which
    // leaves the screen out of that picture.
    const std::uint32_t storageSerial=gxTextureStorageSerial;
    const std::uint32_t since=housekeptSerial;housekeptSerial=storageSerial;
    if(!features::on(features::Id::screenKeep))return;
    const std::uint32_t indexEpoch=residentIndexEpoch(),poolEpoch=cacheEpoch();
    // One pass over the log for every recording made or checked since the
    // last frame begin.
    const auto retired=retiredSince(since);
    for(auto& t:tapes){
        if(!t.valid)continue;
        const bool storageStale=t.storageSerial!=storageSerial,poolsStale=t.indexEpoch!=indexEpoch||t.cacheEpoch!=poolEpoch;
        if(!storageStale&&!poolsStale)continue;
        const bool imagesKept=!storageStale||(t.imagesKnown&&(std::int32_t(t.storageSerial-since)>=0?retired.complete&&!readsAny(t,retired):imagesStill(t)));
        if(!imagesKept||(poolsStale&&!t.ownGeometry)){
            t.valid=false;++stats.dropped;++droppedBy[imagesKept?1:0];continue;
        }
        if(storageStale){t.storageSerial=storageSerial;++keepCounts.keptStorage;}
        if(poolsStale){t.indexEpoch=indexEpoch;t.cacheEpoch=poolEpoch;++keepCounts.keptPools;}
    }
}
}
// gxJobScreenTape (gx_worker_sync.hpp): a queued replay, on the thread that
// draws, in the job's place in the queue.
void runScreenTapeJob(const void* arguments,std::size_t bytes){
    ScreenJob job;
    if(bytes!=sizeof(job))return;
    std::memcpy(&job,arguments,sizeof(job));
    if(job.kind==jobRecordBegin){drawRecordingBegin(job);return;}
    if(job.kind==jobRecordEnd){drawRecordingEnd();return;}
    bool storageSame=job.storageSerial==gxTextureStorageSerial,poolsSame=job.indexEpoch==residentIndexEpoch()&&job.cacheEpoch==cacheEpoch();
    unsigned cause=job.flags&jobKeep?refusedUnknown:refusedKeepOff;
    if(job.flags&jobKeep){
        // The slot of a valid recording: its references are the drawing
        // side's and stay as they are while it can be replayed.
        const Tape& t=tapes[job.slot];
        if(!storageSame&&imagesStill(t,&cause)){storageSame=true;++drawingKeepCounts.keptStorage;}
        if(!poolsSame&&t.ownGeometry){poolsSame=true;++drawingKeepCounts.keptPools;}
    }
    if(!storageSame||!poolsSame||!job.words){
        ++drawingRefusedBy[!job.words?refusedWords:!storageSame?cause:refusedPools];
        jobRefusals.fetch_add(1,std::memory_order_release);return;
    }
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(!buffer||size<offset||size-offset<job.count+reserveWords){++drawingRefusedBy[refusedRoom];jobRefusals.fetch_add(1,std::memory_order_release);return;}
    if(job.count){
        if(job.flags&jobKeep){const Tape& t=tapes[job.slot];if(t.imagesKnown)touchImages(t.images);}
        GPUCMD_AddRawCommands(job.words+job.first,job.count);
        platformMarkGpuRawDraws();
        gpuCanaryHudTapeList();
        tapeMarkContextChanged();
        // Other draws ran on the PICA: shape replays must not continue across it.
        ++gxPicaStateSerial;
    }
    jobReplays.fetch_add(1,std::memory_order_relaxed);
}
}
extern "C" void duskScreenTapeRest(const void* screen){
    if(!screen)return;
    // Each rest in a row without a replay is twice as long (up to 192 draws).
    auto& heat=heatOf(screen);
    heat.misses=0;heat.rest=std::uint8_t(restDraws<<heat.level);
    if(heat.level<3)++heat.level;
}
extern "C" void duskScreenTapeForget(const void* screen){
    if(!screen)return;
    // The slots stay the owner's (their regions are reused by a screen at the
    // same address); what they hold is no longer replayed.
    for(auto& t:tapes)if(t.owner==screen){t.valid=false;t.volatileScreen=false;t.a=t.b=0;}
}
extern "C" void duskScreenTapeVolatileTexture(unsigned long long handle){
    if(!recording.active)return;
    // A queued recording is made of screens whose measure read no image the
    // game rewrites (jobBegin); one bound anyway was unknown to the measure.
    if(recording.queued){recording.volatileTexture=true;return;}
    for(const auto& image:measuredImages)if(image.picture==frameSerial&&image.handle==handle)return;
    recording.volatileTexture=true;
}
