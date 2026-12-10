#pragma once
// Drawing side of the skin palette (runtime/skin_palette.hpp has the whole
// picture): a merged list's palette, as the game thread wrote it into the
// bank's XF words, placed into the rows of a multi-texture plan.
#include "gx_rigid_vertex.hpp"
#include "skin_palette.hpp"
#include <bit>
#include <cmath>

namespace dusk::native::gx {
// Why a merged draw was not planned (the plan of the drawing side; the
// group-by-group fallback then draws the list's groups).
enum class SkinRefusal : unsigned {header,program,lights,rows,matrix,decode,count};
// Places the palette of the merged list `generation` into `p`, a plan the
// multi-texture planner made with slot 0 as its first matrix: entry k at
// skin::row(k), position rows only (the shader's normal rows are the same
// rows, see skin_palette.hpp). False, `p` unusable for this draw: the bank
// holds no palette for this list, or the plan has rows the palette may not
// take (more than skin::maxLights lights, the units' rows, a projected unit,
// per-bone texgens, a warp, a third coordinate).
inline bool placeSkinPalette(const CommandRegisters& r,std::uint32_t generation,RigidVertexPlan& p,SkinRefusal* why=nullptr,
                             const skin::MergedHeader* header=nullptr){
    auto refuse=[&](SkinRefusal reason){if(why)*why=reason;return false;};
    if(!r.xfValid[skin::xfHeader]||!r.xfValid[skin::xfList]||(r.xf[skin::xfHeader]>>16)!=skin::headerMagic||r.xf[skin::xfList]!=generation)
        return refuse(SkinRefusal::header);
    const unsigned n=r.xf[skin::xfHeader]&0xffff;
    if(!n||n>skin::maxMatrices)return refuse(SkinRefusal::header);
    const unsigned base=header?header->paletteBase:skin::paletteRow;
    if(base!=skin::paletteRow&&base!=skin::eightLightRow)return refuse(SkinRefusal::header);
    if(header&&header->textureSelectors){
        const unsigned texgens=r.xf[0x103f]&15;
        if(!r.xfValid[0x103f]||!r.bpValid[0]||texgens!=(r.bp[0]&15)||
           !skin::unusedTextureSelectors(header->textureSelectors,texgens))
            return refuse(SkinRefusal::program);
    }
    if(!p.multiTexture||p.projectedTexture||p.multiProjected||p.pairedUnits||p.viewPositionTexgen||p.wideRecord||p.vertexWarp.enabled)
        return refuse(SkinRefusal::program);
    if(p.paletteBase()>base)return refuse(SkinRefusal::lights);
    // darkLights leaves black lights out of the rows; the palette still goes
    // only where it went before (the light rows the masks ask for), so the
    // same draws take it with the switch on and off.
    if(features::on(features::More::darkLights)&&
       19u+4u*(p.normalsUnused?1u:unsigned(__builtin_popcount(p.color.channels[p.litAlpha?1:0].mask&255u)))>base)
        return refuse(SkinRefusal::lights);
    if(skin::rowsReached(n,base)>p.paletteLimit()||skin::rowsReached(n,base)>p.uniforms.size())return refuse(SkinRefusal::rows);
    for(unsigned k=0;k<n;++k){
        const unsigned at=skin::xfMatrices+12*k,row=skin::row(k,base);
        for(unsigned i=0;i<12;++i){
            if(!r.xfValid[at+i])return refuse(SkinRefusal::matrix);
            const float value=std::bit_cast<float>(r.xf[at+i]);
            if(!std::isfinite(value)||std::abs(value)>1e8f)return refuse(SkinRefusal::matrix);
            p.uniforms[row+i/4][i%4]=value;
        }
    }
    p.matrixOffsets.fill(-1);p.normalOffsets.fill(-1);
    p.matrices=n;p.compactPalette=true;p.paletteEnd=std::max(skin::rowsReached(n,base),6u);
    p.skinEntries=std::uint8_t(n);
    p.skinPaletteBase=std::uint8_t(base);
    return true;
}
// A fresh translator plan starts with zero rows. The fixed skin layout can
// leave a gap between the live lights and entry 2. These rows are uploaded
// with the palette even though no vertex addresses them.
inline bool placeReusedSkinPalette(const CommandRegisters& r,std::uint32_t generation,RigidVertexPlan& p,const skin::MergedHeader* header=nullptr){
    if(!placeSkinPalette(r,generation,p,nullptr,header))return false;
    const unsigned end=std::min<unsigned>(p.paletteEnd,p.skinPaletteBase);
    for(unsigned row=p.paletteBase();row<end;++row)p.uniforms[row]={};
    return true;
}
// The matrix row byte a record of a merged draw carries for the vertex whose
// list byte is `index` (3k for entry k); -1 when it names no entry.
inline int skinRecordRow(const RigidVertexPlan& p,unsigned index){
    return index%3||index/3>=p.skinEntries?-1:int(skin::row(index/3,p.skinPaletteBase));
}
}
