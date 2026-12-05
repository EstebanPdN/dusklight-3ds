// Property test of the trimmed record key (features.txt `keytrim`, C3 of the
// batch 1203 paint analysis; runtime/gx_record_key.hpp, I-PICA-38). Run by
// Tools/3ds/test_record_key.py.
//
// A recorded J3D shape keeps the plans its first draw made (raster plan, TEV
// material, PICA combiner) and refreshes the rest from the live bank on every
// replay: TEV colour and konst banks, fog, projection, viewport, lights,
// matrices and the textures of its maps. The trimmed key leaves out every BP
// word no planner of the record reads. Over random register banks:
// - RK-1 one key, same plans: a bank B that differs from A in words the
//   trimmed key leaves out (random BP words, valid bits, TLUT loads) and in the
//   patched rows (TEV colours, BP 0xe0-0xf2 but the fog type, XF colour,
//   matrix-index, viewport and projection words) has A's trimmed key, and A
//   patched with B's patched rows plans exactly as B: decodeMaterial,
//   planPicaMaterial (exact and quantized constants) and planRaster (the
//   production policies, with and without the relaxed dual alpha) give the
//   same bytes and the same answers. The mutations are chosen blind (any BP
//   word, valid bit or TLUT load) and kept when the key stands: so a word the
//   key misses that a planner reads is found, not assumed away.
// - RK-2 keyed words never share a key: every single change of a word or a
//   valid bit the trimmed key reads (each used stage's words, the order and
//   konst halves, swap tables, raster words, the image registers of each
//   sampled map, a TLUT load its TLUT register selects) changes the key, and
//   random multi-word changes of keyed words never meet the old key.
// - RK-3 the maps a plan binds are keyed: changing the image token (BP 0x94)
//   of any map the PICA material binds changes the key (the replay resolves
//   those textures from the live bank).
// Negative control (`--drop REG`): the key without BP register REG (e.g. 0xf3,
// the alpha compare) must fail RK-1 with a counterexample.
#include "../runtime/gx_record_key.hpp"
#include "../runtime/gx_material.hpp"
#include "../runtime/gx_pica_material.hpp"
#include "../runtime/gx_raster_plan.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>

using namespace dusk::native::gx;
namespace {
struct Rng {
    std::mt19937 g;
    explicit Rng(unsigned seed):g(seed){}
    unsigned below(unsigned n){return n?unsigned(g()%n):0;}
    std::uint32_t word(){return g()&0xffffffu;}
    bool chance(unsigned percent){return below(100)<percent;}
};
// A plausible J3D bank: TEV stages that plan often, the raster words of the
// production target, random everything else.
CommandRegisters randomBank(Rng& r){
    CommandRegisters b{};
    for(auto& w:b.bp)w=r.word();
    for(auto& w:b.cp)w=r.g();
    for(unsigned i=0x1000;i<0x1058;++i)b.xf[i]=r.g();
    b.bpValid.set();b.cpValid.set();b.xfValid.set();
    const unsigned stages=r.chance(60)?r.below(2):r.chance(75)?2+r.below(2):r.below(16),indirect=r.chance(92)?0:1+r.below(4);
    b.bp[0]=(1+r.below(8))|((r.chance(90)?1+r.below(2):0)<<4)|(stages<<10)|(r.below(4)<<14)|(indirect<<16);
    for(unsigned i=0;i<16;++i){
        static constexpr unsigned colourInputs[]{15,8,10,0,2,12,14,9,11,1,3,4,6};
        const unsigned a=r.chance(70)?15:colourInputs[r.below(13)],bb=colourInputs[r.below(13)],c=colourInputs[r.below(13)],d=r.chance(60)?15:colourInputs[r.below(13)];
        const unsigned bias=r.chance(85)?0:r.chance(80)?1+r.below(2):3,scale=r.chance(85)?0:r.below(4),op=r.chance(90)?0:1,clamp=r.chance(90)?1:0,dest=r.chance(92)?0:r.below(4);
        b.bp[0xc0+2*i]=(a<<12)|(bb<<8)|(c<<4)|d|(bias<<16)|(op<<18)|(clamp<<19)|(scale<<20)|(dest<<22);
        static constexpr unsigned alphaInputs[]{7,4,5,0,1,6,2,3};
        const unsigned aa=r.chance(70)?7:alphaInputs[r.below(8)],ab=alphaInputs[r.below(8)],ac=alphaInputs[r.below(8)],ad=r.chance(60)?7:alphaInputs[r.below(8)];
        b.bp[0xc1+2*i]=(aa<<13)|(ab<<10)|(ac<<7)|(ad<<4)|(r.chance(90)?0:r.below(16))|(bias<<16)|(op<<18)|(clamp<<19)|(scale<<20)|(dest<<22);
        b.bp[0x10+i]=r.chance(97)?0:r.word();
    }
    for(unsigned i=0;i<8;++i){
        auto half=[&]{return r.below(8)|(r.below(8)<<3)|(r.chance(92)?64u:0u)|((r.chance(92)?0u:r.chance(50)?1u:7u)<<7);};
        b.bp[0x28+i]=half()|(half()<<12);
    }
    // Konst selections random; swap tables mostly the identity (R G | B A).
    for(unsigned i=0;i<8;++i)b.bp[0xf6+i]=(r.word()&~15u)|(r.chance(80)?(i&1?2u|(3u<<2):0u|(1u<<2)):r.below(16));
    b.bp[0x20]=(342u<<12)|342u;b.bp[0x21]=((342u+639)<<12)|(342u+527);b.bp[0x59]=171u|(171u<<9);
    // Blend: enable, dither, colour and alpha update, factors, a rare subtract
    // or logic operation; constant alpha and pixel control mostly as J3D sets them.
    b.bp[0x40]=r.below(32);
    b.bp[0x41]=r.chance(95)?r.below(2)|(r.below(2)<<2)|(r.chance(90)?8u:0u)|(r.below(2)<<4)|(r.below(8)<<5)|(r.below(8)<<8)|(r.chance(5)?1u<<11:0u):r.word();
    b.bp[0x42]=r.chance(95)?r.below(256):r.word();b.bp[0x43]=r.chance(95)?(r.chance(50)?64u:0u):r.word();
    // Alpha compare: often one test (the second ALWAYS under AND), else any pair.
    b.bp[0xf3]=r.below(256)|(r.below(256)<<8)|(r.below(8)<<16)|((r.chance(60)?7u:r.below(8))<<19)|((r.chance(60)?0u:r.below(4))<<22);
    b.bp[0xf5]=r.chance(95)?r.below(4):r.word();
    if(r.chance(80))b.bp[0xf1]&=0x0fffffu;
    for(auto& bank:b.tevColor)for(auto& w:bank)w=r.word();
    b.tevColorValid.set();
    for(auto& t:b.tluts){t.token=r.g();t.offset=r.below(4)*16;t.entries=r.chance(70)?16u<<r.below(5):0u;}
    b.xf[0x1005]=r.chance(90)?0:1;b.xf[0x1026]=r.below(2);
    b.matrixIndex={r.g(),r.g()};b.matrixIndexValid.set();
    return b;
}
// The rows a replay takes from the live bank (patched, not keyed).
void patch(CommandRegisters& into,const CommandRegisters& from){
    into.tevColor=from.tevColor;into.tevColorValid=from.tevColorValid;
    for(unsigned reg=0xe0;reg<=0xf2;++reg){
        if(reg==0xf1){into.bp[reg]=(into.bp[reg]&0xf00000u)|(from.bp[reg]&0x0fffffu);continue;}
        into.bp[reg]=from.bp[reg];into.bpValid[reg]=from.bpValid[reg];
    }
    for(unsigned at:{0x100au,0x100bu,0x100cu,0x100du})into.xf[at]=from.xf[at];
    for(unsigned at=0x1018;at<0x1026;++at)into.xf[at]=from.xf[at];
    std::copy_n(from.xf.begin(),0x1000,into.xf.begin()); // matrix, light and post matrix memory
}
void randomPatchedRows(Rng& r,CommandRegisters& b){
    for(auto& bank:b.tevColor)for(auto& w:bank)if(r.chance(50))w=r.word();
    for(unsigned reg=0xe0;reg<=0xf2;++reg)if(r.chance(30))b.bp[reg]=reg==0xf1?(b.bp[reg]&0xf00000u)|(r.word()&0x0fffffu):r.word();
    for(unsigned at=0x1018;at<0x1026;++at)if(r.chance(30))b.xf[at]=r.g();
    for(unsigned at:{0x100au,0x100bu,0x100cu,0x100du})if(r.chance(30))b.xf[at]=r.g();
    for(unsigned n=0;n<16;++n)b.xf[r.below(0x1000)]=r.g();
}
// What the record keeps from its first draw, for one bank.
struct Plans {
    bool decoded{},exact{},quantized{},raster{},relaxed{};
    MaterialError materialError{};MaterialPlanError exactError{},quantizedError{};RasterError rasterError{},relaxedError{};
    MaterialState state{};PicaMaterialPlan exactPlan{},quantizedPlan{};RasterPlan rasterPlan{},relaxedPlan{};
};
Plans plan(const CommandRegisters& b){
    Plans p;
    std::memset(static_cast<void*>(&p.state),0,sizeof(p.state));
    std::memset(static_cast<void*>(&p.exactPlan),0,sizeof(p.exactPlan));std::memset(static_cast<void*>(&p.quantizedPlan),0,sizeof(p.quantizedPlan));
    std::memset(static_cast<void*>(&p.rasterPlan),0,sizeof(p.rasterPlan));std::memset(static_cast<void*>(&p.relaxedPlan),0,sizeof(p.relaxedPlan));
    p.decoded=decodeMaterial(b,p.state,&p.materialError);
    if(p.decoded){
        p.exact=planPicaMaterial(p.state,p.exactPlan,&p.exactError,MaterialPolicy::exactConstants);
        p.quantized=planPicaMaterial(p.state,p.quantizedPlan,&p.quantizedError,MaterialPolicy::quantizedConstants);
    }
    p.raster=planRaster(b,p.rasterPlan,&p.rasterError,FogPolicy::vertexApproximation,ColorStoragePolicy::rgba8ForRgba6,ClipPolicy::validateGeometry,true,true,{});
    p.relaxed=planRaster(b,p.relaxedPlan,&p.relaxedError,FogPolicy::vertexApproximation,ColorStoragePolicy::rgba8ForRgba6,ClipPolicy::validateGeometry,true,true,{},true);
    return p;
}
const char* firstDifference(const Plans& a,const Plans& b){
    if(a.decoded!=b.decoded||a.materialError!=b.materialError)return "decodeMaterial answer";
    if(a.decoded&&std::memcmp(&a.state,&b.state,sizeof(a.state)))return "material state";
    if(a.exact!=b.exact||a.exactError!=b.exactError)return "planPicaMaterial (exact) answer";
    if(a.exact&&std::memcmp(&a.exactPlan,&b.exactPlan,sizeof(a.exactPlan)))return "PICA material (exact)";
    if(a.quantized!=b.quantized||a.quantizedError!=b.quantizedError)return "planPicaMaterial (quantized) answer";
    if(a.quantized&&std::memcmp(&a.quantizedPlan,&b.quantizedPlan,sizeof(a.quantizedPlan)))return "PICA material (quantized)";
    if(a.raster!=b.raster||a.rasterError!=b.rasterError)return "planRaster answer";
    if(a.raster&&std::memcmp(&a.rasterPlan,&b.rasterPlan,sizeof(a.rasterPlan)))return "raster plan";
    if(a.relaxed!=b.relaxed||a.relaxedError!=b.relaxedError)return "planRaster (relaxed) answer";
    if(a.relaxed&&std::memcmp(&a.relaxedPlan,&b.relaxedPlan,sizeof(a.relaxedPlan)))return "raster plan (relaxed)";
    return nullptr;
}
unsigned dropped=0x100;
TrimmedKey key(const CommandRegisters& b){
    switch(dropped){
    case 0xf3:return trimmedKeyParts<0xf3>(b);
    case 0xc0:return trimmedKeyParts<0xc0>(b);
    case 0x41:return trimmedKeyParts<0x41>(b);
    default:return trimmedKeyParts(b);
    }
}
bool same(TrimmedKey a,TrimmedKey b){return a.bp==b.bp&&a.texture==b.texture;}
// One blind mutation: a BP word, a BP valid bit or a TLUT load.
void mutate(Rng& r,CommandRegisters& b){
    switch(r.below(10)){
    case 0:b.bpValid.flip(r.below(256));break;
    case 1:{auto& t=b.tluts[r.below(32)];t.token=r.g();if(r.chance(30))t.offset=r.below(4)*16;break;}
    default:{const unsigned reg=r.chance(50)?r.below(256):0x80+r.below(0x40);b.bp[reg]=r.chance(50)?r.word():b.bp[reg]^(1u<<r.below(24));}
    }
}
unsigned offsetOf(unsigned map){return (map/4)*32+map%4;}
unsigned failures=0;
unsigned printed[3]{};
void counterexample(const char* property,unsigned seed,unsigned trial,const char* what){
    ++failures;
    if(printed[property[3]-'1']++<4)std::printf("COUNTEREXAMPLE %s seed=%u trial=%u: %s\n",property,seed,trial,what);
}
}
int main(int argc,char** argv){
    unsigned seeds=200,trials=400;
    for(int i=1;i<argc;++i){
        if(!std::strcmp(argv[i],"--drop")&&i+1<argc)dropped=unsigned(std::strtoul(argv[++i],nullptr,0));
        else if(!std::strcmp(argv[i],"--seeds")&&i+1<argc)seeds=unsigned(std::strtoul(argv[++i],nullptr,0));
    }
    unsigned long long pairs=0,planned=0,materials=0,rasters=0,mutations=0,kept=0,keyedChanges=0,multiChanges=0,boundMaps=0;
    for(unsigned seed=1;seed<=seeds;++seed){
        Rng r(seed);
        for(unsigned trial=0;trial<trials;++trial){
            const auto a=randomBank(r);
            const auto keyA=key(a);
            const auto plansA=plan(a);
            // RK-1: blind mutations the key does not see, plus the patched rows.
            auto b=a;unsigned changed=0;
            for(unsigned n=0,count=1+r.below(24);n<count;++n){
                auto c=b;mutate(r,c);++mutations;
                if(same(key(c),keyA)){b=c;++kept;++changed;}
            }
            randomPatchedRows(r,b);
            if(!same(key(b),keyA)){counterexample("RK-1",seed,trial,"the patched rows changed the trimmed key");continue;}
            auto patched=a;patch(patched,b);
            const auto plansB=plan(b),plansPatched=plan(patched);
            ++pairs;planned+=plansB.exact&&plansB.raster;materials+=plansB.exact;rasters+=plansB.raster;
            if(const char* d=firstDifference(plansPatched,plansB)){
                char text[160];std::snprintf(text,sizeof(text),"%u blind changes under one key, then the plans differ in the %s",changed,d);
                counterexample("RK-1",seed,trial,text);
            }
            // RK-2: single changes of keyed words.
            const unsigned stages=((a.bp[0]>>10)&15)+1;
            auto keyed=[&](unsigned reg,std::uint32_t bits,bool validBit){
                auto c=a;
                if(validBit)c.bpValid.flip(reg);else c.bp[reg]^=bits;
                ++keyedChanges;
                if(same(key(c),keyA)){
                    char text[96];std::snprintf(text,sizeof(text),"BP %02x %s %06lx left the key as it was",reg,validBit?"valid bit":"bits",static_cast<unsigned long>(bits));
                    counterexample("RK-2",seed,trial,text);
                }
            };
            const unsigned i=r.below(stages),shift=12*(i&1);
            const std::uint32_t bit=1u<<r.below(24);
            if(dropped!=0xc0+2*i)keyed(0xc0+2*i,bit,false);
            keyed(0xc1+2*i,bit,false);keyed(0x10+i,bit,false);
            keyed(0x28+i/2,1u<<(shift+r.below(10)),false);keyed(0xf6+i/2,1u<<(4+10*(i&1)+r.below(10)),false);
            keyed(0xf6+r.below(8),1u<<r.below(4),false);
            for(const unsigned reg:{0u,0x20u,0x21u,0x59u,0x40u,0x42u,0x43u,0xf5u})keyed(reg,bit,false);
            if(dropped!=0xf3)keyed(0xf3,bit,false);
            if(dropped!=0x41)keyed(0x41,bit,false);
            keyed(0xf1,1u<<(20+r.below(4)),false);
            keyed(r.chance(50)||dropped==0xf3?0x40u:0xf3u,0,true);
            // Sampled maps: their image words, valid bits and selected TLUT loads.
            unsigned maps=(a.bp[0]>>16)&7?0xffu:0u;
            for(unsigned s=0;s<stages;++s){const auto order=a.bp[0x28+s/2]>>(12*(s&1));if(order&64)maps|=1u<<(order&7);}
            for(unsigned map=0;map<8;++map)if(maps&(1u<<map)){
                static constexpr unsigned regs[]{0x80,0x84,0x88,0x8c,0x90,0x94,0x98};
                const unsigned reg=regs[r.below(7)]+offsetOf(map);
                keyed(reg,bit,false);keyed(reg,0,true);
                for(unsigned t=0;t<32;++t)if(a.tluts[t].entries&&a.tluts[t].offset==(a.bp[0x98+offsetOf(map)]&1023)){
                    auto c=a;c.tluts[t].token^=1u+r.below(0xffff);++keyedChanges;
                    if(same(key(c),keyA))counterexample("RK-2",seed,trial,"a selected TLUT load left the key as it was");
                    break;
                }
            }
            // Random multi-word changes of keyed words.
            {
                auto c=a;
                for(unsigned n=0,count=2+r.below(6);n<count;++n){
                    const unsigned s=r.below(stages);
                    const unsigned reg=r.chance(50)?0xc0+2*s+r.below(2):0x10+s;
                    c.bp[reg]^=1u<<r.below(24);
                }
                ++multiChanges;
                if(c.bp!=a.bp&&same(key(c),keyA))counterexample("RK-2",seed,trial,"several keyed words changed and met the old key");
            }
            // RK-3: every map the PICA material binds is keyed.
            if(plansA.exact)for(unsigned u=0;u<plansA.exactPlan.textureCount;++u){
                const unsigned map=plansA.exactPlan.textures[u].map;
                if(map>7)continue;
                auto c=a;c.bp[0x94+offsetOf(map)]^=1;++boundMaps;
                if(same(key(c),keyA))counterexample("RK-3",seed,trial,"a bound map's image token is not in the key");
            }
        }
    }
    std::printf("record key properties: RK-1 %llu pairs (PICA material planned %llu, raster %llu, both %llu), %llu blind mutations, %llu kept under one key; "
                "RK-2 %llu single and %llu multi-word keyed changes; RK-3 %llu bound maps; key without BP %s; %u counterexamples\n",
                pairs,materials,rasters,planned,mutations,kept,keyedChanges,multiChanges,boundMaps,
                dropped==0x100?"none dropped":dropped==0xf3?"f3 (alpha compare)":dropped==0xc0?"c0 (stage 0 colour)":"41 (blend)",failures);
    return failures?1:0;
}
