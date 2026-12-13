// P16: the cache rule for the GX list builder (gx_geometry_pica.cpp, the draw
// adapter both the game thread and the second-core worker draw through).
//
// Property: when the GPU runs a command list, every byte any of its draws
// reads (vertices up to the largest index, and the indices) is in RAM with
// the value the CPU had written when the draw was issued: it was flushed
// after its last CPU write, and nothing overwrote it before the GPU ran.
// Replayed recordings (HUD tapes, retained screens) must still read the bytes
// they were recorded with, in any later picture.
//
// The streams are generated here (no recorded stream holds the CPU side: a
// GSP job ring shows the lists, not which bytes were flushed): random
// sequences from fixed seeds over the adapter's whole public surface - clip
// draws, compact records (single, multi-texture, wide), cancelled and shrunk
// reservations, triangle passes and alpha-union meshes whose callbacks submit
// the queue between passes, static meshes, resident index lists and resident
// draws, caster snapshots, HUD tape and retained-screen recordings with their
// replays, arena reclaims under pressure, list submissions and frame
// boundaries. The SDK model (tests/gx_geometry_sdk_model.hpp) keeps a second
// copy of every linear block that only GSPGPU_FlushDataCache updates: a
// write-back cache with no eviction, the strictest case.
//
// Two list submitters exist on the console: the renderer's own (gpu_sync_ctru
// submitGpu: flushGxGeometry, and no submission if it fails) and Citro3D's
// internal splits (frame end, sync transfers), where the wrapped
// GX_ProcessCommandList calls flushGxGeometry and submits whatever it returns
// (`(void)dusk::native::flushGxGeometry()`). Run 1 has GSP accept every
// flush: any stale byte is a counterexample. Run 2 lets GSP refuse flushes at
// random: the wrap tries the flush twice and sends the list anyway (dropping
// it would leave the frame waiting for its interrupt), counting it in
// unflushedGxLists(). Stale bytes read by such a counted list are K-CACHE-1
// (reported, not failing); a stale byte read by any list the code did not
// count fails.
//
// P33 (a), lists from a thread that is not the render owner. The wrap
// publishes the arena only when the calling thread is the render owner
// (renderOwner == OSGetCurrentThread()). The model has three threads (game,
// second-core worker, second-painter front thread); the GPU moves between them
// at random points of a frame, as platformLendGpu/setGxGameParty move it, and
// only the owner draws (I-THR-1). The watermark the wrap flushes is not per
// thread: a list the worker splits publishes the game's earlier draws too.
// A thread that is not the owner never reaches GX_ProcessCommandList: every
// path to it in the tree is behind an owner check (closed-space source check
// in Tools/3ds/test_gx_cache_rule.py), so its attempts are refused here.
// Negative control --foreign-splits: those attempts split the frame anyway
// (an unguarded call site): the wrap skips the flush and the list must give
// stale reads, which then fail.
//
// I-MEM-9, model-shadow casters replayed later in the frame: a caster is
// retained when recorded (retainGxCasterGeometry copies transient arena bytes
// into the caster pages), and the atlas pass replays it after more draws,
// list submissions and arena reclaims (gxGeometryArenaGeneration moves). The
// replay must read exactly the bytes recorded. Negative control --no-retain:
// the transient pointers are kept as they were (before the fix); a reclaim
// between recording and replay must then fail.
//
// P52, I-MEM-4 for the geometry pools and the command arena (--late-gpu):
// the same streams against a GPU that reads late. A submitted list is not
// read at once: the GPU reads it only at a completion that returns complete
// (platformCompleteGpu: it first flushes and splits the open list, as
// gpu_sync_ctru.cpp completeGpu does) or at a frame begin (platformBeginGpuFrame
// waits for the queue), and completions time out (10 %). Every list is also
// checked when it is submitted (the GPU may start at once: the cache rule
// above). When the GPU reads a list, each of its draws must find its vertex
// and index storage still allocated (the same block), unchanged in RAM and in
// the CPU's view (a write-back line can reach RAM at any time), and the
// list's command words unchanged; a linear block freed while any queued or
// open draw reads it fails at once. The command arena is modelled as
// Citro3D's: each draw writes its words after the open list (12 words), a
// submission splits the list off (GPUCMD_Split, 4 finalize words), a frame
// begin starts it again, and gx_pica.cpp's platformPrepareGpuDraw before every
// operation and every pass (and platformEnsureGpuWords before a replay) make
// room with the game's rule, runtime/gpu_command_arena.hpp (arena 512 words,
// 128 kept free, so that it restarts often; the game: 65536 and 8192). The real arena reclaim of
// gx_geometry_pica.cpp (reserveGxGeometry) and its frame begin, the HUD tape
// and retained-screen buffers, caster pages, static meshes, resident index
// lists and destroyGxGeometry run as the game links them; destroyGxGeometry
// runs after runOriginalGame's final completion (C3D_Fini). Each sequence
// also starts with a clipped mesh pair large enough to make the clip guard's
// reservation reclaim the arena (P52 counterexample, fixed: the reclaimed
// output overlapped the source batch the guard was still copying).
// Negative controls, each must fail: --lying-completion (a completion reports
// complete, the GPU has read nothing), --frame-without-completion (a frame
// begins with lists queued), --destroy-before-completion (destroyGxGeometry
// with lists queued); Tools/3ds/test_gx_geometry_lifetime.py adds planted
// mutants of gx_geometry_pica.cpp and of the command arena rule.
// usage: gx-cache-rule-property-test [sequences] [--foreign-splits] [--no-retain]
//        [--late-gpu [--lying-completion|--frame-without-completion|--destroy-before-completion]]
//        (exit 1 on a counterexample)
#include "gx_geometry_sdk_model.hpp"
#ifdef COMMAND_ARENA_HEADER
#include COMMAND_ARENA_HEADER
#else
#include "../runtime/gpu_command_arena.hpp"
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

using namespace dusk::native;

namespace {
std::uint64_t rngState;
std::uint32_t next(){rngState=rngState*6364136223846793005ull+1442695040888963407ull;return std::uint32_t(rngState>>33);}
unsigned below(unsigned n){return n?next()%n:0;}
bool chance(unsigned percent){return below(100)<percent;}

struct Totals {std::uint64_t sequences{},operations{},submissions{},draws{},replays{},bytes{},refusals{},known{},failures{},fatalStops{},
    lends{},ownerLists{},foreignAttempts{},foreignLists{},casterReplays{},casterReplaysAfterReclaim{},casterMismatches{},
    lateDraws{},lateLists{},lateReads{},lateKnown{},lateFailures{},drains{},timeouts{},lies{},commandRestarts{},commandWords{},
    freesChecked{},frameBegins{},generationMoves{},clipChecks{},clipReclaims{};} totals;
// P33 (a): who holds the GPU, and who is running.
enum Thread : unsigned {game,worker,front,threadCount};
Thread owner{game},running{game};
bool foreignSplits{};     // negative control: a non-owner reaches the wrap
bool noRetain{};          // negative control: casters keep their transient pointers
std::string currentCase;
bool refusing{};          // run 2
unsigned refusePercent{};
bool wrapRefused{};       // the last wrap flush was refused (K-CACHE-1)
std::set<std::string> printed;
// P52: the late GPU (see the top of the file).
bool late{},lyingCompletion{},frameWithoutCompletion{},destroyBeforeCompletion{};
constexpr unsigned timeoutPercent=10;
struct Flight {model::Draw draw;bool known;u32 vertexBlock,indexBlock;};
std::vector<Flight> inFlight;              // submitted, not read yet
constexpr unsigned arenaWords=512,keepFreeWords=128,wordsPerDraw=12,finalizeWords=4;
std::vector<u32> commandArena(arenaWords);
unsigned commandCursor{},listStart{};u32 wordStamp{};
struct WordList {unsigned first;std::vector<u32> words;};
std::vector<WordList> listsInFlight;
std::vector<const unsigned char*>* capturedVertices{};
unsigned latePrinted{};
void lateFailure(const std::string& what){
    ++totals.failures;++totals.lateFailures;
    if(latePrinted<12&&printed.insert("late "+currentCase+what).second){++latePrinted;std::printf("COUNTEREXAMPLE %s: %s\n",currentCase.c_str(),what.c_str());}
}
u32 blockOf(const void* p){const auto* a=p?model::find(p):nullptr;return a?a->physical:0;}
void writeWords(unsigned n){
    if(commandCursor>arenaWords||arenaWords-commandCursor<n){lateFailure("command words written past the arena's end (no room was made)");return;}
    for(unsigned i=0;i<n;++i)commandArena[commandCursor++]=++wordStamp;
    totals.commandWords+=n;
}
void issuedDraw(const model::Draw& d){
    if(capturedVertices)capturedVertices->push_back(d.vertices);
    writeWords(wordsPerDraw);
}
// GPUCMD_Split: the open list goes to the queue.
void splitList(){
    if(commandCursor==listStart)return;
    writeWords(finalizeWords);
    listsInFlight.push_back({listStart,{commandArena.begin()+listStart,commandArena.begin()+commandCursor}});
    listStart=commandCursor;
}
void checkLateRead(const void* p,const std::vector<unsigned char>& expect,u32 block,const char* part,bool known,const std::string& label){
    if(!p||expect.empty())return; // outside linear memory: reported at submission
    std::size_t offset{};const auto* a=model::find(p,&offset);
    if(!a||a->physical!=block||expect.size()>a->size-offset){lateFailure(label+": "+part+" freed or given to another block while a queued list reads them");return;}
    const bool cpu=!std::memcmp(p,expect.data(),expect.size()),ram=!std::memcmp(a->ram.data()+offset,expect.data(),expect.size());
    if(cpu&&ram)return;
    if(cpu&&known){++totals.lateKnown;return;} // K-CACHE-1: never flushed, the list was counted
    lateFailure(label+": "+part+(cpu?" not in RAM when the GPU read them":" rewritten while a queued list reads them"));
}
// The GPU reads every queued list now.
void drain(){
    ++totals.drains;
    for(const auto& f:inFlight){
        ++totals.lateReads;
        checkLateRead(f.draw.vertices,f.draw.expectVertices,f.vertexBlock,"vertices",f.known,f.draw.label);
        checkLateRead(f.draw.indices,f.draw.expectIndices,f.indexBlock,"indices",f.known,f.draw.label);
    }
    inFlight.clear();
    for(const auto& l:listsInFlight){
        ++totals.lateLists;
        if(!std::equal(l.words.begin(),l.words.end(),commandArena.begin()+l.first))
            lateFailure("command words of a queued list rewritten before the GPU read them");
    }
    listsInFlight.clear();
}
void freeing(void* block,std::size_t size){
    ++totals.freesChecked;
    const auto begin=reinterpret_cast<std::uintptr_t>(block);
    auto inside=[&](const void* p){const auto at=reinterpret_cast<std::uintptr_t>(p);return p&&at>=begin&&at-begin<size;};
    for(const auto& f:inFlight)if(inside(f.draw.vertices)||inside(f.draw.indices)){lateFailure(f.draw.label+": storage freed while a queued list reads it");return;}
    for(const auto& d:model::queued)if(inside(d.vertices)||inside(d.indices)){lateFailure(d.label+": storage freed while the open list reads it");return;}
}

void report(const std::vector<model::Stale>& stale,bool known){
    for(const auto& s:stale){
        if(known)++totals.known;else ++totals.failures;
        const std::string line=std::string(known?"KNOWN K-CACHE-1 ":"COUNTEREXAMPLE ")+currentCase+": "+s.what;
        if(printed.insert(known?"K":line).second)std::printf("%s (byte %zu)\n",line.c_str(),s.firstByte);
    }
}
// The simulated GPU runs everything submitted so far (--late-gpu: it may
// run it now, so it is checked now, and it reads it again later).
void execute(bool known){
    std::vector<model::Draw> list;
    if(late)list=model::queued;
    for(const auto& d:model::queued){totals.bytes+=d.expectVertices.size()+d.expectIndices.size();++totals.draws;}
    report(model::runQueue(),known);
    if(!late)return;
    splitList();
    for(auto& d:list){++totals.lateDraws;const u32 v=blockOf(d.vertices),i=blockOf(d.indices);inFlight.push_back({std::move(d),known,v,i});}
}
// gpu_sync_ctru.cpp submitGpu: no submission when the flush fails.
void submitOwn(){
    ++totals.submissions;
    if(flushGxGeometry())execute(false);
}
// The wrapped GX_ProcessCommandList under a Citro3D split: the list goes out whatever the flush returned.
// runtime/gpu_sync_ctru.cpp: the arena is published only on the render owner's thread.
void submitWrapped(){
    ++totals.submissions;
    if(running==owner){
        ++totals.ownerLists;
        // the code the wrap runs: two tries, then the list goes out counted
        wrapRefused=!flushGxGeometryForList();
        execute(wrapRefused);
    }else{
        // No flush on another thread's list: whatever the open command list holds goes out as it is.
        ++totals.foreignLists;wrapRefused=false;
        execute(false);
    }
}
// A thread that is not the owner asks for GPU work (a capture, a clear, a
// read-back): every tree path checks the owner first and refuses. With
// --foreign-splits the call site is taken as unguarded: it splits the frame.
void foreignAttempt(){
    ++totals.foreignAttempts;
    const Thread self=Thread((owner+1+below(threadCount-1))%threadCount);
    if(!foreignSplits)return;          // platformGpuOwner()!=OSGetCurrentThread(): refused before any split
    const Thread was=running;running=self;
    submitWrapped();
    running=was;
}
// platformLendGpu / setGxGameParty: the GPU moves to another thread, which
// draws from then on (the old owner is idle: I-THR-1).
void lend(){++totals.lends;owner=Thread((owner+1+below(threadCount-1))%threadCount);running=owner;}
void submitAny(){if(chance(50))submitOwn();else submitWrapped();}
}
namespace dusk::native {
void dropPendingCapture(){}
void invalidatePicaCommandState(){invalidateGxGeometryBindings();}
namespace gx {
StaticCompactCache* staticCompactCache(){return nullptr;}
void setStaticCompactCache(StaticCompactCache*){}
}
bool platformBeginGpuCommands(){return true;}
GpuCompletion platformReserveGpuEntries(unsigned,std::uint64_t){return GpuCompletion::complete;}
// The arena reclaim waits for the queue: the open list is submitted (submitGpu) and run.
// --late-gpu: the open list is split off first (completeGpu), then the wait
// may time out; a lying completion reports complete with nothing read.
GpuCompletion platformCompleteGpu(std::uint64_t){
    ++totals.submissions;
    if(!flushGxGeometry())return GpuCompletion::exhausted;
    execute(false);
    if(!late)return GpuCompletion::complete;
    if(chance(timeoutPercent)){++totals.timeouts;return GpuCompletion::timedOut;}
    if(lyingCompletion){++totals.lies;return GpuCompletion::complete;}
    drain();return GpuCompletion::complete;
}
}

namespace {
// gx_pica.cpp platformPrepareGpuDraw (words: keepFreeWords) and
// platformEnsureGpuWords (a replay's words): room in the command arena by the
// game's rule. Always true without --late-gpu.
bool prepareDraw(unsigned words=keepFreeWords){
    if(!late)return true;
    if(words>arenaWords)return false;
    return command_arena::ensureRoom(arenaWords-listStart,commandCursor-listStart,words,
        []{return platformCompleteGpu(500000000)==GpuCompletion::complete;},
        []{commandCursor=listStart=0;++totals.commandRestarts;});
}
// What the sequence keeps between operations.
struct Recording {std::vector<model::Draw> draws;};
struct Screen {std::size_t at{},bytes{};std::vector<model::Draw> draws;};
struct Caster {const void* vertices{};const std::uint16_t* indices{};unsigned indexCount{};std::size_t vertexBytes{};
    std::vector<unsigned char> recordedVertices,recordedIndices;std::uint32_t generation{};};
struct State {
    std::vector<Caster> casters;   // recorded this frame, replayed by the atlas pass (I-MEM-9)
    std::vector<unsigned> statics;
    unsigned char* resident{};std::size_t residentBytes{};
    std::vector<std::vector<std::uint16_t>> indexLists;
    bool tapeOpen{},screenOpen{};
    std::vector<model::Draw> tapeDraws,screenDraws;  // being recorded
    std::vector<model::Draw> tape;                    // the kept HUD tape
    std::vector<Screen> screens;                      // kept retained screens
    // Tape and screen regions this frame's lists read (recorded or replayed in
    // this frame): their owners write them again only after the frame's GPU work.
    bool tapeReplayedThisFrame{};
    std::set<std::size_t> screensReplayedThisFrame;
};

float coordinate(){return float(int(below(129))-64)/64.f;}
void fillClip(gx::GpuGeometryBatch& b,unsigned span){
    for(auto& v:b.vertices){v={};v.position={coordinate(),coordinate(),-.5f,1};v.color={float(below(256))/255,.5f,.5f,1};
        v.texcoord[0]={float(below(256))/255,float(below(256))/255};}
    for(auto& i:b.indices)i=std::uint16_t(below(span));
}
bool clipDraw(unsigned vertices,unsigned triangles){
    gx::GpuGeometryBatch b;
    if(!reserveGxGeometry(vertices,triangles*3,b))return false;
    fillClip(b,vertices);
    if(chance(15)){ // a scratch reservation shrunk before submission
        const unsigned keep=std::max(3u,vertices-below(vertices-2));
        for(auto& i:b.indices)i=std::uint16_t(i%keep);
        if(!shrinkGxGeometry(b,keep,b.indices.size())){cancelGxGeometry(b);return false;}
    }
    if(!submitGxGeometry(b)){cancelGxGeometry(b);return false;}
    return true;
}
template<class Record> bool compactDraw(bool multiTexture,bool wide,unsigned records){
    const unsigned slots=std::max(3u,unsigned((records*sizeof(Record)+sizeof(gx::GpuVertex)-1)/sizeof(gx::GpuVertex)));
    gx::GpuGeometryBatch b;
    if(!reserveGxGeometry(slots,3*(1+below(8)),b))return false;
    auto* bytes=reinterpret_cast<unsigned char*>(b.vertices.data());
    for(unsigned i=0;i<records;++i){
        Record r{};r.position={coordinate(),coordinate(),coordinate()};r.normal={std::int16_t(next()),std::int16_t(next()),0};
        r.color={std::uint8_t(next()),std::uint8_t(next()),std::uint8_t(next()),255};r.matrix={std::int8_t(3*below(8)),3};
        std::memcpy(bytes+i*sizeof(Record),&r,sizeof(r));
    }
    for(auto& i:b.indices)i=std::uint16_t(below(records));
    if(!submitGxCompactRigidGeometry(b,nullptr,multiTexture,wide)){cancelGxGeometry(b);return false;}
    return true;
}
bool passCallback(bool,void*){if(!prepareDraw())return false;if(chance(30))submitAny();return true;}
bool trianglePairs(){
    gx::GpuGeometryBatch b;const unsigned half=3+below(10);
    if(!reserveGxGeometry(2*half,3*(1+below(6)),b))return false;
    fillClip(b,half);
    if(!submitGxTrianglePairs(b,passCallback,nullptr)){cancelGxGeometry(b);return false;}
    return true;
}
bool alphaUnion(){
    gx::GpuGeometryBatch b;const unsigned n=3+below(20);
    if(!reserveGxGeometry(n,3*(1+below(8)),b))return false;
    fillClip(b,n);
    if(!submitGxAlphaUnionMesh(b,passCallback,nullptr)){cancelGxGeometry(b);return false;}
    return true;
}
void casterDraw(State& s){
    // A multi-texture shape drawn this frame, kept for the shadow atlas: retained, published, drawn.
    const unsigned records=3+below(30);
    gx::GpuGeometryBatch b;
    const unsigned slots=std::max(3u,unsigned((records*32+sizeof(gx::GpuVertex)-1)/sizeof(gx::GpuVertex)));
    if(!reserveGxGeometry(slots,6,b))return;
    auto* bytes=reinterpret_cast<unsigned char*>(b.vertices.data());
    for(unsigned i=0;i<records;++i){gx::CompactRigidVertexMT r{};r.position={coordinate(),coordinate(),coordinate()};std::memcpy(bytes+i*32,&r,32);}
    for(auto& i:b.indices)i=std::uint16_t(below(records));
    if(!submitGxCompactRigidGeometry(b,nullptr,true,false)){cancelGxGeometry(b);return;}
    const void* vertices=b.vertices.data();const std::uint16_t* indices=b.indices.data();
    // gx_pica.cpp rememberCaster: the bytes the caster has when it is recorded.
    const unsigned indexCount=unsigned(b.indices.size());
    std::size_t used=0;for(unsigned n=0;n<indexCount;++n)used=std::max<std::size_t>(used,indices[n]+1u);
    Caster c{nullptr,nullptr,indexCount,used*32,{},{},gxGeometryArenaGeneration()};
    c.recordedVertices.assign(static_cast<const unsigned char*>(vertices),static_cast<const unsigned char*>(vertices)+c.vertexBytes);
    c.recordedIndices.assign(reinterpret_cast<const unsigned char*>(indices),reinterpret_cast<const unsigned char*>(indices)+2u*indexCount);
    if(!noRetain&&!retainGxCasterGeometry(vertices,std::size_t(slots)*sizeof(gx::GpuVertex),indices,indexCount))return;
    c.vertices=vertices;c.indices=indices;
    if(!publishGxCasterGeometry())return;   // the atlas pass does not draw unpublished casters
    model::drawLabel="caster atlas draw";
    drawResidentRigid(vertices,indices,indexCount,true);
    s.casters.push_back(std::move(c));
}
// The shadow atlas pass later in the frame (gx_pica.cpp drawGxShadowCasters):
// every remembered caster is drawn again from its recorded pointers.
void casterAtlasPass(State& s){
    if(s.casters.empty()||!publishGxCasterGeometry())return;
    for(const auto& c:s.casters){
        if(!prepareDraw())return;
        ++totals.casterReplays;
        const bool reclaimed=c.generation!=gxGeometryArenaGeneration();
        totals.casterReplaysAfterReclaim+=reclaimed;
        if(std::memcmp(c.vertices,c.recordedVertices.data(),c.vertexBytes)||std::memcmp(c.indices,c.recordedIndices.data(),c.recordedIndices.size())){
            ++totals.casterMismatches;++totals.failures;
            if(printed.insert("I-MEM-9 "+currentCase).second&&totals.casterMismatches<=10)
                std::printf("COUNTEREXAMPLE I-MEM-9 %s: a caster replay reads other bytes than recorded (arena generation %u at recording, %u now)\n",
                    currentCase.c_str(),unsigned(c.generation),unsigned(gxGeometryArenaGeneration()));
            continue;
        }
        model::drawLabel="caster atlas replay";
        drawResidentRigid(c.vertices,c.indices,c.indexCount,true);
    }
}
void residentDraw(State& s){
    if(s.indexLists.empty()||chance(20)){
        std::vector<std::uint16_t> list(3*(1+below(40)));
        for(auto& i:list)i=std::uint16_t(below(64));
        s.indexLists.push_back(list);
        if(s.indexLists.size()>12)s.indexLists.erase(s.indexLists.begin());
    }
    auto& list=s.indexLists[below(unsigned(s.indexLists.size()))];
    if(chance(10))list[below(unsigned(list.size()))]=std::uint16_t(below(64)); // another list with the same fingerprint samples
    const auto* indices=allocateResidentIndices(list.data(),unsigned(list.size()));
    if(!indices)return;
    model::drawLabel="resident draw";
    drawResidentRigid(s.resident,indices,unsigned(list.size()),chance(50));
}
void staticDraw(State& s){
    if(s.statics.size()<16&&(s.statics.empty()||chance(30))){
        gx::GpuGeometryBatch b;const unsigned n=3+below(30);
        if(!reserveGxGeometry(n,3*(1+below(10)),b))return;
        fillClip(b,n);
        unsigned handle=0;
        if(uploadStaticGxGeometry(b,handle))s.statics.push_back(handle);
        cancelGxGeometry(b);
        return;
    }
    model::drawLabel="static mesh";
    submitStaticGxGeometry(s.statics[below(unsigned(s.statics.size()))]);
}
void replay(const std::vector<model::Draw>& draws,const char* what){
    // A raw replay asks platformEnsureGpuWords for its words first.
    if(!prepareDraw(unsigned(draws.size())*wordsPerDraw+keepFreeWords))return;
    for(auto d:draws){
        d.label=std::string(what)+" replay of "+d.label;model::queued.push_back(std::move(d));++totals.replays;
        if(late)writeWords(wordsPerDraw);
    }
}
// P52 counterexample (fixed in clipForHardware): a mesh pair whose clipped
// output does not fit after the source batch makes the guard's reservation
// reclaim the arena; the output then starts at the arena's beginning and can
// overlap the committed source batch the guard still copies from. The second
// (fog) half of the output must hold the source's second half unchanged.
bool plainPass(bool,void*){return prepareDraw();}
void clipAfterReclaim(){
    model::drawLabel="clip guard after a reclaim";
    if(!clipDraw(3,1))return; // the arena is in use, near its start
    constexpr unsigned count=4800,triangles=1600;
    gx::GpuGeometryBatch b;
    if(!reserveGxGeometry(2*count,3*triangles,b))return;
    for(unsigned h=0;h<2;++h)for(unsigned i=0;i<count;++i){
        auto& v=b.vertices[h*count+i];v={};
        v.position={coordinate(),coordinate(),-.5f,1};v.color={float(h),.5f,float(i%256)/255,1};v.texcoord[0]={float(i)/count,float(h)};
    }
    // One corner of each triangle beyond the guard (x > 8w): two new corners each.
    for(unsigned t=0;t<triangles;++t){
        b.vertices[3*t].position[0]=b.vertices[count+3*t].position[0]=20;
        for(unsigned k=0;k<3;++k)b.indices[3*t+k]=std::uint16_t(3*t+k);
    }
    const std::vector<gx::GpuVertex> second(b.vertices.begin()+count,b.vertices.end());
    const auto generation=gxGeometryArenaGeneration();
    std::vector<const unsigned char*> pointers;capturedVertices=&pointers;
    const bool drawn=submitGxMeshPair(b,plainPass,nullptr);
    capturedVertices=nullptr;
    if(!drawn){cancelGxGeometry(b);return;}
    ++totals.clipChecks;
    if(generation==gxGeometryArenaGeneration()||pointers.size()!=2)return;
    ++totals.clipReclaims;
    if(std::memcmp(std::max(pointers[0],pointers[1]),second.data(),second.size()*sizeof(gx::GpuVertex)))
        lateFailure("the clip guard copied a source batch the arena reclaim had already reused (fog half differs)");
}
// begin=false: the program's last frame ends here (--late-gpu: no new frame
// begins before the final completion, as in runOriginalGame).
bool frameBoundary(State& s,bool begin=true){
    if(s.tapeOpen){model::recording=nullptr;if(endGxTapeGeometry())s.tape=s.tapeDraws;s.tapeOpen=false;}
    if(s.screenOpen){
        model::recording=nullptr;std::size_t at{},bytes{};
        if(endGxScreenGeometry(at,bytes)&&bytes){
            std::erase_if(s.screens,[&](const Screen& o){return o.at<at+bytes&&at<o.at+o.bytes;});
            s.screens.push_back({at,bytes,s.screenDraws});
        }
        s.screenOpen=false;
    }
    // The atlas pass runs before the frame ends (no recording is open now);
    // caster pages restart at the next frame begin.
    if(chance(70))casterAtlasPass(s);
    s.casters.clear();
    const auto refusedBefore=model::refusedFlushes;
    if(!endGxGeometryFrame()){
        // main.cpp / game_startup.cpp stop the program here (fatal): the list never runs.
        if(model::refusedFlushes!=refusedBefore){model::queued.clear();inFlight.clear();listsInFlight.clear();++totals.fatalStops;return false;}
        ++totals.failures;std::printf("COUNTEREXAMPLE %s: frame end refused with no refused flush (a pending reservation)\n",currentCase.c_str());
    }
    submitAny();
    // C3D_FrameEnd: Citro3D's own split, then the frame begin waits for it.
    submitWrapped();
    if(!begin)return true;
    if(chance(10)){s.screens.clear();recycleGxScreenGeometry();}
    if(late){
        // platformBeginGpuFrame: the queue completes (or the game stops);
        // C3D_FrameBegin: the command arena from its start.
        if(!frameWithoutCompletion)drain();
        commandCursor=listStart=0;
    }
    ++totals.frameBegins;
    if(!beginGxGeometryFrame()){++totals.failures;std::printf("COUNTEREXAMPLE %s: frame begin refused\n",currentCase.c_str());}
    s.tapeReplayedThisFrame=false;s.screensReplayedThisFrame.clear();
    return true;
}
void runSequence(std::uint64_t seed,unsigned operations){
    rngState=seed*0x9E3779B97F4A7C15ull+1;
    model::reset();
    owner=running=game;
    State s;
    inFlight.clear();listsInFlight.clear();commandCursor=listStart=0;
    const auto firstGeneration=gxGeometryArenaGeneration();
    ++totals.frameBegins;
    if(!initializeGxGeometry()||!beginGxGeometryFrame()){std::puts("setup failed");std::exit(1);}
    s.residentBytes=64*sizeof(gx::CompactRigidVertexMT);
    s.resident=static_cast<unsigned char*>(linearMemAlign(s.residentBytes,16));
    for(std::size_t i=0;i<s.residentBytes;++i)s.resident[i]=std::uint8_t(next());
    // Resident records belong to their own pool (StaticCompactCache), which flushes them when stored.
    {const bool r=model::refuseFlush;model::refuseFlush=false;auto* hook=model::shouldRefuse;model::shouldRefuse=nullptr;
     GSPGPU_FlushDataCache(s.resident,u32(s.residentBytes));model::refuseFlush=r;model::shouldRefuse=hook;}
    bool stopped=false;
    if(late){currentCase="seed "+std::to_string(seed)+" clip guard after a reclaim";clipAfterReclaim();}
    for(unsigned step=0;step<operations;++step){
        char label[96];
        const unsigned op=below(100);
        std::snprintf(label,sizeof(label),"seed %llu step %u op %u",static_cast<unsigned long long>(seed),step,op);
        currentCase=label;model::drawLabel=label;++totals.operations;
        const bool recording=s.tapeOpen||s.screenOpen;
        if(!prepareDraw())continue; // platformPrepareGpuDraw refused: the draw is not made
        if(op<22)clipDraw(3+below(48),1+below(20));
        else if(op<30&&!recording)compactDraw<gx::CompactRigidVertex>(false,false,3+below(40));
        else if(op<36&&!recording)compactDraw<gx::CompactRigidVertexMT>(true,false,3+below(40));
        else if(op<40&&!recording)compactDraw<gx::CompactRigidVertexMTWide>(true,true,3+below(40));
        else if(op<44){gx::GpuGeometryBatch b;if(reserveGxGeometry(3+below(50),3,b)){fillClip(b,3);cancelGxGeometry(b);}}
        else if(op<49)trianglePairs();
        else if(op<53)alphaUnion();
        else if(op<57)staticDraw(s);
        else if(op<62&&!recording)residentDraw(s);
        else if(op<65&&!recording)casterDraw(s);
        else if(op<70){
            // HUD tape: a new recording only when no replay of the old one waits in this frame's lists.
            if(s.tapeOpen){model::recording=nullptr;if(endGxTapeGeometry())s.tape=s.tapeDraws;else s.tape.clear();s.tapeOpen=false;}
            else if(!s.screenOpen&&!s.tapeReplayedThisFrame&&beginGxTapeGeometry()){
                s.tapeOpen=true;s.tapeDraws.clear();s.tape.clear();model::recording=&s.tapeDraws;s.tapeReplayedThisFrame=true;
            }
        }else if(op<75){
            if(s.screenOpen){
                model::recording=nullptr;std::size_t at{},bytes{};
                if(endGxScreenGeometry(at,bytes)&&bytes){
                    std::erase_if(s.screens,[&](const Screen& o){return o.at<at+bytes&&at<o.at+o.bytes;});
                    s.screens.push_back({at,bytes,s.screenDraws});
                }
                s.screenOpen=false;
            }else if(!s.tapeOpen){
                // Append, or write over a kept recording that no list of this frame replays.
                std::size_t at=gxScreenGeometryAppend,capacity=0;
                if(!s.screens.empty()&&chance(40)){
                    const auto& old=s.screens[below(unsigned(s.screens.size()))];
                    if(!s.screensReplayedThisFrame.count(old.at)&&old.bytes>=256){at=old.at;capacity=old.bytes;}
                }
                if(beginGxScreenGeometry(at,capacity)){
                    if(at!=gxScreenGeometryAppend)std::erase_if(s.screens,[&](const Screen& o){return o.at<at+capacity&&at<o.at+o.bytes;});
                    s.screenOpen=true;s.screenDraws.clear();model::recording=&s.screenDraws;
                    s.screensReplayedThisFrame.insert(at==gxScreenGeometryAppend?gxScreenGeometryUsed():at);
                }
            }
        }else if(op<80){
            if(!s.tape.empty()&&!s.tapeOpen){replay(s.tape,"HUD tape");s.tapeReplayedThisFrame=true;}
            if(!s.screens.empty()&&!s.screenOpen){const auto& sc=s.screens[below(unsigned(s.screens.size()))];replay(sc.draws,"retained screen");s.screensReplayedThisFrame.insert(sc.at);}
        }else if(op<84){
            // Pressure: large reservations make the arena reclaim (completion, then reuse).
            clipDraw(2000+below(3000),1+below(4));
        }else if(op<88)submitAny();
        else if(op<90){if(chance(50))lend();else foreignAttempt();}
        else if(op<92&&!recording){
            // Half the time the arena is reclaimed first (large draws until its generation moves).
            if(chance(50)&&!s.casters.empty()){
                const auto generation=gxGeometryArenaGeneration();
                for(unsigned n=0;n<8&&gxGeometryArenaGeneration()==generation;++n)clipDraw(4000+below(1500),1+below(4));
            }
            casterAtlasPass(s);
        }
        else if(!frameBoundary(s)){stopped=true;break;}   // the program would have stopped
    }
    currentCase="seed "+std::to_string(seed)+" end";
    if(!stopped&&frameBoundary(s,!late))submitOwn();
    model::recording=nullptr;
    if(late&&!destroyBeforeCompletion){
        // runOriginalGame's final completion (fatal when not complete), then
        // C3D_Fini; a stopped game never tears down.
        if(!stopped&&flushGxGeometry()){execute(false);drain();}
        else{model::queued.clear();inFlight.clear();listsInFlight.clear();}
    }
    totals.generationMoves+=gxGeometryArenaGeneration()-firstGeneration;
    destroyGxGeometry();
    inFlight.clear();listsInFlight.clear();
    linearFree(s.resident);
    ++totals.sequences;
}
bool refuseSometimes(){return refusing&&chance(refusePercent);}
}

int main(int argc,char** argv){
    unsigned sequences=60;
    for(int n=1;n<argc;++n){
        if(!std::strcmp(argv[n],"--foreign-splits"))foreignSplits=true;
        else if(!std::strcmp(argv[n],"--no-retain"))noRetain=true;
        else if(!std::strcmp(argv[n],"--late-gpu"))late=true;
        else if(!std::strcmp(argv[n],"--lying-completion"))late=lyingCompletion=true;
        else if(!std::strcmp(argv[n],"--frame-without-completion"))late=frameWithoutCompletion=true;
        else if(!std::strcmp(argv[n],"--destroy-before-completion"))late=destroyBeforeCompletion=true;
        else sequences=unsigned(std::strtoul(argv[n],nullptr,10));
    }
    constexpr unsigned operations=400;
    if(late){model::issuedHook=issuedDraw;model::beforeFree=freeing;}
    // Run 1: GSP accepts every flush.
    for(unsigned seed=1;seed<=sequences;++seed)runSequence(seed,operations);
    const auto run1=totals;
    std::printf("run 1 (every flush accepted): %llu sequences, %llu operations, %llu list submissions, %llu draws run (%llu replays), %llu bytes compared, %llu counterexamples\n",
        static_cast<unsigned long long>(run1.sequences),static_cast<unsigned long long>(run1.operations),static_cast<unsigned long long>(run1.submissions),
        static_cast<unsigned long long>(run1.draws),static_cast<unsigned long long>(run1.replays),static_cast<unsigned long long>(run1.bytes),
        static_cast<unsigned long long>(run1.failures));
    // Run 2: GSP refuses 3 % of the flushes.
    refusing=true;refusePercent=3;model::shouldRefuse=refuseSometimes;
    const auto refusedBefore=model::refusedFlushes;
    for(unsigned seed=1;seed<=sequences;++seed)runSequence(1000+seed,operations);
    model::shouldRefuse=nullptr;
    std::printf("run 2 (3%% of flushes refused): %llu sequences (%llu end at a fatal frame end, as the game does), %llu refused flushes, %llu stale draw reads read by lists the wrapped GX_ProcessCommandList submitted after a refused flush (known K-CACHE-1), %llu other counterexamples\n",
        static_cast<unsigned long long>(totals.sequences-run1.sequences),static_cast<unsigned long long>(totals.fatalStops),static_cast<unsigned long long>(model::refusedFlushes-refusedBefore),
        static_cast<unsigned long long>(totals.known),static_cast<unsigned long long>(totals.failures-run1.failures));
    std::printf("owners (P33 a): %llu GPU moves between game, worker and front thread, %llu lists sent by the owner, %llu attempts by another thread (%s), %llu lists sent by another thread\n",
        static_cast<unsigned long long>(totals.lends),static_cast<unsigned long long>(totals.ownerLists),static_cast<unsigned long long>(totals.foreignAttempts),
        foreignSplits?"negative control: they split the frame":"refused by the owner check",static_cast<unsigned long long>(totals.foreignLists));
    std::printf("caster replays (I-MEM-9): %llu replays, %llu after an arena reclaim since recording, %llu read other bytes%s\n",
        static_cast<unsigned long long>(totals.casterReplays),static_cast<unsigned long long>(totals.casterReplaysAfterReclaim),
        static_cast<unsigned long long>(totals.casterMismatches),noRetain?" (negative control: transient pointers kept)":"");
    std::printf("cache rule: %llu sequences, %llu operations, %llu draws run, %llu counterexamples, %llu known stale reads (K-CACHE-1); %llu lists by another thread, %llu caster replays (%llu after a reclaim)%s%s\n",
        static_cast<unsigned long long>(totals.sequences),static_cast<unsigned long long>(totals.operations),static_cast<unsigned long long>(totals.draws),
        static_cast<unsigned long long>(totals.failures),static_cast<unsigned long long>(totals.known),static_cast<unsigned long long>(totals.foreignLists),
        static_cast<unsigned long long>(totals.casterReplays),static_cast<unsigned long long>(totals.casterReplaysAfterReclaim),
        foreignSplits?" [negative control --foreign-splits]":"",noRetain?" [negative control --no-retain]":"");
    if(late)
        std::printf("geometry-lifetime: %llu sequences x %u operations, late GPU: %llu draws (%llu replays) in %llu command lists read at %llu completions and frame begins "
            "(%llu completions timed out%s), %llu frame-arena reclaims, %llu command-arena restarts (%llu words), %llu linear frees checked, "
            "clip guard after a reclaim %llu/%llu, %llu draw reads checked late, %llu known stale (K-CACHE-1), %llu counterexamples%s\n",
            static_cast<unsigned long long>(totals.sequences),operations,static_cast<unsigned long long>(totals.lateDraws),
            static_cast<unsigned long long>(totals.replays),static_cast<unsigned long long>(totals.lateLists),static_cast<unsigned long long>(totals.drains),
            static_cast<unsigned long long>(totals.timeouts),lyingCompletion?", the others lying":"",
            static_cast<unsigned long long>(totals.generationMoves-totals.frameBegins),static_cast<unsigned long long>(totals.commandRestarts),
            static_cast<unsigned long long>(totals.commandWords),static_cast<unsigned long long>(totals.freesChecked),
            static_cast<unsigned long long>(totals.clipReclaims),static_cast<unsigned long long>(totals.clipChecks),
            static_cast<unsigned long long>(totals.lateReads),static_cast<unsigned long long>(totals.lateKnown),
            static_cast<unsigned long long>(totals.failures),
            lyingCompletion?" [negative control --lying-completion]":frameWithoutCompletion?" [negative control --frame-without-completion]":
            destroyBeforeCompletion?" [negative control --destroy-before-completion]":"");
    return totals.failures?1:0;
}
