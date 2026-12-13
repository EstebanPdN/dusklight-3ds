#pragma once
// Measurements: what the pictures cost, process by process and draw by draw,
// measured on the running game.
//
// A full dump of ordinary play only held the coarse times of the last
// pictures (update, draw, paint, GPU busy): enough to see that a place is
// slow, not which process or which draw makes it slow. The detailed timers
// exist but only ran in the diagnostic mode. A measurement is a short burst
// of ordinary pictures, the game going on as it was, with the timers on in
// stages:
//
//   warm       four pictures not measured, in every measurement: what turning
//              improvements of perf_features.hpp off costs once (new records,
//              re-made samplers), and the logic ticks the pictures before
//              left owing (a profiled picture, the last measurement's
//              one-draw lists): measured from the same state, a measurement
//              with improvements off and an ordinary one differ by the
//              improvements alone.
//   processes  the process timers alone (two clock reads per process method,
//              per painted packet and per replayed shape): for every process
//              profile, the time of its execute method, of its draw method
//              (entering its models), of the game thread painting its packets
//              and of the GPU-owning thread drawing them. Light enough that
//              the pictures keep their ordinary times.
//   sections   (when asked) every named section timer too (collision,
//              animation, J3D, queue, 2D...). They nest and cost time
//              themselves: their pictures are slower, the stage's own totals
//              say by how much.
//   gpu        one draw per GPU command list: each draw is one GSP job. The
//              time of each is summed by the owner of its model and by
//              painter phase (ctru_gxqueue.c), with the draws and indices
//              each owner sent.
//   settle     one more picture: its start waits for the GPU, so every list
//              of the gpu stage has completed and been summed. An ordinary
//              picture, except in a dump, where it keeps one draw per list:
//              its lists are the ones the dump's RAM holds.
//
// Who asks for one:
// - the full dump (L+R+A): first its comparisons (4 + 6 ordinary pictures as
//   chosen, without each improvement that changes what the PICA receives and
//   without any: `[measure compare]`), then 4 + 12 + 6 + 3 + 1 pictures before
//   the RAM is copied; the result goes into the dump's info.txt and the job
//   ring into dump.dpk (gpu-jobs, gpu-job-owners) for the per-draw view;
// - the automatic test (dev_console.cpp): several per zone, 4 + 8 + 2 + 1
//   pictures each, the first of a zone with the sections, one a reference
//   (the improvements off) and, in a story step, one without a single
//   improvement (another one in every zone), in a room one without each
//   improvement of roomKnockouts, each between two ordinary ones; kept in
//   RAM and written to the zone's measure.txt when the zone ends;
// - sdmc:/3ds/DuskLight/measure-at.txt (game_startup.cpp): at given picture
//   numbers, for scripted emulator runs; appended to measure.txt on the SD.
// Tools/3ds/measure_report.py reads all three.
//
// The second-core worker's own trials (gx_worker_runtime.hpp: some pictures
// painted without it, to see whether it pays) would land in a measurement as
// pictures of another kind: none starts while one runs, a measurement that is
// asked for during one waits, and the pictures a dump's measurement shares
// with one are counted (worker_rested).
//
// Only the game thread touches this state, at picture boundaries.
#include "frame_telemetry.hpp"
#include "gx_worker_runtime.hpp"
#include "gpu_sync.hpp"
#include "gx_profile.hpp"
#include "perf_features.hpp"
#include "clock.hpp"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" volatile std::uint32_t duskGxOwnerTiming;
extern "C" void duskGxOwnerTimesTake(std::uint32_t* ownerTicks,std::uint16_t* ownerLists,std::uint32_t* phaseTicks,std::uint16_t* phaseLists);
extern "C" void duskGxTextureTimesTake(std::uint32_t* ticks,std::uint16_t* lists);

namespace dusk::native::measured {
enum class Stage : unsigned {idle,warm,processes,sections,gpu,settle,ready};
inline constexpr unsigned stageCount=5; // warm..settle
inline constexpr const char* stageNames[stageCount]{"warm","processes","sections","gpu","settle"};
inline constexpr unsigned gpuPhases=16;
inline constexpr unsigned gpuTextureClasses=64; // DUSK_GX_TEXCLASSES (ctru_gxqueue.c)
struct Plan {
    unsigned processes{12},sections{6},gpu{3};
    // The improvements off for this measurement (perf_features.hpp): all of
    // them, or the ones of a mask.
    bool reference{};
    features::Mask without{};
    bool changed()const{return reference||without;}
};
inline constexpr Plan dumpPlan{12,6,3,false};
// Pictures with one draw per GPU list are left out where the PICA has stopped
// in them. The owner's console test ended twice in the same room, F_SP117
// room 3: Alpha 21 (a command list never completed) and Alpha 24 (the
// picture's present never completed, then a fill), both in a picture that sent
// one draw per list; 105 zones and about 2,500 such pictures had run before
// the second stop. The cause is not decided (Build/alpha25/reports/hang-agent.md),
// so the room keeps its other measurements and loses only this stage. The
// automatic test sets it per room; SD switch one-draw-everywhere.txt keeps the
// stage there too. Set it through setOneDrawPictures (below), once a picture:
// the player may walk into such a room after a measurement began.
inline bool oneDrawPictures{true};
struct Sums {
    unsigned pictures{},ticks{},draws{};
    std::uint64_t loop{},execution{},paint{},update{},draw{},audio{},gpuLists{},gpuCopies{},gpuIdle{},gpuWait{};
};
struct State {
    Stage stage=Stage::idle;
    Plan plan{};
    unsigned left{},workerRested{};
    // oneDrawCut: the one-draw stage was left out while its lists were on
    // (leaveOutOneDraw); the next picture boundary ends the measurement.
    bool have{},forDump{},oneDrawLeftOut{},oneDrawCut{};
    char label[160]{};
    std::uint64_t firstFrame{},lastFrame{};
    std::array<Sums,stageCount> sums{};
    // Process timers of the `processes` stage (kinds: gx_profile.hpp).
    std::array<std::array<std::uint32_t,gxProcessProfileCapacity>,gxProcessKinds> processTicks{};
    std::array<std::array<std::uint16_t,gxProcessProfileCapacity>,gxProcessKinds> processCalls{};
    // Named sections and renderer parts of the `sections` stage.
    std::array<GxNamedProfileEntry,256> named{};
    // The same tick sections by the process method they ran in (gx_profile.hpp).
    std::array<GxOwnedSection,gxOwnedSectionCapacity> ownedSections{};
    unsigned ownedSectionsRefused{};
    GxProfileTotals partsBefore{},parts{};
    // The gpu stage: command-list time, lists, draws and indices by owner
    // (index 0: nobody's model; n: profile n-1) and by painter phase.
    std::array<std::uint32_t,gxProcessProfileCapacity> ownerTicks{},ownerIndices{};
    // The vertex store counts of those draws (gx_profile.hpp GxVertexStoreOwner).
    std::array<GxVertexStoreOwner,gxProcessProfileCapacity> ownerVertexStore{};
    std::uint32_t casterIndices{}; // of the shadow caster pass, inside ownerIndices
    std::array<std::uint16_t,gxProcessProfileCapacity> ownerLists{},ownerDraws{};
    std::array<std::uint32_t,gpuPhases> phaseTicks{};
    std::array<std::uint16_t,gpuPhases> phaseLists{};
    // The same lists by the texture class of their draw (gpu_sync_ctru.cpp).
    std::array<std::uint32_t,gpuTextureClasses> textureTicks{};
    std::array<std::uint16_t,gpuTextureClasses> textureLists{};
};
inline State state;
// A dump on the console is the only place where the PICA's time is seen (the
// emulator has none). Before its full measurement a dump therefore takes a
// few ordinary pictures as chosen, the same without each improvement that
// changes what the PICA is sent, and without all of them: what each one is
// worth at the very spot the dump is taken, within the same seconds.
inline constexpr unsigned comparePictures=6;
struct Compare {features::Mask without{};bool reference{};Sums sums{};};
inline std::array<Compare,8> compares{};
inline unsigned compareCount{},compareAt{};
inline constexpr const char* compareNames[]{"ordon","mips","cull","lod","shadow","vertex"};
// The GPU time diagnostics chosen at boot (gpu-phases.txt, gpu-draw-times.txt):
// the gpu stage turns one draw per list on and the settle stage restores these.
inline bool basePhases{},baseDrawTimes{};
inline void setBaseDiagnostics(bool phases,bool drawTimes){basePhases=phases;baseDrawTimes=drawTimes;}
// Measurements that are not part of a dump wait here, as text, for a moment
// where an SD write does not disturb what is measured (flush()). A room of
// the automatic test takes twelve: the first, with the named sections, is 22
// to 28 KB of text in a busy room and each of the others 4 to 5 KB. With 48
// KiB the last three to five of the twelve were dropped (Alpha 24's first
// emulator run; measure.txt says `[measurements refused]` and
// measure_report.py prints it).
inline char pending[128*1024];
inline std::size_t pendingBytes{};
inline unsigned pendingRefused{};

// The timers of the picture about to start.
inline bool processTimers(){return state.stage==Stage::processes||state.stage==Stage::sections;}
inline bool sectionTimers(){return state.stage==Stage::sections;}
inline bool active(){return state.stage!=Stage::idle&&state.stage!=Stage::ready;}

inline void clearProcessTimers(){
    for(auto& kind:gxProcessTicks)kind={};
    for(auto& kind:gxProcessCalls)kind={};
    gxProcessChildTicks=0;
}
inline unsigned pictures(const Plan& plan,Stage stage){
    switch(stage){
    case Stage::warm:return 4;
    case Stage::processes:return plan.processes;
    case Stage::sections:return plan.sections;
    case Stage::gpu:return plan.gpu;
    case Stage::settle:return plan.gpu?1:0;
    default:return 0;
    }
}
inline unsigned pictures(Stage stage){return pictures(state.plan,stage);}
// The pictures a measurement of this plan lasts.
inline unsigned picturesOf(const Plan& plan){
    unsigned total=0;
    for(unsigned stage=unsigned(Stage::warm);stage<=unsigned(Stage::settle);++stage)total+=pictures(plan,Stage(stage));
    return total;
}
// The warm and process pictures of an ordinary measurement keep their
// ordinary times and stay in the zone statistics; every other picture of a
// measurement leaves them (heavier timers, one draw per list, or the
// improvements off).
inline void flagPicture(){
    const bool ordinary=!state.plan.changed()&&(state.stage==Stage::warm||state.stage==Stage::processes);
    if(!ordinary)flagNextFrameTelemetry(telemetryDiagnosticFrame);
}
// Leaves `stage` set to the next stage that has pictures (or ready).
inline void enter(Stage stage){
    while(stage!=Stage::ready&&!pictures(stage))stage=Stage(unsigned(stage)+1);
    state.stage=stage;state.left=pictures(stage);
    if(stage!=Stage::ready)flagPicture();
    if(stage==Stage::processes||stage==Stage::sections)clearProcessTimers();
    if(stage==Stage::sections){state.partsBefore=gxProfileTotals;gxOwnedSections={};gxOwnedSectionsRefused=0;}
    if(stage==Stage::gpu){
        // Lists added from here on are summed when they complete; the lists of
        // the pictures before are not.
        std::array<std::uint32_t,gxProcessProfileCapacity> ticks;std::array<std::uint16_t,gxProcessProfileCapacity> lists;
        std::array<std::uint32_t,gpuPhases> phaseTicks;std::array<std::uint16_t,gpuPhases> phaseLists;
        duskGxOwnerTimesTake(ticks.data(),lists.data(),phaseTicks.data(),phaseLists.data());
        std::array<std::uint32_t,gpuTextureClasses> textureTicks;std::array<std::uint16_t,gpuTextureClasses> textureLists;
        duskGxTextureTimesTake(textureTicks.data(),textureLists.data());
        gxOwnerIndices={};gxOwnerDraws={};gxCasterIndices=0;
        gxOwnerVertexStore={};
        duskGxOwnerTiming=1;gxOwnerCounting=true;gxVertexStoreCounting=true;
        platformSetGpuDiagnostics(basePhases,true);
    }
    if(stage==Stage::settle){
        duskGxOwnerTiming=0;gxOwnerCounting=false;gxVertexStoreCounting=false;
        state.ownerIndices=gxOwnerIndices;state.ownerDraws=gxOwnerDraws;state.casterIndices=gxCasterIndices;
        state.ownerVertexStore=gxOwnerVertexStore;
        // A dump keeps one draw per list for this last picture too: its
        // command lists are the ones still in RAM when the dump is written,
        // so every job of the ring can be decoded draw by draw
        // (Tools/3ds/gpu_jobs_report.py --draws). In Alpha 21 and 22 this
        // picture was an ordinary one and its lists overwrote the measured
        // ones (the arena starts again with every picture): the times of the
        // draws were in the dump, but which draw each one was had to be
        // guessed from their order.
        if(!state.forDump)platformSetGpuDiagnostics(basePhases,baseDrawTimes);
    }
}
// Starts a measurement that is not part of a dump. False while another one
// runs. `label`: one line of key=value words that says where and when.
inline void begin(const Plan& plan,bool forDump,const char* label){
    state.plan=plan;state.forDump=forDump;state.have=false;state.firstFrame=state.lastFrame=0;state.workerRested=0;
    state.oneDrawCut=false;
    state.oneDrawLeftOut=plan.gpu&&!oneDrawPictures;
    if(state.oneDrawLeftOut)state.plan.gpu=0;
    holdGxWorkerTrials(true);
    state.sums={};state.named={};state.parts={};
    state.ownerTicks={};state.ownerIndices={};state.ownerLists={};state.ownerDraws={};state.phaseTicks={};state.phaseLists={};
    state.ownerVertexStore={};
    state.textureTicks={};state.textureLists={};
    state.casterIndices=0;
    std::snprintf(state.label,sizeof(state.label),"%s",label?label:"");
    if(plan.reference)features::setReference(true);
    features::setWithout(plan.without);
    enter(Stage::warm);
}
// The player walked into a room without one-draw pictures after begin()
// (docs/INVARIANTS.md I-TEST-5): the measurement goes on as one begun in that
// room, without its gpu stage and with `one_draw_lists=left out`. Before the
// stage, the stage is simply not entered. While its lists are on (the gpu
// stage, or a dump's settle picture), the ordinary lists come back from the
// next picture on, the stage's pictures so far are dropped and that next
// picture ends the measurement (advance). Kept this way, every measurement
// is either whole or has no gpu stage at all, and a manual dump (L+R+A) is
// still taken; abandoning the measurement would lose the dump.
inline void leaveOutOneDraw(){
    if(!state.plan.gpu||state.oneDrawLeftOut)return;
    const bool listsOn=state.stage==Stage::gpu||(state.stage==Stage::settle&&state.forDump);
    if(!listsOn&&state.stage!=Stage::warm&&state.stage!=Stage::processes&&state.stage!=Stage::sections)return;
    state.oneDrawLeftOut=true;state.plan.gpu=0;
    if(!listsOn)return;
    duskGxOwnerTiming=0;gxOwnerCounting=false;gxVertexStoreCounting=false;
    platformSetGpuDiagnostics(basePhases,baseDrawTimes);
    state.oneDrawCut=true;
}
// The room's one-draw rule, decided once a picture (serviceDevConsole) for
// the next picture: begin() reads it, and a change to "not here" during a
// measurement leaves its one-draw stage out.
inline void setOneDrawPictures(bool allowed){
    oneDrawPictures=allowed;
    if(!allowed)leaveOutOneDraw();
}
// The comparisons of a dump (above): the chosen improvements only, and none
// while the bottom-screen button holds every improvement off.
inline void planCompares(){
    compareCount=compareAt=0;
    const auto chosen=features::appliedMask();
    if(!chosen||features::manualReference)return;
    compares[compareCount++]={};
    for(const char* name:compareNames){
        const auto mask=features::maskOf(name);
        if(mask==(features::Mask{1}<<unsigned(features::Id::ordon))&&features::ordonStage==features::OrdonStage::none)continue;
        if(mask&chosen)compares[compareCount++]={mask,false,{}};
    }
    compares[compareCount++]={0,true,{}};
}
// The next step of a dump: a comparison, or its full measurement after them.
inline void beginDumpStep(){
    features::setReference(false);features::setWithout(0);
    if(compareAt<compareCount)begin(Plan{comparePictures,0,0,compares[compareAt].reference,compares[compareAt].without},true,nullptr);
    else begin(dumpPlan,true,nullptr);
}
inline bool request(const Plan& plan,const char* label){
    if(state.stage!=Stage::idle||gxWorkerResting())return false;
    begin(plan,false,label);
    return true;
}
inline void write(std::FILE* file);
// The finished measurement as text behind the ones already waiting.
inline void keep(){
    if(sizeof(pending)-pendingBytes<12*1024){++pendingRefused;return;}
    const std::size_t space=sizeof(pending)-pendingBytes;
    if(auto* file=fmemopen(pending+pendingBytes,space,"w")){
        write(file);
        const long written=std::ftell(file);
        const bool failed=std::ferror(file)!=0;
        std::fclose(file);
        // A measurement that filled the space was cut by fmemopen: count it as
        // refused instead of keeping a truncated one (docs/INVARIANTS.md).
        if(failed||written<0||std::size_t(written)+1>=space){++pendingRefused;return;}
        if(written>0)pendingBytes+=std::size_t(written);
    }else ++pendingRefused;
}
// End of a picture. `dumpRequested`: a full dump waits for its measurement
// (started here when none runs). True: that dump can be taken now (its
// measurement is complete). `audioTicks`: the game thread's audio call of
// this picture.
inline bool advance(const FrameTelemetryInput& picture,std::uint64_t audioTicks,bool dumpRequested){
    if(state.stage==Stage::ready){
        if(dumpRequested)return true;
        state.stage=Stage::idle;state.have=false; // the request was withdrawn
        holdGxWorkerTrials(false);
        return false;
    }
    if(state.stage==Stage::idle){
        if(!dumpRequested)return false;
        planCompares();beginDumpStep();
        return false;
    }
    if(!state.firstFrame)state.firstFrame=picture.frame;
    state.workerRested+=gxWorkerResting();
    auto& sum=state.sums[unsigned(state.stage)-1];
    ++sum.pictures;sum.ticks+=picture.ticks;sum.draws+=picture.draws;
    sum.loop+=picture.loopTicks;sum.execution+=picture.executionTicks;sum.paint+=picture.paintTicks;
    sum.update+=picture.updateTicks;sum.draw+=picture.drawTicks;sum.audio+=audioTicks;
    sum.gpuLists+=picture.gpu.gpuListTicks;sum.gpuCopies+=picture.gpu.gpuCopyTicks+picture.gpu.gpuFillTicks;
    sum.gpuIdle+=picture.gpu.gpuIdleTicks;
    sum.gpuWait+=picture.gpu.beginWaitTicks+picture.gpu.endWaitTicks+picture.gpu.completeWaitTicks+picture.gpu.presentWaitTicks;
    if(state.stage==Stage::sections){
        // The named timers are cleared at the start of every picture.
        for(unsigned n=0;n<state.named.size();++n){
            state.named[n].name=gxNamedProfiles[n].name;
            state.named[n].ticks+=gxNamedProfiles[n].ticks;state.named[n].calls+=gxNamedProfiles[n].calls;
        }
    }
    if(state.oneDrawCut){
        // leaveOutOneDraw while the one-draw lists were on: nothing of the gpu
        // stage is kept and this (ordinary) picture ends the measurement, through
        // the settle step below (which only drains the owner times).
        state.oneDrawCut=false;
        state.sums[unsigned(Stage::gpu)-1]={};state.sums[unsigned(Stage::settle)-1]={};
        state.ownerIndices={};state.ownerDraws={};state.casterIndices=0;
        state.ownerVertexStore={};
        state.stage=Stage::settle;state.left=1;
    }
    if(--state.left){flagPicture();return false;}
    state.lastFrame=picture.frame;
    switch(state.stage){
    case Stage::warm:enter(Stage::processes);return false;
    case Stage::processes:
        state.processTicks=gxProcessTicks;state.processCalls=gxProcessCalls;
        enter(Stage::sections);break;
    case Stage::sections:
        for(unsigned n=0;n<state.parts.ticks.size();++n){
            state.parts.ticks[n]=gxProfileTotals.ticks[n]-state.partsBefore.ticks[n];
            state.parts.calls[n]=gxProfileTotals.calls[n]-state.partsBefore.calls[n];
        }
        state.ownedSections=gxOwnedSections;state.ownedSectionsRefused=gxOwnedSectionsRefused;
        clearProcessTimers();
        enter(Stage::gpu);break;
    case Stage::gpu:enter(Stage::settle);break;
    default:
        // The settle picture began with the GPU idle: every measured list is in.
        duskGxOwnerTimesTake(state.ownerTicks.data(),state.ownerLists.data(),state.phaseTicks.data(),state.phaseLists.data());
        duskGxTextureTimesTake(state.textureTicks.data(),state.textureLists.data());
        if(state.forDump&&state.plan.gpu)platformSetGpuDiagnostics(basePhases,baseDrawTimes);
        state.stage=Stage::ready;break;
    }
    if(state.stage!=Stage::ready)return false;
    state.have=true;
    if(state.forDump){
        if(compareAt>=compareCount)return dumpRequested;
        // A comparison ended: the next one, or the full measurement.
        compares[compareAt++].sums=state.sums[unsigned(Stage::processes)-1];
        if(dumpRequested){beginDumpStep();return false;}
        features::setReference(false);features::setWithout(0);
        holdGxWorkerTrials(false);
        compareCount=compareAt=0;state.stage=Stage::idle;state.have=false; // the request was withdrawn
        return false;
    }
    // Not part of a dump: keep the text and go back to ordinary pictures.
    keep();
    if(state.plan.reference)features::setReference(false);
    features::setWithout(0);
    holdGxWorkerTrials(false);
    state.stage=Stage::idle;state.have=false;
    return false;
}
// After the dump was written (or refused): the ordinary pictures again.
inline void finish(){
    if(state.stage==Stage::idle)return;
    duskGxOwnerTiming=0;gxOwnerCounting=false;gxVertexStoreCounting=false;
    platformSetGpuDiagnostics(basePhases,baseDrawTimes);
    // A dump refused in the middle of a comparison leaves no improvement off.
    features::setReference(false);features::setWithout(0);
    holdGxWorkerTrials(false);
    compareCount=compareAt=0;
    state.stage=Stage::idle;state.have=false;
}
// A measurement its zone outlived (the automatic test): nothing of it is kept,
// the improvements and the diagnostics go back to what they were. A dump's
// measurement is not touched (finish() ends it).
inline void abandon(){
    if(state.stage==Stage::idle||state.forDump)return;
    duskGxOwnerTiming=0;gxOwnerCounting=false;gxVertexStoreCounting=false;
    platformSetGpuDiagnostics(basePhases,baseDrawTimes);
    if(state.plan.reference)features::setReference(false);
    features::setWithout(0);
    holdGxWorkerTrials(false);
    state.stage=Stage::idle;state.have=false;
}
// Appends the waiting measurements to `path` and forgets them. SD work: call
// where a pause does not land inside something measured.
inline bool flush(const char* path){
    if(!pendingBytes)return false;
    bool written=false;
    if(auto* file=std::fopen(path,"ab")){
        written=std::fwrite(pending,1,pendingBytes,file)==pendingBytes;
        if(pendingRefused)std::fprintf(file,"\n[measurements refused] count=%u reason=buffer-full\n",pendingRefused);
        std::fclose(file);
    }
    pendingBytes=0;pendingRefused=0;
    return written;
}
// One measurement as text ([measure ...] sections). Times in milliseconds
// per picture of the stage they come from.
inline void write(std::FILE* file){
    if(!state.have)return;
    const double scale=1000.0/double(nativeTickFrequency);
    std::fprintf(file,"\n[measure]\nversion=2\nframes=%llu-%llu\nkind=%s\nreference=%d\nwithout=%s\nworker_rested=%u\nsecond_core=%d\nfeatures=%s\n",
        static_cast<unsigned long long>(state.firstFrame),static_cast<unsigned long long>(state.lastFrame),
        state.forDump?"dump":"burst",int(state.plan.reference),features::maskText(state.plan.without),state.workerRested,
        int(gxWorkerDrawing()),features::text());
    if(state.label[0])std::fprintf(file,"label=%s\n",state.label);
    if(state.oneDrawLeftOut)std::fprintf(file,"one_draw_lists=left out (the PICA stopped in such a picture in this room on the console)\n");
    std::fprintf(file,"note=ms per picture; processes: exclusive times with the process timers alone; sections: inclusive, "
        "nested, their pictures are slower by the timers themselves; gpu: one draw per GPU list, time summed by owner\n");
    for(unsigned n=0;n<stageCount;++n){
        const auto& s=state.sums[n];
        if(!s.pictures)continue;
        const double per=scale/s.pictures;
        std::fprintf(file,"stage=%s pictures=%u ticks_per_picture=%.2f draws=%.1f loop_ms=%.2f exec_ms=%.2f update_ms=%.2f draw_ms=%.2f paint_ms=%.2f "
            "audio_call_ms=%.2f gpu_lists_ms=%.2f gpu_copies_ms=%.2f gpu_idle_ms=%.2f gpu_wait_ms=%.2f\n",stageNames[n],s.pictures,
            double(s.ticks)/s.pictures,double(s.draws)/s.pictures,s.loop*per,s.execution*per,s.update*per,s.draw*per,s.paint*per,
            s.audio*per,s.gpuLists*per,s.gpuCopies*per,s.gpuIdle*per,s.gpuWait*per);
    }
    if(state.forDump&&compareAt&&compareAt==compareCount){
        std::fprintf(file,"\n[measure compare] kind pictures ticks_per_picture draws loop_ms exec_ms update_ms draw_ms paint_ms gpu_lists_ms "
            "gpu_copies_ms gpu_idle_ms gpu_wait_ms (ordinary pictures after 4 warm ones, before the measurement above; "
            "kind: chosen, -name without that improvement, reference without any)\n");
        for(unsigned n=0;n<compareCount;++n){
            const auto& c=compares[n];const auto& m=c.sums;
            if(!m.pictures)continue;
            const double per=scale/m.pictures;
            char kind[24];
            if(c.reference)std::snprintf(kind,sizeof(kind),"reference");
            else if(c.without)std::snprintf(kind,sizeof(kind),"-%s",features::maskText(c.without));
            else std::snprintf(kind,sizeof(kind),"chosen");
            std::fprintf(file,"%s %u %.2f %.1f %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f\n",kind,m.pictures,double(m.ticks)/m.pictures,
                double(m.draws)/m.pictures,m.loop*per,m.execution*per,m.update*per,m.draw*per,m.paint*per,m.gpuLists*per,m.gpuCopies*per,
                m.gpuIdle*per,m.gpuWait*per);
        }
    }
    if(const unsigned count=state.sums[unsigned(Stage::processes)-1].pictures){
        const double per=scale/count;
        std::fprintf(file,"\n[measure processes] profile execute_ms calls draw_ms calls paint_ms calls replay_ms calls (profile -1: nobody's model)\n");
        std::uint64_t total[gxProcessKinds]{};
        auto row=[&](int profile,unsigned owner,bool named){
            const std::uint32_t t[4]{named?state.processTicks[0][profile]:0u,named?state.processTicks[1][profile]:0u,
                state.processTicks[2][owner],state.processTicks[3][owner]};
            const unsigned c[4]{named?state.processCalls[0][profile]:0u,named?state.processCalls[1][profile]:0u,
                state.processCalls[2][owner],state.processCalls[3][owner]};
            if(!(c[0]|c[1]|c[2]|c[3]))return;
            for(unsigned k=0;k<4;++k)total[k]+=t[k];
            std::fprintf(file,"%d %.3f %.1f %.3f %.1f %.3f %.1f %.3f %.1f\n",profile,t[0]*per,double(c[0])/count,t[1]*per,double(c[1])/count,
                t[2]*per,double(c[2])/count,t[3]*per,double(c[3])/count);
        };
        row(-1,0,false);
        for(unsigned profile=0;profile+1<gxProcessProfileCapacity;++profile)row(int(profile),profile+1,true);
        std::fprintf(file,"sum execute_ms=%.3f draw_ms=%.3f paint_ms=%.3f replay_ms=%.3f\n",total[0]*per,total[1]*per,total[2]*per,total[3]*per);
    }
    if(const unsigned count=state.sums[unsigned(Stage::sections)-1].pictures){
        const double per=scale/count;
        std::fprintf(file,"\n[measure sections] ms calls name\n");
        for(const auto& e:state.named)if(e.calls&&e.name)std::fprintf(file,"%.3f %.1f %s\n",e.ticks*per,double(e.calls)/count,e.name);
        static constexpr const char* partNames[]{"command","texture","decode","vertices","submit","wait","stream","copy","encode","vertexDecode",
            "vertexTransform","vertexLighting","vertexFog","gamePaint","gameUpdate","gameDraw","arrayValidate","vertexRigid","vertexCpu",
            "vertexPosition","fusedConvert","fusedCheckedFlush"};
        static_assert(sizeof(partNames)/sizeof(partNames[0])==unsigned(GxProfilePart::count));
        std::fprintf(file,"\n[measure process sections] kind profile ms calls name (kind 0: execute, 1: draw; inclusive, ms per picture of the sections stage)\n");
        for(const auto& e:state.ownedSections){
            if(!e.key)continue;
            const unsigned key=e.key-1,owner=key>>8,index=key&0xff;
            if(!owner||index>=state.named.size()||!state.named[index].name)continue;
            std::fprintf(file,"%u %u %.3f %.1f %s\n",(owner-1)/1024,(owner-1)%1024,e.ticks*per,double(e.calls)/count,state.named[index].name);
        }
        if(state.ownedSectionsRefused)std::fprintf(file,"refused %u\n",state.ownedSectionsRefused);
        std::fprintf(file,"\n[measure parts] ms calls name\n");
        for(unsigned n=0;n<unsigned(GxProfilePart::count);++n)if(state.parts.calls[n])
            std::fprintf(file,"%.3f %.1f %s\n",state.parts.ticks[n]*per,double(state.parts.calls[n])/count,partNames[n]);
    }
    if(const unsigned count=state.sums[unsigned(Stage::gpu)-1].pictures){
        const double per=scale/count;
        // After `indices` (which a test tour empties at every picture): the
        // vertex store counts of gx_profile.hpp GxVertexStoreOwner, per picture.
        // counted: indices seen; misses24, misses31: of them, the ones that
        // miss a store of 24 and of 31 vertices; distinct: the draws' distinct
        // vertices. Then the resident rigid draws alone: their indices, their
        // misses24 and distinct vertices, and what could be had: misses24
        // with the triangles ordered, distinct vertices with equal records
        // welded, misses24 with both.
        std::fprintf(file,"\n[measure gpu owners] profile ms lists draws indices counted misses24 misses31 distinct resident resident_misses24 "
                          "resident_distinct ordered24 welded welded_ordered24 (per picture; profile -1: nobody's model)\n");
        std::uint64_t ticks=0,indices=0;unsigned draws=0;
        GxVertexStoreOwner all{};
        static constexpr std::uint32_t GxVertexStoreOwner::* fields[]{&GxVertexStoreOwner::counted,&GxVertexStoreOwner::misses24,
            &GxVertexStoreOwner::misses31,&GxVertexStoreOwner::distinct,&GxVertexStoreOwner::resident,&GxVertexStoreOwner::residentMisses24,
            &GxVertexStoreOwner::residentDistinct,&GxVertexStoreOwner::ordered24,&GxVertexStoreOwner::welded,&GxVertexStoreOwner::weldedOrdered24};
        static constexpr const char* fieldNames[]{"counted","misses24","misses31","distinct","resident","resident_misses24","resident_distinct",
                                                  "ordered24","welded","welded_ordered24"};
        for(unsigned owner=0;owner<gxProcessProfileCapacity;++owner){
            if(!state.ownerLists[owner]&&!state.ownerDraws[owner]&&!state.ownerVertexStore[owner].counted)continue;
            ticks+=state.ownerTicks[owner];indices+=state.ownerIndices[owner];draws+=state.ownerDraws[owner];
            std::fprintf(file,"%d %.3f %.1f %.1f %.0f",int(owner)-1,state.ownerTicks[owner]*per,double(state.ownerLists[owner])/count,
                double(state.ownerDraws[owner])/count,double(state.ownerIndices[owner])/count);
            for(const auto field:fields){
                all.*field+=state.ownerVertexStore[owner].*field;
                std::fprintf(file," %.0f",double(state.ownerVertexStore[owner].*field)/count);
            }
            std::fprintf(file,"\n");
        }
        std::fprintf(file,"sum ms=%.3f draws=%.1f indices=%.0f casters=%.0f",ticks*per,double(draws)/count,double(indices)/count,
                     double(state.casterIndices)/count);
        for(unsigned n=0;n<std::size(fields);++n)std::fprintf(file," %s=%.0f",fieldNames[n],double(all.*fields[n])/count);
        std::fprintf(file,"\n");
        std::fprintf(file,"\n[measure gpu phases] phase ms lists (per picture)\n");
        for(unsigned phase=0;phase<gpuPhases;++phase)if(state.phaseLists[phase])
            std::fprintf(file,"%u %.3f %.1f\n",phase,state.phaseTicks[phase]*per,double(state.phaseLists[phase])/count);
        // Texture unit 0 when the list's draw ran (gpu_sync_ctru.cpp readOpenList).
        std::fprintf(file,"\n[measure gpu textures] class ms lists texture (per picture)\n");
        static constexpr const char* sides[]{"<=32","64","128","256",">256"};
        static constexpr const char* depths[]{"32bpp","16bpp","<=8bpp"};
        for(unsigned c=0;c<gpuTextureClasses;++c){
            if(!state.textureLists[c])continue;
            const double ms=state.textureTicks[c]*per,lists=double(state.textureLists[c])/count;
            if(!c){std::fprintf(file,"0 %.3f %.1f untextured\n",ms,lists);continue;}
            const unsigned k=(c-1)/2,blend=(c-1)&1,size=k/6,mips=k%6/3,depth=k%3;
            if(size>4){std::fprintf(file,"%u %.3f %.1f unknown\n",c,ms,lists);continue;}
            std::fprintf(file,"%u %.3f %.1f side%s %s %s %s\n",c,ms,lists,sides[size],mips?"mips":"nomips",depths[depth],blend?"blend":"opaque");
        }
    }
}
}
