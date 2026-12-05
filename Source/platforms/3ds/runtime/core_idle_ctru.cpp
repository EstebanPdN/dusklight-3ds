#include "core_idle.hpp"
#include <3ds.h>
#include <atomic>

extern "C" void OSReport(const char*,...);

namespace dusk::native::coreidle {
namespace {
// One counting thread per core (see core_idle.hpp). Written by that thread,
// read by the game thread between pictures; relaxed: the readers take
// differences of a monotonic count.
struct Slot {
    std::atomic<std::uint32_t> units{};
    std::atomic<bool> stopping{};
    Thread thread{};
    // A thread that did not end when asked: never freed, never replaced.
    bool left{};
};
Slot slots[maxCores];
void count(void* argument){
    auto& slot=*static_cast<Slot*>(argument);
    Clock clock;
    for(unsigned n=0;!slot.stopping.load(std::memory_order_relaxed);++n){
        slot.units.store(clock.step(svcGetSystemTick()),std::memory_order_relaxed);
        // A thread of the same priority on this core gets its turn.
        if((n&15u)==15u)svcSleepThread(0);
    }
}
}
unsigned start(unsigned mask){
    for(unsigned core=0;core<maxCores;++core){
        auto& slot=slots[core];
        if(slot.thread||slot.left||!(mask>>core&1u))continue;
        if(core==1){OSReport("Native idle counters: core 1 refused (its application share is a time budget)\n");continue;}
        slot.stopping.store(false,std::memory_order_relaxed);slot.units.store(0,std::memory_order_relaxed);
        // 4 KiB of stack: the loop keeps two words and calls two SVCs.
        slot.thread=threadCreate(count,&slot,4096,0x3f,int(core),false);
        OSReport("Native idle counters: core %u %s\n",core,slot.thread?"counting":"refused (no thread)");
    }
    return running();
}
unsigned running(){
    unsigned on=0;
    for(unsigned core=0;core<maxCores;++core)if(slots[core].thread)on|=1u<<core;
    return on;
}
void read(std::uint32_t units[maxCores]){
    for(unsigned core=0;core<maxCores;++core)units[core]=slots[core].units.load(std::memory_order_relaxed);
}
// The kernel handle is taken before the flag that lets the thread end, and
// only a wait that returned 0 frees it (I-THR-14, I-THR-19). A thread that did
// not end within 2 s (its core never idle) is left behind, not freed.
void stop(){
    for(unsigned core=0;core<maxCores;++core){
        auto& slot=slots[core];
        if(!slot.thread)continue;
        const Handle kernel=threadGetHandle(slot.thread);
        slot.stopping.store(true,std::memory_order_relaxed);
        if(svcWaitSynchronization(kernel,2000000000ll)==0)threadFree(slot.thread);
        else{slot.left=true;OSReport("Native idle counters: the thread on core %u did not end within 2 s\n",core);}
        slot.thread=nullptr;
    }
}
}
