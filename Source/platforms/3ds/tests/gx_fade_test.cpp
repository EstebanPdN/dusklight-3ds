// Rule "fade" (runtime/gx_fade.hpp, gx_blend_pica.hpp applyPicaFadeBlend):
// for every raster plan the route chosen, and for the routes that fade, the
// blend unit and combiner registers Citro3D receives, evaluated as the PICA
// would and compared with the picture the opacity asks for:
//   faded = opacity x (the draw as without the fade over the target)
//         + (1 - opacity) x target.
// Compiled against the installed Citro3D/libctru headers and the real
// applyPicaMaterial; no GPU execution claim.
#include "../gx_material_pica.hpp"
#include "../gx_blend_pica.hpp"
#include "../runtime/gx_fade.hpp"
#include <3ds/types.h>
#include <3ds/gpu/enums.h>
extern "C" {
#include <c3d/texenv.h>
}
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
using namespace dusk::native;
static C3D_TexEnv envs[6];
static std::array<unsigned,6> blendRegisters;
static u32 blendColor;
static unsigned blendColorCalls;
void C3D_AlphaBlend(GPU_BLENDEQUATION rgb,GPU_BLENDEQUATION alpha,GPU_BLENDFACTOR src,GPU_BLENDFACTOR dst,GPU_BLENDFACTOR srcAlpha,GPU_BLENDFACTOR dstAlpha){
    blendRegisters={unsigned(rgb),unsigned(alpha),unsigned(src),unsigned(dst),unsigned(srcAlpha),unsigned(dstAlpha)};
}
void C3D_BlendingColor(u32 color){blendColor=color;++blendColorCalls;}
C3D_TexEnv* C3D_GetTexEnv(int id){assert(id>=0&&id<6);return &envs[id];}
void C3D_TexEnvBufUpdate(int,int){}
void C3D_TexEnvBufColor(u32){}
static std::uint32_t seed=24;
static double unit(){seed=seed*1664525u+1013904223u;return double(seed>>24)/255.0;}
using Color=std::array<double,4>;
// The PICA blend unit: factor numbering of GPU_BLENDFACTOR, the constant
// colour from C3D_BlendingColor.
static double gpuFactor(unsigned f,const Color& s,const Color& d,unsigned c){
    const double k=double(blendColor>>24)/255.0;
    switch(f){
    case GPU_ZERO:return 0;case GPU_ONE:return 1;
    case GPU_SRC_COLOR:return s[c];case GPU_ONE_MINUS_SRC_COLOR:return 1-s[c];
    case GPU_DST_COLOR:return d[c];case GPU_ONE_MINUS_DST_COLOR:return 1-d[c];
    case GPU_SRC_ALPHA:return s[3];case GPU_ONE_MINUS_SRC_ALPHA:return 1-s[3];
    case GPU_DST_ALPHA:return d[3];case GPU_ONE_MINUS_DST_ALPHA:return 1-d[3];
    case GPU_CONSTANT_ALPHA:return k;case GPU_ONE_MINUS_CONSTANT_ALPHA:return 1-k;
    }
    assert(false);return 0;
}
static double blendChannel(const Color& s,const Color& d,unsigned c){
    const bool alpha=c==3;
    const double a=s[c]*gpuFactor(blendRegisters[alpha?4:2],s,d,c),b=d[c]*gpuFactor(blendRegisters[alpha?5:3],s,d,c);
    assert(blendRegisters[alpha?1:0]==GPU_BLEND_ADD);
    return std::clamp(a+b,0.,1.);
}
// GX: the plan's own blend of source s over target d, factors 0..7.
static double gxBlend(const gx::RasterPlan& p,const Color& s,const Color& d,unsigned c){
    if(!p.blend.mode)return s[c];
    auto f=[&](unsigned n,bool dest){
        switch(n){case 0:return 0.;case 1:return 1.;case 2:return dest?s[c]:d[c];case 3:return 1-(dest?s[c]:d[c]);
        case 4:return s[3];case 5:return 1-s[3];case 6:return d[3];case 7:return 1-d[3];}
        assert(false);return 0.;
    };
    return std::clamp(s[c]*f(p.blend.src,false)+d[c]*f(p.blend.dst,true),0.,1.);
}
int main(){
    // Routes: opaque draws blend by the constant whatever their alpha test;
    // source-alpha mixing and adding, and source-one adding or premultiplied
    // mixing, take the combiner stage while a stage is free; the rest keep.
    unsigned routes[4]{};
    for(unsigned mode=0;mode<3;++mode)for(unsigned src=0;src<8;++src)for(unsigned dst=0;dst<8;++dst)for(unsigned stages=1;stages<=6;++stages){
        gx::RasterPlan p;p.blend={std::uint8_t(mode!=0),std::uint8_t(src),std::uint8_t(dst),0};p.subtractBlend=mode==2;
        gx::PicaMaterialPlan m;m.stageCount=std::uint8_t(stages);
        const auto r=gx::fadeRoute(p,m);
        ++routes[unsigned(r)];
        if(mode==2)assert(r==gx::FadeRoute::kept);
        else if(mode==0)assert(r==gx::FadeRoute::constantBlend);
        else if(stages==6)assert(r==gx::FadeRoute::kept);
        else if(src==4&&(dst==5||dst==1))assert(r==gx::FadeRoute::combinerAlpha);
        else if(src==1&&(dst==1||dst==5))assert(r==gx::FadeRoute::combinerColor);
        else assert(r==gx::FadeRoute::kept);
    }
    assert(routes[0]==64*6&&routes[1]==2*5&&routes[2]==2*5);

    // The constant route: the blend unit mixes the draw with the target by
    // the opacity; a stored alpha is mixed the same way, an RGB8 target keeps
    // writing the source alpha (never stored there).
    unsigned blendCases=0;
    for(unsigned storage=0;storage<2;++storage)for(unsigned fade=0;fade<255;fade+=3){
        gx::RasterPlan p;p.storesAlpha=storage;p.depth.enabled=true;p.depth.write=true;p.alpha.comparison=6;p.alpha.reference=128;
        const gx::RasterPlan before=p;
        const unsigned calls=blendColorCalls;
        applyPicaFadeBlend(p,fade);
        assert(blendColorCalls==calls+1&&blendColor==(u32(fade)<<24));
        assert(!std::memcmp(&before,&p,sizeof(p))); // the plan (depth, alpha test) is not touched
        const double k=fade/255.0;
        for(unsigned n=0;n<32;++n){
            Color s,d;for(auto& v:s)v=unit();for(auto& v:d)v=unit();
            for(unsigned c=0;c<(storage?4u:3u);++c){
                const double expected=k*gxBlend(p,s,d,c)+(1-k)*d[c];
                assert(std::abs(blendChannel(s,d,c)-expected)<1e-12);++blendCases;
            }
            if(!storage)assert(blendRegisters[4]==GPU_ONE&&blendRegisters[5]==GPU_ZERO);
        }
    }

    // The combiner routes: the material's own stages untouched, one stage
    // after them that keeps the colour (alpha route) or scales it (colour
    // route) and scales the alpha; with the plan's own blend unit settings
    // the result is the faded picture, to the PICA's 8-bit combiner rounding.
    unsigned combinerCases=0;
    for(unsigned route=0;route<2;++route)for(unsigned stages=1;stages<6;++stages)for(unsigned fade=0;fade<255;fade+=5){
        gx::PicaMaterialPlan m;m.stageCount=std::uint8_t(stages);
        for(unsigned t=0;t<stages;++t){
            auto& st=m.stages[t];st.rgb.function=gx::MaterialFunction::modulate;st.alpha.function=gx::MaterialFunction::replace;
            st.rgb.inputs[0]={gx::MaterialSource::texture0,gx::MaterialOperand::color,false};
            st.rgb.inputs[1]={gx::MaterialSource::primary,gx::MaterialOperand::color,false};
            st.alpha.inputs[0]={gx::MaterialSource::texture0,gx::MaterialOperand::alpha,false};
            st.constant={std::uint8_t(t),2,3,4};
        }
        const auto faded=gx::fadedMaterial(m,fade,route==1);
        assert(faded.stageCount==stages+1);
        for(unsigned t=0;t<stages;++t)assert(!std::memcmp(&faded.stages[t],&m.stages[t],sizeof(m.stages[t])));
        std::memset(envs,0,sizeof(envs));
        applyPicaMaterial(faded);
        const auto& e=envs[stages];
        // Sources: previous, constant, previous; operands: colour / alpha.
        assert((e.srcRgb&0xff)==(GPU_PREVIOUS|(GPU_CONSTANT<<4))&&(e.srcAlpha&0xff)==(GPU_PREVIOUS|(GPU_CONSTANT<<4)));
        assert(e.funcRgb==(route?GPU_MODULATE:GPU_REPLACE)&&e.funcAlpha==GPU_MODULATE);
        assert((e.opRgb&0xff)==0&&(e.opAlpha&0xff)==0&&e.scaleRgb==0&&e.scaleAlpha==0);
        assert(e.color==u32(fade)*0x01010101u);
        // The draw's blend, then the PICA with the stage's output.
        gx::RasterPlan p;p.blend={1,std::uint8_t(route?1:4),std::uint8_t(fade%2?5:1),0};
        assert(gx::fadeRoute(p,m)==(route?gx::FadeRoute::combinerColor:gx::FadeRoute::combinerAlpha));
        applyPicaBlend(p);
        for(unsigned n=0;n<16;++n){
            Color s,d;for(auto& v:s)v=unit();for(auto& v:d)v=unit();
            // MODULATE in the combiner: (a x b) / 255 on 8-bit values.
            Color staged=s;
            const auto mul=[&](double v){return std::floor(v*255.0*fade/255.0+0.5)/255.0;};
            staged[3]=mul(s[3]);
            if(route)for(unsigned c=0;c<3;++c)staged[c]=mul(s[c]);
            for(unsigned c=0;c<3;++c){
                // Where the draw's own blend does not saturate, the faded
                // picture exactly; where an adding blend saturates, the
                // fade scales what it adds: between the target and the
                // unfaded result, never past it.
                const double full=gxBlend(p,s,d,c),actual=blendChannel(staged,d,c);
                const double sum=s[c]*(p.blend.src==4?s[3]:1.0)+d[c]*(p.blend.dst==5?1-s[3]:1.0);
                if(sum<=1.0){
                    const double expected=fade/255.0*full+(1-fade/255.0)*d[c];
                    assert(std::abs(actual-expected)<=2.0/255.0);
                }else assert(actual>=std::min(d[c],full)-2.0/255.0&&actual<=std::max(d[c],full)+2.0/255.0);
                ++combinerCases;
            }
        }
    }
    std::printf("gx_fade_test: ok (%u route cases, %u constant-blend channels, %u combiner channels)\n",
        routes[0]+routes[1]+routes[2]+routes[3],blendCases,combinerCases);
    return 0;
}
