#pragma once

#include "gx_worker_sync.hpp"

class JKRHeap;

namespace dusk::native {
enum class HeapMutation : unsigned { attach, detach, destroy, free, freeAll, freeTail, resize };
struct HeapOverlapSite {
    HeapMutation mutation;
    const void* heap;
    const void* block;
    const void* caller;
};
inline void (*gxHeapOverlapHook)(const HeapOverlapSite&)=nullptr;
inline bool (*gxFreshHeapPublicationHook)()=nullptr;
inline bool (*gxArchiveRetirementHook)(JKRHeap*,void*)=nullptr;
void traceGxHeapOverlap(bool enabled);
void setGxArchiveHeaps(JKRHeap* archive,JKRHeap* j2d);
void collectGxArchiveRetirements();
void reportGxHeapLifetimes();

inline bool publishFreshHeapWithoutGxDrain(){
    return gxFreshHeapPublicationHook&&gxFreshHeapPublicationHook();
}

inline bool retireArchiveBlock(JKRHeap* heap,void* block){
    return gxArchiveRetirementHook&&gxArchiveRetirementHook(heap,block);
}

inline void syncGxHeapOverlap(const HeapOverlapSite& site){
    if(const auto hook=gxHeapOverlapHook)hook(site);
    else syncGxOverlap(1);
}
}
