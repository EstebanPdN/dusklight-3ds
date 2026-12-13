// Function profiler for the console: see profile.hpp. No function of this
// file is profiled itself (DUSK_UNPROFILED): dusk_profile_decode runs inside
// the entry hook of a profiled thread.
#include "profile.hpp"
#define DUSK_UNPROFILED __attribute__((no_instrument_function))
#include "profile_prologue.hpp"
#include <3ds.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

extern "C" {
struct DuskProfileThread {
    std::uint32_t* top;     // +0  next free entry
    std::uint32_t* limit;   // +4
    std::uint32_t* table;   // +8  biased call table
    std::uint32_t* base;    // +12 first entry
};
__thread DuskProfileThread* dusk_profile_state=nullptr;
void dusk_profile_exit();
std::uint32_t dusk_profile_decode(std::uint32_t pc);
extern const std::uint32_t __start__[];
extern const char __exidx_start[];
void OSReport(const char*,...);
}
namespace dusk::native {
// dev_console.cpp: the test case being measured (1-based), 0 outside the
// measured phases.
unsigned devConsoleProfileCase();
}

namespace dusk::native::profile {
namespace {
constexpr unsigned entryWords=4,maxDepth=512,maxThreads=2;
constexpr unsigned edgeSlots=32768;                 // per thread, a power of two
constexpr std::uint32_t exclusiveParent=0xffffffffu;
constexpr std::uint64_t periodNs=200000;            // 5 kHz
constexpr std::size_t dumpBytes=1536*1024;
struct Edge {std::uint32_t parent,function,count;};
struct Slot {
    DuskProfileThread state{};
    std::uint32_t* stack{};
    Edge* edges{};
    char name[12]{};
    std::uint32_t samples{},empty{},dropped{},used{};
};
Slot slots[maxThreads];
std::atomic<unsigned> slotCount{0};
std::uint32_t* callTable{};
std::uint32_t textFirst{},textWords{};
std::atomic<bool> samplerStarted{false};
char* dumpText{};

[[noreturn]] DUSK_UNPROFILED void underflow(){
    OSReport("Native profile: shadow stack underflow\n");
    std::abort();
}
DUSK_UNPROFILED void bump(Slot& s,std::uint32_t parent,std::uint32_t function){
    std::uint32_t at=(parent*0x9E3779B1u^function*0x85EBCA6Bu)>>17;
    for(unsigned probe=0;probe<64;++probe,at=(at+1)&(edgeSlots-1)){
        auto& e=s.edges[at];
        if(e.count&&e.parent==parent&&e.function==function){++e.count;return;}
        if(!e.count){e={parent,function,1};++s.used;return;}
    }
    ++s.dropped;
}
DUSK_UNPROFILED void sample(Slot& s){
    const std::uint32_t* const base=s.state.base;
    const std::uint32_t* const top=*static_cast<std::uint32_t* const volatile*>(&s.state.top);
    ++s.samples;
    if(top<=base){++s.empty;return;}
    unsigned depth=unsigned(top-base)/entryWords;
    if(depth>maxDepth)depth=maxDepth;
    std::uint32_t parent=0;
    for(unsigned i=0;i<depth;++i){
        const std::uint32_t function=base[i*entryWords+1];
        bump(s,parent,function);parent=function;
    }
    bump(s,exclusiveParent,parent);
}
DUSK_UNPROFILED void reset(){
    for(unsigned i=0;i<slotCount.load(std::memory_order_acquire);++i){
        auto& s=slots[i];
        std::memset(s.edges,0,sizeof(Edge)*edgeSlots);s.samples=s.empty=s.dropped=s.used=0;
    }
    // Counts only: the decoded prologue of each function stays.
    for(std::uint32_t i=0;i<textWords;++i)callTable[i*2]=0;
}
DUSK_UNPROFILED void dump(unsigned label,std::uint64_t ticks){
    std::size_t length=0;
    const auto add=[&](const char* format,auto... values) DUSK_UNPROFILED {
        if(length+96<dumpBytes)length+=std::size_t(std::snprintf(dumpText+length,dumpBytes-length,format,values...));
    };
    // Functions met so far: prologue decoded, or left alone.
    std::uint32_t decoded=0,skipped=0;
    for(std::uint32_t i=0;i<textWords;++i){const auto info=callTable[i*2+1];if(info==infoSkip)++skipped;else if(info)++decoded;}
    add("profile 1 case=%u period_ns=%lu seconds=%.3f text=%lx words=%lu decoded=%lu skipped=%lu\n",label,
        static_cast<unsigned long>(periodNs),double(ticks)/double(SYSCLOCK_ARM11),static_cast<unsigned long>(textFirst),
        static_cast<unsigned long>(textWords),static_cast<unsigned long>(decoded),static_cast<unsigned long>(skipped));
    for(unsigned i=0;i<slotCount.load(std::memory_order_acquire);++i){
        const auto& s=slots[i];
        add("thread %s samples=%lu empty=%lu dropped=%lu edges=%lu\n",s.name,static_cast<unsigned long>(s.samples),
            static_cast<unsigned long>(s.empty),static_cast<unsigned long>(s.dropped),static_cast<unsigned long>(s.used));
        for(unsigned at=0;at<edgeSlots;++at){
            const auto& e=s.edges[at];
            if(!e.count)continue;
            if(e.parent==exclusiveParent)add("x %lx %lu\n",static_cast<unsigned long>(e.function),static_cast<unsigned long>(e.count));
            else add("e %lx %lx %lu\n",static_cast<unsigned long>(e.parent),static_cast<unsigned long>(e.function),static_cast<unsigned long>(e.count));
        }
    }
    add("calls\n");
    for(std::uint32_t i=0;i<textWords;++i)
        if(const auto calls=callTable[i*2])add("c %lx %lu\n",static_cast<unsigned long>(textFirst+i*16u),static_cast<unsigned long>(calls));
    add("end\n");
    char path[80];
    std::snprintf(path,sizeof(path),"sdmc:/3ds/forge.test/out/profile-%03u.txt",label);
    auto* file=std::fopen(path,"wb");
    if(!file){std::snprintf(path,sizeof(path),"sdmc:/3ds/DuskLight/profile-%03u.txt",label);file=std::fopen(path,"wb");}
    if(file){std::fwrite(dumpText,1,length,file);std::fclose(file);}
    OSReport("Native profile: case %u, %lu bytes to %s%s\n",label,static_cast<unsigned long>(length),path,file?"":" (not written)");
}
DUSK_UNPROFILED void samplerMain(void*){
    unsigned active=0;std::uint64_t began=0,measured=0,quietSince=0;
    for(;;){
        svcSleepThread(periodNs);
        const unsigned label=devConsoleProfileCase();
        const std::uint64_t now=svcGetSystemTick();
        if(label!=active&&label){
            if(active&&measured)dump(active,measured);
            reset();active=label;measured=0;began=now;quietSince=0;
        }
        if(!label){
            if(active&&began){measured+=now-began;began=0;quietSince=now;}
            // One second after the measured phases: this case is complete.
            if(active&&quietSince&&now-quietSince>SYSCLOCK_ARM11){dump(active,measured);reset();active=0;measured=0;quietSince=0;}
            continue;
        }
        if(!began)began=now;
        for(unsigned i=0;i<slotCount.load(std::memory_order_acquire);++i)sample(slots[i]);
    }
}
}
DUSK_UNPROFILED void startThread(const char* name){
    if(dusk_profile_state)return;
    if(!callTable){
        textFirst=reinterpret_cast<std::uint32_t>(__start__);
        // Every profiled function lies between the image start and the
        // exception index that follows the code and its constants.
        textWords=(reinterpret_cast<std::uint32_t>(__exidx_start)-textFirst+15u)/16u;
        callTable=static_cast<std::uint32_t*>(linearAlloc(std::size_t(textWords)*8u));
        dumpText=static_cast<char*>(std::malloc(dumpBytes));
        if(!callTable||!dumpText){OSReport("Native profile: no memory for the call table (%lu words)\n",static_cast<unsigned long>(textWords));callTable=nullptr;return;}
        std::memset(callTable,0,std::size_t(textWords)*8u);
        OSReport("Native profile: on, text 0x%lx + %lu KiB, call table %lu KiB (linear)\n",static_cast<unsigned long>(textFirst),
            static_cast<unsigned long>(textWords/64u),static_cast<unsigned long>(textWords/128u));
    }
    const unsigned index=slotCount.load(std::memory_order_acquire);
    if(index>=maxThreads)return;
    auto& s=slots[index];
    s.stack=static_cast<std::uint32_t*>(std::malloc(sizeof(std::uint32_t)*entryWords*(maxDepth+1)));
    s.edges=static_cast<Edge*>(std::calloc(edgeSlots,sizeof(Edge)));
    if(!s.stack||!s.edges){OSReport("Native profile: no memory for thread %s\n",name);return;}
    // Below the first entry: one that no return can pass.
    s.stack[0]=reinterpret_cast<std::uint32_t>(&underflow);s.stack[1]=0;s.stack[2]=0;s.stack[3]=0xffffffffu;
    s.state.base=s.state.top=s.stack+entryWords;
    s.state.limit=s.stack+entryWords*(maxDepth+1);
    s.state.table=callTable-std::size_t(textFirst>>4)*2u;
    std::snprintf(s.name,sizeof(s.name),"%s",name);
    slotCount.store(index+1,std::memory_order_release);
    OSReport("Native profile: thread %s on core %ld\n",s.name,static_cast<long>(svcGetProcessorID()));
    if(!samplerStarted.exchange(true)){
        // 0x18: the highest priority the title may give a thread. Core 3, else
        // the worker's core, else the title's own.
        Thread sampler{};int core=-3;
        for(const int wanted:{3,2,-2})if((sampler=threadCreate(samplerMain,nullptr,16*1024,0x18,wanted,true))){core=wanted;break;}
        OSReport(sampler?"Native profile: sampler on core %d\n":"Native profile: the sampler thread did not start (%d)\n",core);
    }
    dusk_profile_state=&s.state;
}
DUSK_UNPROFILED void beforeUnwind() noexcept{
    auto* const state=dusk_profile_state;
    if(!state)return;
    dusk_profile_state=nullptr;
    const auto exitAddress=reinterpret_cast<std::uint32_t>(&dusk_profile_exit);
    std::uint32_t real=0;
    for(std::uint32_t* e=state->base;e<state->top;e+=entryWords){
        if(e[0]!=exitAddress)real=e[0];
        // A frame that jumped into the next function is gone (same entry stack pointer).
        const bool live=e+entryWords>=state->top||e[entryWords+3]<e[3];
        if(live&&e[2]&&real)*reinterpret_cast<std::uint32_t*>(e[2])=real;
    }
    state->top=state->base;
}
}
extern "C" DUSK_UNPROFILED std::uint32_t dusk_profile_decode(std::uint32_t pc){
    using namespace dusk::native::profile;
    // pc: after the call; the `push {lr}` is two instructions back.
    const auto* site=reinterpret_cast<const std::uint32_t*>(pc-8u);
    return site[0]==0xe52de004u?decodePrologue(site,__start__):infoSkip;
}

// The entry and exit hooks.
__asm__(R"hooks(
@ Function profiler (DUSK_PROFILE builds, runtime/profile_sampler.cpp).
@ Every function compiled with -pg runs `push {lr}; bl __gnu_mcount_nc` after
@ its prologue. A thread with a profile state gets an entry on its shadow
@ stack (return address, function, slot of the
@ saved return address, stack pointer at entry) and returns into
@ dusk_profile_exit, which takes the entry off again. Other threads pass
@ through. A sampler on another core reads the shadow stacks.
@ State (profile_sampler.cpp, ProfileThread): +0 top, +4 limit, +8 call table
@ (biased: entry of pc at table+(pc>>4)*8, {calls, info}), +12 base.
@ Info words: runtime/profile_prologue.hpp.
    .arch armv6k
    .fpu vfpv2
    .arm
    .text
    .align 4
    .global __gnu_mcount_nc
    .type __gnu_mcount_nc,%function
__gnu_mcount_nc:
    @ [sp] = the function's own return address, lr = inside the function
    push  {r0-r3}
    mrc   p15, 0, r0, c13, c0, 3
    ldr   r0, [r0, #12]             @ thread pointer (as __aeabi_read_tp)
    ldr   r1, .Lstate
    ldr   r1, [r0, r1]
    cmp   r1, #0
    beq   .Lplain
    ldmia r1, {r2, r3}              @ top, limit
    cmp   r2, r3
    bhs   .Lplain
    ldr   r0, [r1, #8]
    mov   r3, lr, lsr #4
    add   r0, r0, r3, lsl #3
    ldmia r0, {r3, ip}              @ calls, info
    add   r3, r3, #1
    str   r3, [r0]
    cmp   ip, #1
    beq   .Lplain
    blo   .Lslow
.Lknown:
    ldr   r3, [sp, #16]             @ return address
    stmia r2, {r3, lr}              @ entry: return, function
    mov   r0, ip, lsl #20
    movs  r0, r0, lsr #20           @ words to the saved lr plus one; 0: lr only
    add   lr, sp, #16
    streq r0, [r2, #8]              @ entry: no slot
    beq   1f
    add   r0, lr, r0, lsl #2
    ldr   lr, [r0]
    cmp   lr, r3                    @ the slot must hold the return address
    bne   .Lrestore
    ldr   lr, .Lexit
    str   lr, [r0]
    str   r0, [r2, #8]              @ entry: slot
1:  ldr   lr, .Lexit
    str   lr, [sp, #16]
    mov   r0, ip, lsl #8
    mov   r0, r0, lsr #20           @ words to the entry stack pointer
    add   r3, sp, #20
    add   r0, r3, r0, lsl #2
    str   r0, [r2, #12]             @ entry: stack pointer at entry
    add   r0, r2, #16
    str   r0, [r1]
    ldr   ip, [r2, #4]
    pop   {r0-r3}
    pop   {lr}
    bx    ip
.Lrestore:
    ldr   lr, [r2, #4]
.Lplain:
    mov   ip, lr
    pop   {r0-r3}
    pop   {lr}
    bx    ip
.Lslow:
    push  {r0, r1, r2, lr}
    vpush {d0-d7}
    mov   r0, lr
    bl    dusk_profile_decode
    vpop  {d0-d7}
    mov   ip, r0
    pop   {r0, r1, r2, lr}
    str   ip, [r0, #4]
    cmp   ip, #1
    beq   .Lplain
    b     .Lknown
    .size __gnu_mcount_nc,.-__gnu_mcount_nc

    .global dusk_profile_exit
    .type dusk_profile_exit,%function
dusk_profile_exit:
    @ a profiled function returned here; r0, r1 and the VFP registers hold its result
    mrc   p15, 0, r2, c13, c0, 3
    ldr   r2, [r2, #12]
    ldr   r3, .Lstate
    ldr   r2, [r2, r3]
    ldr   r3, [r2]
1:  ldr   ip, [r3, #-4]
    cmp   ip, sp                    @ entries of frames left without returning are below
    sublo r3, r3, #16
    blo   1b
    ldr   lr, [r3, #-16]!
    str   r3, [r2]
    bx    lr
    .size dusk_profile_exit,.-dusk_profile_exit
    .align 2
.Lstate:
    .word dusk_profile_state(tpoff)
.Lexit:
    .word dusk_profile_exit
)hooks");
