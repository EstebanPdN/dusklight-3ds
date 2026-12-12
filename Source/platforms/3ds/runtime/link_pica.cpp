// Native Link PICA (link_pica.hpp): the portable part. Every row writer here
// repeats the arithmetic of today's planner (gx_rigid_vertex.hpp
// buildRigidMultiVertex and writeRigidLightRows, gx_rigid_decode.cpp
// finishCompactRigidUniforms) so that a native draw sends the very words
// today's path sends; Tools/3ds/test_link_pica.py compares them bit for bit,
// and a capture checks them again against the rows it sent (gx_command_draw.cpp
// keepLinkCapture) before it is kept.
#include "link_pica.hpp"
#include "gx_world_mips.hpp"
#include "pica_indexed_packet.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dusk::native::linkpica {
Choice chosen{};

Choice parseChoice(const char* text,bool file,bool featureChosen){
    Choice c;c.file=file;
    bool letter=false;
    for(const char* p=text;p&&*p&&!letter;++p){
        if(*p=='0'){c.mode=Mode::off;letter=true;}
        else if(*p=='1'){c.mode=Mode::on;letter=true;}
        else if(*p=='v'||*p=='V'){c.mode=Mode::verify;letter=true;}
    }
    if(!letter)c.mode=featureChosen?Mode::on:Mode::off;
    c.parse=c.mode==Mode::verify;
    if(text&&std::strstr(text,"noparse"))c.parse=false;
    else if(text&&std::strstr(text,"parse"))c.parse=true;
    return c;
}
const char* modeName(Mode mode){return mode==Mode::on?"on":mode==Mode::verify?"verify":"off";}

// ---- the rows made again per picture ----
namespace {
bool unlitOf(const gx::RasterColorPlan& color){return !color.lit||(!(color.required&1)&&!(color.lit&2));}
bool rowValid(const std::array<float,4>& row){
    for(const float v:row)if(!std::isfinite(v)||std::abs(v)>1e8f)return false;
    return true;
}
}
bool litAlphaOf(const gx::RasterColorPlan& color,bool litAlphaSwitch){
    return !unlitOf(color)&&!(color.required&1)&&litAlphaSwitch;
}
ColorShape colorShape(const gx::RasterColorPlan& color,bool litAlpha){
    ColorShape s;
    for(unsigned ch=0;ch<2;++ch){
        s.channels[3*ch]=color.channels[ch].mask;s.channels[3*ch+1]=color.channels[ch].diffuse;s.channels[3*ch+2]=color.channels[ch].attenuation;
    }
    s.required=color.required;s.vertex=color.vertex;s.lit=color.lit;s.ambientVertex=color.ambientVertex;s.litAlpha=litAlpha;
    return s;
}
bool makeModelRows(const gx::RasterColorPlan& color,const std::array<float,16>& projection,bool litAlphaSwitch,
                   gx::RigidVertexPlan& scratch,ModelRows& out){
    // buildRigidMultiVertex: the same decisions in the same order.
    const bool unlit=unlitOf(color);
    const bool litAlpha=litAlphaOf(color,litAlphaSwitch);
    const auto& channel=color.channels[litAlpha?1:0];
    const bool ambientOnly=!unlit&&!channel.mask;
    const bool noNormals=unlit||ambientOnly;
    auto& u=scratch.uniforms;
    for(unsigned row=0;row<4;++row)for(unsigned c=0;c<4;++c)out.projection[row][c]=projection[row*4+c];
    for(const auto& row:out.projection)if(!rowValid(row))return false;
    u[10]=litAlpha?std::array<float,4>{color.ambient[3],color.ambient[3],color.ambient[3],0}:color.ambient;
    if(!gx::writeRigidLightRows(scratch,color,litAlpha,unlit,noNormals))return false;
    if(scratch.lights<1||scratch.lights>8)return false;
    u[10][3]=0;
    out.ambient=u[10];
    out.lightCount=scratch.lights;out.farLights=scratch.farLights;
    for(unsigned n=0;n<4*scratch.lights;++n){
        out.lights[n]=u[19+n];
        if(!rowValid(out.lights[n]))return false;
    }
    // finishCompactRigidUniforms: the folded ambient alpha (foldedAmbientAlpha
    // with this plan's lit-alpha decision) and the material row.
    const float folded=(color.lit&2)&&!litAlpha?std::clamp(color.ambient[3],0.f,1.f):1.f;
    auto material=color.material;
    material[3]*=folded;
    for(const float v:material)if(!std::isfinite(v)||v<0||v>1)return false;
    out.material=material;
    out.vertexColor=float(color.vertex&1);
    out.vertexAlpha=color.vertex&2?folded:-1.f;
    out.litFlag=litAlpha?-1.f:unlit?0.f:float(color.ambientVertex&1);
    out.shape=colorShape(color,litAlpha);
    return true;
}
void takeColorInputs(const gx::CommandRegisters& r,ColorInputs& out){
    out.controlValid=0;out.mask=0;
    for(unsigned i=0;i<8;++i){
        out.controls[i]=r.xf[0x1009+i];
        out.controlValid|=std::uint32_t(r.xfValid[0x1009+i])<<i;
    }
    for(const unsigned reg:{0x100eu,0x1010u})if(r.xfValid[reg]){
        const std::uint32_t c=r.xf[reg];
        out.mask|=std::uint8_t(((c>>2)&15)|((c>>7)&240));
    }
    for(unsigned i=0;i<8;++i){
        if(!(out.mask&(1u<<i))){out.lights[i]={};out.lightValid[i]=0;continue;}
        const unsigned at=0x600+16*i+3;std::uint16_t valid=0;
        for(unsigned k=0;k<13;++k){out.lights[i][k]=r.xf[at+k];valid|=std::uint16_t(unsigned(r.xfValid[at+k])<<k);}
        out.lightValid[i]=valid;
    }
}
bool sameColorInputs(const gx::CommandRegisters& r,const ColorInputs& kept){
    std::uint32_t valid=0;
    for(unsigned i=0;i<8;++i){
        if(r.xf[0x1009+i]!=kept.controls[i])return false;
        valid|=std::uint32_t(r.xfValid[0x1009+i])<<i;
    }
    if(valid!=kept.controlValid)return false;
    // Equal control words (and validity) name the same lights.
    for(unsigned i=0;i<8;++i){
        if(!(kept.mask&(1u<<i)))continue;
        const unsigned at=0x600+16*i+3;std::uint16_t lightValid=0;
        for(unsigned k=0;k<13;++k){
            if(r.xf[at+k]!=kept.lights[i][k])return false;
            lightValid|=std::uint16_t(unsigned(r.xfValid[at+k])<<k);
        }
        if(lightValid!=kept.lightValid[i])return false;
    }
    return true;
}
bool makeFogRows(const gx::VertexFogPlan& fog,bool primaryAlpha,bool primaryRed,bool fogUnit,unsigned logicalWidth,
                 bool constantFogRamp,FogRows& out){
    // buildRigidMultiVertex, rows 11-18 (x, y, z), its reject 20 and 25.
    const bool zeroFogRamp=fog.enabled&&fog.zeroReverseRamp&&fogUnit&&constantFogRamp;
    if(fog.enabled&&!zeroFogRamp&&((fog.function!=2&&!fogUnit)||fog.orthographic||fog.a<0||fog.b<=1))return false;
    const float fogA=float(fog.a);
    const bool fullFogRamp=constantFogRamp&&fog.enabled&&fog.function==2&&fog.c==-1.0&&std::isfinite(fogA)&&fogA>1e8f;
    const bool constant=zeroFogRamp||fullFogRamp;
    auto& o=out.rows;
    o={};
    if(!zeroFogRamp)o[0]={fullFogRamp?1.f:fogA,float(fog.b),float(fog.c)};
    o[1]={constant?2.f:float(fog.enabled),float(fog.rangeEnabled&&!zeroFogRamp),float(primaryAlpha&&!zeroFogRamp)};
    // nativeReplay (gx_command_draw.cpp): the fog factor in the primary red.
    if(fog.enabled&&primaryRed)o[1][2]=2;
    if(fog.rangeEnabled&&!zeroFogRamp){
        o[2]={float(-double(logicalWidth)/fog.viewportWidth),float((logicalWidth-2*fog.rangeCenter)/fog.viewportWidth),0};
        for(unsigned i=0;i<5;++i)o[3+i]={float(fog.rangeK[2*i]),float(fog.rangeK[2*i+1]),float(fog.rangeK[std::min(2*i+2,9u)])};
    }
    for(const auto& row:o)for(const float v:row)if(!std::isfinite(v)||std::abs(v)>1e8f)return false;
    return true;
}
void placeRows(gx::RigidVertexPlan& plan,const ModelRows& model,const FogRows& fog,const std::array<std::array<float,4>,8>& fixed){
    auto& u=plan.uniforms;
    for(unsigned row=0;row<4;++row)u[6+row]=model.projection[row];
    u[10]=model.ambient;
    for(unsigned k=0;k<8;++k){
        u[11+k]=fixed[k];
        // Row 13 keeps the unit roles of units 0 and 1 in z and w.
        const unsigned components=k==2?2:3;
        for(unsigned c=0;c<components;++c)u[11+k][c]=fog.rows[k][c];
    }
    u[14][3]=model.vertexColor;u[15][3]=model.vertexAlpha;u[17][3]=model.litFlag;
    for(unsigned n=0;n<4*model.lightCount;++n)u[19+n]=model.lights[n];
    plan.farLights=model.farLights;
    u[93]=model.material;
}
blocks::PaletteRows drawRows(const gx::RigidVertexPlan& plan){
    return {std::min<unsigned>(plan.uniformCount(),94),93u,94u};
}

// ---- the skin palette of a skinned shape ----
bool placeSkinPalette(const gx::CommandRegisters& r,unsigned position,const blocks::PaletteShape& s,std::uint32_t generation,
                      const skin::MergedHeader* header,unsigned entries,gx::RigidVertexPlan& p,unsigned* why){
    auto refuse=[&](unsigned reason){if(why)*why=reason;return false;};
    // blocks::placePalette's facts of the plan (and the program facts the
    // skin placement refuses, which a prepared draw never has).
    p.matrixOffsets.fill(-1);p.normalOffsets.fill(-1);p.matrices=0;p.compactPalette=false;p.paletteEnd=0;
    p.multiTexture=s.multiTexture;p.multiRowUnits=s.multiRowUnits;p.lights=s.lights;p.farLights=s.farLights;p.projectedTexture=false;
    p.normalsUnused=s.normalsUnused;p.pairedUnits=0;p.viewPositionTexgen=false;p.foldedOrigin={};
    p.multiProjected=false;p.wideRecord=false;p.vertexWarp.enabled=false;p.skinEntries=0;p.skinPaletteBase=0;
    // nativeReplay: the first matrix, the compact restart, the recorded order.
    if(position>27||position%3||!gx::addRigidMatrix(r,position,p))return refuse(0);
    if(s.compactPalette)gx::restartCompactPalette(p);
    for(unsigned n=0;n<s.matrixCount&&n<s.matrixOrder.size();++n)if(!gx::addRigidMatrix(r,s.matrixOrder[n]*3u,p))return refuse(0);
    // Then the merged list's palette from the bank, under the list's header.
    if(!gx::placeReusedSkinPalette(r,generation,p,header))return refuse(1);
    if(p.skinEntries!=entries)return refuse(2);
    if(p.matrixOffsets!=s.matrixOffsets||p.normalOffsets!=s.normalOffsets)return refuse(3);
    // finishCompactRigidUniforms: every row applied to (position,1) takes the
    // origin into its constant (the slot rows once per distinct row set,
    // then every skin entry), all or nothing.
    const double o[3]{double(s.origin[0]),double(s.origin[1]),double(s.origin[2])};
    if(o[0]!=0||o[1]!=0||o[2]!=0){
        for(const bool apply:{false,true}){
            bool finite=true;
            auto fold=[&](unsigned row){
                auto& v=p.uniforms[row];
                const float value=float(double(v[3])+double(v[0])*o[0]+double(v[1])*o[1]+double(v[2])*o[2]);
                if(apply)v[3]=value;else finite&=std::isfinite(value)&&std::abs(value)<=1e8f;
            };
            for(unsigned m=0;m<p.matrixOffsets.size();++m){
                const int offset=p.matrixOffsets[m];bool earlier=false;
                for(unsigned k=0;k<m;++k)earlier|=p.matrixOffsets[k]==offset;
                if(offset>=0&&!earlier)for(unsigned row=0;row<3;++row)fold(unsigned(offset)+row);
            }
            for(unsigned k=0;k<p.skinEntries;++k)for(unsigned row=0;row<3;++row)fold(skin::row(k,p.skinPaletteBase)+row);
            if(!finite)return refuse(4);
        }
        p.foldedOrigin=s.origin;
    }
    return true;
}

// ---- the TEV constant colours ----
namespace {
constexpr std::array<std::uint32_t,7> konstRegisters{0x0c3,0x0cb,0x0d3,0x0db,0x0f3,0x0fb,0x0fd};
std::uint32_t pack(const std::array<std::uint8_t,4>& c){
    return std::uint32_t(c[0])|(std::uint32_t(c[1])<<8)|(std::uint32_t(c[2])<<16)|(std::uint32_t(c[3])<<24);
}
}
bool findKonstPlaces(std::span<const std::uint32_t> words,KonstPlaces& out){
    out={};
    for(std::size_t i=0;i<words.size();){
        if(words.size()-i<2)return false; // a word left over after the last command
        const std::uint32_t header=words[i+1];
        const std::uint32_t reg=header&0xffff,extra=(header>>20)&0xff,mask=(header>>16)&0xf;
        const bool consecutive=header>>31;
        const std::size_t span=(2+extra+1)&~std::size_t(1);
        if(span>words.size()-i)return false; // a command cut short
        for(std::uint32_t k=0;k<=extra;++k){
            const std::size_t at=k==0?i:i+1+k;
            const std::uint32_t target=consecutive?reg+k:reg;
            for(unsigned n=0;n<konstRegisters.size();++n){
                if(target!=konstRegisters[n])continue;
                if(mask!=0xf||out.at[n]>=0||at>0x7fff)return false;
                out.at[n]=std::int16_t(at);
            }
        }
        i+=span;
    }
    return true;
}
std::array<std::uint32_t,7> konstValues(const gx::PicaMaterialPlan& material){
    std::array<std::uint32_t,7> values{};
    for(unsigned i=0;i<material.stageCount&&i<6;++i)values[i]=pack(material.stages[i].constant);
    values[6]=pack(material.bufferConstant);
    return values;
}
bool patchKonst(std::uint32_t* words,const KonstPlaces& places,const std::array<std::uint32_t,7>& values,unsigned stageCount){
    if(stageCount>6||places.at[6]<0)return false;
    for(unsigned i=0;i<stageCount;++i)if(places.at[i]<0)return false;
    for(unsigned i=0;i<stageCount;++i)words[places.at[i]]=values[i];
    words[places.at[6]]=values[6];
    return true;
}
LiveColors liveColors(const gx::CommandRegisters& r){
    LiveColors c;
    c.tev=r.tevColor;c.tevValid=std::uint32_t(r.tevColorValid.to_ulong());
    c.fog=r.bp[0xf2];c.fogValid=r.bpValid[0xf2];
    return c;
}

// ---- the indexed draws ----
void writeKick(std::uint32_t* out,std::uint32_t address,std::uint32_t count){
    std::memcpy(out,pica_indexed::words,sizeof(pica_indexed::words));
    out[pica_indexed::addressWord]=address;out[pica_indexed::countWord]=count;
}
unsigned writeKicks(std::uint32_t* out,std::uint32_t address,std::uint32_t count,const gx::resident_cull::Runs* runs){
    if(!runs){writeKick(out,address,count);return pica_indexed::count;}
    for(unsigned n=0;n<runs->size;++n)
        writeKick(out+n*pica_indexed::count,runAddress(address,runs->ranges[n].first),runs->ranges[n].count);
    return runs->size*pica_indexed::count;
}
int splitCapture(std::span<const std::uint32_t> words,unsigned& kicks){
    kicks=0;
    // Whole commands up to the first indexed draw (a parameter, the header,
    // its further parameters, padded to an even count).
    std::size_t i=0;
    for(;;){
        if(i==words.size())return -1; // no draw
        if(words.size()-i<2)return -1; // a word left over
        if(words.size()-i>=pica_indexed::count&&pica_indexed::matches(words.data()+i))break;
        const std::uint32_t extra=(words[i+1]>>20)&0xff;
        const std::size_t span=(2+extra+1)&~std::size_t(1);
        if(span>words.size()-i)return -1; // a command cut short
        i+=span;
    }
    if(i>0x7fffffff)return -1;
    // Then indexed draws only, to the last word.
    for(std::size_t at=i;at<words.size();at+=pica_indexed::count){
        if(words.size()-at<pica_indexed::count||!pica_indexed::matches(words.data()+at))return -1;
        ++kicks;
    }
    return int(i);
}
Verdict compareVerify(std::span<const std::uint32_t> native,bool nativeCulled,bool available,
                      std::span<const std::uint32_t> today,bool todayCulled){
    if(!available)return Verdict::unavailable;
    if(nativeCulled||todayCulled)return nativeCulled&&todayCulled?Verdict::equal:Verdict::different;
    return native.size()==today.size()&&std::equal(native.begin(),native.end(),today.begin())?Verdict::equal:Verdict::different;
}

// ---- the texture registers a draw samples through ----
namespace {
constexpr std::array<unsigned,7> textureRegisters{0x80,0x84,0x88,0x8c,0x90,0x94,0x98};
unsigned mapOffset(unsigned map){return (map/4)*32+map%4;}
}
void takeTextureWords(const gx::CommandRegisters& r,const std::array<std::uint8_t,3>& maps,unsigned count,TextureWords& out){
    out={};out.count=std::uint8_t(std::min(count,3u));
    for(unsigned unit=0;unit<out.count;++unit){
        out.map[unit]=maps[unit];
        const unsigned offset=mapOffset(maps[unit]&7);
        std::uint8_t valid=0;
        for(unsigned k=0;k<textureRegisters.size();++k){
            out.words[unit][k]=r.bp[textureRegisters[k]+offset];
            valid|=std::uint8_t(unsigned(r.bpValid[textureRegisters[k]+offset])<<k);
        }
        out.valid[unit]=valid;
    }
}
bool sameTextureWords(const gx::CommandRegisters& r,const TextureWords& kept){
    for(unsigned unit=0;unit<kept.count;++unit){
        const unsigned offset=mapOffset(kept.map[unit]&7);
        std::uint8_t valid=0;
        for(unsigned k=0;k<textureRegisters.size();++k){
            if(r.bp[textureRegisters[k]+offset]!=kept.words[unit][k])return false;
            valid|=std::uint8_t(unsigned(r.bpValid[textureRegisters[k]+offset])<<k);
        }
        if(valid!=kept.valid[unit])return false;
    }
    return true;
}
std::uint32_t selectedTlut(const gx::CommandRegisters& r,unsigned map,unsigned colors){
    if(r.tlutOverflow||!r.bpValid[0x98+mapOffset(map&7)])return 0;
    const auto select=r.bp[0x98+mapOffset(map&7)];
    std::uint32_t taken=0;
    for(const auto& load:r.tluts)if(load.entries&&load.offset==(select&1023)&&load.entries>=colors){taken=load.token;break;}
    return taken;
}
MipUses mipUses(const gx::CommandRegisters& r,const gx::PicaMaterialPlan& material,unsigned originalTextures){
    MipUses out{};
    const bool worldDraw=gx::worldMipDraw(r,true);
    for(unsigned unit=0;unit<originalTextures&&unit<out.size();++unit){
        const auto use=gx::worldMipUse(r,worldDraw,material.textures[unit].coordinate);
        out[unit]=0x80000000u|std::uint32_t(use.world)|(std::uint32_t(use.thresholdKnown)<<1)|(std::uint32_t(use.affinePosition)<<2)|
            (std::uint32_t(use.opaqueDepth)<<3)|(std::uint32_t(use.reference)<<8)|(std::uint32_t(use.why)<<16);
    }
    return out;
}

// ---- the texgen inputs ----
bool planTexgenInputs(const gx::CommandRegisters& r,std::uint8_t coordinates,TexgenInputs& out){
    out={};
    auto add=[&](unsigned first,unsigned count){
        if(out.count>=out.ranges.size())return false;
        out.ranges[out.count++]={std::uint16_t(first),std::uint16_t(count),0};out.words+=count;
        return true;
    };
    for(unsigned c=0;c<8;++c){
        if(!(coordinates&(1u<<c)))continue;
        if(!r.matrixIndexValid[0]||(c>=4&&!r.matrixIndexValid[1])||!r.xfValid[0x1050+c])return false;
        const unsigned m=c<4?(r.matrixIndex[0]>>(6+6*c))&63:(r.matrixIndex[1]>>(6*(c-4)))&63;
        // A position matrix slot changes with every shape (keepBase refuses it too).
        if(m<30||(m!=60&&(m>57||m%3)))return false;
        const unsigned post=r.xf[0x1050+c]&63;
        if(post!=61&&(post>57||post%3))return false;
        if(!add(0x1040+c,1)||!add(0x1050+c,1))return false;
        if(m!=60&&!add(4*m,8))return false; // the 2x4 texgen reads two rows
        if(post!=61&&!add(0x500+4*post,8))return false;
    }
    return true;
}
void takeTexgenInputs(const gx::CommandRegisters& r,const TexgenInputs& plan,std::uint32_t* out){
    std::uint32_t at=0;
    for(unsigned n=0;n<plan.count;++n){
        const auto& range=plan.ranges[n];std::uint32_t valid=0;
        for(unsigned k=0;k<range.count;++k){out[at++]=r.xf[range.first+k];valid|=std::uint32_t(r.xfValid[range.first+k])<<k;}
        out[plan.words+n]=valid;
    }
}
bool sameTexgenInputs(const gx::CommandRegisters& r,const TexgenInputs& plan,const std::uint32_t* kept){
    std::uint32_t at=0;
    for(unsigned n=0;n<plan.count;++n){
        const auto& range=plan.ranges[n];std::uint32_t valid=0;
        for(unsigned k=0;k<range.count;++k){
            if(r.xf[range.first+k]!=kept[at++])return false;
            valid|=std::uint32_t(r.xfValid[range.first+k])<<k;
        }
        if(valid!=kept[plan.words+n])return false;
    }
    return true;
}
TexgenChange texgenChange(const gx::CommandRegisters& r,const TexgenInputs& plan,const std::uint32_t* kept){
    std::uint32_t at=0;
    for(unsigned n=0;n<plan.count;++n){
        const unsigned first=plan.ranges[n].first,count=plan.ranges[n].count;
        for(unsigned k=0;k<count;++k)
            if(r.xf[first+k]!=kept[at+k])return first<0x500?changedMatrix:first<0x1000?changedPost:changedWords;
        at+=count;
    }
    return sameTexgenInputs(r,plan,kept)?changedNothing:changedValidity;
}

// ---- the prepared draws ----
void patchCopy(std::uint32_t* copy,const std::uint32_t* kept,const Prepared& p,const gx::RigidVertexPlan& plan,const std::array<std::uint32_t,7>& konst){
    blocks::copyRows(copy,kept,p.stateWords,p.layout,p.uniformBase,plan,drawRows(plan));
    if(p.konstPatchable)(void)patchKonst(copy,p.konst,konst,p.material.stageCount);
}
// ---- the checks of a native draw ----
Miss check(Prepared& p,const gx::CommandRegisters& r,const std::uint32_t* kept,Live& live,gx::RigidVertexPlan& plan,unsigned* part){
    // The proof: core 0's compare of the packet with its tape, then word for
    // word what the words were made from.
    std::uint32_t epoch;
    if(!live.materialEpoch(epoch)||epoch!=p.epoch)return Miss::epoch;
    if(live.cacheEpoch()!=p.cacheEpoch)return Miss::geometry;
    if(live.indexEpoch()!=p.indexEpoch)return Miss::geometry;
    // Textures: the storage serial, the sampled maps' register words and
    // (paletted) the TLUT load the resolver takes exactly, the images again
    // by token when the registration serial moved (no side effects), and the
    // sampling decision bindGxTexture took per unit (the generated mip levels).
    if(live.storageSerial()!=p.storage)return Miss::textures;
    if(!sameTextureWords(r,p.textureWords))return Miss::textures;
    for(unsigned unit=0;unit<p.originalTextures&&unit<p.paletteTokens.size();++unit)
        if(p.paletteTokens[unit]&&selectedTlut(r,p.textureWords.map[unit],p.paletteColors[unit])!=p.paletteTokens[unit])return Miss::textures;
    if(live.registrationSerial()!=p.registration&&!live.texturesHold(p))return Miss::textures;
    if(mipUses(r,p.material,p.originalTextures)!=p.mipUses)return Miss::textures;
    if(live.switches()!=p.switches)return Miss::switches;
    if(live.mipBias()!=p.mipBias)return Miss::switches;
    if(std::memcmp(&p.extent,&live.extent(),sizeof(p.extent)))return Miss::target;
    if(r.matrixIndex[0]!=p.matrixIndex[0]||r.matrixIndex[1]!=p.matrixIndex[1])return Miss::selectors;
    if((std::uint32_t(r.matrixIndexValid[0])|(std::uint32_t(r.matrixIndexValid[1])<<1))!=p.matrixIndexValid)return Miss::selectors;
    {
        std::array<std::uint32_t,6> parts{};
        const RecordFacts rec=live.record(p,parts);
        if(parts!=p.parts){
            if(part){unsigned n=0;while(n+1<parts.size()&&parts[n]==p.parts[n])++n;*part=n;}
            return Miss::state;
        }
        // Today's path replays the shape from the record its lookup finds
        // and accepts (drawRecordedShape: one batch, kept whole unless the
        // record store is on, the same inputs); when it would not, neither
        // do the words captured from that record.
        if(!rec.record||rec.record!=p.record)return Miss::record;
        if(rec.batchCount!=1)return Miss::record;
        if(rec.partial&&!live.recordStore())return Miss::record;
        if(!rec.sameInputs)return Miss::record;
    }
    if(!sameTexgenInputs(r,p.texgen,kept+p.stateWords))return Miss::texgen;
    // The rows of this picture.
    const ModelRows* model=live.modelRows(p.required);
    if(!model||!(model->shape==p.color)||model->lightCount!=p.lights||model->farLights!=p.farLights)return Miss::rows;
    const gx::VertexFogPlan* fog=live.fog();
    if(!fog||fog->enabled!=p.fogEnabled)return Miss::fog;
    // The fog ramp image the words sample is the one of this curve.
    if(p.textureUnits>p.originalTextures&&(!fog->enabled||fog->function!=p.fogRampFunction))return Miss::textures;
    const FogRows* fogRows=live.fogRows(*fog,p.fogPrimaryAlpha,p.fogPrimaryRed);
    if(!fogRows)return Miss::fog;
    if(!(liveColors(r)==p.colors)&&!live.planKonst(p,*fog))return Miss::konst;
    plan.skinEntries=0;
    const unsigned position=p.firstMatrix!=0xff?p.firstMatrix:r.matrixIndex[0]&63;
    if(p.skinEntries){
        // A skinned shape: its palette from the bank's skin palette words,
        // which no state key or epoch covers (read in every draw).
        unsigned why=0;
        if(!placeSkinPalette(r,position,p.palette,p.generation,live.skinHeader(p),p.skinEntries,plan,&why))
            return why==1||why==2?Miss::skin:Miss::palette;
    }else if(!blocks::placePalette(r,position,p.palette,plan))return Miss::palette;
    if(!(blocks::paletteRows(plan)==p.paletteRows))return Miss::palette;
    placeRows(plan,*model,*fogRows,p.fixedRows);
    if(!(drawRows(plan)==p.rows))return Miss::palette;
    // The program: today's draw of these rows runs the one captured.
    if(live.variant(plan,p.programLights)!=p.programVariant)return Miss::program;
    return Miss::count;
}
void takeModelKey(const gx::CommandRegisters& r,std::uint8_t required,const std::array<float,16>& projection,bool litAlpha,ModelKey& out){
    takeColorInputs(r,out.inputs);
    out.projection=projection;out.required=required;out.litAlpha=litAlpha;
}
bool sameModelKey(const gx::CommandRegisters& r,std::uint8_t required,const std::array<float,16>& projection,bool litAlpha,const ModelKey& kept){
    if(kept.required!=required)return false;
    if(kept.litAlpha!=litAlpha)return false;
    if(std::memcmp(kept.projection.data(),projection.data(),sizeof(projection)))return false;
    return sameColorInputs(r,kept.inputs);
}
std::uint32_t fogRowsKey(unsigned logicalWidth,bool constantRamp,bool planned,bool fogUnit,bool primaryRed,bool primaryAlpha){
    return (std::uint32_t(logicalWidth)<<5)|(std::uint32_t(constantRamp)<<4)|(std::uint32_t(planned)<<3)|
        (std::uint32_t(fogUnit)<<2)|(std::uint32_t(primaryRed)<<1)|std::uint32_t(primaryAlpha);
}
bool noteMiss(Prepared* p,std::uint32_t picture,bool capture){
    if(p&&++p->missStreak>=restMisses){p->missStreak=0;p->restUntil=picture+restPictures;return false;}
    return capture;
}
void noteRefusal(Prepared& p,Refusal why,std::uint32_t picture){
    if(structural(why)){p.restUntil=picture+restStructural;p.missStreak=0;}
}
void Store::attach(Prepared* e,unsigned slots,std::uint32_t* p,std::uint32_t words){
    entries=e;count=std::min(slots,255u);pool=p;poolWords=words;poolUsed=0;
    for(unsigned n=0;n<count;++n)entries[n]=Prepared{};
}
Prepared* Store::find(std::uint32_t word,const void* list,std::uint32_t listBytes,std::uint32_t generation){
    const unsigned slot=(word&0xff)-1u;
    if(!entries||slot>=count)return nullptr;
    auto& p=entries[slot];
    if((p.serial&0xffffff)!=(word>>8)||p.list!=list||p.listBytes!=listBytes||p.generation!=generation)return nullptr;
    return &p;
}
Prepared* Store::claim(std::uint32_t word,const void* list,std::uint32_t listBytes,std::uint32_t generation,std::uint32_t picture,
                       bool evict){
    if(!entries||!count)return nullptr;
    const unsigned own=(word&0xff)-1u;
    if(own<count){
        auto& p=entries[own];
        if(p.list==list&&p.listBytes==listBytes&&p.generation==generation&&(p.serial&0xffffff)==(word>>8))return &p;
    }
    // Not a slot that holds the same list for another tape's shape: two
    // packets that draw one list (each with its tape) keep a slot each.
    Prepared* chosen=nullptr;
    // A slot of the same list left by a tape made again: its shape stopped
    // drawing (two pictures), the other tape's shape of the list draws every
    // picture and keeps its slot.
    for(unsigned n=0;n<count&&!chosen;++n){
        auto& p=entries[n];
        if(p.list==list&&p.listBytes==listBytes&&p.generation==generation&&picture-p.lastPicture>=2&&
           std::int32_t(picture-p.lastPicture)>0)chosen=&p;
    }
    if(chosen)++stats.orphans;
    for(unsigned n=0;n<count&&!chosen;++n)if(!entries[n].list)chosen=&entries[n];
    if(!chosen){
        if(!evict)return nullptr;
        // The slot used longest ago, never one drawn in this picture.
        for(unsigned n=0;n<count;++n){
            auto& p=entries[n];
            if(p.lastPicture==picture)continue;
            if(!chosen||std::int32_t(p.lastPicture-chosen->lastPicture)<0)chosen=&p;
        }
        if(!chosen)return nullptr;
        ++stats.evictions;
    }
    // A new identity: the old shape's consumer word no longer answers.
    const std::uint32_t serial=(chosen->serial+1)&0xffffff;
    const std::uint32_t wordsAt=chosen->wordsAt,capacity=chosen->capacity;
    *chosen=Prepared{};
    chosen->serial=serial?serial:1;chosen->wordsAt=wordsAt;chosen->capacity=capacity;
    chosen->list=list;chosen->listBytes=listBytes;chosen->generation=generation;chosen->lastPicture=picture;
    chosen->restUntil=picture; // not resting (resting() compares within 2^31 pictures)
    return chosen;
}
bool Store::reserve(Prepared& p,std::uint32_t words){
    // In place when its storage holds the words (a new capture of the shape).
    if(words<=p.capacity){++stats.recycles;return true;}
    const std::uint32_t rounded=(words+63u)&~63u;
    if(rounded>poolWords)return false;
    if(poolWords-poolUsed<rounded){
        // A full pool: every prepared draw goes; captures start again.
        clear();
    }
    p.wordsAt=poolUsed;p.capacity=rounded;poolUsed+=rounded;
    return true;
}
void Store::clear(){
    for(unsigned n=0;n<count;++n){entries[n].valid=false;entries[n].wordsAt=0;entries[n].capacity=0;}
    poolUsed=0;++stats.clears;
}
unsigned Store::kept()const{
    unsigned n=0;
    for(unsigned i=0;i<count;++i)n+=entries[i].valid;
    return n;
}

namespace {
// A count in at most six characters: exact below 100000, then k, M, G, T, P
// (as pica_blocks.cpp's report writes them).
struct Count {
    char text[8];
    explicit Count(std::uint64_t value){
        static constexpr char units[]{0,'k','M','G','T','P'};
        unsigned unit=0;
        while(value>=100000&&unit+1<sizeof(units)){value/=1000;++unit;}
        if(value>=100000)value=99999;
        if(unit)std::snprintf(text,sizeof(text),"%lu%c",static_cast<unsigned long>(value),units[unit]);
        else std::snprintf(text,sizeof(text),"%lu",static_cast<unsigned long>(value));
    }
};
// A rate in at most six characters: two decimals below 10, one below 1000,
// then as a count.
struct Rate {
    char text[8];
    explicit Rate(double value){
        if(!(value>=0))value=0;
        if(value<9.995)std::snprintf(text,sizeof(text),"%.2f",value);
        else if(value<999.95)std::snprintf(text,sizeof(text),"%.1f",value);
        else std::memcpy(text,Count(static_cast<std::uint64_t>(std::min(value,1e18))).text,sizeof(text));
    }
};
}
const char* verifyVerdict(const Statistics& s){
    if(s.different)return "DIFFERENT";
    if(!s.equalDrawn)return "NO COVERAGE";
    // Compares that could not be made (unavailable) hide what they would
    // have found: below nine in ten made, the pass is partial.
    return verifyCoverage(s)<0.9?"PARTIAL":"PASS";
}
double verifyCoverage(const Statistics& s){
    const std::uint64_t asked=s.checked+s.verifySkipped;
    return asked?double(s.checked)/double(asked):0.0;
}
int formatReport(char* out,std::size_t size,unsigned line,Mode mode,const Statistics& s,const Store& store,double pictures,const Timing& time){
    if(!size)return 0;
    out[0]=0;
    const double n=pictures>=1?pictures:1;
    auto rate=[&](std::uint64_t count){return Rate(double(count)/n);};
    auto micro=[](double value){return Rate(value>=0&&value<1e5?value:0);};
    if(line==0){
        return std::snprintf(out,size,"Native Link PICA %s, %s pictures: %s shapes %s drawn %s culled a picture (skinned %s, %s of them native);"
                             " kept %u of %u, pool %lu of %lu KiB, textures proven again %s, lost %s\n",
                             modeName(mode),Count(static_cast<std::uint64_t>(std::min(n,1e18))).text,rate(s.seen).text,rate(s.drawn).text,
                             rate(s.culled).text,rate(s.skinSeen).text,rate(s.skinDrawn).text,store.kept(),store.slots(),
                             static_cast<unsigned long>(store.used()/256),static_cast<unsigned long>(store.capacity()/256),
                             Count(s.textureProofs).text,Count(s.surprises).text);
    }
    if(line==2){
        const double drawn=s.drawn?double(s.drawn):1;
        return std::snprintf(out,size,"Native Link PICA work: captures %s again %s, %s words a draw, rows %s fog %s konst %s a picture,"
                             " store again %s orphan %s evict %s clear %s\n",
                             Count(s.captures).text,Count(s.recaptures).text,Rate(double(s.wordsCopied)/drawn).text,
                             rate(s.rowsMade).text,rate(s.fogMade).text,rate(s.konstPlanned).text,
                             Count(s.recycles).text,Count(s.orphans).text,Count(s.evictions).text,Count(s.clears).text);
    }
    if(line==4){
        return std::snprintf(out,size,"Native Link PICA timed shapes (one in 32): drawn %s us x%s, culled %s us x%s, today's path %s us x%s\n",
                             micro(time.micro[0]).text,Count(time.shapes[0]).text,micro(time.micro[1]).text,Count(time.shapes[1]).text,
                             micro(time.micro[2]).text,Count(time.shapes[2]).text);
    }
    if(line==5){
        // No verdict without verify: a run that drew natively compared nothing.
        if(mode!=Mode::verify)return std::snprintf(out,size,"Native Link PICA verify: not run (mode %s)\n",modeName(mode));
        return std::snprintf(out,size,"Native Link PICA verify %s: compared %s (%u%%), equal %s (drawn %s, culled %s, runs>1 %s, skinned %s), different %s"
                             " (words %s, cull %s), unavailable %s\n",
                             verifyVerdict(s),Count(s.checked).text,unsigned(verifyCoverage(s)*100.0),Count(s.equal).text,Count(s.equalDrawn).text,Count(s.equalCulled).text,
                             Count(s.equalRuns).text,Count(s.equalSkinned).text,Count(s.different).text,Count(s.differentWords).text,Count(s.differentCull).text,
                             Count(s.verifySkipped).text);
    }
    // Line 1: today's path a picture by reason; line 3: refused captures.
    int at=std::snprintf(out,size,line==1?"Native Link PICA today's path a picture by reason:":"Native Link PICA captures refused:");
    const unsigned count=line==1?unsigned(Miss::count):unsigned(Refusal::count);
    for(unsigned m=0;m<count;++m){
        const std::uint64_t value=line==1?s.misses[m]:s.refusals[m];
        if(!value||at<0||std::size_t(at)+18>=size)continue;
        at+=std::snprintf(out+at,size-std::size_t(at)," %s %s",line==1?missNames[m]:refusalNames[m],line==1?rate(value).text:Count(value).text);
    }
    if(at>=0&&std::size_t(at)+2<size)at+=std::snprintf(out+at,size-std::size_t(at),"\n");
    return at;
}
}
