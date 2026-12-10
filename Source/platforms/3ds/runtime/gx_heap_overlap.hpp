#pragma once

#include "gx_worker_sync.hpp"

namespace dusk::native {
enum class HeapMutation : unsigned { attach, detach, destroy, free, freeAll, freeTail, resize };
struct HeapOverlapSite {
    HeapMutation mutation;
    const void* heap;
    const void* block;
    const void* caller;
};
inline void (*gxHeapOverlapHook)(const HeapOverlapSite&)=nullptr;
void traceGxHeapOverlap(bool enabled);

inline void syncGxHeapOverlap(const HeapOverlapSite& site){
    if(const auto hook=gxHeapOverlapHook)hook(site);
    else syncGxOverlap(1);
}
}
