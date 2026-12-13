#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include "entry_window.hpp"
#include "vertex_store.hpp"
// The label of what the game thread issues next (gx_front_wrap.cpp).
extern "C" void duskNativePaintOwner(unsigned owner);
#if defined(__3DS__)
extern "C" unsigned char dusk_native_tls_cache;
#endif
namespace dusk::native {
enum class GxProfilePart:unsigned { command,texture,decode,vertices,submit,wait,stream,copy,encode,vertexDecode,vertexTransform,vertexLighting,vertexFog,gamePaint,gameUpdate,gameDraw,arrayValidate,vertexRigid,vertexCpu,vertexPosition,fusedConvert,fusedCheckedFlush,count };
struct GxProfileTotals {
    std::array<std::uint64_t,unsigned(GxProfilePart::count)> ticks{},calls{};
    std::uint64_t decodedBytes{},evictions{};
    std::uint64_t vertices{},litVertices{},fogVertices{},rigidVertices{},rigidDecodedVertices{},compactVertices{},positionOnlyVertices{};
};
inline GxProfileTotals gxProfileTotals;
inline bool gxSparseVertexProfiling{};
// Diagnostic (SD file profile-owner.txt, a profile name + 1; 0: everyone): on
// a profiled picture the named timers of a J3D material packet run only for
// the packets of this owner's models, so "Native painter j3d.*" lines say
// where one actor's paint goes (254: Link). Read once at start; game thread.
inline std::uint16_t gxNamedProfileOwner{};
inline bool gxProfileEveryFrame{};
inline bool gxVertexLayoutTracing{};
// Diagnostic: restrict named/part timers to one draw class (-1 all, 2 ortho, 3 persp).
inline int gxProfileClassFilter=-1;
std::uint64_t gxProfileTick();
// The entry window (entry_window.hpp) also turns the scopes on, and while it
// is open each one keeps its exclusive time per thread (`windowed`; the stack
// of open scopes is per thread and refuses at maxDepth: that scope's time then
// stays with its parent).
static_assert(unsigned(GxProfilePart::count)<=entry::partSyncWait,"entry window part table");
struct GxProfileScope {
#if defined(__3DS__)
    unsigned part;std::uint64_t start;bool active,windowed{};
    entry::Stack* local{};
    explicit GxProfileScope(GxProfilePart p):GxProfileScope(p,gxSparseVertexProfiling||gxProfileEveryFrame,true){}
    GxProfileScope(GxProfilePart p,bool enabled):GxProfileScope(p,enabled,enabled){}
    GxProfileScope(GxProfilePart p,bool enabled,bool observe):part(unsigned(p)),start(0),active(enabled){
        if(observe&&entry::active()){
            auto& stack=entry::stack;
            windowed=stack.push();
            if(windowed&&dusk_native_tls_cache)local=&stack;
        }
        if(active||windowed)start=gxProfileTick();
    }
    ~GxProfileScope(){
        if(active||windowed){
            const auto elapsed=gxProfileTick()-start;
            if(active){gxProfileTotals.ticks[part]+=elapsed;++gxProfileTotals.calls[part];}
            if(windowed)entry::scopeEnd(local?*local:entry::stack,part,elapsed);
        }
    }
#else
    explicit GxProfileScope(GxProfilePart,bool=true){}
#endif
};
// Sparse native painter attribution. Entries are static call sites, not assets.
struct GxNamedProfileEntry {const char* name{};std::uint64_t ticks{},calls{};};
// 192: 125 names were in use (Alpha 14 m3 logs) and logic.txt split adds 12.
inline std::array<GxNamedProfileEntry,256> gxNamedProfiles{};
// Draw classification on sparse frames: 0 static rigid GPU, 1 dynamic rigid
// GPU, 2 orthographic CPU (2D), 3 perspective CPU, 4 culled/rejected/other.
inline std::array<std::uint64_t,5> gxDrawClassTicks{},gxDrawClassCount{};
// Sparse frames: the vertex decodes of the multi-texture route by vertex
// format (the plan's attribute list), to see which draws the decode time of a
// picture belongs to. `reused` counts the draws answered by the static cache.
struct GxDecodeCensusEntry {std::uint32_t kind{},draws{},vertices{},reused{};std::uint64_t ticks{};char text[76]{};};
inline std::array<GxDecodeCensusEntry,12> gxDecodeCensus{};
// Serialized FIFO commands executed through the incremental stream, by opcode.
inline std::array<std::uint32_t,256> gxFifoOpcodeCounts{},gxFifoOpcodeBytes{};
// Atomic: the second-core worker (gx_worker.hpp) can meet a scope for the
// first time while the game thread meets another.
inline std::atomic<unsigned> gxNamedProfileCount{};
// Diagnostic: first gate that kept a perspective draw off the GPU paths.
inline std::array<std::uint64_t,16> gxPerspCpuGate{},gxPerspCpuGateVertices{};
// The same since the start, never cleared (the automatic test's zone reports).
inline std::array<std::uint64_t,16> gxPerspCpuGateTotal{},gxPerspCpuGateVerticesTotal{};
// Per-process attribution: ticks and calls on the profiled pictures (the
// sparse diagnostic frames, and the measured dump's burst: gxProcessProfiling).
// Kind 0: a process profile's execute method; 1: its draw method (the models
// it enters); both indexed by profile name and exclusive (a scene that runs
// its children inside its own method is not charged for them). Kind 2: the
// game thread painting the packets of the models a process entered; 3: the
// thread that owns the GPU drawing them (the second-core worker or a
// takeover); both indexed by owner (profile name + 1; 0: nobody's model, as
// the sky, grass, particles and the 2D lists).
// Alpha 27: "nobody's model" was 6 to 16 ms of the worker and up to 6 ms of
// the painter in every room of the Alpha 24 console run and nothing said
// what it was. What has no process is now labelled by what it is, with an
// owner of its own from gxUnownedBase on (GxUnowned): the painter pass it
// is issued in (kind 2: the pass's own time outside its packets, and its
// packets that are not J3D shapes; kind 3: the worker drawing the runs
// issued there), each queued job, and the worker's queue records between
// two draws. Owner 0 is left for what none of these reaches.
inline constexpr unsigned gxProcessProfileCapacity=832,gxProcessKinds=4;
inline constexpr unsigned gxUnownedBase=800;
// + GpuPhase (gpu_sync.hpp: frame, sky, world, shadows, actors, translucent,
// particles, effects, 2d) for a painter pass; the rest below.
enum GxUnowned : unsigned {gxUnownedPasses=0,gxUnownedOutside=9,
    // + the job (gx_worker_sync.hpp gxJob...: 1 to 9).
    gxUnownedJobs=10,
    // The worker (or a takeover) between two draws: bank deltas, array
    // records and the register operations of native packets.
    gxUnownedQueue=20,
    // Packets with a class of their own (set in their draw method).
    gxUnownedGrass=21,gxUnownedFlowers,gxUnownedClouds,gxUnownedSkyEffects,gxUnownedWeather,gxUnownedLines,gxUnownedCloth,
    // The painter's own parts: the frame's begin (with the wait for the
    // 30 Hz tick in a room that paints faster), its end, a frame capture.
    gxUnownedFrameBegin=28,gxUnownedFrameEnd,gxUnownedCapture,
    gxUnownedCount=32};
static_assert(gxUnownedBase+gxUnownedCount<=gxProcessProfileCapacity);
// Game thread: the label of what is issued now without a model (the pass).
inline std::uint16_t gxUnownedNow{};
// Ticks charged to painted packets (kind 2) so far (game thread) and to
// replayed draws (kind 3; the thread that consumes the queue): a pass and a
// queue record charge their own time less these.
inline std::uint32_t gxPacketTicksSum{},gxReplayTicksSum{};
inline std::array<std::array<std::uint32_t,gxProcessProfileCapacity>,gxProcessKinds> gxProcessTicks{};
inline std::array<std::array<std::uint16_t,gxProcessProfileCapacity>,gxProcessKinds> gxProcessCalls{};
// Measured dump (game_startup.cpp): the process timers alone, every picture.
inline bool gxProcessProfiling{};
// Ticks of the process scopes that ended inside the open one (game thread).
inline std::uint64_t gxProcessChildTicks{};
// Owner (profile name + 1) of what is being drawn. Entry: the process whose
// draw method runs, kept on each model it enters (J3DModel::mNativeOwner).
// Paint: the model whose shape the game thread issues. Replay: the queued
// shape the GPU-owning thread draws. The GPU job of a one-draw command list
// carries the owner of its draw (gpu_sync_ctru.cpp, ctru_gxqueue.c).
// With gxOwnerCounting (the measured pictures that send one draw per list):
// the draws and indices each owner sent (every C3D_DrawElements passes the
// wrapper of gpu_canary_ctru.cpp, on the thread that owns the GPU).
inline std::atomic<bool> gxOwnerCounting{};
inline std::array<std::uint32_t,gxProcessProfileCapacity> gxOwnerIndices{};
inline std::array<std::uint16_t,gxProcessProfileCapacity> gxOwnerDraws{};
inline std::uint16_t gxEntryOwner{},gxReplayOwner{};
// Per thread: during a run of the second painter (gx_front.hpp) the game
// thread labels the next packet while the front thread queues a shape under
// the label that travelled with it.
inline thread_local std::uint16_t gxPaintOwner{};
inline bool gxReplaying{};
inline unsigned gxDrawOwnerNow(){return gxReplaying?gxReplayOwner:gxPaintOwner;}
// The shadow caster pass (gx_pica.cpp runCasterPass) is running: its indices
// are also summed apart (the shadow image's share of the vertex work).
inline bool gxCasterPassNow{};
inline std::uint32_t gxCasterIndices{};
// With gxVertexStoreCounting too (only the gpu stage of a measurement: the
// count reads every index again, about sixty steps each): of the indices it
// saw (`counted`: the owner counters above are emptied by a test tour at
// every picture, these are not), the ones that miss the PICA's store of
// computed vertices if it holds 24 and if it holds 31 (vertex_store.hpp), and
// the distinct vertices of each draw summed: the vertex work of an owner and
// the least any order of its triangles could leave. gxOwnerCounting alone
// stays cheap.
// For the draws of resident rigid records (gxCountResidentDraw, with the
// vertex records at hand) also what could be had: the misses (24 places)
// after ordering the draw's triangles (vertex_order.hpp), its distinct
// vertices after welding equal records (vertex_weld.hpp), and the misses
// after both. A measurement: no draw is changed.
struct GxVertexStoreOwner {
    std::uint32_t counted,misses24,misses31,distinct;
    std::uint32_t resident,residentMisses24,residentDistinct,ordered24,welded,weldedOrdered24;
};
inline std::atomic<bool> gxVertexStoreCounting{};
inline std::array<GxVertexStoreOwner,gxProcessProfileCapacity> gxOwnerVertexStore{};
inline std::array<std::uint32_t,2048> gxVertexStoreSeen{}; // count()'s bits, zero between draws
// `data`: the draw's indices, 16-bit or (`bytes`) 8-bit.
inline void gxCountOwnerDraw(int indices,const void* data,bool bytes){
    if(!gxOwnerCounting.load(std::memory_order_relaxed))[[likely]]return;
    const unsigned current=gxDrawOwnerNow();
    const unsigned owner=current<gxProcessProfileCapacity?current:0;
    gxOwnerIndices[owner]+=std::uint32_t(indices>0?indices:0);++gxOwnerDraws[owner];
    if(gxCasterPassNow)gxCasterIndices+=std::uint32_t(indices>0?indices:0);
    if(indices<=0||!data||!gxVertexStoreCounting.load(std::memory_order_relaxed))return;
    const auto store=bytes?vertex_store::count(static_cast<const std::uint8_t*>(data),unsigned(indices),gxVertexStoreSeen.data())
                          :vertex_store::count(static_cast<const std::uint16_t*>(data),unsigned(indices),gxVertexStoreSeen.data());
    auto& sum=gxOwnerVertexStore[owner];
    sum.counted+=std::uint32_t(indices);sum.misses24+=store.misses24;sum.misses31+=store.misses31;sum.distinct+=store.distinct;
}
// A resident rigid draw about to be issued (the thread that owns the GPU):
// `stride` bytes a vertex record. gx_geometry_pica.cpp.
void gxCountResidentDraw(const void* vertices,unsigned stride,const std::uint16_t* indices,unsigned count);
// Tick sections by process (sections stage): the game-thread sections
// (collision, model calc and entry, camera...) are also summed by the process
// whose execute or draw method they run in, to see where a heavy method's
// time goes. Owner: kind (0 execute, 1 draw) * 1024 + profile + 1; 0 outside
// any process method. Game thread only: written by the process scopes, read
// by GxTickProfileScope.
inline std::uint16_t gxSectionOwner{};
// Freeze guard (freeze_guard_ctru.cpp): where the game thread is, read by a
// watchdog on another core once the pictures stop. Written always (not only
// while profiling): the process method (kind << 16 | profile + 1) and the
// game-thread tick section (GxTickProfileScope index + 1) it is in, and a
// tick heartbeat.
inline volatile std::uint32_t freezeProcessCrumb{};
inline volatile std::uint32_t freezeSectionCrumb{};
inline volatile std::uint32_t freezeHeartbeat{};
struct GxOwnedSection {std::uint32_t key{},ticks{},calls{};};
inline constexpr unsigned gxOwnedSectionCapacity=1024;
inline std::array<GxOwnedSection,gxOwnedSectionCapacity> gxOwnedSections{};
inline unsigned gxOwnedSectionsRefused{};
inline void gxOwnSection(unsigned index,std::uint64_t ticks){
    const std::uint32_t key=(std::uint32_t(gxSectionOwner)<<8|index)+1;
    unsigned slot=(key*2654435761u)>>22;
    for(unsigned probe=0;probe<32;++probe,slot=(slot+1)&(gxOwnedSectionCapacity-1)){
        auto& e=gxOwnedSections[slot];
        if(e.key==key){e.ticks+=std::uint32_t(ticks);++e.calls;return;}
        if(!e.key){e.key=key;e.ticks=std::uint32_t(ticks);e.calls=1;return;}
    }
    ++gxOwnedSectionsRefused;
}
struct GxProcessProfileScope {
#if defined(__3DS__)
    unsigned kind,profile;std::uint64_t start{},outerChildren{};std::uint32_t outerCrumb{};std::uint16_t outerOwner{},outerSectionOwner{};bool active{};
    GxProcessProfileScope(unsigned k,int name):kind(k),profile(unsigned(name)),
        active((gxSparseVertexProfiling||gxProcessProfiling)&&name>=0&&unsigned(name)<gxProcessProfileCapacity){
        if(kind<2){outerCrumb=freezeProcessCrumb;freezeProcessCrumb=kind<<16|((unsigned(name)+1)&0xffffu);}
        if(kind==1){outerOwner=gxEntryOwner;gxEntryOwner=name>=0?std::uint16_t(name+1):std::uint16_t(0);}
        if(active){
            outerChildren=gxProcessChildTicks;gxProcessChildTicks=0;
            // Execute and draw methods run on the game thread; the replay scope
            // (kind 3) runs on the GPU-owning thread and must not touch it.
            if(kind<2){outerSectionOwner=gxSectionOwner;gxSectionOwner=std::uint16_t(kind*1024+profile+1);}
            start=gxProfileTick();
        }
    }
    ~GxProcessProfileScope(){
        if(active){
            const auto elapsed=gxProfileTick()-start;
            gxProcessTicks[kind][profile]+=std::uint32_t(elapsed-std::min(elapsed,gxProcessChildTicks));++gxProcessCalls[kind][profile];
            gxProcessChildTicks=outerChildren+elapsed;
            if(kind<2)gxSectionOwner=outerSectionOwner;
        }
        if(kind==1)gxEntryOwner=outerOwner;
        if(kind<2)freezeProcessCrumb=outerCrumb;
    }
#else
    GxProcessProfileScope(unsigned,int){}
#endif
};
// A painter pass (m_Do_graphic.cpp GX_DEBUG_GROUP; `phase`: its GpuPhase,
// anything else leaves the label of the pass around it): what it issues
// without a model carries its label, and on a measured picture the pass's
// own time, less that of the packets painted inside it, is charged to the
// label (kind 2), so the painter's whole time is in the table.
struct GxPainterPassScope {
#if defined(__3DS__)
    std::uint16_t outer;std::uint32_t packetsBefore{};std::uint64_t start{};bool timed;
    // Not inlined: the painter has about sixty passes and the image has no room.
    [[gnu::noinline]] explicit GxPainterPassScope(unsigned phase):outer(gxUnownedNow),timed(gxProcessProfiling||gxSparseVertexProfiling){
        if(!timed&&!gxOwnerCounting)return;
        gxUnownedNow=phase<gxUnownedCount?std::uint16_t(gxUnownedBase+phase):
            outer?outer:std::uint16_t(gxUnownedBase+gxUnownedOutside);
        duskNativePaintOwner(0);
        if(timed){packetsBefore=gxPacketTicksSum;start=gxProfileTick();}
    }
    [[gnu::noinline]] ~GxPainterPassScope(){
        if(timed){
            const std::uint32_t elapsed=std::uint32_t(gxProfileTick()-start),packets=gxPacketTicksSum-packetsBefore;
            const std::uint32_t own=elapsed-std::min(elapsed,packets);
            gxProcessTicks[2][gxUnownedNow]+=own;++gxProcessCalls[2][gxUnownedNow];
            // A pass around this one is not charged for it again.
            gxPacketTicksSum+=own;
        }
        if(timed||gxOwnerCounting){gxUnownedNow=outer;duskNativePaintOwner(0);}
    }
#else
    explicit GxPainterPassScope(unsigned){}
#endif
};
// One record of the worker's queue (gx_worker.cpp consumeOne), on the
// thread that consumes it: its time less the draws inside it (kind 3).
struct GxQueueRecordScope {
#if defined(__3DS__)
    std::uint32_t drawsBefore{};std::uint64_t start{};bool timed;
    GxQueueRecordScope():timed(gxProcessProfiling){if(timed){drawsBefore=gxReplayTicksSum;start=gxProfileTick();}}
    ~GxQueueRecordScope(){
        if(!timed)return;
        const std::uint32_t elapsed=std::uint32_t(gxProfileTick()-start),draws=gxReplayTicksSum-drawsBefore;
        gxProcessTicks[3][gxUnownedBase+gxUnownedQueue]+=elapsed-std::min(elapsed,draws);++gxProcessCalls[3][gxUnownedBase+gxUnownedQueue];
    }
#else
    GxQueueRecordScope(){}
#endif
};
inline unsigned registerGxNamedProfile(const char* name){
    const unsigned index=gxNamedProfileCount.fetch_add(1);
    if(index<gxNamedProfiles.size())gxNamedProfiles[index].name=name;
    return index;
}
// A local static's thread-safe guard emits a memory barrier on ARM11 even
// after registration. Only sampled draws need the index. Keep the guard
// inside the sampled branch so each site still registers once across cores.
#define DUSK_GX_PROFILE_INDEX(label)                                      \
    (::dusk::native::gxSparseVertexProfiling ? []() -> unsigned {         \
        static const auto index = ::dusk::native::registerGxNamedProfile(label); \
        return index;                                                    \
    }() : ~0u)
inline void resetGxNamedProfiles(){for(auto& e:gxNamedProfiles){e.ticks=0;e.calls=0;}}
struct GxNamedProfileScope {
#if defined(__3DS__)
    unsigned index;std::uint64_t start{};bool active{};
    explicit GxNamedProfileScope(unsigned value):index(value),active(gxSparseVertexProfiling&&value<gxNamedProfiles.size()){
        if(active)start=gxProfileTick();
    }
    ~GxNamedProfileScope(){if(active){auto& e=gxNamedProfiles[index];e.ticks+=gxProfileTick()-start;++e.calls;}}
#else
    explicit GxNamedProfileScope(unsigned){}
#endif
};

// A named section of the game thread's logic and draw phase (d_tick_profile.h):
// also summed by the process method it runs in.
struct GxTickProfileScope {
#if defined(__3DS__)
    unsigned index;std::uint64_t start{};std::uint32_t outerCrumb;bool active{};
    explicit GxTickProfileScope(unsigned value):index(value),outerCrumb(freezeSectionCrumb),active(gxSparseVertexProfiling&&value<gxNamedProfiles.size()){
        freezeSectionCrumb=value+1;
        if(active)start=gxProfileTick();
    }
    ~GxTickProfileScope(){
        freezeSectionCrumb=outerCrumb;
        if(active){
            const auto elapsed=gxProfileTick()-start;
            auto& e=gxNamedProfiles[index];e.ticks+=elapsed;++e.calls;
            if(gxSectionOwner)gxOwnSection(index,elapsed);
        }
    }
#else
    explicit GxTickProfileScope(unsigned){}
#endif
};

// Explicitly stopped span for regions with early returns.
struct GxNamedProfileSpan {
#if defined(__3DS__)
    unsigned index;std::uint64_t start{};bool active{};
    explicit GxNamedProfileSpan(unsigned value):index(value),active(gxSparseVertexProfiling&&value<gxNamedProfiles.size()){
        if(active)start=gxProfileTick();
    }
    void stop(){if(active){auto& e=gxNamedProfiles[index];e.ticks+=gxProfileTick()-start;++e.calls;active=false;}}
    ~GxNamedProfileSpan(){stop();}
#else
    explicit GxNamedProfileSpan(unsigned){}
    void stop(){}
#endif
};
}
