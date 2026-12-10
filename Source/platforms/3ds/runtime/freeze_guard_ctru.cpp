// Freeze guard (2026-12-03). forge.test runs in the Palace of Twilight
// (D_MN08A room 10, D_MN08D rooms 53 and 55) stopped
// for good: no GPU stop was recorded, the log ended 4 s before the last
// picture (its SD writer runs below the game on core 0) and the forge.test
// timer, also on core 0 below the game, never ended the run. So the game
// thread kept core 0 busy. This watchdog runs on core 3 (else 2) above
// everything there, wakes every half second, and when the tick heartbeat has
// not moved for `stopSeconds` while the title is in the foreground it writes
// freeze.txt: where the game thread was (frame loop stage, process method,
// tick section) and the newest part of the log ring. In a forge.test run the
// file goes to the output folder and the title ends, so the receiver uploads
// it and the queue goes on without a power cycle.
//
// P65 (2026-12-04): the report itself can wait forever on a lock a stuck
// thread holds (stdout, the log lock, newlib's sfp and malloc locks inside
// ft_abort's fopen, libctru's APT lock and event-thread join inside aptExit);
// a P61 deadlock left the console silent for 8 hours. In a forge.test run a
// last-resort thread (below) is armed when the report begins, when the exit
// begins and at the job's time limit; it leaves for the receiver with kernel
// and service IPC calls only.
#include "freeze_guard.hpp"
#include "durable_file.hpp"
#include "bootstrap.hpp"
#include "gx_profile.hpp"
#include "last_resort.hpp"
#include "release.hpp"
#include <3ds.h>
#include "firm_launch_arm.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <sys/stat.h>

extern "C" void ft_abort(const char* detail) __attribute__((weak));

namespace dusk::native {
namespace {
constexpr unsigned stopSeconds=20;
// In the exit (after the frame loop, forge.test runs) the report waits 30 s:
// the exit's own deadline (exitSeconds) bounds it, and a slow but healthy
// shutdown (SD writes) is not a freeze.
constexpr unsigned exitingStopSeconds=30;
// Luma's Rosalina menu and a debugger hold every thread of the process, the
// guard's too. The guard wakes every 0.5 s, so a wake more than heldSeconds
// after the last one means the whole process stood still: the game's silence
// over that time is no freeze (players saw FREEZE after closing the Luma menu,
// 2026-12-09), and the count starts again.
constexpr unsigned heldSeconds=3;
constexpr std::size_t tailBytes=48*1024;
Thread guard{};
LightEvent stopEvent;
volatile unsigned loopStage{};
// Work beat (2026-12-05, job ab8a3702 case 211): an SD write the game thread finished. The end of a
// forge.test run writes about 1.2 MB of CSV and the dump from the frame loop; at about 27 ms an SD
// call that took over 20 s without a tick and the guard rebooted a healthy console. A finished
// write is progress; a stopped game thread finishes none. Other threads (the log writer) never beat.
volatile unsigned workBeat{};
int guardCore=-3;

const char* stageName(unsigned stage){
    switch(FreezeLoopStage(stage)){
    case FreezeLoopStage::outside:return "outside the frame loop";
    case FreezeLoopStage::loopStart:return "frame loop start";
    case FreezeLoopStage::input:return "input";
    case FreezeLoopStage::execute:return "fapGm_Execute (process logic and painter)";
    case FreezeLoopStage::afterExecute:return "after fapGm_Execute (frame end, pacing)";
    case FreezeLoopStage::exiting:return "exit (shutdown after the frame loop)";
    }
    return "?";
}

// ---- Last resort (P65) ----
// Made at guard start in forge.test runs only (ft_abort linked and
// sdmc:/3ds/forge.test/out present); outside them the guard behaves as
// before. Two detached threads on the guard's core that live until the
// process ends (they must outlive freezeGuardStop: the exit after it is
// covered too); their stacks are on the heap, which libctru unmaps only in
// the last instructions before svcExitProcess.
//
// Nothing on their path takes a lock another thread of this process can
// hold (Tools/3ds/check_freeze_last_resort.py lists the allowed calls and
// refuses any other):
//   kernel: svcWaitSynchronization, svcSignalEvent, svcGetSystemTick,
//           svcSleepThread, svcSendSyncRequest, svcCloseHandle, svcExitProcess;
//   srv:    srvSetBlockingPolicy (a byte of this thread's TLS),
//           srvGetServiceHandleDirect (one srv IPC: strncpy, strnlen,
//           svcSendSyncRequest on srvHandle; no lock, libctru 2.x srv.o);
//   FS:     FSUSER_OpenFile, FSUSER_CreateFile, FSUSER_DeleteFile,
//           FSUSER_RenameFile, FSFILE_Write, FSFILE_Close (IPC on fsuHandle
//           or the file handle; fs.o takes no lock);
//   inline: getThreadCommandBuffer (TLS + 0x80), IPC_Desc_StaticBuffer.
// libctru's APT_PrepareToDoApplicationJump, APT_DoApplicationJump and
// aptExit are not used: each goes through aptSendCommand, which first waits
// on aptLockHandle with svcWaitSynchronization(aptLockHandle, U64_MAX), and
// aptExit then joins the APT event thread with threadJoin(U64_MAX) and may
// call the game's APT hooks. The two commands are sent here by hand, word
// for word as libctru's aptExit sends them (disassembly of libctru.a apt.o):
//   0x00050040 GetAppletManInfo(0xFFFFFFFF)    -> cmd[4] = HOME menu applet id
//   0x00090040 IsRegistered(appid)             -> cmd[2] = registered
//   0x00310100 PrepareToDoApplicationJump(flags 0, title low, title high, media 1 = SD)
//   0x00320084 DoApplicationJump(0x300, 0x20, StaticBuffer(0x300,0), args, StaticBuffer(0x20,2), hmac)
// on a session of the first of APT:S, APT:A, APT:U that srv grants (libctru's
// order), opened at the deadline (APT ports allow few sessions; libctru holds
// none between commands either), then svcExitProcess. The APT module starts
// the receiver once the process has ended, as after libctru's chainload.
//
// 2026-12-04 console (job 5670342a, planted stall "game 60"): the result was
// written but the jump and svcExitProcess left the New 3DS frozen on the last
// picture until the owner rebooted it (17 minutes). So before the jump the
// last resort now reboots the whole console into the receiver, which does
// not depend on this process, APT or the GPU finishing anything:
//   1. ptm:sysm 0x04090080 RebootAsync(0): a normal reboot (the PTM module,
//      not NS, which also serves APT); the console comes back at the HOME
//      menu, where the owner opens forge.test (the Mac's queue monitor tells
//      him); waits rebootWaitSeconds;
//   2. the APT jump and svcExitProcess, as before.
// Not ns:s RebootSystem into the receiver: tried on the console the same day
// (jobs 1d9f90e2, c8e38543, 16b4f8f8, 6705094c): the reboot came and the
// receiver took jobs on its own, but that boot starts the title without the
// HOME menu, and every game the receiver launched then ended within about 10 s
// with no output ("title returned without closing the test"), until a normal
// restart. A queue that silently fails every job is not a recovery.
// The session is opened at guard start (srvGetServiceHandle there is fine),
// so the deadline path only sends IPC words. A "reboot <seconds>"
// stall-test.txt is a rehearsal: the same path with no stall, and if no
// reboot came the game goes on and the guard logs it (no exit, no hang).
constexpr unsigned reportSeconds=25,exitSeconds=50,jobMarginSeconds=30,writerSeconds=3,leaveWaitSeconds=15;
constexpr unsigned rebootWaitSeconds=12; // each reboot request, before the next step
constexpr u64 receiverTitle=0x000400000F7E5100ULL;
constexpr u32 deliverBytes=0x300,hmacBytes=0x20; // libctru's aptChainloadDeliverArgSize and hmac (zeros)
struct LastResort {
    last_resort::Plan plan;
    u64 base{};
    Handle wake{},write{},written{},ptm{},mcu{};
    u32 ptmResult{},rehearsal{},rehearsalMissed{},mcuResult{},leavingMs{},hardRehearsal{};
    FS_Archive archive{};
    FS_Path tempPath{},resultPath{};
    char run[40]{};
    char result[256]{};
    u32 resultLength{};
    alignas(8) u8 deliver[deliverBytes+hmacBytes]{};
};
LastResort* lr{};
Thread lrThread{},lrWriter{},lrSentinel{};
int sentinelCore=-3;
// Last moment (lastResortNowMs + 1, 0 = never) the guard thread saw the game healthy: a tick
// moved, the HOME menu or sleep, or the frame loop not started. Written by guardMain, read by
// the sentinel.
volatile u32 healthyMs{};

unsigned rehearsalSeconds{};
// stall-test.txt "hardreboot N": the rehearsal without the ptm step (the MCU reset alone);
// "sentinel": the guard stops reporting health (the game goes on), so only the core-1 sentinel
// can act: it must reset the console about sentinelSeconds later.
bool hardRehearsalAsked{},sentinelRehearsal{};
int lrCore=-3;

u32 lastResortNowMs(){return u32((svcGetSystemTick()-lr->base)/(SYSCLOCK_ARM11/1000));}
// Any thread, any state: a compare-and-swap, a few stores and one kernel signal.
void armLastResort(unsigned cause,unsigned seconds,const char* text){
    if(!lr)return;
    if(last_resort::arm(lr->plan,cause,lastResortNowMs(),seconds*1000u,text))svcSignalEvent(lr->wake);
}
void lastResortJump(){
    static const char* const names[]{"APT:S","APT:A","APT:U"};
    Handle apt=0;
    for(unsigned attempt=0;attempt<20&&!apt;++attempt){
        for(const char* name:names){
            Handle session=0;
            if(srvGetServiceHandleDirect(&session,name)==0&&session){apt=session;break;}
        }
        if(!apt)svcSleepThread(100000000LL);
    }
    if(!apt)return;
    u32* cmd=getThreadCommandBuffer();
    bool registered=true;
    cmd[0]=0x00050040;cmd[1]=0xFFFFFFFFu;
    if(svcSendSyncRequest(apt)==0&&cmd[1]==0){
        const u32 menu=cmd[4]&0xFFFFu;
        cmd[0]=0x00090040;cmd[1]=menu;
        if(svcSendSyncRequest(apt)==0&&cmd[1]==0)registered=(cmd[2]&0xFFu)!=0;
    }
    // Without a registered HOME menu libctru finalizes instead of jumping;
    // then the process simply ends.
    if(registered){
        cmd[0]=0x00310100;cmd[1]=0;cmd[2]=u32(receiverTitle);cmd[3]=u32(receiverTitle>>32);cmd[4]=1;
        svcSendSyncRequest(apt);
        cmd[0]=0x00320084;cmd[1]=deliverBytes;cmd[2]=hmacBytes;
        cmd[3]=IPC_Desc_StaticBuffer(deliverBytes,0);cmd[4]=reinterpret_cast<u32>(lr->deliver);
        cmd[5]=IPC_Desc_StaticBuffer(hmacBytes,2);cmd[6]=reinterpret_cast<u32>(lr->deliver+deliverBytes);
        svcSendSyncRequest(apt);
    }
    svcCloseHandle(apt);
}
// Hard reset (2026-12-05, job babe2509, case 211 D_MN01/3): the console froze for good, no
// heartbeat, and neither the report (20 s) nor the job limit (930 s) rebooted it: the threads
// on core 3 stopped with the game, and a ptm:sysm reboot asks NS to close the application
// first, which a stuck application never does. The MCU resets the SoC itself: I2C register
// 0x20 (device 3) bit 2 "normal reboot" asserts RESET2 after 5 ms (3dbrew I2C_Registers). Sent
// through mcu::HWC WriteRegister (0x00020082: register, size, read buffer descriptor, pointer),
// a wrapper of the I2C service on the system core, so it needs no thread of this process but
// the caller. The console comes back at the HOME menu like after a ptm reboot.
alignas(4) const u8 mcuNormalReboot[4]{0x04,0,0,0};
// Luma's svcConvertVAToPA (0x90): physical address of a virtual one of this process, 0 if none.
u32 lumaVaToPa(const void* va){
    register u32 r0 asm("r0")=reinterpret_cast<u32>(va);
    register u32 r1 asm("r1")=0;
    asm volatile("svc 0x90":"+r"(r0),"+r"(r1)::"r2","r3","r12","memory");
    return r0;
}
bool onFcramPage0(const void* va){const u32 pa=lumaVaToPa(va);return pa>=0x20000000u&&pa<0x20001000u;}
void lastResortMcuReset(){
    // Forge.test 1.3.5: first the kernel's own reboot with the launch block copied to FCRAM+0
    // (svcKernelSetState 3,1 then 7, what ptm:sysm does after NS): the console then comes back
    // through HOME into the receiver (firm_launch_arm.h) when the boot environment allows it.
    // The copy overwrites physical page 0 (the application's first page), so only when this
    // code, this stack and this command buffer are elsewhere. Then the I2C write as before.
    {
        u32 here=0;
        if(!onFcramPage0(reinterpret_cast<const void*>(&lastResortMcuReset))&&!onFcramPage0(&here)&&
           !onFcramPage0(getThreadCommandBuffer())&&!onFcramPage0(reinterpret_cast<const void*>(&svcKernelSetState))){
            svcKernelSetState(3,1);
            svcKernelSetState(7);
            svcSleepThread(2000000000LL);
        }
    }
    if(!lr->mcu)return;
    u32* cmd=getThreadCommandBuffer();
    cmd[0]=0x00020082;cmd[1]=0x20;cmd[2]=1;
    cmd[3]=IPC_Desc_Buffer(1,IPC_BUFFER_R);cmd[4]=reinterpret_cast<u32>(mcuNormalReboot);
    const s32 sent=svcSendSyncRequest(lr->mcu);
    __atomic_store_n(&lr->mcuResult,sent?u32(sent):(cmd[1]?cmd[1]:1u),__ATOMIC_RELEASE);
    svcSleepThread(s64(rebootWaitSeconds)*1000000000LL);
}
// Returns only when no reboot came.
void lastResortReboot(){
    if(lr->ptm&&!lr->hardRehearsal){
        u32* cmd=getThreadCommandBuffer();
        cmd[0]=0x04090080;cmd[1]=0;cmd[2]=0;
        const s32 sent=svcSendSyncRequest(lr->ptm);
        __atomic_store_n(&lr->ptmResult,sent?u32(sent):(cmd[1]?cmd[1]:1u),__ATOMIC_RELEASE);
        svcSleepThread(s64(rebootWaitSeconds)*1000000000LL);
    }
    lastResortMcuReset();
}
[[noreturn]] void lastResortLeave(unsigned cause){
    __atomic_store_n(&lr->leavingMs,lastResortNowMs()+1u,__ATOMIC_RELEASE);
    // The forge.test result first, on the writer thread and for 3 s at most
    // (the FS module may be the thing that stopped).
    lr->resultLength=u32(last_resort::resultLine(lr->result,sizeof(lr->result),lr->run,lr->plan.text[cause]));
    if(lrWriter&&lr->run[0]){
        svcSignalEvent(lr->write);
        svcWaitSynchronization(lr->written,s64(writerSeconds)*1000000000LL);
    }
    lastResortReboot();
    if(lr->rehearsal){
        // Rehearsal: no reboot came. The game goes on; the guard logs it.
        __atomic_store_n(&lr->rehearsalMissed,1u,__ATOMIC_RELEASE);
        for(;;)svcSleepThread(3600LL*1000000000LL);
    }
    lastResortJump();
    svcExitProcess();
}
void lastResortMain(void*){
    srvSetBlockingPolicy(true); // a full APT port fails at once instead of waiting
    for(;;){
        unsigned cause=0;
        const u32 due=last_resort::earliest(lr->plan,cause);
        const u32 now=lastResortNowMs();
        if(last_resort::expired(due,now))lastResortLeave(cause);
        svcWaitSynchronization(lr->wake,due?s64(last_resort::remaining(due,now))*1000000LL:-1LL);
    }
}
// The sentinel (2026-12-05): on the system core (1), where the console froze with cores 0, 2 and
// 3 silent but core 1 still answering the network. Once a second it checks, without the guard:
// - the guard has not seen the game healthy for sentinelSeconds (the guard itself may be the
//   thread that stopped: its report and the last resort get about 60 s before this);
// - the last resort began to leave sentinelLeaveSeconds ago and the process still runs (a
//   ptm reboot, the result writer or the APT jump waiting forever);
// and then resets the console through the MCU. It never takes a lock, never touches the SD.
constexpr unsigned sentinelSeconds=90,sentinelLeaveSeconds=40,sentinelHeldMs=5000;
void lastResortSentinelMain(void*){
    // A wake long after the last one: the process was held (heldSeconds above); the time since
    // then counts, not the guard's mark from before the hold (resumed: milliseconds + 1).
    u32 lastWake=0,resumed=0;
    for(;;){
        svcSleepThread(1000000000LL);
        // Marks first, then the clock; staleFor also treats a mark newer than the clock as fresh
        // (the guard on core 3 writes healthyMs with its own later time).
        const u32 healthy=__atomic_load_n(&healthyMs,__ATOMIC_ACQUIRE);
        const u32 leaving=__atomic_load_n(&lr->leavingMs,__ATOMIC_ACQUIRE);
        const u32 now=lastResortNowMs();
        if(last_resort::heldAfter(lastWake,now,sentinelHeldMs))resumed=now+1u;
        lastWake=now+1u;
        const bool stalled=last_resort::staleFor(healthy,now,sentinelSeconds*1000u)&&
            !(resumed&&!last_resort::staleFor(resumed,now,sentinelSeconds*1000u));
        const bool stuckLeaving=last_resort::staleFor(leaving,now,sentinelLeaveSeconds*1000u);
        if(stalled||stuckLeaving)lastResortMcuReset();
    }
}
// Create-only: a result the port already wrote (pass or fail) is kept.
void lastResortWriterMain(void*){
    for(;;){
        svcWaitSynchronization(lr->write,-1LL);
        Handle file=0;
        if(R_SUCCEEDED(FSUSER_OpenFile(&file,lr->archive,lr->resultPath,FS_OPEN_READ,0))){
            FSFILE_Close(file);
        }else{
            FSUSER_DeleteFile(lr->archive,lr->tempPath);
            if(R_SUCCEEDED(FSUSER_CreateFile(lr->archive,lr->tempPath,0,lr->resultLength))&&
               R_SUCCEEDED(FSUSER_OpenFile(&file,lr->archive,lr->tempPath,FS_OPEN_WRITE,0))){
                u32 written=0;
                const bool ok=R_SUCCEEDED(FSFILE_Write(file,&written,0,lr->result,lr->resultLength,FS_WRITE_FLUSH))&&written==lr->resultLength;
                FSFILE_Close(file);
                if(!ok||R_FAILED(FSUSER_RenameFile(lr->archive,lr->tempPath,lr->archive,lr->resultPath)))
                    FSUSER_DeleteFile(lr->archive,lr->tempPath);
            }
        }
        svcSignalEvent(lr->written);
    }
}
// Guard start, game thread, before the frame loop (the heap and SD are fine).
void startLastResort(){
    struct stat info{};
    if(!ft_abort||stat("sdmc:/3ds/forge.test/out",&info)!=0)return;
    char run[40]{};unsigned frames=0,timeout=0;
    if(auto* file=std::fopen("sdmc:/3ds/forge.test/active","rb")){
        if(std::fscanf(file,"%32[0-9a-f] %u %u",run,&frames,&timeout)!=3||std::strlen(run)!=32){run[0]=0;timeout=0;}
        std::fclose(file);
    }
    auto* state=new(std::nothrow) LastResort{};
    if(!state)return;
    state->base=svcGetSystemTick();
    std::memcpy(state->run,run,sizeof(run));
    state->tempPath=fsMakePath(PATH_ASCII,"/3ds/forge.test/out/result-guard.tmp");
    state->resultPath=fsMakePath(PATH_ASCII,"/3ds/forge.test/out/result.txt");
    if(R_FAILED(svcCreateEvent(&state->wake,RESET_ONESHOT))||R_FAILED(svcCreateEvent(&state->write,RESET_ONESHOT))||
       R_FAILED(svcCreateEvent(&state->written,RESET_ONESHOT))||
       R_FAILED(FSUSER_OpenArchive(&state->archive,ARCHIVE_SDMC,fsMakePath(PATH_EMPTY,"")))){
        logText("Native freeze guard last resort: refused (kernel events or SD archive)\n");
        return; // the handles and the few bytes stay: start only
    }
    lr=state; // published before its threads exist
    for(const int core:{3,2,-2}){
        lrThread=threadCreate(lastResortMain,nullptr,4096,0x18,core,true);
        if(lrThread){lrCore=core;break;}
    }
    if(!lrThread){lr=nullptr;logText("Native freeze guard last resort: refused (thread)\n");return;}
    lrWriter=threadCreate(lastResortWriterMain,nullptr,4096,0x19,lrCore,true);
    if(R_FAILED(srvGetServiceHandle(&state->ptm,"ptm:sysm")))state->ptm=0;
    if(R_FAILED(srvGetServiceHandle(&state->mcu,"mcu::HWC")))state->mcu=0;
    // forge.test 1.3.5: a reboot from here on comes back through HOME into the receiver, which
    // disarms it when it starts (firm_launch_arm.h).
    // Non-blocking: a full pm:app (4 sessions) must fail here, never wait (forge.test 1.3.5 hung
    // at start on exactly that wait).
    srvSetBlockingPolicy(true);
    const Result armed=ft_fla_set(FT_RECEIVER_TITLE);
    srvSetBlockingPolicy(false);
    // The sentinel: core 1 needs an application CPU share there (one application thread at
    // most, libctru thread.h; the audio mixer uses core 3 unless audio-core.txt says 1). It
    // sleeps all but a few microseconds a second.
    u32 limit=0;
    if(R_SUCCEEDED(APT_GetAppCpuTimeLimit(&limit))&&limit<5)APT_SetAppCpuTimeLimit(5);
    __atomic_store_n(&healthyMs,lastResortNowMs()+1u,__ATOMIC_RELEASE);
    for(const int core:{1,2}){
        lrSentinel=threadCreate(lastResortSentinelMain,nullptr,4096,0x18,core,true);
        if(lrSentinel){sentinelCore=core;break;}
    }
    char text[last_resort::textBytes];
    std::size_t n=last_resort::put(text,0,sizeof(text),"Freeze guard last resort: the job's limit of ");
    n=last_resort::putUnsigned(text,n,sizeof(text),timeout);
    last_resort::put(text,n,sizeof(text)," s passed and the game was still running");
    if(timeout)armLastResort(last_resort::causeJobTimeout,timeout+jobMarginSeconds,text);
    char line[200];
    std::snprintf(line,sizeof(line),"Native freeze guard last resort: on core %d (result writer %s); report %u s, exit %u s, job limit %u+%u s; run %s\n",
        lrCore,lrWriter?"ready":"refused",reportSeconds,exitSeconds,timeout,jobMarginSeconds,run[0]?run:"unknown (no result line)");
    logText(line);
    std::snprintf(line,sizeof(line),"Native freeze guard last resort: normal reboot (ptm:sysm) %s, hard reset (mcu::HWC) %s, sentinel %s on core %d (%u s), reboot launch into the receiver %s (0x%08lX)\n",
        state->ptm?"ready":"refused",state->mcu?"ready":"refused",lrSentinel?"running":"refused",sentinelCore,sentinelSeconds,
        R_SUCCEEDED(armed)?"armed":"refused",static_cast<unsigned long>(armed));
    logText(line);
    if(rehearsalSeconds){
        lr->rehearsal=1;
        lr->hardRehearsal=hardRehearsalAsked?1u:0u;
        std::snprintf(text,sizeof(text),"Last resort rehearsal (stall-test.txt reboot): the console rebooted (normal reboot), no stall");
        armLastResort(last_resort::causeNow,rehearsalSeconds,text);
        std::snprintf(line,sizeof(line),"Native stall test: reboot rehearsal after %u s (no stall; the console should restart to the HOME menu)\n",rehearsalSeconds);
        logText(line);
    }
}

// ---- Planted stall (P65 part 3; SD switch stall-test.txt, docs/DIAGNOSTICS.md) ----
// "<mode> <seconds>": game (the game thread stops in a tick holding stdout's
// lock, so the report blocks at its first line and only the last resort can
// leave), game-free (the same without the lock: the report's own path),
// loader (the first loader thread that reads the disc afterwards stops for
// good; the exit then cannot join it), exit (the game thread stops at the
// start of the exit holding stdout's lock). The file is renamed to
// stall-test-used.txt when read: one run only, so a queue never stalls again.
// A test CIA can set the same text with -DDUSK_STALL_TEST="\"game 30\"".
// Test builds only (DUSK_GAME_DIAGNOSTICS); the public beta ignores the file.
unsigned stallSite{};bool stallHoldsConsole{};u64 stallAt{};unsigned stallTaken{};char stallMode[16]{};
void readStallTest(){
#if defined(DUSK_GAME_DIAGNOSTICS) // test builds only: a public beta never reads it
    const char* text=nullptr;
#if defined(DUSK_STALL_TEST)
    text=DUSK_STALL_TEST;
#endif
    char buffer[64]{};
    constexpr const char* path="sdmc:/3ds/DuskLight/stall-test.txt";
    if(auto* file=std::fopen(path,"rb")){
        const std::size_t n=std::fread(buffer,1,sizeof(buffer)-1,file);buffer[n]=0;std::fclose(file);
        std::remove("sdmc:/3ds/DuskLight/stall-test-used.txt");std::rename(path,"sdmc:/3ds/DuskLight/stall-test-used.txt");
        text=buffer;
    }
    if(!text||!*text)return;
    unsigned seconds=0;
    if(std::sscanf(text,"%15s %u",stallMode,&seconds)<1)return;
    FreezeStallSite site=FreezeStallSite::none;
    if(!std::strcmp(stallMode,"game")){site=FreezeStallSite::game;stallHoldsConsole=true;}
    else if(!std::strcmp(stallMode,"game-free"))site=FreezeStallSite::game;
    else if(!std::strcmp(stallMode,"loader"))site=FreezeStallSite::loader;
    else if(!std::strcmp(stallMode,"exit")){site=FreezeStallSite::exit;stallHoldsConsole=true;}
    else if(!std::strcmp(stallMode,"reboot")){rehearsalSeconds=seconds?seconds:30;return;} // startLastResort arms it
    else if(!std::strcmp(stallMode,"hardreboot")){rehearsalSeconds=seconds?seconds:30;hardRehearsalAsked=true;return;}
    else if(!std::strcmp(stallMode,"sentinel")){sentinelRehearsal=true;logText("Native stall test: sentinel rehearsal (the guard reports no health; the core-1 sentinel must reset the console)\n");return;}
    char line[128];
    if(site==FreezeStallSite::none){
        std::snprintf(line,sizeof(line),"Native stall test: unknown mode \"%s\" (game, game-free, loader, exit, reboot, hardreboot, sentinel)\n",stallMode);
        logText(line);return;
    }
    stallAt=svcGetSystemTick()+u64(seconds)*SYSCLOCK_ARM11;
    __atomic_store_n(&stallSite,unsigned(site),__ATOMIC_RELEASE);
    std::snprintf(line,sizeof(line),"Native stall test: %s after %u s (planted stall, P65)\n",stallMode,seconds);
    logText(line);
#endif
}

// Nothing the guard does once the game stopped may need the heap: in every
// freeze so far nothing at all reached the SD afterwards (not this record,
// not the GPU canary's, not the forge.test result), and each of those starts
// with fopen, i.e. malloc. A game thread stuck inside malloc (a damaged heap)
// holds its lock and stops every thread that allocates, so the console looks
// dead although cores 1-3 still run. A stopped FS module looks the same. So
// the helper threads, the archive and the buffers are made at start; on a
// freeze two helpers each try one thing (malloc, an SD call) and the guard
// tells which of them came back, on the bottom screen first (no SD, no heap),
// then in freeze.txt written with FS calls only. Formats are integer-only:
// newlib's float printing allocates.
constexpr std::size_t recordBytes=40*1024;
struct Helper {Thread thread{};LightEvent go;volatile bool done{};};
Helper mallocProbe,sdWriter;
volatile bool helpersStop{};
char* recordText{};std::size_t recordLength{};
FS_Archive guardArchive{};bool archiveOpen{};
char summary[220];
char sdPath[64];

void mallocProbeMain(void*){
    for(;;){
        LightEvent_Wait(&mallocProbe.go);
        if(helpersStop)return;
        void* p=std::malloc(64);
        std::free(p);
        mallocProbe.done=true;
    }
}
void sdWriterMain(void*){
    for(;;){
        LightEvent_Wait(&sdWriter.go);
        if(helpersStop)return;
        Handle file=0;
        if(archiveOpen&&R_SUCCEEDED(FSUSER_OpenFile(&file,guardArchive,fsMakePath(PATH_ASCII,sdPath),FS_OPEN_WRITE|FS_OPEN_CREATE,0))){
            u32 written=0;
            FSFILE_SetSize(file,0);
            const bool ok=R_SUCCEEDED(FSFILE_Write(file,&written,0,recordText,u32(recordLength),FS_WRITE_FLUSH))&&written==recordLength;
            FSFILE_Close(file);
            sdWriter.done=ok;
        }
    }
}
bool startHelper(Helper& helper,ThreadFunc entry,int core){
    LightEvent_Init(&helper.go,RESET_ONESHOT);
    helper.thread=threadCreate(entry,nullptr,8*1024,0x19,core,false);
    return helper.thread!=nullptr;
}
bool waitHelper(Helper& helper,unsigned seconds){
    helper.done=false;
    LightEvent_Signal(&helper.go);
    for(unsigned n=0;n<seconds*10&&!helper.done;++n)svcSleepThread(100000000LL);
    return helper.done;
}
// Bottom screen, the debug console: printf of strings and integers only.
void screenLine(unsigned row,const char* colour,const char* text){
    std::printf("\x1b[%u;1H%s %-46.46s\x1b[0m",row,colour,text);
}
void flushScreen(){GSPGPU_FlushDataCache(gfxGetFramebuffer(GFX_BOTTOM,GFX_LEFT,nullptr,nullptr),320*240*2);}

void report(unsigned heartbeat,unsigned stoppedSeconds){
    const unsigned stage=loopStage,process=freezeProcessCrumb,section=freezeSectionCrumb;
    const char* sectionName=section&&section-1<gxNamedProfiles.size()?gxNamedProfiles[section-1].name:nullptr;
    const char* kind=!process?"no process method":(process>>16)==0?"execute of":"draw of";
    const unsigned profile=process&0xffffu?(process&0xffffu)-1:0;
    {
        // The last resort first (forge.test runs): every step below may wait
        // on a lock a stuck thread holds. Built without the C library.
        char text[last_resort::textBytes];
        std::size_t n=last_resort::put(text,0,sizeof(text),"Freeze: no tick for ");
        n=last_resort::putUnsigned(text,n,sizeof(text),stoppedSeconds);
        n=last_resort::put(text,n,sizeof(text)," s; ");
        n=last_resort::put(text,n,sizeof(text),stageName(stage));
        n=last_resort::put(text,n,sizeof(text),"; ");
        n=last_resort::put(text,n,sizeof(text),kind);
        n=last_resort::put(text,n,sizeof(text)," profile ");
        n=last_resort::putUnsigned(text,n,sizeof(text),profile);
        n=last_resort::put(text,n,sizeof(text),"; section ");
        n=last_resort::put(text,n,sizeof(text),sectionName?sectionName:section?"(unnamed)":"none");
        last_resort::put(text,n,sizeof(text),"; the report did not end the run (guard last resort)");
        armLastResort(last_resort::causeReport,reportSeconds,text);
    }
    char line[64];
    std::snprintf(line,sizeof(line),"FREEZE: no picture for %u s",stoppedSeconds);screenLine(1,"\x1b[41;37m",line);
    screenLine(2,"",stageName(stage));
    std::snprintf(line,sizeof(line),"%s profile %u",kind,profile);screenLine(3,"",line);
    std::snprintf(line,sizeof(line),"section: %s",sectionName?sectionName:section?"(unnamed)":"none");screenLine(4,"",line);
    screenLine(5,"\x1b[43;30m","testing malloc and the SD...");flushScreen();
    const bool heap=mallocProbe.thread&&waitHelper(mallocProbe,3);
    std::snprintf(summary,sizeof(summary),"Freeze: no tick for %u s; %s; %s profile %u; section %s; malloc %s",stoppedSeconds,stageName(stage),
        kind,profile,sectionName?sectionName:section?"(unnamed)":"none",heap?"answers":"STUCK (heap lock held)");
    if(recordText){
        int n=std::snprintf(recordText,recordBytes,"release=%s\nheartbeat=%u\nstopped_seconds=%u\nloop_stage=%u %s\nprocess_kind=%s\nprocess_profile=%d\n"
            "section_index=%d\nsection_name=%s\nsection_owner=%u\nentry_owner=%u\nguard_core=%d\nmalloc=%s\nsummary=%s\n--- newest log ---\n",
            DUSKLIGHT_RELEASE,heartbeat,stoppedSeconds,stage,stageName(stage),!process?"none":(process>>16)==0?"execute":"draw",
            process&0xffffu?int(profile):-1,section?int(section)-1:-1,sectionName?sectionName:"",unsigned(gxSectionOwner),unsigned(gxEntryOwner),
            guardCore,heap?"answers":"stuck",summary);
        if(n<0)n=0;
        if(std::size_t(n)>=recordBytes)n=int(recordBytes-1);
        recordLength=std::size_t(n)+nativeLogTail(recordText+n,recordBytes-std::size_t(n));
    }
    const bool sd=recordText&&sdWriter.thread&&waitHelper(sdWriter,5);
    std::snprintf(line,sizeof(line),"malloc %s, SD %s",heap?"answers":"STUCK",sd?"answers":"STUCK");
    screenLine(5,heap&&sd?"\x1b[42;30m":"\x1b[41;37m",line);
    logText(summary);logText("\n");
    if(!ft_abort){screenLine(6,"","freeze.txt in /3ds/DuskLight");flushScreen();return;}
    if(!sd){
        screenLine(6,"\x1b[41;37m",lr?"SD stopped: back to forge.test (last resort)":"SD stopped: switch the console off");flushScreen();
        freezeGuardLeaveNow(summary); // returns only without a last resort
        return;
    }
    screenLine(6,"","freeze.txt written; back to forge.test");flushScreen();
    // With a last resort (every forge.test run) the guard never ends the process itself: ft_abort's
    // exit ran with the GX worker, the GPU and the DSP still live, and in cases 211 and 251
    // (2026-12-05) that took the whole console down (Luma's exception screen, no network, no
    // watchdog left). freezeGuardLeaveNow below writes the result and reboots the console instead.
    if(heap&&!lr)ft_abort(summary); // writes the forge.test result (fopen)
    // The heap is held: leave through the last resort (kernel calls only);
    // without one, for the receiver without the result file as before.
    freezeGuardLeaveNow(summary);
    aptSetChainloader(0x000400000F7E5100ULL,MEDIATYPE_SD);
    aptExit();
    svcExitProcess();
}

void guardMain(void*){
    unsigned last=freezeHeartbeat;
    unsigned lastWork=workBeat;
    u64 lastChange=svcGetSystemTick(),lastWake=lastChange;
    bool reported=false,rehearsalLogged=false;
    while(LightEvent_WaitTimeout(&stopEvent,500000000LL)!=0){
        if(lr&&!rehearsalLogged&&__atomic_load_n(&lr->rehearsalMissed,__ATOMIC_ACQUIRE)){
            rehearsalLogged=true;
            char line[160];
            std::snprintf(line,sizeof(line),"Native stall test: reboot rehearsal FAILED: no reboot (ptm:sysm result 0x%08lX); the game goes on\n",
                (unsigned long)__atomic_load_n(&lr->ptmResult,__ATOMIC_ACQUIRE));
            logText(line);
        }
        const unsigned now=freezeHeartbeat,stage=loopStage,work=workBeat;
        const u64 tick=svcGetSystemTick();
        const bool held=tick-lastWake>u64(heldSeconds)*SYSCLOCK_ARM11;
        if(held){
            char line[128];
            std::snprintf(line,sizeof(line),"Native freeze guard: the process was held %u s (Luma menu or a debugger); not counted as a freeze\n",
                unsigned((tick-lastWake)/SYSCLOCK_ARM11));
            logText(line);
        }
        lastWake=tick;
        // HOME menu or sleep stops the frame loop on purpose.
        if(held||now!=last||work!=lastWork||!aptIsActive()||stage==unsigned(FreezeLoopStage::outside)){
            if(lr&&!sentinelRehearsal)__atomic_store_n(&healthyMs,lastResortNowMs()+1u,__ATOMIC_RELEASE);
            last=now;lastWork=work;lastChange=tick;reported=false;continue;
        }
        const unsigned stopped=unsigned((tick-lastChange)/SYSCLOCK_ARM11);
        const unsigned limit=lr&&stage==unsigned(FreezeLoopStage::exiting)?exitingStopSeconds:stopSeconds;
        if(!reported&&stopped>=limit){
            reported=true;
            report(now,stopped);
        }
    }
}
}

// SD inventory (forge.test runs, once per release): the owner's card was
// never listed and the game keeps logs, dumps and tour folders there. Lists
// the folders the game writes with their sizes (FSDIR_Read gives the sizes,
// no stat per file: each SD call costs about 27 ms), the free space, and
// copies the three previous sessions' logs and the GPU and freeze records
// into the output folder, so the receiver uploads them.
namespace {
FS_Archive sdmcArchive(){
    static FS_Archive archive{};static bool opened{};
    if(!opened)opened=R_SUCCEEDED(FSUSER_OpenArchive(&archive,ARCHIVE_SDMC,fsMakePath(PATH_EMPTY,"")));
    return archive;
}
struct Inventory {std::FILE* out{};unsigned entries{};};
std::uint64_t listFolder(Inventory& inv,const char* path,unsigned depth){
    Handle archiveDir=0;
    if(R_FAILED(FSUSER_OpenDirectory(&archiveDir,sdmcArchive(),fsMakePath(PATH_ASCII,path)))){
        std::fprintf(inv.out,"%s\t(cannot open)\n",path);
        return 0;
    }
    struct Scratch {FS_DirectoryEntry batch[16];char children[24][128];};
    auto* scratch=static_cast<Scratch*>(std::malloc(sizeof(Scratch)));
    if(!scratch){FSDIR_Close(archiveDir);std::fprintf(inv.out,"%s\t(no memory)\n",path);return 0;}
    auto& batch=scratch->batch;auto& children=scratch->children;
    std::uint64_t total=0;unsigned files=0;unsigned childCount=0;
    for(;;){
        u32 read=0;
        if(R_FAILED(FSDIR_Read(archiveDir,&read,16,batch))||!read)break;
        for(u32 i=0;i<read;++i){
            char name[128]{};
            const ssize_t n=utf16_to_utf8(reinterpret_cast<std::uint8_t*>(name),batch[i].name,sizeof(name)-1);
            name[n>0&&n<ssize_t(sizeof(name))?n:0]=0;
            char full[256];std::snprintf(full,sizeof(full),"%s/%s",path,name);
            if(batch[i].attributes&FS_ATTRIBUTE_DIRECTORY){
                if(depth<4&&childCount<24)std::snprintf(children[childCount++],sizeof(children[0]),"%s",name);
                else std::fprintf(inv.out,"%s/\t(not listed)\n",full);
                continue;
            }
            total+=batch[i].fileSize;++files;++inv.entries;
            if(inv.entries<=4000)std::fprintf(inv.out,"%s\t%llu\n",full,static_cast<unsigned long long>(batch[i].fileSize));
        }
    }
    FSDIR_Close(archiveDir);
    for(unsigned c=0;c<childCount;++c){
        char full[256];std::snprintf(full,sizeof(full),"%s/%s",path,children[c]);
        total+=listFolder(inv,full,depth+1);
    }
    std::free(scratch);
    std::fprintf(inv.out,"%s/\tTOTAL %llu bytes, %u files here\n",path,static_cast<unsigned long long>(total),files);
    return total;
}
void copyCapped(const char* from,const char* to,std::size_t cap){
    std::FILE* in=std::fopen(from,"rb");
    if(!in)return;
    std::FILE* out=std::fopen(to,"wb");
    if(!out){std::fclose(in);return;}
    // The newest part of a long log: skip its beginning.
    if(std::fseek(in,0,SEEK_END)==0){const long size=std::ftell(in);std::fseek(in,size>long(cap)?size-long(cap):0,SEEK_SET);}
    constexpr std::size_t chunk=16*1024;
    if(char* buffer=static_cast<char*>(std::malloc(chunk))){
        std::size_t n;
        while((n=std::fread(buffer,1,chunk,in))>0)std::fwrite(buffer,1,n,out);
        std::free(buffer);
    }
    std::fclose(out);std::fclose(in);
}
// One-time cleanup (2026-12-03, from the inventory of the owner's card): the
// L+R+A dumps of 2026-11-26 (190 MB, already read) and the loose frame CSVs
// of old console tours. The game data, logs, tour state and other titles stay.
void sdCleanupOnce(){
    struct stat info{};
    if(!ft_abort||stat("sdmc:/3ds/forge.test/out",&info)!=0)return;
    constexpr const char* marker="sdmc:/3ds/DuskLight/sd-cleanup-1-done.txt";
    if(stat(marker,&info)==0)return;
    std::FILE* out=std::fopen("sdmc:/3ds/forge.test/out/sd-cleanup.txt","wb");
    if(!out)return;
    const Result dumps=FSUSER_DeleteDirectoryRecursively(sdmcArchive(),fsMakePath(PATH_ASCII,"/3ds/DuskLight/dumps"));
    std::fprintf(out,"/3ds/DuskLight/dumps/\tresult %08lx\n",static_cast<unsigned long>(dumps));
    Handle dir=0;unsigned removed=0;
    if(R_SUCCEEDED(FSUSER_OpenDirectory(&dir,sdmcArchive(),fsMakePath(PATH_ASCII,"/3ds/DuskLight")))){
        auto* batch=static_cast<FS_DirectoryEntry*>(std::malloc(16*sizeof(FS_DirectoryEntry)));
        char (*names)[96]=static_cast<char(*)[96]>(std::malloc(64*96));
        unsigned count=0;u32 read=0;
        while(batch&&names&&R_SUCCEEDED(FSDIR_Read(dir,&read,16,batch))&&read)
            for(u32 i=0;i<read&&count<64;++i){
                if(batch[i].attributes&FS_ATTRIBUTE_DIRECTORY)continue;
                char name[96]{};const ssize_t n=utf16_to_utf8(reinterpret_cast<std::uint8_t*>(name),batch[i].name,sizeof(name)-1);
                name[n>0&&n<ssize_t(sizeof(name))?n:0]=0;
                if(!std::strncmp(name,"frame-seconds-",14)||!std::strcmp(name,"frames.csv"))std::memcpy(names[count++],name,sizeof(name));
            }
        FSDIR_Close(dir);
        for(unsigned i=0;i<count;++i){
            char path[128];std::snprintf(path,sizeof(path),"sdmc:/3ds/DuskLight/%s",names[i]);
            const bool ok=std::remove(path)==0;removed+=ok;
            std::fprintf(out,"%s\t%s\n",path,ok?"deleted":"kept (remove failed)");
        }
        std::free(names);std::free(batch);
    }
    std::fclose(out);
    if(auto* file=std::fopen(marker,"wb")){std::fputs(DUSKLIGHT_RELEASE,file);std::fclose(file);}
    char line[96];std::snprintf(line,sizeof(line),"Native SD cleanup: dumps result %08lx, %u loose CSVs deleted\n",static_cast<unsigned long>(dumps),removed);
    logText(line);
}
void sdInventoryOnce(){
    struct stat info{};
    if(!ft_abort||stat("sdmc:/3ds/forge.test/out",&info)!=0)return;
    constexpr const char* marker="sdmc:/3ds/DuskLight/sd-inventory-done.txt";
    char done[64]{};
    if(auto* file=std::fopen(marker,"rb")){(void)std::fread(done,1,sizeof(done)-1,file);std::fclose(file);}
    if(!std::strcmp(done,DUSKLIGHT_RELEASE))return;
    const u64 start=svcGetSystemTick();
    Inventory inv;
    inv.out=std::fopen("sdmc:/3ds/forge.test/out/sd-inventory.txt","wb");
    if(!inv.out)return;
    FS_ArchiveResource space{};
    if(R_SUCCEEDED(FSUSER_GetSdmcArchiveResource(&space)))
        std::fprintf(inv.out,"release=%s\nsd_free_bytes=%llu\nsd_total_bytes=%llu\n",DUSKLIGHT_RELEASE,
            static_cast<unsigned long long>(std::uint64_t(space.clusterSize)*space.freeClusters),
            static_cast<unsigned long long>(std::uint64_t(space.clusterSize)*space.totalClusters));
    for(const char* folder:{"/3ds/DuskLight","/3ds/forge.test","/3ds"}){
        if(!std::strcmp(folder,"/3ds")){
            // Only the top level of /3ds: the size of each other title's folder is not ours to read.
            Handle dir=0;
            if(R_SUCCEEDED(FSUSER_OpenDirectory(&dir,sdmcArchive(),fsMakePath(PATH_ASCII,folder)))){
                auto* batch=static_cast<FS_DirectoryEntry*>(std::malloc(16*sizeof(FS_DirectoryEntry)));u32 read=0;
                while(batch&&R_SUCCEEDED(FSDIR_Read(dir,&read,16,batch))&&read)
                    for(u32 i=0;i<read;++i){
                        char name[128]{};const ssize_t n=utf16_to_utf8(reinterpret_cast<std::uint8_t*>(name),batch[i].name,sizeof(name)-1);
                        name[n>0&&n<ssize_t(sizeof(name))?n:0]=0;
                        std::fprintf(inv.out,"/3ds/%s%s\n",name,batch[i].attributes&FS_ATTRIBUTE_DIRECTORY?"/":"");
                    }
                std::free(batch);
                FSDIR_Close(dir);
            }
            continue;
        }
        listFolder(inv,folder,0);
    }
    std::fprintf(inv.out,"files=%u\nseconds=%.1f\n",inv.entries,double(svcGetSystemTick()-start)/SYSCLOCK_ARM11);
    std::fclose(inv.out);
    constexpr std::size_t cap=512*1024;
    copyCapped("sdmc:/3ds/DuskLight/log-1.txt","sdmc:/3ds/forge.test/out/previous-log-1.txt",cap);
    copyCapped("sdmc:/3ds/DuskLight/log-2.txt","sdmc:/3ds/forge.test/out/previous-log-2.txt",cap);
    copyCapped("sdmc:/3ds/DuskLight/log-3.txt","sdmc:/3ds/forge.test/out/previous-log-3.txt",cap);
    copyCapped("sdmc:/3ds/DuskLight/gpu-hangs.txt","sdmc:/3ds/forge.test/out/previous-gpu-hangs.txt",cap);
    copyCapped("sdmc:/3ds/DuskLight/freeze.txt","sdmc:/3ds/forge.test/out/previous-freeze.txt",cap);
    copyCapped("sdmc:/3ds/DuskLight/gx-worker-learned.txt","sdmc:/3ds/forge.test/out/previous-gx-worker-learned.txt",cap);
    if(auto* file=std::fopen(marker,"wb")){std::fputs(DUSKLIGHT_RELEASE,file);std::fclose(file);}
    char line[96];std::snprintf(line,sizeof(line),"Native SD inventory: %u files listed in %.1f s\n",inv.entries,double(svcGetSystemTick()-start)/SYSCLOCK_ARM11);
    logText(line);
}
}

void freezeGuardStage(FreezeLoopStage stage){loopStage=unsigned(stage);}

void freezeGuardStart(){
    if(guard)return;
    sdInventoryOnce();
    sdCleanupOnce();
    readStallTest();
    // Before the guard thread: it reads `lr` in report().
    if(!lr)startLastResort();
    LightEvent_Init(&stopEvent,RESET_STICKY);
    // Joinable: freezeGuardStop joins it before libc unmaps its stack.
    for(const int core:{3,2,-2}){
        guard=threadCreate(guardMain,nullptr,8*1024,0x18,core,false);
        if(guard){guardCore=core;break;}
    }
    if(guard){
        // Everything a report needs, made now: see report().
        recordText=static_cast<char*>(std::malloc(recordBytes));
        archiveOpen=R_SUCCEEDED(FSUSER_OpenArchive(&guardArchive,ARCHIVE_SDMC,fsMakePath(PATH_EMPTY,"")));
        struct stat info{};
        std::snprintf(sdPath,sizeof(sdPath),"%s",ft_abort&&stat("sdmc:/3ds/forge.test/out",&info)==0?"/3ds/forge.test/out/freeze.txt":"/3ds/DuskLight/freeze.txt");
        startHelper(mallocProbe,mallocProbeMain,guardCore);
        startHelper(sdWriter,sdWriterMain,guardCore);
    }
    char line[96];
    std::snprintf(line,sizeof(line),guard?"Native freeze guard: on core %d, %u s without a tick\n":"Native freeze guard: refused\n",guardCore,stopSeconds);
    logText(line);
}

void freezeGuardExitBegin(){
    // First: everything after this may wait forever (joins of stuck workers,
    // a guard stuck in its report, libctru's aptExit).
    char text[last_resort::textBytes];
    std::size_t n=last_resort::put(text,0,sizeof(text),"Freeze guard last resort: the game's exit (shutdown after the frame loop) did not end within ");
    n=last_resort::putUnsigned(text,n,sizeof(text),exitSeconds);
    last_resort::put(text,n,sizeof(text)," s");
    armLastResort(last_resort::causeExit,exitSeconds,text);
    loopStage=unsigned(FreezeLoopStage::exiting);
    freezeGuardExitStep("exit begin (last resort armed)");
    freezeGuardStallPoint(FreezeStallSite::exit);
}
void freezeGuardExitStep(const char* step){
    if(!lr)return;
    char line[160];
    std::size_t n=last_resort::putUnsigned(line,0,sizeof(line),lastResortNowMs());
    n=last_resort::put(line,n,sizeof(line)," ");
    n=last_resort::put(line,n,sizeof(line),step);
    last_resort::put(line,n,sizeof(line),"\n");
    durableAppendText("/3ds/forge.test/out/exit-steps.txt",line);
}
// Item wheel trace (Alpha 32, the D-pad Up freeze of job 0aa08e25): with
// sdmc:/3ds/DuskLight/ring-trace.txt present, opening the wheel and the next
// steps of its screen capture each append one durable line (FS_WRITE_FLUSH) to
// /3ds/forge.test/out/ring-steps.txt, so a whole-console freeze still names
// its last step. Each line costs one SD write (tens of ms): test builds only.
namespace {
// Read and written by the game thread (wheel open) and by whichever thread
// runs the capture (the GX worker on core 2 when the copy waits in its queue).
std::atomic<int> ringTraceOn{-1};
std::atomic<unsigned> ringTraceLeft{},ringTraceOpens{};
void ringTraceLine(const char* what){
    char line[160];
    const auto ms=unsigned(svcGetSystemTick()/(SYSCLOCK_ARM11/1000));
    std::size_t n=last_resort::putUnsigned(line,0,sizeof(line),ms);
    n=last_resort::put(line,n,sizeof(line)," open ");
    n=last_resort::putUnsigned(line,n,sizeof(line),ringTraceOpens.load(std::memory_order_relaxed));
    n=last_resort::put(line,n,sizeof(line)," ");
    n=last_resort::put(line,n,sizeof(line),what);
    last_resort::put(line,n,sizeof(line),"\n");
    durableAppendText("/3ds/forge.test/out/ring-steps.txt",line);
}
}
extern "C" void duskRingTraceArm(const char* what){
    if(ringTraceOn.load(std::memory_order_acquire)<0){
        FILE* file=std::fopen("sdmc:/3ds/DuskLight/ring-trace.txt","rb");
        ringTraceOn.store(file!=nullptr,std::memory_order_release);if(file)std::fclose(file);
    }
    if(ringTraceOn.load(std::memory_order_acquire)<=0)return;
    ringTraceOpens.fetch_add(1,std::memory_order_relaxed);ringTraceLeft.store(12,std::memory_order_release);
    ringTraceLine(what);
}
extern "C" void duskRingTraceStep(const char* step){
    if(ringTraceOn.load(std::memory_order_acquire)<=0)return;
    unsigned left=ringTraceLeft.load(std::memory_order_acquire);
    while(left&&!ringTraceLeft.compare_exchange_weak(left,left-1,std::memory_order_acq_rel)){}
    if(!left)return;
    ringTraceLine(step);
}
// The Mac's close order (forge.test heartbeat) and the port's time limit.
// A stuck game: the last resort writes the record and reboots at once. ft_abort's exit (aptExit,
// svcExitProcess) is never given time first: with the GX worker, the GPU and the DSP live it
// crashed the ARM11 kernel in this process (Luma crash_dump_00000129: DuskBoot, SVC mode,
// prefetch abort at pc 0, 2026-12-05).
// A healthy game (2026-12-09): the reboot ends this process the same way. NS terminates it with
// the GX worker on core 2, the GPU and the DSP live, and the kernel panicked on core 1 in ptm's
// context (Luma crash_dump_00000001: ptm, SVC mode, BKPT in the kernel at fff1c848; job
// 840b0635, stopped on the Mac in case 82 while the game ran at 30 pictures a second). So a
// healthy game leaves through its own shutdown instead: the frame loop ends at the next picture
// (freezeGuardCloseRequested), audio, the GX worker, the GPU and the graphics stop, and only then
// does main hand the reason to ft_abort (freezeGuardClosedReason). The last resort stays armed
// for closeExitSeconds in case that shutdown stops; this thread (the port's heartbeat or time
// limit) never returns into ft_abort while the hardware runs.
namespace {
constexpr unsigned closeExitSeconds=45,closeHealthyMs=3000;
char closeText[last_resort::textBytes]{};
unsigned closeOrdered{};
}
void freezeGuardCloseOrder(const char* reason){
    const unsigned stage=__atomic_load_n(&loopStage,__ATOMIC_ACQUIRE);
    const bool inLoop=stage!=unsigned(FreezeLoopStage::outside)&&stage!=unsigned(FreezeLoopStage::exiting);
    const u32 healthy=lr?__atomic_load_n(&healthyMs,__ATOMIC_ACQUIRE):0u;
    if(!lr||!inLoop||last_resort::staleFor(healthy,lastResortNowMs(),closeHealthyMs)){
        freezeGuardLeaveNow(reason);
        return;
    }
    last_resort::put(closeText,0,sizeof(closeText),reason?reason:"Closed by the Mac");
    char text[last_resort::textBytes];
    std::size_t n=last_resort::put(text,0,sizeof(text),closeText);
    n=last_resort::put(text,n,sizeof(text),"; the game's own shutdown did not end within ");
    n=last_resort::putUnsigned(text,n,sizeof(text),closeExitSeconds);
    last_resort::put(text,n,sizeof(text)," s");
    armLastResort(last_resort::causeNow,closeExitSeconds,text);
    __atomic_store_n(&closeOrdered,1u,__ATOMIC_RELEASE);
    char line[last_resort::textBytes+64];
    std::snprintf(line,sizeof(line),"Native freeze guard: close order while healthy, the game shuts down by itself: %s\n",closeText);
    logText(line);
    for(;;)svcSleepThread(3600LL*1000000000LL);
}
bool freezeGuardCloseRequested(){return __atomic_load_n(&closeOrdered,__ATOMIC_ACQUIRE)!=0;}
const char* freezeGuardClosedReason(){return freezeGuardCloseRequested()?closeText:nullptr;}
void freezeGuardLeaveNow(const char* reason){
    if(!lr)return;
    armLastResort(last_resort::causeNow,0,reason);
    // The last resort ends the process; only if it is stuck itself (srv or
    // APT not answering) does the caller go on with its own exit.
    for(unsigned n=0;n<leaveWaitSeconds*10;++n)svcSleepThread(100000000LL);
}
void freezeGuardStallPoint(FreezeStallSite site){
    if(site==FreezeStallSite::none||__atomic_load_n(&stallSite,__ATOMIC_ACQUIRE)!=unsigned(site))return;
    // loader: a loader thread, never the game thread.
    if(site==FreezeStallSite::loader&&threadGetCurrent()==nullptr)return;
    if(svcGetSystemTick()<stallAt||__atomic_exchange_n(&stallTaken,1u,__ATOMIC_ACQ_REL))return;
    char line[128];
    std::snprintf(line,sizeof(line),"Native stall test: %s planted now on %s%s; this thread stops for good\n",stallMode,
        threadGetCurrent()?"a loader thread":"the game thread",stallHoldsConsole?" holding stdout's lock":"");
    logText(line);
    if(stallHoldsConsole)flockfile(stdout);
    for(;;)svcSleepThread(1000000000LL);
}

void freezeGuardStop(){
    // The last resort is not stopped: it stays armed until the process ends.
    loopStage=unsigned(FreezeLoopStage::outside);
    if(!guard)return;
    // Kernel handles, taken while the threads cannot end (they run until the
    // stop event or helpersStop): libctru's threadJoin returns as soon as its
    // finished flag is set, and the exiting thread still writes its Thread
    // record after that, so threadFree may not follow it (I-THR-19).
    const Handle guardKernel=threadGetHandle(guard);
    Handle helperKernel[2]{};
    {unsigned n=0;for(Helper* helper:{&mallocProbe,&sdWriter})helperKernel[n++]=helper->thread?threadGetHandle(helper->thread):0;}
    LightEvent_Signal(&stopEvent);
    if(svcWaitSynchronization(guardKernel,U64_MAX)==0)threadFree(guard);
    guard=nullptr;
    helpersStop=true;
    {unsigned n=0;for(Helper* helper:{&mallocProbe,&sdWriter}){
        const Handle kernel=helperKernel[n++];
        if(!helper->thread)continue;
        LightEvent_Signal(&helper->go);
        if(svcWaitSynchronization(kernel,U64_MAX)==0)threadFree(helper->thread);
        helper->thread=nullptr;
    }}
    std::free(recordText);recordText=nullptr;
    if(archiveOpen){FSUSER_CloseArchive(guardArchive);archiveOpen=false;}
}
}

// forge.test 1.3.0 heartbeat (the port's device/port.c, linked into forge.test builds only):
// every 5 s the port sends the Mac this progress number (the logic tick count, frozen when the
// frame loop stops), and when the Mac answers "close" (no new tick for 3 minutes, or past the
// run's limit) the port calls ft_close_hook before its normal ft_abort; since 2026-12-05 also its
// time limit. The hook leaves through the lock-free last resort (result, then reboot); ft_abort
// runs only when no last resort is armed or the reboot never came.
extern "C" unsigned ft_game_progress(void){return dusk::native::freezeHeartbeat;}
// Every SD write of the process goes through here (-Wl,--wrap=FSFILE_Write: stdio's archive device
// and the direct FS calls alike). Only the game thread's finished writes beat (libctru's main thread
// has no Thread record).
extern "C" Result __real_FSFILE_Write(Handle handle,u32* bytesWritten,u64 offset,const void* buffer,u32 size,u32 flags);
extern "C" Result __wrap_FSFILE_Write(Handle handle,u32* bytesWritten,u64 offset,const void* buffer,u32 size,u32 flags){
    const Result result=__real_FSFILE_Write(handle,bytesWritten,offset,buffer,size,flags);
    if(R_SUCCEEDED(result)&&threadGetCurrent()==nullptr)__atomic_add_fetch(&dusk::native::workBeat,1u,__ATOMIC_RELAXED);
    return result;
}
extern "C" int ft_close_hook(const char* why){
    dusk::native::freezeGuardCloseOrder(why);
    return 1;
}

