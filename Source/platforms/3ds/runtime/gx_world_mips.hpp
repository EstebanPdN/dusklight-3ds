#pragma once
// worldMips (perf_features.hpp): which texture units of a draw are plain
// world-model samples that may read generated mip levels (texture_gx.hpp).
// Read from the registers of the draw itself, at every bind, so that the same
// image keeps its base level wherever the game samples it another way.
// Never: 2D (J2D, HUD, fonts) and particles, which are immediate draws, not
// shapes of a static display list; orthographic draws; colour or emboss ramps
// (texgen from a colour channel or a bump row); environment, projected and
// shadow lookups (texgen with a varying divisor, normals or binormals);
// indirect maps and every texture of a draw with an indirect
// stage or command (a warp reads coordinates, not a picture). Images the game
// can rewrite (copies, captures) never get levels (gx_texture_pica.cpp).
// affineShadeMips also admits a fixed position texgen with Q=1 on opaque
// geometry when the bound image is an immutable repeating colour texture.
#include "retained_draw.hpp"
#include "gx_commands.hpp"
#include "gx_world_mip_use.hpp"
#include <algorithm>
#include <cstdint>
#include "perf_features.hpp"

namespace dusk::native::gx {
// The draw: a shape of a static display list (J3D room and actor models), in
// perspective, with no indirect stage and no indirect command on its stages.
inline bool worldMipDraw(const CommandRegisters& r,bool staticList){
    if(!staticList||!r.xfValid[0x1026]||r.xf[0x1026]!=0||!r.bpValid[0x00])return false;
    const auto gen=r.bp[0x00];
    if((gen>>16)&7)return false;
    const unsigned stages=((gen>>10)&15)+1;
    for(unsigned s=0;s<stages;++s)if(!r.bpValid[0x10+s]||(r.bp[0x10+s]&0x1fffff))return false;
    return true;
}
// One coordinate: a regular 2x4 (ST) texgen of a vertex texture coordinate
// (rows 5..12) with the identity post matrix, not normalized.
inline bool worldMipCoordinate(const CommandRegisters& r,unsigned coordinate){
    if(coordinate>7||!r.xfValid[0x1040+coordinate]||!r.xfValid[0x1050+coordinate])return false;
    const auto config=r.xf[0x1040+coordinate],post=r.xf[0x1050+coordinate];
    const unsigned type=(config>>4)&7,row=(config>>7)&31,projective=(config>>1)&1;
    return type==0&&!projective&&row>=5&&row<=12&&(post&63)==61&&!((post>>8)&1);
}
// A 3x4 position texgen with Q=1 maps a continuous picture over the
// geometry. Real projectors have a varying divisor. A vertex matrix index,
// a post matrix or normalization could change that divisor.
inline bool worldMipAffinePosition(const CommandRegisters& r,unsigned coordinate){
    if(coordinate>7||!r.xfValid[0x1040+coordinate]||!r.xfValid[0x1050+coordinate]||
        !r.cpValid[0x50]||(r.cp[0x50]&(2u<<coordinate)))return false;
    // Only projection, input form, type and source row matter here. The
    // fields above bit 11 describe embossing, which a regular texgen ignores.
    const auto config=r.xf[0x1040+coordinate];
    const unsigned type=(config>>4)&7,row=(config>>7)&31;
    if(type||row||(config&6)!=6||r.xf[0x1050+coordinate]!=61)return false;
    if(!r.bpValid[0x40]||(r.bp[0x40]&17)!=17||!r.bpValid[0x41]||(r.bp[0x41]&11)!=8)return false;
    const unsigned slot=coordinate/4,shift=slot?6*(coordinate-4):6*(coordinate+1);
    if(!r.matrixIndexValid[slot])return false;
    const unsigned matrix=(r.matrixIndex[slot]>>shift)&63;
    if(matrix<30||matrix>=60||matrix%3)return false;
    const unsigned q=4*matrix+8;
    for(unsigned n=0;n<4;++n)if(!r.xfValid[q+n])return false;
    return !((r.xf[q]|r.xf[q+1]|r.xf[q+2])&0x7fffffffu)&&r.xf[q+3]==0x3f800000u;
}
// The alpha test (BP 0xF3) as one lower threshold: true when the alphas that
// pass are exactly [reference, 255] (reference 0: every alpha passes).
inline bool computeAlphaThreshold(std::uint32_t compare,std::uint8_t& reference){
    auto passes=[](unsigned function,unsigned ref,unsigned a){
        // GX comparison values are masks over less, equal and greater.
        const unsigned relation=a<ref?1u:a==ref?2u:4u;
        return (function&relation)!=0;
    };
    const unsigned ref0=compare&255,ref1=(compare>>8)&255,f0=(compare>>16)&7,f1=(compare>>19)&7,op=(compare>>22)&3;
    unsigned firstPass=256;
    int lastFail=-1;
    // Each comparison is constant between its reference and the nearest
    // adjacent boundaries, so these five starts cover the whole byte range.
    for(const unsigned a:{0u,ref0,std::min(ref0+1,255u),ref1,std::min(ref1+1,255u)}){
        const bool p0=passes(f0,ref0,a),p1=passes(f1,ref1,a);
        const bool pass=op==0?(p0&&p1):op==1?(p0||p1):op==2?(p0!=p1):(p0==p1);
        if(pass)firstPass=std::min(firstPass,a);
        else lastFail=std::max(lastFail,int(a));
    }
    if(firstPass==256||lastFail>=int(firstPass))return false;
    reference=std::uint8_t(firstPass);return true;
}
// Every bind of a world texture asks (worldMipUse), 150 to 220 times a
// picture in Ordon Village: 16 microseconds of emulator time each, a quarter
// of a recorded shape's whole texture step (Alpha 27 measurement). The
// answer depends on the 24 bits of the compare word alone and a picture uses
// a handful of them, so the last four asked on this thread are kept. Per
// thread: the second-core worker and the game thread both bind.
inline bool alphaThreshold(std::uint32_t compare,std::uint8_t& reference){
    if(!retainedDraw::compiled||!features::on(features::Id::retainedShapes))return computeAlphaThreshold(compare,reference);
    struct Kept {std::uint32_t compare{~0u};bool known{};std::uint8_t reference{};};
    static thread_local Kept kept[4];
    compare&=0xffffffu;
    auto& k=kept[(compare*0x9e3779b1u)>>30];
    if(k.compare!=compare){
        std::uint8_t found=0;
        k.known=computeAlphaThreshold(compare,found);k.reference=found;k.compare=compare;
    }
    if(k.known)reference=k.reference;
    return k.known;
}
// The use of the unit sampling through `coordinate` in a draw that passed
// worldMipDraw (false for any other draw).
inline GxWorldMipUse worldMipUse(const CommandRegisters& r,bool worldDraw,unsigned coordinate){
    GxWorldMipUse use{};
    if(!worldDraw)return use;
    use.world=worldMipCoordinate(r,coordinate);
    if(!use.world&&(!features::applies(features::Id::affineShadeMips)||!worldMipAffinePosition(r,coordinate)))return use;
    use.thresholdKnown=r.bpValid[0xf3]&&alphaThreshold(r.bp[0xf3],use.reference);
    use.affinePosition=!use.world&&use.thresholdKnown&&use.reference==0;
    use.opaqueDepth=use.thresholdKnown&&use.reference==0&&r.bpValid[0x40]&&r.bpValid[0x41]&&
        (r.bp[0x40]&17)==17&&(r.bp[0x41]&3)==0;
    return use;
}
}
