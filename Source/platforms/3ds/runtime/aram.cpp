#include <dolphin/ar.h>
#include <dolphin/os.h>
#include "aram_profile.hpp"
#include "ram_cuts.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
namespace {
constexpr u32 bytes=16*1024*1024,base=0x4000;
constexpr u32 tailBytes=1536*1024;
u8* storage{};
u8* tail{};
u32 residentBytes=bytes;
u32 tailCommitOffset{},tailCommitBytes{};
u32 cursor=base,*lengths{},entries{},used{};
struct Mutex {OSMutex m;Mutex(){OSInitMutex(&m);}};
struct Guard {OSMutex* m;Guard(){static Mutex mutex;m=&mutex.m;OSLockMutex(m);}~Guard(){OSUnlockMutex(m);}};
void require(bool ok,const char* text){if(!ok)OSPanic(__FILE__,__LINE__,"%s",text);}

u32 prefixLength(u32 offset,u32 length){
    return offset<residentBytes?std::min(length,residentBytes-offset):0;
}

bool allZero(const u8* data,u32 length){
    for(;length>=sizeof(u32);length-=sizeof(u32),data+=sizeof(u32)){
        u32 word;
        std::memcpy(&word,data,sizeof(word));
        if(word)return false;
    }
    return std::all_of(data,data+length,[](u8 byte){return byte==0;});
}
}

namespace dusk::native::aram {
PageStats pageStats(u32 offset,u32 length){
    Guard guard;
    if(!storage||offset>bytes||length>bytes-offset)return {};
    PageStats result{0,0,residentBytes+(tail?tailBytes:0),tailCommitOffset,tailCommitBytes};
    constexpr u32 page=4096;
    for(u32 at=offset;at+page<=offset+length;at+=page){
        const u32 prefix=prefixLength(at,page);
        const bool prefixZero=!prefix||allZero(storage+at,prefix);
        const bool tailZero=prefix==page||!tail||allZero(tail+(at+prefix-residentBytes),page-prefix);
        if(prefixZero&&tailZero)result.zeroBytes+=page;
        else result.lastNonzeroPageEnd=at+page;
    }
    return result;
}
}

extern "C" {
u32 ARInit(u32* stack,u32 count){
    Guard guard;
    if(storage)return base;
    require(stack&&count,"Invalid ARAM allocation stack");
    if(dusk::native::ramcuts::on(dusk::native::ramcuts::Cut::aramTail))residentBytes=bytes-tailBytes;
    storage=static_cast<u8*>(std::calloc(1,residentBytes));
    require(storage,"Native ARAM allocation failed");
    OSReport("Native ARAM: %lu KiB committed at startup, %lu KiB lazy tail\n",
             static_cast<unsigned long>(residentBytes/1024),static_cast<unsigned long>((bytes-residentBytes)/1024));
    lengths=stack;
    entries=count;
    return base;
}
BOOL ARCheckInit(){return storage!=nullptr;}
u32 ARGetSize(){return storage?bytes:0;}
// The mixer reads audio in the contiguous prefix. All generic ARAM access
// goes through ARQ so it can also reach the optional tail.
void* ARGetStorageAddress(){return storage;}
u32 ARAlloc(u32 length){Guard guard;require(storage&&length&&!(length&31)&&used<entries&&length<=bytes-cursor,"Native ARAM exhausted or invalid allocation");u32 result=cursor;cursor+=length;lengths[used++]=length;return result;}
u32 ARFree(u32* length){Guard guard;require(storage&&used,"Native ARAM stack underflow");auto size=lengths[--used];cursor-=size;if(length)*length=size;return cursor;}
void ARQInit(){require(storage,"ARAM queue requires storage");}
void ARQPostRequest(ARQRequest* request,u32 owner,u32 type,u32 priority,uintptr_t source,uintptr_t dest,u32 length,ARQCallback callback){
    {
        Guard guard;const auto offset=type==ARAM_DIR_MRAM_TO_ARAM?dest:source;
        const auto host=type==ARAM_DIR_MRAM_TO_ARAM?source:dest;
        require(storage&&request&&type<=1&&priority<=1&&host&&offset<=bytes&&length<=bytes-offset&&length<=UINTPTR_MAX-host,"Invalid native ARAM transfer");
        *request={nullptr,owner,type,priority,static_cast<u32>(source),static_cast<u32>(dest),length,callback};
        const auto prefix=prefixLength(offset,length);
        const auto remainder=length-prefix;
        if(type==ARAM_DIR_MRAM_TO_ARAM){
            const auto* tailSource=reinterpret_cast<const u8*>(host+prefix);
            // A zero write cannot change the implicit contents of a tail
            // that has yet to be committed. Allocating here would keep the
            // entire tail even when the game only clears a graph buffer.
            if(remainder&&!tail&&!allZero(tailSource,remainder)){
                tail=static_cast<u8*>(std::calloc(1,tailBytes));
                require(tail,"Native ARAM tail allocation failed");
                tailCommitOffset=offset+prefix;
                tailCommitBytes=remainder;
            }
            if(prefix)std::memcpy(storage+offset,reinterpret_cast<const void*>(host),prefix);
            if(remainder&&tail)std::memcpy(tail+(offset+prefix-residentBytes),tailSource,remainder);
        }else{
            if(prefix)std::memcpy(reinterpret_cast<void*>(host),storage+offset,prefix);
            if(remainder&&tail)std::memcpy(reinterpret_cast<void*>(host+prefix),tail+(offset+prefix-residentBytes),remainder);
            if(remainder&&!tail)std::memset(reinterpret_cast<void*>(host+prefix),0,remainder);
        }
    }
    // The CPU copy has completed before the original callback sees its request.
    if(callback)callback(reinterpret_cast<uintptr_t>(request));
}
}
