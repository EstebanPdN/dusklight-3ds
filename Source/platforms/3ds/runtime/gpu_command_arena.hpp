#pragma once
#include <cstdint>
// The frame's command arena (gpu_sync_ctru.cpp platformPrepareGpuDraw and
// platformEnsureGpuWords; P52, I-MEM-4). Citro3D's GPUCMD_Split hands each
// list to the GX queue and moves the open list past it, so within a frame the
// arena fills toward its end, and the PICA reads the lists split off it later,
// in queue order. The arena's start is written again (the restart:
// GPUCMD_SetBuffer at offset 0) only after a completion that reported the
// whole queue done; that completion splits the open list first, so every word
// written so far has then been read. Pure, so that
// tests/gx_cache_rule_property_test.cpp (--late-gpu) runs this rule against
// a GPU that reads the lists late.
namespace dusk::native::command_arena {
// size, offset: as GPUCMD_GetBuffer returns them (words from the open list's
// start to the arena's end; words in the open list). words: the room wanted
// after the open list. complete: the reclaim completion, true only when the
// whole queue is done. restart: back to the arena's start.
template<class Complete,class Restart>
inline bool ensureRoom(std::uint32_t size,std::uint32_t offset,std::uint32_t words,Complete&& complete,Restart&& restart){
    if(offset<=size&&size-offset>=words)return true;
    if(!complete())return false;
    restart();
    return true;
}
}
