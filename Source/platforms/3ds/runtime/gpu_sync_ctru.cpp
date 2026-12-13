#include "gpu_sync.hpp"
#include "tape_context.hpp"
#include "logic_pace.hpp"
#include "gx_front.hpp"
#include "gpu_list_capture.hpp"
#include "clock.hpp"
#include "gx_profile.hpp"
#include "gpu_canary.hpp"
#include "disc.hpp"
#include "../gx_texture_pica.hpp"
#include "../gx_geometry_pica.hpp"
#include "gpu_command_arena.hpp"
#include <3ds.h>
#include <3ds/gpu/registers.h>
#include <citro3d.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
extern "C" OSThread* OSGetCurrentThread();
extern "C" void OSReport(const char*,...);
extern "C" unsigned duskGxJobRingCopy(u32*,unsigned,u32*);
namespace dusk::native { void gpuCanaryListSubmitted(const u32* list,u32 bytes); }

namespace {
std::atomic<gxCmdQueue_s*> queue{};
std::atomic<OSThread*> renderOwner{};
std::atomic<bool> queueFailure{};
dusk::native::GpuCompletion noteFailure(dusk::native::GpuCompletion result){
    if(result!=dusk::native::GpuCompletion::complete){
        queueFailure.store(true,std::memory_order_release);
        // Console evidence: a PICA that never raises its IRQ leaves lastEntry
        // behind curEntry. The first few failures are enough to tell.
        static unsigned reports;
        if(reports<6){
            ++reports;const auto* q=queue.load(std::memory_order_acquire);
            OSReport("Native GPU completion failed: result=%u entries=%u submitted=%u done=%u max=%u\n",unsigned(result),
                q?unsigned(q->numEntries):0u,q?unsigned(q->curEntry):0u,q?unsigned(q->lastEntry):0u,q?unsigned(q->maxEntries):0u);
        }
    }
    return result;
}
u32* frameCommands{};u32 frameCommandWords{},loggedCommandWords{};unsigned commandReclaims{};
// Full GPU drains by reason, and the `other` ones by call site (render owner
// only). Reported every reportFrames pictures from platformTakeGpuTelemetry.
constexpr unsigned reportFrames=300,callSites=12;
struct CompleteCount {std::uint32_t count{};std::uint64_t ticks{};};
std::array<CompleteCount,unsigned(dusk::native::GpuCompleteReason::count)> completeByReason{};
struct CompleteSite {const void* caller{};CompleteCount total{};};
std::array<CompleteSite,callSites> completeSites{};CompleteCount completeSiteOverflow{};
unsigned framesSinceReport{};
// Sleeps between queue checks by step (pollPause), same window and owner.
std::uint32_t finePolls{},coarsePolls{};
// Render-owner telemetry and incremental submission state.
dusk::native::GpuFrameTelemetry telemetry{};
unsigned chunkDraws{},drawsSinceSubmit{};
// The draws of the part being assembled (platformSetGpuFirstPart): firstPart
// at the start of a picture, doubled after each automatic split up to
// chunkDraws.
unsigned firstPart{},partDraws{};
// See platformHoldGpuChunks and platformGpuSpanSerial (gpu_sync.hpp).
bool chunkHold{};std::uint32_t spanSerial{};
// GPU time diagnostics (platformSetGpuDiagnostics): one draw per list, and
// the painter phase whose draws the lists being assembled hold.
bool drawTimes{},frameOneDraw{},previousFrameOneDraw{};unsigned currentPhase{};
bool flushRawPresent=true;
std::uint32_t phaseSplits{},phaseSplitsHeld{};
// LCD retrace count observed when the previous frame's queue (including its
// display transfer and buffer swap request) was seen complete.
u32 idleRetrace{};bool idleRetraceValid{};
// The GSP event thread calls the original queue handler and C3D callback
// inside this gate. An idle flag alone precedes callback completion in libctru.
LightLock lifecycleGate=1;
// Citro3D calls gfxScreenSwapBuffers from its queue completion callback.
// Both the callback and the paced producer hold lifecycleGate. The wrapper
// hands the requests back after GPU/LCD work drains, before VBlank waiting.
std::atomic_bool deferLcdSwaps{};
std::atomic<unsigned> deferredLcdSwaps{};
constexpr unsigned swapTop=1,swapTopStereo=2,swapBottom=4;
bool validQueue(const gxCmdQueue_s* input) {
    return input && input->maxEntries && input->numEntries <= input->maxEntries &&
        input->curEntry <= input->numEntries && input->lastEntry <= input->curEntry;
}
bool elapsed(std::uint64_t start,std::uint64_t ticks) {
    return std::uint64_t(svcGetSystemTick())-start>=ticks;
}
// GPU patience. The console PICA is asynchronous: a job can be slow, or never
// signal at all. A wait that passes its ordinary timeout with a job in flight
// keeps waiting up to patienceNanoseconds: a late completion is logged with
// its time and the game goes on; a silent job is a hang and goes to the GPU
// guard (gpu_canary_ctru.cpp), which saves the evidence and restarts.
constexpr std::uint64_t patienceNanoseconds=6000000000ull;
// Between checks of the queue a wait sleeps without holding the IRQ gate (the
// GSP event thread takes it). 100 us steps for the first 2 ms: the usual
// frame-begin and completion tail is well under 1 ms, and the earlier 1 ms
// steps rounded every wait up (Alpha 6 console: gpu_begin 1.01 ms median
// against a 0.59 ms GPU tail). Longer waits go on in 1 ms steps. The
// deadlines below are measured in ticks and unchanged.
void pollPause(std::uint64_t start){
    constexpr std::uint64_t fineTicks=2*dusk::native::nativeTickFrequency/1000;
    const bool fine=std::uint64_t(svcGetSystemTick())-start<fineTicks;
    ++(fine?finePolls:coarsePolls);
    svcSleepThread(fine?100000:1000000);
}
bool jobInFlight(gxCmdQueue_s* input,gxCmdEntry_s& entry,unsigned& index,unsigned& count,std::uint64_t& submitted){
    if(LightLock_TryLock(&lifecycleGate))return false;
    const bool flying=validQueue(input)&&input->lastEntry<input->curEntry;
    if(flying){
        entry=input->entries[input->lastEntry];index=input->lastEntry;count=input->numEntries;
        u32 record[14];
        if(duskGxJobRingCopy(record,1,nullptr)==1&&!std::memcmp(record,entry.data,sizeof(entry.data)))
            submitted=(std::uint64_t(record[9])<<32)|record[8];
    }
    LightLock_Unlock(&lifecycleGate);
    return flying;
}
}
extern "C" void duskOriginalGxCmdQueueInterrupt(GSPGPU_Event);
extern "C" void duskGxJobMarkAssumed(void);
// GPU time sums of ctru_gxqueue.c (same layout as its duskGxJobTimes).
extern "C" void duskGxJobTimesTake(void* out,unsigned bytes);
extern "C" volatile u32 duskGxQueueTag;
extern "C" volatile u32 duskGxQueueOwner;
extern "C" volatile u32 duskGxQueueTexClass;
namespace {
// GPU time by texture state (the gpu stage of a measured dump, one draw per
// list): the open list is read just before it is closed, keeping a copy of
// the texture unit 0 and blend registers it writes, and the list is tagged
// with a class of the state its draw ran with. 0: texture unit 0 off; else
// 1+2*(size*6+mips*3+depth)+blend, size 0..4 = largest side <=32/64/128/256/
// more, depth 0..2 = 24-32/16/4-8 bits per texel. measured_dump.hpp prints
// the sums as [measure gpu textures]. Diagnostic only: never with drawTimes off.
struct TextureShadow{u32 config{},dim{},lod{},type{},colorOp{};};
TextureShadow textureShadow;
void shadowWrite(unsigned reg,u32 value,u32 mask){
    u32 bits{};for(unsigned b=0;b<4;++b)if(mask&(1u<<b))bits|=0xFFu<<(8*b);
    u32* target=reg==0x80?&textureShadow.config:reg==0x82?&textureShadow.dim:reg==0x84?&textureShadow.lod:
        reg==0x8E?&textureShadow.type:reg==0x100?&textureShadow.colorOp:nullptr;
    if(target)*target=(*target&~bits)|(value&bits);
}
void readOpenList(){
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    for(u32 at=0;buffer&&at+1<offset;){
        const u32 header=buffer[at+1];
        const unsigned reg=header&0xFFFF,mask=(header>>16)&15,extra=(header>>20)&255;
        const bool consecutive=header>>31;
        if(at+2+extra>offset)break;
        shadowWrite(reg,buffer[at],mask);
        for(unsigned i=0;i<extra;++i)shadowWrite(consecutive?reg+1+i:reg,buffer[at+2+i],mask);
        at+=2+extra+(extra&1);
    }
    const auto& s=textureShadow;
    if(!(s.config&1)){duskGxQueueTexClass=0;return;}
    const unsigned side=std::max((s.dim>>16)&0x7FF,s.dim&0x7FF);
    const unsigned sideClass=side<=32?0:side<=64?1:side<=128?2:side<=256?3:4;
    const unsigned mips=((s.lod>>16)&15)!=0;
    const unsigned format=s.type&15;
    const unsigned depth=format<=1?0:format<=6?1:2;
    const unsigned blend=(s.colorOp>>8)&1;
    duskGxQueueTexClass=1+2*(sideClass*6+mips*3+depth)+blend;
}
struct GxJobTimes {
    std::uint64_t busy[4];
    std::uint64_t idle,turnaround,longestList;
    std::uint64_t tagBusy[16];
    std::uint32_t jobs,lists;
    std::uint32_t tagJobs[16];
};
static_assert(unsigned(dusk::native::gpuPhaseCount)==DUSK_SHADOW_GPU_LINK_PASS && DUSK_SHADOW_GPU_TAG_END<=16);
// Sums over the report window (reportFrames pictures).
struct GpuTimeReport {
    std::uint64_t lists,copies,fills,idle,turnaround,longest,phase[16];
    std::uint32_t jobs,listCount,pictures,phaseLists[16];
    float longestMs;
};
GpuTimeReport gpuTimes{};
// A missing PPF event alone says nothing about the transfer engine. Advance
// the queue only if readback confirms that this exact transfer finished.
constexpr std::uint64_t transferPatienceNanoseconds=1000000000ull;
constexpr unsigned lostTransferLimit=4;
unsigned lostTransfers{};
// A command list silent for the whole patience (Alpha 21 console, hang 1, a
// list of seven ordinary draws): the PICA stopped, or its completion event
// never reached the queue, as for the transfers above. Before the guard ends
// the session, a helper thread reads blocks of the PICA's own registers back
// through GSP (which draw of the list it had loaded) and sends a list of two
// FINALIZE writes straight to GSP, outside the queue: an idle PICA runs it and
// its P3D event completes the silent job, so the queue moves on and the game
// with it. A helper, because GSP may never answer while the PICA is stopped;
// the guard writes its evidence whatever the helper does.
constexpr unsigned lostListLimit=4;
constexpr std::uint64_t probeWaitNanoseconds=700000000ull;
// The probe above is OFF unless the SD has gpu-probe-on.txt (Alpha 32,
// 2026-12-09). GSPGPU_ReadHWRegs runs in GSP on core 1, with every other
// system module; on a stopped PICA it can stall there (Alpha 3: the dump's
// read of the same registers froze the console). A stalled core 1 takes FS,
// sockets, ptm and the MCU with it, so the guard's evidence and every reboot
// route die too: the item wheel freeze of job 0aa08e25 (F_SP108, D-pad Up,
// 16:09) left no heartbeat, no agent, no Wi-Fi and no Luma dump. The probe's
// gain never showed on hardware: no "PPF event lost" or "completion event
// recovered" line in 806 console logs. Without it a silent job goes straight
// to gpuHang: evidence (the last 32 GSP jobs), then the stuck-game reboot.
bool probeAllowed{};
unsigned lostLists{};
u32* probeList{}; // 16 bytes of linear memory (two FINALIZE writes), made at GX_BindQueue
struct ProbeHelper {
    dusk::native::GpuListProbe result;
    std::atomic<unsigned> publishedBlocks{};
    std::atomic<bool> readsDone{},sentDone{},finished{true};
    std::uint64_t submitted{};
    bool sendList{};
};
ProbeHelper probeHelper;
// Emulator test of this path (Azahar never loses an event): SD file
// gpu-lost-list-test.txt "frame=N" drops the P3D event of the first command
// list completing once N GPU frames have begun.
unsigned long long lostListTestFrame{},framesBegun{};
std::atomic<bool> dropNextList{},droppedForTest{};
void probeHelperMain(void*){
    auto& r=probeHelper.result;
    // Read the external transfer/fill state first so a failed internal
    // register read can still leave useful evidence. Avoid upload ports.
    static constexpr std::uint32_t common[][2]={{0x400000,14},{0x400c00,11},{0x4018e0,5},{0x401000+4*0x110,15}};
    static constexpr std::uint32_t draw[][2]={{0x401000+4*0x080,32},{0x401000+4*0x200,32},
        {0x401000+4*0x220,14},{0x401000+4*0x2b0,14}};
    static_assert(std::size(common)+std::size(draw)==dusk::native::GpuListProbe::blockCapacity);
    static_assert(14+11+5+15+32+32+14+14<=dusk::native::GpuListProbe::wordCapacity);
    unsigned used=0;
    const auto read=[&](const auto& blocks){
        for(const auto& block:blocks){
            const auto n=r.blocks;
            r.blockOffset[n]=block[0];r.blockWords[n]=block[1];
            r.blockResult[n]=GSPGPU_ReadHWRegs(block[0],r.words+used,u8(block[1]*4));
            used+=block[1];++r.blocks;
            probeHelper.publishedBlocks.store(r.blocks,std::memory_order_release);
        }
    };
    read(common);read(draw);
    probeHelper.readsDone.store(true,std::memory_order_release);
    if(probeHelper.sendList){
        // GX_ProcessCommandList (libctru 2.7), with the flush flag.
        const u32 command[8]{0x01000101,u32(reinterpret_cast<std::uintptr_t>(probeList)),16,0,0,0,0,1};
        r.sendResult=gspSubmitGxCommand(command);
        probeHelper.sentDone.store(true,std::memory_order_release);
    }
    probeHelper.finished.store(true,std::memory_order_release);
}
bool sameJob(const gxCmdQueue_s* input,const gxCmdEntry_s& entry,unsigned index){
    return validQueue(input)&&input->lastEntry<input->curEntry&&input->lastEntry==index&&
        !std::memcmp(input->entries[index].data,entry.data,sizeof(entry.data));
}
bool completedTransfer(const dusk::native::GpuListProbe& probe,const gxCmdEntry_s& entry){
    if(probe.blocks<2||probe.blockResult[0]<0||probe.blockResult[1]<0)return false;
    const auto* dma=probe.words+probe.blockWords[0];
    constexpr u32 transferBusy=1u<<30, transferFinished=1u<<8;
    if((probe.words[13]&transferBusy)||(dma[6]&(transferFinished|1u))!=transferFinished)return false;
    const auto address=[](u32 word){return osConvertVirtToPhys(reinterpret_cast<const void*>(std::uintptr_t(word)));};
    const auto* w=entry.data;
    const u32 in=address(w[1]),out=address(w[2]);
    if(!in||!out||dma[0]!=in>>3||dma[1]!=out>>3)return false;
    if((w[0]&0xff)==3)return dma[2]==w[4]&&dma[3]==w[3]&&dma[4]==w[5];
    return dma[8]==w[3]&&dma[9]==w[4]&&dma[10]==w[5]&&dma[4]==w[6];
}
// Only the helper talks to GSP. It may block on a stopped GPU. Publish each
// returned block independently, and never copy a block still being filled.
bool probeSilentJob(gxCmdQueue_s* input,const gxCmdEntry_s& entry,unsigned index,std::uint64_t submitted,unsigned waited,bool final){
    using dusk::native::GpuListProbe;
    if(!probeAllowed)return false;
    const unsigned type=entry.data[0]&0xff;
    const bool transfer=type==3||type==4;
    GpuListProbe snapshot{};
    snapshot.type=type;snapshot.tried=true;
    if(probeHelper.finished.load(std::memory_order_acquire)){
        probeHelper.result={};probeHelper.submitted=submitted;
        probeHelper.publishedBlocks.store(0,std::memory_order_relaxed);
        probeHelper.readsDone.store(false,std::memory_order_relaxed);
        probeHelper.sentDone.store(false,std::memory_order_relaxed);
        probeHelper.sendList=type==1&&probeList&&lostLists<lostListLimit;
        probeHelper.finished.store(false,std::memory_order_release);
        snapshot.helperStarted=threadCreate(probeHelperMain,nullptr,16*1024,0x18,-2,true)!=nullptr;
        if(!snapshot.helperStarted)probeHelper.finished.store(true,std::memory_order_release);
    }else snapshot.helperStarted=probeHelper.submitted==submitted;
    const auto start=std::uint64_t(svcGetSystemTick());
    const std::uint64_t wait=(probeWaitNanoseconds/1000)*dusk::native::nativeTickFrequency/1000000;
    bool moved=false,recoveredTransfer=false;
    while(snapshot.helperStarted&&!elapsed(start,wait)){
        if(!LightLock_TryLock(&lifecycleGate)){
            moved=!sameJob(input,entry,index);
            if(!moved&&transfer&&lostTransfers<lostTransferLimit&&probeHelper.readsDone.load(std::memory_order_acquire)&&
                    completedTransfer(probeHelper.result,entry)){
                duskOriginalGxCmdQueueInterrupt(GSPGPU_EVENT_PPF);
                duskGxJobMarkAssumed();
                recoveredTransfer=moved=true;
            }
            LightLock_Unlock(&lifecycleGate);
            if(moved)break;
        }
        if(probeHelper.finished.load(std::memory_order_acquire)&&!probeHelper.sentDone.load(std::memory_order_relaxed))break;
        svcSleepThread(1000000);
    }
    if(snapshot.helperStarted){
        const auto& source=probeHelper.result;
        snapshot.readsDone=probeHelper.readsDone.load(std::memory_order_acquire);
        snapshot.sentDone=probeHelper.sentDone.load(std::memory_order_acquire);
        if(snapshot.sentDone)snapshot.sendResult=source.sendResult;
        snapshot.blocks=probeHelper.publishedBlocks.load(std::memory_order_acquire);
        unsigned used=0;
        for(unsigned b=0;b<snapshot.blocks;++b){
            snapshot.blockOffset[b]=source.blockOffset[b];snapshot.blockWords[b]=source.blockWords[b];
            snapshot.blockResult[b]=source.blockResult[b];used+=source.blockWords[b];
        }
        std::copy_n(source.words,used,snapshot.words);
    }
    if(!moved&&!LightLock_TryLock(&lifecycleGate)){
        moved=!sameJob(input,entry,index);
        LightLock_Unlock(&lifecycleGate);
    }
    snapshot.answered=moved;
    snapshot.waitedMilliseconds=unsigned((std::uint64_t(svcGetSystemTick())-start)*1000/dusk::native::nativeTickFrequency);
    if(!moved){if(final)dusk::native::gpuCanaryListProbe(snapshot);return false;}
    char text[240];
    if(recoveredTransfer){
        ++lostTransfers;
        std::snprintf(text,sizeof(text),"Note: transfer job %u type %u silent %u ms, readback confirms completion; PPF event lost, game went on (%u of %u)\n",
            index,type,waited,lostTransfers,lostTransferLimit);
    }else if(type==1&&snapshot.sentDone&&snapshot.sendResult>=0){
        ++lostLists;
        std::snprintf(text,sizeof(text),"Note: list job %u silent %u ms, then the queue completed: completion event recovered, game went on (%u of %u)%s\n",
            index,waited,lostLists,lostListLimit,droppedForTest.exchange(false)?" [dropped by gpu-lost-list-test.txt]":"");
    }else return true; // a real event raced the readback
    OSReport("Native GPU guard: %s",text);
    dusk::native::gpuCanaryNote(text);
    return true;
}
// On success the caller owns lifecycleGate; all other returns release it.
dusk::native::GpuCompletion idleAndLock(gxCmdQueue_s* input,std::uint64_t start,
        std::uint64_t ticks,bool run=true) {
    using dusk::native::GpuCompletion;
    const std::uint64_t patience=(patienceNanoseconds/1000)*dusk::native::nativeTickFrequency/1000000;
    bool late=false;gxCmdEntry_s lateEntry{};unsigned transferProbed=~0u;
    for(;;) {
        if(!LightLock_TryLock(&lifecycleGate)) {
            if(!validQueue(input)){LightLock_Unlock(&lifecycleGate);return GpuCompletion::exhausted;}
            if(gxCmdQueueWait(input,0)&&input->lastEntry==input->numEntries){
                if(late)dusk::native::gpuSlowJob(lateEntry.data,unsigned((std::uint64_t(svcGetSystemTick())-start)*1000/dusk::native::nativeTickFrequency));
                return GpuCompletion::complete;
            }
            // Stopped pending entries must execute before any Stop/Clear.
            if(run)gxCmdQueueRun(input);
            LightLock_Unlock(&lifecycleGate);
        }
        if(!run)return GpuCompletion::timedOut;
        if(elapsed(start,ticks)){
            gxCmdEntry_s entry{};unsigned index{},count{};auto submitted=start;
            if(!jobInFlight(input,entry,index,count,submitted)){
                // Nothing submitted is pending: an ordinary queue timeout.
                if(!late||elapsed(start,patience))return GpuCompletion::timedOut;
            }else{
                late=true;lateEntry=entry;
                const auto waited=unsigned((std::uint64_t(svcGetSystemTick())-submitted)*1000/dusk::native::nativeTickFrequency);
                const std::uint64_t transferPatience=(transferPatienceNanoseconds/1000)*dusk::native::nativeTickFrequency/1000000;
                const auto type=entry.data[0]&0xff;
                if((type==3||type==4)&&transferProbed!=index&&elapsed(submitted,transferPatience>ticks?transferPatience:ticks)){
                    transferProbed=index;
                    if(probeSilentJob(input,entry,index,submitted,waited,false)){late=false;start=std::uint64_t(svcGetSystemTick());continue;}
                }
                if(elapsed(submitted,patience>ticks?patience:ticks)){
                    if(probeSilentJob(input,entry,index,submitted,waited,true)){late=false;start=std::uint64_t(svcGetSystemTick());continue;}
                    dusk::native::gpuCanaryHangPicture(frameOneDraw,previousFrameOneDraw);
                    dusk::native::gpuHang(entry.data,index,count,waited);
                }
            }
        }
        pollPause(start);
    }
}
dusk::native::GpuCompletion reserveEntries(gxCmdQueue_s* input,unsigned count,
        std::uint64_t start,std::uint64_t ticks) {
    using dusk::native::GpuCompletion;
    for(;;) {
        if(!LightLock_TryLock(&lifecycleGate)) {
            if(!validQueue(input)||!count||count>input->maxEntries){
                LightLock_Unlock(&lifecycleGate);return GpuCompletion::exhausted;
            }
            if(input->maxEntries-input->numEntries>=count){
                LightLock_Unlock(&lifecycleGate);return GpuCompletion::complete;
            }
            LightLock_Unlock(&lifecycleGate);
            const auto result=idleAndLock(input,start,ticks);
            if(result!=GpuCompletion::complete)return result;
            gxCmdQueueStop(input);gxCmdQueueClear(input);
            // Leave it stopped, matching C3D_FrameBegin. The next completion
            // or FrameEnd runs it after its complete operation is assembled.
            LightLock_Unlock(&lifecycleGate);return GpuCompletion::complete;
        }
        if(elapsed(start,ticks))return GpuCompletion::timedOut;
        pollPause(start);
    }
}
constexpr std::uint64_t queueTimeout=500000000;
std::uint64_t queueTicks(std::uint64_t ns){
    return (ns*dusk::native::nativeTickFrequency+999999999)/1000000000;
}
}
// Capture the public queue binding made by C3D_Init/Fini. Keep Citro3D's own
// queue, IRQ handler and completion callback; do not read a private C3D context
// or replace its callbacks. Linker wrapping supplies the actual binding call.
extern "C" void __real_GX_BindQueue(gxCmdQueue_s*);
extern "C" void __real_gfxScreenSwapBuffers(gfxScreen_t,bool);
extern "C" void __wrap_gfxScreenSwapBuffers(gfxScreen_t screen,bool stereo){
    if(deferLcdSwaps.load(std::memory_order_relaxed)){
        const unsigned request=screen==GFX_TOP?swapTop|(stereo?swapTopStereo:0):swapBottom;
        deferredLcdSwaps.fetch_or(request,std::memory_order_relaxed);
        return;
    }
    __real_gfxScreenSwapBuffers(screen,stereo);
}
extern "C" void __wrap_GX_BindQueue(gxCmdQueue_s* input) {
    if(input)queueFailure.store(false,std::memory_order_release);
    if(input&&!probeList){
        // Made now: at a hang the linear heap may have no 16 bytes left.
        if((probeList=static_cast<u32*>(linearAlloc(16)))){
            for(unsigned n=0;n<4;n+=2){probeList[n]=0x12345678;probeList[n+1]=0x000F0010;} // GPUREG_FINALIZE, as GPUCMD_Split ends a list
            GSPGPU_FlushDataCache(probeList,16);
        }
        if(auto* file=std::fopen("sdmc:/3ds/DuskLight/gpu-present-flush-off.txt","rb")){
            flushRawPresent=false;std::fclose(file);
        }
        if(auto* file=std::fopen("sdmc:/3ds/DuskLight/gpu-probe-on.txt","rb")){
            probeAllowed=true;std::fclose(file);
            OSReport("Native GPU guard: gpu-probe-on.txt, a silent job is probed through GSP before its evidence\n");
        }
        if(auto* file=std::fopen("sdmc:/3ds/DuskLight/gpu-lost-list-test.txt","rb")){
            char text[64]{};std::fread(text,1,sizeof(text)-1,file);std::fclose(file);
            if(const char* at=std::strstr(text,"frame="))lostListTestFrame=std::strtoull(at+6,nullptr,10);
            if(lostListTestFrame)OSReport("Native GPU guard: lost-list test armed at GPU frame %llu\n",lostListTestFrame);
        }
    }
    renderOwner.store(input ? OSGetCurrentThread() : nullptr, std::memory_order_release);
    queue.store(input, std::memory_order_release);
    __real_GX_BindQueue(input);
}
// Every PICA command list must be in RAM before the GPU reads it. Citro3D's
// in-frame C3D_SyncTextureCopy/DisplayTransfer/MemoryFill split the frame with
// no flush flag: upstream relies on C3D_FrameEnd(0) flushing the whole linear
// heap before the queue runs. Here the queue runs mid-frame, so on a New 3DS the
// first capture of the title scene sent a stale list (no FINALIZE, no P3D IRQ):
// every later completion timed out. Azahar has no cache and never showed it.
// The draws in such a list read the geometry arena, so publish it first too.
namespace {
std::atomic<unsigned> gpuAblation{0};
std::atomic<unsigned> gpuAblationSent{0};
// Index blocks of the probes, as offsets from the buffer base (each set once,
// before its mode). A ring: the indices count up and start again after
// `period`. A pair (`far` set): vertex 0 and vertex `far` in turn, two
// vertices that a store addressed by the low bits of the index (16, 32 or 64
// places) would keep in the same place; `period` is then the vertices the
// draw must have.
struct GpuAblationBlock { unsigned bit,period,far; };
constexpr GpuAblationBlock gpuAblationPatterns[]{{4u,1u,0u},{32u,3u,0u},{256u,16u,0u},{512u,64u,0u},{1024u,256u,0u},
                                                 {2048u,24u,0u},{4096u,32u,0u},{8192u,48u,0u},{16384u,65u,64u}};
u32 gpuAblationBlocks[std::size(gpuAblationPatterns)]{};
// Indices of the draws a ring probe met: given the ring, given one triangle
// instead (too few indices to be sure the mesh has the ring's vertices), and
// left alone (a draw that did not name its index buffer in the same list).
std::atomic<u32> gpuAblationRinged{0},gpuAblationSmall{0},gpuAblationAlone{0};
// platformSetGpuAblation: rewrite the values of one finished command list.
// Words come in pairs (value, header); a header names the register, how many
// more values follow and whether they go to consecutive registers.
void ablateGpuList(u32* list,u32 bytes,unsigned mode){
    u32 indexBlock=0;unsigned period=0;
    for(unsigned i=0;i<std::size(gpuAblationPatterns);++i)if(mode&gpuAblationPatterns[i].bit){indexBlock=gpuAblationBlocks[i];period=gpuAblationPatterns[i].period;}
    // A ring reads the draw's first `period` vertices. Only a draw with at
    // least six indices a ring vertex gets it (a mesh has about one vertex for
    // every three to six indices), so that no index reads past the mesh; the
    // others repeat their first triangle (the period 3 block).
    const u32 smallBlock=gpuAblationBlocks[1];
    u32* indexValue=nullptr;u32 indexCount=0,ringed=0,small=0,alone=0;
    u32* p=list;u32* const end=list+bytes/4;
    while(p+1<end){
        const u32 header=p[1];
        const unsigned reg=header&0xffffu,extra=(header>>20)&0xffu;const bool consecutive=(header>>31)!=0;
        u32* const next=p+2+extra+(extra&1u);
        if(next>end)break;
        for(unsigned k=0;k<=extra;++k){
            const unsigned target=consecutive?reg+k:reg;u32& value=k?p[1+k]:p[0];
            if(mode&1u){
                if(target==GPUREG_SCISSORTEST_MODE)value=3;
                else if(target==GPUREG_SCISSORTEST_POS||target==GPUREG_SCISSORTEST_DIM)value=0;
            }
            if((mode&2u)&&target==GPUREG_NUMVERTICES&&value>3)value=3;
            // The indices of a block instead of the draw's own: with period 1
            // every index reads vertex 0 (the vertex program still runs once an
            // index, and no triangle has an area), with period 3 the draw's
            // first triangle is repeated, and so on.
            if(indexBlock){
                if(target==GPUREG_INDEXBUFFER_CONFIG)indexValue=&value;
                else if(target==GPUREG_NUMVERTICES)indexCount=value;
                else if(target==GPUREG_DRAWELEMENTS){
                    if(indexValue){
                        const bool whole=indexCount>=6u*period||!smallBlock;
                        *indexValue=(*indexValue&0x80000000u)|(whole?indexBlock:smallBlock);
                        (whole?ringed:small)+=indexCount;
                    }else alone+=indexCount;
                    indexValue=nullptr;
                }
            }
            // A viewport without size: every vertex is fetched, computed and
            // clipped as usual, and every triangle lands on one point.
            if((mode&8u)&&(target==GPUREG_VIEWPORT_WIDTH||target==GPUREG_VIEWPORT_HEIGHT))value=0;
            // A viewport of one pixel: the triangles keep an area, none covers more than that pixel.
            if(mode&16u){
                if(target==GPUREG_VIEWPORT_WIDTH||target==GPUREG_VIEWPORT_HEIGHT)value=f32tof24(0.5f);
                else if(target==GPUREG_VIEWPORT_INVW||target==GPUREG_VIEWPORT_INVH)value=f32tof31(2.0f)<<1;
            }
            // No texture unit is read.
            if((mode&64u)&&target==GPUREG_TEXUNIT_CONFIG)value&=~7u;
            // No probe changes the vertex layout (3dbrew: a vertex's byte count
            // must equal the sum of its attributes).
        }
        p=next;
    }
    if(ringed)gpuAblationRinged.fetch_add(ringed,std::memory_order_relaxed);
    if(small)gpuAblationSmall.fetch_add(small,std::memory_order_relaxed);
    if(alone)gpuAblationAlone.fetch_add(alone,std::memory_order_relaxed);
}
}
namespace dusk::native {
void platformSetGpuAblation(unsigned mask){
    // What the mode that ends here did to the draws' indices.
    if(const unsigned before=gpuAblation.load(std::memory_order_relaxed);before!=mask){
        const u32 ringed=gpuAblationRinged.exchange(0,std::memory_order_relaxed),small=gpuAblationSmall.exchange(0,std::memory_order_relaxed),
            alone=gpuAblationAlone.exchange(0,std::memory_order_relaxed);
        if(ringed||small||alone)OSReport("Native GPU probe %u: indices given the block %lu, one triangle instead %lu, left alone %lu\n",before,
            static_cast<unsigned long>(ringed),static_cast<unsigned long>(small),static_cast<unsigned long>(alone));
    }
    bool anyBlock=false;
    for(const auto& pattern:gpuAblationPatterns)anyBlock|=(mask&pattern.bit)!=0;
    for(unsigned i=0;i<std::size(gpuAblationPatterns);++i){
        const auto& pattern=gpuAblationPatterns[i];
        // The period 3 block also stands in for a ring on small draws.
        if(!((mask&pattern.bit)||(anyBlock&&i==1))||gpuAblationBlocks[i])continue;
        // 65,536 16-bit indices cover any draw; published once.
        if(auto* block=static_cast<u16*>(linearAlloc(131072))){
            for(unsigned k=0;k<65536;++k)block[k]=u16(pattern.far?(k&1u?pattern.far:0u):k%pattern.period);
            GSPGPU_FlushDataCache(block,131072);
            gpuAblationBlocks[i]=osConvertVirtToPhys(block)-0x18000000u;
        }
        else mask&=~pattern.bit;
    }
    gpuAblation.store(mask,std::memory_order_relaxed);
}
}
extern "C" Result __real_GX_ProcessCommandList(u32*,u32,u8);
extern "C" Result __wrap_GX_ProcessCommandList(u32* list,u32 bytes,u8 flags) {
    if(const unsigned mode=gpuAblation.load(std::memory_order_relaxed),sent=gpuAblationSent.load(std::memory_order_relaxed);mode||sent)[[unlikely]]{
        // A change of mode: Citro3D sends its viewport, its scissor rectangle
        // and its texture units again (C3DiF_Viewport, C3DiF_Scissor,
        // C3DiF_TexStatus). NEVER its vertex buffers (C3DiF_BufInfo, BIT(3)):
        // the native paths write those registers themselves, Citro3D's copy is
        // stale, and sending it stopped the New 3DS's PICA at the first change
        // of mode in two runs (83e8e9f4 and a2d06d54, 2026-12-13).
        if(mode!=sent&&renderOwner.load(std::memory_order_acquire)==OSGetCurrentThread()){__C3D_Context.flags|=BIT(6)|BIT(7)|BIT(14);gpuAblationSent.store(mode,std::memory_order_relaxed);}
        if(mode)ablateGpuList(list,bytes,mode);
    }
    if(renderOwner.load(std::memory_order_acquire)==OSGetCurrentThread()&&!dusk::native::flushGxGeometryForList()){
        const unsigned n=dusk::native::unflushedGxLists();
        if(n<=8||n%1000==0)OSReport("Native GPU: list %u sent with geometry the cache flush refused (K-CACHE-1)\n",n);
    }
    dusk::native::gpuCanaryListSubmitted(list,bytes);
    dusk::native::recordSubmittedGpuList(list,bytes);
    return __real_GX_ProcessCommandList(list,bytes,flags|GX_CMDLIST_FLUSH);
}
// Forward the actual public IRQ handler unchanged, including the originally
// registered C3D callback. The verbatim pinned queue TU has only this entry
// renamed at compilation; the strong public handler cannot be bypassed by the
// installed event TU's co-located weak default (GNU --wrap cannot intercept it).
extern "C" void duskOriginalGxCmdQueueInterrupt(GSPGPU_Event);
extern "C" void gxCmdQueueInterrupt(GSPGPU_Event irq) {
    if(irq==GSPGPU_EVENT_P3D&&dropNextList.exchange(false,std::memory_order_acq_rel)){droppedForTest.store(true);return;}
    LightLock_Lock(&lifecycleGate);
    duskOriginalGxCmdQueueInterrupt(irq);
    LightLock_Unlock(&lifecycleGate);
}
namespace dusk::native {
namespace {bool submitGpu(bool force);}
[[noreturn]] void transferTestStop(const std::uint32_t words[8]){
    const auto type=words[0]&0xff;
    OSReport("Native GPU transfer test: job type %u reported as stopped\n",type);
    gpuCanaryHangPicture(frameOneDraw,previousFrameOneDraw);
    gpuHang(words,0,1,6000);
}
std::uint64_t gxProfileTick(){return svcGetSystemTick();}
bool platformGpuFailurePending(){return queueFailure.load(std::memory_order_acquire);}
namespace {
std::atomic<OSThread*> lentGame{};
std::atomic<void(*)(void*)> lentWanted{};
std::atomic<bool> lent{};
}
void platformLendGpu(OSThread* game,OSThread* worker,bool toQueue,void (*wanted)(void* site)){
    lentGame.store(game,std::memory_order_release);lentWanted.store(wanted,std::memory_order_release);
    renderOwner.store(toQueue&&worker?worker:game,std::memory_order_release);
    lent.store(toQueue,std::memory_order_release);
}
OSThread* platformGpuOwner() {
    // An open run of the second painter (gx_front.hpp) ends first: its front
    // thread is the GPU's game side until then.
    front::claimFrontEnd(front::EndCause::gpu);
    // Lent to the shape queue and the game thread asks: it is about to use
    // the GPU. `wanted` returns at once on the thread that is drawing the
    // queued shapes (the game thread does at a sync).
    if(lent.load(std::memory_order_relaxed))[[unlikely]]{
        if(OSGetCurrentThread()==lentGame.load(std::memory_order_relaxed))if(const auto wanted=lentWanted.load(std::memory_order_relaxed))wanted(__builtin_return_address(0));
    }
    return renderOwner.load(std::memory_order_acquire);
}
bool platformBeginGpuCommands(){
    if(!queue.load(std::memory_order_acquire)||platformGpuOwner()!=OSGetCurrentThread())return false;
    u32 offset{};GPUCMD_GetBuffer(&frameCommands,&frameCommandWords,&offset);
    // The arena a frame really gets (Alpha 6 asked for 512 KiB and logged
    // 65536 words); a larger value only, so a split before this never repeats it.
    if(frameCommandWords>loggedCommandWords){
        loggedCommandWords=frameCommandWords;
        OSReport("Native GPU command arena in frame: %lu words (%lu KiB)\n",static_cast<unsigned long>(frameCommandWords),static_cast<unsigned long>(frameCommandWords/256));
    }
    return frameCommands&&frameCommandWords>=8192&&offset==0;
}
bool platformPrepareGpuDraw(){
    if(!frameCommands||platformGpuOwner()!=OSGetCurrentThread())return false;
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    const auto begin=reinterpret_cast<std::uintptr_t>(frameCommands),at=reinterpret_cast<std::uintptr_t>(buffer);
    if(at<begin||(at-begin)%4||(at-begin)/4>frameCommandWords||size>frameCommandWords-(at-begin)/4||offset>size)return false;
    // Incremental submission: let the PICA start on the draws assembled so far
    // while the CPU keeps translating the rest of the frame. The first part
    // of a picture may be shorter (platformSetGpuFirstPart); with drawTimes
    // every draw closes the list before it.
    const unsigned part=drawTimes?1u:partDraws?partDraws:chunkDraws;
    if(part&&!chunkHold&&++drawsSinceSubmit>=part&&offset){
        if(!platformSubmitGpu())return false;
        if(partDraws&&partDraws<chunkDraws)partDraws=std::min(chunkDraws,2*partDraws);
        GPUCMD_GetBuffer(&buffer,&size,&offset);
    }
    // The list this draw goes into is tagged with its owner (the list before
    // it, closed just above with one draw per list, kept the previous one).
    duskGxQueueOwner=dusk::native::gxDrawOwnerNow();
    if(platformReserveGpuEntries(1,500000000)!=GpuCompletion::complete)return false;
    // A full program/state/uniform update is smaller than this32 KiB reserve.
    // Leave room for C3D's flush/invalidate/end commands before recycling.
    // GPUCMD_Split normally advances through the frame's fixed command arena.
    // With every queued read complete, reusing its initial public span is safe;
    // Citro3D's render targets and hardware state remain part of the same frame.
    // The rule: runtime/gpu_command_arena.hpp (P52; offset<=size holds here).
    return command_arena::ensureRoom(size,offset,8192,[]{
        ++telemetry.reclaims;++spanSerial;
        return platformCompleteGpuFor(GpuCompleteReason::reclaim,500000000)==GpuCompletion::complete;
    },[]{
        GPUCMD_SetBuffer(frameCommands,frameCommandWords,0);
        if(commandReclaims++<4)OSReport("Native GPU completed command block reclaimed (%lu words)\n",static_cast<unsigned long>(frameCommandWords));
    });
}
// P38: room for a raw replay (hud_tape_ctru.cpp runTape, a queued replay the
// game thread skipped the pass for). The same reclaim as above when the rest
// of the arena is shorter; nothing when it is long enough (the usual case).
bool platformEnsureGpuWords(std::uint32_t words){
    if(!frameCommands||platformGpuOwner()!=OSGetCurrentThread())return false;
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(offset<=size&&size-offset>=words)return true;
    if(words>frameCommandWords)return false;
    return command_arena::ensureRoom(size,offset,words,[]{
        ++telemetry.reclaims;++spanSerial;
        return platformCompleteGpuFor(GpuCompleteReason::reclaim,500000000)==GpuCompletion::complete;
    },[]{
        GPUCMD_SetBuffer(frameCommands,frameCommandWords,0);
        if(commandReclaims++<4)OSReport("Native GPU completed command block reclaimed for a replay (%lu words)\n",static_cast<unsigned long>(frameCommandWords));
    });
}

void platformSetGpuChunkDraws(unsigned draws){chunkDraws=draws;drawsSinceSubmit=0;partDraws=firstPart&&firstPart<chunkDraws?firstPart:0;}
void platformSetGpuFirstPart(unsigned draws){firstPart=draws;partDraws=firstPart&&firstPart<chunkDraws?firstPart:0;}
void platformSetGpuDiagnostics(bool phases,bool oneDrawPerList){gpuPhasesOn=phases||oneDrawPerList;drawTimes=oneDrawPerList;}
// Holds nest: a retained screen is recorded inside a HUD tape recording.
void platformHoldGpuChunks(bool hold){
    static unsigned holds;
    if(hold)++holds;else if(holds)--holds;
    chunkHold=holds!=0;
}
std::uint32_t platformGpuSpanSerial(){return spanSerial;}
namespace {
void reportCompletes(){
    const auto ms=[](std::uint64_t ticks){return ticks*1000.0/nativeTickFrequency;};
    const auto& reclaim=completeByReason[unsigned(GpuCompleteReason::reclaim)];
    const auto& canary=completeByReason[unsigned(GpuCompleteReason::canary)];
    const auto& other=completeByReason[unsigned(GpuCompleteReason::other)];
    OSReport("Native GPU completes, last %u pictures: reclaim %lu (%.1f ms) canary %lu (%.1f ms) other %lu (%.1f ms); wait polls 100us %lu 1ms %lu\n",
        framesSinceReport,static_cast<unsigned long>(reclaim.count),ms(reclaim.ticks),static_cast<unsigned long>(canary.count),ms(canary.ticks),
        static_cast<unsigned long>(other.count),ms(other.ticks),static_cast<unsigned long>(finePolls),static_cast<unsigned long>(coarsePolls));
#if defined(__3DS__)
    reportDiscReads(framesSinceReport);
#endif
    // The `other` ones by caller, most expensive first; resolve with addr2line
    // on the ELF. Lines stay under OSReport's 255 characters (bootstrap.cpp).
    std::array<CompleteSite,callSites> sites=completeSites;
    std::sort(sites.begin(),sites.end(),[](const CompleteSite& a,const CompleteSite& b){return a.total.ticks>b.total.ticks;});
    constexpr char prefix[]="Native GPU complete callers:";
    char text[240];std::size_t used=0;
    auto add=[&](const char* format,auto... values){
        char item[48];const int n=std::snprintf(item,sizeof(item),format,values...);
        if(n<=0)return;
        if(used&&used+std::size_t(n)>=sizeof(text)){OSReport("%s\n",text);used=0;}
        if(!used)used=std::size_t(std::snprintf(text,sizeof(text),"%s",prefix));
        used+=std::size_t(std::snprintf(text+used,sizeof(text)-used,"%s",item));
    };
    for(const auto& site:sites)if(site.caller)
        add(" %08lx x%lu %.1f ms",static_cast<unsigned long>(reinterpret_cast<std::uintptr_t>(site.caller)),static_cast<unsigned long>(site.total.count),ms(site.total.ticks));
    if(completeSiteOverflow.count)add(" more x%lu %.1f ms",static_cast<unsigned long>(completeSiteOverflow.count),ms(completeSiteOverflow.ticks));
    if(used)OSReport("%s\n",text);
    completeByReason={};completeSites={};completeSiteOverflow={};framesSinceReport=0;finePolls=coarsePolls=0;
}
}
namespace {
// GPU time of the last reportFrames pictures, per picture (ms): the PICA's
// command lists, transfers and copies, fills; idle and turnaround gaps.
// With phases on, the command-list time of each painter phase.
void reportGpuTimes(){
    auto& r=gpuTimes;
    if(!r.jobs){r={};return;} // no GPU job in the window: no line
    const double scale=1000.0/nativeTickFrequency/r.pictures;
    OSReport("Native GPU time, last %lu pictures, per picture: busy %.1f ms (lists %.1f, copies %.2f, fills %.2f), idle %.1f, turnaround %.2f; "
        "jobs %.1f, lists %.1f, longest list %.1f ms (max %.1f)\n",static_cast<unsigned long>(r.pictures),(r.lists+r.copies+r.fills)*scale,r.lists*scale,
        r.copies*scale,r.fills*scale,r.idle*scale,r.turnaround*scale,double(r.jobs)/r.pictures,double(r.listCount)/r.pictures,
        r.longest*scale,double(r.longestMs));
    if(gpuPhasesOn){
        static const char* const names[gpuPhaseCount]={"frame","sky","world","shadow","actor","xlu","particle","effect","2d"};
        char text[240];int used=std::snprintf(text,sizeof(text),"Native GPU time per phase, ms/lists per picture:");
        for(unsigned phase=0;phase<gpuPhaseCount&&used>0&&used<int(sizeof(text));++phase)
            used+=std::snprintf(text+used,sizeof(text)-used," %s %.2f/%.1f",names[phase],r.phase[phase]*scale,double(r.phaseLists[phase])/r.pictures);
        OSReport("%s\n",text);
        OSReport("Native GPU phase splits: %lu made, %lu inside a held pass (list shared by two phases)%s\n",
            static_cast<unsigned long>(phaseSplits),static_cast<unsigned long>(phaseSplitsHeld),drawTimes?"; one draw per list":"");
        phaseSplits=phaseSplitsHeld=0;
    }
    if(gpuShadowProfileMode!=GpuShadowProfileMode::off){
        constexpr const char* names[]={"link_pass","other_pass","mixed_clear","mixed_link","mixed_other","shared_caster","mixed_pass"};
        static_assert(std::size(names)==DUSK_SHADOW_GPU_TAG_END-DUSK_SHADOW_GPU_LINK_PASS);
        for(unsigned n=0;n<std::size(names);++n){
            const unsigned tag=DUSK_SHADOW_GPU_LINK_PASS+n;
            if(r.phaseLists[tag])
                OSReport("Native shadow GPU jobs: pictures=%lu group=%s lists=%lu ticks=%llu total_ms=%.3f\n",
                    static_cast<unsigned long>(r.pictures),names[n],static_cast<unsigned long>(r.phaseLists[tag]),
                    static_cast<unsigned long long>(r.phase[tag]),double(r.phase[tag])*1000.0/nativeTickFrequency);
        }
    }
    r={};
}
}
GpuFrameTelemetry platformTakeGpuTelemetry(){
    auto value=telemetry;telemetry={};
    GxJobTimes times{};duskGxJobTimesTake(&times,sizeof(times));
    value.gpuListTicks=times.busy[0];value.gpuCopyTicks=times.busy[1]+times.busy[3];value.gpuFillTicks=times.busy[2];
    value.gpuIdleTicks=times.idle;value.gpuTurnTicks=times.turnaround;value.gpuLongestListTicks=times.longestList;
    value.gpuJobs=times.jobs;value.gpuLists=times.lists;
    {auto& r=gpuTimes;
     r.lists+=value.gpuListTicks;r.copies+=value.gpuCopyTicks;r.fills+=value.gpuFillTicks;r.idle+=times.idle;r.turnaround+=times.turnaround;
     r.longest+=times.longestList;r.jobs+=times.jobs;r.listCount+=times.lists;++r.pictures;
     r.longestMs=std::max(r.longestMs,float(times.longestList*1000.0/nativeTickFrequency));
     for(unsigned phase=0;phase<16;++phase){r.phase[phase]+=times.tagBusy[phase];r.phaseLists[phase]+=times.tagJobs[phase];}}
    if(++framesSinceReport>=reportFrames){
        bool any=finePolls||coarsePolls;for(const auto& reason:completeByReason)any|=reason.count!=0;
        if(any)reportCompletes();else framesSinceReport=0;
        reportGpuTimes();
    }
    return value;
}
// A painter phase begins: the lists assembled so far belong to the previous
// one. Game thread only (the painter); the owner check syncs the worker, so
// everything issued before the mark is in the command buffer now.
void markGpuPhaseSlow(unsigned phase){
    if(phase>=gpuPhaseCount||!queue.load(std::memory_order_acquire)||platformGpuOwner()!=OSGetCurrentThread())return;
    if(phase==currentPhase||!frameCommands)return;
    u32 offset{};GPUCMD_GetBuffer(nullptr,nullptr,&offset);
    if(offset){
        if(chunkHold)++phaseSplitsHeld;
        else{
            if(!submitGpu(true))return;
            ++phaseSplits;
        }
    }
    currentPhase=phase;duskGxQueueTag=phase;
}
bool platformSubmitGpu(){return submitGpu(drawTimes);}
bool platformSubmitGpuShadowBoundary(){return submitGpu(true);}
void platformSetGpuShadowTag(unsigned tag){duskGxQueueTag=tag?tag:currentPhase;}
namespace {
// `force`: split here even with two lists ahead of the PICA (the GPU time
// diagnostics, whose lists must end where asked).
bool submitGpu(bool force){
    auto* input=queue.load(std::memory_order_acquire);
    if(!input||!frameCommands||platformGpuOwner()!=OSGetCurrentThread())return false;
    drawsSinceSubmit=0;
    u32 offset{};GPUCMD_GetBuffer(nullptr,nullptr,&offset);
    if(!offset)return true;
    // Keep at most two command lists ahead of the PICA: when it is the slower
    // side, let this part grow instead of filling the bounded GX queue.
    // Not when forced (a full queue then drains in platformReserveGpuEntries).
    if(!force&&validQueue(input)&&input->numEntries-input->lastEntry>=2)return true;
    if(platformReserveGpuEntries(1,500000000)!=GpuCompletion::complete)return false;
    if(!flushGxGeometry()){noteFailure(GpuCompletion::exhausted);return false;}
    if(drawTimes)readOpenList();
    C3D_FrameSplit(GX_CMDLIST_FLUSH);++spanSerial;
    // C3D_FrameBegin leaves the queue stopped; start it without waiting. The
    // IRQ gate is held only for the SDK call; a busy gate means the event
    // thread is already advancing the queue.
    if(!LightLock_TryLock(&lifecycleGate)){
        if(validQueue(input))gxCmdQueueRun(input);
        LightLock_Unlock(&lifecycleGate);
    }
    ++telemetry.chunks;return true;
}
}
GpuCompletion platformQueryGpu(){
    auto* input=queue.load(std::memory_order_acquire);
    if(!input)return GpuCompletion::notReady;
    if(platformGpuOwner()!=OSGetCurrentThread())return GpuCompletion::wrongThread;
    if(LightLock_TryLock(&lifecycleGate))return GpuCompletion::notReady;
    u32 offset{};GPUCMD_GetBuffer(nullptr,nullptr,&offset);
    const bool done=!offset&&validQueue(input)&&input->lastEntry==input->numEntries&&gxCmdQueueWait(input,0);
    LightLock_Unlock(&lifecycleGate);
    return done?GpuCompletion::complete:GpuCompletion::notReady;
}
bool platformBeginGpuFrame(std::uint8_t flags){
    auto* input=queue.load(std::memory_order_acquire);
    if(!input||platformGpuOwner()!=OSGetCurrentThread()){queueFailure.store(true,std::memory_order_release);return false;}
    // VBlank delivery uses the same event thread: never hold its gate here.
    if(flags&C3D_FRAME_SYNCDRAW)C3D_FrameSync();
    const auto waitStart=std::uint64_t(svcGetSystemTick());
    const auto result=idleAndLock(input,waitStart,queueTicks(queueTimeout),!(flags&C3D_FRAME_NONBLOCK));
    telemetry.beginWaitTicks+=std::uint64_t(svcGetSystemTick())-waitStart;
    if(result!=GpuCompletion::complete){
        if(!(flags&C3D_FRAME_NONBLOCK))noteFailure(result);
        return false;
    }
    // The previous frame, its LCD transfer and its swap request are complete.
    idleRetrace=C3D_FrameCounter(0);idleRetraceValid=true;drawsSinceSubmit=0;
    if(lostListTestFrame&&++framesBegun>=lostListTestFrame){lostListTestFrame=0;dropNextList.store(true,std::memory_order_release);}
    partDraws=firstPart&&firstPart<chunkDraws?firstPart:0;
    // The clear and anything before the painter's first mark.
    currentPhase=gpuPhaseFrame;duskGxQueueTag=gpuPhaseFrame;
    // Nonblocking SDK admission under the IRQ/callback gate closes the race
    // between the old callback and C3D's private inFrame transition.
    const bool begun=C3D_FrameBegin(C3D_FRAME_NONBLOCK);
    LightLock_Unlock(&lifecycleGate);
    if(begun){previousFrameOneDraw=frameOneDraw;frameOneDraw=drawTimes;}
    if(!begun&&!(flags&C3D_FRAME_NONBLOCK))noteFailure(GpuCompletion::exhausted);
    return begun;
}
void platformMarkGpuRawDraws(){
    // Tapes run only with the checked Citro3D context. Mark this list,
    // like C3D_DrawElements, so C3Di_SplitFrame flushes its framebuffer
    // before the next transfer. A split consumes this bit exactly once.
    if(flushRawPresent)__C3D_Context.flags|=tapeContextDrawUsed;
}
static bool endGpuFrame(std::uint8_t flags,PicturePace* pace){
    auto* input=queue.load(std::memory_order_acquire);
    if(!input||platformGpuOwner()!=OSGetCurrentThread()){queueFailure.store(true,std::memory_order_release);return false;}
    // Without a per-frame FrameSync, a very short frame after a late one could
    // queue its LCD transfer before the previous swap reached a retrace, i.e.
    // into the buffer still being scanned out. Require one retrace since the
    // previous frame was seen complete; ordinary paced frames never wait here.
    // The IRQ gate is not held: VBlank is delivered by the same event thread.
    if(idleRetraceValid&&C3D_FrameCounter(0)==idleRetrace){
        const auto presentStart=std::uint64_t(svcGetSystemTick());
        for(unsigned tries=0;tries<4&&C3D_FrameCounter(0)==idleRetrace;++tries)gspWaitForVBlank0();
        telemetry.presentWaitTicks+=std::uint64_t(svcGetSystemTick())-presentStart;
    }
    const auto waitStart=std::uint64_t(svcGetSystemTick());
    const auto result=idleAndLock(input,waitStart,queueTicks(queueTimeout));
    telemetry.endWaitTicks+=std::uint64_t(svcGetSystemTick())-waitStart;
    if(result!=GpuCompletion::complete){noteFailure(result);return false;}
    if(input->maxEntries<4){LightLock_Unlock(&lifecycleGate);noteFailure(GpuCompletion::exhausted);return false;}
    // The final list may already have been submitted. Let FrameEnd
    // process only pending words, never a separate flush-only list.
    // Keep space for the SDK's flush, invalidate, depth clear and finalize.
    u32 size{},offset{};GPUCMD_GetBuffer(nullptr,&size,&offset);
    if(offset>size||(offset&&size-offset<12)){
        LightLock_Unlock(&lifecycleGate);noteFailure(GpuCompletion::exhausted);return false;
    }
    gxCmdQueueStop(input);gxCmdQueueClear(input);
    // Queue all final work while stopped. C3D sets all LCD swap flags, then
    // runs the queue. No finish callback can observe partially assembled state.
    if(pace)deferLcdSwaps.store(true,std::memory_order_relaxed);
    if(drawTimes)readOpenList();
    C3D_FrameEnd(flags);
    LightLock_Unlock(&lifecycleGate);
    if(!pace)return true;

    const auto began=std::uint64_t(svcGetSystemTick());
    const auto completed=idleAndLock(input,began,queueTicks(queueTimeout));
    deferLcdSwaps.store(false,std::memory_order_relaxed);
    const unsigned swaps=deferredLcdSwaps.exchange(0,std::memory_order_relaxed);
    const auto ready=std::uint64_t(svcGetSystemTick());
    telemetry.endWaitTicks+=ready-began;
    if(completed!=GpuCompletion::complete){noteFailure(completed);return false;}
    LightLock_Unlock(&lifecycleGate);
    auto retrace=C3D_FrameCounter(0);
    const auto target=pace->target(retrace);
    while(std::bit_cast<std::int32_t>(retrace-target)<0){
        gspWaitForVBlank0();
        retrace=C3D_FrameCounter(0);
    }
    if(swaps&swapTop)__real_gfxScreenSwapBuffers(GFX_TOP,(swaps&swapTopStereo)!=0);
    if(swaps&swapBottom)__real_gfxScreenSwapBuffers(GFX_BOTTOM,false);
    const auto displayed=std::uint64_t(svcGetSystemTick());
    telemetry.presentWaitTicks+=displayed-ready;
    pace->presented(retrace,displayed,ready,nativeTickFrequency*1000ull/59834ull);
    return true;
}
bool platformEndGpuFrame(std::uint8_t flags){return endGpuFrame(flags,nullptr);}
bool platformEndGpuFramePaced(std::uint8_t flags,PicturePace& pace){return endGpuFrame(flags,&pace);}
bool platformInvalidateGpuTextures() {
    if (!queue.load(std::memory_order_acquire) || platformGpuOwner() != OSGetCurrentThread())
        return false;
    invalidateGxTextures();
    return true;
}
GpuCompletion platformReserveGpuEntries(unsigned count,std::uint64_t nanoseconds) {
    auto* input=queue.load(std::memory_order_acquire);
    if(!input)return noteFailure(GpuCompletion::notReady);
    if(platformGpuOwner()!=OSGetCurrentThread())return noteFailure(GpuCompletion::wrongThread);
    if(!nanoseconds||nanoseconds>500000000)return noteFailure(GpuCompletion::timedOut);
    const auto ticks=(nanoseconds*nativeTickFrequency+999999999)/1000000000;
    return noteFailure(reserveEntries(input,count,std::uint64_t(svcGetSystemTick()),ticks));
}
namespace {
GpuCompletion completeGpu(GpuCompleteReason reason,const void* caller,std::uint64_t nanoseconds) {
    GxProfileScope profile(GxProfilePart::wait);
    auto* input = queue.load(std::memory_order_acquire);
    if (!input) return noteFailure(GpuCompletion::notReady);
    if (platformGpuOwner() != OSGetCurrentThread()) return noteFailure(GpuCompletion::wrongThread);
    if (!nanoseconds || nanoseconds > 500000000) return noteFailure(GpuCompletion::timedOut);
    const auto ticks = (nanoseconds * nativeTickFrequency + 999999999) / 1000000000;
    const auto start = std::uint64_t(svcGetSystemTick());
    const auto reserved=reserveEntries(input,1,start,ticks);
    if(reserved!=GpuCompletion::complete)return noteFailure(reserved);
    if(!flushGxGeometry())return noteFailure(GpuCompletion::exhausted);
    if(drawTimes)readOpenList();
    C3D_FrameSplit(GX_CMDLIST_FLUSH);++spanSerial;
    const auto result=idleAndLock(input,start,ticks);
    if(result==GpuCompletion::complete)LightLock_Unlock(&lifecycleGate);
    const std::uint64_t waited=std::uint64_t(svcGetSystemTick())-start;
    telemetry.completeWaitTicks+=waited;++telemetry.completes;
    if(reason==GpuCompleteReason::reclaim)telemetry.reclaimWaitTicks+=waited;
    auto& total=completeByReason[unsigned(reason)];++total.count;total.ticks+=waited;
    if(reason==GpuCompleteReason::other){
        CompleteSite* site=nullptr;
        for(auto& candidate:completeSites)if(candidate.caller==caller||!candidate.caller){site=&candidate;break;}
        auto& counted=site?(site->caller=caller,site->total):completeSiteOverflow;
        ++counted.count;counted.ticks+=waited;
    }
    drawsSinceSubmit=0;
    return noteFailure(result);
}
}
// Not inlined: the return address names the caller in the per-site counts.
__attribute__((noinline)) GpuCompletion platformCompleteGpu(std::uint64_t nanoseconds){
    return completeGpu(GpuCompleteReason::other,__builtin_return_address(0),nanoseconds);
}
GpuCompletion platformCompleteGpuFor(GpuCompleteReason reason,std::uint64_t nanoseconds){
    return completeGpu(reason,__builtin_return_address(0),nanoseconds);
}
}
