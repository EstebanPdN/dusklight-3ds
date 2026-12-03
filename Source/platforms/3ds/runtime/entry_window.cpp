#include "entry_window.hpp"
#include "clock.hpp"
#include "frame_telemetry.hpp"
#include "gx_profile.hpp"
#include <dolphin/os.h>
#include <cstring>

// Console side of the entry window (entry_window.hpp). Everything here runs on
// the game thread; the table the other threads charge is only read.
namespace dusk::native::entry {
namespace {
Window window;
unsigned serial{},pictureIndex{};
std::uint64_t lastMark{};
std::array<std::uint64_t,segCount> segTicks{};
Table tableBefore{};
std::array<std::uint32_t,2> indirectTicksBefore{},indirectCallsBefore{};
std::uint64_t decodedBefore{},evictionsBefore{};
std::uint64_t syncsBefore{},takeoversBefore{},byWorkerBefore{},byGameBefore{};
bool armedThisPicture{};
char lastStage[9]{};
int lastRoom{-1};
bool haveScene{};

float ms(std::uint64_t ticks){return float(double(ticks)*1000.0/double(nativeTickFrequency));}
void emitLine(const char* text){OSReport("%s\n",text);}
void snapshot(){
    tableBefore=snapshotTable();
    for(unsigned thread=0;thread<2;++thread){
        indirectTicksBefore[thread]=read(indirectStatsTicks[thread]);
        indirectCallsBefore[thread]=read(indirectStatsCalls[thread]);
    }
    syncsBefore=read(syncs);takeoversBefore=read(takeovers);byWorkerBefore=read(workerDraws);byGameBefore=read(otherDraws);
    decodedBefore=read(decodedBytes);evictionsBefore=read(evictions);

    segTicks={};lastMark=gxProfileTick();
}
void report(){
    const Picture* kept[keptCapacity];
    const unsigned count=window.kept(kept);
    for(unsigned n=0;n<count;++n)formatPicture(window.id(),*kept[n],emitLine);
    formatSummary(window,count,lastStage,lastRoom,emitLine);
}
// Only the stage and room the window ended in are needed by the summary.
void finishWindow(){windowOn=false;report();}
}

void finishEntryOnShutdown(){if(window.abandon(Close::shutdown))finishWindow();}

void armEntryWindow(const char* reason,float holdMs,bool curtain){
    if(window.open()&&window.abandon())finishWindow();
    window.arm(++serial,reason,holdMs,curtain);
    pictureIndex=0;armedThisPicture=true;
    snapshot();
    windowOn=true;
    OSReport("Native entry window %u armed: %s hold=%.0f ms curtain=%d stage=%.8s/%d\n",serial,reason?reason:"",double(holdMs),curtain?1:0,lastStage,lastRoom);
}
void entryObserveScene(const char* stage,int room,bool holdEnabled,bool transitionIdle){
    char now[9]{};
    if(stage)std::strncpy(now,stage,8);
    const bool stageChanged=std::strncmp(now,lastStage,8)!=0;
    const bool roomChanged=room>=0&&room!=lastRoom;
    const bool known=haveScene;
    std::memcpy(lastStage,now,sizeof(lastStage));
    if(room>=0)lastRoom=room;
    haveScene=true;
    if(!known)return;
    // The transition hold arms its own window when it releases the zone.
    if(stageChanged&&!holdEnabled&&now[0])armEntryWindow("stage",0,false);
    else if(roomChanged&&!stageChanged&&transitionIdle&&!window.open())armEntryWindow("room",0,false);
}
void entryPictureBeginSlow(std::uint64_t loopStart){
    snapshot();lastMark=loopStart;armedThisPicture=false;
}
void entryMarkSlow(unsigned segment){
    if(segment>=segRest)return;
    const std::uint64_t now=gxProfileTick();
    segTicks[segment]+=now-lastMark;lastMark=now;
}
void entryPictureEndSlow(const FrameTelemetryInput& in,bool warming,std::uint64_t audioTicks){
    if(!window.open()){windowOn=false;return;}
    Picture p;
    p.frame=std::uint32_t(in.frame);p.index=pictureIndex++;
    if(in.stage)std::strncpy(p.stage,in.stage,sizeof(p.stage)-1);
    p.room=std::int8_t(in.room);p.partial=armedThisPicture;p.warming=warming;
    p.ticks=in.ticks>255?std::uint8_t(255):std::uint8_t(in.ticks);
    p.draws=in.draws>65535?std::uint16_t(65535):std::uint16_t(in.draws);
    p.loop=ms(in.loopTicks);p.audioCall=ms(audioTicks);
    for(unsigned s=0;s<segRest;++s)p.seg[s]=ms(segTicks[s]);
    // Deltas of 32-bit tick sums: wrap-safe subtraction.
    const Table after=snapshotTable();
    for(unsigned n=0;n<partCount;++n){
        p.game[n]=ms(std::uint32_t(after.ticks[0][n]-tableBefore.ticks[0][n]));
        p.bg[n]=ms(std::uint32_t(after.ticks[1][n]-tableBefore.ticks[1][n]));
    }
    for(unsigned thread=0;thread<2;++thread){
        const auto calls=read(indirectStatsCalls[thread])-indirectCallsBefore[thread];
        if(calls)OSReport("Native entry indirect stats f=%u thread=%s scans=%u ms=%.3f (inside cmd)\n",
            p.frame,thread==0?"game":"worker",calls,double(ms(read(indirectStatsTicks[thread])-indirectTicksBefore[thread])));
    }
    const auto& g=in.gpu;
    p.gpuBegin=ms(g.beginWaitTicks);p.gpuEnd=ms(g.endWaitTicks);p.gpuComplete=ms(g.completeWaitTicks);p.gpuPresent=ms(g.presentWaitTicks);
    p.gpuTail=in.gpuTailMilliseconds<0?0.0f:in.gpuTailMilliseconds;
    p.gpuBusy=ms(g.gpuListTicks+g.gpuCopyTicks+g.gpuFillTicks);p.gpuIdle=ms(g.gpuIdleTicks);p.gpuLongest=ms(g.gpuLongestListTicks);
    p.gpuJobs=g.gpuJobs;p.chunks=g.chunks;p.completes=g.completes;p.reclaims=g.reclaims;
    p.syncs=std::uint32_t(read(syncs)-syncsBefore);p.takeovers=std::uint32_t(read(takeovers)-takeoversBefore);
    p.drawnByWorker=std::uint32_t(read(workerDraws)-byWorkerBefore);p.drawnByGame=std::uint32_t(read(otherDraws)-byGameBefore);
    p.binds=std::uint32_t(after.calls[0][1]+after.calls[1][1]-tableBefore.calls[0][1]-tableBefore.calls[1][1]);
    p.conversions=std::uint32_t(after.calls[0][2]+after.calls[1][2]-tableBefore.calls[0][2]-tableBefore.calls[1][2]);
    p.evictions=std::uint32_t(read(evictions)-evictionsBefore);
    p.decodedKb=float(double(std::uint32_t(read(decodedBytes)-decodedBefore))/1024.0);
    p.close();
    if(window.add(p))finishWindow();
    armedThisPicture=false;
}
}
