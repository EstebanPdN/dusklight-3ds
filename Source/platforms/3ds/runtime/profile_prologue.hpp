#pragma once
// Function profiler (DUSK_PROFILE builds): where a function compiled with -pg
// keeps its return address when it reaches its `push {lr}; bl __gnu_mcount_nc`.
// Pure and host-testable: Build/alpha33-host/profile_check.cpp runs it over
// every site of an ELF and compares with the DWARF frame rows.
#include <cstdint>
namespace dusk::native::profile {
// 0: not decoded yet. 1: leave this function alone. Otherwise bit 31, the
// words between the site's stack pointer and the function's entry stack
// pointer in bits 12-23, and in bits 0-11 one more than the words between the
// site's stack pointer and the saved return address (0: still in lr only).
constexpr std::uint32_t infoUnknown=0,infoSkip=1,infoKnown=0x80000000u;
constexpr unsigned prologueLimit=6;
__attribute__((no_instrument_function)) inline unsigned bitCount(std::uint32_t value){unsigned n=0;for(;value;value&=value-1)++n;return n;}
// The stack words one prologue instruction takes; -1 when it is not one GCC
// writes before the profiler call. `savesLr`: it stores lr in its top word.
__attribute__((no_instrument_function)) inline int prologueWords(std::uint32_t w,bool& savesLr){
    savesLr=false;
    if((w&0xffff0000u)==0xe92d0000u){             // push {list}
        if(w&0x8000u)return -1;                   // pc in the list: an APCS frame, not ours
        savesLr=(w&0x4000u)!=0;return int(bitCount(w&0xffffu));
    }
    if((w&0xffff0fffu)==0xe52d0004u){savesLr=((w>>12)&15u)==14u;return 1;} // str rX,[sp,#-4]!
    if((w&0xffbf0e00u)==0xed2d0a00u)return int(w&0xffu);                     // vpush {s..}/{d..}: imm8 words
    if((w&0xfffff000u)==0xe24dd000u){             // sub sp,sp,#imm
        const unsigned rotate=((w>>8)&15u)*2u;const std::uint32_t value=w&0xffu;
        const std::uint32_t bytes=rotate?(value>>rotate)|(value<<(32u-rotate)):value;
        return bytes&3u?-1:int(bytes/4u);
    }
    if((w&0xfffff000u)==0xe28db000u)return 0;     // add fp,sp,#imm
    if(w==0xe1a0b00du)return 0;                   // mov fp,sp
    return -1;
}
// `site`: the address of the `push {lr}` before the call; `first`: the lowest
// address that may be read.
__attribute__((no_instrument_function)) inline std::uint32_t decodePrologue(const std::uint32_t* site,const std::uint32_t* first){
    const std::uint32_t* from=site;bool saves{};
    for(unsigned n=0;n<prologueLimit&&from>first&&prologueWords(from[-1],saves)>=0;++n)--from;
    unsigned words=0,lrDepth=0;
    for(const auto* at=from;at<site;++at){
        const int taken=prologueWords(*at,saves);
        if(taken<0)return infoSkip;
        if(saves)lrDepth=words+1;
        words+=unsigned(taken);
    }
    if(words>0xfffu)return infoSkip;
    // A return address saved below the top of the frame (pushed arguments of a
    // variadic function above it) is still at entry minus 4 times lrDepth.
    const unsigned slot=lrDepth?words-lrDepth+1:0;
    return infoKnown|(words<<12)|slot;
}
}
