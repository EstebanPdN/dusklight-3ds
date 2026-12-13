#pragma once
// Page probe (Alpha 33): how the system maps the memory the game lives in.
//
// The ARM11 MPCore's main TLB holds 64 translations. With 4 KiB pages that is
// 256 KiB of reach, and a walk on every miss; with 1 MiB sections it is 64 MiB.
// The emulator has no TLB, so only the console can say what the kernel gives
// the libc heap, the linear heap and the executable. The probe reads one byte
// from each of N pages in turn (stride 4 KiB + 32 B: every read lands in its
// own page and in its own cache set, so up to 512 pages stay in the 32 KiB
// data cache and the time per read is the translation alone). A region mapped
// with small pages gets slower once N passes the TLB's size; a region mapped
// with sections does not. One boot log line, a few milliseconds, no state.
#include <3ds.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace dusk::native::page_probe {
inline constexpr unsigned stride=4096+32;
inline constexpr unsigned counts[]{16,48,128,256,512,2048};
inline constexpr std::size_t span=std::size_t(counts[5])*stride+4096;
// Picoseconds per read of one byte from each of `pages` pages, round robin.
inline unsigned perRead(const volatile std::uint8_t* base,unsigned pages){
    unsigned sum=0;
    for(unsigned p=0;p<pages;++p)sum+=base[std::size_t(p)*stride];
    const unsigned rounds=40000/pages+1;
    const u64 begin=svcGetSystemTick();
    for(unsigned r=0;r<rounds;++r)
        for(unsigned p=0;p<pages;++p)sum+=base[std::size_t(p)*stride];
    const u64 ticks=svcGetSystemTick()-begin;
    static volatile unsigned sink;sink=sum;
    return unsigned(ticks*1000000000000ull/SYSCLOCK_ARM11/(u64(rounds)*pages));
}
inline int row(char* out,std::size_t size,const char* name,const volatile std::uint8_t* base){
    int used=std::snprintf(out,size," %s %p:",name,static_cast<const void*>(const_cast<const std::uint8_t*>(base)));
    for(const unsigned pages:counts)used+=std::snprintf(out+used,size-std::size_t(used)," %u",perRead(base,pages));
    return used;
}
// Text of the probe's log line (after "Native page probe:").
inline void run(char* out,std::size_t size){
    int used=std::snprintf(out,size,"ps per read over 16/48/128/256/512/2048 pages;");
    if(void* heap=std::malloc(span+0x100000)){
        // Written first: untouched heap pages may share one zero page.
        auto* aligned=reinterpret_cast<std::uint8_t*>((reinterpret_cast<std::uintptr_t>(heap)+0xfffff)&~std::uintptr_t(0xfffff));
        for(std::size_t at=0;at<span;at+=4096)aligned[at]=std::uint8_t(at>>12);
        used+=row(out+used,size-std::size_t(used),"heap",aligned);
        std::free(heap);
    }
    if(void* linear=linearMemAlign(span,0x100000)){
        auto* bytes=static_cast<std::uint8_t*>(linear);
        for(std::size_t at=0;at<span;at+=4096)bytes[at]=std::uint8_t(at>>12);
        used+=row(out+used,size-std::size_t(used),"linear",bytes);
        linearFree(linear);
    }
    used+=row(out+used,size-std::size_t(used),"code",reinterpret_cast<const std::uint8_t*>(0x00100000));
    int stackMark=0;
    used+=std::snprintf(out+used,size-std::size_t(used),"; stack near %p",static_cast<void*>(&stackMark));
}
}
