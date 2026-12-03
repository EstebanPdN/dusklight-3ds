// The second painter's written calls (gx_front.hpp): every GX entry point
// the game reaches, wrapped at link time (-Wl,--wrap=NAME; CMakeLists.txt
// reads the names from the FRONT_ lines below, so the list and the wrappers
// cannot part). On the thread that paints, while the painter paints, a
// wrapper writes its call for the front thread and returns; the front thread
// makes it through __real_NAME, the unchanged entry point. Everywhere else a
// wrapper calls __real_NAME at once (after taking the front end back if the
// front thread still owns it).
//
// Kinds:
//   FRONT_CALL   arguments by value: written as they are.
//   FRONT_BYTES  immediate-mode values and GXCmd: their bytes, in the
//                stream's byte form (big-endian, as the entry point writes
//                them), appended to a byte record.
//   FRONT_TAKE   the call returns what the bank, the registry or the GPU
//                holds, or waits for the GPU: the front end is taken back
//                first (counted by site) and the call made here.
//   FRONT_CUSTOM written by hand below: a pointer argument whose pointee is
//                copied into the record (a matrix, a light, a list), or kept
//                by address under the stack rule.
// The stack rule: a pointer into the game thread's stack is never kept for
// later (the caller's frame is gone when the front thread would read it): the
// call is made at once after a take. Every other kept pointer names game
// memory that stays as it is until the call is made (gx_front.hpp).
//
// Entry points that are pure (they read only their arguments: GXGetTexBufferSize,
// GXGetNumXfbLines, GXGetYScaleFactor, the light object setters that write
// the caller's GXLightObj) are not wrapped, nor the texture object getters
// (GXGetTexObjWidth...): the objects change only on the game thread (their
// setters are takes below), so the game reads them in program order.
#include "gx_front.hpp"
#include "gx_profile.hpp"
#include "helpers/native_paint_label.h"
#include "gx_stream.hpp"
#include "gx_state.hpp"
#include <dolphin/gx.h>
#include <dolphin/os.h>
#include <bit>
#include <cstdint>
#include <cstring>

namespace front=dusk::native::front;
namespace dusk::native {
void setGxDrawFade(unsigned fade);          // gx_pica.hpp
void selectGameShadowCaster(unsigned slot); // shadow_casters.hpp
}
namespace {
[[gnu::always_inline]] inline std::uintptr_t callerSite(const void* address){return front::siteOf(address);}
// The game thread's stack (gx_front_ctru.cpp sets it at start): a pointer
// in it is not kept.
}
namespace dusk::native::front {
std::uintptr_t gameStackLow{},gameStackHigh{};
bool onGameStack(const void* p){
    const auto a=reinterpret_cast<std::uintptr_t>(p);
    return a>=gameStackLow&&a<gameStackHigh;
}
}
namespace {
// Big-endian values of one immediate-mode call (what the entry point hands
// to CommandStream::writeValue or GXCmd).
struct Bytes {
    std::uint8_t b[16];unsigned n=0;
    void u8(std::uint8_t v){b[n++]=v;}
    void u16(std::uint16_t v){b[n++]=std::uint8_t(v>>8);b[n++]=std::uint8_t(v);}
    void u32(std::uint32_t v){u16(std::uint16_t(v>>16));u16(std::uint16_t(v));}
    void u64(std::uint64_t v){u32(std::uint32_t(v>>32));u32(std::uint32_t(v));}
    void f32(float v){u32(std::bit_cast<std::uint32_t>(v));}
};
// The call is written when this returns true.
[[gnu::always_inline]] inline bool writing(std::uintptr_t site){
    return front::recording||front::wantRecording(site);
}
// A record that does not fit (over half the ring): the front end is taken
// back and the caller makes the call.
[[gnu::always_inline]] inline void notWritten(std::uintptr_t site){front::theFront.take(front::EndCause::full,site);}
}

#define FRONT_CALL(name,params,args) \
    extern "C" void __real_##name params; \
    extern "C" void __wrap_##name params { \
        const auto site=callerSite(__builtin_return_address(0)); \
        if(writing(site)){if(front::defer<&__real_##name> args)return;notWritten(site);} \
        __real_##name args; \
    }
// A setter of a per-thread value the game thread reads itself while the
// front thread owns the front end: the fade, the shadow caster and the
// levels of detail of the shape drawn next, which duskNativeDrawShape writes
// with each shape (gx_command_draw.cpp). Written for the front thread like a
// FRONT_CALL, and `mirror` sets the game thread's own copy the same way, so
// both threads hold the same value at the same place among the calls (verify
// mode compares them at every shape the front thread makes and at every take).
#define FRONT_MIRROR(name,params,args,mirror) \
    extern "C" void __real_##name params; \
    extern "C" void __wrap_##name params { \
        const auto site=callerSite(__builtin_return_address(0)); \
        if(writing(site)){if(front::defer<&__real_##name> args){mirror;return;}notWritten(site);} \
        __real_##name args; \
    }
#define FRONT_BYTES(name,params,args,encode) \
    extern "C" void __real_##name params; \
    extern "C" void __wrap_##name params { \
        if(writing(callerSite(__builtin_return_address(0)))){Bytes o;encode;front::theFront.bytes(o.b,o.n);return;} \
        __real_##name args; \
    }
#define FRONT_TAKE(name,result,params,args) \
    extern "C" result __real_##name params; \
    extern "C" result __wrap_##name params { \
        if(front::gameSide&&front::theFront.owns())[[unlikely]] \
            front::theFront.take(front::EndCause::claim,callerSite(__builtin_return_address(0))); \
        return __real_##name args; \
    }
#define FRONT_CUSTOM(name,result,params) extern "C" result __real_##name params;

// ---- register setters: arguments by value ----
FRONT_CALL(GXSetAlphaCompare,(GXCompare c0,u8 r0,GXAlphaOp op,GXCompare c1,u8 r1),(c0,r0,op,c1,r1))
FRONT_CALL(GXSetAlphaUpdate,(GXBool enable),(enable))
FRONT_CALL(GXSetBlendMode,(GXBlendMode mode,GXBlendFactor src,GXBlendFactor dst,GXLogicOp op),(mode,src,dst,op))
FRONT_CALL(GXSetChanAmbColor,(GXChannelID channel,GXColor color),(channel,color))
FRONT_CALL(GXSetChanCtrl,(GXChannelID channel,GXBool enabled,GXColorSrc ambient,GXColorSrc material,u32 lights,GXDiffuseFn diffuse,GXAttnFn attenuation),
           (channel,enabled,ambient,material,lights,diffuse,attenuation))
FRONT_CALL(GXSetChanMatColor,(GXChannelID channel,GXColor color),(channel,color))
FRONT_CALL(GXSetClipMode,(GXClipMode mode),(mode))
FRONT_CALL(GXSetCoPlanar,(GXBool enable),(enable))
FRONT_CALL(GXSetColorUpdate,(GXBool enable),(enable))
FRONT_CALL(GXSetCopyClamp,(GXFBClamp clamp),(clamp))
FRONT_CALL(GXSetCopyClear,(GXColor color,u32 depth),(color,depth))
FRONT_CALL(GXSetCullMode,(GXCullMode mode),(mode))
FRONT_CALL(GXSetCurrentMtx,(u32 id),(id))
FRONT_CALL(GXSetDispCopyDst,(u16 width,u16 height),(width,height))
FRONT_CALL(GXSetDispCopyGamma,(GXGamma gamma),(gamma))
FRONT_CALL(GXSetDispCopySrc,(u16 left,u16 top,u16 width,u16 height),(left,top,width,height))
FRONT_CALL(GXSetDither,(GXBool enable),(enable))
FRONT_CALL(GXSetDstAlpha,(GXBool enable,u8 alpha),(enable,alpha))
FRONT_CALL(GXSetFog,(GXFogType type,f32 start,f32 end,f32 nearZ,f32 farZ,GXColor color),(type,start,end,nearZ,farZ,color))
FRONT_CALL(GXSetFogColor,(GXColor color),(color))
FRONT_CALL(GXSetIndTexCoordScale,(GXIndTexStageID stage,GXIndTexScale sScale,GXIndTexScale tScale),(stage,sScale,tScale))
FRONT_CALL(GXSetIndTexOrder,(GXIndTexStageID stage,GXTexCoordID coord,GXTexMapID map),(stage,coord,map))
FRONT_CALL(GXSetLineWidth,(u8 width,GXTexOffset offsets),(width,offsets))
FRONT_CALL(GXSetMisc,(GXMiscToken token,u32 value),(token,value))
FRONT_CALL(GXSetNumChans,(u8 count),(count))
FRONT_CALL(GXSetNumIndStages,(u8 count),(count))
FRONT_CALL(GXSetNumTevStages,(u8 count),(count))
FRONT_CALL(GXSetNumTexGens,(u8 count),(count))
FRONT_CALL(GXSetPixelFmt,(GXPixelFmt format,GXZFmt16 zFormat),(format,zFormat))
FRONT_CALL(GXSetPointSize,(u8 size,GXTexOffset offsets),(size,offsets))
FRONT_CALL(GXSetScissor,(u32 x,u32 y,u32 w,u32 h),(x,y,w,h))
FRONT_CALL(GXSetTevAlphaIn,(GXTevStageID stage,GXTevAlphaArg a,GXTevAlphaArg b,GXTevAlphaArg c,GXTevAlphaArg d),(stage,a,b,c,d))
FRONT_CALL(GXSetTevAlphaOp,(GXTevStageID stage,GXTevOp op,GXTevBias bias,GXTevScale scale,GXBool clamp,GXTevRegID output),(stage,op,bias,scale,clamp,output))
FRONT_CALL(GXSetTevColor,(GXTevRegID id,GXColor color),(id,color))
FRONT_CALL(GXSetTevColorIn,(GXTevStageID stage,GXTevColorArg a,GXTevColorArg b,GXTevColorArg c,GXTevColorArg d),(stage,a,b,c,d))
FRONT_CALL(GXSetTevColorOp,(GXTevStageID stage,GXTevOp op,GXTevBias bias,GXTevScale scale,GXBool clamp,GXTevRegID output),(stage,op,bias,scale,clamp,output))
FRONT_CALL(GXSetTevColorS10,(GXTevRegID id,GXColorS10 c),(id,c))
FRONT_CALL(GXSetTevDirect,(GXTevStageID stage),(stage))
FRONT_CALL(GXSetTevIndirect,(GXTevStageID stage,GXIndTexStageID indirect,GXIndTexFormat format,GXIndTexBiasSel bias,GXIndTexMtxID matrix,
           GXIndTexWrap wrapS,GXIndTexWrap wrapT,GXBool add,GXBool lod,GXIndTexAlphaSel alpha),(stage,indirect,format,bias,matrix,wrapS,wrapT,add,lod,alpha))
FRONT_CALL(GXSetTevKAlphaSel,(GXTevStageID stage,GXTevKAlphaSel selection),(stage,selection))
FRONT_CALL(GXSetTevKColor,(GXTevKColorID id,GXColor color),(id,color))
FRONT_CALL(GXSetTevKColorSel,(GXTevStageID stage,GXTevKColorSel selection),(stage,selection))
FRONT_CALL(GXSetTevOp,(GXTevStageID stage,GXTevMode operation),(stage,operation))
FRONT_CALL(GXSetTevOrder,(GXTevStageID stage,GXTexCoordID coordinate,GXTexMapID texture,GXChannelID channel),(stage,coordinate,texture,channel))
FRONT_CALL(GXSetTevSwapMode,(GXTevStageID stage,GXTevSwapSel raster,GXTevSwapSel texture),(stage,raster,texture))
FRONT_CALL(GXSetTevSwapModeTable,(GXTevSwapSel table,GXTevColorChan r,GXTevColorChan g,GXTevColorChan b,GXTevColorChan a),(table,r,g,b,a))
FRONT_CALL(GXSetTexCoordBias,(GXTexCoordID coord,GXBool se,GXBool te),(coord,se,te))
FRONT_CALL(GXSetTexCoordCylWrap,(GXTexCoordID coord,GXBool se,GXBool te),(coord,se,te))
FRONT_CALL(GXSetTexCoordGen2,(GXTexCoordID destination,GXTexGenType function,GXTexGenSrc source,u32 matrix,GXBool normalize,u32 postMatrix),
           (destination,function,source,matrix,normalize,postMatrix))
FRONT_CALL(GXSetTexCoordScaleManually,(GXTexCoordID coord,GXBool enable,u16 ss,u16 ts),(coord,enable,ss,ts))
FRONT_CALL(GXSetTexCopyDst,(u16 width,u16 height,GXTexFmt format,GXBool mipmap),(width,height,format,mipmap))
FRONT_CALL(GXSetTexCopySrc,(u16 left,u16 top,u16 width,u16 height),(left,top,width,height))
FRONT_CALL(GXSetViewport,(f32 x,f32 y,f32 w,f32 h,f32 n,f32 f),(x,y,w,h,n,f))
FRONT_CALL(GXSetVtxAttrFmt,(GXVtxFmt format,GXAttr attribute,GXCompCnt count,GXCompType type,u8 fraction),(format,attribute,count,type,fraction))
FRONT_CALL(GXSetVtxDesc,(GXAttr attribute,GXAttrType type),(attribute,type))
FRONT_CALL(GXSetZCompLoc,(GXBool before),(before))
FRONT_CALL(GXSetZMode,(GXBool enabled,GXCompare compare,GXBool write),(enabled,compare,write))
FRONT_CALL(GXSetZTexture,(GXZTexOp op,GXTexFmt format,u32 bias),(op,format,bias))
FRONT_CALL(GXEnableTexOffsets,(GXTexCoordID coordinate,GXBool line,GXBool point),(coordinate,line,point))
FRONT_CALL(GXClearVtxDesc,(),())
// ---- draws, copies, caches, targets ----
FRONT_CALL(GXBegin,(GXPrimitive primitive,GXVtxFmt format,u16 count),(primitive,format,count))
FRONT_CALL(GXEnd,(),())
FRONT_CALL(GXInvalidateVtxCache,(),())
FRONT_CALL(GXInvalidateTexAll,(),())
FRONT_CALL(GXFlush,(),())
FRONT_CALL(GXPixModeSync,(),())
FRONT_CALL(GXNativeLoadIndx,(u8 cmd,u16 indx,u16 addr),(cmd,indx,addr))
FRONT_CALL(GXNativeMergeImmediate,(int enabled),(enabled))
FRONT_CALL(GXNativeOptionalCopy,(),())
FRONT_CALL(GXCreateFrameBuffer,(u32 width,u32 height),(width,height))
FRONT_CALL(GXRestoreFrameBuffer,(),())
FRONT_CALL(GXCopyDisp,(void* identity,GXBool doClear),(identity,doClear))
// ---- the native hooks the game's draw code calls (gx_command_draw.cpp,
// gx_pica.cpp, gx_texture_pica.cpp, screen_tape_ctru.cpp) ----
FRONT_CALL(duskNativeDeferRuns,(int on),(on))
FRONT_CALL(duskNativeArraysStable,(int on),(on))
FRONT_MIRROR(duskNativeDrawFade,(unsigned fade),(fade),dusk::native::setGxDrawFade(fade))
FRONT_MIRROR(duskNativeShadowCaster,(unsigned slot),(slot),dusk::native::selectGameShadowCaster(slot))
FRONT_MIRROR(duskNativeLodSelect,(const void* group,unsigned sceneLevel,unsigned shadowLevel),(group,sceneLevel,shadowLevel),
             __real_duskNativeLodSelect(group,sceneLevel,shadowLevel))
FRONT_CALL(duskNativeStaticGeometry,(std::uint32_t generation,const void* list),(generation,list))
FRONT_CALL(duskNativeSceneryTexture,(const void* image,bool add),(image,add))
FRONT_CALL(duskScreenTapeRest,(const void* screen),(screen))
FRONT_CALL(duskScreenTapeForget,(const void* screen),(screen))
FRONT_CALL(duskScreenTapeVolatileTexture,(unsigned long long handle),(handle))

// ---- immediate-mode values and GXCmd: bytes ----
FRONT_BYTES(GXCmd1u8,(u8 value),(value),o.u8(value))
FRONT_BYTES(GXCmd1u16,(u16 value),(value),o.u16(value))
FRONT_BYTES(GXCmd1u32,(u32 value),(value),o.u32(value))
FRONT_BYTES(GXCmd1u64,(u64 value),(value),o.u64(value))
FRONT_BYTES(GXPosition3f32,(f32 x,f32 y,f32 z),(x,y,z),(o.f32(x),o.f32(y),o.f32(z)))
FRONT_BYTES(GXPosition2f32,(f32 x,f32 y),(x,y),(o.f32(x),o.f32(y)))
FRONT_BYTES(GXPosition3u16,(u16 x,u16 y,u16 z),(x,y,z),(o.u16(x),o.u16(y),o.u16(z)))
FRONT_BYTES(GXPosition3s16,(s16 x,s16 y,s16 z),(x,y,z),(o.u16(u16(x)),o.u16(u16(y)),o.u16(u16(z))))
FRONT_BYTES(GXPosition3u8,(u8 x,u8 y,u8 z),(x,y,z),(o.u8(x),o.u8(y),o.u8(z)))
FRONT_BYTES(GXPosition3s8,(s8 x,s8 y,s8 z),(x,y,z),(o.u8(u8(x)),o.u8(u8(y)),o.u8(u8(z))))
FRONT_BYTES(GXPosition2u16,(u16 x,u16 y),(x,y),(o.u16(x),o.u16(y)))
FRONT_BYTES(GXPosition2s16,(s16 x,s16 y),(x,y),(o.u16(u16(x)),o.u16(u16(y))))
FRONT_BYTES(GXPosition2u8,(u8 x,u8 y),(x,y),(o.u8(x),o.u8(y)))
FRONT_BYTES(GXPosition2s8,(s8 x,s8 y),(x,y),(o.u8(u8(x)),o.u8(u8(y))))
FRONT_BYTES(GXPosition1x16,(u16 i),(i),o.u16(i))
FRONT_BYTES(GXPosition1x8,(u8 i),(i),o.u8(i))
FRONT_BYTES(GXNormal3f32,(f32 x,f32 y,f32 z),(x,y,z),(o.f32(x),o.f32(y),o.f32(z)))
FRONT_BYTES(GXNormal3s16,(s16 x,s16 y,s16 z),(x,y,z),(o.u16(u16(x)),o.u16(u16(y)),o.u16(u16(z))))
FRONT_BYTES(GXNormal3s8,(s8 x,s8 y,s8 z),(x,y,z),(o.u8(u8(x)),o.u8(u8(y)),o.u8(u8(z))))
FRONT_BYTES(GXNormal1x16,(u16 i),(i),o.u16(i))
FRONT_BYTES(GXNormal1x8,(u8 i),(i),o.u8(i))
FRONT_BYTES(GXColor1u32,(u32 color),(color),o.u32(color))
FRONT_BYTES(GXColor4u8,(u8 r,u8 g,u8 b,u8 a),(r,g,b,a),(o.u8(r),o.u8(g),o.u8(b),o.u8(a)))
FRONT_BYTES(GXColor3u8,(u8 r,u8 g,u8 b),(r,g,b),(o.u8(r),o.u8(g),o.u8(b)))
FRONT_BYTES(GXColor1u16,(u16 c),(c),o.u16(c))
FRONT_BYTES(GXColor1x16,(u16 i),(i),o.u16(i))
FRONT_BYTES(GXColor1x8,(u8 i),(i),o.u8(i))
FRONT_BYTES(GXTexCoord2f32,(f32 u,f32 v),(u,v),(o.f32(u),o.f32(v)))
FRONT_BYTES(GXTexCoord2s16,(s16 u,s16 v),(u,v),(o.u16(u16(u)),o.u16(u16(v))))
FRONT_BYTES(GXTexCoord2u16,(u16 u,u16 v),(u,v),(o.u16(u),o.u16(v)))
FRONT_BYTES(GXTexCoord2u8,(u8 u,u8 v),(u,v),(o.u8(u),o.u8(v)))
FRONT_BYTES(GXTexCoord2s8,(s8 u,s8 v),(u,v),(o.u8(u8(u)),o.u8(u8(v))))
FRONT_BYTES(GXTexCoord1f32,(f32 u),(u),o.f32(u))
FRONT_BYTES(GXTexCoord1u16,(u16 u),(u),o.u16(u))
FRONT_BYTES(GXTexCoord1s16,(s16 u),(u),o.u16(u16(u)))
FRONT_BYTES(GXTexCoord1u8,(u8 u),(u),o.u8(u))
FRONT_BYTES(GXTexCoord1s8,(s8 u),(u),o.u8(u8(u)))
FRONT_BYTES(GXTexCoord1x16,(u16 i),(i),o.u16(i))
FRONT_BYTES(GXTexCoord1x8,(u8 i),(i),o.u8(i))

// ---- what returns the bank's, the registry's or the GPU's state, or waits
// for the GPU: the front end is taken back first ----
FRONT_TAKE(GXGetProjectionv,void,(f32* output),(output))
FRONT_TAKE(GXGetScissor,void,(u32* x,u32* y,u32* width,u32* height),(x,y,width,height))
FRONT_TAKE(GXGetViewportv,void,(f32* output),(output))
FRONT_TAKE(GXGetVtxAttrFmt,void,(GXVtxFmt format,GXAttr attr,GXCompCnt* count,GXCompType* type,u8* fraction),(format,attr,count,type,fraction))
FRONT_TAKE(GXGetVtxAttrFmtv,void,(GXVtxFmt format,GXVtxAttrFmtList* output),(format,output))
FRONT_TAKE(GXGetVtxDesc,void,(GXAttr attribute,GXAttrType* output),(attribute,output))
FRONT_TAKE(GXGetVtxDescv,void,(GXVtxDescList* output),(output))
FRONT_TAKE(GXPeekZ,void,(u16 x,u16 y,u32* output),(x,y,output))
FRONT_CUSTOM(GXDrawDone,void,())
FRONT_CUSTOM(GXSetDrawDone,void,())
FRONT_TAKE(GXSetDispCopyYScale,u32,(f32 scale),(scale))
FRONT_TAKE(GXSetDrawDoneCallback,GXDrawDoneCallback,(GXDrawDoneCallback callback),(callback))
FRONT_TAKE(GXGetGPStatus,void,(GXBool* high,GXBool* low,GXBool* readIdle,GXBool* cmdIdle,GXBool* breakpoint),(high,low,readIdle,cmdIdle,breakpoint))
FRONT_TAKE(GXAbortFrame,void,(),())
FRONT_TAKE(GXInit,GXFifoObj*,(void* base,u32 size),(base,size))
FRONT_TAKE(GXInitFifoBase,void,(GXFifoObj* fifo,void* base,u32 size),(fifo,base,size))
FRONT_TAKE(GXInitFifoPtrs,void,(GXFifoObj* fifo,void* r,void* w),(fifo,r,w))
FRONT_TAKE(GXSaveCPUFifo,void,(GXFifoObj* fifo),(fifo))
FRONT_TAKE(GXGetCurrentGXThread,OSThread*,(),())
FRONT_TAKE(GXSetCurrentGXThread,OSThread*,(),())
// A copy's image leaves the texture registrations: changed on the game thread only.
FRONT_TAKE(GXDestroyCopyTex,void,(void* identity),(identity))
FRONT_TAKE(duskNativeSkinDrawReport,void,(),())
FRONT_TAKE(duskScreenTapeBegin,int,(const void* screen,unsigned long fingerprintA,unsigned long fingerprintB,int recordable),
           (screen,fingerprintA,fingerprintB,recordable))
FRONT_TAKE(duskScreenTapeEnd,int,(),())
FRONT_TAKE(duskHudTapeEnd,void,(),())

// ---- written by hand ----
// The entry points written by hand below.
FRONT_CUSTOM(GXLoadPosMtxImm,void,(const void* matrix,u32 id))
FRONT_CUSTOM(GXLoadNrmMtxImm,void,(const void* matrix,u32 id))
FRONT_CUSTOM(GXLoadTexMtxImm,void,(const void* matrix,u32 id,GXTexMtxType type))
FRONT_CUSTOM(GXSetProjection,void,(const void* matrix,GXProjectionType type))
FRONT_CUSTOM(GXSetProjectionv,void,(const f32* input))
FRONT_CUSTOM(GXSetIndTexMtx,void,(GXIndTexMtxID matrix,const void* data,s8 exponent))
FRONT_CUSTOM(GXSetFogRangeAdj,void,(GXBool enable,u16 center,GXFogAdjTable* table))
FRONT_CUSTOM(GXSetCopyFilter,void,(GXBool aa,u8 pattern[12][2],GXBool vertical,u8 filter[7]))
FRONT_CUSTOM(GXLoadLightObjImm,void,(GXLightObj* object,GXLightID id))
FRONT_CUSTOM(GXSetVtxDescv,void,(GXVtxDescList* list))
FRONT_CUSTOM(GXSetVtxAttrFmtv,void,(GXVtxFmt format,const GXVtxAttrFmtList* list))
FRONT_CUSTOM(GXBeginIndexed,void,(GXVtxFmt format,u16 count,const u16* indices,u32 indexCount))
FRONT_CUSTOM(GXNativeLoadXf,void,(u16 address,const u32* values,u32 count))
FRONT_CUSTOM(GXCallDisplayList,void,(const void* data,u32 size))
FRONT_CUSTOM(duskNativeLoadCurrentMtx,bool,(u32 a,u32 b))
namespace {
struct M34 {float m[12];};struct M44 {float m[16];};struct F11 {float m[11];};struct F7 {float m[7];};struct F6 {float m[6];};
struct TexMtx {float m[12];std::uint32_t count;};
void loadPosMtx(M34 v,u32 id){__real_GXLoadPosMtxImm(v.m,id);}
void loadNrmMtx(F11 v,u32 id){float m[12]{};std::memcpy(m,v.m,sizeof(v.m));__real_GXLoadNrmMtxImm(m,id);}
void loadTexMtx(TexMtx v,u32 id,GXTexMtxType type){__real_GXLoadTexMtxImm(v.m,id,type);}
void setProjection(M44 v,GXProjectionType type){__real_GXSetProjection(v.m,type);}
void setProjectionv(F7 v){__real_GXSetProjectionv(v.m);}
void setIndTexMtx(GXIndTexMtxID id,F6 v,s8 exponent){__real_GXSetIndTexMtx(id,v.m,exponent);}
struct FogTable {GXFogAdjTable table;bool present;};
void setFogRangeAdj(GXBool enable,u16 center,FogTable t){__real_GXSetFogRangeAdj(enable,center,t.present?&t.table:nullptr);}
struct CopyFilter {u8 pattern[12][2];u8 filter[7];bool pattern_,filter_;};
void setCopyFilter(GXBool aa,CopyFilter c,GXBool vertical){
    __real_GXSetCopyFilter(aa,c.pattern_?c.pattern:nullptr,vertical,c.filter_?c.filter:nullptr);
}
struct Light {std::uint8_t bytes[64];};
void loadLight(Light l,GXLightID id){GXLightObj object;std::memcpy(&object,l.bytes,sizeof(object));__real_GXLoadLightObjImm(&object,id);}
}
extern "C" void __wrap_GXLoadPosMtxImm(const void* matrix,u32 id){
    const auto site=callerSite(__builtin_return_address(0));
    if(matrix&&writing(site)){M34 v;std::memcpy(v.m,matrix,sizeof(v.m));if(front::defer<&loadPosMtx>(v,id))return;notWritten(site);}
    __real_GXLoadPosMtxImm(matrix,id);
}
extern "C" void __wrap_GXLoadNrmMtxImm(const void* matrix,u32 id){
    // gx_transform_commands.cpp reads the first eleven values (3x4, the
    // translation column left out).
    const auto site=callerSite(__builtin_return_address(0));
    if(matrix&&writing(site)){F11 v;std::memcpy(v.m,matrix,sizeof(v.m));if(front::defer<&loadNrmMtx>(v,id))return;notWritten(site);}
    __real_GXLoadNrmMtxImm(matrix,id);
}
extern "C" void __wrap_GXLoadTexMtxImm(const void* matrix,u32 id,GXTexMtxType type){
    const auto site=callerSite(__builtin_return_address(0));
    if(matrix&&writing(site)){
        TexMtx v{};v.count=type==GX_MTX2x4?8:12;std::memcpy(v.m,matrix,v.count*sizeof(float));
        if(front::defer<&loadTexMtx>(v,id,type))return;notWritten(site);
    }
    __real_GXLoadTexMtxImm(matrix,id,type);
}
extern "C" void __wrap_GXSetProjection(const void* matrix,GXProjectionType type){
    const auto site=callerSite(__builtin_return_address(0));
    if(matrix&&writing(site)){M44 v;std::memcpy(v.m,matrix,sizeof(v.m));if(front::defer<&setProjection>(v,type))return;notWritten(site);}
    __real_GXSetProjection(matrix,type);
}
extern "C" void __wrap_GXSetProjectionv(const f32* input){
    const auto site=callerSite(__builtin_return_address(0));
    if(input&&writing(site)){F7 v;std::memcpy(v.m,input,sizeof(v.m));if(front::defer<&setProjectionv>(v))return;notWritten(site);}
    __real_GXSetProjectionv(input);
}
extern "C" void __wrap_GXSetIndTexMtx(GXIndTexMtxID matrix,const void* data,s8 exponent){
    const auto site=callerSite(__builtin_return_address(0));
    if(data&&writing(site)){F6 v;std::memcpy(v.m,data,sizeof(v.m));if(front::defer<&setIndTexMtx>(matrix,v,exponent))return;notWritten(site);}
    __real_GXSetIndTexMtx(matrix,data,exponent);
}
extern "C" void __wrap_GXSetFogRangeAdj(GXBool enable,u16 center,GXFogAdjTable* table){
    const auto site=callerSite(__builtin_return_address(0));
    if(writing(site)){
        FogTable t{};t.present=table!=nullptr;if(table)t.table=*table;
        if(front::defer<&setFogRangeAdj>(enable,center,t))return;notWritten(site);
    }
    __real_GXSetFogRangeAdj(enable,center,table);
}
extern "C" void __wrap_GXSetCopyFilter(GXBool aa,u8 pattern[12][2],GXBool vertical,u8 filter[7]){
    const auto site=callerSite(__builtin_return_address(0));
    if(writing(site)){
        CopyFilter c{};c.pattern_=pattern!=nullptr;c.filter_=filter!=nullptr;
        if(pattern)std::memcpy(c.pattern,pattern,sizeof(c.pattern));
        if(filter)std::memcpy(c.filter,filter,sizeof(c.filter));
        if(front::defer<&setCopyFilter>(aa,c,vertical))return;notWritten(site);
    }
    __real_GXSetCopyFilter(aa,pattern,vertical,filter);
}
extern "C" void __wrap_GXLoadLightObjImm(GXLightObj* object,GXLightID id){
    const auto site=callerSite(__builtin_return_address(0));
    if(object&&writing(site)){Light l;std::memcpy(l.bytes,object,sizeof(l.bytes));if(front::defer<&loadLight>(l,id))return;notWritten(site);}
    __real_GXLoadLightObjImm(object,id);
}
// Lists ended by GX_VA_NULL: copied entry by entry (at most every attribute
// once and the end), then set by the unchanged entry point.
namespace {
constexpr unsigned listMost=GX_VA_MAX_ATTR+1;
struct DescList {GXVtxDescList entries[listMost];};
struct FormatList {GXVtxAttrFmtList entries[listMost];};
void setDescList(DescList l){__real_GXSetVtxDescv(l.entries);}
void setFormatList(GXVtxFmt format,FormatList l){__real_GXSetVtxAttrFmtv(format,l.entries);}
}
extern "C" void __wrap_GXSetVtxDescv(GXVtxDescList* list){
    const auto site=callerSite(__builtin_return_address(0));
    if(list&&writing(site)){
        DescList l{};unsigned n=0;
        for(;n<listMost-1&&list[n].attr!=GX_VA_NULL;++n)l.entries[n]=list[n];
        l.entries[n]={GX_VA_NULL,GX_NONE};
        // An unterminated list is the entry point's failure: made here.
        if(n<listMost-1||list[n].attr==GX_VA_NULL){if(front::defer<&setDescList>(l))return;notWritten(site);}
        else front::theFront.take(front::EndCause::claim,site);
    }
    __real_GXSetVtxDescv(list);
}
extern "C" void __wrap_GXSetVtxAttrFmtv(GXVtxFmt format,const GXVtxAttrFmtList* list){
    const auto site=callerSite(__builtin_return_address(0));
    if(list&&writing(site)){
        FormatList l{};unsigned n=0;
        for(;n<listMost-1&&list[n].attr!=GX_VA_NULL;++n)l.entries[n]=list[n];
        l.entries[n]={GX_VA_NULL,GX_POS_XYZ,GX_F32,0};
        if(n<listMost-1||list[n].attr==GX_VA_NULL){if(front::defer<&setFormatList>(format,l))return;notWritten(site);}
        else front::theFront.take(front::EndCause::claim,site);
    }
    __real_GXSetVtxAttrFmtv(format,list);
}
// Indices of an indexed draw: copied (the entry point copies them into the
// stream at once too).
namespace {
void beginIndexed(const std::uint32_t* words,std::uint32_t){
    const auto format=GXVtxFmt(words[0]);const auto count=u16(words[1]);const u32 indexCount=words[2];
    __real_GXBeginIndexed(format,count,reinterpret_cast<const u16*>(words+3),indexCount);
}
}
extern "C" void __wrap_GXBeginIndexed(GXVtxFmt format,u16 count,const u16* indices,u32 indexCount){
    const auto site=callerSite(__builtin_return_address(0));
    if(indices&&indexCount&&writing(site)){
        auto& f=front::theFront;
        const std::size_t words=3+(std::size_t(indexCount)*2+3)/4;
        if(auto* at=f.reserve(words)){
            at[0]=u32(format);at[1]=count;at[2]=indexCount;std::memcpy(at+3,indices,std::size_t(indexCount)*2);
            f.publish(&beginIndexed,words);return;
        }
        notWritten(site);
    }
    __real_GXBeginIndexed(format,count,indices,indexCount);
}
// XF words (J3D's palette rows and matrices): copied.
namespace {
void loadXf(const std::uint32_t* words,std::uint32_t){__real_GXNativeLoadXf(u16(words[0]),words+2,words[1]);}
}
extern "C" void __wrap_GXNativeLoadXf(u16 address,const u32* values,u32 count){
    const auto site=callerSite(__builtin_return_address(0));
    if(values&&count&&writing(site)){
        auto& f=front::theFront;
        if(auto* at=f.reserve(2+count)){
            at[0]=address;at[1]=count;std::memcpy(at+2,values,count*sizeof(u32));
            f.publish(&loadXf,2+count);return;
        }
        notWritten(site);
    }
    __real_GXNativeLoadXf(address,values,count);
}
// A texture copy names the game code that asked for it (gx_copy_execution.cpp
// copyTexFor): the front thread makes it for the game thread's caller.
FRONT_CUSTOM(GXCopyTex,void,(void* identity,GXBool doClear))
namespace dusk::native {void copyTexFor(void* identity,GXBool doClear,const void* caller);}
extern "C" void __wrap_GXCopyTex(void* identity,GXBool doClear){
    const void* const caller=__builtin_extract_return_addr(__builtin_return_address(0));
    const auto site=callerSite(__builtin_return_address(0));
    if(writing(site)){if(front::defer<&dusk::native::copyTexFor>(identity,doClear,caller))return;notWritten(site);}
    dusk::native::copyTexFor(identity,doClear,caller);
}
// GXDrawDone and GXSetDrawDone (gx_gpu_sync.cpp finishDraw): without the
// SD's gx-sync-wait.txt they wait for nothing; they flush the stream and call
// JUT's draw-done callback, which only rotates the game's XFB bookkeeping.
// The flush is written for the front thread in its place among the calls and
// the callback runs here, at this point of the game's order, as it does
// without the second painter (JFWDisplay::endFrame calls one each picture: a
// take there made the painter's end wait for the front thread). With the sync
// waits on they wait for the GPU: the front end comes back first.
namespace dusk::native {bool nativeGxSyncWaits();GXDrawDoneCallback gxDrawDoneCallback();}
namespace {
void drawDone(void (*real)(),std::uintptr_t site){
    if(!dusk::native::nativeGxSyncWaits()&&writing(site)){
        if(front::defer<&__real_GXFlush>()){
            if(const auto callback=dusk::native::gxDrawDoneCallback())callback();
            return;
        }
        notWritten(site);
    }
    if(front::gameSide&&front::theFront.owns())[[unlikely]]front::theFront.take(front::EndCause::gpu,site);
    real();
}
}
extern "C" void __wrap_GXDrawDone(){drawDone(&__real_GXDrawDone,callerSite(__builtin_return_address(0)));}
extern "C" void __wrap_GXSetDrawDone(){drawDone(&__real_GXSetDrawDone,callerSite(__builtin_return_address(0)));}
// ---- pointers kept by address (stack rule) ----
// Display lists: game resources and J3D's double-buffered lists. Verify mode
// sums the list's bytes when the call is written and when it is made.
namespace {
std::uint32_t bytesSum(const void* data,std::uint32_t size){
    const auto* b=static_cast<const std::uint8_t*>(data);std::uint32_t h=0x811C9DC5u;
    for(std::uint32_t i=0;i<size;++i)h=(h^b[i])*16777619u;
    return h;
}
void callListChecked(const void* data,u32 size,std::uint32_t sum){
    if(data&&bytesSum(data,size)!=sum)front::noteStalePointee();
    __real_GXCallDisplayList(data,size);
}
// A kept pointer on the game thread's stack: the call is made now.
[[gnu::always_inline]] inline bool keepable(const void* p,std::uintptr_t site){
    if(!p||!front::onGameStack(p))return true;
    front::theFront.take(front::EndCause::claim,site);
    return false;
}
}
extern "C" void __wrap_GXCallDisplayList(const void* data,u32 size){
    const auto site=callerSite(__builtin_return_address(0));
    if(writing(site)&&keepable(data,site)){
        const bool written=front::verifying()?front::defer<&callListChecked>(data,size,data?bytesSum(data,size):0u):
                                              front::defer<&__real_GXCallDisplayList>(data,size);
        if(written)return;
        notWritten(site);
    }
    __real_GXCallDisplayList(data,size);
}
#define FRONT_KEPT(name,params,args,pointer) \
    extern "C" void __real_##name params; \
    extern "C" void __wrap_##name params { \
        const auto site=callerSite(__builtin_return_address(0)); \
        if(writing(site)&&keepable(pointer,site)){if(front::defer<&__real_##name> args)return;notWritten(site);} \
        __real_##name args; \
    }
#define FRONT_KEPT2(name,params,args,a,b) \
    extern "C" void __real_##name params; \
    extern "C" void __wrap_##name params { \
        const auto site=callerSite(__builtin_return_address(0)); \
        if(writing(site)&&keepable(a,site)&&keepable(b,site)){if(front::defer<&__real_##name> args)return;notWritten(site);} \
        __real_##name args; \
    }
FRONT_KEPT(GXSetArray,(GXAttr attribute,const void* data,u32 size,u8 stride,bool little),(attribute,data,size,stride,little),data)
FRONT_KEPT(duskNativeCallVertexSetup,(const void* data,u32 size),(data,size),data)
// A TMEM region object: finish() on the stream, then the caller's region
// written (J3DSys keeps its regions; the port never reads them back).
FRONT_KEPT(GXInitTexCacheRegion,(GXTexRegion* region,GXBool mipmap32,u32 evenAddress,GXTexCacheSize evenSize,u32 oddAddress,GXTexCacheSize oddSize),
           (region,mipmap32,evenAddress,evenSize,oddAddress,oddSize),region)
// The texture registry's objects (gx_state.cpp keeps a record per object
// address). Their setters are written like other calls, and noted on the
// game thread (gx::noteWrittenTexture*): the game's queries of such an object
// (queryTextureObject, the GXGetTexObj getters through it) answer with the
// fields the record will hold, computed by the record's own functions; a
// query of any other object reads the record as it is (only written calls of
// other objects change the table meanwhile; gx_state.cpp's index takes finds
// beside them; sweeps and index rebuilds stay on the game thread).
#define FRONT_OBJECT(name,params,args,note) \
    extern "C" void __real_##name params; \
    extern "C" void __wrap_##name params { \
        const auto site=callerSite(__builtin_return_address(0)); \
        if(writing(site)&&keepable(object,site)){ \
            if(note&&front::defer<&__real_##name> args)return; \
            front::theFront.take(front::EndCause::full,site); \
        } \
        __real_##name args; \
    }
namespace gxs=dusk::native::gx;
FRONT_OBJECT(GXInitTexObj,(GXTexObj* object,const void* image,u16 width,u16 height,GXTexFmt format,GXTexWrapMode s,GXTexWrapMode t,GXBool mipmap),
             (object,image,width,height,format,s,t,mipmap),gxs::noteWrittenTextureInit(object,image,width,height,format,s,t,mipmap,false,0))
FRONT_OBJECT(GXInitTexObjCI,(GXTexObj* object,const void* image,u16 width,u16 height,GXCITexFmt format,GXTexWrapMode s,GXTexWrapMode t,GXBool mipmap,u32 tlut),
             (object,image,width,height,format,s,t,mipmap,tlut),gxs::noteWrittenTextureInit(object,image,width,height,format,s,t,mipmap,true,tlut))
FRONT_OBJECT(GXInitTexObjLOD,(GXTexObj* object,GXTexFilter min,GXTexFilter mag,f32 minLod,f32 maxLod,f32 bias,GXBool clamp,GXBool edge,GXAnisotropy anisotropy),
             (object,min,mag,minLod,maxLod,bias,clamp,edge,anisotropy),gxs::noteWrittenTextureLod(object,min,mag,minLod,maxLod,bias,clamp,edge,anisotropy))
// A destroy uses the object's address only as the registry's key (gx_state.cpp
// destroyTextureObject reads and writes nothing in the object), so a local
// object on the game thread's stack (the sky's cloud shadow, TGXTexObj) is
// written like any other: an init or load at the same address later is
// written behind it.
#define FRONT_OBJECTKEY(name,params,args,note) \
    extern "C" void __real_##name params; \
    extern "C" void __wrap_##name params { \
        const auto site=callerSite(__builtin_return_address(0)); \
        if(writing(site)){ \
            if(note&&front::defer<&__real_##name> args)return; \
            front::theFront.take(front::EndCause::full,site); \
        } \
        __real_##name args; \
    }
FRONT_OBJECTKEY(GXDestroyTexObj,(GXTexObj* object),(object),gxs::noteWrittenTextureDestroy(object))
// TLUT objects: only the front thread's loads read them (the game's direct
// destroyTlutObject takes the front end back first).
FRONT_KEPT2(GXInitTlutObj,(GXTlutObj* object,const void* palette,GXTlutFmt format,u16 entries),(object,palette,format,entries),object,palette)
FRONT_KEPT2(GXInitTlutObjData,(GXTlutObj* object,const void* palette),(object,palette),object,palette)
FRONT_KEPT(GXDestroyTlutObj,(GXTlutObj* object),(object),object)
FRONT_KEPT(GXLoadTexObj,(GXTexObj* object,GXTexMapID unit),(object,unit),object)
FRONT_KEPT(GXLoadTlut,(const GXTlutObj* object,u32 tlut),(object,tlut),object)
// The palette slot of a texture object: only the front thread's loads read
// it (the game's queries read the object's texture, never its slot).
FRONT_KEPT(GXInitTexObjTlut,(GXTexObj* object,u32 tlut),(object,tlut),object)

// ---- the J3D hooks that answer: written with their answer ----
// duskNativeLoadCurrentMtx: true (J3D skips its FIFO bytes); the front
// thread makes the call and, where it declines, J3DCurrentMtx::load's own
// bytes (gx_command_api.cpp loadCurrentMtxFallback).
namespace dusk::native::gx {void loadCurrentMtxOrBytes(u32 a,u32 b);}
extern "C" bool __wrap_duskNativeLoadCurrentMtx(u32 a,u32 b){
    const auto site=callerSite(__builtin_return_address(0));
    if(writing(site)){if(front::defer<&dusk::native::gx::loadCurrentMtxOrBytes>(a,b))return true;notWritten(site);}
    return __real_duskNativeLoadCurrentMtx(a,b);
}
// The painter's walk labels what it draws next (J3DPacket.cpp,
// J3DDrawBuffer.cpp): the label travels with the calls. The game thread's
// own copy is set at once (duskNativeDrawShape writes it with each shape);
// the front thread's is written whenever the front thread owns the front
// end, also behind the painter (a label alone does not begin a run: the
// started record carries the game thread's).
namespace {void setPaintOwner(std::uint32_t owner){dusk::native::gxPaintOwner=std::uint16_t(owner);}}
static_assert(duskPaintLabelGrass==dusk::native::gxUnownedBase+dusk::native::gxUnownedGrass&&
              duskPaintLabelCloth==dusk::native::gxUnownedBase+dusk::native::gxUnownedCloth,"helpers/native_paint_label.h follows GxUnowned");
extern "C" void duskNativePaintOwner(unsigned owner){
    // No model: the label of the painter pass (gx_profile.hpp GxUnowned).
    if(owner>=dusk::native::gxUnownedBase && !dusk::native::gxUnownedNow)return;
    if(!owner)owner=dusk::native::gxUnownedNow;
    dusk::native::gxPaintOwner=std::uint16_t(owner);
    if(front::gameSide&&front::theFront.owns())[[unlikely]]
        if(!front::defer<&setPaintOwner>(std::uint32_t(owner)))notWritten(callerSite(__builtin_return_address(0)));
}

// Game code that writes raw command bytes (3D lines, grass and flower
// leaves, particle batches: m_Do_ext.cpp, d_grass.inc, d_flower.inc,
// JPABaseShape.cpp): the bytes go to the front thread in their order, or to
// the stream at once.
extern "C" bool duskNativeCanBatchShadowFloor() {
    // commandStream() takes the GX front end back if the second painter owns
    // it. In that case the ordinary wrapped vertex calls keep their ordering.
    if (front::gameSide && front::theFront.owns()) return false;
    return dusk::native::gx::commandStream() != nullptr;
}
extern "C" void duskNativeStreamWrite(const void* data,unsigned size){
    if(writing(callerSite(__builtin_return_address(0)))){front::theFront.bytes(data,size);return;}
    auto* stream=dusk::native::gx::commandStream();
    if(!stream||!stream->write({static_cast<const u8*>(data),size}))OSPanic(__FILE__,__LINE__,"Native raw stream write failed");
}
// Game code that ends its primitive itself before the next one (the night
// sky's star blocks, d_kankyo_rain.cpp): the stream finishes it in its place
// among the calls.
namespace {
void finishStream(){
    auto* stream=dusk::native::gx::commandStream();
    if(!stream||!stream->finish())OSPanic(__FILE__,__LINE__,"Native stream finish failed");
}
}
extern "C" void duskNativeStreamFinish(void){
    const auto site=callerSite(__builtin_return_address(0));
    if(writing(site)){if(front::defer<&finishStream>())return;notWritten(site);}
    finishStream();
}
// d_a_grass.cpp: the grass material list's image register gets the native
// token of the texture bound to unit 0 (GXLoadTexObj just bound it).
namespace {
void grassImageTokenNow(){
    dusk::native::gx::Texture texture;std::uint32_t token=0;
    auto* stream=dusk::native::gx::commandStream();
    if(!stream||!dusk::native::gx::textureBinding(0,texture)||!dusk::native::gx::textureCommandToken(texture.image.data(),token)||
       !stream->writeBp(0xfe,0xffffff)||!stream->writeBp(0x94,token))
        OSPanic(__FILE__,__LINE__,"Native grass material texture binding unavailable");
}
}
extern "C" void duskNativeGrassImageToken(void){
    const auto site=callerSite(__builtin_return_address(0));
    if(writing(site)){if(front::defer<&grassImageTokenNow>())return;notWritten(site);}
    grassImageTokenNow();
}

// The retained 2D screens (hud_tape_ctru.cpp, screen_tape_ctru.cpp) decide on
// the game thread from what the drawing side recorded, and record and replay
// it there. While the second painter paints they are left out: the HUD list
// and the J2D screens are drawn as without them (written like every other
// call). The choice holds whether a picture's calls go to the front thread or
// not (the STATS button's comparison draws both the same way).
#include "screen_tape.hpp"
namespace {
bool retainedScreensLeftOut(){return front::gameSide&&(front::theFront.painting()||front::theFront.owns());}
}
FRONT_CUSTOM(duskHudTapeBegin,int,())
extern "C" int __wrap_duskHudTapeBegin(){
    if(retainedScreensLeftOut())return 0; // draw the list, record nothing
    return __real_duskHudTapeBegin();
}
FRONT_CUSTOM(_ZN4dusk6native14screenTapeModeEv,dusk::native::ScreenTapeMode,())
extern "C" dusk::native::ScreenTapeMode __wrap__ZN4dusk6native14screenTapeModeEv(){
    if(retainedScreensLeftOut())return dusk::native::ScreenTapeMode::off;
    return __real__ZN4dusk6native14screenTapeModeEv();
}
