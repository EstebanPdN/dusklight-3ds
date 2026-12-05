#pragma once
// Host model of the SDK under gx_geometry_pica.cpp (the GX draw adapter's
// list builder, used by the game thread and by the second-core worker alike),
// for the property tests of P14 (vertex layouts) and P16 (cache rule).
//
// - Linear memory: every linearMemAlign block has a fake physical address and
//   a second copy of its bytes, `ram`: what the GPU reads. The CPU writes the
//   host bytes; only a successful GSPGPU_FlushDataCache copies a range into
//   `ram`. That is the write-back cache with no eviction: the strictest case,
//   where a byte the CPU wrote is in RAM only after a flush of it.
// - Citro3D 1.7.1's attribute/buffer encoders (verbatim logic), its context
//   copies and dirty flags, and a PICA register file fed by GPUCMD_Add. Each
//   draw is decoded from the REGISTERS (attribute formats, permutation, buffer
//   offset, stride), as the PICA would read it.
// - A draw records the bytes it will read (vertices up to the largest index,
//   and the indices) as the CPU holds them when the draw is issued. When the
//   simulated GPU runs the queue, every recorded draw compares those bytes
//   with `ram`: a difference is a byte the GPU reads stale (never flushed) or
//   overwritten before the GPU ran.
// Only one translation unit per test program may include this header.
#include "../gx_geometry_pica.hpp"
#include "../runtime/gpu_sync.hpp"
#include "../runtime/gx_compact_cache.hpp"
#include <3ds/types.h>
#include <3ds/gpu/enums.h>
extern "C" {
#include <3ds/gpu/gpu.h>
#include <3ds/gpu/registers.h>
}
#include <3ds/gpu/shaderProgram.h>
extern "C" {
#include <3ds/allocator/linear.h>
#include <3ds/services/gspgpu.h>
#include <c3d/attribs.h>
#include <c3d/buffers.h>
#include <c3d/base.h>
}
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace model {
struct Allocation {std::size_t size;std::vector<unsigned char> ram;u32 physical;};
inline std::map<void*,Allocation> allocations;
inline u32 nextPhysical=0x18100000;
inline std::size_t allocationLimit=SIZE_MAX;
inline bool refuseFlush{};          // the next GSPGPU_FlushDataCache calls fail
inline bool (*shouldRefuse)(){};    // optional: decides per call whether GSP refuses a flush
inline unsigned flushCalls{},refusedFlushes{};
// One attribute loader as the registers describe it.
struct Loader {unsigned format,count,reg;};
struct Draw {
    const unsigned char* vertices{};unsigned stride{};std::size_t vertexBytes{};
    const unsigned char* indices{};std::size_t indexBytes{};
    std::vector<unsigned char> expectVertices,expectIndices; // CPU bytes when the draw was issued
    std::vector<Loader> loaders;   // from GPUREG_ATTRIBBUFFERS_FORMAT_* and the permutation
    unsigned bufferAttributes{};   // GPUREG_ATTRIBBUFFER0_CONFIG2 bits 28-31
    u64 bufferOrder{};             // GPUREG_ATTRIBBUFFER0_CONFIG1/2: loader of each buffer component
    bool linearIndices{},linearVertices{};
    std::string label;
};
inline std::vector<Draw> queued;   // issued, not yet run by the simulated GPU
inline std::vector<Draw> issued;   // every draw issued, when keepIssued (P14 reads the layouts)
inline bool keepIssued{};
inline std::vector<Draw>* recording{}; // optional: also append every issued draw here
// Optional hooks (P52, the late-GPU lifetime run): a linear block about to be
// freed, and a draw just queued.
inline void (*beforeFree)(void* block,std::size_t size){};
inline void (*issuedHook)(const Draw&){};
inline std::string drawLabel;      // what the test is doing (counterexample text)
inline C3D_AttrInfo contextAttributes;
inline C3D_BufInfo contextBuffers;
inline bool attributesDirty,buffersDirty;
inline std::array<u32,0x300> registers{};

inline Allocation* find(const void* p,std::size_t* offset=nullptr){
    const auto at=reinterpret_cast<std::uintptr_t>(p);
    for(auto& [base,a]:allocations){
        const auto start=reinterpret_cast<std::uintptr_t>(base);
        if(at>=start&&at-start<a.size){if(offset)*offset=at-start;return &a;}
    }
    return nullptr;
}
inline const unsigned char* virtualAt(u32 physical){
    for(auto& [base,a]:allocations)if(physical>=a.physical&&physical-a.physical<a.size)
        return static_cast<const unsigned char*>(base)+(physical-a.physical);
    return nullptr;
}
inline void writeRegisters(u32 header,const u32* param,u32 count){
    const unsigned reg=header&0x3ff,mask=(header>>16)&0xf;const bool incremental=header>>31;
    u32 bits=0;for(unsigned b=0;b<4;++b)if(mask>>b&1)bits|=0xffu<<(8*b);
    for(u32 i=0;i<count;++i){auto& r=registers.at(incremental?reg+i:reg);r=(r&~bits)|(param[i]&bits);}
}
// The bytes the GPU would read: true when every byte of [p, p+bytes) is in one linear block.
inline bool snapshot(const void* p,std::size_t bytes,std::vector<unsigned char>& out){
    std::size_t offset{};auto* a=find(p,&offset);
    if(!a||bytes>a->size-offset){out.clear();return false;}
    out.assign(static_cast<const unsigned char*>(p),static_cast<const unsigned char*>(p)+bytes);return true;
}
// Result of running one queued draw on the simulated GPU.
struct Stale {std::string what;std::size_t firstByte{};bool unflushed{};};
inline bool compareRam(const void* p,const std::vector<unsigned char>& expect,const char* part,std::vector<Stale>& out){
    std::size_t offset{};auto* a=find(p,&offset);
    if(!a){out.push_back({std::string(part)+" outside linear memory",0,false});return false;}
    for(std::size_t i=0;i<expect.size();++i)if(a->ram[offset+i]!=expect[i]){
        // Unflushed: the CPU still holds the bytes the draw meant; otherwise
        // they were overwritten after the draw was issued.
        const bool unflushed=!std::memcmp(static_cast<const unsigned char*>(p),expect.data(),expect.size());
        out.push_back({std::string(part)+(unflushed?" not flushed":" overwritten before the GPU ran"),i,unflushed});
        return false;
    }
    return true;
}
// The simulated GPU runs every queued draw in order.
inline std::vector<Stale> runQueue(){
    std::vector<Stale> stale;
    for(auto& d:queued){
        std::vector<Stale> one;
        if(!d.linearVertices)one.push_back({"vertices outside linear memory",0,false});
        else compareRam(d.vertices,d.expectVertices,"vertices",one);
        if(!d.linearIndices)one.push_back({"indices outside linear memory",0,false});
        else compareRam(d.indices,d.expectIndices,"indices",one);
        for(auto& s:one){s.what=d.label+": "+s.what;stale.push_back(s);}
    }
    queued.clear();
    return stale;
}
inline void reset(){
    queued.clear();issued.clear();refuseFlush=false;allocationLimit=SIZE_MAX;
}
}

extern "C" {
void* linearMemAlign(size_t n,size_t alignment){
    if(n>model::allocationLimit)return nullptr;
    void* p=nullptr;if(posix_memalign(&p,alignment<16?16:alignment,n))return nullptr;
    std::memset(p,0xa5,n);
    model::allocations.emplace(p,model::Allocation{n,std::vector<unsigned char>(n,0x5a),model::nextPhysical});
    model::nextPhysical+=u32((n+0xfff)&~std::size_t(0xfff))+0x1000;return p;
}
void linearFree(void* p){
    if(model::beforeFree)if(const auto it=model::allocations.find(p);it!=model::allocations.end())model::beforeFree(p,it->second.size);
    model::allocations.erase(p);std::free(p);
}
u32 osConvertVirtToPhys(const void* p){
    std::size_t offset{};auto* a=model::find(p,&offset);
    return a?a->physical+u32(offset):0;
}
Result GSPGPU_FlushDataCache(const void* p,u32 bytes){
    ++model::flushCalls;
    if(model::refuseFlush||(model::shouldRefuse&&model::shouldRefuse())){++model::refusedFlushes;return -1;}
    std::size_t offset{};auto* a=model::find(p,&offset);
    if(!a||bytes>a->size-offset){std::fprintf(stderr,"model: flush of %u bytes outside one linear block\n",unsigned(bytes));std::abort();}
    std::memcpy(a->ram.data()+offset,p,bytes);return 0;
}
// Verbatim Citro3D 1.7.1 logic (attribs.c, buffers.c).
void AttrInfo_Init(C3D_AttrInfo* info){std::memset(info,0,sizeof(*info));info->flags[1]=0xFFF<<16;}
int AttrInfo_AddLoader(C3D_AttrInfo* info,int regId,GPU_FORMATS format,int count){
    if(info->attrCount==12)return -1;
    int id=info->attrCount++;
    if(regId<0)regId=id;
    if(id<8)info->flags[0]|=GPU_ATTRIBFMT(id,count,format);
    else info->flags[1]|=GPU_ATTRIBFMT(id-8,count,format);
    info->flags[1]=(info->flags[1]&~(0xF0000000|BIT(id+16)))|(id<<28);
    info->permutation|=u64(regId)<<(id*4);
    return id;
}
void BufInfo_Init(C3D_BufInfo* info){std::memset(info,0,sizeof(*info));info->base_paddr=0x18000000;}
int BufInfo_Add(C3D_BufInfo* info,const void* data,ptrdiff_t bytes,int attribCount,u64 permutation){
    if(info->bufCount==12)return -1;
    int id=info->bufCount++;
    u32 pa=osConvertVirtToPhys(data);
    if(pa<info->base_paddr)return -2;
    C3D_BufCfg* buf=&info->buffers[id];
    buf->offset=pa-info->base_paddr;
    buf->flags[0]=permutation&0xFFFFFFFF;
    buf->flags[1]=(permutation>>32)|(bytes<<16)|(attribCount<<28);
    return id;
}
C3D_AttrInfo* C3D_GetAttrInfo(){model::attributesDirty=true;return &model::contextAttributes;}
C3D_BufInfo* C3D_GetBufInfo(){model::buffersDirty=true;return &model::contextBuffers;}
void GPUCMD_Add(u32 header,const u32* param,u32 count){model::writeRegisters(header,param,count);}
void C3D_DrawElements(GPU_Primitive_t mode,int count,int type,const void* data){
    using namespace model;
    if(mode!=GPU_TRIANGLES||type!=C3D_UNSIGNED_SHORT){std::fprintf(stderr,"model: unexpected draw mode\n");std::abort();}
    // C3Di_UpdateContext: C3Di_AttrInfoBind, then C3Di_BufInfoBind.
    if(attributesDirty){
        attributesDirty=false;const auto& a=contextAttributes;
        GPUCMD_AddIncrementalWrites(GPUREG_ATTRIBBUFFERS_FORMAT_LOW,a.flags,2);
        GPUCMD_AddMaskedWrite(GPUREG_VSH_INPUTBUFFER_CONFIG,0xB,0xA0000000|(a.attrCount-1));
        GPUCMD_AddWrite(GPUREG_VSH_NUM_ATTR,a.attrCount-1);
        GPUCMD_AddIncrementalWrites(GPUREG_VSH_ATTRIBUTES_PERMUTATION_LOW,reinterpret_cast<const u32*>(&a.permutation),2);
    }
    if(buffersDirty){
        buffersDirty=false;
        GPUCMD_AddWrite(GPUREG_ATTRIBBUFFERS_LOC,contextBuffers.base_paddr>>3);
        GPUCMD_AddIncrementalWrites(GPUREG_ATTRIBBUFFER0_OFFSET,reinterpret_cast<const u32*>(contextBuffers.buffers),36);
    }
    Draw d;d.label=drawLabel;
    const u32 base=registers[GPUREG_ATTRIBBUFFERS_LOC]<<3,config1=registers[GPUREG_ATTRIBBUFFER0_CONFIG1],config2=registers[GPUREG_ATTRIBBUFFER0_CONFIG2];
    d.vertices=virtualAt(base+registers[GPUREG_ATTRIBBUFFER0_OFFSET]);
    d.stride=(config2>>16)&0xff;d.bufferAttributes=config2>>28;d.bufferOrder=config1|u64(config2&0xffff)<<32;
    const u32 formats=registers[GPUREG_ATTRIBBUFFERS_FORMAT_LOW],high=registers[GPUREG_ATTRIBBUFFERS_FORMAT_HIGH];
    const u64 permutation=registers[GPUREG_VSH_ATTRIBUTES_PERMUTATION_LOW]|u64(registers[GPUREG_VSH_ATTRIBUTES_PERMUTATION_LOW+1])<<32;
    const unsigned attributes=(high>>28)+1;
    for(unsigned i=0;i<attributes&&i<8;++i)d.loaders.push_back({(formats>>(4*i))&3,((formats>>(4*i+2))&3)+1,unsigned((permutation>>(4*i))&15)});
    const auto* indices=static_cast<const u16*>(data);unsigned maximum=0;
    for(int i=0;i<count;++i)if(indices[i]>maximum)maximum=indices[i];
    d.vertexBytes=std::size_t(maximum+1)*d.stride;
    d.indices=static_cast<const unsigned char*>(data);d.indexBytes=std::size_t(count)*2;
    d.linearVertices=d.vertices&&snapshot(d.vertices,d.vertexBytes,d.expectVertices);
    d.linearIndices=snapshot(data,d.indexBytes,d.expectIndices);
    if(recording)recording->push_back(d);
    queued.push_back(d);if(issuedHook)issuedHook(queued.back());
    if(keepIssued)issued.push_back(std::move(d));
}
void OSReport(const char*,...){}
}
