// P14: vertex layouts. For every attribute layout the renderer can build,
// the buffer stride equals the sum of the attribute sizes (3dbrew GPU
// pitfalls: the console PICA needs it; Azahar does not care), the buffer
// lists every loader once, each loader lands on the record field the decoder
// wrote it from, and no two loaders feed one shader input.
//
// Exhaustive over the layout space of gx_geometry_pica.cpp (the GX draw
// adapter): every public draw path and every combination of its layout flags
// (clip space, triangle passes, static meshes; compact records single or
// multi-texture, wide or not, arena or resident; resident draws single or
// multi-texture). Each draw runs through the real adapter and is decoded from
// the PICA registers it sent (tests/gx_geometry_sdk_model.hpp), not from the
// adapter's own tables. The native renderer's layout (native/contracts.hpp
// vertexLoaders) is checked against its record the same way.
// Prints one COUNTEREXAMPLE line per broken layout; exit 1 if any.
#include "gx_geometry_sdk_model.hpp"
#include "../native/contracts.hpp"
#include <cstddef>
#include <cstdio>
#include <vector>

using namespace dusk::native;
namespace dusk::native {
void dropPendingCapture(){}
void invalidatePicaCommandState(){invalidateGxGeometryBindings();}
namespace gx {
StaticCompactCache* staticCompactCache(){return nullptr;}
void setStaticCompactCache(StaticCompactCache*){}
}
bool platformBeginGpuCommands(){return true;}
GpuCompletion platformReserveGpuEntries(unsigned,std::uint64_t){return GpuCompletion::complete;}
GpuCompletion platformCompleteGpu(std::uint64_t){if(!flushGxGeometry())return GpuCompletion::exhausted;model::runQueue();return GpuCompletion::complete;}
}

namespace {
unsigned failures{},checked{};
bool quiet{}; // negative control: count, do not print
constexpr unsigned formatBytes(unsigned format){return format==3?4:format==2?2:1;}
struct Field {std::size_t offset,bytes;};
// One layout as drawn: the record it must read and the offsets of its fields, in buffer order.
struct Expected {const char* record;std::size_t size;std::vector<Field> fields;};
void fail(const std::string& what){++failures;if(!quiet)std::printf("COUNTEREXAMPLE %s\n",what.c_str());}
// The layout properties of one decoded draw.
void checkDraw(const model::Draw& d,const Expected& e){
    ++checked;
    const std::string at=d.label+" ("+e.record+")";
    const unsigned n=unsigned(d.loaders.size());
    if(d.bufferAttributes!=n){fail(at+": buffer 0 lists "+std::to_string(d.bufferAttributes)+" attributes, the layout has "+std::to_string(n));return;}
    std::vector<bool> used(n),inputs(16);
    std::size_t sum=0,packed=0;
    for(unsigned k=0;k<n;++k){
        const unsigned loader=unsigned(d.bufferOrder>>(4*k))&15;
        if(loader>=n||used[loader]){fail(at+": buffer component "+std::to_string(k)+" names loader "+std::to_string(loader)+" twice or out of range");return;}
        used[loader]=true;
        const auto& l=d.loaders[loader];
        if(inputs[l.reg]){fail(at+": two loaders feed shader input v"+std::to_string(l.reg));return;}
        inputs[l.reg]=true;
        const std::size_t bytes=std::size_t(l.count)*formatBytes(l.format);
        // Aligned to the component size, as the loader reads it.
        packed=(packed+formatBytes(l.format)-1)/formatBytes(l.format)*formatBytes(l.format);
        if(k<e.fields.size()&&(e.fields[k].offset!=packed||e.fields[k].bytes!=bytes))
            fail(at+": component "+std::to_string(k)+" loads "+std::to_string(bytes)+" bytes at "+std::to_string(packed)+
                 ", the record field is "+std::to_string(e.fields[k].bytes)+" bytes at "+std::to_string(e.fields[k].offset));
        packed+=bytes;sum+=bytes;
    }
    if(e.fields.size()!=n)fail(at+": "+std::to_string(n)+" loaders, the record has "+std::to_string(e.fields.size())+" fields");
    if(d.stride!=sum)fail(at+": stride "+std::to_string(d.stride)+" != sum of attribute sizes "+std::to_string(sum));
    if(d.stride!=packed)fail(at+": stride "+std::to_string(d.stride)+" != packed size "+std::to_string(packed));
    if(d.stride!=e.size)fail(at+": stride "+std::to_string(d.stride)+" != sizeof record "+std::to_string(e.size));
}
#define FIELD(T,m) Field{offsetof(T,m),sizeof(T::m)}
const Expected clipRecord{"GpuVertex",sizeof(gx::GpuVertex),{FIELD(gx::GpuVertex,position),FIELD(gx::GpuVertex,color),
    {offsetof(gx::GpuVertex,texcoord),8},{offsetof(gx::GpuVertex,texcoord)+8,8},{offsetof(gx::GpuVertex,texcoord)+16,8},FIELD(gx::GpuVertex,textureQ)}};
const Expected compactRecord{"CompactRigidVertex",sizeof(gx::CompactRigidVertex),{FIELD(gx::CompactRigidVertex,position),
    FIELD(gx::CompactRigidVertex,normal),FIELD(gx::CompactRigidVertex,texcoord),FIELD(gx::CompactRigidVertex,unused),
    FIELD(gx::CompactRigidVertex,matrix),FIELD(gx::CompactRigidVertex,color)}};
const Expected multiRecord{"CompactRigidVertexMT",sizeof(gx::CompactRigidVertexMT),{FIELD(gx::CompactRigidVertexMT,position),
    FIELD(gx::CompactRigidVertexMT,normal),FIELD(gx::CompactRigidVertexMT,texcoord0),FIELD(gx::CompactRigidVertexMT,texcoord1),
    FIELD(gx::CompactRigidVertexMT,matrix),FIELD(gx::CompactRigidVertexMT,color)}};
const Expected wideRecord{"CompactRigidVertexMTWide",sizeof(gx::CompactRigidVertexMTWide),{FIELD(gx::CompactRigidVertexMTWide,position),
    FIELD(gx::CompactRigidVertexMTWide,normal),FIELD(gx::CompactRigidVertexMTWide,texcoord0),
    {offsetof(gx::CompactRigidVertexMTWide,texcoord1),sizeof(gx::CompactRigidVertexMTWide::texcoord1)+sizeof(gx::CompactRigidVertexMTWide::texcoord2)},
    FIELD(gx::CompactRigidVertexMTWide,matrix),FIELD(gx::CompactRigidVertexMTWide,color)}};

// Run one adapter call; it must issue `draws` draws (0: refused) of record `e`.
template<class Call> void path(const char* label,const Expected* e,unsigned draws,Call call){
    model::drawLabel=label;model::issued.clear();
    const bool ok=call();
    if(model::issued.size()!=draws||ok!=(draws!=0)){
        fail(std::string(label)+": "+std::to_string(model::issued.size())+" draws, result "+(ok?"true":"false")+", expected "+std::to_string(draws));
    }
    for(const auto& d:model::issued)if(e)checkDraw(d,*e);
    model::issued.clear();
}
// Indices name vertices 0..span-1 (the triangle passes keep a second half of the vertices).
gx::GpuGeometryBatch clipBatch(unsigned vertices,unsigned indices,unsigned span=0){
    if(!span)span=vertices;
    gx::GpuGeometryBatch b;if(!reserveGxGeometry(vertices,indices,b)){std::puts("reserve failed");std::exit(1);}
    for(unsigned i=0;i<vertices;++i){auto& v=b.vertices[i];v={};v.position={float(i%4)*.25f,float(i%3)*.25f,-.5f,1};v.color={1,1,1,1};}
    for(unsigned i=0;i<indices;++i)b.indices[i]=std::uint16_t(i%span);
    return b;
}
// Compact records written into an arena reservation of GpuVertex slots.
template<class Record> gx::GpuGeometryBatch compactBatch(unsigned records){
    const unsigned slots=unsigned((records*sizeof(Record)+sizeof(gx::GpuVertex)-1)/sizeof(gx::GpuVertex));
    gx::GpuGeometryBatch b;if(!reserveGxGeometry(std::max(slots,records),3,b)){std::puts("reserve failed");std::exit(1);}
    auto* bytes=reinterpret_cast<unsigned char*>(b.vertices.data());
    for(unsigned i=0;i<records;++i){Record r{};r.position={float(i),1,2};std::memcpy(bytes+i*sizeof(Record),&r,sizeof(r));}
    b.indices[0]=0;b.indices[1]=1;b.indices[2]=std::uint16_t(records-1);
    return b;
}
}

int main(){
    model::keepIssued=true;
    if(!initializeGxGeometry()||!beginGxGeometryFrame()){std::puts("setup failed");return 1;}
    // Resident records and indices (the native static pool's role): linear and flushed by their owner.
    auto* resident=static_cast<unsigned char*>(linearMemAlign(64*sizeof(gx::CompactRigidVertexMTWide),16));
    std::memset(resident,0,64*sizeof(gx::CompactRigidVertexMTWide));
    auto* residentIndices=static_cast<std::uint16_t*>(linearMemAlign(64,16));
    for(unsigned i=0;i<6;++i)residentIndices[i]=std::uint16_t(i);
    GSPGPU_FlushDataCache(resident,64*sizeof(gx::CompactRigidVertexMTWide));GSPGPU_FlushDataCache(residentIndices,64);
    unsigned paths=0;
    // Clip-space GpuVertex: each entry point that binds it, with and without the clip guard.
    for(bool clipSpace:{true,false}){
        auto b=clipBatch(6,6);++paths;
        path(clipSpace?"submitGxGeometry clip":"submitGxGeometry object",&clipRecord,1,[&]{return submitGxGeometry(b,clipSpace);});
    }
    {auto b=clipBatch(8,6,4);++paths;
     path("submitGxTrianglePairs",&clipRecord,4,[&]{return submitGxTrianglePairs(b,[](bool,void*){return true;},nullptr);});}
    {auto b=clipBatch(4,6);++paths;
     path("submitGxAlphaUnionMesh",&clipRecord,2,[&]{return submitGxAlphaUnionMesh(b,[](bool,void*){return true;},nullptr);});}
    {auto b=clipBatch(4,6);++paths;
     path("submitGxTriangleAlphaPairs",&clipRecord,4,[&]{return submitGxTriangleAlphaPairs(b,[](bool,void*){return true;},nullptr);});}
    {auto b=clipBatch(4,6);unsigned handle=0;
     if(!uploadStaticGxGeometry(b,handle)){std::puts("static upload failed");return 1;}
     cancelGxGeometry(b);++paths;
     path("submitStaticGxGeometry",&clipRecord,1,[&]{return submitStaticGxGeometry(handle);});}
    // Compact records: every combination of the three layout flags.
    for(unsigned flags=0;flags<8;++flags){
        const bool multiTexture=flags&1,wide=flags&2,isResident=flags&4;
        const bool refused=wide&&(!multiTexture||isResident);
        const Expected* e=wide?&wideRecord:multiTexture?&multiRecord:&compactRecord;
        auto b=wide?compactBatch<gx::CompactRigidVertexMTWide>(4):multiTexture?compactBatch<gx::CompactRigidVertexMT>(4):compactBatch<gx::CompactRigidVertex>(4);
        char label[96];std::snprintf(label,sizeof(label),"submitGxCompactRigidGeometry multiTexture=%d wide=%d resident=%d",multiTexture,wide,isResident);
        ++paths;
        path(label,e,refused?0:1,[&]{return submitGxCompactRigidGeometry(b,isResident?resident:nullptr,multiTexture,wide);});
        if(refused)cancelGxGeometry(b);
    }
    for(bool multiTexture:{false,true}){
        ++paths;
        path(multiTexture?"drawResidentRigid multiTexture":"drawResidentRigid single",multiTexture?&multiRecord:&compactRecord,1,
             [&]{return drawResidentRigid(resident,residentIndices,6,multiTexture);});
    }
    // Nothing is left of an earlier layout: a frame begin re-sends everything, and each path again.
    if(!endGxGeometryFrame()){std::puts("frame end failed");return 1;}
    model::runQueue();
    // Native renderer: its loader table against its record.
    {
        using dusk::pica::Vertex;
        model::Draw d;d.label="native renderer";d.stride=sizeof(Vertex);d.bufferAttributes=unsigned(dusk::pica::vertexLoaders.size());
        d.bufferOrder=0x76543210;   // renderer.cpp BufInfo_Add
        for(const auto& l:dusk::pica::vertexLoaders)d.loaders.push_back({l.format,l.components,l.input});
        const Expected native{"dusk::pica::Vertex",sizeof(Vertex),{FIELD(Vertex,position),FIELD(Vertex,normal),
            {offsetof(Vertex,uv),8},{offsetof(Vertex,uv)+8,8},{offsetof(Vertex,uv)+16,8},FIELD(Vertex,color),FIELD(Vertex,boneRows),FIELD(Vertex,weights)}};
        ++paths;checkDraw(d,native);
    }
    // Negative control: a 28-byte stride under the six-attribute compact layout
    // (the shape that stopped the console on 2026-11-13) must be reported.
    {
        model::Draw d=model::Draw{};d.label="negative control";d.stride=28;d.bufferAttributes=6;d.bufferOrder=0x543210;
        d.loaders={{3,3,0},{2,3,1},{2,2,2},{2,2,5},{0,2,4},{1,4,3}};
        const unsigned before=failures;quiet=true;checkDraw(d,compactRecord);quiet=false;
        if(failures!=before+3){std::puts("FAILED negative control: a 28-byte stride was not reported three times");return 1;}
        failures=before;--checked;
    }
    destroyGxGeometry();linearFree(resident);linearFree(residentIndices);
    std::printf("vertex layouts: %u draw paths (flag combinations), %u layouts decoded from the registers, %u counterexamples\n",paths,checked,failures);
    return failures?1:0;
}
