#pragma once
// Rule "fade" (include/d/d_native_lod.h, switch `fade`): a draw issued with
// an opacity under 255 (the actor near the distance where the rules stop
// drawing it) is mixed with what lies behind it. The opacity travels with the
// draw like its shadow caster slot (gx_pica.cpp gxDrawFade) and is applied
// where a raster plan becomes PICA state (applyCommandState); nothing of the
// game's materials changes, and a draw with opacity 255 takes the original
// path.
#include "gx_raster_plan.hpp"
#include "gx_pica_material.hpp"
#include <cstdint>
namespace dusk::native::gx {
enum class FadeRoute : std::uint8_t {
    // A draw that does not blend: the blend unit mixes it with the target by
    // the blend constant (GPU_CONSTANT_ALPHA). Its alpha test reads its own
    // alpha and its combiner is untouched; depth test and write stay.
    constantBlend,
    // A draw that blends by its source alpha (mixing, or adding by alpha):
    // one more combiner stage multiplies that alpha by the opacity.
    combinerAlpha,
    // A draw whose source factor is one (adding, premultiplied mixing): the
    // stage multiplies colour and alpha.
    combinerColor,
    // Subtracting, multiplying or destination-reading blends, and blends
    // whose six combiner stages are all used: drawn as without the fade.
    kept,
};
// GX blend factors as RasterPlan keeps them: 0 zero, 1 one, 2 source or
// destination colour, 3 its inverse, 4 source alpha, 5 inverse source alpha,
// 6 destination alpha, 7 its inverse.
inline FadeRoute fadeRoute(const RasterPlan& p,const PicaMaterialPlan& m){
    if(p.subtractBlend)return FadeRoute::kept;
    if(!p.blend.mode)return FadeRoute::constantBlend;
    if(m.stageCount>=6)return FadeRoute::kept;
    const unsigned s=p.blend.src,d=p.blend.dst;
    if(s==4&&(d==5||d==1))return FadeRoute::combinerAlpha;
    if(s==1&&(d==1||d==5))return FadeRoute::combinerColor;
    return FadeRoute::kept;
}
// The material of a combiner route: its stages, then one that passes the
// colour (or multiplies it, `color`) and multiplies the alpha by `fade`/255.
// A stage after the material's last one runs anyway (Citro3D's pass-through):
// the PICA does no more work.
inline PicaMaterialPlan fadedMaterial(const PicaMaterialPlan& m,unsigned fade,bool color){
    PicaMaterialPlan out=m;
    auto& stage=out.stages[out.stageCount++];
    stage={};
    const MaterialInput previousColor{MaterialSource::previous,MaterialOperand::color,false};
    const MaterialInput previousAlpha{MaterialSource::previous,MaterialOperand::alpha,false};
    stage.rgb.function=color?MaterialFunction::modulate:MaterialFunction::replace;
    stage.rgb.inputs={previousColor,MaterialInput{MaterialSource::constant,MaterialOperand::color,false},previousColor};
    stage.alpha.function=MaterialFunction::modulate;
    stage.alpha.inputs={previousAlpha,MaterialInput{MaterialSource::constant,MaterialOperand::alpha,false},previousAlpha};
    const auto k=std::uint8_t(fade>255?255:fade);
    stage.constant={k,k,k,k};
    return out;
}
// What the drawing threads did with faded draws (gx_pica.cpp reportGxFade).
struct FadeCounts {
    std::uint32_t draws{},constantBlend{},combiner{},kept{},multipass{};
};
}
