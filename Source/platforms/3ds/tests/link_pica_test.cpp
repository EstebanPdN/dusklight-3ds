// Native Link PICA (runtime/link_pica.hpp) against today's lean replay, over
// random register banks. Run by Tools/3ds/test_link_pica.py.
//
// Today's path is the real planner of gx_command_draw.cpp nativeReplay for a
// multi-texture record (nativeProjection's clip projection, replayTexgenMask,
// planRasterColor, planVertexFog, prepareRigidMultiReuse and
// buildRigidMultiVertex, the primary-red fog row, the palette and
// finishCompactRigidUniforms), and its words are emitted as Citro3D 1.7.1 /
// libctru 2.7 emit them under a block capture: a state prefix with the six
// combiner stages (five registers each, one consecutive write, the constant
// colour fourth) and the buffer colour, the program's float24 constants,
// every uploaded float32 row in runs (C3D_UpdateUniforms; split every 256
// parameters and padded to an even count by GPUCMD_Add), the loop and bool
// uniforms, then the indexed draw (pica_indexed_packet.hpp). Checked:
// - the capture's self-checks: the palette, model and fog rows made the
//   native way from the capture's bank are the rows today's planner sent, bit
//   for bit, and the TEV colours sit where the patch writes them;
// - a prepared draw replayed on another bank (its rows made again from that
//   bank, written with the new TEV colours into a copy of the kept words,
//   the indexed draw appended) is word for word what today's path emits for
//   that bank whenever the real checks (linkpica::check) pass: over matrix-only changes (always
//   a hit), new TEV colours (always a hit) and single-word changes anywhere
//   today's rows read outside the record key (XF matrix, normal, post-matrix
//   and light memory, the colour, viewport and projection registers, the BP
//   fog registers) - no hit may differ from today's words, and a hit where
//   today's planner refuses is a failure too;
// - the model-row cache key: equal colour inputs give equal model rows;
// - every check of linkpica::check on its own (sequenceChecks) and every
//   input of the row cache keys (keyChecks);
// - the store (slots, serials, recycling, LRU), the rest rule, the report
//   line lengths, the switch file, the indexed draw words, the TEV colour
//   places and the texgen inputs.
// Host floats; the console compares the same words (link-pica.txt v).
#include "../runtime/link_pica.hpp"
#include "../runtime/pica_indexed_packet.hpp"
#include "../runtime/gx_fog.hpp"
#include "../runtime/gx_vertex_decode.hpp"
#include "../runtime/gx_vertex_transform.hpp"
#include "../runtime/gx_rigid_vertex.hpp"
#include "../runtime/gx_raster_color.hpp"
#include "../runtime/gx_skin_palette.hpp"
#include <bit>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
using namespace dusk::native;
using namespace dusk::native::gx;
namespace {
// libctru GPUCMD_Add / GPUCMD_AddInternal.
struct Emitter {
    std::vector<std::uint32_t> words;
    void addInternal(std::uint32_t header,const std::uint32_t* param,std::uint32_t length){
        --length;header|=(length&0xff)<<20;
        words.push_back(param?param[0]:0);words.push_back(header);
        for(std::uint32_t i=1;i<=length;++i)words.push_back(param?param[i]:0);
        if(length&1)words.push_back(0);
    }
    void add(std::uint32_t header,const std::uint32_t* param,std::uint32_t length){
        if(!length)length=1;
        while(length){
            const std::uint32_t remaining=length>0x100?0x100:length;
            addInternal(header,param,remaining);
            param+=remaining;length-=remaining;
            if(header&(1u<<31))header+=remaining;
        }
    }
    static std::uint32_t head(bool incremental,std::uint32_t mask,std::uint32_t reg){return (std::uint32_t(incremental)<<31)|((mask&0xf)<<16)|(reg&0x3ff);}
    void write(std::uint32_t reg,std::uint32_t value){add(head(false,0xf,reg),&value,1);}
    void writes(std::uint32_t reg,const std::uint32_t* values,std::uint32_t count){add(head(false,0xf,reg),values,count);}
    void incremental(std::uint32_t reg,const std::uint32_t* values,std::uint32_t count){add(head(true,0xf,reg),values,count);}
    void masked(std::uint32_t reg,std::uint32_t mask,std::uint32_t value){add(head(false,mask,reg),&value,1);}
};
// The bytes C3D_FVec holds for a row (w, z, y, x).
void rowWords(const std::array<float,4>& row,std::uint32_t* out){
    std::uint32_t a[4];std::memcpy(a,row.data(),sizeof(a));
    out[0]=a[3];out[1]=a[2];out[2]=a[1];out[3]=a[0];
}
// What applyPicaMaterial (gx_material_pica.cpp) hands C3D_TexEnvColor and
// C3D_TexEnvBufColor: the stage constants and the buffer constant, packed.
std::uint32_t packColor(const std::array<std::uint8_t,4>& c){
    return std::uint32_t(c[0])|(std::uint32_t(c[1])<<8)|(std::uint32_t(c[2])<<16)|(std::uint32_t(c[3])<<24);
}
// The state prefix of a capture: other groups (random words), the six
// combiner stages as Citro3D sends them (GPUREG_TEXENVi_SOURCE.. five
// registers in one consecutive write; stages past the material's count keep
// C3D_TexEnvInit's colour, 0xffffffff), the combiner buffer colour.
std::vector<std::uint32_t> statePrefix(std::mt19937& rng,const PicaMaterialPlan& material,unsigned& noise){
    Emitter e;
    e.write(0x100,u32(rng()));
    {const std::uint32_t values[3]{u32(rng()),u32(rng()),u32(rng())};e.incremental(0x110,values,3);}
    e.masked(0x080,0xb,u32(rng()));
    static constexpr std::uint32_t stageBase[6]{0x0c0,0x0c8,0x0d0,0x0d8,0x0f0,0x0f8};
    for(unsigned stage=0;stage<6;++stage){
        const std::uint32_t color=stage<material.stageCount?packColor(material.stages[stage].constant):0xffffffffu;
        const std::uint32_t values[5]{0x000e0e0eu+stage,0x00000000u,0x00000000u,color,0x00000000u};
        e.incremental(stageBase[stage],values,5);
    }
    e.write(0x0e0,0x00000000u); // GPUREG_TEXENV_UPDATE_BUFFER
    e.write(0x0fd,packColor(material.bufferConstant));
    noise=unsigned(e.words.size());
    return e.words;
}
// A capture of today's draw: state, constants, uploaded rows, int and bool
// uniforms, the indexed draw (gx_pica.cpp beginBlockCapture + submitNativeRigid).
void emitCaptureInto(Emitter& e,const RigidVertexPlan& p,unsigned base,const std::vector<std::uint32_t>& state,std::uint32_t address,
                     std::uint32_t count,bool kick=true){
    e.words.assign(state.begin(),state.end());
    const std::uint32_t constants[2][4]{{94,0x3f0000,0x400000,0},{95u,0x3f8000,0,0x3f0000}};
    for(const auto& c:constants)e.incremental(0x2c0,c,4);
    std::array<bool,96> dirty{};
    const unsigned rowCount=p.uniformCount();
    for(unsigned n=0;n<rowCount;++n)dirty[base+n]=true;
    for(unsigned n=std::max(rowCount,p.paletteLimit());n<94;++n)dirty[base+n]=true;
    std::array<std::uint32_t,4*96> unif{};
    for(unsigned n=0;n<94;++n)if(base+n<96)rowWords(p.uniforms[n],unif.data()+4*(base+n));
    for(unsigned i=0;i<96;){
        if(!dirty[i]){++i;continue;}
        unsigned j=i;while(j<96&&dirty[j])++j;
        e.write(0x2c0,0x80000000u|i);
        e.writes(0x2c1,unif.data()+4*i,(j-i)*4);
        i=j;
    }
    e.write(0x2b1,(p.lights-1)|(4u<<16));
    e.write(0x2b0,0x7fff0000u|0x5);
    if(kick){
        const auto at=e.words.size();e.words.resize(at+pica_indexed::count);
        linkpica::writeKick(e.words.data()+at,address,count);
    }
}
std::vector<std::uint32_t> emitCapture(const RigidVertexPlan& p,const std::vector<std::uint32_t>& state,std::uint32_t address,std::uint32_t count){
    Emitter e;emitCaptureInto(e,p,0,state,address,count);return e.words;
}
void setf(CommandRegisters& r,unsigned at,float v){r.xf[at]=std::bit_cast<u32>(v);r.xfValid.set(at);}
// Merged headers of skin lists (skin::headerOf's answer): palettes from row
// 35 (four lights) and from row 51 (unused texture selectors), set in main.
skin::MergedHeader skinHeaders[2];
// A recorded multi-texture shape (NativeShapeRecord's facts).
struct Shape {
    PicaMaterialPlan material{},colorMaterial{};
    DecodedVertex first{};
    unsigned units{},width{400};
    bool primaryAlpha{},primaryRed{},compact{},fogEnabled{};
    unsigned extra{};
    std::array<std::array<float,2>,3> scales{};
    std::array<float,3> origin{};
    float normalScale{},tex0{},tex1{};
    // A merged skin list (NativeShapeRecord::skinEntries): its entries, its
    // generation and the list's merged header (null: none).
    unsigned skinEntries{};std::uint32_t generation{1};const skin::MergedHeader* header{};
    std::uint8_t coordinates()const{std::uint8_t c=0;for(unsigned u=0;u<units;++u)c|=std::uint8_t(1u<<colorMaterial.textures[u].coordinate);return c;}
    unsigned position(const CommandRegisters& r)const{return first.present&1?first.matrix[0]:r.matrixIndex[0]&63;}
};
// Today's lean replay of the record (nativeReplay with nativeLeanReplay, the
// shape's own replay, no continuation), up to its uniform block. `color`: the
// colour plan it used. False where it refuses (the list then draws the shape).
unsigned todaysStep;
bool todaysPlan(const CommandRegisters& r,const Shape& s,RigidVertexPlan& p,RasterColorPlan* colorOut=nullptr){
    todaysStep=1;
    VertexTransformPlan transform;
    if(!planVertexTransform(r,0,transform,nullptr))return false;
    std::uint8_t projective=0;
    if(!replayTexgenMask(r,s.coordinates(),projective)||projective)return false;
    todaysStep=2;
    RasterColorPlan color;if(!planRasterColor(r,s.colorMaterial,color))return false;
    todaysStep=3;
    VertexFogPlan fog;if(!planVertexFog(r,fog)||fog.enabled!=s.fogEnabled)return false;
    todaysStep=4;
    const int fogUnit=fog.enabled&&!s.primaryAlpha&&!s.primaryRed?int(s.units):-1;
    prepareRigidMultiReuse(p);
    if(!buildRigidMultiVertex(r,s.first,0,transform.clipProjection(),color,fog,s.primaryAlpha,s.width,s.material,s.units,s.scales,fogUnit,p,false))
        return false;
    todaysStep=5;
    if(p.pairedUnits||p.multiProjected||p.wideRecord||p.viewPositionTexgen||p.projectedTexture)return false;
    if(fog.enabled&&s.primaryRed)p.uniforms[12][2]=2;
    todaysStep=6;
    if(s.compact)restartCompactPalette(p);
    for(unsigned n=0;n<s.extra;++n)if(!addRigidMatrix(r,3*n,p))return false;
    // A merged skin list: its palette from the bank (skinDrawState.replayRefusals where refused).
    if(s.skinEntries&&!(placeReusedSkinPalette(r,s.generation,p,s.header)&&p.skinEntries==s.skinEntries))return false;
    todaysStep=7;
    p.decodedNormalScale=s.normalScale;p.decodedTex0Scale=s.tex0;p.decodedTex1Scale=s.tex1;p.origin=s.origin;
    if(colorOut)*colorOut=color;
    return finishCompactRigidUniforms(p,s.scales[0]);
}
blocks::PaletteShape paletteOf(const RigidVertexPlan& recorded,const Shape& s){
    blocks::PaletteShape shape;
    shape.matrixOffsets=recorded.matrixOffsets;shape.normalOffsets=recorded.normalOffsets;
    for(unsigned n=0;n<s.extra;++n)shape.matrixOrder[n]=std::uint8_t(n);
    shape.matrixCount=std::uint8_t(s.extra);shape.multiRowUnits=recorded.multiRowUnits;shape.lights=std::uint8_t(recorded.lights);
    shape.compactPalette=s.compact;shape.multiTexture=true;shape.normalsUnused=recorded.normalsUnused;shape.origin=s.origin;
    return shape;
}
bool sameRow(const std::array<float,4>& a,const std::array<float,4>& b){return !std::memcmp(a.data(),b.data(),sizeof(a));}
// A prepared draw as keepLinkCapture keeps it (the fields its checks and
// patch read), and its texgen snapshot (behind the state words in `all`).
struct Kept {
    std::vector<std::uint32_t> words; // state words (no indexed draw)
    linkpica::Prepared p;
    std::vector<std::uint32_t> texgen,all;
    std::uint32_t address{},count{};
};
// The live facts of a test draw: the real planners on bank `r` (as
// linkPicaDraw's own answers plan them: nativeProjection's clip projection,
// planRasterColorChannel and makeModelRows, planVertexFog, makeFogRows at the
// shape's width); every other fact the prepared draw's own, unless a check
// changes it.
gx::RigidVertexPlan nativePlan,nativeScratch;
struct TestLive final:linkpica::Live {
    const CommandRegisters& r;const Shape& s;
    std::array<std::uint32_t,7> konst{};
    bool epochKnown=true,hold=true,store=false,noModel=false,noFog=false,noFogRows=false,konstOk=true;unsigned program=0;
    std::uint32_t epoch{},cache{},index{},storage{},switchWords{},bias{};std::uint64_t registration{};
    gx::TargetExtent target{};std::array<std::uint32_t,6> parts{};linkpica::RecordFacts rec{};
    unsigned holds=0,konstCalls=0;
    linkpica::ModelRows model;VertexFogPlan fogPlan;linkpica::FogRows rows;
    TestLive(const CommandRegisters& bank,const Shape& shape,const linkpica::Prepared& p):r(bank),s(shape){
        epoch=p.epoch;cache=p.cacheEpoch;index=p.indexEpoch;storage=p.storage;switchWords=p.switches;bias=p.mipBias;
        registration=p.registration;target=p.extent;parts=p.parts;rec={p.record,1,false,true};
    }
    bool materialEpoch(std::uint32_t& e)override{e=epoch;return epochKnown;}
    std::uint32_t cacheEpoch()override{return cache;}
    std::uint32_t indexEpoch()override{return index;}
    std::uint32_t storageSerial()override{return storage;}
    std::uint64_t registrationSerial()override{return registration;}
    bool texturesHold(linkpica::Prepared& p)override{++holds;if(hold)p.registration=registration;return hold;}
    std::uint32_t switches()override{return switchWords;}
    std::uint32_t mipBias()override{return bias;}
    const gx::TargetExtent& extent()override{return target;}
    bool recordStore()override{return store;}
    linkpica::RecordFacts record(const linkpica::Prepared&,std::array<std::uint32_t,6>& out)override{out=parts;return rec;}
    const linkpica::ModelRows* modelRows(std::uint8_t required)override{
        if(noModel)return nullptr;
        VertexTransformPlan transform;RasterColorPlan color;
        if(!planVertexTransform(r,0,transform,nullptr)||!planRasterColorChannel(r,0,required,color,nullptr,false)||
           !linkpica::makeModelRows(color,transform.clipProjection(),features::on(features::Id::litAlpha),nativeScratch,model))return nullptr;
        return &model;
    }
    const VertexFogPlan* fog()override{return !noFog&&planVertexFog(r,fogPlan)?&fogPlan:nullptr;}
    const linkpica::FogRows* fogRows(const VertexFogPlan& f,bool primaryAlpha,bool primaryRed)override{
        if(noFogRows)return nullptr;
        return linkpica::makeFogRows(f,primaryAlpha,primaryRed,f.enabled&&!primaryAlpha&&!primaryRed,s.width,rigidConstantFogRamp,rows)?&rows:nullptr;
    }
    bool planKonst(linkpica::Prepared& p,const VertexFogPlan&)override{++konstCalls;if(!konstOk)return false;p.konstNow=konst;p.colors=linkpica::liveColors(r);return true;}
    unsigned variant(const gx::RigidVertexPlan&,unsigned)override{return program;}
    const skin::MergedHeader* skinHeader(const linkpica::Prepared&)override{++headerCalls;return header;}
    const skin::MergedHeader* header{s.header};unsigned headerCalls=0;
};
// The native draw of linkPicaDraw for bank `r`: the real checks
// (linkpica::check), then the copy, the patch and the indexed draw. False: a
// miss (`why`). `konst`: the TEV colours of this draw's material (the
// prepared draw holds them as its current ones).
bool nativeDraw(const CommandRegisters& r,const Shape& s,Kept& k,const std::array<std::uint32_t,7>& konst,std::vector<std::uint32_t>& out,
                linkpica::Miss* why=nullptr){
    auto& p=k.p;
    p.konstNow=konst;
    TestLive live(r,s,p);live.konst=konst;
    for(auto& row:nativePlan.uniforms)for(auto& v:row)v=std::bit_cast<float>(0x7fc00000u|(u32(&row-nativePlan.uniforms.data())*7u));
    const auto miss=linkpica::check(p,r,k.all.data(),live,nativePlan);
    if(why)*why=miss;
    if(miss!=linkpica::Miss::count)return false;
    out.assign(k.words.size(),0xdeadbeefu);
    linkpica::patchCopy(out.data(),k.words.data(),p,nativePlan,p.konstNow);
    const auto at=out.size();out.resize(at+pica_indexed::count);
    linkpica::writeKick(out.data()+at,k.address,k.count);
    return true;
}
// Every check of linkpica::check on its own, from a draw that passes: each
// changed fact gives its miss, and the facts asked only on demand (the images
// by token, the TEV colours) are asked only then.
void sequenceChecks(const CommandRegisters& base,const Shape& s,const Kept& kept,const std::array<std::uint32_t,7>& konst){
    using linkpica::Miss;
    unsigned checks=0;
    auto expect=[&](Miss want,auto&& change,const char* what){
        Kept k=kept;CommandRegisters r=base;
        k.p.konstNow=konst;
        TestLive live(r,s,k.p);live.konst=konst;
        change(live,k,r);
        const auto got=linkpica::check(k.p,r,k.all.data(),live,nativePlan);
        if(got!=want){std::fprintf(stderr,"sequence check %s: miss %u, expected %u\n",what,unsigned(got),unsigned(want));assert(false);}
        ++checks;
        return live.holds*100+live.konstCalls;
    };
    auto none=[](TestLive&,Kept&,CommandRegisters&){};
    assert(expect(Miss::count,none,"pass")==0);
    expect(Miss::epoch,[](TestLive& l,Kept&,CommandRegisters&){l.epochKnown=false;},"epoch unknown");
    expect(Miss::epoch,[](TestLive& l,Kept&,CommandRegisters&){++l.epoch;},"epoch");
    expect(Miss::geometry,[](TestLive& l,Kept&,CommandRegisters&){++l.cache;},"cache epoch");
    expect(Miss::geometry,[](TestLive& l,Kept&,CommandRegisters&){++l.index;},"index epoch");
    expect(Miss::textures,[](TestLive& l,Kept&,CommandRegisters&){++l.storage;},"storage");
    // A sampled map's register words.
    auto mapped=[](Kept& k,CommandRegisters& r){
        for(const unsigned reg:{0x80u,0x84u,0x88u,0x94u}){r.bp[reg]=0x1000u+reg;r.bpValid.set(reg);}
        linkpica::takeTextureWords(r,{0,0,0},1,k.p.textureWords);
    };
    expect(Miss::count,[&](TestLive&,Kept& k,CommandRegisters& r){mapped(k,r);},"texture words kept");
    expect(Miss::textures,[&](TestLive&,Kept& k,CommandRegisters& r){mapped(k,r);r.bp[0x94]^=1;},"texture words");
    // A paletted unit: the TLUT load the resolver takes.
    auto paletted=[&](Kept& k,CommandRegisters& r){
        r.bp[0x98]=0x40;r.bpValid.set(0x98);mapped(k,r); // the select is one of the map's words
        r.tluts[2]={0x800043,0x40,8};r.tluts[3]={0x800044,0x40,16};
        k.p.originalTextures=1;k.p.textureUnits=1;k.p.paletteTokens[0]=0x800044;k.p.paletteColors[0]=16;
        k.p.mipUses=linkpica::mipUses(r,k.p.material,1);
    };
    expect(Miss::count,[&](TestLive&,Kept& k,CommandRegisters& r){paletted(k,r);},"palette kept");
    expect(Miss::textures,[&](TestLive&,Kept& k,CommandRegisters& r){paletted(k,r);r.tluts[1]={0x800041,0x40,16};},"palette load");
    assert(expect(Miss::count,[](TestLive& l,Kept&,CommandRegisters&){++l.registration;},"images held")==100);
    expect(Miss::textures,[](TestLive& l,Kept&,CommandRegisters&){++l.registration;l.hold=false;},"images gone");
    expect(Miss::textures,[](TestLive&,Kept& k,CommandRegisters&){k.p.mipUses[0]^=1;},"mip uses");
    expect(Miss::switches,[](TestLive& l,Kept&,CommandRegisters&){l.switchWords^=8;},"switches");
    expect(Miss::switches,[](TestLive& l,Kept&,CommandRegisters&){l.bias^=1;},"mip bias");
    expect(Miss::target,[](TestLive& l,Kept&,CommandRegisters&){l.target.logicalWidth=320;},"target");
    expect(Miss::selectors,[](TestLive&,Kept& k,CommandRegisters&){k.p.matrixIndex[1]^=1;},"matrix index");
    expect(Miss::selectors,[](TestLive&,Kept& k,CommandRegisters&){k.p.matrixIndexValid^=2;},"matrix index valid");
    expect(Miss::state,[](TestLive& l,Kept&,CommandRegisters&){l.parts[3]^=1;},"state parts");
    // The first part that moved is named.
    for(unsigned moved=0;moved<6;++moved){
        Kept k=kept;CommandRegisters r=base;k.p.konstNow=konst;
        TestLive live(r,s,k.p);live.konst=konst;live.parts[moved]^=1;if(moved<5)live.parts[5]^=2;
        unsigned part=99;
        assert(linkpica::check(k.p,r,k.all.data(),live,nativePlan,&part)==Miss::state&&part==moved);
    }
    static const int other=0;
    expect(Miss::record,[](TestLive& l,Kept&,CommandRegisters&){l.rec.record=nullptr;},"no record");
    expect(Miss::record,[](TestLive& l,Kept&,CommandRegisters&){l.rec.record=&other;},"another record");
    expect(Miss::record,[](TestLive& l,Kept&,CommandRegisters&){l.rec.batchCount=2;},"batches");
    expect(Miss::record,[](TestLive& l,Kept&,CommandRegisters&){l.rec.partial=true;},"partial record");
    expect(Miss::count,[](TestLive& l,Kept&,CommandRegisters&){l.rec.partial=true;l.store=true;},"partial record, record store");
    expect(Miss::record,[](TestLive& l,Kept&,CommandRegisters&){l.rec.sameInputs=false;},"record inputs");
    expect(Miss::texgen,[](TestLive&,Kept& k,CommandRegisters&){k.all[k.p.stateWords]^=1;},"texgen");
    expect(Miss::rows,[](TestLive& l,Kept&,CommandRegisters&){l.noModel=true;},"model refused");
    expect(Miss::rows,[](TestLive&,Kept& k,CommandRegisters&){k.p.color.lit^=1;},"colour shape");
    expect(Miss::rows,[](TestLive&,Kept& k,CommandRegisters&){++k.p.lights;},"lights");
    expect(Miss::fog,[](TestLive& l,Kept&,CommandRegisters&){l.noFog=true;},"fog refused");
    expect(Miss::fog,[](TestLive&,Kept& k,CommandRegisters&){k.p.fogEnabled=!k.p.fogEnabled;},"fog enabled");
    // The fog ramp unit samples the curve it was made for.
    if(kept.p.fogEnabled){
        VertexFogPlan fog;assert(planVertexFog(base,fog)&&fog.enabled);
        expect(Miss::count,[&](TestLive&,Kept& k,CommandRegisters&){k.p.textureUnits=1;k.p.fogRampFunction=std::uint8_t(fog.function);},"fog ramp");
        expect(Miss::textures,[&](TestLive&,Kept& k,CommandRegisters&){k.p.textureUnits=1;k.p.fogRampFunction=std::uint8_t(fog.function+1);},"fog ramp curve");
    }else expect(Miss::textures,[](TestLive&,Kept& k,CommandRegisters&){k.p.textureUnits=1;},"fog ramp without fog");
    expect(Miss::fog,[](TestLive& l,Kept&,CommandRegisters&){l.noFogRows=true;},"fog rows refused");
    assert(expect(Miss::count,[](TestLive&,Kept& k,CommandRegisters&){k.p.colors.fog^=1;},"colours planned")==1);
    expect(Miss::konst,[](TestLive& l,Kept& k,CommandRegisters&){k.p.colors.fog^=1;l.konstOk=false;},"colours refused");
    expect(Miss::palette,[](TestLive&,Kept& k,CommandRegisters&){++k.p.paletteRows.end;},"palette rows");
    expect(Miss::palette,[](TestLive&,Kept& k,CommandRegisters&){++k.p.rows.end;},"draw rows");
    expect(Miss::program,[](TestLive& l,Kept&,CommandRegisters&){l.program=2;},"variant program");
    expect(Miss::count,[](TestLive& l,Kept& k,CommandRegisters&){l.program=2;k.p.programVariant=2;},"captured variant");
    expect(Miss::program,[](TestLive&,Kept& k,CommandRegisters&){k.p.programVariant=2;},"general program now");
    assert(checks==(kept.p.fogEnabled?41u:40u)); // every check above ran
}
// The checks of a skinned shape's palette (linkpica::check with
// p.skinEntries) on their own, from a draw that passes: the bank's skin
// palette words (header, list, entry count, a matrix word's validity and
// value), the list's merged header, the first matrix and the skin branch
// itself. The header is asked once per check that reaches the palette.
void skinSequenceChecks(const CommandRegisters& base,const Shape& s,const Kept& kept,const std::array<std::uint32_t,7>& konst){
    using linkpica::Miss;
    assert(kept.p.skinEntries==s.skinEntries&&s.skinEntries);
    const unsigned last=skin::xfMatrices+12*(s.skinEntries-1);
    auto expect=[&](auto&& accept,auto&& change,const char* what){
        Kept k=kept;CommandRegisters r=base;
        k.p.konstNow=konst;
        TestLive live(r,s,k.p);live.konst=konst;
        change(live,k,r);
        const auto got=linkpica::check(k.p,r,k.all.data(),live,nativePlan);
        if(!accept(got)){std::fprintf(stderr,"skin sequence check %s: miss %u\n",what,unsigned(got));assert(false);}
        return live.headerCalls;
    };
    auto is=[](Miss want){return [want](Miss got){return got==want;};};
    auto none=[](TestLive&,Kept&,CommandRegisters&){};
    assert(expect(is(Miss::count),none,"pass")==1);
    expect(is(Miss::skin),[](TestLive&,Kept&,CommandRegisters& r){r.xf[skin::xfHeader]^=1u<<16;},"header magic");
    expect(is(Miss::skin),[](TestLive&,Kept&,CommandRegisters& r){r.xfValid.reset(skin::xfHeader);},"header word valid");
    expect(is(Miss::skin),[](TestLive&,Kept&,CommandRegisters& r){r.xf[skin::xfList]^=1;},"another list's palette");
    expect(is(Miss::skin),[](TestLive&,Kept&,CommandRegisters& r){r.xf[skin::xfHeader]=(skin::headerMagic<<16);},"no entries");
    // One more entry (valid words): another entry count, or past the rows.
    expect(is(Miss::skin),[&](TestLive&,Kept&,CommandRegisters& r){
        ++r.xf[skin::xfHeader];for(unsigned i=0;i<12;++i)setf(r,last+12+i,i%5==0?1.f:0.f);},"another entry count");
    expect(is(Miss::skin),[&](TestLive&,Kept&,CommandRegisters& r){r.xfValid.reset(last+5);},"matrix word valid");
    expect(is(Miss::skin),[&](TestLive&,Kept&,CommandRegisters& r){setf(r,last+3,std::nanf(""));},"matrix word not finite");
    expect(is(Miss::skin),[&](TestLive&,Kept&,CommandRegisters& r){setf(r,skin::xfMatrices+7,3e8f);},"matrix word out of range");
    // The list's header: per-bone texgen selectors refuse; another palette
    // row moves the rows (or leaves no room for the lights) once entries sit
    // past rows 0-5 (one or two entries are the same rows from any row).
    static skin::MergedHeader selectors;selectors.paletteBase=s.header?s.header->paletteBase:std::uint8_t(skin::paletteRow);selectors.textureSelectors=1;
    expect(is(Miss::skin),[](TestLive& l,Kept&,CommandRegisters&){l.header=&selectors;},"texture selectors");
    const auto* other=!s.header||s.header->paletteBase==skin::paletteRow?&skinHeaders[1]:&skinHeaders[0];
    expect([&](Miss got){return got==Miss::palette||got==Miss::skin||(s.skinEntries<=2&&got==Miss::count);},
           [&](TestLive& l,Kept&,CommandRegisters&){l.header=other;},"another palette row");
    // The first matrix today places before the palette (its words must be valid).
    expect(is(Miss::palette),[&](TestLive&,Kept&,CommandRegisters& r){r.xfValid.reset(4*s.position(base)+1);},"first matrix");
    // The skin branch: the same record placed as a rigid palette is not today's.
    assert(expect(is(Miss::palette),[](TestLive&,Kept& k,CommandRegisters&){k.p.skinEntries=0;},"rigid placement")==0);
    expect(is(Miss::skin),[](TestLive&,Kept& k,CommandRegisters&){++k.p.skinEntries;},"captured entry count");
    // A changed skin matrix is drawn with it: a hit.
    assert(expect(is(Miss::count),[&](TestLive&,Kept&,CommandRegisters& r){setf(r,last+3,std::bit_cast<float>(r.xf[last+3])+1.f);},"moved bone")==1);
}
// The row cache keys: every input is part of the key.
void keyChecks(const CommandRegisters& r){
    const auto key=linkpica::fogRowsKey(400,true,true,true,false,false);
    assert(key!=linkpica::fogRowsKey(320,true,true,true,false,false)&&key!=linkpica::fogRowsKey(400,false,true,true,false,false)&&
           key!=linkpica::fogRowsKey(400,true,false,true,false,false)&&key!=linkpica::fogRowsKey(400,true,true,false,false,false)&&
           key!=linkpica::fogRowsKey(400,true,true,true,true,false)&&key!=linkpica::fogRowsKey(400,true,true,true,false,true));
    std::array<float,16> projection{};for(unsigned i=0;i<16;++i)projection[i]=float(i)*.5f;
    linkpica::ModelKey model;linkpica::takeModelKey(r,3,projection,true,model);
    assert(linkpica::sameModelKey(r,3,projection,true,model));
    assert(!linkpica::sameModelKey(r,1,projection,true,model)&&!linkpica::sameModelKey(r,3,projection,false,model));
    {auto moved=projection;moved[5]+=1;assert(!linkpica::sameModelKey(r,3,moved,true,model));}
    {auto bank=r;bank.xf[0x100e]^=4;bank.xfValid.set(0x100e);assert(!linkpica::sameModelKey(bank,3,projection,true,model));}
}
std::uint32_t firstDifference(const std::vector<std::uint32_t>& a,const std::vector<std::uint32_t>& b){
    std::uint32_t at=0;while(at<a.size()&&at<b.size()&&a[at]==b[at])++at;
    return at;
}
void choiceChecks(){
    using linkpica::Mode;
    auto c=linkpica::parseChoice("",false,false);assert(c.mode==Mode::off&&!c.parse&&!c.file);
    c=linkpica::parseChoice("",false,true);assert(c.mode==Mode::on&&!c.parse);
    c=linkpica::parseChoice("1\n",true,false);assert(c.mode==Mode::on&&!c.parse&&c.file);
    c=linkpica::parseChoice("v",true,false);assert(c.mode==Mode::verify&&c.parse);
    c=linkpica::parseChoice("V noparse",true,true);assert(c.mode==Mode::verify&&!c.parse);
    c=linkpica::parseChoice("0 1",true,true);assert(c.mode==Mode::off);
    c=linkpica::parseChoice("1 parse",true,false);assert(c.mode==Mode::on&&c.parse);
    c=linkpica::parseChoice(nullptr,false,true);assert(c.mode==Mode::on);
    assert(!std::strcmp(linkpica::modeName(Mode::verify),"verify")&&!std::strcmp(linkpica::modeName(Mode::on),"on"));
}
void kickChecks(){
    // A state of whole commands, then the draws.
    Emitter e;e.write(0x100,7);{const std::uint32_t v[3]{1,2,3};e.incremental(0x110,v,3);}e.write(0x2c0,0x80000000u);
    const unsigned state=unsigned(e.words.size());
    std::vector<std::uint32_t> words=e.words;
    words.resize(state+pica_indexed::count);
    linkpica::writeKick(words.data()+state,0x80001234u,96);
    assert(pica_indexed::matches(words.data()+state));
    assert(words[state+pica_indexed::addressWord]==0x80001234u&&words[state+pica_indexed::countWord]==96);
    unsigned kicks=0;
    assert(linkpica::splitCapture(words,kicks)==int(state)&&kicks==1);
    assert(linkpica::kickAddress(words,state,0)==0x80001234u&&linkpica::kickCount(words,state,0)==96);
    // Runs: one indexed draw a run, its address two bytes an index further.
    gx::resident_cull::Runs runs{};runs.add(0,12);runs.add(30,45);runs.add(90,96);
    assert(runs.size==3&&linkpica::kickWords(&runs)==3*pica_indexed::count&&linkpica::kickWords(nullptr)==pica_indexed::count);
    auto culled=e.words;culled.resize(state+linkpica::kickWords(&runs));
    assert(linkpica::writeKicks(culled.data()+state,0x80001234u,96,&runs)==3*pica_indexed::count);
    assert(linkpica::splitCapture(culled,kicks)==int(state)&&kicks==3);
    for(unsigned n=0;n<3;++n){
        assert(linkpica::kickAddress(culled,state,n)==linkpica::runAddress(0x80001234u,runs.ranges[n].first));
        assert(linkpica::kickCount(culled,state,n)==runs.ranges[n].count);
    }
    assert(linkpica::runAddress(0x80001234u,30)==0x80001234u+60);
    // No draw, a word after the draws, a broken draw, a command cut short, a word left over: refused.
    assert(linkpica::splitCapture(e.words,kicks)<0);
    auto extra=words;extra.push_back(0);extra.push_back(0x000f0100u);assert(linkpica::splitCapture(extra,kicks)<0);
    auto broken=words;broken[state+pica_indexed::triggerHeader]^=1;assert(linkpica::splitCapture(broken,kicks)<0);
    assert(linkpica::splitCapture(std::span(words).first(words.size()-1),kicks)<0);
    assert(linkpica::splitCapture(std::span(words).first(5),kicks)<0);
    std::vector<std::uint32_t> orphan{0x1u};assert(linkpica::splitCapture(orphan,kicks)<0);
    // Verify verdicts: equal words; any other word (the draws included) differs;
    // a cull on one side only differs; both culled is equal; no capture is unavailable.
    using linkpica::Verdict;
    assert(linkpica::compareVerify(culled,false,true,culled,false)==Verdict::equal);
    assert(linkpica::compareVerify(culled,false,true,words,false)==Verdict::different);
    auto otherRun=culled;otherRun[state+pica_indexed::count+pica_indexed::countWord]+=3;
    assert(linkpica::compareVerify(culled,false,true,otherRun,false)==Verdict::different);
    assert(linkpica::compareVerify(culled,true,true,culled,false)==Verdict::different);
    assert(linkpica::compareVerify({},false,true,{},true)==Verdict::different);
    assert(linkpica::compareVerify({},true,true,{},true)==Verdict::equal);
    assert(linkpica::compareVerify(culled,false,false,culled,false)==Verdict::unavailable);
}
// The sampled maps' texture registers are compared word for word: a pair of
// words the 32-bit texture key cannot tell apart (gx_commands.cpp, the
// incremental state hash: BP 0x80 = 0x001905 / BP 0x94 = 0x8001B1 and BP 0x80
// = 0x000380 / BP 0x94 = 0x8002FD give one key), validity, another map's
// words (not sampled) and the TLUT loads.
void textureChecks(){
    CommandRegisters r{};
    auto set=[](CommandRegisters& bank,unsigned reg,std::uint32_t value){bank.bp[reg]=value;bank.bpValid.set(reg);};
    for(const unsigned reg:{0x80u,0x84u,0x88u,0x94u})set(r,reg,0);
    set(r,0x80,0x001905);set(r,0x94,0x8001B1);set(r,0x88,0x1f8ff);
    set(r,0x81,0x10);set(r,0x95,0x800010);set(r,0xa0,0x10);set(r,0xb4,0x800020); // maps 1 and 4
    linkpica::TextureWords kept;
    linkpica::takeTextureWords(r,{0,4,0},2,kept);
    assert(kept.count==2&&kept.map[0]==0&&kept.map[1]==4&&linkpica::sameTextureWords(r,kept));
    auto collision=r;collision.bp[0x80]=0x000380;collision.bp[0x94]=0x8002FD;
    assert(!linkpica::sameTextureWords(collision,kept));
    for(const unsigned reg:{0x80u,0x84u,0x88u,0x8cu,0x90u,0x94u,0x98u,0xa0u,0xb4u}){
        auto changed=r;changed.bp[reg]^=1;assert(!linkpica::sameTextureWords(changed,kept));
        changed=r;changed.bpValid.flip(reg);assert(!linkpica::sameTextureWords(changed,kept));
    }
    // Map 1 is not sampled.
    {auto changed=r;changed.bp[0x95]^=1;assert(linkpica::sameTextureWords(changed,kept));}
    // The TLUT load the resolver takes: the first with entries at the
    // select's offset and enough of them; none while the loads overflowed.
    set(r,0x98,0x40);
    r.tluts[2]={0x800043,0x40,8};r.tluts[3]={0x800044,0x40,16};r.tluts[5]={0x800045,0x40,16};
    assert(linkpica::selectedTlut(r,0,16)==0x800044&&linkpica::selectedTlut(r,0,8)==0x800043&&linkpica::selectedTlut(r,0,17)==0);
    {auto changed=r;changed.tluts[5].token^=1;changed.tluts[9]={0x800049,0x80,16};assert(linkpica::selectedTlut(changed,0,16)==0x800044);}
    {auto changed=r;changed.tluts[1]={0x800041,0x40,16};assert(linkpica::selectedTlut(changed,0,16)==0x800041);}
    {auto changed=r;changed.tluts[3].offset^=1;assert(linkpica::selectedTlut(changed,0,16)==0x800045);}
    {auto changed=r;changed.tlutOverflow=true;assert(!linkpica::selectedTlut(changed,0,16));}
    {auto changed=r;changed.bp[0x98]=0x80;assert(!linkpica::selectedTlut(changed,0,16));}
    {auto changed=r;changed.bpValid.reset(0x98);assert(!linkpica::selectedTlut(changed,0,16));}
    set(r,0xb8,0x40);assert(linkpica::selectedTlut(r,4,16)==0x800044); // map 4's select
    // The alpha band's upper bound is kept as a value (a capture, then a
    // colour refresh that plans the band again from it).
    // (gx_command_draw.cpp planLinkKonst: appendAlphaBand(material,
    // p.alphaBandUpper); the band's constant alpha is upper + 1.)
    RasterPlan raster{};raster.alphaBand=true;raster.alphaBandUpper=199;
    linkpica::Prepared prepared{};prepared.alphaBand=raster.alphaBand;prepared.alphaBandUpper=raster.alphaBandUpper;
    PicaMaterialPlan fromCapture{},fromRefresh{};fromCapture.stageCount=fromRefresh.stageCount=2;
    assert(appendAlphaBand(fromCapture,raster.alphaBandUpper)&&appendAlphaBand(fromRefresh,prepared.alphaBandUpper));
    assert(fromRefresh.stages[2].constant[3]==200&&!std::memcmp(&fromRefresh,&fromCapture,sizeof(fromCapture)));
}
// The sampling decision of each unit (worldMips) is kept and compared: the
// record key's trimmed BP part hashes (BP 0x06, BP 0x10) = (0x00042f, 0) and
// (0x39a869, 1) alike, and the second is an indirect command on stage 0,
// where bindGxTexture reads the base level only (maxLevel 3 -> 0).
void mipChecks(){
    CommandRegisters r{};
    auto set=[](CommandRegisters& bank,unsigned reg,std::uint32_t value){bank.bp[reg]=value;bank.bpValid.set(reg);};
    r.xf[0x1026]=0;r.xfValid.set(0x1026);
    set(r,0x00,0);set(r,0x06,0x00042f);set(r,0x10,0);
    set(r,0xf3,0x3f0000); // always passes: threshold 0
    set(r,0x40,0x17);set(r,0x41,0);
    r.xf[0x1040]=5u<<7;r.xfValid.set(0x1040);r.xf[0x1050]=61;r.xfValid.set(0x1050);
    PicaMaterialPlan material{};material.textureCount=1;material.textures[0].coordinate=0;
    const auto kept=linkpica::mipUses(r,material,1);
    assert(kept[0]&1u&&kept[1]==0&&kept[2]==0);
    assert(linkpica::mipUses(r,material,1)==kept);
    {auto changed=r;set(changed,0x06,0x39a869);set(changed,0x10,1);assert(linkpica::mipUses(changed,material,1)!=kept);}
    {auto changed=r;set(changed,0xf3,0x3e0080);assert(linkpica::mipUses(changed,material,1)!=kept);}  // alpha >= 128
    {auto changed=r;changed.xf[0x1050]=60;assert(linkpica::mipUses(changed,material,1)!=kept);}       // a post matrix
    {auto changed=r;changed.xf[0x1026]=1;assert(linkpica::mipUses(changed,material,1)!=kept);}        // orthographic
    // Units past the material's own hold nothing.
    assert(linkpica::mipUses(r,material,0)==linkpica::MipUses{});
}
void konstChecks(std::mt19937& rng){
    PicaMaterialPlan m{};m.stageCount=3;
    for(unsigned s=0;s<6;++s)for(auto& c:m.stages[s].constant)c=std::uint8_t(rng());
    for(auto& c:m.bufferConstant)c=std::uint8_t(rng());
    const auto values=linkpica::konstValues(m);
    for(unsigned s=0;s<3;++s)assert(values[s]==packColor(m.stages[s].constant));
    for(unsigned s=3;s<6;++s)assert(values[s]==0);
    assert(values[6]==packColor(m.bufferConstant));
    unsigned noise;
    const auto state=statePrefix(rng,m,noise);
    linkpica::KonstPlaces places;
    assert(linkpica::findKonstPlaces(state,places));
    for(unsigned n=0;n<7;++n)assert(places.at[n]>=0);
    for(unsigned s=0;s<3;++s)assert(state[places.at[s]]==values[s]);
    for(unsigned s=3;s<6;++s)assert(state[places.at[s]]==0xffffffffu);
    assert(state[places.at[6]]==values[6]);
    // New colours, same structure: patched words are the words emitted with them.
    PicaMaterialPlan other=m;for(unsigned s=0;s<3;++s)for(auto& c:other.stages[s].constant)c=std::uint8_t(rng());
    for(auto& c:other.bufferConstant)c=std::uint8_t(rng());
    auto patched=state;assert(linkpica::patchKonst(patched.data(),places,linkpica::konstValues(other),other.stageCount));
    std::mt19937 again=rng;(void)again;
    unsigned ignored;std::mt19937 same(7);std::mt19937 same2(7);
    auto a=statePrefix(same,other,ignored);auto b=statePrefix(same2,m,ignored);
    auto c=b;linkpica::KonstPlaces placesB;assert(linkpica::findKonstPlaces(b,placesB));
    assert(linkpica::patchKonst(c.data(),placesB,linkpica::konstValues(other),other.stageCount));
    assert(c==a);
    // A colour register written twice, or through a byte mask: refused.
    Emitter twice;twice.write(0x0c3,1);twice.write(0x0c3,2);assert(!linkpica::findKonstPlaces(twice.words,places));
    Emitter masked;masked.masked(0x0fd,0x7,1);assert(!linkpica::findKonstPlaces(masked.words,places));
    // A command cut short or a word left over is refused; a missing buffer
    // colour cannot be patched.
    assert(!linkpica::findKonstPlaces(std::span(state).first(state.size()-1),places));
    {auto orphan=state;orphan.push_back(0x0c3);assert(!linkpica::findKonstPlaces(orphan,places));}
    linkpica::KonstPlaces none;assert(!linkpica::patchKonst(patched.data(),none,values,1));
}
void texgenChecks(std::mt19937& rng){
    CommandRegisters r{};
    for(unsigned at=0;at<0x100;++at)setf(r,at,float(rng()%1000)/7.f);
    for(unsigned at=0x500;at<0x600;++at)setf(r,at,float(rng()%1000)/9.f);
    r.matrixIndex[0]=0|(30u<<6)|(60u<<12)|(33u<<18)|(3u<<24);r.matrixIndexValid.set(0);
    r.matrixIndex[1]=36|(60u<<6);r.matrixIndexValid.set(1);
    for(unsigned c=0;c<8;++c){r.xf[0x1040+c]=5u<<7;r.xfValid.set(0x1040+c);r.xf[0x1050+c]=c==2?3u:61u;r.xfValid.set(0x1050+c);}
    linkpica::TexgenInputs plan;
    // Coordinates 0 (matrix 30), 1 (identity), 2 (matrix 33, post 3), 4 (matrix 36).
    assert(linkpica::planTexgenInputs(r,0x17,plan));
    std::vector<std::uint32_t> kept(linkpica::texgenWords(plan));linkpica::takeTexgenInputs(r,plan,kept.data());
    assert(linkpica::sameTexgenInputs(r,plan,kept.data()));
    // The two rows a 2x4 texgen reads, its post matrix's two rows, the texgen words.
    for(const unsigned at:{120u,127u,132u,139u,0x50cu,0x513u,0x1040u,0x1052u,144u,151u}){
        auto changed=r;changed.xf[at]^=1;
        if(linkpica::sameTexgenInputs(changed,plan,kept.data())){std::fprintf(stderr,"texgen word %x not seen\n",at);assert(false);}
        changed=r;changed.xfValid.reset(at);assert(!linkpica::sameTexgenInputs(changed,plan,kept.data()));
    }
    // The report's kind of change: what moved first.
    {using linkpica::TexgenChange;
     assert(linkpica::texgenChange(r,plan,kept.data())==linkpica::changedNothing);
     auto changed=r;changed.xf[121]^=1;assert(linkpica::texgenChange(changed,plan,kept.data())==linkpica::changedMatrix);
     changed=r;changed.xf[0x50d]^=1;assert(linkpica::texgenChange(changed,plan,kept.data())==linkpica::changedPost);
     changed=r;changed.xf[0x1052]^=1;assert(linkpica::texgenChange(changed,plan,kept.data())==linkpica::changedWords);
     changed=r;changed.xfValid.reset(0x1052);assert(linkpica::texgenChange(changed,plan,kept.data())==linkpica::changedValidity);}
    // The third row of a texture matrix and other matrices are not read.
    for(const unsigned at:{128u,131u,140u,152u,0u,30u,0x500u,0x514u}){auto changed=r;changed.xf[at]^=1;assert(linkpica::sameTexgenInputs(changed,plan,kept.data()));}
    // A position matrix slot, an odd slot, an odd post matrix, a missing selector: refused.
    auto bad=r;bad.matrixIndex[0]=(bad.matrixIndex[0]&~(63u<<6))|(3u<<6);assert(!linkpica::planTexgenInputs(bad,1,plan));
    bad=r;bad.matrixIndex[0]=(bad.matrixIndex[0]&~(63u<<6))|(31u<<6);assert(!linkpica::planTexgenInputs(bad,1,plan));
    bad=r;bad.xf[0x1050]=4;assert(!linkpica::planTexgenInputs(bad,1,plan));
    bad=r;bad.matrixIndexValid.reset(1);assert(!linkpica::planTexgenInputs(bad,0x10,plan));
}
void storeChecks(){
    std::vector<linkpica::Prepared> entries(4);std::vector<std::uint32_t> pool(1000);
    linkpica::Store store;store.attach(entries.data(),4,pool.data(),1000);
    int listA=0,listB=0,listC=0,listD=0,listE=0;
    std::uint32_t wordA=0,wordB=0;
    assert(!store.find(0,&listA,64,1));
    auto* a=store.claim(wordA,&listA,64,1,10);assert(a&&store.reserve(*a,300));wordA=store.wordOf(*a);a->valid=true;
    assert(store.find(wordA,&listA,64,1)==a&&!store.find(wordA,&listA,64,2)&&!store.find(wordA,&listA,65,1)&&!store.find(wordA,&listB,64,1));
    // Its own slot again (a capture made again): the same slot, same serial.
    assert(store.claim(wordA,&listA,64,1,11)==a&&store.wordOf(*a)==wordA);
    // The same list for another tape's shape (its word is 0): another slot.
    auto* b=store.claim(wordB,&listA,64,1,11);assert(b&&b!=a);assert(store.reserve(*b,300));wordB=store.wordOf(*b);
    assert(store.find(wordA,&listA,64,1)==a&&store.find(wordB,&listA,64,1)==b);
    auto* c=store.claim(0,&listC,8,1,12);auto* d=store.claim(0,&listD,8,1,12);assert(c&&d);
    // Full: the slot used longest ago that is not in this picture, with a new serial.
    a->lastPicture=10;b->lastPicture=13;c->lastPicture=13;d->lastPicture=13;
    auto* e=store.claim(0,&listE,8,1,13);assert(e==a&&store.stats.evictions==1);
    assert(!store.find(wordA,&listA,64,1)); // the old word no longer answers
    a->lastPicture=13;
    assert(!store.claim(0,&listA,8,9,13)); // every slot drawn in this picture
    // A refusal never takes another shape's slot.
    {auto& old=entries[3];const auto picture=old.lastPicture;old.lastPicture=1;
     assert(!store.claim(0,&listA,8,9,13,false));old.lastPicture=picture;}
    // A tape made again: its shape (word 0) takes back the slot of the same
    // list it left two pictures ago, not a free or another shape's slot.
    {const auto evictions=store.stats.evictions;
     b->lastPicture=11;
     auto* again=store.claim(0,&listA,64,1,13);assert(again==b&&store.stats.orphans==1&&store.stats.evictions==evictions);
     again->lastPicture=13;
     // Drawn in the picture before: another tape's live shape keeps it.
     again->lastPicture=12;(void)store.claim(0,&listA,64,1,13);assert(store.stats.orphans==1);}
    // Words, in steps of 64: 320+320 kept; 512 more do not fit: the pool is
    // emptied first (every prepared draw goes).
    assert(store.used()==640);
    assert(store.reserve(*c,500)&&store.stats.clears==1&&store.used()==512&&store.kept()==0);
    assert(!store.reserve(*d,1001));
    std::fill(store.words(*c),store.words(*c)+500,7u);
    // A capture made again that fits the slot's room stays in place.
    const auto recycles=store.stats.recycles;
    assert(store.reserve(*c,400)&&store.stats.recycles==recycles+1&&store.used()==512&&store.words(*c)==pool.data());
}
// The rest rule: three misses in a row (no native draw between them) rest
// the shape for restPictures and arm no capture; a structural refusal rests
// it for restStructural at once; across the wrap of the picture counter.
void restChecks(){
    using linkpica::Refusal;
    const std::uint32_t at=0xfffffff0u;
    // A slot claimed in picture `at` does not rest.
    std::vector<linkpica::Prepared> entries(2);std::vector<std::uint32_t> pool(64);
    linkpica::Store store;store.attach(entries.data(),2,pool.data(),64);
    int list=0;
    linkpica::Prepared& p=*store.claim(0,&list,8,1,at);
    assert(!linkpica::resting(p,at)&&!linkpica::resting(p,at+20));
    assert(linkpica::noteMiss(&p,at,true)&&linkpica::noteMiss(&p,at+1,true));
    linkpica::noteDrawn(p);
    assert(linkpica::noteMiss(&p,at+2,true)&&linkpica::noteMiss(&p,at+3,true)&&!linkpica::resting(p,at+3));
    assert(!linkpica::noteMiss(&p,at+4,true));
    assert(linkpica::resting(p,at+5)&&linkpica::resting(p,at+4+linkpica::restPictures-1)&&!linkpica::resting(p,at+4+linkpica::restPictures));
    // After the rest the count starts again; a miss that asks no capture gets none.
    assert(!linkpica::noteMiss(&p,at+40,false)&&linkpica::noteMiss(&p,at+41,true)&&!linkpica::resting(p,at+41));
    // No slot yet: a capture, nothing counted.
    assert(linkpica::noteMiss(nullptr,at,true)&&!linkpica::noteMiss(nullptr,at,false));
    for(unsigned why=0;why<unsigned(Refusal::count);++why){
        linkpica::Prepared q{};q.missStreak=2;q.restUntil=at;
        const bool structural=Refusal(why)!=Refusal::span&&Refusal(why)!=Refusal::pool&&Refusal(why)!=Refusal::path&&
            Refusal(why)!=Refusal::passing&&Refusal(why)!=Refusal::units&&Refusal(why)!=Refusal::culled;
        assert(linkpica::structural(Refusal(why))==structural);
        linkpica::noteRefusal(q,Refusal(why),at);
        if(structural)assert(q.missStreak==0&&linkpica::resting(q,at+linkpica::restStructural-1)&&!linkpica::resting(q,at+linkpica::restStructural));
        else assert(q.missStreak==2&&!linkpica::resting(q,at+1));
    }
}
void reportChecks(){
    std::vector<linkpica::Prepared> entries(128);std::vector<std::uint32_t> pool(96*1024);
    linkpica::Store store;store.attach(entries.data(),128,pool.data(),std::uint32_t(pool.size()));
    linkpica::Statistics s{};
    auto fill=[](std::uint64_t& v){v=~0ull;};
    fill(s.seen);fill(s.drawn);fill(s.culled);fill(s.captures);fill(s.recaptures);fill(s.wordsCopied);fill(s.rowsMade);fill(s.fogMade);
    fill(s.konstPlanned);fill(s.checked);fill(s.equal);fill(s.different);fill(s.verifySkipped);fill(s.recycles);fill(s.evictions);fill(s.clears);
    fill(s.surprises);fill(s.textureProofs);fill(s.orphans);
    fill(s.equalDrawn);fill(s.equalCulled);fill(s.equalRuns);fill(s.differentWords);fill(s.differentCull);
    fill(s.skinSeen);fill(s.skinDrawn);fill(s.equalSkinned);
    for(auto& m:s.misses)fill(m);
    for(auto& f:s.refusals)fill(f);
    char line[253];
    for(unsigned n=0;n<linkpica::reportLines;++n){
        const int length=linkpica::formatReport(line,sizeof(line),n,linkpica::Mode::verify,s,store,1.0,
                                                 linkpica::Timing{{12345.6,99999.9,1e9},{~0ull,~0ull,~0ull}});
        if(length<=0||length>=253||std::strlen(line)>=253)std::fprintf(stderr,"report line %u: %d characters\n",n,length);
        assert(length>0&&length<253&&std::strlen(line)<253);
    }
    s={};s.seen=61*300;s.drawn=58*300;s.culled=3*300;s.misses[0]=12;s.captures=61;
    for(unsigned n=0;n<linkpica::reportLines;++n){
        const int length=linkpica::formatReport(line,sizeof(line),n,linkpica::Mode::on,s,store,300,linkpica::Timing{{9.5,1.2,3.4},{580,30,1}});
        assert(length>0&&length<200);
    }
    // The verdict: any difference, else a nonempty equal compare.
    s={};assert(!std::strcmp(linkpica::verifyVerdict(s),"NO COVERAGE"));
    s.equal=s.equalCulled=5;assert(!std::strcmp(linkpica::verifyVerdict(s),"NO COVERAGE"));
    s.equal=6;s.equalDrawn=1;s.checked=6;assert(!std::strcmp(linkpica::verifyVerdict(s),"PASS"));
    // Compares asked for but not made: nine in ten made still passes, fewer is partial.
    s.verifySkipped=1;s.checked=9;assert(!std::strcmp(linkpica::verifyVerdict(s),"PASS"));
    s.verifySkipped=2;s.checked=9;assert(!std::strcmp(linkpica::verifyVerdict(s),"PARTIAL"));
    s.different=s.differentCull=1;assert(!std::strcmp(linkpica::verifyVerdict(s),"DIFFERENT"));
    assert(linkpica::formatReport(line,sizeof(line),5,linkpica::Mode::verify,s,store,300,{})>0&&std::strstr(line,"verify DIFFERENT"));
}
// Host benchmark (argument "bench"): per draw, today's lean planner and the
// emission model against the native draw (checks, model and fog rows made
// again, palette, copy, patch, indexed draw). The texture binds, record
// lookups and Citro3D's group emission today's path also pays are left out,
// so today's real cost on the console is higher.
struct BenchCase {CommandRegisters r;Shape s;Kept k;std::vector<std::uint32_t> state;std::array<std::uint32_t,7> konst;};
std::vector<BenchCase> benchCases;
}
int main(int argc,char** argv){
    std::mt19937 rng(20261206);
    auto chance=[&](unsigned percent){return rng()%100<percent;};
    auto uni=[&](float a,float b){return std::uniform_real_distribution<float>(a,b)(rng);};
    choiceChecks();kickChecks();textureChecks();mipChecks();konstChecks(rng);texgenChecks(rng);storeChecks();restChecks();reportChecks();
    benchCases.reserve(256);
    unsigned cases=0,captured=0,selfChecks=0,matrixHits=0,perturbed=0,perturbedHits=0,perturbedRefused=0,wordsChanged=0,konstHits=0;
    unsigned colorCacheChecks=0,refusedToday=0,hitsChanged=0;
    // Skinned shapes: captured, entry counts and palette forms seen (bit 0 no
    // header, 1 row 35, 2 row 51), with a folded origin, matrix-only replays
    // hit, perturbed skin words and the hits among all their perturbations,
    // wrong skin rows caught by the verify compare.
    unsigned skinCaptured=0,skinEntriesSeen=0,skinFormsSeen=0,skinFolded=0,skinMatrixHits=0,skinPerturbed=0,skinPerturbedHits=0,skinWrongCaught=0;
    bool oneEntryChecked=false; // the skin sequence checks ran on a one-entry list too (rows 3-5 from the first matrix)
    skinHeaders[0].paletteBase=std::uint8_t(skin::paletteRow);skinHeaders[1].paletteBase=std::uint8_t(skin::eightLightRow);
    std::array<unsigned,unsigned(linkpica::Miss::count)+1> missWhy{};
    static RigidVertexPlan recorded,today;
    for(unsigned iteration=0;iteration<4000;++iteration){
        rigidConstantFogRamp=chance(80);
        CommandRegisters r{};
        for(unsigned i=0;i<6;++i)setf(r,0x101a+i,std::array{160.f,-120.f,0.f,502.f,462.f,16777215.f}[i]+(i<2?uni(-20,20):0));
        for(unsigned i=0;i<6;++i)setf(r,0x1020+i,std::array{1.2f,0.f,1.6f,0.f,-1.0001f,-0.20001f}[i]*uni(.8f,1.25f));
        r.xf[0x1026]=0;r.xfValid.set(0x1026);
        // A merged skin list in three cases of ten: 1-17 entries from row 35
        // (four lights), or 1-12 from row 51 (a list with unused texture
        // selectors), its header or none (row 35 then).
        const bool skinned=chance(30);
        const skin::MergedHeader* header=nullptr;unsigned entries=0;
        static std::uint32_t skinGeneration=skin::generationBit;
        if(skinned){
            const unsigned form=rng()%3;
            header=form==0?nullptr:form==1?&skinHeaders[0]:&skinHeaders[1];
            const unsigned base=header?header->paletteBase:skin::paletteRow;
            entries=1+rng()%(base==skin::paletteRow?17u:12u);
            ++skinGeneration;
            r.xf[skin::xfHeader]=(skin::headerMagic<<16)|entries;r.xfValid.set(skin::xfHeader);
            r.xf[skin::xfList]=skinGeneration;r.xfValid.set(skin::xfList);
        }
        auto matrices=[&](CommandRegisters& bank){
            for(unsigned m=0;m<12;m+=3){
                const std::array<float,12> position{uni(.5f,1),uni(-.2f,.2f),uni(-.3f,.3f),uni(-500,500),uni(-.2f,.2f),uni(.5f,1),uni(-.2f,.2f),uni(-50,50),
                                                    uni(-.3f,.3f),uni(-.2f,.2f),uni(.5f,1),uni(-2000,-20)};
                for(unsigned k=0;k<12;++k)setf(bank,4*m+k,position[k]);
                const float scale=(m%2)?1.25f:.75f;
                for(unsigned k=0;k<9;++k)setf(bank,0x400+3*m+k,position[k/3*4+k%3]*scale);
            }
            // The skin palette the game thread wrote for this draw (3x4 position rows).
            for(unsigned k=0;k<entries;++k){
                const std::array<float,12> position{uni(.5f,1),uni(-.2f,.2f),uni(-.3f,.3f),uni(-500,500),uni(-.2f,.2f),uni(.5f,1),uni(-.2f,.2f),uni(-50,50),
                                                    uni(-.3f,.3f),uni(-.2f,.2f),uni(.5f,1),uni(-2000,-20)};
                for(unsigned i=0;i<12;++i)setf(bank,skin::xfMatrices+12*k+i,position[i]);
            }
        };
        matrices(r);
        for(unsigned at=4*30;at<4*42;++at)setf(r,at,uni(-.6f,.6f));
        for(unsigned at=0x500;at<0x500+4*12;++at)setf(r,at,uni(-1,1));
        const unsigned units=1+rng()%3;
        r.xf[0x103f]=units+1;r.xfValid.set(0x103f);
        std::array<unsigned,4> selected{};
        for(unsigned c=0;c<4;++c){
            static constexpr unsigned rows[]{5,6,5,6,1};
            const unsigned row=rows[rng()%5];const u32 form=row<=4;
            r.xf[0x1040+c]=(row<<7)|(form<<2);r.xfValid.set(0x1040+c);
            static constexpr unsigned posts[]{61,61,0,3,6};
            r.xf[0x1050+c]=posts[rng()%5];r.xfValid.set(0x1050+c);
            static constexpr unsigned slots[]{60,60,30,33,36,39};
            selected[c]=slots[rng()%6];
        }
        Shape s;
        s.first.present=(1u<<GX_VA_POS)|(1u<<GX_VA_NRM)|(1u<<GX_VA_TEX0)|(1u<<GX_VA_TEX1);s.first.normalCount=1;
        r.matrixIndex[0]=0|(selected[0]<<6)|(selected[1]<<12)|(selected[2]<<18)|(selected[3]<<24);r.matrixIndexValid.set(0);
        r.matrixIndex[1]=60|(60u<<6)|(60u<<12)|(60u<<18);r.matrixIndexValid.set(1);
        s.units=units;s.material.textureCount=std::uint8_t(units);
        for(unsigned u=0;u<units;++u)s.material.textures[u]={std::uint8_t(u),std::uint8_t(rng()%4)};
        for(unsigned i=0;i<8;++i){
            const unsigned at=0x600+16*i;
            r.xf[at+3]=u32(rng())|0x01010100u;r.xfValid.set(at+3);
            for(unsigned k=4;k<16;++k){if(k>=10&&k<13)setf(r,at+k,uni(-200,200));else if(k>=7&&k<10)setf(r,at+k,k==7?uni(.5f,2):uni(0,.05f));else setf(r,at+k,uni(-1,1.5f));}
            for(unsigned k=0;k<3;++k){r.xf[at+k]=u32(rng());r.xfValid.set(at+k);}
        }
        r.xf[0x1009]=1;r.xfValid.set(0x1009);
        for(unsigned reg:{0x100au,0x100bu,0x100cu,0x100du}){r.xf[reg]=u32(rng());r.xfValid.set(reg);}
        const bool lit=chance(70);
        // A skin palette from row 35 leaves room for four lights.
        const u32 mask=lit?(skinned&&(!header||header->paletteBase==skin::paletteRow)?rng()%15+1:rng()%255+1):0;
        const u32 control=(lit?2u:0u)|((mask&15)<<2)|((mask>>4)<<11)|(2u<<7)|(3u<<9)|(chance(30)?1u:0u);
        // The alpha channel: unlit, or reading the vertex alpha.
        const u32 alphaControl=chance(30)?1u:0u;
        for(unsigned reg:{0x100eu,0x100fu,0x1010u,0x1011u}){r.xf[reg]=reg==0x100e?control:reg==0x1010?alphaControl:0;r.xfValid.set(reg);}
        // Combiner: reads the rasterized colour (and, sometimes, its alpha).
        auto& cm=s.colorMaterial;
        cm.stageCount=std::uint8_t(1+rng()%3);
        for(unsigned st=0;st<cm.stageCount;++st){
            cm.stages[st].rgb.function=MaterialFunction::modulate;
            cm.stages[st].rgb.inputs[0]={st?MaterialSource::previous:MaterialSource::primary,MaterialOperand::color};
            cm.stages[st].rgb.inputs[1]={MaterialSource::texture0,MaterialOperand::color};
            cm.stages[st].alpha.function=MaterialFunction::replace;
            cm.stages[st].alpha.inputs[0]={chance(30)?MaterialSource::primary:MaterialSource::texture0,MaterialOperand::alpha};
            for(auto& c:cm.stages[st].constant)c=std::uint8_t(rng());
        }
        for(auto& c:cm.bufferConstant)c=std::uint8_t(rng());
        cm.textureCount=std::uint8_t(units);cm.textures=s.material.textures;
        s.material.stageCount=cm.stageCount;s.material.stages=cm.stages;s.material.bufferConstant=cm.bufferConstant;
        if(chance(50)){
            const unsigned function=chance(60)?2:4;
            r.bp[0xf1]=(function<<21)|(std::bit_cast<u32>(uni(0,.2f))>>12);
            r.bp[0xee]=std::bit_cast<u32>(uni(.5f,2))>>12;r.bp[0xef]=0x400000+rng()%0x100000;r.bp[0xf0]=rng()%4;r.bp[0xf2]=u32(rng())&0xffffff;
            r.bp[0xe8]=chance(30)?1024u|(rng()%1024):0u;for(unsigned reg=0xe9;reg<0xee;++reg)r.bp[reg]=u32(rng())&0xffffff;
            for(unsigned reg=0xe8;reg<=0xf2;++reg)r.bpValid.set(reg);
        }else{r.bp[0xf1]=0;r.bpValid.set(0xf1);}
        for(auto& sc:s.scales)sc={uni(.1f,1),uni(.1f,1)};
        s.primaryAlpha=chance(15);s.primaryRed=!s.primaryAlpha&&chance(15);s.compact=chance(40);s.extra=rng()%4;
        // A merged record: compact, no slot order (its offsets are all -1).
        if(skinned){s.compact=true;s.extra=0;s.skinEntries=entries;s.generation=skinGeneration;s.header=header;}
        s.origin={chance(50)?0.f:256.f*float(rng()%8),0,chance(50)?0.f:-512.f};
        s.normalScale=std::ldexp(1.f,-14);s.tex0=std::ldexp(1.f,-int(rng()%11));s.tex1=std::ldexp(1.f,-8);
        {VertexFogPlan fog;if(!planVertexFog(r,fog))continue;s.fogEnabled=fog.enabled;}
        // Garbage in the reused plan: today's planner must not depend on it.
        for(auto& row:recorded.uniforms)for(auto& v:row)v=std::bit_cast<float>(u32(rng()));
        RasterColorPlan color1;
        if(!todaysPlan(r,s,recorded,&color1))continue;
        ++cases;
        // ---- the capture (keepLinkCapture) ----
        unsigned noise;
        const auto state=statePrefix(rng,s.material,noise);
        const std::uint32_t address=0x80000000u|(2u*(rng()%4096)),count=3u*(1+rng()%500);
        const auto words=emitCapture(recorded,state,address,count);
        unsigned kicks=0;
        const int kick=linkpica::splitCapture(words,kicks);
        assert(kick>0&&kicks==1&&unsigned(kick)+pica_indexed::count==words.size());
        assert(linkpica::kickAddress(words,unsigned(kick),0)==address&&linkpica::kickCount(words,unsigned(kick),0)==count);
        Kept k;k.words.assign(words.begin(),words.begin()+kick);k.address=address;k.count=count;
        auto& p=k.p;
        assert(blocks::findUniformWords(k.words,p.layout));p.uniformBase=0;
        p.palette=paletteOf(recorded,s);
        for(auto& row:nativePlan.uniforms)for(auto& v:row)v=std::bit_cast<float>(u32(rng()));
        nativePlan.skinEntries=0;
        p.skinEntries=std::uint8_t(s.skinEntries);p.generation=s.generation;
        if(skinned){
            unsigned why=9;
            if(!linkpica::placeSkinPalette(r,s.position(r),p.palette,s.generation,s.header,s.skinEntries,nativePlan,&why)){
                std::fprintf(stderr,"case %u: the skin palette today placed is refused (%u)\n",iteration,why);assert(false);
            }
            assert(nativePlan.skinEntries==recorded.skinEntries&&nativePlan.skinPaletteBase==recorded.skinPaletteBase);
        }else assert(blocks::placePalette(r,s.position(r),p.palette,nativePlan));
        p.paletteRows=blocks::paletteRows(nativePlan);
        assert(p.paletteRows==blocks::paletteRows(recorded));
        // The model and fog rows made the native way from this bank.
        p.required=color1.required;
        VertexTransformPlan transform;assert(planVertexTransform(r,0,transform,nullptr));
        RasterColorPlan color;assert(planRasterColorChannel(r,0,p.required,color,nullptr,false));
        linkpica::ModelRows model;
        assert(linkpica::makeModelRows(color,transform.clipProjection(),features::on(features::Id::litAlpha),nativeScratch,model));
        VertexFogPlan fog;assert(planVertexFog(r,fog)&&fog.enabled==s.fogEnabled);
        linkpica::FogRows fogRows;
        assert(linkpica::makeFogRows(fog,s.primaryAlpha,s.primaryRed,fog.enabled&&!s.primaryAlpha&&!s.primaryRed,s.width,rigidConstantFogRamp,fogRows));
        std::copy_n(recorded.uniforms.begin()+11,8,p.fixedRows.begin());
        linkpica::placeRows(nativePlan,model,fogRows,p.fixedRows);
        p.rows=linkpica::drawRows(nativePlan);
        assert(p.rows==linkpica::drawRows(recorded));
        assert(blocks::rowsCovered(p.layout,0,p.rows));
        for(unsigned row=0;row<p.rows.firstEnd;++row)
            if(!sameRow(nativePlan.uniforms[row],recorded.uniforms[row])){
                std::fprintf(stderr,"case %u: capture self-check: row %u native (%a %a %a %a) today (%a %a %a %a) lit %u required %u litAlpha %d\n",iteration,row,
                    nativePlan.uniforms[row][0],nativePlan.uniforms[row][1],nativePlan.uniforms[row][2],nativePlan.uniforms[row][3],
                    recorded.uniforms[row][0],recorded.uniforms[row][1],recorded.uniforms[row][2],recorded.uniforms[row][3],
                    unsigned(color.lit),unsigned(color.required),int(recorded.litAlpha));
                assert(false);
            }
        assert(sameRow(nativePlan.uniforms[93],recorded.uniforms[93]));
        ++selfChecks;
        p.color=model.shape;p.lights=std::uint8_t(model.lightCount);
        p.fogEnabled=s.fogEnabled;p.fogPrimaryAlpha=s.primaryAlpha;p.fogPrimaryRed=s.primaryRed;
        p.fogUnit=s.fogEnabled&&!s.primaryAlpha&&!s.primaryRed;
        if(!linkpica::planTexgenInputs(r,s.coordinates(),p.texgen))continue;
        k.texgen.resize(linkpica::texgenWords(p.texgen));linkpica::takeTexgenInputs(r,p.texgen,k.texgen.data());
        p.matrixIndex=r.matrixIndex;p.matrixIndexValid=std::uint32_t(r.matrixIndexValid[0])|(std::uint32_t(r.matrixIndexValid[1])<<1);
        p.mipUses=linkpica::mipUses(r,p.material,p.originalTextures);p.colors=linkpica::liveColors(r);
        static const int todaysRecord=0;p.record=&todaysRecord; // today's record of the shape (nativeFind's answer)
        assert(linkpica::findKonstPlaces(k.words,p.konst));
        const auto konst1=linkpica::konstValues(s.material);
        for(unsigned st=0;st<s.material.stageCount;++st)assert(p.konst.at[st]>=0&&k.words[p.konst.at[st]]==konst1[st]);
        assert(p.konst.at[6]>=0&&k.words[p.konst.at[6]]==konst1[6]);
        p.konstPatchable=true;p.material=s.material;p.colorMaterial=s.colorMaterial;
        p.stateWords=std::uint32_t(k.words.size());
        k.all=k.words;k.all.insert(k.all.end(),k.texgen.begin(),k.texgen.end());
        ++captured;
        if(captured==1){sequenceChecks(r,s,k,konst1);keyChecks(r);}
        if(skinned){
            ++skinCaptured;skinEntriesSeen|=1u<<s.skinEntries;skinFormsSeen|=1u<<(header?header->paletteBase==skin::paletteRow?1:2:0);
            if(s.origin!=std::array<float,3>{})++skinFolded;
            if(skinCaptured==1||(s.skinEntries==1&&!oneEntryChecked)){skinSequenceChecks(r,s,k,konst1);oneEntryChecked|=s.skinEntries==1;}
            // Verify catches a wrong skin row: the native words of this bank
            // against today's words for a bank whose skin palette differs in
            // one word (any entry) are different.
            const unsigned entry=rng()%s.skinEntries;
            CommandRegisters other=r;setf(other,skin::xfMatrices+12*entry+rng()%12,uni(-3,3));
            std::vector<std::uint32_t> native;assert(nativeDraw(r,s,k,konst1,native));
            assert(todaysPlan(other,s,today));
            const auto wrong=emitCapture(today,state,address,count);
            assert(linkpica::compareVerify(native,false,true,wrong,false)==linkpica::Verdict::different);
            assert(linkpica::compareVerify(native,false,true,words,false)==linkpica::Verdict::equal);
            ++skinWrongCaught;
        }
        // The capture's own bank: the native words are the captured ones.
        {std::vector<std::uint32_t> out;assert(nativeDraw(r,s,k,konst1,out));assert(out==words);}
        linkpica::ColorInputs inputs;linkpica::takeColorInputs(r,inputs);
        if(benchCases.size()<256)benchCases.push_back({r,s,k,state,konst1});
        // A replay on `bank` with the TEV colours of `material`.
        auto replay=[&](const CommandRegisters& bank,const PicaMaterialPlan& material,bool& hit){
            hit=false;
            const auto konst=linkpica::konstValues(material);
            std::vector<std::uint32_t> native;linkpica::Miss why{};
            if(!nativeDraw(bank,s,k,konst,native,&why)){++missWhy[unsigned(why)];return;}
            hit=true;
            if(!todaysPlan(bank,s,today)||today.matrixOffsets!=recorded.matrixOffsets||today.normalOffsets!=recorded.normalOffsets){
                std::fprintf(stderr,"case %u: a native hit where today's path refuses (step %u) or lays the palette out differently\n",iteration,todaysStep);
                ++refusedToday;assert(false);
            }
            unsigned ignored;std::mt19937 same(iteration);
            auto todayState=state;
            {Emitter e;const auto other=statePrefix(same,material,ignored);(void)other;}
            // Today's prefix with this material's colours (the rest of the state is the record's).
            linkpica::KonstPlaces places;assert(linkpica::findKonstPlaces(todayState,places));
            assert(linkpica::patchKonst(todayState.data(),places,konst,material.stageCount));
            const auto expected=emitCapture(today,todayState,address,count);
            if(native!=expected){
                const auto at=firstDifference(native,expected);
                const auto place=blocks::describeWord(expected,at);
                std::fprintf(stderr,"case %u: native words differ from today's at %u of %zu (register %03x row %d): %08x/%08x\n",iteration,at,expected.size(),
                             unsigned(place.reg),int(place.row),at<native.size()?native[at]:0,at<expected.size()?expected[at]:0);
                assert(false);
            }
            // A hit whose words are not the captured ones: rows made again.
            hitsChanged+=expected!=words;
            // Equal colour inputs (the model-row cache key) give equal model rows.
            if(linkpica::sameColorInputs(bank,inputs)){
                RasterColorPlan c2;VertexTransformPlan t2;linkpica::ModelRows m2;
                assert(planVertexTransform(bank,0,t2,nullptr)&&planRasterColorChannel(bank,0,p.required,c2,nullptr,false));
                if(t2.clipProjection()==transform.clipProjection()&&
                   linkpica::makeModelRows(c2,t2.clipProjection(),features::on(features::Id::litAlpha),nativeScratch,m2)){
                    assert(!std::memcmp(m2.lights.data(),model.lights.data(),sizeof(m2.lights))&&sameRow(m2.ambient,model.ambient)&&
                           sameRow(m2.material,model.material)&&m2.lightCount==model.lightCount&&m2.shape==model.shape);
                    ++colorCacheChecks;
                }
            }
        };
        // Matrix-only changes (the player moved): always a hit.
        for(unsigned n=0;n<3;++n){
            CommandRegisters moved=r;matrices(moved);
            bool hit;replay(moved,s.material,hit);
            if(todaysPlan(moved,s,today)&&today.matrixOffsets==recorded.matrixOffsets&&today.normalOffsets==recorded.normalOffsets){
                if(!hit){std::fprintf(stderr,"case %u: a matrix-only change missed\n",iteration);assert(false);}
                ++matrixHits;skinMatrixHits+=skinned;
            }
        }
        // New TEV colours (an animated material): patched, a hit.
        {
            auto material=s.material;
            for(unsigned st=0;st<material.stageCount;++st)for(auto& c:material.stages[st].constant)c=std::uint8_t(rng());
            for(auto& c:material.bufferConstant)c=std::uint8_t(rng());
            bool hit;replay(r,material,hit);assert(hit);++konstHits;
        }
        // One changed word anywhere today's rows read outside the record key
        // (nativeStateKey: a change of a key word is another record).
        static constexpr std::array<std::pair<unsigned,unsigned>,6> xfAreas{{{0,0x100},{0x400,0x460},{0x500,0x600},{0x600,0x680},{0x100a,0x100e},{0x101a,0x1026}}};
        for(unsigned n=0;n<24;++n){
            CommandRegisters bank=r;
            if(skinned&&chance(30)){
                // The skin palette words: the header, the list, the entries.
                const unsigned at=skin::xfHeader+rng()%(skin::xfMatrices+12*s.skinEntries-skin::xfHeader);
                if(chance(5))bank.xfValid.reset(at);
                else if(at>=skin::xfMatrices&&chance(50))setf(bank,at,std::bit_cast<float>(bank.xf[at])*uni(.5f,1.5f)+uni(-1,1));
                else{bank.xf[at]^=1u<<(rng()%32);bank.xfValid.set(at);}
                ++skinPerturbed;
            }else if(chance(15)){
                const unsigned reg=0xe8+rng()%11;
                // BP 0xf1 bits 20-23 (fog type, projection kind) are key words.
                bank.bp[reg]^=1u<<(rng()%(reg==0xf1?20:24));bank.bpValid.set(reg);
            }else{
                const auto& area=xfAreas[rng()%xfAreas.size()];
                const unsigned at=area.first+rng()%(area.second-area.first);
                if(chance(5))bank.xfValid.reset(at);
                else if(chance(50))setf(bank,at,std::bit_cast<float>(bank.xf[at])*uni(.5f,1.5f)+uni(-1,1));
                else{bank.xf[at]^=1u<<(rng()%32);bank.xfValid.set(at);}
            }
            ++perturbed;
            bool hit;replay(bank,s.material,hit);
            perturbedHits+=hit;
            if(skinned)skinPerturbedHits+=hit;
            if(!hit){
                ++perturbedRefused;
                if(todaysPlan(bank,s,today)&&emitCapture(today,state,address,count)!=words)++wordsChanged;
            }
        }
    }
    if(argc>1&&!std::strcmp(argv[1],"bench")){
        Emitter out;out.words.reserve(8192);std::vector<std::uint32_t> copy;copy.reserve(8192);
        static RigidVertexPlan plan;
        volatile std::uint64_t sink=0;
        auto time=[&](auto&& body){
            const auto start=std::chrono::steady_clock::now();
            constexpr unsigned rounds=40;
            for(unsigned round=0;round<rounds;++round)for(auto& c:benchCases)body(c);
            return std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-start).count()/(rounds*benchCases.size());
        };
        unsigned todayOk=0,nativeOk=0;
        const double todayNs=time([&](BenchCase& c){
            if(todaysPlan(c.r,c.s,plan)){emitCaptureInto(out,plan,0,c.state,c.k.address,c.k.count);sink+=out.words.size();++todayOk;}});
        const double nativeNs=time([&](BenchCase& c){
            if(nativeDraw(c.r,c.s,c.k,c.konst,copy)){sink+=copy.size();++nativeOk;}});
        double words=0;for(const auto& c:benchCases)words+=double(c.k.words.size());
        std::fprintf(stderr,"BENCH %zu shapes (%.0f state words each): today's lean plan and emission model %.0f ns a draw (%u), native draw %.0f ns (%u): "
                     "%.1f%% of today's [host, model emission, rows made again every draw]\n",
                     benchCases.size(),words/double(benchCases.size()),todayNs,todayOk/40,nativeNs,nativeOk/40,100*nativeNs/todayNs);
        (void)sink;
    }
    // Every capture checked, every matrix-only change a hit, most single-word
    // changes hits with new words, and the checks do refuse some.
    const bool enough=cases>1000&&captured==cases&&selfChecks==captured&&matrixHits==3*captured&&konstHits==captured&&!refusedToday&&
                      perturbedHits>perturbed/2&&hitsChanged>perturbed/4&&perturbedRefused>0&&wordsChanged>0&&
                      skinCaptured>300&&(skinEntriesSeen&0x3fffe)==0x3fffe&&skinFormsSeen==7&&oneEntryChecked&&skinFolded>100&&
                      skinMatrixHits==3*skinCaptured&&skinPerturbed>500&&skinWrongCaught==skinCaptured;
    char misses[256]{};
    for(unsigned m=0,at=0;m<unsigned(linkpica::Miss::count)&&at<sizeof(misses)-24;++m)
        if(missWhy[m])at+=unsigned(std::snprintf(misses+at,sizeof(misses)-at," %s %u",linkpica::missNames[m],missWhy[m]));
    std::fprintf(stderr,"%s native Link PICA: switch, indexed draw, TEV colour, texgen, store, rest rule, report, check sequence and cache key checks; "
                 "%u shapes captured of %u planned (%u capture self-checks bit for bit); %u matrix-only replays hit and %u TEV colour changes hit, "
                 "word for word today's words; %u single-word changes: %u hits word for word today's words (%u of them with words other than the "
                 "captured ones), %u misses (%u of them change today's words; by check:%s); %u model-row cache keys proven; "
                 "skinned: %u captured (entries 1-17, %u with the origin folded), %u matrix-only replays hit, %u skin palette words changed "
                 "(%u skinned hits over all changes, each word for word today's), %u wrong skin rows caught by the verify compare\n",
                 enough?"PASS":"COUNTS",captured,cases,selfChecks,matrixHits,konstHits,perturbed,perturbedHits,hitsChanged,perturbedRefused,wordsChanged,
                 misses,colorCacheChecks,skinCaptured,skinFolded,skinMatrixHits,skinPerturbed,skinPerturbedHits,skinWrongCaught);
    assert(enough);
    return 0;
}
