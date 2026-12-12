#include "runtime/retained_draw.hpp"
#include "runtime/gx_worker_sync.hpp"
#include "runtime/gx_front.hpp"
#include "gx_pica.hpp"
#include "runtime/gx_geometry_pack.hpp"
#include "runtime/gx_profile.hpp"
#include "runtime/gx_rigid_vertex.hpp"
#include "runtime/skin_palette.hpp"
#include "runtime/gx_resident_cull.hpp"
#include "runtime/gx_spring_visibility.hpp"
#include "runtime/gx_compact_cache.hpp"
#include "runtime/gx_pica_math.hpp"
#include "runtime/gx_pica_tev.hpp"
#include "runtime/gx_screen_projectors.hpp"
#include "gx_texture_pica.hpp"
#include "gx_material_pica.hpp"
#include "gx_blend_pica.hpp"
#include "gx_geometry_pica.hpp"
#include "gx_uniform_row.hpp"
#include "runtime/gx_raster_plan.hpp"
#include "runtime/gx_fade.hpp"
#include "runtime/gpu_sync.hpp"
#include "runtime/gx_framebuffer.hpp"
#include "runtime/gx_copy_pixels.hpp"
#include "runtime/gx_state_serial.hpp"
#include "runtime/shadow_casters.hpp"
#include "runtime/model_lod.hpp"
#include "runtime/screen_effects.hpp"
#include "runtime/gpu_canary.hpp"
#include "runtime/ctru_abi.hpp"
#include "runtime/ctru_shader_abi.hpp"
#include "runtime/gx_vertex_variant.hpp"
#include "runtime/perf_features.hpp"
#include "runtime/tape_context.hpp"
#include "runtime/link_pica.hpp"
#include "runtime/pica_indexed_packet.hpp"
#include "runtime/guarded_draw_ctru.hpp"
#include <3ds.h>
#include <citro3d.h>
#include <atomic>
#include <type_traits>
#include <cstring>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <cstdlib>

extern "C" void OSReport(const char*,...);
extern const unsigned char gx_color_shader[];
extern const unsigned int gx_color_shader_size;
extern const unsigned char gx_rigid_shader[];
extern const unsigned int gx_rigid_shader_size;
extern const unsigned char gx_rigid_mt_shader[];
extern const unsigned int gx_rigid_mt_shader_size;
extern const unsigned char gx_caster_shader[];
extern const unsigned int gx_caster_shader_size;
namespace dusk::native {
namespace {
namespace spring = gx::spring_visibility;
// GX owners are the original actor profile plus one.
constexpr unsigned roomModelOwner=0x2dc+1;
constexpr unsigned mirrorChainOwner=0xb1+1; // Obj_MirrorChain
struct SpringFoliageList {
    std::uint16_t* indices{};
    unsigned count{};
    const std::uint16_t* residentSource{};
    std::uint32_t residentEpoch{};
    bool residentMatches{};
};
std::array<SpringFoliageList,spring::foliageBatchCount> springFoliage;
std::atomic<std::uint32_t> springThinDraws{},springThinFresh{},springThinIndices{};
#if defined(__3DS__)
void* casterBatchStorage{};
std::atomic<std::uint32_t> casterBatches{},casterSaved{};
#endif

int springFoliageSlot(const gx::RasterPlan& raster,const void* vertices,unsigned count){
    if(features::ordonStage!=features::OrdonStage::spring||gxDrawOwnerNow()!=roomModelOwner||
       !features::on(features::Id::roomFoliage)||raster.alphaUnion||raster.alpha.comparison==7||
       !raster.depth.enabled||!raster.depth.write)return -1;
    const int slot=spring::batchCandidate(vertices,count);
    return unsigned(slot)<springFoliage.size()?slot:-1;
}

std::span<const std::uint16_t> selectSpringFoliage(int slot,const void* vertices,
        std::span<const std::uint16_t> source,bool resident,std::size_t vertexBytes=0){
    if(slot<0)return source;
    auto& kept=springFoliage[slot];
    const unsigned verticesInBatch=spring::batches[slot].vertices;
    if(vertexBytes&&vertexBytes<verticesInBatch*sizeof(gx::CompactRigidVertexMT))return source;
    if(resident){
        const auto epoch=residentIndexEpoch();
        if(kept.residentSource!=source.data()||kept.residentEpoch!=epoch){
            kept.residentMatches=spring::matchesBatch(slot,source);
            kept.residentSource=source.data();
            kept.residentEpoch=epoch;
        }
        if(!kept.residentMatches)return source;
    }else if(!spring::matchesBatch(slot,source))return source;
    if(!kept.indices){
        std::unique_ptr<spring::FoliageScratch> scratch(new(std::nothrow) spring::FoliageScratch);
        if(!scratch)return source;
        const unsigned count=spring::thinFoliage(source,vertices,verticesInBatch,*scratch);
        if(!count||count>=source.size())return source;
        const auto bytes=count*sizeof(std::uint16_t);
        auto* output=static_cast<std::uint16_t*>(linearMemAlign(bytes,16));
        if(!output)return source;
        std::memcpy(output,scratch->indices.data(),bytes);
        if(R_FAILED(GSPGPU_FlushDataCache(output,bytes))){linearFree(output);return source;}
        kept.indices=output;
        kept.count=count;
    }
    springThinDraws.fetch_add(1,std::memory_order_relaxed);
    if(!resident)springThinFresh.fetch_add(1,std::memory_order_relaxed);
    springThinIndices.fetch_add(source.size()-kept.count,std::memory_order_relaxed);
    return {kept.indices,kept.count};
}
DVLB_s* shader;
DVLB_s* rigidShader;
shaderProgram_s rigidProgram{};
bool rigidProgramCreated;
// Native multi-texture rigid program (gx_rigid_mt.v.pica).
DVLB_s* rigidMtShader{};
shaderProgram_s rigidMtProgram{};
bool rigidMtProgramCreated;
int rigidMtUniforms=-1,rigidMtLoop=-1;
// Variants of the multi-texture program (features::Id::vertexVariants,
// runtime/gx_vertex_variant.hpp): programs 1.. of its binary. They share its
// code, uniform layout and constants, so a change between them sends an
// entry point and the output map, never code (C3D_BindProgram sends code
// only for another binary), and the uniform rows on the PICA stay valid.
std::array<shaderProgram_s,gx::vertexVariantCount> variantPrograms{};
unsigned variantProgramsCreated{};
bool variantsReady{},variantsAllowed{true};
// Model-shadow casters (gx_caster.v.pica): position only, see drawGxShadowCasters.
DVLB_s* casterShader{};
shaderProgram_s casterProgram{};
bool casterProgramCreated;
int casterUniforms=-1;
int rigidUniforms,rigidLoop;
shaderProgram_s program{};
bool programCreated, ready;
int transformLocation;
const char* failure = "none";
std::uint64_t drawCount;
gx::AlphaCompare previousAlpha{};
gx::AlphaPlan alphaPlan{};
bool alphaCached;
bool intervalPoisoned{},intervalActive{};
C3D_Tex screenProjectorTexture{};
C3D_RenderTarget* screenProjectorTarget{};
#if defined(__3DS__)
C3D_Tex sceneScaleColor{};
#endif
struct ScreenProjectorKey {
    gx::ScreenProjectors::Corners corners{};
    std::array<std::uint64_t,2> handles{};
    std::array<unsigned,2> samplers{};
    unsigned width{},height{};
    bool operator==(const ScreenProjectorKey&)const=default;
};
ScreenProjectorKey screenProjectorKey{};
void invalidateAppliedState();
void disableStencil(){
    C3D_StencilTest(false,GPU_ALWAYS,0,0xff,0);
    C3D_StencilOp(GPU_STENCIL_KEEP,GPU_STENCIL_KEEP,GPU_STENCIL_KEEP);
}
bool reject(const char* reason) { failure = reason; return false; }
// Triangle fog (a fog overlay pass for materials with no TEV room for vertex
// fog) as two whole-mesh passes; false restores one pair of draws per
// triangle. The stencil bit is distinct from the alpha interval's.
bool cullOn=true;
bool springGeometry=false;
bool triangleFogMeshPass=true;
constexpr unsigned triangleFogStencilBit=2;
static_assert(triangleFogStencilBit!=gx::alphaIntervalStencilBit);
constexpr unsigned additiveFogStencilBit=4;
static_assert(!(additiveFogStencilBit&(triangleFogStencilBit|gx::alphaIntervalStencilBit)));
// Alpha-union layers (water sparkle and foam: 'LEQUAL a OR GEQUAL b', additive,
// depth write off) as two whole-mesh passes instead of two draws per
// triangle, and on the rigid GPU shaders instead of the CPU vertex path. See
// picaAlphaUnionMesh for why the result is the same.
bool alphaUnionMeshPass=true,alphaUnionGpu=true;
struct AlphaUnionCounts {std::uint64_t meshes{},meshTriangles{},gpuMeshes{},perTriangle{};} alphaUnionCounts;
// Frame copies whose texture padding was filled with the copy's edge.
std::uint64_t capturePaddingFills{};
// Citro3D reloads the shader's constant uniforms (and marks them for upload)
// on every C3D_BindProgram, also for the program already bound. Consecutive
// draws of one program bind once; frame begin and every state invalidation
// forget the record.
const shaderProgram_s* boundProgram;
inline void bindProgram(shaderProgram_s* next);
// Program changes per picture (log "Native vertex plans"): binds, and the
// binds that make Citro3D send the shader code again (another binary).
// The binary is told by the program's identity, never read through it: a
// diagnostic must not be able to fault a bind.
std::atomic<std::uint32_t> programBinds{},programCodeSends{};
const shaderProgram_s* boundCode{};
const shaderProgram_s* codeOf(const shaderProgram_s* p){
    for(unsigned n=1;n<variantPrograms.size();++n)if(p==&variantPrograms[n])return &rigidMtProgram;
    return p;
}
}
// The console GPU guard records which of these programs a hung draw used.
int gxBoundProgramKind();
namespace {
inline void bindProgram(shaderProgram_s* next){
    if(boundProgram==next)return;
    C3D_BindProgram(next);boundProgram=next;
    // Counted as Citro3D sees it: a bind after an invalidation of the same
    // program changes nothing on the PICA.
    static const shaderProgram_s* previous;
    if(next==previous)return;
    previous=next;programBinds.fetch_add(1,std::memory_order_relaxed);
    if(const auto* code=codeOf(next);code!=boundCode){boundCode=code;programCodeSends.fetch_add(1,std::memory_order_relaxed);}
}
constexpr GPU_TESTFUNC comparisons[8] = {
    GPU_NEVER, GPU_LESS, GPU_EQUAL, GPU_LEQUAL, GPU_GREATER, GPU_NOTEQUAL, GPU_GEQUAL, GPU_ALWAYS};
constexpr GPU_TESTFUNC reversedComparisons[8] = {
    GPU_NEVER, GPU_GREATER, GPU_EQUAL, GPU_GEQUAL, GPU_LESS, GPU_NOTEQUAL, GPU_LEQUAL, GPU_ALWAYS};
GPU_BLENDFACTOR factor(unsigned raw, bool destination) {
    if (raw == 2) return destination ? GPU_SRC_COLOR : GPU_DST_COLOR;
    if (raw == 3) return destination ? GPU_ONE_MINUS_SRC_COLOR : GPU_ONE_MINUS_DST_COLOR;
    constexpr GPU_BLENDFACTOR other[] = {GPU_ZERO, GPU_ONE, GPU_ZERO, GPU_ZERO,
        GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_DST_ALPHA, GPU_ONE_MINUS_DST_ALPHA};
    return other[raw];
}
bool draw(const gx::DrawPacket& p, void*) {
    ++gxPicaStateSerial;
    if(!alphaIntervalCopySafe())return reject("PICA alpha interval scratch unsafe");
    if(!platformPrepareGpuDraw())return reject("PICA command block completion failed");
    if (!ready) return reject("PICA not initialized");
    disableStencil();
    if (p.primitive == gx::Primitive::lines || p.primitive == gx::Primitive::lineStrip)
        return reject("GX lines pending tessellation");
    if(p.vertices.size()<3||
       (p.primitive==gx::Primitive::quads&&p.vertices.size()%4)||
       (p.primitive==gx::Primitive::triangles&&p.vertices.size()%3))
        return reject("GX primitive vertex count invalid");
    if (p.blend.mode > 1 || p.blend.src > 7 || p.blend.dst > 7)
        return reject("GX blend/logic mode unsupported");
    if (p.depth.compare > 7 || p.cull > 3) return reject("GX depth/cull invalid");
    if (!alphaCached || std::memcmp(&p.alpha, &previousAlpha, sizeof(previousAlpha))) {
        if (!gx::reduceAlpha(p.alpha, alphaPlan)) return reject("GX dual alpha test unsupported");
        previousAlpha = p.alpha; alphaCached = true;
    }
    if (p.zCompareBeforeTexture && p.depth.enabled && p.depth.write && alphaPlan.comparison != 7)
        return reject("GX early depth plus alpha unsupported");
    std::array<float, 16> matrix;
    if (!gx::picaTransform(p, matrix)) return reject("GX transform invalid");
    gx::PicaTevPlan tevPlan;
    gx::PicaTevError tevError;
    if (!gx::planPicaTev(p, tevPlan, &tevError)) return reject(gx::picaTevErrorText(tevError));
    float scaleU = 1, scaleV = 1;
    GxTextureDrawScope textureScope(p.textured?std::span<const gx::Texture>(&p.texture,1):std::span<const gx::Texture>{});
    if(!textureScope)return reject(gxTextureFailure());
    // Pinned Citro3D dereferences tex for units > 0 before recording it.
    // Only unit 0 accepts nullptr. Extra-unit cache images remain alive and
    // unused by this legacy material; never attempt null unbinding there.
    if(!p.textured){C3D_TexBind(0,nullptr);invalidateGxTextureBindings();}
    if (p.textured) {
        // Padded allocations do not reproduce repeated coordinates. Admit the
        // original bounded J2D rectangle until a fragment-level wrap path exists.
        for (const auto& v : p.vertices)
            if (v.u < 0 || v.u > 1 || v.v < 0 || v.v > 1)
                return reject("GX padded texture UV outside unit rectangle");
        if (!bindGxTexture(p.texture, scaleU, scaleV)) return reject(gxTextureFailure());
    }
    auto scissor = gx::picaScissor(p.scissor);
    if (scissor.empty || p.cull == 3) return true;
    C3D_Mtx transform;
    for (unsigned row = 0; row < 4; ++row)
        transform.r[row] = FVec4_New(matrix[row*4], matrix[row*4+1], matrix[row*4+2], matrix[row*4+3]);
    bindProgram(&program);
    C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, transformLocation, &transform);
    invalidateAppliedState();
    C3D_SetViewport(0, 0, gx::currentTargetExtent.pixelHeight, gx::currentTargetExtent.pixelWidth);
    C3D_SetScissor(GPU_SCISSOR_NORMAL, scissor.left, scissor.top, scissor.right, scissor.bottom);
    C3D_CullFace(static_cast<GPU_CULLMODE>(gx::picaCull(p.cull)));
    C3D_DepthMap(true, -1, 0);
    C3D_EarlyDepthTest(false, GPU_EARLYDEPTH_GREATER, 0);
    C3D_DepthTest(p.depth.enabled, reversedComparisons[p.depth.compare],
        static_cast<GPU_WRITEMASK>(GPU_WRITE_COLOR | ((p.depth.enabled && p.depth.write) ? GPU_WRITE_DEPTH : 0)));
    C3D_AlphaTest(alphaPlan.comparison != 7, comparisons[alphaPlan.comparison], alphaPlan.reference);
    auto src = p.blend.mode == 0 ? GPU_ONE : factor(p.blend.src, false);
    auto dst = p.blend.mode == 0 ? GPU_ZERO : factor(p.blend.dst, true);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, src, dst, GPU_ONE, GPU_ZERO);
    applyPicaTev(tevPlan);
    const auto n=p.vertices.size();
    const auto indexCount=p.primitive==gx::Primitive::quads?n/4*6:
        p.primitive==gx::Primitive::triangles?n:(n-2)*3;
    gx::GpuGeometryBatch batch;
    if(!reserveGxGeometry(n,indexCount,batch))return reject(gxGeometryFailure());
    for(std::size_t i=0;i<n;++i){
        const auto& v=p.vertices[i];auto& out=batch.vertices[i];out={};
        out.position={v.x,v.y,v.z,1};
        out.color={v.r/255.0f,v.g/255.0f,v.b/255.0f,v.a/255.0f};
        out.texcoord[0]={v.u*scaleU,1-v.v*scaleV};
    }
    std::size_t at=0;
    auto triangle=[&](std::size_t a,std::size_t b,std::size_t c){
        batch.indices[at++]=a;batch.indices[at++]=b;batch.indices[at++]=c;
    };
    switch(p.primitive){
    case gx::Primitive::quads:
        for(std::size_t i=0;i<n;i+=4){triangle(i,i+1,i+2);triangle(i,i+2,i+3);}
        break;
    case gx::Primitive::triangles:
        for(std::size_t i=0;i<n;i+=3)triangle(i,i+1,i+2);
        break;
    case gx::Primitive::triangleStrip:
        for(std::size_t i=2;i<n;++i)triangle(i%2?i-1:i-2,i%2?i-2:i-1,i);
        break;
    case gx::Primitive::triangleFan:
        for(std::size_t i=2;i<n;++i)triangle(0,i-1,i);
        break;
    default:cancelGxGeometry(batch);return reject("GX indexed primitive unsupported");
    }
    if(!submitGxGeometry(batch)){cancelGxGeometry(batch);return reject(gxGeometryFailure());}
    ++drawCount;
    return true;
}
}
namespace {
// A variant may replace program 0 between two draws only if the rows those
// draws uploaded mean the same to it: the same uniform locations and the same
// constants (Citro3D loads a program's constants on every bind).
bool sameConstants(const shaderInstance_s& a,const shaderInstance_s& b){
    return a.numFloat24Uniforms==b.numFloat24Uniforms&&a.intUniformMask==b.intUniformMask&&a.boolUniformMask==b.boolUniformMask&&
        (!a.numFloat24Uniforms||!std::memcmp(a.float24Uniforms,b.float24Uniforms,a.numFloat24Uniforms*sizeof(float24Uniform_s)));
}
bool createVertexVariants(){
    if(rigidMtShader->numDVLE!=gx::vertexVariantCount)return false;
    for(unsigned n=1;n<gx::vertexVariantCount;++n){
        shaderProgramInit(&variantPrograms[n]);variantProgramsCreated=n+1;
        if(R_FAILED(shaderProgramSetVsh(&variantPrograms[n],abi::dvle(rigidMtShader,n))))return false;
        auto* variant=variantPrograms[n].vertexShader;
        if(shaderInstanceGetUniformLocation(variant,"u")!=rigidMtUniforms||shaderInstanceGetUniformLocation(variant,"lightLoop")!=rigidMtLoop||
           !sameConstants(*variant,*rigidMtProgram.vertexShader))return false;
    }
    return true;
}
}
bool initializeGxPica() {
    if (ready) return true;
    shader = DVLB_ParseFile(reinterpret_cast<u32*>(const_cast<unsigned char*>(gx_color_shader)), gx_color_shader_size);
    if (!shader) return reject("GX shader parse failed");
    shaderProgramInit(&program); programCreated = true;
    if (R_FAILED(shaderProgramSetVsh(&program, &shader->DVLE[0]))) { destroyGxPica(); return reject("GX vertex shader failed"); }
    transformLocation = shaderInstanceGetUniformLocation(program.vertexShader, "transform");
    if (transformLocation < 0) { destroyGxPica(); return reject("GX transform uniform absent"); }
    rigidShader=DVLB_ParseFile(reinterpret_cast<u32*>(const_cast<unsigned char*>(gx_rigid_shader)),gx_rigid_shader_size);
    if(!rigidShader){destroyGxPica();return reject("GX rigid shader parse failed");}
    shaderProgramInit(&rigidProgram);rigidProgramCreated=true;
    if(R_FAILED(shaderProgramSetVsh(&rigidProgram,&rigidShader->DVLE[0]))){destroyGxPica();return reject("GX rigid vertex shader failed");}
    rigidUniforms=shaderInstanceGetUniformLocation(rigidProgram.vertexShader,"u");
    rigidLoop=shaderInstanceGetUniformLocation(rigidProgram.vertexShader,"lightLoop");
    if(rigidUniforms<0||rigidUniforms+94>96||rigidLoop<0x60||rigidLoop>0x63){destroyGxPica();return reject("GX rigid uniforms absent");}
    rigidMtShader=DVLB_ParseFile(reinterpret_cast<u32*>(const_cast<unsigned char*>(gx_rigid_mt_shader)),gx_rigid_mt_shader_size);
    if(!rigidMtShader){destroyGxPica();return reject("GX multi-texture shader parse failed");}
    shaderProgramInit(&rigidMtProgram);rigidMtProgramCreated=true;
    if(R_FAILED(shaderProgramSetVsh(&rigidMtProgram,&rigidMtShader->DVLE[0]))){destroyGxPica();return reject("GX multi-texture vertex shader failed");}
    rigidMtUniforms=shaderInstanceGetUniformLocation(rigidMtProgram.vertexShader,"u");
    rigidMtLoop=shaderInstanceGetUniformLocation(rigidMtProgram.vertexShader,"lightLoop");
    if(rigidMtUniforms<0||rigidMtUniforms+94>96||rigidMtLoop!=0x60){destroyGxPica();return reject("GX multi-texture uniforms absent");}
    variantsReady=createVertexVariants();
    OSReport("Native vertex variants: %s\n",variantsReady?"ready (features.txt vertex=1 selects them)":"unavailable, the general program draws every plan");
    casterShader=DVLB_ParseFile(reinterpret_cast<u32*>(const_cast<unsigned char*>(gx_caster_shader)),gx_caster_shader_size);
    if(!casterShader){destroyGxPica();return reject("GX caster shader parse failed");}
    shaderProgramInit(&casterProgram);casterProgramCreated=true;
    if(R_FAILED(shaderProgramSetVsh(&casterProgram,&casterShader->DVLE[0]))){destroyGxPica();return reject("GX caster vertex shader failed");}
    // Same row numbering as the rigid shaders: the remembered palette rows go
    // back to the rows the caster's vertices name.
    casterUniforms=shaderInstanceGetUniformLocation(casterProgram.vertexShader,"u");
    if(casterUniforms!=rigidUniforms||casterUniforms!=rigidMtUniforms){destroyGxPica();return reject("GX caster uniforms differ from the rigid shaders");}
    if(!initializeGxGeometry()){destroyGxPica();return reject(gxGeometryFailure());}
    ready = true; gx::setDrawSink(draw); gx::resetState();
    return true;
}
void destroyGxPica() {
    ready = false; gx::setDrawSink(nullptr);
    intervalActive=false;
    // Teardown does not clear framebuffer pixels. A failed mask stays poisoned
    // for this process lifetime, including renderer reinitialization.
    destroyGxTextures(); destroyGxGeometry();
    for(auto& kept:springFoliage){
        if(kept.indices)linearFree(kept.indices);
        kept={};
    }
#if defined(__3DS__)
    if(casterBatchStorage)linearFree(casterBatchStorage);
    casterBatchStorage=nullptr;
#endif
    // C3D_Fini owns render targets. The texture owns its separate VRAM.
    if(screenProjectorTexture.data)C3D_TexDelete(&screenProjectorTexture);
    screenProjectorTexture={};screenProjectorTarget=nullptr;screenProjectorKey={};
#if defined(__3DS__)
    if(sceneScaleColor.data)C3D_TexDelete(&sceneScaleColor);
    sceneScaleColor={};
#endif
    if(rigidProgramCreated){shaderProgramFree(&rigidProgram);rigidProgramCreated=false;}
    for(unsigned n=1;n<variantProgramsCreated;++n)shaderProgramFree(&variantPrograms[n]);
    variantProgramsCreated=0;variantsReady=false;
    if(rigidMtProgramCreated){shaderProgramFree(&rigidMtProgram);rigidMtProgramCreated=false;}
    if(rigidMtShader){DVLB_Free(rigidMtShader);rigidMtShader=nullptr;}
    if(casterProgramCreated){shaderProgramFree(&casterProgram);casterProgramCreated=false;}
    if(casterShader){DVLB_Free(casterShader);casterShader=nullptr;}
    if(rigidShader){DVLB_Free(rigidShader);rigidShader=nullptr;}
    if (programCreated) { shaderProgramFree(&program); programCreated = false; }
    if (shader) { DVLB_Free(shader); shader = nullptr; }
}
const char* gxPicaFailure() { return failure; }
namespace {
// Native PICA state filter: consecutive draws with an identical raster plan,
// PICA material and target extent do not re-send fixed-function state. Any
// other path that changes Citro3D raster/TEV state invalidates this record.
struct AppliedCommandState {bool valid{};gx::RasterPlan raster;gx::PicaMaterialPlan material;unsigned width{},height{},fade{255};};
AppliedCommandState appliedState;
bool pruneCommandTextureUnits{};
std::uint64_t appliedSkips{},appliedApplies{};
// Rule "fade" (runtime/gx_fade.hpp): the opacity of the draws this thread
// issues or draws now, 255 for the original draw. Per thread, like the
// shadow caster: the worker draws a queued shape under the opacity it was
// issued with while the game thread issues the next one.
thread_local unsigned drawFade=255;
// Faded state applications by route (either drawing thread; a census).
std::atomic<std::uint32_t> fadeStates{},fadeConstant{},fadeCombiner{},fadeKept{},fadeMultipass{};
void invalidateAppliedState(){appliedState.valid=false;++gxPicaStateSerial;}
void applyCommandRaster(const gx::RasterPlan& p){
    disableStencil();
    // Native vertex fog is already lowered to final RGB TEV. The diagnostic
    // policy is explicit; no path may inherit stale PICA hardware fog state.
    C3D_FogGasMode(GPU_NO_FOG,GPU_PLAIN_DENSITY,false);
    C3D_SetViewport(0,0,gx::currentTargetExtent.pixelHeight,gx::currentTargetExtent.pixelWidth);
    C3D_SetScissor(GPU_SCISSOR_NORMAL,p.scissor.left,p.scissor.top,p.scissor.right,p.scissor.bottom);
    C3D_CullFace(static_cast<GPU_CULLMODE>(gx::picaCull(p.cull)));
    C3D_DepthMap(true,-1,0);C3D_EarlyDepthTest(false,GPU_EARLYDEPTH_GREATER,0);
    const unsigned writes=(p.writeRgb?(GPU_WRITE_RED|GPU_WRITE_GREEN|GPU_WRITE_BLUE):0)|
        (p.writeAlpha?GPU_WRITE_ALPHA:0)|((p.depth.enabled&&p.depth.write)?GPU_WRITE_DEPTH:0);
    C3D_DepthTest(p.depth.enabled,reversedComparisons[p.depth.compare],static_cast<GPU_WRITEMASK>(writes));
    C3D_AlphaTest(p.alpha.comparison!=7,comparisons[p.alpha.comparison],p.alpha.reference);
    applyPicaBlend(p);
}
// A draw of a fading actor: its raster as planned (depth test and write,
// alpha test, scissor, cull), mixed with the target by one of the routes of
// gx_fade.hpp.
void applyFadedState(const gx::RasterPlan& p,const gx::PicaMaterialPlan& material,unsigned fade){
    fadeStates.fetch_add(1,std::memory_order_relaxed);
    applyCommandRaster(p);
    const auto route=gx::fadeRoute(p,material);
    if(route==gx::FadeRoute::constantBlend){
        applyPicaFadeBlend(p,fade);applyPicaMaterial(material);
        fadeConstant.fetch_add(1,std::memory_order_relaxed);
    }else if(route==gx::FadeRoute::kept){
        applyPicaMaterial(material);
        fadeKept.fetch_add(1,std::memory_order_relaxed);
    }else{
        applyPicaMaterial(gx::fadedMaterial(material,fade,route==gx::FadeRoute::combinerColor));
        fadeCombiner.fetch_add(1,std::memory_order_relaxed);
    }
}
void applyCommandState(const gx::RasterPlan& p,const gx::PicaMaterialPlan& material){
    if(pruneCommandTextureUnits)(void)pruneUnusedGxTextureUnits(material.textureCount);
    auto& a=appliedState;
    const unsigned fade=drawFade;
    if(a.valid&&a.fade==fade&&a.width==gx::currentTargetExtent.pixelWidth&&a.height==gx::currentTargetExtent.pixelHeight&&
       !std::memcmp(&a.raster,&p,sizeof(p))&&!std::memcmp(&a.material,&material,sizeof(material))){++appliedSkips;return;}
    if(fade<255)applyFadedState(p,material,fade);
    else{
        applyCommandRaster(p);
        applyPicaMaterial(material);
    }
    a.raster=p;a.material=material;a.width=gx::currentTargetExtent.pixelWidth;a.height=gx::currentTargetExtent.pixelHeight;a.fade=fade;a.valid=true;
    ++appliedApplies;
}
}
void setPicaTextureUnitPruning(bool enabled){pruneCommandTextureUnits=enabled;}
// P19 (I-HUD-16): a command tape's first draw sends Citro3D's whole effect
// group, the blend constant (register 0x103) with it. Only a faded draw reads
// the constant (applyPicaFadeBlend, which sets it in the same call), so a 2D
// recording carried the fade of the last actor drawn before it: other words
// than a fresh draw under the same key. The constant starts every recording
// at zero; a faded state that is still recorded as applied is forgotten, so
// that the next faded draw sets its own constant again.
void resetPicaBlendConstant(){
    C3D_BlendingColor(0);
    if(appliedState.valid&&appliedState.fade<255)invalidateAppliedState();
}
namespace {
bool intervalTarget(gx::AlphaIntervalTarget& target){
    const auto* fb=C3D_GetFrameBuf();
    if(!gx::currentTargetExtent.valid()||!fb||!fb->colorBuf||!fb->depthBuf||
       abi::colorFormat(fb)!=GPU_RB_RGBA8||abi::colorWriteMask(fb)!=15||abi::depthFormat(fb)!=GPU_RB_DEPTH24_STENCIL8||
       abi::isBlock32(fb)||abi::depthWriteMask(fb)!=3||fb->width!=gx::currentTargetExtent.pixelHeight||
       fb->height!=gx::currentTargetExtent.pixelWidth)return false;
    target={fb->colorBuf,fb->depthBuf,fb->width,fb->height};return true;
}
bool submitInterval(const gx::RasterPlan& p,const gx::PicaMaterialPlan& material,const gx::GpuGeometryBatch& batch){
    if(p.alphaUnion||p.earlyDepthAlpha||material.quantizedConstants||!p.alphaIntervalPolicy.enabled||!p.alphaIntervalPolicy.ownsTarget||
       !p.alphaInterval.lower||p.alphaInterval.lower>p.alphaInterval.upper||p.alphaInterval.upper==255||
       p.alpha.comparison!=6||p.alpha.reference!=p.alphaInterval.lower||
       p.alphaSecond.comparison!=3||p.alphaSecond.reference!=p.alphaInterval.upper)
        return reject("PICA alpha interval plan invalid");
    gx::AlphaIntervalTarget target;
    if(!intervalTarget(target)||!p.alphaIntervalPolicy.ownsTarget(target,p.alphaIntervalPolicy.user))
        return reject("PICA alpha interval target ownership unproved");
    struct State {const gx::RasterPlan& raster;gx::AlphaIntervalTarget target;bool failed{},masked{};};
    State state{p,target};intervalActive=true;
    C3D_Mtx identity;Mtx_Identity(&identity);
    bindProgram(&program);C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,transformLocation,&identity);
    applyCommandState(p,material); // TEV alpha remains immutable for all four passes.
    auto prepare=[](gx::AlphaIntervalPass pass,void* opaque){
        auto& s=*static_cast<State*>(opaque);const auto& r=s.raster;
        gx::AlphaIntervalTarget current;
        if(!platformPrepareGpuDraw()){
            s.failed=true;return reject("PICA alpha interval command block completion failed");
        }
        if(!intervalTarget(current)||!(current==s.target)||
           !r.alphaIntervalPolicy.ownsTarget(current,r.alphaIntervalPolicy.user)){
            s.failed=true;return reject("PICA alpha interval target changed/ownership lost");
        }
        constexpr unsigned bit=gx::alphaIntervalStencilBit;
        if(pass==gx::AlphaIntervalPass::upper){
            // Original source alpha, blend, depth test/writes and color masks.
            // Stencil gates only coverage and cannot change the source color.
            const unsigned writes=(r.writeRgb?(GPU_WRITE_RED|GPU_WRITE_GREEN|GPU_WRITE_BLUE):0)|
                (r.writeAlpha?GPU_WRITE_ALPHA:0)|((r.depth.enabled&&r.depth.write)?GPU_WRITE_DEPTH:0);
            C3D_DepthTest(true,r.depth.enabled?reversedComparisons[r.depth.compare]:GPU_ALWAYS,
                          static_cast<GPU_WRITEMASK>(writes));
            C3D_AlphaTest(true,GPU_LEQUAL,r.alphaInterval.upper);
            C3D_StencilTest(true,GPU_EQUAL,bit,bit,0);
            C3D_StencilOp(GPU_STENCIL_KEEP,GPU_STENCIL_KEEP,GPU_STENCIL_KEEP);
        }else{
            const bool lower=pass==gx::AlphaIntervalPass::lower;
            C3D_DepthTest(true,GPU_ALWAYS,static_cast<GPU_WRITEMASK>(0));
            C3D_AlphaTest(lower,lower?GPU_GEQUAL:GPU_ALWAYS,lower?r.alphaInterval.lower:0);
            C3D_StencilTest(true,GPU_ALWAYS,lower?bit:0,bit,bit);
            const auto op=lower?GPU_STENCIL_REPLACE:GPU_STENCIL_ZERO;
            C3D_StencilOp(op,op,op);
            if(lower)s.masked=true;
        }
        return true;
    };
    const bool submitted=submitGxTriangleAlphaInterval(batch,prepare,&state);
    // This only restores cached state; it cannot repair pixels after failed
    // queue completion. Poison prevents further draws, and the owner's copy
    // hook must contain the failure until process exit.
    applyCommandRaster(p);intervalActive=false;invalidateAppliedState();
    if(!submitted){if(state.masked)intervalPoisoned=true;return state.failed?false:reject(gxGeometryFailure());}
    drawCount+=batch.indices.size()/3*4;return true;
}
}
// Uniform filter: C3D_FVUnif mirrors what this program last uploaded, so a
// row only becomes dirty when its value changed. Any other program bind or a
// new frame forces a full upload (constants of other programs may overlap).
static const shaderProgram_s* uniformOwner;
static std::uint64_t uniformRowsSkipped,uniformRowsWritten;
// Compared as words (gx_uniform_row.hpp): same decisions as the float compare.
inline void setUniformRow(int id,const std::array<float,4>& v,bool fresh){
    C3D_FVec& c=C3D_FVUnif[GPU_VERTEX_SHADER][id];
    if(!fresh&&sameUniformRow(c,v)){++uniformRowsSkipped;return;}
    storeUniformRow(c,v);C3D_FVUnifDirty[GPU_VERTEX_SHADER][id]=true;++uniformRowsWritten;
}
// Shadow casters (see runtime/shadow_casters.hpp). Only the rows the position
// needs are kept: the three position rows of every matrix the draw placed.
namespace {
// Resident inputs are borrowed; transient inputs point to snapshots with
// frame lifetime. Generation is used only to count replays across a reclaim.
// offsets: the first row of each matrix the draw placed (ten slots, or the
// entries of a merged skin draw, runtime/skin_palette.hpp).
struct CasterDraw {const void* vertices;const std::uint16_t* indices;std::uint32_t indexCount;std::uint16_t firstRow;
    std::array<std::int8_t,skin::maxMatrices> offsets;std::uint8_t matrices,slot;bool mt,retained;std::uint32_t generation;
    std::uint16_t owner;}; // owner: measured dump (gx_profile.hpp)
constexpr unsigned casterDrawCapacity=320,casterRowCapacity=4096;
std::array<CasterDraw,casterDrawCapacity> casterDraws;
std::array<std::array<float,4>,casterRowCapacity> casterRows;
unsigned casterDrawCount{},casterRowCount{};
// The caster the shapes issued now belong to. Per thread: the second-core
// worker draws a queued shape under the slot it was issued with while the
// game thread selects the next model's (gx_worker.hpp).
thread_local unsigned casterSlot{};
bool casterArmed{};
ShadowCasterStatistics casterStats;
void rememberCaster(const gx::RigidVertexPlan& rigid,const void* vertices,const std::uint16_t* indices,
                    unsigned indexCount,unsigned slot,std::size_t availableVertexBytes=0){
    unsigned matrices=rigid.skinEntries;
    for(const auto offset:rigid.matrixOffsets)matrices+=offset>=0;
    if(!vertices||!indices||!indexCount||!matrices||casterDrawCount>=casterDrawCapacity||3*matrices>casterRowCapacity-casterRowCount){++casterStats.dropped;return;}
    const void* sourceVertices=vertices;
    const auto* sourceIndices=indices;
    if(!retainGxCasterGeometry(vertices,availableVertexBytes,indices,indexCount)){
        ++casterStats.retainFailed;++casterStats.dropped;return;
    }
    const bool retained=vertices!=sourceVertices||indices!=sourceIndices;
    if(retained)++casterStats.retained;
    auto& d=casterDraws[casterDrawCount++];
    d={vertices,indices,indexCount,std::uint16_t(casterRowCount),{},0,std::uint8_t(slot),rigid.multiTexture,retained,gxGeometryArenaGeneration(),
       std::uint16_t(gxDrawOwnerNow())};
    auto keep=[&](unsigned offset){
        if(offset+3>rigid.uniforms.size())return;
        d.offsets[d.matrices++]=std::int8_t(offset);
        for(unsigned row=0;row<3;++row)casterRows[casterRowCount++]=rigid.uniforms[offset+row];
    };
    for(const auto offset:rigid.matrixOffsets)if(offset>=0)keep(unsigned(offset));
    for(unsigned k=0;k<rigid.skinEntries;++k)keep(skin::row(k,rigid.skinPaletteBase));
    ++casterStats.remembered;
}
}
// The rigid draw being emitted has its unit 0 projected from the position:
// the console GPU guard records it with a hang (gpuCanaryMultiProjectedRefused).
static bool multiProjectedDraw;
extern "C" void OSReport(const char*,...);
// Uploads with a unit generated from the normal (role -1, J3D environment
// maps such as the Master Sword): the log shows they reach the GPU route
// instead of the CPU vertex path. The first three, then at every power of two.
static void reportNormalTexgen(const gx::RigidVertexPlan& rigid){
    static unsigned long uploads;
    ++uploads;
    if(uploads>3&&(uploads&(uploads-1)))return;
    const auto& refused=gx::gxRigidLastRefusedTexgen;
    OSReport("Native multi-texture texgen from the normal on the GPU: uploads=%lu plans=%lu roles %.1f %.1f %.1f lights=%u matrices=%u"
        " (last refused texgen gen=%08lx post=%08lx reject=%lu)\n",
        uploads,static_cast<unsigned long>(gx::gxRigidNormalTexgenPlans),
        double(gx::multiRole(rigid,0)),double(gx::multiRole(rigid,1)),double(gx::multiRole(rigid,2)),rigid.lights,rigid.matrices,
        static_cast<unsigned long>(refused.gen),static_cast<unsigned long>(refused.post),static_cast<unsigned long>(refused.code));
}
static void uploadRigidUniforms(const gx::RigidVertexPlan& rigid,int uniforms,int loop,unsigned count,bool mt,bool fresh,bool stableRows=false){
    multiProjectedDraw=mt&&rigid.multiProjected;
    if(mt&&(gx::multiRole(rigid,0)<0||gx::multiRole(rigid,1)<0||gx::multiRole(rigid,2)<0))reportNormalTexgen(rigid);
    unsigned n=0;
    if(stableRows){
        for(;n<6;++n)setUniformRow(uniforms+n,rigid.uniforms[n],false);
        for(n=10;n<19;++n)setUniformRow(uniforms+n,rigid.uniforms[n],false);
        n=rigid.projectionBase();
        uniformRowsSkipped+=4+n-19;
    }
    for(;n<count;++n)setUniformRow(uniforms+n,rigid.uniforms[n],fresh);
    // Multi-texture: the unit rows and the material above the palette. The
    // shader reads the rows of a unit only when its role is 1, -1 or 2, so
    // the rows below (palette or unused) need not be sent.
    if(mt){for(unsigned n=std::max(count,rigid.paletteLimit());n<94;++n)setUniformRow(uniforms+n,rigid.uniforms[n],fresh);}
    else if(rigid.compact||rigid.color.ambientVertex)setUniformRow(uniforms+93,rigid.uniforms[93],fresh);
    // farLights: the loop (i0) over the lights before the far ones, the far
    // loop (i1, gx_rigid_mt_parts.v.pica farLights) over the rest, under b1.
    // Every multi-texture program tests b1; the single-texture one never has
    // far lights (its plans do not come from writeRigidLightRows).
    const unsigned far=mt&&rigid.farLights<rigid.lights?rigid.farLights:0;
    const C3D_IVec want=IVec_Pack(rigid.lights-far-1,0,4,0);
    if(!stableRows&&(fresh||C3D_IVUnif[GPU_VERTEX_SHADER][loop-0x60]!=want))*C3D_IVUnifWritePtr(GPU_VERTEX_SHADER,loop)=want;
    if(mt&&!stableRows){
        constexpr int farBool=0x69; // PICA b1 (b0 is the fog-only pass, 0x68)
        if(far){
            const C3D_IVec farWant=IVec_Pack(far-1,4*(rigid.lights-far),4,0);
            if(fresh||C3D_IVUnif[GPU_VERTEX_SHADER][loop+1-0x60]!=farWant)*C3D_IVUnifWritePtr(GPU_VERTEX_SHADER,loop+1)=farWant;
        }
        // Only on a change: Citro3D re-sends the bool register whenever it is
        // set, and with the switch off b1 stays 0 (no word more than before).
        if(bool(C3D_BoolUnifs[GPU_VERTEX_SHADER]>>(farBool-0x68)&1)!=(far!=0))C3D_BoolUnifSet(GPU_VERTEX_SHADER,farBool,far!=0);
    }
}
// The program a rigid draw runs (the one place it is chosen). A multi-texture
// plan whose key a variant accepts runs that variant while
// features::Id::vertexVariants is on; the general program otherwise. The
// uniform rows belong to the general program's layout either way (`layout`),
// which every variant shares: a change of variant re-sends no row.
namespace {
struct RigidProgram {shaderProgram_s* program;const shaderProgram_s* layout;std::uint32_t key;unsigned variant;};
unsigned variantFor(std::uint32_t key){
    return variantsReady&&variantsAllowed&&features::on(features::Id::vertexVariants)?gx::vertexVariantFor(key):0;
}
RigidProgram rigidProgramFor(const gx::RigidVertexPlan& rigid,bool fogOnly,bool generalOnly=false){
    if(!rigid.multiTexture)return {&rigidProgram,&rigidProgram,0,0};
    const std::uint32_t key=gx::vertexPlanKey(rigid.uniforms,rigid.lights,fogOnly);
    const unsigned variant=generalOnly?0:variantFor(key);
    return {variant?&variantPrograms[variant]:&rigidMtProgram,&rigidMtProgram,key,variant};
}
}
void setVertexVariantsAllowed(bool allowed){variantsAllowed=allowed;}
unsigned linkPicaVariant(const gx::UniformRows& rows,unsigned lights){return variantFor(gx::vertexPlanKey(rows,lights,false));}
// Census of the multi-texture program's draws by plan kind
// (runtime/gx_vertex_variant.hpp): draws and indices per key, reported every
// 300 pictures with the program changes. The drawing side counts; the game
// thread reads and clears at a picture end (a draw lands in the next report
// at worst).
namespace {
struct VertexPlanCount {std::atomic<std::uint32_t> key{},draws{},indices{};};
std::array<VertexPlanCount,64> vertexPlanCounts;
std::atomic<std::uint32_t> vertexPlanOverflow{};
std::array<std::atomic<std::uint32_t>,gx::vertexVariantCount> programIndices{};
// Real plans for Tools/3ds/test_vertex_variants.py (SD file vertex-plans.txt
// = picture number): from that picture on, up to four draws of each kind,
// with their rows and first vertices, into vertex-plans.bin.
struct VertexPlanRecord {
    std::uint32_t key,lights,stride,vertexCount;
    gx::UniformRows rows;
    std::array<std::uint8_t,16*sizeof(gx::CompactRigidVertexMTWide)> vertices;
};
constexpr unsigned vertexPlanRecordCapacity=256;
VertexPlanRecord* vertexPlanRecords{};
std::atomic<bool> vertexPlanRecording{};
std::atomic<std::uint32_t> vertexPlanRecorded{};
void recordVertexPlan(std::uint32_t key,const gx::RigidVertexPlan& rigid,const void* vertices,const std::uint16_t* indices,unsigned indexCount){
    const unsigned at=vertexPlanRecorded.load(std::memory_order_relaxed);
    if(at>=vertexPlanRecordCapacity||!vertices||!indices)return;
    unsigned same=0;
    for(unsigned n=0;n<at;++n)same+=vertexPlanRecords[n].key==key;
    if(same>=4)return;
    auto& r=vertexPlanRecords[at];
    r.key=key;r.lights=rigid.lights;r.stride=unsigned(rigid.recordBytes());r.rows=rigid.uniforms;
    r.vertexCount=std::min(indexCount,16u);
    for(unsigned n=0;n<r.vertexCount;++n)
        std::memcpy(r.vertices.data()+n*r.stride,static_cast<const std::uint8_t*>(vertices)+std::size_t(indices[n])*r.stride,r.stride);
    vertexPlanRecorded.store(at+1,std::memory_order_relaxed);
}
// A multi-texture draw of `drawn` indices was sent with this plan (key) by
// program `variant` (0 the general one). `recordable`: the plan holds every
// row the draw sent (a native Link draw's plan holds only the rows it
// patches; the texgen and fixed rows stay in its prepared words), so it may
// go into vertex-plans.bin.
void countVertexPlan(const RigidProgram& program,const gx::RigidVertexPlan& rigid,unsigned drawn,const void* vertices,const std::uint16_t* indices,
                     bool recordable=true){
    const std::uint32_t key=program.key;
    programIndices[program.variant].fetch_add(drawn,std::memory_order_relaxed);
    if(rigid.farLights)gx::farLightCounters.lightIndices.fetch_add(std::uint64_t(rigid.farLights)*drawn,std::memory_order_relaxed);
    unsigned slot=(key*0x9E3779B1u)>>26;
    bool counted=false;
    for(unsigned probe=0;probe<vertexPlanCounts.size()&&!counted;++probe,slot=(slot+1)&63){
        auto& c=vertexPlanCounts[slot];
        const auto held=c.key.load(std::memory_order_relaxed);
        if(held&&held!=key)continue;
        if(!held)c.key.store(key,std::memory_order_relaxed);
        c.draws.fetch_add(1,std::memory_order_relaxed);c.indices.fetch_add(drawn,std::memory_order_relaxed);counted=true;
    }
    if(!counted)vertexPlanOverflow.fetch_add(drawn,std::memory_order_relaxed);
    // Acquire: the buffer the game thread allocated before raising the flag.
    if(recordable&&vertexPlanRecording.load(std::memory_order_acquire))recordVertexPlan(key,rigid,vertices,indices,drawn);
}
}
void reportVertexPlans(){
    static unsigned pictures,picture;static int recordAt=-2;
    ++picture;
    if(recordAt==-2){
        recordAt=-1;
        if(auto* f=std::fopen("sdmc:/3ds/DuskLight/vertex-plans.txt","rb")){int v=0;if(std::fscanf(f,"%d",&v)==1)recordAt=v;std::fclose(f);}
    }
    // Armed for ten pictures; written once the worker has drawn them (each
    // picture's close syncs the one before).
    if(recordAt>0&&int(picture)==recordAt){
        vertexPlanRecords=static_cast<VertexPlanRecord*>(std::calloc(vertexPlanRecordCapacity,sizeof(VertexPlanRecord)));
        if(vertexPlanRecords)vertexPlanRecording.store(true,std::memory_order_release);
    }
    if(recordAt>0&&int(picture)==recordAt+10)vertexPlanRecording.store(false,std::memory_order_relaxed);
    if(recordAt>0&&int(picture)==recordAt+12&&vertexPlanRecords){
        const std::uint32_t count=vertexPlanRecorded.load(std::memory_order_relaxed);
        if(auto* f=std::fopen("sdmc:/3ds/DuskLight/vertex-plans.bin","wb")){
            const std::uint32_t head[4]{0x52505644u,1u,count,std::uint32_t(sizeof(VertexPlanRecord))};
            std::fwrite(head,sizeof(head),1,f);std::fwrite(vertexPlanRecords,sizeof(VertexPlanRecord),count,f);std::fclose(f);
            OSReport("Native vertex plans recorded: %lu draws into vertex-plans.bin\n",static_cast<unsigned long>(count));
        }
        std::free(vertexPlanRecords);vertexPlanRecords=nullptr;
    }
    if(++pictures<300)return;
    const double n=pictures;pictures=0;
    struct Line {std::uint32_t key,draws,indices;};
    std::array<Line,64> lines{};unsigned used=0;double draws=0,indices=0;
    for(auto& c:vertexPlanCounts){
        const auto key=c.key.exchange(0,std::memory_order_relaxed);
        const auto d=c.draws.exchange(0,std::memory_order_relaxed),i=c.indices.exchange(0,std::memory_order_relaxed);
        if(!key)continue;
        lines[used++]={key,d,i};draws+=d;indices+=i;
    }
    const auto overflow=vertexPlanOverflow.exchange(0,std::memory_order_relaxed);
    const auto binds=programBinds.exchange(0,std::memory_order_relaxed),sends=programCodeSends.exchange(0,std::memory_order_relaxed);
    {
        char text[256];int at=0;
        for(unsigned v=0;v<gx::vertexVariantCount;++v)
            at+=std::snprintf(text+at,sizeof(text)-std::size_t(at),"%s %s %.0f",v?";":"",gx::vertexVariants[v].name,programIndices[v].exchange(0,std::memory_order_relaxed)/n);
        OSReport("Native vertex programs, indices per picture:%s\n",text);
    }
    std::sort(lines.begin(),lines.begin()+used,[](const Line& a,const Line& b){return a.indices>b.indices;});
    OSReport("Native vertex plans, last %u pictures, per picture: multi-texture draws %.1f, indices %.0f (+%.0f not keyed); program binds %.1f, code sends %.1f; %u kinds\n",
        unsigned(n),draws/n,indices/n,overflow/n,binds/n,sends/n,used);
    for(unsigned k=0;k<used;k+=4){
        char text[256];int at=0;
        for(unsigned m=k;m<used&&m<k+4;++m)
            at+=std::snprintf(text+at,sizeof(text)-std::size_t(at)," %07lx d=%.1f i=%.0f;",static_cast<unsigned long>(lines[m].key),lines[m].draws/n,lines[m].indices/n);
        OSReport("Native vertex plans:%s\n",text);
    }
}
bool alphaIntervalCopySafe(){return !intervalPoisoned&&!intervalActive;}
void invalidatePicaCommandState(){invalidateAppliedState();uniformOwner=nullptr;boundProgram=nullptr;invalidateGxTextureBindings();invalidateGxGeometryBindings();}
void invalidatePicaTargetState(){
    if(!features::on(features::Id::targetState)){
        invalidatePicaCommandState();
        return;
    }
    // FrameDrawOn changes the framebuffer and sets its default viewport.
    // The next raster plan applies the viewport and scissor. Rebind textures
    // so the target's previous GPU writes cannot leave a stale texture cache.
    invalidateAppliedState();
    invalidateGxTextureBindings();
}
void picaUniformStatistics(std::uint64_t& skipped,std::uint64_t& written){skipped=uniformRowsSkipped;written=uniformRowsWritten;}
void picaStateFilterStatistics(std::uint64_t& skips,std::uint64_t& applies){skips=appliedSkips;applies=appliedApplies;}
void setTriangleFogMeshPass(bool enabled){triangleFogMeshPass=enabled;}
// The two tails of an alpha union are disjoint (splitAlphaUnion), so each
// fragment is drawn once in either order. Drawing all triangles with the first
// test and then all with the second only changes the ORDER in which fragments
// reach a pixel. That order cannot matter when:
// - nothing of the mesh writes depth (each pass tests the same depth buffer);
// - every written channel gets dst*1 + a term of the fragment alone: the
//   destination factor is one, and the source factor reads neither colour
//   nor alpha this mesh writes. A clamped sum of terms that are never
//   negative is the same in any order (min(255, d + sum)); with a
//   destination factor of one the blend unit's rounding acts on the
//   fragment's term only.
// Water sparkle and foam (SRCALPHA/ONE, z write off) are this case; ONE/ONE
// too. Multiplying or alpha-mixing blends are not and keep the per-triangle
// order.
bool picaAlphaUnionMesh(const gx::RasterPlan& p){
    if(!p.alphaUnion||!alphaUnionMeshPass||(p.depth.enabled&&p.depth.write)||p.blend.mode!=1||p.subtractBlend)return false;
    const unsigned s=p.blend.src,d=p.blend.dst;
    // GX destination factor 1 is one; 6 (destination alpha) is one on an RGB8
    // target (applyPicaBlend). A written alpha implies a stored alpha.
    const bool destinationOne=d==1||(d==6&&!p.storesAlpha);
    // 0 zero, 1 one, 4/5 source alpha; 6/7 read the destination alpha, which
    // is constant unless this mesh writes alpha. 2/3 read destination colour.
    const bool sourceAlone=s==0||s==1||s==4||s==5||((s==6||s==7)&&!p.writeAlpha);
    return destinationOne&&sourceAlone;
}
bool picaAlphaUnionGpu(const gx::RasterPlan& p){return alphaUnionGpu&&picaAlphaUnionMesh(p);}
namespace {
// Second whole-mesh pass of an alpha union on the rigid GPU route: the same
// geometry, uniforms and state with the second alpha test. `draw` repeats
// the draw just made (its buffers are still bound).
template<class Draw> bool drawAlphaUnionSecond(const gx::RasterPlan& p,Draw draw){
    bool okay=platformPrepareGpuDraw();
    if(okay){C3D_AlphaTest(true,comparisons[p.alphaSecond.comparison],p.alphaSecond.reference);okay=draw();}
    invalidateAppliedState(); // the alpha test differs from the applied raster
    if(!okay)return reject("PICA alpha-union second pass failed");
    ++alphaUnionCounts.gpuMeshes;++drawCount;return true;
}
}
void setAlphaUnionPasses(bool mesh,bool gpu){alphaUnionMeshPass=mesh;alphaUnionGpu=mesh&&gpu;}
void reportPicaSubmission(){
    const auto b=gxBindingStatistics();const auto& u=alphaUnionCounts;
    OSReport("Native submission state: attribute layouts sent=%llu kept=%llu; vertex buffers sent=%llu first-buffer-only=%llu kept=%llu\n",
        static_cast<unsigned long long>(b.layoutsSent),static_cast<unsigned long long>(b.layoutsKept),static_cast<unsigned long long>(b.buffersSent),
        static_cast<unsigned long long>(b.buffersFirstOnly),static_cast<unsigned long long>(b.buffersKept));
    OSReport("Native alpha-union draws: whole-mesh cpu=%llu (triangles %llu) gpu=%llu per-triangle=%llu; frame copy padding filled=%llu\n",
        static_cast<unsigned long long>(u.meshes),static_cast<unsigned long long>(u.meshTriangles),static_cast<unsigned long long>(u.gpuMeshes),
        static_cast<unsigned long long>(u.perTriangle),static_cast<unsigned long long>(capturePaddingFills));
}
bool submitStaticGxMesh(const gx::RasterPlan& p,const gx::PicaMaterialPlan& material,unsigned handle,const std::array<float,16>& matrix){
    ++gxPicaStateSerial;
    if(!ready||p.alphaUnion||p.alphaInterval.enabled||!alphaIntervalCopySafe())return reject("PICA static state invalid");
    if(!platformPrepareGpuDraw())return reject("PICA command block completion failed");
    C3D_Mtx transform;
    for(unsigned r=0;r<4;++r)for(unsigned c=0;c<4;++c)transform.r[r].c[c]=matrix[r*4+3-c];
    bindProgram(&program);C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,transformLocation,&transform);
    applyCommandState(p,material);
    if(!submitStaticGxGeometry(handle))return reject(gxGeometryFailure());
    ++drawCount;return true;
}
bool submitGxCommandGeometry(const gx::RasterPlan& p,const gx::PicaMaterialPlan& material,const gx::GpuGeometryBatch& batch){
    GxProfileScope profile(GxProfilePart::submit);
    ++gxPicaStateSerial;
    if(!ready)return reject("PICA not initialized");
    if(!alphaIntervalCopySafe())return reject("PICA alpha interval scratch unsafe");
    if(batch.qPolicy!=gx::GeometryQPolicy::positiveOnly&&
       (!gx::validGeometryQBinding(batch,material)||p.alphaUnion||p.alphaInterval.enabled||!gx::validateGpuGeometry(batch)))
        return reject("PICA signed-q diagnostic contract invalid");
    if(p.alphaInterval.enabled)return submitInterval(p,material,batch);
    if(!platformPrepareGpuDraw())return reject("PICA command block completion failed");
    C3D_Mtx identity;Mtx_Identity(&identity);
    bindProgram(&program);C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,transformLocation,&identity);
    applyCommandState(p,material);
    if(p.alphaUnion){
        struct State {const gx::RasterPlan& raster;bool failed{};};State state{p};
        auto prepare=[](bool second,void* opaque){
            auto& s=*static_cast<State*>(opaque);
            if(!platformPrepareGpuDraw()){
                s.failed=true;return reject("PICA alpha command block completion failed");
            }
            const auto alpha=second?s.raster.alphaSecond:s.raster.alpha;
            C3D_AlphaTest(true,comparisons[alpha.comparison],alpha.reference);
            ++drawCount;return true;
        };
        const bool mesh=picaAlphaUnionMesh(p);
        const bool paired=mesh?submitGxAlphaUnionMesh(batch,prepare,&state):submitGxTriangleAlphaPairs(batch,prepare,&state);
        invalidateAppliedState(); // per-pass alpha tests bypass the filter
        if(paired){
            if(mesh){++alphaUnionCounts.meshes;alphaUnionCounts.meshTriangles+=batch.indices.size()/3;}
            else ++alphaUnionCounts.perTriangle;
            return true;
        }
        return state.failed?false:reject(gxGeometryFailure());
    }
    if(!submitGxGeometry(batch))return reject(gxGeometryFailure());
    ++drawCount;return true;
}
bool submitGxTriangleFogGeometry(const gx::RasterPlan& original,const gx::PicaMaterialPlan& material,
    const gx::RasterPlan& fog,const gx::PicaMaterialPlan& fogMaterial,const gx::GpuGeometryBatch& batch){
    GxProfileScope profile(GxProfilePart::submit);
    ++gxPicaStateSerial;
    if(drawFade<255)fadeMultipass.fetch_add(1,std::memory_order_relaxed); // two passes: drawn without the fade
    if(!ready)return reject("PICA not initialized");
    if(batch.qPolicy!=gx::GeometryQPolicy::positiveOnly)return reject("PICA signed-q fog pair unsupported");
    if(original.alphaInterval.enabled||fog.alphaInterval.enabled||!alphaIntervalCopySafe())
        return reject("PICA alpha interval plus fog unsupported/unsafe");
    struct State {const gx::RasterPlan& original;PreparedPicaMaterial material;
                  const gx::RasterPlan& fog;PreparedPicaMaterial fogMaterial;
                  bool initialized{},prepareFailed{},mesh{};};
    State state{original,preparePicaMaterial(material),fog,preparePicaMaterial(fogMaterial)};
    // The whole-mesh form needs a writable stencil plane on the current target.
    {const auto* fb=C3D_GetFrameBuf();
     state.mesh=triangleFogMeshPass&&fb&&fb->depthBuf&&abi::depthFormat(fb)==GPU_RB_DEPTH24_STENCIL8&&abi::depthWriteMask(fb)==3;}
    auto prepare=[](bool fogPass,void* opaque){
        auto& s=*static_cast<State*>(opaque);
        if(!platformPrepareGpuDraw()){
            s.prepareFailed=true;return reject("PICA fog command block completion failed");
        }
        // Both halves use the same shader/identity. Queue completion preserves
        // the current Citro3D state; do not dirty four uniforms per triangle.
        if(!s.initialized){
            C3D_Mtx identity;Mtx_Identity(&identity);
            bindProgram(&program);C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,transformLocation,&identity);
            s.initialized=true;
        }
        applyCommandRaster(fogPass?s.fog:s.original);
        applyPreparedPicaMaterial(fogPass?s.fogMaterial:s.material);
        if(s.mesh){
            // Whole-mesh passes. The original pass marks the pixels it wins;
            // the fog pass (depth EQUAL) needs the mark and clears it, so each
            // surviving pixel is fogged exactly once even where triangles of
            // the mesh overlap at equal depth: the same result as fogging
            // after each triangle, in two draws instead of two per triangle.
            constexpr unsigned bit=triangleFogStencilBit;
            C3D_StencilTest(true,fogPass?GPU_EQUAL:GPU_ALWAYS,bit,bit,bit);
            C3D_StencilOp(GPU_STENCIL_KEEP,GPU_STENCIL_KEEP,fogPass?GPU_STENCIL_ZERO:GPU_STENCIL_REPLACE);
        }
        ++drawCount;return true;
    };
    const bool paired=state.mesh?submitGxMeshPair(batch,prepare,&state):submitGxTrianglePairs(batch,prepare,&state);
    if(state.mesh)disableStencil();
    invalidateAppliedState(); // both passes apply raster/TEV directly
    if(paired)return true;
    return state.prepareFailed?false:reject(gxGeometryFailure());
}
bool submitGxAdditiveTextureGeometry(const gx::RasterPlan& original,const gx::PicaMaterialPlan& base,
    const gx::RasterPlan& fog,const gx::PicaMaterialPlan* fogMaterial,const gx::PicaMaterialPlan& contribution,
    const gx::Texture& baseTexture,const gx::Texture& extraTexture,const gx::GpuGeometryBatch& batch,bool mesh){
    GxProfileScope profile(GxProfilePart::submit);
    ++gxPicaStateSerial;
    if(drawFade<255)fadeMultipass.fetch_add(1,std::memory_order_relaxed); // two or three passes: drawn without the fade
    if(!ready||!alphaIntervalCopySafe()||(mesh&&!picaRigidTriangleFogAvailable()))
        return reject("PICA additive texture state invalid");
    struct State {
        const gx::RasterPlan& base;
        gx::RasterPlan addition;
        const gx::RasterPlan& fog;
        PreparedPicaMaterial materials[3];
        const gx::Texture& baseTexture;
        const gx::Texture& extraTexture;
        bool baseProjected{},fogEnabled{},mesh{},initialized{},failed{};
    };
    State state{original,fog,fog,{preparePicaMaterial(base),preparePicaMaterial(contribution),{}},
                baseTexture,extraTexture,base.projectiveTexture0,fogMaterial!=nullptr,mesh};
    state.addition.blend={1,1,1,3};
    if(fogMaterial)state.materials[2]=preparePicaMaterial(*fogMaterial);
    auto prepare=[](unsigned pass,void* opaque){
        auto& s=*static_cast<State*>(opaque);
        if(!platformPrepareGpuDraw()){
            s.failed=true;return reject("PICA additive texture command block completion failed");
        }
        if(!s.initialized){
            C3D_Mtx identity;Mtx_Identity(&identity);
            bindProgram(&program);C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,transformLocation,&identity);
            s.initialized=true;
        }
        if(pass<2){
            float scaleU,scaleV;
            if(!bindGxTexture(pass?s.extraTexture:s.baseTexture,scaleU,scaleV,0,!pass&&s.baseProjected)){
                s.failed=true;return reject(gxTextureFailure());
            }
        }
        applyCommandRaster(pass==0?s.base:pass==1?s.addition:s.fog);
        applyPreparedPicaMaterial(s.materials[pass]);
        if(s.mesh){
            const unsigned bits=pass==2?additiveFogStencilBit:triangleFogStencilBit|
                (!pass&&s.fogEnabled?additiveFogStencilBit:0);
            C3D_StencilTest(true,pass?GPU_EQUAL:GPU_ALWAYS,bits,bits,bits);
            C3D_StencilOp(GPU_STENCIL_KEEP,GPU_STENCIL_KEEP,pass?GPU_STENCIL_ZERO:GPU_STENCIL_REPLACE);
        }
        ++drawCount;
        return true;
    };
    const bool submitted=submitGxTrianglePasses(batch,fogMaterial!=nullptr,mesh,prepare,&state);
    if(mesh)disableStencil();
    invalidateAppliedState();
    if(submitted||state.failed)return submitted;
    return reject(gxGeometryFailure());
}
bool springFoliageCandidate(const gx::RasterPlan& raster,const void* vertices,unsigned count){
    return springFoliageSlot(raster,vertices,count)>=0;
}
namespace {
std::span<const std::uint16_t> springFoliageForBatch(const gx::RasterPlan& p,const gx::RigidVertexPlan& rigid,
        const gx::GpuGeometryBatch& batch,const void* vertices){
    if(!rigid.compact||!rigid.multiTexture||rigid.wideRecord)return batch.indices;
    return selectSpringFoliage(springFoliageSlot(p,vertices,batch.indices.size()),vertices,batch.indices,false,
                               rigid.staticVertices?0:batch.vertices.size_bytes());
}
}
bool submitGxRigidGeometry(const gx::RasterPlan& p,const gx::PicaMaterialPlan& material,const gx::GpuGeometryBatch& batch,const gx::RigidVertexPlan& rigid){
    GxProfileScope profile(GxProfilePart::submit);
    ++gxPicaStateSerial;
    if(batch.qPolicy!=gx::GeometryQPolicy::positiveOnly)return reject("PICA signed-q rigid unsupported");
    const bool unionMesh=p.alphaUnion&&picaAlphaUnionMesh(p);
    if(!ready||(p.alphaUnion&&!unionMesh)||p.alphaInterval.enabled||!alphaIntervalCopySafe()||!rigid.lights||rigid.lights>8)return reject("PICA rigid state invalid");
    // Profiled frames: the split of a rigid submission (immediate replays and
    // complete draws; native shape replays have submit.*).
    {GxNamedProfileScope scope(DUSK_GX_PROFILE_INDEX("rigid.prepare"));
    if(!platformPrepareGpuDraw())return reject("PICA command block completion failed");}
    const bool mt=rigid.multiTexture;
    if(mt&&!rigid.compact)return reject("PICA multi-texture requires compact records");
    const void* const vertices=rigid.staticVertices?rigid.staticVertices:static_cast<const void*>(batch.vertices.data());
    const auto indices=springFoliageForBatch(p,rigid,batch,vertices);
    const auto chosen=rigidProgramFor(rigid,false);
    const bool fresh=uniformOwner!=chosen.layout;
    bindProgram(chosen.program);uniformOwner=chosen.layout;
    const int uniforms=mt?rigidMtUniforms:rigidUniforms,loop=mt?rigidMtLoop:rigidLoop;
    const unsigned count=rigid.uniformCount();
    if(!rigid.matrices||rigid.matrices>(rigid.skinEntries?skin::maxMatrices:10)||count>rigid.uniforms.size()||(mt&&count>rigid.paletteLimit()))
        return reject("PICA rigid palette invalid");
    {GxNamedProfileScope scope(DUSK_GX_PROFILE_INDEX("rigid.uniforms"));
    uploadRigidUniforms(rigid,uniforms,loop,count,mt,fresh);}
    // An alpha union draws with its first test here (the raster's `alpha`).
    {GxNamedProfileScope scope(DUSK_GX_PROFILE_INDEX("rigid.state"));
    applyCommandState(p,material);}
    {GxNamedProfileScope scope(DUSK_GX_PROFILE_INDEX("rigid.draw"));
    if(!(rigid.compact?submitGxCompactRigidGeometry(batch,rigid.staticVertices,mt,mt&&rigid.wideRecord,indices):submitGxGeometry(batch,false))){
        if(unionMesh)invalidateAppliedState();
        return reject(gxGeometryFailure());
    }
    if(unionMesh&&!drawAlphaUnionSecond(p,[&]{redrawGxGeometry(indices);return true;}))return false;}
    if(mt)countVertexPlan(chosen,rigid,unsigned(indices.size())*(unionMesh?2:1),vertices,indices.data());
    // Wide records are left out of the caster pass (it draws 32-byte records).
    if(casterSlot&&rigid.compact&&!rigid.wideRecord)
        rememberCaster(rigid,vertices,indices.data(),unsigned(indices.size()),casterSlot,batch.vertices.size_bytes());
    ++drawCount;return true;
}
bool picaRigidTriangleFogAvailable(){
    const auto* fb=C3D_GetFrameBuf();
    return ready&&triangleFogMeshPass&&fb&&fb->depthBuf&&abi::depthFormat(fb)==GPU_RB_DEPTH24_STENCIL8&&abi::depthWriteMask(fb)==3;
}
bool submitGxRigidFogGeometry(const gx::RasterPlan& p,const gx::PicaMaterialPlan& material,const gx::RasterPlan& fogRaster,const gx::PicaMaterialPlan& fogMaterial,
    const gx::GpuGeometryBatch& batch,const gx::RigidVertexPlan& rigid,const gx::RigidVertexPlan& fogRigid){
    GxProfileScope profile(GxProfilePart::submit);
    ++gxPicaStateSerial;
    if(drawFade<255)fadeMultipass.fetch_add(1,std::memory_order_relaxed); // two passes: drawn without the fade
    if(batch.qPolicy!=gx::GeometryQPolicy::positiveOnly)return reject("PICA signed-q rigid fog unsupported");
    const bool mt=rigid.multiTexture;
    if(!picaRigidTriangleFogAvailable()||p.alphaUnion||p.alphaInterval.enabled||fogRaster.alphaInterval.enabled||!alphaIntervalCopySafe()||
       (mt&&!rigid.compact)||!rigid.lights||rigid.lights>8)return reject("PICA rigid fog state invalid");
    const unsigned count=rigid.uniformCount();
    if(!rigid.matrices||rigid.matrices>10||count>rigid.uniforms.size()||(mt&&count>rigid.paletteLimit())||fogRigid.uniformCount()!=count)return reject("PICA rigid fog palette invalid");
    if(!platformPrepareGpuDraw())return reject("PICA command block completion failed");
    const auto chosen=rigidProgramFor(rigid,false);
    const int uniforms=mt?rigidMtUniforms:rigidUniforms,loop=mt?rigidMtLoop:rigidLoop;
    const bool fresh=uniformOwner!=chosen.layout;
    bindProgram(chosen.program);uniformOwner=chosen.layout;
    uploadRigidUniforms(rigid,uniforms,loop,count,mt,fresh);
    constexpr unsigned bit=triangleFogStencilBit;
    // Original pass: mark the pixels this mesh wins.
    applyCommandRaster(p);applyPicaMaterial(material);
    C3D_StencilTest(true,GPU_ALWAYS,bit,bit,bit);
    C3D_StencilOp(GPU_STENCIL_KEEP,GPU_STENCIL_KEEP,GPU_STENCIL_REPLACE);
    const void* const recordVertices=rigid.staticVertices?rigid.staticVertices:static_cast<const void*>(batch.vertices.data());
    const auto indices=springFoliageForBatch(p,rigid,batch,recordVertices);
    unsigned visibleIndices=indices.size();
    // The fog plan copies the base position palette and projection. Validated
    // resident compact records can share an ordered visible prefix for both draws.
    const bool filter=indices.data()==batch.indices.data()&&cullOn&&mt&&rigid.compact&&rigid.staticVertices&&rigid.matrices==1&&
        !std::memcmp(rigid.uniforms.data(),fogRigid.uniforms.data(),10*sizeof(rigid.uniforms[0]));
    if(!(filter?submitGxCompactFogGeometry(batch,rigid,visibleIndices):
         rigid.compact?submitGxCompactRigidGeometry(batch,rigid.staticVertices,mt,mt&&rigid.wideRecord,indices):submitGxGeometry(batch,false))){
        disableStencil();invalidateAppliedState();return reject(gxGeometryFailure());
    }
    if(mt)countVertexPlan(chosen,rigid,visibleIndices,recordVertices,indices.data());
    // Fog pass: equal depth and the mark, cleared on use (one fog per pixel).
    bool okay=platformPrepareGpuDraw();
    if(okay){
        // This path supplies only alpha from the vertex shader. Its color is
        // a TEV constant and the one active stage references no texture.
        constexpr int fogOnlyBool=0x68; // PICA b0, SDK bool uniform base
        const auto& stage=fogMaterial.stages[0];
        const bool fogOnly=mt&&fogMaterial.stageCount==1&&fogMaterial.textureCount==0&&
            stage.rgb.function==gx::MaterialFunction::replace&&
            stage.rgb.inputs[0].source==gx::MaterialSource::constant&&
            stage.rgb.inputs[0].operand==gx::MaterialOperand::color&&
            stage.alpha.function==gx::MaterialFunction::replace&&
            stage.alpha.inputs[0].source==gx::MaterialSource::primary&&
            stage.alpha.inputs[0].operand==gx::MaterialOperand::alpha&&
            fogRigid.uniforms[12][0]==1&&fogRigid.uniforms[12][2]==1;
        // The fog pass has its own plan: its own program (b0 runs only in the general one).
        const auto fogChosen=rigidProgramFor(fogRigid,fogOnly);
        bindProgram(fogChosen.program);
        uploadRigidUniforms(fogRigid,uniforms,loop,count,mt,false);
        applyCommandRaster(fogRaster);applyPicaMaterial(fogMaterial);
        C3D_StencilTest(true,GPU_EQUAL,bit,bit,bit);
        C3D_StencilOp(GPU_STENCIL_KEEP,GPU_STENCIL_KEEP,GPU_STENCIL_ZERO);
        if(fogOnly)C3D_BoolUnifSet(GPU_VERTEX_SHADER,fogOnlyBool,true);
        if(visibleIndices){
            redrawGxGeometry(indices.first(visibleIndices));
            if(mt)countVertexPlan(fogChosen,fogRigid,visibleIndices,recordVertices,indices.data());
        }
        if(fogOnly){
            C3D_BoolUnifSet(GPU_VERTEX_SHADER,fogOnlyBool,false);
            // Raw replay can follow without passing through Citro3D's context update.
            C3D_UpdateUniforms(GPU_VERTEX_SHADER);
        }
    }
    disableStencil();invalidateAppliedState();
    if(!okay)return reject("PICA fog command block completion failed");
    drawCount+=2;return true;
}
// Native shape replay: identical state/uniform setup, persistent buffers.
// `chained` is the same-state continuation of the previous replayed shape: the
// program, raster, material and textures it applied are still in effect (the
// caller proved it with gxPicaStateSerial and the GX state epoch), so only the
// changed uniform rows and the draw itself are emitted.
// `caster`: the model shadow slot the shape was issued under (0 none). It is
// a parameter and not the slot selected last: a shape replayed by the
// second-core worker runs while the game thread selects slots for later ones.
// Native PICA blocks (runtime/pica_blocks.hpp): the capture of the next
// submitNativeRigid and the replay of a kept block. Citro3D 1.7.1 internals
// (tape_context.hpp checks the context layout): the state groups, the
// program pointer after the flags, and its own context update.
extern "C" void C3Di_UpdateContext(void);
namespace {
constexpr u32 c3dDrawUsed=BIT(1),c3dFrameBuf=BIT(5),c3dVshCode=BIT(11),c3dGshCode=BIT(12);
// Every group a native rigid draw sets (C3DiF_*): AttrInfo BufInfo Effect
// Viewport Scissor Program TexEnvBuf LightEnv TexAll TexEnvAll. Not the
// framebuffer, the shader code, fog/gas lookup tables or procedural textures.
constexpr u32 blockGroups=BIT(2)|BIT(3)|BIT(4)|BIT(6)|BIT(7)|BIT(8)|BIT(9)|BIT(10)|(7u<<23)|(0x3fu<<26);
static_assert(sizeof(DuskC3DContextHead)==offsetof(DuskC3DContextHead,flags)+sizeof(u32));
// C3D_Context::program follows the flags.
const shaderProgram_s* contextProgram(){
    const auto at=reinterpret_cast<std::uintptr_t>(&__C3D_Context)+sizeof(DuskC3DContextHead);
    return *reinterpret_cast<const shaderProgram_s* const*>(at);
}
struct BlockCapture {
    // keepCull: the capture keeps the resident cull (Native Link PICA keeps
    // only the state words and cuts its own runs); culledWhole: the cull left
    // the captured draw out whole (no words).
    bool requested{},active{},held{},done{},multiTexture{},foreignUnits{},keepCull{},culledWhole{};
    u32* buffer{};u32 start{},end{};std::uint32_t span{};unsigned uniformBase{},variant{};
};
BlockCapture blockCapture;
// Before the words of a block: whatever Citro3D still has to send goes out
// first (framebuffer, shader code, uniform rows), outside the block. Then
// every group the draw uses is marked changed, the program's constants and
// int/bool uniforms reloaded, and this file's filters forgotten, so that the
// draw sends its whole state. Texture units the material does not sample are
// switched off: a block names no image it does not read. Never through
// C3D_TexBind(unit, nullptr): Citro3D 1.7.1 reads through the null pointer
// for units 1 and 2 (texture.c, C3D_TexGetType). A unit that holds another
// renderer's image cannot be emptied safely: no capture (foreignUnits).
void beginBlockCapture(shaderProgram_s* bound,const gx::PicaMaterialPlan& material){
    auto& c=blockCapture;
    c.active=c.done=c.foreignUnits=false;
    if(!tapeContextUsable())return;
    if(contextProgram()!=bound)C3D_BindProgram(bound);
    boundProgram=bound;
    C3Di_UpdateContext();
    if(!pruneUnusedGxTextureUnits(material.textureCount)){c.foreignUnits=true;return;}
    invalidateGxTextureBindings();
    u32 size{};GPUCMD_GetBuffer(&c.buffer,&size,&c.start);
    c.span=platformGpuSpanSerial();
    platformHoldGpuChunks(true);c.held=true;
    __C3D_Context.flags|=blockGroups;
    C3D_BindProgram(bound);
    uniformOwner=nullptr;appliedState.valid=false;invalidateGxGeometryBindings();
    c.active=true;
}
// The words since beginBlockCapture are one unbroken run of the command
// buffer (no submission, reclaim or canary split in between).
void endBlockCapture(bool drawn,unsigned uniformBase,bool multiTexture){
    auto& c=blockCapture;
    if(c.held){platformHoldGpuChunks(false);c.held=false;}
    if(!c.active)return;
    c.active=false;
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(!drawn||buffer!=c.buffer||offset<=c.start||platformGpuSpanSerial()!=c.span)return;
    c.end=offset;c.uniformBase=uniformBase;c.multiTexture=multiTexture;c.done=true;
}
// After words Citro3D did not send: its record of the hardware state no
// longer holds for those groups or for any uniform, so the next draw through
// it sends them whole (as after its own APT restore). The program and the
// framebuffer are unchanged; a draw was made into the framebuffer.
void blockReplayed(){
    __C3D_Context.flags|=blockGroups|c3dDrawUsed;
    C3Di_DirtyUniforms(GPU_VERTEX_SHADER);
    for(auto& dirty:C3D_IVUnifDirty[GPU_VERTEX_SHADER])dirty=true; // Citro3D 1.7.1 never marks int uniforms ever-dirty
    C3D_BoolUnifsDirty[GPU_VERTEX_SHADER]=true;
    ++gxPicaStateSerial;
}
}
void requestPicaBlockCapture(bool keepCull){
    auto& c=blockCapture;
    c.requested=true;c.done=c.foreignUnits=c.culledWhole=false;c.keepCull=keepCull;c.variant=0;
}
void cancelPicaBlockCapture(){
    auto& c=blockCapture;
    c.requested=c.done=c.foreignUnits=c.culledWhole=c.keepCull=false;
}
bool picaBlockCaptureForeignUnits(){return blockCapture.foreignUnits;}
bool picaBlockCaptureCulledWhole(){return blockCapture.culledWhole;}
bool takePicaBlockCapture(PicaBlockCapture& out){
    auto& c=blockCapture;
    if(!c.done)return false;
    c.done=false;
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(buffer!=c.buffer||offset<c.end||platformGpuSpanSerial()!=c.span)return false;
    out={c.buffer+c.start,c.end-c.start,c.uniformBase,c.multiTexture,c.variant};
    return true;
}
// Off-screen culling (gx_pica.hpp setGxCulling). Drawing-side state: only
// submitNativeRigid reaches the cache, on the thread that draws.
namespace {
namespace residentCull = gx::resident_cull;
constexpr unsigned cullEntryCapacity=2048,cullBlockCapacity=8192,cullRefinementCapacity=16384;
constexpr unsigned cullIndices=residentCull::coarseIndices;
// Position matrix row -1 indicates a mixed palette. Refinement stores
// either ordered sub-blocks of one row or one bound per row of the list.
struct CullEntry {
    const void* vertices;
    const std::uint16_t* indices;
    unsigned count,first,blocks;
    std::int16_t row,springBatch;
    std::uint32_t refinementFirst,refinementCount;
    unsigned paletteOffset{},paletteCount{};
    bool outsideLast{};
};
CullEntry* cullEntries{};
residentCull::Box* cullBlocks{};
residentCull::MatrixBox* cullRefinement{};
unsigned cullBlocksUsed{},cullRefinementUsed{},refinementCapacity{};
struct OrderedCullCache {
    struct Entry {
        unsigned offset;
        residentCull::Box bounds;
    };
    Entry entries[cullEntryCapacity];
    residentCull::Bounds boxes[residentCull::orderedBoxCapacity];
};
OrderedCullCache* orderedCull{};
unsigned orderedCullUsed{};
bool orderedCullUnavailable{};
constexpr unsigned paletteRunsCapacity=4096;
std::unique_ptr<residentCull::PaletteRun[]> paletteRuns;
unsigned paletteRunsUsed{};
bool paletteRunsUnavailable{};
struct PaletteCullResult {
    const CullEntry* source{};
    residentCull::PaletteClipInputs inputs;
    residentCull::Runs runs,exact;
    std::array<std::int8_t,10> offsets;
    unsigned skinEntries{},mask{};
    bool requestedExact{};
};
std::unique_ptr<std::array<PaletteCullResult,16>> cachedPaletteResults;
std::uint32_t cullVertexEpoch{};
constexpr unsigned edgeRefinementCapacity=2048;
constexpr unsigned minEdgeIndices=8*residentCull::coarseIndices;
std::uint32_t cullEpoch{};
bool cullRefine{},cullUnavailable{};
// Counters for reportGxCulling (game thread): atomics, written by the drawing side.
std::atomic<std::uint32_t> cullDraws{},cullDrawsWhole{},cullIndicesSeen{},cullIndicesCut{},cullDrawCalls{},cullMisses{},cullFull{};
std::atomic<std::uint32_t> beastBodyLodDraws{},beastBodyLodIndices{};
std::atomic<std::uint32_t> mirrorPlaneBuilds{},mirrorPlaneHits{};
std::atomic<std::uint32_t> mirrorClipHits{},mirrorClipMisses{},mirrorIndexCuts{},mirrorIndexCompactions{};
std::atomic<std::uint32_t> mirrorLodDraws{},mirrorLodIndices{};
std::atomic<std::uint32_t> linkBodyLodNative{},linkBodyLodPrepared{},linkBodyLodIndices{};
std::atomic<std::uint32_t> springCuts{},springUses{},springBuilds{};
std::atomic<std::uint32_t> foliageBatches{},foliageChanged{},foliageRemoved{};
struct SpringSelection {
    const CullEntry* entry{};
    std::unique_ptr<std::uint16_t[]> selected;
    spring::Point extent{};
    spring::Envelope envelope{};
    unsigned count{};
    bool facing{}, ready{}, observing{};
    std::uint32_t lastProbe = ~0u;
};
std::array<SpringSelection, std::size(spring::batches)> springSelections;
std::unique_ptr<spring::Scratch> springScratch;

// Only compact a verified spring batch when its single submission beats the
// current cull. Reuse the CPU list while its conservative clip bounds hold.
// The regular frame arena owns each GPU copy until its fence.
bool springIndices(const CullEntry& entry, const gx::RigidVertexPlan& rigid, bool facing,
                   unsigned previousCount, const std::uint16_t*& result, unsigned& count) {
    const unsigned slot = unsigned(entry.springBatch);
    if (slot >= springSelections.size() || entry.row < 0 || previousCount < 96) return false;
    auto& s = springSelections[slot];
    const auto nv = spring::batches[slot].vertices;
    const auto frame = std::uint32_t(gx::textureFrameCounter);
    const bool probe = frame % std::size(spring::batches) == slot && s.lastProbe != frame;
    if (s.entry != &entry) {
        if (!probe) return false;
        s.entry = nullptr;
        if (!s.selected) s.selected.reset(new(std::nothrow) std::uint16_t[entry.count]);
        if (!springScratch) springScratch.reset(new(std::nothrow) spring::Scratch);
        if (!s.selected || !springScratch) return false;
        s.extent = {};
        const auto* records = static_cast<const std::uint8_t*>(entry.vertices);
        for (unsigned i = 0; i < nv; ++i) {
            spring::Point p;
            std::memcpy(p.data(), records+32*i, sizeof(p));
            for (unsigned k = 0; k < 3; ++k) {
                if (!(std::fabs(p[k]) <= residentCull::inputLimit)) return false;
                s.extent[k] = std::max(s.extent[k], std::fabs(p[k]));
            }
        }
    }
    spring::View view;
    if (!spring::view(rigid.uniforms, unsigned(entry.row), s.extent, view)) return false;
    const bool reusable = s.entry == &entry && s.facing == facing && s.envelope.contains(view,s.extent);
    if (!reusable || !s.ready) {
        // A single batch may rebuild per picture. Moving outside its envelope
        // uses the ordinary cull until two successive probes agree on a view.
        if (!probe) return false;
        s.lastProbe = frame;
        if (!reusable || !s.observing) {
            s.envelope.reset(view);
            s.entry = &entry;
            s.facing = facing;
            s.ready = false;
            s.observing = true;
            return false;
        }
        springBuilds.fetch_add(1,std::memory_order_relaxed);
        s.count = spring::select({entry.indices,entry.count}, static_cast<const std::uint8_t*>(entry.vertices),
                                 nv, *springScratch, s.selected.get(), s.envelope, facing);
        s.ready = true;
        s.observing = false;
    }
    if (s.count + 96 > previousCount) return false;
    if (s.count) {
        residentCull::Runs whole;
        whole.add(0,s.count);
        result = stageGxIndexRuns({s.selected.get(),s.count},whole);
        if (!result) return false;
    }
    count = s.count;
    springUses.fetch_add(1,std::memory_order_relaxed);
    springCuts.fetch_add(previousCount-s.count,std::memory_order_relaxed);
    return true;
}
void prepareCullRefinement(CullEntry& entry) {
    if (!cullRefine && (entry.row < 0 || entry.count < minEdgeIndices)) return;
    if (!refinementCapacity) {
        refinementCapacity = cullRefine ? cullRefinementCapacity : edgeRefinementCapacity;
        cullRefinement = static_cast<residentCull::MatrixBox*>(std::malloc(refinementCapacity*sizeof(residentCull::MatrixBox)));
    }
    if (!cullRefinement) return;
    constexpr unsigned stride = sizeof(gx::CompactRigidVertex);
    constexpr unsigned matrixOffset = offsetof(gx::CompactRigidVertex, matrix);
    static_assert(stride == sizeof(gx::CompactRigidVertexMT) && matrixOffset == offsetof(gx::CompactRigidVertexMT, matrix));
    const auto* base = static_cast<const std::uint8_t*>(entry.vertices);
    auto* boxes = cullRefinement + cullRefinementUsed;
    const unsigned remaining = refinementCapacity - cullRefinementUsed;
    unsigned written = 0;
    if (entry.row >= 0) {
        if (entry.count < residentCull::minFineIndices) return;
        const unsigned fineCount = (entry.count + residentCull::fineIndices - 1) / residentCull::fineIndices;
        if (fineCount >= remaining) return;
        residentCull::Bounds list;
        written = 1; // Whole bounds followed by the sub-blocks in draw order.
        for (unsigned first = 0; first < entry.count; first += residentCull::fineIndices) {
            residentCull::Bounds bounds;
            const unsigned end = std::min(first + residentCull::fineIndices, entry.count);
            for (unsigned i = first; i < end; ++i) {
                float position[3];
                std::memcpy(position, base + std::size_t(entry.indices[i]) * stride, sizeof(position));
                if (!bounds.add(position)) return;
            }
            list.include(bounds);
            boxes[written++] = {bounds.box(), unsigned(entry.row)};
        }
        boxes[0] = {list.box(), unsigned(entry.row)};
    } else {
        if (entry.count < residentCull::minMultiIndices) return;
        std::array<residentCull::Bounds, 10> bounds;
        std::array<unsigned, 10> rows;
        for (unsigned i = 0; i < entry.count; ++i) {
            const auto* vertex = base + std::size_t(entry.indices[i]) * stride;
            const unsigned row = vertex[matrixOffset];
            const auto rowEnd = rows.begin() + written;
            const auto found = std::find(rows.begin(), rowEnd, row);
            const unsigned slot = unsigned(found - rows.begin());
            if (found == rowEnd) {
                if (written == rows.size() || written == remaining) return;
                rows[written++] = row;
            }
            float position[3];
            std::memcpy(position, vertex, sizeof(position));
            if (!bounds[slot].add(position)) return;
        }
        for (unsigned i = 0; i < written; ++i) boxes[i] = {bounds[i].box(), rows[i]};
    }
    entry.refinementFirst = cullRefinementUsed;
    entry.refinementCount = written;
    cullRefinementUsed += written;
}
CullEntry* cullEntry(const void* vertices,const std::uint16_t* indices,unsigned count,unsigned vertexBytes,bool identifySpring){
    if(cullUnavailable)return nullptr;
    if(!cullEntries){
        cullEntries=static_cast<CullEntry*>(std::calloc(cullEntryCapacity,sizeof(CullEntry)));
        cullBlocks=static_cast<residentCull::Box*>(std::malloc(cullBlockCapacity*sizeof(residentCull::Box)));
        if(!cullEntries||!cullBlocks){std::free(cullEntries);std::free(cullBlocks);cullEntries=nullptr;cullBlocks=nullptr;cullUnavailable=true;return nullptr;}
        cullEpoch=residentIndexEpoch();
    }
    // A new fill of the resident index pool: every list may be another one.
    const auto* vertexCache=gx::staticCompactCache();
    const auto vertexEpoch=vertexCache?vertexCache->epoch:0;
    if(const auto epoch=residentIndexEpoch();epoch!=cullEpoch||vertexEpoch!=cullVertexEpoch){
        for (auto& selection : springSelections) selection = {};
        springScratch.reset();
        cullVertexEpoch=vertexEpoch;
        // All-zero is the empty entry. The batch-1203 merge (5f4c459) put the
        // three resets below inside this line's comment: the epoch then never
        // matched again, so every submit after the first pool refill cleared
        // the 2048 entries (~80 KB) and found the block arena full (no cull).
        std::memset(static_cast<void*>(cullEntries),0,cullEntryCapacity*sizeof(CullEntry));
        cullBlocksUsed=0;cullRefinementUsed=0;cullEpoch=epoch;
        if(orderedCull){
            std::memset(orderedCull->entries,0,sizeof(orderedCull->entries));
            orderedCullUsed=0;
        }
        paletteRunsUsed=0;
        if(cachedPaletteResults)
            for(auto& result:*cachedPaletteResults)result.source=nullptr;
    }
    unsigned slot=unsigned((reinterpret_cast<std::uintptr_t>(indices)>>4)*2654435761u)%cullEntryCapacity;
    for(unsigned probe=0;probe<16;++probe,slot=(slot+1)%cullEntryCapacity){
        auto& e=cullEntries[slot];
        if(e.indices==indices&&e.vertices==vertices&&e.count==count){
            if(identifySpring&&e.springBatch==-2)
                e.springBatch=std::int16_t(e.row>=0?spring::identify(vertices,indices,count):-1);
            return &e;
        }
        if(e.indices)continue;
        // A list seen for the first time: its blocks, read from the resident
        // records (position at 0, position matrix row at 26, gx_gpu_geometry.hpp).
        const unsigned blocks=(count+cullIndices-1)/cullIndices;
        if(blocks>cullBlockCapacity-cullBlocksUsed){cullFull.fetch_add(1,std::memory_order_relaxed);return nullptr;}
        cullMisses.fetch_add(1,std::memory_order_relaxed);
        const auto* base=static_cast<const std::uint8_t*>(vertices);
        std::int32_t row=-2;
        for(unsigned b=0;b<blocks;++b){
            float low[3]{1e30f,1e30f,1e30f},high[3]{-1e30f,-1e30f,-1e30f};
            const unsigned end=std::min(count,(b+1)*cullIndices);
            for(unsigned n=b*cullIndices;n<end;++n){
                const auto* record=base+std::size_t(indices[n])*vertexBytes;
                float position[3];std::memcpy(position,record,sizeof(position));
                for(unsigned c=0;c<3;++c){low[c]=std::min(low[c],position[c]);high[c]=std::max(high[c],position[c]);}
                const std::int32_t matrix=static_cast<std::int8_t>(record[26]);
                if(row==-2)row=matrix;else if(row!=matrix)row=-1;
            }
            auto& block=cullBlocks[cullBlocksUsed+b];
            for(unsigned c=0;c<3;++c){
                // A non-finite position is never culled (the box covers everything).
                if(!(std::isfinite(low[c])&&std::isfinite(high[c]))){low[c]=-1e30f;high[c]=1e30f;row=-1;}
                block.center[c]=0.5f*(low[c]+high[c]);block.extent[c]=0.5f*(high[c]-low[c]);
            }
        }
        const int springBatch = identifySpring ? (row>=0?spring::identify(vertices,indices,count):-1) : -2;
        e={vertices,indices,count,cullBlocksUsed,blocks,std::int16_t(row<0?-1:row),std::int16_t(springBatch),0,0};cullBlocksUsed+=blocks;
        prepareCullRefinement(e);
        return &e;
    }
    cullFull.fetch_add(1,std::memory_order_relaxed);
    return nullptr;
}
// The runs of blocks to draw, as [first index, index count) pairs. False:
// draw the whole list. The planes are those of the PICA clip volume
// (-w <= x,y <= w, -w <= z <= 0), outside meaning every vertex of the block
// is beyond one of them (the far plane is not used). A multi-texture draw
// whose clip z its program clamps (u[10].w = 1, GX clip off: the sky) is
// tested against x and y only; in the single-texture program u[10] is the
// ambient colour and z is never clamped. The box must be outside by a margin
// of 1/1024 of the magnitudes involved (the PICA computes in 24-bit floats).
bool cullCoarseRuns(const gx::RigidVertexPlan& rigid,bool multiTexture,const CullEntry& e,residentCull::Runs& runs){
    if(e.row<0||unsigned(e.row)+3>rigid.uniforms.size())return false;
    const auto& u=rigid.uniforms;
    // Clip rows C = P * [M; 0 0 0 1].
    float clip[4][4];
    for(unsigned i=0;i<4;++i)for(unsigned j=0;j<4;++j){
        float sum=j==3?u[6+i][3]:0.0f;
        for(unsigned k=0;k<3;++k)sum+=u[6+i][k]*u[unsigned(e.row)+k][j];
        clip[i][j]=sum;
    }
    const bool depthClamped=multiTexture&&u[10][3]>0;
    float planes[5][4];unsigned planeCount=0;
    for(unsigned axis=0;axis<2;++axis)for(const float sign:{1.0f,-1.0f}){
        for(unsigned j=0;j<4;++j)planes[planeCount][j]=sign*clip[axis][j]-clip[3][j];
        ++planeCount;
    }
    if(!depthClamped){for(unsigned j=0;j<4;++j)planes[planeCount][j]=clip[2][j];++planeCount;}
    for(unsigned q=0;q<planeCount;++q)for(const float value:planes[q])if(!std::isfinite(value))return false;
    // Adjacent blocks frequently leave the view through the same plane.
    // Keep that plane first for the rest of this list, with the same bounds.
    unsigned firstPlane=0;
    for(unsigned b=0;b<e.blocks;++b){
        const auto& block=cullBlocks[e.first+b];
        if(residentCull::coarseOutside(planes[firstPlane],block))continue;
        bool outside=false;
        for(unsigned q=0;q<planeCount;++q){
            if(q==firstPlane||!residentCull::coarseOutside(planes[q],block))continue;
            firstPlane=q;
            outside=true;
            break;
        }
        const unsigned first=b*cullIndices;
        if (!outside && !runs.add(first,std::min(e.count,first+cullIndices))) return false;
    }
    return true;
}
// A row the draw placed a matrix at (slot palette or merged skin palette).
bool placedRow(const gx::RigidVertexPlan& rigid, unsigned row) {
    if (rigid.skinEntries)
        return (row < 6 && row % 3 == 0 && row / 3 < rigid.skinEntries) ||
               (row >= skin::paletteRow && (row - skin::paletteRow) % 3 == 0 && 2 + (row - skin::paletteRow) / 3 < rigid.skinEntries);
    return std::find(rigid.matrixOffsets.begin(), rigid.matrixOffsets.end(), std::int8_t(row)) != rigid.matrixOffsets.end();
}
bool cullOrderedRuns(const gx::RigidVertexPlan& rigid, bool multiTexture, const CullEntry& entry, residentCull::Runs& runs, residentCull::Runs* exact=nullptr) {
    if (entry.count < residentCull::minOrderedIndices || entry.row < 0 ||
        orderedCullUnavailable || !placedRow(rigid, unsigned(entry.row))) return false;
    if (!orderedCull) {
        // Allocate only on the switched path. These bounds are CPU-only.
        orderedCull = static_cast<OrderedCullCache*>(std::malloc(sizeof(OrderedCullCache)));
        if (!orderedCull) {
            orderedCullUnavailable = true;
            return false;
        }
        std::memset(orderedCull->entries, 0, sizeof(orderedCull->entries));
    }
    auto& ordered = orderedCull->entries[&entry - cullEntries];
    constexpr unsigned unavailable = ~0u;
    const unsigned count = residentCull::orderedBoxCount(entry.count);
    if (!ordered.offset) {
        ordered.offset = unavailable;
        if (count > residentCull::orderedBoxCapacity - orderedCullUsed) return false;
        const auto* vertices = static_cast<const std::uint8_t*>(entry.vertices);
        if (!residentCull::buildOrderedBounds({entry.indices, entry.count},
                [vertices](std::uint16_t index, float (&position)[3]) {
                    std::memcpy(position, vertices + std::size_t(index) * sizeof(gx::CompactRigidVertex), sizeof(position));
                }, {orderedCull->boxes + orderedCullUsed, count}, ordered.bounds)) return false;
        ordered.offset = orderedCullUsed + 1;
        orderedCullUsed += count;
    }
    if (ordered.offset == unavailable) return false;
    const unsigned mask = multiTexture && rigid.uniforms[10][3] > 0 ?
        residentCull::sidePlanes : residentCull::allPlanes;
    residentCull::Planes planes;
    return residentCull::makePlanes(rigid.uniforms, unsigned(entry.row), mask, planes) &&
        residentCull::orderedRuns(planes, mask, ordered.bounds, {cullBlocks + entry.first, entry.blocks},
                                  {orderedCull->boxes + ordered.offset - 1, count}, entry.count, runs, exact);
}
bool cullPaletteRuns(const gx::RigidVertexPlan& rigid,bool multiTexture,CullEntry& entry,
                     residentCull::Runs& runs,residentCull::Runs* exact) {
    if (paletteRunsUnavailable) return false;
    if (!paletteRuns) {
        paletteRuns.reset(new(std::nothrow) residentCull::PaletteRun[paletteRunsCapacity]);
        if (!paletteRuns) {
            paletteRunsUnavailable = true;
            return false;
        }
    }
    if (entry.paletteOffset == 0) {
        entry.paletteOffset = paletteRunsUsed + 1;
        const auto* vertices = static_cast<const std::uint8_t*>(entry.vertices);
        entry.paletteCount = residentCull::buildPaletteRuns({entry.indices, entry.count},
            [vertices](std::uint16_t index, float (&position)[3]) {
                const auto* record = vertices + std::size_t(index) * sizeof(gx::CompactRigidVertex);
                std::memcpy(position, record, sizeof(position));
                return unsigned(record[offsetof(gx::CompactRigidVertex,matrix)]);
            }, {paletteRuns.get() + paletteRunsUsed, paletteRunsCapacity - paletteRunsUsed});
        paletteRunsUsed += entry.paletteCount;
    }
    if (!entry.paletteCount) return false;

    const unsigned mask = multiTexture && rigid.uniforms[10][3] > 0 ?
        residentCull::sidePlanes : residentCull::allPlanes;
    const auto* spans = paletteRuns.get() + entry.paletteOffset - 1;
    const auto copyRuns=[](residentCull::Runs& out,const residentCull::Runs& in){
        std::copy_n(in.ranges,in.size,out.ranges);
        out.size=in.size;
        out.indices=in.indices;
    };
    PaletteCullResult* saved=nullptr;
    if(features::on(features::More::mirrorClipReuse)){
        if(!cachedPaletteResults)
            cachedPaletteResults.reset(new(std::nothrow) std::array<PaletteCullResult,16>);
        if(cachedPaletteResults){
            unsigned slot=unsigned(&entry-cullEntries)%cachedPaletteResults->size();
            saved=&(*cachedPaletteResults)[slot];
            if(saved->source==&entry&&saved->requestedExact==bool(exact)&&saved->mask==mask&&
               saved->offsets==rigid.matrixOffsets&&saved->skinEntries==rigid.skinEntries&&
               saved->inputs.matches(rigid.uniforms)){
                copyRuns(runs,saved->runs);
                if(exact)copyRuns(*exact,saved->exact);
                mirrorClipHits.fetch_add(1,std::memory_order_relaxed);
                return true;
            }
            mirrorClipMisses.fetch_add(1,std::memory_order_relaxed);
        }
    }
    residentCull::OrderedRuns selected;
    residentCull::Planes planes;
    constexpr unsigned rows=std::tuple_size_v<gx::UniformRows>;
    residentCull::DrawPlaneCache<rows,skin::maxMatrices> cache;
    const bool reusePlanes=features::on(features::More::mirrorPlanes);
    auto* exactOut=exact;
    unsigned previousRow = residentCull::mixedRows, first = 0;
    const residentCull::Planes* prepared=nullptr;
    for (unsigned i = 0; i < entry.paletteCount; ++i) {
        const auto& [bound, end] = spans[i];
        if (bound.row != previousRow) {
            previousRow = bound.row;
            prepared=nullptr;
            if (bound.row < rows && placedRow(rigid, bound.row)) {
                if (reusePlanes) prepared=cache.find(rigid.uniforms,bound.row,mask);
                else if (residentCull::makePlanes(rigid.uniforms,bound.row,mask,planes)) prepared=&planes;
            }
        }
        if (!prepared || !residentCull::classify(*prepared, bound.box, mask).outside) {
            selected.keep(first, end);
            if(exactOut&&!exactOut->add(first,end)){
                exactOut->size=exactOut->indices=0;
                exactOut=nullptr;
            }
        }
        first = end;
    }
    if (reusePlanes) {
        mirrorPlaneBuilds.fetch_add(cache.count,std::memory_order_relaxed);
        mirrorPlaneHits.fetch_add(cache.reused,std::memory_order_relaxed);
    }
    selected.finish(runs);
    if(saved){
        saved->source=&entry;
        saved->requestedExact=bool(exact);
        saved->mask=mask;
        saved->offsets=rigid.matrixOffsets;
        saved->skinEntries=rigid.skinEntries;
        saved->inputs.save({spans,entry.paletteCount},rigid.uniforms);
        copyRuns(saved->runs,runs);
        if(exact)copyRuns(saved->exact,*exact);
    }
    return true;
}
bool cullRuns(const gx::RigidVertexPlan& rigid, bool multiTexture, const CullEntry& entry, residentCull::Runs& runs) {
    if (cullRefine && entry.refinementCount) {
        const std::span boxes(cullRefinement + entry.refinementFirst, entry.refinementCount);
        const unsigned mask = multiTexture && rigid.uniforms[10][3] > 0 ?
            residentCull::sidePlanes : residentCull::allPlanes;
        if (entry.row < 0) {
            for (const auto& box : boxes)
                if (box.row >= rigid.uniforms.size() || !placedRow(rigid, unsigned(box.row)))
                    return false;
            return residentCull::outsidePalette(rigid.uniforms, boxes, mask);
        }
        residentCull::Planes planes;
        if (residentCull::makePlanes(rigid.uniforms, unsigned(entry.row), mask, planes) &&
            residentCull::refine(planes, mask, boxes.front().box, {cullBlocks + entry.first, entry.blocks}, boxes.subspan(1), entry.count, runs))
            return true;
        runs.size = runs.indices = 0;
    }
    if (!cullCoarseRuns(rigid,multiTexture,entry,runs)) return false;
    // Tighten the ends of each already ordered coarse run. Interior holes
    // remain in their draw, so this refinement never adds an index upload or a draw.
    if (!cullRefine && entry.refinementCount && runs.indices >= residentCull::minFineIndices) {
        const auto* fine=cullRefinement+entry.refinementFirst+1;
        residentCull::Planes planes;
        if (residentCull::makePlanes(rigid.uniforms, unsigned(entry.row), residentCull::sidePlanes, planes)) {
            const unsigned n=runs.size;
            runs.size=runs.indices=0;
            for (unsigned i=0;i<n;++i) {
                unsigned first=runs.ranges[i].first;
                unsigned end=first+runs.ranges[i].count;
                while (first<end && residentCull::classify(planes,fine[first/residentCull::fineIndices].box,residentCull::sidePlanes).outside)
                    first=std::min(end,first+residentCull::fineIndices);
                while (first<end && residentCull::classify(planes,fine[(end-1)/residentCull::fineIndices].box,residentCull::sidePlanes).outside)
                    end=(end-1)/residentCull::fineIndices*residentCull::fineIndices;
                if (first<end) runs.add(first,end);
            }
        }
    }
    return true;
}
}
void setGxCulling(bool on,bool refine,bool spring){cullOn=on;cullRefine=on&&refine;springGeometry=on&&spring;}
namespace {std::atomic<std::uint32_t> earlyRejected{};}
bool outsideResidentView(const void* vertices,const std::uint16_t* indices,unsigned count,
                         const std::array<float,16>& projection,const std::uint32_t* matrix,
                         const std::array<float,3>& origin){
    if(!cullOn||!count||!indices||!vertices)return false;
    auto* entry=cullEntry(vertices,indices,count,sizeof(gx::CompactRigidVertexMT),false);
    // History only selects which lists to check. Reprove every block against
    // the live transform, even when the camera and actor appeared stationary.
    if(!entry||!entry->outsideLast||entry->row!=0)return false;
    std::array<residentCull::Uniform,10> rows;
    std::memcpy(rows.data(),matrix,12*sizeof(float));
    std::memcpy(rows.data()+6,projection.data(),sizeof(projection));
    if(origin[0]!=0||origin[1]!=0||origin[2]!=0){
        for(unsigned i=0;i<3;++i){
            auto& m=rows[i];
            m[3]=float(double(m[3])+double(m[0])*origin[0]+double(m[1])*origin[1]+double(m[2])*origin[2]);
        }
    }
    residentCull::Planes planes;
    if(!residentCull::makePlanes(rows,0,residentCull::sidePlanes,planes))return false;
    for(unsigned b=0;b<entry->blocks;++b){
        const auto& box=cullBlocks[entry->first+b];
        for(unsigned i=0;i<3;++i)
            if(!(std::fabs(box.center[i])+box.extent[i]<=residentCull::inputLimit))return false;
        if(!residentCull::classify(planes,box,residentCull::sidePlanes).outside)return false;
    }
    earlyRejected.fetch_add(1,std::memory_order_relaxed);
    return true;
}
void reportGxCulling(){
    static unsigned pictures;
    if(++pictures<300)return;
    const double n=pictures;pictures=0;
    const auto take=[](std::atomic<std::uint32_t>& value){return value.exchange(0,std::memory_order_relaxed);};
    const auto draws=take(cullDraws),whole=take(cullDrawsWhole),seen=take(cullIndicesSeen),cut=take(cullIndicesCut);
    const auto early=take(earlyRejected);
    if(early)OSReport("Native early view rejects: %u resident lists before material setup\n",early);
    const auto runs=take(cullDrawCalls),misses=take(cullMisses),full=take(cullFull);
    const unsigned builds=take(springBuilds),uses=take(springUses),cuts=take(springCuts);
    const unsigned thinDraws=take(springThinDraws),thinFresh=take(springThinFresh),thinIndices=take(springThinIndices);
    const unsigned candidates=take(foliageBatches),changed=take(foliageChanged),removed=take(foliageRemoved);
    const auto beastLevels=take(beastBodyLodDraws),beastSaved=take(beastBodyLodIndices);
    if(beastLevels)OSReport("Native E_S2 body levels: %u draws, %u indices saved\n",beastLevels,beastSaved);
    const auto planeBuilds=take(mirrorPlaneBuilds),planeHits=take(mirrorPlaneHits);
    if(planeBuilds)OSReport("Native Mirror Chamber clip planes: %u built, %u reused\n",planeBuilds,planeHits);
    const unsigned clipHits=take(mirrorClipHits),clipMisses=take(mirrorClipMisses);
    if(clipHits||clipMisses)OSReport("Native Mirror Chamber clip results: %u reused, %u rebuilt\n",clipHits,clipMisses);
    const unsigned packs=take(mirrorIndexCompactions),gateCuts=take(mirrorIndexCuts);
    if(packs)OSReport("Native Mirror Chamber gate indices: %u lists packed, %u more indices culled\n",packs,gateCuts);
    const unsigned lodDraws=take(mirrorLodDraws),lodIndices=take(mirrorLodIndices);
    if(lodDraws)OSReport("Native Mirror mechanism mesh: %u reduced draws, %u indices saved\n",lodDraws,lodIndices);
    const unsigned linkBodyNative=take(linkBodyLodNative),linkBodyPrepared=take(linkBodyLodPrepared),linkBodyCut=take(linkBodyLodIndices);
    if(linkBodyNative||linkBodyPrepared)
        OSReport("Native Link body reduced mesh: %u native, %u prepared PICA draws, %u visible indices saved\n",
                 linkBodyNative,linkBodyPrepared,linkBodyCut);
#if defined(__3DS__)
    const auto batched=take(casterBatches),saved=take(casterSaved);
    if(batched)OSReport("Native shadow batches: %u draws, %u saved draws\n",batched,saved);
#endif
    if(candidates)OSReport("Native distant foliage over %u pictures: candidate batches=%u changed=%u removed indices=%u\n",
        unsigned(n),candidates,changed,removed);
    if(thinDraws)OSReport("Native SP104 reduced foliage: %u draws (%u fresh), %u source indices removed over 300 pictures\n",thinDraws,thinFresh,thinIndices);
    if(builds||uses)OSReport("Native background visibility: selections=%u submissions=%u indices_saved=%u over 300 pictures\n",builds,uses,cuts);
    if(!cullOn&&!draws)return;
    OSReport("Native off-screen culling%s, last %u pictures, per picture: resident draws %.1f (%.1f left out whole), indices %.0f of %.0f left out (%.1f %%), "
        "draw calls %.1f; new lists %lu, cache full %lu\n",cullRefine?" (refined)":cullOn?"":" (off: SD switch)",unsigned(n),draws/n,whole/n,cut/n,seen/n,seen?100.0*cut/seen:0.0,runs/n,
        static_cast<unsigned long>(misses),static_cast<unsigned long>(full));
}
bool submitNativeRigid(const gx::RasterPlan& p,const gx::PicaMaterialPlan& material,const gx::RigidVertexPlan& rigid,const void* vertices,const std::uint16_t* indices,unsigned indexCount,unsigned caster,bool chained,
                       const NativeRigidLevels* levels,bool verifyStableUniformRows){
    const unsigned fullCount=indexCount;
    GxProfileScope profile(GxProfilePart::submit);
    // An alpha union leaves its second alpha test behind (state invalidated):
    // it never runs as a continuation, and always applies its state.
    const bool unionMesh=p.alphaUnion&&picaAlphaUnionMesh(p);
    if(unionMesh)chained=false;
    // A block capture sends the whole state (the same state a continuation
    // runs under) and is never an alpha union (two draws).
    const bool capturing=blockCapture.requested&&!unionMesh&&drawFade==255;
    // A capture that keeps the cull (Native Link PICA) sends the runs a
    // native draw sends; the others keep the whole list (replayed under
    // other cameras).
    const bool captureCulls=capturing&&blockCapture.keepCull;
    blockCapture.requested=false;blockCapture.done=false;blockCapture.culledWhole=false;
    if(!chained)++gxPicaStateSerial;
    if(!ready||(p.alphaUnion&&!unionMesh)||p.alphaInterval.enabled||!alphaIntervalCopySafe()||!rigid.lights||rigid.lights>8)return reject("PICA rigid state invalid");
    const bool mt=rigid.multiTexture;
    if(mt&&!rigid.compact)return reject("PICA multi-texture requires compact records");
    // A block capture keeps the general program: kept blocks replay its words.
    // A capture that keeps the cull (Native Link PICA) runs the program
    // today's draw runs, a variant included: its words carry that program's
    // configuration and its prepared draw is drawn only under it.
    const auto chosen=rigidProgramFor(rigid,false,capturing&&!captureCulls);
    if(capturing)blockCapture.variant=chosen.variant;
    shaderProgram_s* const bound=chosen.program;
    const int uniforms=mt?rigidMtUniforms:rigidUniforms,loop=mt?rigidMtLoop:rigidLoop;
    const unsigned count=rigid.uniformCount();
    if(!rigid.matrices||rigid.matrices>(rigid.skinEntries?skin::maxMatrices:10)||count>rigid.uniforms.size()||(mt&&count>rigid.paletteLimit()))
        return reject("PICA rigid palette invalid");
    residentCull::Runs runs;
    bool bounded=false;
    const bool wantOrdered=features::on(features::Id::worldCull)&&!cullRefine;
    const unsigned owner=gxDrawOwnerNow();
    const bool mirrorGeometry=features::mirrorChamber&&features::on(features::Id::modelLod)&&
        (owner==roomModelOwner||owner==mirrorChainOwner)&&p.depth.enabled&&p.depth.write&&indexCount>=3072;
    // A capture that keeps the cull (the player's shapes, gx_command_draw.cpp
    // keepLinkCapture) chooses the level as the draw would: its draws are
    // the ones a native draw sends; a block capture keeps the full list.
    const bool chooseLevel=levels&&levels->scene&&(!capturing||blockCapture.keepCull);
    const bool compactFoliage=features::on(features::Id::roomFoliage)&&p.alpha.comparison!=7&&
        p.depth.enabled&&p.depth.write&&gxDrawOwnerNow()==roomModelOwner&&!chooseLevel;
    if(!chooseLevel&&mt&&rigid.compact&&!rigid.wideRecord){
        const auto selected=selectSpringFoliage(springFoliageSlot(p,vertices,indexCount),vertices,{indices,indexCount},true);
        if(selected.data()!=indices){
            indices=selected.data();
            indexCount=selected.size();
            // Level and shadow recipes address the original list.
            levels=nullptr;
        }
    }
    residentCull::Runs exact;
    const std::uint16_t* compactIndices=nullptr;
    unsigned compactCount=0;
    const void* sceneVertices=vertices;
    unsigned submittedForLevel=indexCount;
    // Block recording must retain the full list for replay under other cameras.
    // Alpha unions use the full list twice under different tests.
    if(cullOn&&rigid.compact&&!unionMesh&&(!capturing||captureCulls)&&indices&&indexCount>=3&&indexCount%3==0){
        GxNamedProfileScope scope(DUSK_GX_PROFILE_INDEX("submit.cull"));
        auto* entry=cullEntry(vertices,indices,indexCount,sizeof(gx::CompactRigidVertex),springGeometry);
        if(entry) {
            const bool packMirrorPalette=mirrorGeometry&&entry->row<0&&!chooseLevel&&!capturing&&
                features::on(features::More::mirrorGatePack);
            if(mirrorGeometry&&entry->row<0){
                bounded=cullPaletteRuns(rigid,mt,*entry,runs,packMirrorPalette?&exact:nullptr);
            }else if((wantOrdered||compactFoliage||mirrorGeometry)&&!chooseLevel) {
                bounded=cullOrderedRuns(rigid,mt,*entry,runs,(compactFoliage||mirrorGeometry)?&exact:nullptr);
                // Compare with the submission this switch replaces. Leave
                // less than one list's estimated vertex cost in the arena.
                if(!wantOrdered){runs.size=runs.indices=0;bounded=false;}
            }
            if(!bounded) bounded=cullRuns(rigid,mt,*entry,runs);
            entry->outsideLast=bounded&&!runs.size;
            const unsigned originalCount=bounded?runs.indices:indexCount;
            const unsigned originalRuns=bounded?runs.size:1;
            const bool useExact=exact.size>1&&exact.indices<=originalCount&&
                (originalCount-exact.indices>=384||originalRuns>=3);
            const bool springRoom=springGeometry&&entry->springBatch>=0&&!chooseLevel&&mt&&!rigid.wideRecord&&
                gxDrawOwnerNow()==roomModelOwner&&features::on(features::Id::modelLod)&&
                placedRow(rigid,unsigned(entry->row));
            const bool facing=springRoom&&gx::picaCull(p.cull)==1&&rigid.uniforms[10][3]==0&&
                gx::currentTargetExtent.pixelWidth==400&&gx::currentTargetExtent.pixelHeight==240;
            const bool foliage=levels && levels->foliage && !rigid.wideRecord && entry->row>=0 &&
                gxDrawOwnerNow()==roomModelOwner && placedRow(rigid,unsigned(entry->row));
            residentCull::Runs fullRun;
            if(foliage && !bounded) fullRun.add(0,indexCount);
            const auto& visible=useExact?exact:bounded?runs:fullRun;
            if(foliage)foliageBatches.fetch_add(1,std::memory_order_relaxed);
            if(foliage && stageFoliageGeometry(sceneVertices,compactIndices,compactCount,levels->vertexCount,
                    indices,visible,{levels->foliage,levels->foliageWords},rigid.uniforms.data()+entry->row)) {
                foliageChanged.fetch_add(1,std::memory_order_relaxed);
                foliageRemoved.fetch_add(visible.indices-compactCount,std::memory_order_relaxed);
                if(!compactCount){bounded=true;runs.size=runs.indices=0;}
            }else if(!foliage&&springRoom&&springIndices(*entry,rigid,facing,useExact?exact.indices:originalCount,compactIndices,compactCount)){
                if(!compactCount){bounded=true;runs.size=runs.indices=0;}
            }else if(useExact){
                compactIndices=stageGxIndexRuns({indices,indexCount},exact);
                compactCount=exact.indices;
                if(compactIndices&&packMirrorPalette){
                    mirrorIndexCompactions.fetch_add(1,std::memory_order_relaxed);
                    mirrorIndexCuts.fetch_add(originalCount-compactCount,std::memory_order_relaxed);
                }
            }
            if(compactIndices)bounded=false;
            if(chooseLevel) {
                // The original cull still decides which surface is
                // drawn. Only refine the full list if it won that choice.
                submittedForLevel=bounded?runs.indices:indexCount;
                if(wantOrdered&&levels->sceneCount>=submittedForLevel&&submittedForLevel>=residentCull::minOrderedIndices) {
                    residentCull::Runs ordered;
                    if(cullOrderedRuns(rigid,mt,*entry,ordered)&&ordered.indices<=submittedForLevel) {
                        std::copy_n(ordered.ranges,ordered.size,runs.ranges);
                        runs.size=ordered.size;
                        runs.indices=ordered.indices;
                        bounded=true;
                    }
                }
            }
        }
    }
    // Levels of detail: the scene's list only when it is shorter than what
    // the full list submits after the cull (a block capture keeps the full
    // list); the caster's list in any case.
    const std::uint16_t* casterIndices=indices;unsigned casterIndexCount=indexCount;
    if(levels){
        model_lod::DrawCounters counted;
        const bool mirrorMesh=chooseLevel&&!caster&&owner==mirrorChainOwner&&features::on(features::More::mirrorLod);
        residentCull::Runs levelRuns;
        bool levelBounded=false;
        if((mirrorMesh||(chooseLevel&&levels->linkBody))&&cullOn&&rigid.compact&&bounded&&submittedForLevel){
            // Compare visible cost, including the off-screen cut on the lower
            // mesh. Both meshes share the original vertices and live matrices.
            const auto* lower=levels->scene;
            if(auto* entry=cullEntry(vertices,lower,levels->sceneCount,sizeof(gx::CompactRigidVertex),false)){
                if(mirrorMesh&&entry->row<0)
                    levelBounded=cullPaletteRuns(rigid,mt,*entry,levelRuns,nullptr);
                if(!levelBounded)levelBounded=cullRuns(rigid,mt,*entry,levelRuns);
            }
        }
        const unsigned levelCount=levelBounded?levelRuns.indices:levels->sceneCount;
        if(chooseLevel&&levelCount<submittedForLevel){
            counted.reduced=1;counted.indicesSaved=submittedForLevel-levelCount;
            indices=levels->scene;indexCount=levels->sceneCount;bounded=levelBounded;
            if(levelBounded){
                std::copy_n(levelRuns.ranges,levelRuns.size,runs.ranges);
                runs.size=levelRuns.size;
                runs.indices=levelRuns.indices;
            }
            if(mirrorMesh){
                mirrorLodDraws.fetch_add(1,std::memory_order_relaxed);
                mirrorLodIndices.fetch_add(counted.indicesSaved,std::memory_order_relaxed);
            }
            if(owner==features::shadowBeastOwner&&features::mirrorChamber&&features::on(features::More::beastBodyLod)){
                beastBodyLodDraws.fetch_add(1,std::memory_order_relaxed);
                beastBodyLodIndices.fetch_add(counted.indicesSaved,std::memory_order_relaxed);
            }else if(levels->linkBody){
                linkBodyLodNative.fetch_add(1,std::memory_order_relaxed);
                linkBodyLodIndices.fetch_add(counted.indicesSaved,std::memory_order_relaxed);
            }else{
                casterIndices=indices;casterIndexCount=indexCount;
            }
        }
        if(levels->caster&&levels->casterCount<casterIndexCount){casterIndices=levels->caster;casterIndexCount=levels->casterCount;}
        if(caster&&casterIndexCount<fullCount){counted.shadowReduced=1;counted.shadowIndicesSaved=fullCount-casterIndexCount;}
        model_lod::countDraw(counted);
    }
    if(bounded&&!runs.size){
        cullDraws.fetch_add(1,std::memory_order_relaxed);cullIndicesSeen.fetch_add(indexCount,std::memory_order_relaxed);
        cullIndicesCut.fetch_add(indexCount,std::memory_order_relaxed);cullDrawsWhole.fetch_add(1,std::memory_order_relaxed);
        // A continuation of this shape must apply its raster and TEV state if
        // the state-changing draw was skipped. Its caller has bound textures.
        if(!chained)appliedState.valid=false;
        // The light may still see a caster outside the scene camera.
        if(caster)rememberCaster(rigid,vertices,casterIndices,casterIndexCount,caster);
        if(capturing)blockCapture.culledWhole=true;
        ++drawCount;return true;
    }
    {GxNamedProfileScope scope(DUSK_GX_PROFILE_INDEX("submit.prepare"));
    if(!platformPrepareGpuDraw())return reject("PICA command block completion failed");}
    struct CaptureEnd {bool on;bool drawn{};unsigned base;bool mt;~CaptureEnd(){if(on)endBlockCapture(drawn,base,mt);}} captureEnd{capturing,false,unsigned(uniforms),mt};
    if(capturing)beginBlockCapture(bound,material);
    const bool fresh=uniformOwner!=chosen.layout;
    {GxNamedProfileScope scope(DUSK_GX_PROFILE_INDEX("submit.uniforms"));
    // A continuation keeps its predecessor's projection and light rows.
    // Require a real uniform upload under its serial: a wholly culled draw
    // can leave a replay plan available without placing its rows on the PICA.
    // A different bound program could reload constants into the same layout.
    static std::uint32_t lastNativeUniformSerial;
    bool stableRows=chained&&!capturing&&!fresh&&boundProgram==bound&&lastNativeUniformSerial==gxPicaStateSerial&&
        features::on(features::Id::replayLighting);
    if(stableRows&&verifyStableUniformRows){
        const auto matches=[&](unsigned first,unsigned end){
            for(unsigned n=first;n<end;++n)
                if(!sameUniformRow(C3D_FVUnif[GPU_VERTEX_SHADER][uniforms+n],rigid.uniforms[n]))return false;
            return true;
        };
        stableRows=matches(6,10)&&matches(19,rigid.projectionBase())&&
            C3D_IVUnif[GPU_VERTEX_SHADER][loop-0x60]==IVec_Pack(rigid.lights-rigid.farLights-1,0,4,0);
        if(!stableRows)OSReport("Native replay lighting verify mismatch in stable uniform rows\n");
    }
    bindProgram(bound);uniformOwner=chosen.layout;
    uploadRigidUniforms(rigid,uniforms,loop,count,mt,fresh,stableRows);
    lastNativeUniformSerial=gxPicaStateSerial;}
    {GxNamedProfileScope scope(DUSK_GX_PROFILE_INDEX("submit.state"));
    // A continuation runs under the state its predecessor applied (see above).
    if(chained&&!capturing&&appliedState.valid)++appliedSkips;else applyCommandState(p,material);}
    GxNamedProfileScope drawScope(DUSK_GX_PROFILE_INDEX("submit.draw"));
    const bool retained=retainedDraw::compiled&&features::on(features::Id::retainedShapes)&&!capturing;
    const auto drawIndices=[&](const void* v,const std::uint16_t* ix,unsigned n){
#if defined(__3DS__)
        if(!capturing&&!unionMesh&&features::stripShadowBeast(owner)&&drawResidentRigidStrip(v,ix,n,mt))return true;
#endif
        return drawResidentRigid(v,ix,n,mt,retained);
    };
    if(compactIndices){
        if(!drawIndices(sceneVertices,compactIndices,compactCount))return reject(gxGeometryFailure());
        cullDraws.fetch_add(1,std::memory_order_relaxed);cullIndicesSeen.fetch_add(indexCount,std::memory_order_relaxed);
        cullIndicesCut.fetch_add(indexCount-compactCount,std::memory_order_relaxed);cullDrawCalls.fetch_add(1,std::memory_order_relaxed);
        if(mt)countVertexPlan(chosen,rigid,compactCount,sceneVertices,compactIndices);
    }else if(bounded){
        for(unsigned r=0;r<runs.size;++r){
            const auto& run=runs.ranges[r];
            if(!drawIndices(vertices,indices+run.first,run.count))return reject(gxGeometryFailure());
        }
        // A capture reaches the runs only when it keeps the cull (the others draw the whole list).
        captureEnd.drawn=true;
        cullDraws.fetch_add(1,std::memory_order_relaxed);cullIndicesSeen.fetch_add(indexCount,std::memory_order_relaxed);
        cullIndicesCut.fetch_add(indexCount-runs.indices,std::memory_order_relaxed);cullDrawCalls.fetch_add(runs.size,std::memory_order_relaxed);
        if(mt)countVertexPlan(chosen,rigid,runs.indices,vertices,indices+runs.ranges[0].first);
    }else{
        if(!rigid.compact||!drawIndices(vertices,indices,indexCount)){
            if(unionMesh)invalidateAppliedState();
            return reject(gxGeometryFailure());
        }
        captureEnd.drawn=true;
        if(unionMesh&&!drawAlphaUnionSecond(p,[&]{C3D_DrawElements(GPU_TRIANGLES,int(indexCount),C3D_UNSIGNED_SHORT,indices);return true;}))return false;
        if(mt)countVertexPlan(chosen,rigid,indexCount*(unionMesh?2:1),vertices,indices);
    }
    if(caster)rememberCaster(rigid,vertices,casterIndices,casterIndexCount,caster);
    ++drawCount;return true;
}
// A kept block: the program is bound in Citro3D (its code must be on the
// PICA; a pending upload, framebuffer or other change is sent first through
// Citro3D), the words are copied into the command buffer, Citro3D's record
// is marked changed. `palette` gives the caster pass its rows.
bool submitPicaBlock(const std::uint32_t* words,unsigned count,bool multiTexture,const gx::RigidVertexPlan& palette,
                     const void* vertices,const std::uint16_t* indices,unsigned indexCount,unsigned caster){
    GxProfileScope profile(GxProfilePart::submit);
    if(!ready||!words||!count||!alphaIntervalCopySafe()||!tapeContextUsable())return false;
    if(!platformPrepareGpuDraw())return reject("PICA command block completion failed");
    // platformPrepareGpuDraw leaves at least 8192 words; Citro3D's own flush,
    // invalidate and end commands need a few more after the block.
    constexpr u32 margin=1024;
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(!buffer||offset>size||size-offset<count+margin)return false;
    shaderProgram_s* const bound=multiTexture?&rigidMtProgram:&rigidProgram;
    if(contextProgram()!=bound)C3D_BindProgram(bound);
    boundProgram=bound;
    if(__C3D_Context.flags&(c3dFrameBuf|c3dVshCode|c3dGshCode)){
        C3Di_UpdateContext();
        GPUCMD_GetBuffer(&buffer,&size,&offset);
        if(!buffer||offset>size||size-offset<count+margin)return false;
    }
    GPUCMD_AddRawCommands(words,count);
    blockReplayed();
    multiProjectedDraw=false;
    if(caster)rememberCaster(palette,vertices,indices,indexCount,caster);
    ++drawCount;return true;
}
namespace {
// The index buffer word of the native Link draw being emitted (emitLinkKick).
std::uint32_t linkKickAddress{};
// Kicks that found no room after their words (never expected: the room for
// the words and every kick is checked first).
std::uint32_t linkKicksLost{};
// Where the last native Link draw's words ended: the command buffer, the
// offset after its kicks and the span (no submission, reclaim or canary split
// since). A native draw that starts exactly there follows it with nothing
// emitted in between: Citro3D sent nothing, so the groups and uniform rows the
// previous one marked changed are still marked (Citro3D clears a mark only
// when it sends that state, into the command buffer).
struct LinkTail {const u32* buffer{};u32 offset{};std::uint32_t span{};bool valid{};};
LinkTail linkTail;
std::uint64_t linkStateMarks{},linkStateKept{},linkGuardedDraws{};
// The indexed draw Citro3D appends after its context update (drawElements.c),
// with the index buffer word of this run. The GPU guard calls it in place of
// the library's draw (and again when it isolates the draw).
void emitLinkKick(GPU_Primitive_t,int count,int,const void*){
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(!buffer||offset>size||size-offset<pica_indexed::count){++linkKicksLost;return;}
    linkpica::writeKick(buffer+offset,linkKickAddress,u32(count));
    GPUCMD_SetBufferOffset(offset+pica_indexed::count);
    __C3D_Context.flags|=c3dDrawUsed; // as C3D_DrawElements
}
}
bool linkPicaRuns(const void* vertices,const std::uint16_t* indices,unsigned indexCount,const gx::RigidVertexPlan& plan,
                  residentCull::Runs& runs){
    // The resident cull of submitNativeRigid as it runs for the player's
    // shapes: a prepared draw is never a level, an alpha union, foliage, a
    // mirror-chamber or a spring room shape (those need the room's owner or
    // are refused by gx_command_draw.cpp armLinkCapture), so only the ordered
    // and the plain runs apply, from the same rows. No counters: the caller
    // counts what it draws.
    runs.size=runs.indices=0;
    if(!cullOn||!indices||indexCount<3||indexCount%3)return false;
    GxNamedProfileScope scope(DUSK_GX_PROFILE_INDEX("submit.cull"));
    auto* entry=cullEntry(vertices,indices,indexCount,sizeof(gx::CompactRigidVertex),springGeometry);
    if(!entry)return false;
    bool bounded=false;
    if(features::on(features::Id::worldCull)&&!cullRefine)bounded=cullOrderedRuns(plan,true,*entry,runs,nullptr);
    if(!bounded){runs.size=runs.indices=0;bounded=cullRuns(plan,true,*entry,runs);}
    return bounded;
}
bool linkPicaList(const void* vertices,const std::uint16_t* indices,unsigned indexCount,std::uint32_t address,
                  const gx::RigidVertexPlan& plan,const NativeRigidLevels* levels,unsigned caster,LinkPicaList& out){
    out.indices=indices;out.count=indexCount;out.address=address;out.bounded=false;out.runs.size=out.runs.indices=0;
    out.levels=levels!=nullptr;out.linkBody=levels&&levels->linkBody;out.reduced=out.saved=out.shadowReduced=out.shadowSaved=0;
    if(!(levels&&levels->scene))out.bounded=linkPicaRuns(vertices,indices,indexCount,plan,out.runs);
    else{
        // As submitNativeRigid with a scene level: the plain cull decides,
        // the ordered runs refine the full list only when it wins.
        unsigned submitted=indexCount;
        if(out.linkBody){
            out.bounded=linkPicaRuns(vertices,indices,indexCount,plan,out.runs);
            if(out.bounded)submitted=out.runs.indices;
        }else if(cullOn&&indices&&indexCount>=3&&indexCount%3==0){
            GxNamedProfileScope scope(DUSK_GX_PROFILE_INDEX("submit.cull"));
            if(auto* entry=cullEntry(vertices,indices,indexCount,sizeof(gx::CompactRigidVertex),springGeometry)){
                out.bounded=cullRuns(plan,true,*entry,out.runs);
                submitted=out.bounded?out.runs.indices:indexCount;
                const bool wantOrdered=features::on(features::Id::worldCull)&&!cullRefine;
                if(wantOrdered&&levels->sceneCount>=submitted&&submitted>=residentCull::minOrderedIndices){
                    residentCull::Runs ordered;
                    if(cullOrderedRuns(plan,true,*entry,ordered)&&ordered.indices<=submitted){
                        std::copy_n(ordered.ranges,ordered.size,out.runs.ranges);
                        out.runs.size=ordered.size;out.runs.indices=ordered.indices;out.bounded=true;
                    }
                }
            }
        }
        residentCull::Runs lower;
        const bool lowerBounded=out.linkBody&&out.bounded&&submitted&&
            linkPicaRuns(vertices,levels->scene,levels->sceneCount,plan,lower);
        const unsigned lowerCount=lowerBounded?lower.indices:levels->sceneCount;
        if(lowerCount<submitted){
            std::uint32_t word{};
            if(!gxIndexBufferWord(levels->scene,word))return false;
            out.reduced=1;out.saved=submitted-lowerCount;
            out.indices=levels->scene;out.count=levels->sceneCount;out.address=word;out.bounded=lowerBounded;
            out.runs.size=lower.size;out.runs.indices=lower.indices;
            std::copy_n(lower.ranges,lower.size,out.runs.ranges);
        }
    }
    out.caster=out.linkBody?indices:out.indices;out.casterCount=out.linkBody?indexCount:out.count;
    if(levels){
        if(levels->caster&&levels->casterCount<out.casterCount){out.caster=levels->caster;out.casterCount=levels->casterCount;}
        if(caster&&out.casterCount<indexCount){out.shadowReduced=1;out.shadowSaved=indexCount-out.casterCount;}
    }
    return true;
}
int submitLinkPica(const linkpica::Prepared& p,const std::uint32_t* words,const gx::RigidVertexPlan& plan,
                   const std::array<std::uint32_t,7>& konst,unsigned caster,bool parse,const LinkPicaList& list,unsigned& indices){
    GxProfileScope profile(GxProfilePart::submit);
    GxNamedProfileScope submitScope(DUSK_GX_PROFILE_INDEX("linkpica.submit"));
    indices=0;
    if(!ready||!words||!p.stateWords||!list.indices||!list.count||!alphaIntervalCopySafe()||!tapeContextUsable())return -1;
    const auto& runs=list.runs;
    const bool bounded=list.bounded;
    // The levels of detail it draws, counted as submitNativeRigid counts them.
    auto countLevels=[&]{
        if(!list.levels)return;
        model_lod::DrawCounters counted;
        counted.reduced=list.reduced;counted.indicesSaved=list.saved;
        counted.shadowReduced=list.shadowReduced;counted.shadowIndicesSaved=list.shadowSaved;
        model_lod::countDraw(counted);
        if(list.linkBody&&list.reduced){
            linkBodyLodPrepared.fetch_add(1,std::memory_order_relaxed);
            linkBodyLodIndices.fetch_add(list.saved,std::memory_order_relaxed);
        }
    };
    if(bounded&&!runs.size){
        cullDraws.fetch_add(1,std::memory_order_relaxed);cullIndicesSeen.fetch_add(list.count,std::memory_order_relaxed);
        cullIndicesCut.fetch_add(list.count,std::memory_order_relaxed);cullDrawsWhole.fetch_add(1,std::memory_order_relaxed);
        countLevels();
        if(caster)rememberCaster(plan,p.vertices,list.caster,list.casterCount,caster);
        ++drawCount;return 1;
    }
    if(!platformPrepareGpuDraw())return -1;
    // platformPrepareGpuDraw leaves at least 8192 words; Citro3D's own flush,
    // invalidate and end commands need a few more after the draw.
    constexpr u32 margin=1024;
    const u32 kicks=bounded?runs.size:1u;
    const u32 need=p.stateWords+kicks*pica_indexed::count+margin;
    u32* buffer{};u32 size{},offset{};GPUCMD_GetBuffer(&buffer,&size,&offset);
    if(!buffer||offset>size||size-offset<need)return -1;
    // The words configure the multi-texture program they were captured under
    // (the general one or a variant: one binary, so its code is the general
    // program's): the code must be on the PICA, and the framebuffer the draw
    // goes to must be set.
    if(p.programVariant&&(!variantsReady||p.programVariant>=variantProgramsCreated))return -1;
    shaderProgram_s* const bound=p.programVariant?&variantPrograms[p.programVariant]:&rigidMtProgram;
    if(contextProgram()!=bound)C3D_BindProgram(bound);
    boundProgram=bound;
    if(__C3D_Context.flags&(c3dFrameBuf|c3dVshCode|c3dGshCode)){
        C3Di_UpdateContext();
        GPUCMD_GetBuffer(&buffer,&size,&offset);
        if(!buffer||offset>size||size-offset<need)return -1;
    }
    // The GPU guard reads the projected mode during each guarded kick: this
    // draw is never a projected one (its record kind is refused), and the
    // flag of the draw before it must not be blamed on it.
    multiProjectedDraw=false;
    // Copied (never a jump into the CPU heap), then the copy gets this
    // draw's rows and colours: the prepared words stay as captured. The
    // command buffer is flushed when the list is submitted, after this.
    const bool follows=linkTail.valid&&linkTail.buffer==buffer&&linkTail.offset==offset&&linkTail.span==platformGpuSpanSerial();
    {
        GxNamedProfileScope copyScope(DUSK_GX_PROFILE_INDEX("linkpica.copy"));
        std::memcpy(buffer+offset,words,p.stateWords*sizeof(u32));
        linkpica::patchCopy(buffer+offset,p,plan,konst);
    }
    GPUCMD_SetBufferOffset(offset+p.stateWords);
    const bool raw=!parse&&!gpuCanaryWatchesDraws();
    const auto chosen=rigidProgramFor(plan,false,!p.programVariant);
    const std::uint32_t lostBefore=linkKicksLost;
    auto kick=[&](unsigned first,unsigned count){
        linkKickAddress=linkpica::runAddress(list.address,first);
        if(raw){gxCountOwnerDraw(int(count));emitLinkKick(GPU_TRIANGLES,int(count),C3D_UNSIGNED_SHORT,list.indices+first);}
        else guardedDrawElements(GPU_TRIANGLES,int(count),C3D_UNSIGNED_SHORT,list.indices+first,emitLinkKick);
        indices+=count;
    };
    if(bounded){
        for(unsigned r=0;r<runs.size;++r)kick(runs.ranges[r].first,runs.ranges[r].count);
        cullDraws.fetch_add(1,std::memory_order_relaxed);cullIndicesSeen.fetch_add(list.count,std::memory_order_relaxed);
        cullIndicesCut.fetch_add(list.count-runs.indices,std::memory_order_relaxed);cullDrawCalls.fetch_add(runs.size,std::memory_order_relaxed);
        countVertexPlan(chosen,plan,runs.indices,p.vertices,list.indices+runs.ranges[0].first,false);
    }else{
        kick(0,list.count);
        countVertexPlan(chosen,plan,list.count,p.vertices,list.indices,false);
    }
    countLevels();
    // Draws the guard did not see one by one: counted, their words parsed
    // with the next guarded draw's or when the list is submitted.
    if(raw)gpuCanaryCountRawDraws(kicks);else ++linkGuardedDraws;
    // Citro3D did not send these words: every group, uniform row and this
    // file's filters are sent again by the next draw through it (once). After
    // another native draw with nothing in between, Citro3D's marks are still
    // set: only the state serial moves.
    if(follows){++gxPicaStateSerial;++linkStateKept;}
    else{blockReplayed();++linkStateMarks;}
    invalidatePicaCommandState();
    {u32* end{};u32 endSize{},endOffset{};GPUCMD_GetBuffer(&end,&endSize,&endOffset);
     linkTail={end,endOffset,platformGpuSpanSerial(),end!=nullptr};}
    if(caster)rememberCaster(plan,p.vertices,list.caster,list.casterCount,caster);
    ++drawCount;return linkKicksLost!=lostBefore?2:0;
}
void linkPicaStateMarks(std::uint64_t& marked,std::uint64_t& kept,std::uint64_t& guarded){marked=linkStateMarks;kept=linkStateKept;guarded=linkGuardedDraws;}


// GPU-resident EFB capture (native render-to-texture): the main colour buffer
// is copied tile-for-tile into a scratch texture by the transfer engine, then a
// quad resamples it (rotated: the 3DS framebuffer is portrait) straight into the
// resident RGBA8 texture of the capture image. No readback, encode or decode.
namespace {
// Two sizes stay resident: the scene capture and the shadow image are both
// taken in the same frame, and reallocating one for the other would wait for
// the GPU twice per frame.
struct CaptureSurfaces {
    C3D_Tex scratch{};
    C3D_RenderTarget* target{};
    C3D_Tex vram{};
    std::uint64_t used{};
    gx::TextureHandle attached{};
    bool fixed{};
};
std::array<CaptureSurfaces,2> captureSurfaces{};std::uint64_t captureClock{};
unsigned pow2(unsigned v){unsigned r=8;while(r<v)r<<=1;return r;}
}
std::uint64_t gpuCaptures;
extern "C" void OSReport(const char*,...);
namespace {
bool captureFail(int code){static unsigned reports;if(reports<6){++reports;OSReport("Native GPU capture fallback reason=%d\n",code);}return false;}
bool copyCaptureBack(const C3D_Tex& source,const C3D_Tex& destination){
    if(!flushGxGeometry()||platformReserveGpuEntries(2,500000000)!=GpuCompletion::complete)return false;
    C3D_SyncTextureCopy(static_cast<u32*>(source.data),0,static_cast<u32*>(destination.data),0,
                        C3D_TexCalcTotalSize(destination.size,0),8);
    return true;
}
}
// The item wheel trace (freeze_guard_ctru.cpp, SD ring-trace.txt): weak, so
// host builds without the game runtime link this file unchanged.
extern "C" void duskRingTraceStep(const char* step) __attribute__((weak));
namespace {void ringTrace(const char* step){if(duskRingTraceStep)duskRingTraceStep(step);}}
bool gpuCaptureCopy(void* framebuffer,std::uint64_t handle,const ColorCopyPlan& plan,unsigned orient){
    if(!ready||!framebuffer||!alphaIntervalCopySafe()||plan.redChannel||plan.format!=6)return captureFail(1);
    unsigned dw{},dh{};auto* dst=static_cast<C3D_Tex*>(gpuCaptureTexture(handle,dw,dh));
    if(!dst||dw!=plan.width||dh!=plan.height)return captureFail(2);
    const auto& fb=*abi::frameBuf(framebuffer);
    const auto& e=plan.extent;
    if(abi::colorFormat(&fb)!=GPU_RB_RGBA8||abi::isBlock32(&fb)||(fb.width&7)||(fb.height&7)||fb.width!=e.pixelHeight||fb.height!=e.pixelWidth)return captureFail(3);
    const unsigned sw=pow2(fb.width),sh=pow2(fb.height);
    if(sw>1024||sh>1024)return captureFail(4);
    CaptureSurfaces* surfaces=nullptr;
    for(auto& c:captureSurfaces)if(c.scratch.data&&c.scratch.width==sw&&c.scratch.height==sh&&c.vram.data&&c.vram.width==dst->width&&c.vram.height==dst->height)surfaces=&c;
    if(!surfaces){
        for(auto& c:captureSurfaces)
            if(!c.fixed&&(!surfaces||c.used<surfaces->used))surfaces=&c;
        if(!surfaces)return captureFail(7);
    }
    surfaces->used=++captureClock;
    auto& captureScratch=surfaces->scratch;auto& captureTarget=surfaces->target;auto& captureVram=surfaces->vram;
    if(!captureScratch.data||captureScratch.width!=sw||captureScratch.height!=sh){
        if(captureScratch.data){if(platformCompleteGpu(500000000)!=GpuCompletion::complete)return captureFail(5);C3D_TexDelete(&captureScratch);captureScratch={};}
        if(!C3D_TexInitWithParams(&captureScratch,nullptr,{u16(sw),u16(sh),0,GPU_RGBA8,GPU_TEX_2D,false}))return captureFail(6);
    }
    // Render targets must live in VRAM: render into a VRAM twin, then copy it
    // into the cached (linear) texture with the transfer engine.
    if(!captureVram.data||captureVram.width!=dst->width||captureVram.height!=dst->height){
        if(captureTarget||captureVram.data){if(platformCompleteGpu(500000000)!=GpuCompletion::complete)return captureFail(7);}
        if(captureTarget){C3D_RenderTargetDelete(captureTarget);captureTarget=nullptr;}
        if(captureVram.data){C3D_TexDelete(&captureVram);captureVram={};}
        if(!C3D_TexInitWithParams(&captureVram,nullptr,{dst->width,dst->height,0,GPU_RGBA8,GPU_TEX_2D,true}))return captureFail(10);
        C3D_DEPTHTYPE none(-1);
        captureTarget=C3D_RenderTargetCreateFromTex(&captureVram,GPU_TEXFACE_2D,0,none);
        if(!captureTarget){C3D_TexDelete(&captureVram);captureVram={};return captureFail(8);}
    }
    // This surface may still be serving another scene capture. Update its
    // linear copy before overwriting it, unless it has already been replaced
    // by a CPU refresh or the game released its handle.
    if(surfaces->attached&&surfaces->attached!=handle){
        const auto old=surfaces->attached;
        if(gpuCaptureAttachment(old)==captureVram.data){
            unsigned w{},h{};
            const auto* previous=static_cast<C3D_Tex*>(gpuCaptureTexture(old,w,h));
            if(!previous||!copyCaptureBack(captureVram,*previous))return captureFail(14);
            gpuCaptureCommit(old);
        }
        surfaces->attached=0;
    }
    const bool direct=features::on(features::Id::directCapture)&&framebuffer==mainFramebuffer()&&
        sw==256&&sh==512&&dst->width==512&&dst->height==256;
    // Earlier draws must reach the queue before the transfer reads the target.
    if(!flushGxGeometry()||platformReserveGpuEntries(2,500000000)!=GpuCompletion::complete)return captureFail(9);
    const u32 line=fb.width*8*4/16,gap=(sw-fb.width)*8*4/16;
    ringTrace("capture: transfer submit");
    C3D_SyncTextureCopy(static_cast<u32*>(fb.colorBuf),GX_BUFFER_DIM(line,0),static_cast<u32*>(captureScratch.data),
                        GX_BUFFER_DIM(line,gap),std::size_t(fb.width)*fb.height*4,8);
    ringTrace("capture: transfer queued");
    if(!platformPrepareGpuDraw()||!C3D_FrameDrawOn(captureTarget))return captureFail(10);
    invalidatePicaCommandState();
    disableStencil();
    C3D_FogGasMode(GPU_NO_FOG,GPU_PLAIN_DENSITY,false);
    C3D_SetViewport(0,0,dst->width,dst->height);
    C3D_SetScissor(GPU_SCISSOR_DISABLE,0,0,0,0);
    C3D_CullFace(GPU_CULL_NONE);C3D_DepthMap(true,-1,0);C3D_EarlyDepthTest(false,GPU_EARLYDEPTH_GREATER,0);
    C3D_DepthTest(false,GPU_ALWAYS,GPU_WRITE_COLOR);C3D_AlphaTest(false,GPU_ALWAYS,0);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_TexSetFilter(&captureScratch,GPU_NEAREST,GPU_NEAREST);C3D_TexSetWrap(&captureScratch,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
    C3D_TexBind(0,&captureScratch);
    // Units 1 and 2 may still hold the last draw's samplers, and under water
    // that is this very surface (the scene capture sampled by the refraction):
    // the quad below would then render into a texture an enabled unit reads.
    // Only unit 0 is read here; detach ours (Alpha 32, item wheel freeze hunt).
    (void)pruneUnusedGxTextureUnits(1);
    C3D_TexEnv* env=C3D_GetTexEnv(0);C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env,C3D_Both,GPU_TEXTURE0,GPU_PRIMARY_COLOR,GPU_PRIMARY_COLOR);C3D_TexEnvFunc(env,C3D_Both,GPU_REPLACE);
    for(int stage=1;stage<6;++stage)C3D_TexEnvInit(C3D_GetTexEnv(stage));
    C3D_Mtx identity;Mtx_Identity(&identity);
    bindProgram(&program);C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,transformLocation,&identity);
    // The copy is dw x dh texels of a dst->width x dst->height texture. GX
    // clamps a sample at the copy's own edge; the PICA clamps at the texture's,
    // so a filtered or warped sample past the last row or column reads the
    // padding, which was never written (stale VRAM: the bright or garbage
    // bottom row under refracting water, Alpha 6 F_SP108 r1). The padding is
    // filled with the edge: the right strip repeats the last column, the
    // bottom strip the last row and the corner the last texel, which is what
    // GX's clamp returns there.
    const bool padRight=dw<dst->width,padBottom=dh<dst->height;
    const unsigned quads=1+unsigned(padRight)+unsigned(padBottom)+unsigned(padRight&&padBottom);
    gx::GpuGeometryBatch batch;
    if(!reserveGxGeometry(4*quads,6*quads,batch)){platformBindFramebuffer(activeFramebuffer());return captureFail(11);}
    // Destination texel corner (ci,cj) sampled at the source point of the
    // copy's texel coordinates (si,sj). Destination: GX row j is memory row j
    // of the cached texture (t=1 at row 0).
    auto corner=[&](unsigned n,float ci,float cj,float si,float sj){
        auto& v=batch.vertices[n];v={};
        float x=ci/dst->width*2-1,y=(1-cj/dst->height)*2-1;
        if(orient&1)x=-x;
        if(orient&2)y=-y;
        v.position={x,y,-0.5f,1};v.color={1,1,1,1};
        // GX destination texel corner -> logical EFB point -> 3DS screen pixel.
        const float lx=plan.left+si*plan.sourceWidth/dw,ly=plan.top+sj*plan.sourceHeight/dh;
        const float px=lx*e.pixelWidth/e.logicalWidth,py=ly*e.pixelHeight/e.logicalHeight;
        // Portrait framebuffer: memory row = screen x, memory column = height-1-screen y.
        float ss=(float(fb.width)-py)/sw,tt=1-px/sh;
        if(orient&4)tt=px/sh;
        if(orient&8)ss=py/sw;
        v.texcoord[0]={ss,tt};
    };
    // One quad from (c0,r0) to (c1,r1) in destination texels. A strip past the
    // copy samples at the centre of the copy's last column or row. The first
    // quad is the copy itself, with the same vertices as before the padding.
    const float fw=float(dw),fh=float(dh),tw=float(dst->width),th=float(dst->height);
    unsigned quad=0;
    auto rectangle=[&](float c0,float r0,float c1,float r1){
        const float cs[4]{c0,c1,c1,c0},rs[4]{r0,r0,r1,r1};
        for(unsigned k=0;k<4;++k)corner(quad*4+k,cs[k],rs[k],c0>=fw?fw-0.5f:cs[k],r0>=fh?fh-0.5f:rs[k]);
        const std::uint16_t first=std::uint16_t(quad*4);
        const std::uint16_t indices[6]{first,std::uint16_t(first+1),std::uint16_t(first+2),first,std::uint16_t(first+2),std::uint16_t(first+3)};
        std::copy(indices,indices+6,batch.indices.begin()+quad*6);++quad;
    };
    rectangle(0,0,fw,fh);
    if(padRight)rectangle(fw,0,tw,fh);
    if(padBottom)rectangle(0,fh,fw,th);
    if(padRight&&padBottom)rectangle(fw,fh,tw,th);
    const bool drawn=submitGxGeometry(batch);
    ringTrace(drawn?"capture: quad submitted":"capture: quad refused");
    if(drawn&&quads>1)++capturePaddingFills;
    if(!drawn)cancelGxGeometry(batch);
    if(drawn&&direct){
        GPUCMD_AddWrite(GPUREG_FRAMEBUFFER_FLUSH,1);
        GPUCMD_AddWrite(GPUREG_FRAMEBUFFER_INVALIDATE,1);
    }
    // Back to the game's target; this also invalidates every filtered state.
    if(!platformBindFramebuffer(activeFramebuffer())||!drawn)return captureFail(12);
    if(direct){
        // A sampler may keep the address across draws that do not read it.
        // Never free or resize this one surface while such a bind can survive.
        surfaces->fixed=true;
        surfaces->attached=handle;
        gpuCaptureCommit(handle,captureVram.data);
    }else{
        if(!copyCaptureBack(captureVram,*dst))return captureFail(14);
        surfaces->attached=0;
        gpuCaptureCommit(handle);
    }
    ++gpuCaptures;++drawCount;
    return true;
}
namespace {
struct BloomSurfaces {C3D_Tex scratch{},bright{},blurred{};C3D_RenderTarget* brightTarget{};C3D_RenderTarget* blurredTarget{};bool failed{};};
BloomSurfaces bloom;
// Full-target quad; texture coordinates of each unit are given per corner in
// the order (-1,-1), (1,-1), (1,1), (-1,1).
bool screenQuad(const std::array<std::array<std::array<float,2>,4>,3>& coordinates){
    C3D_Mtx identityMatrix;Mtx_Identity(&identityMatrix);
    bindProgram(&program);C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,transformLocation,&identityMatrix);
    gx::GpuGeometryBatch batch;
    if(!reserveGxGeometry(4,6,batch))return false;
    const float corner[4][2]{{-1,-1},{1,-1},{1,1},{-1,1}};
    for(unsigned n=0;n<4;++n){
        auto& v=batch.vertices[n];v={};v.position={corner[n][0],corner[n][1],-0.5f,1};v.color={1,1,1,1};
        for(unsigned unit=0;unit<3;++unit)v.texcoord[unit]=coordinates[unit][n];
    }
    const std::uint16_t quad[6]{0,1,2,0,2,3};std::copy(quad,quad+6,batch.indices.begin());
    if(!submitGxGeometry(batch)){cancelGxGeometry(batch);return false;}
    ++drawCount;return true;
}
}
#if defined(__3DS__)
bool prepareSceneScaleCopy(){
    if(!ready||gpuCanaryTransferLevel())return false;
    if(sceneScaleColor.data)return true;
    if(!C3D_TexInitWithParams(&sceneScaleColor,nullptr,{256,512,0,GPU_RGBA8,GPU_TEX_2D,true}))return false;
    C3D_TexSetFilter(&sceneScaleColor,GPU_LINEAR,GPU_LINEAR);
    C3D_TexSetWrap(&sceneScaleColor,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
    return true;
}
bool compositeSceneScale(void* source,void* destination){
    if(!sceneScaleColor.data||!source||!destination||!alphaIntervalCopySafe())return false;
    const auto& input=*abi::frameBuf(source);
    const auto& output=*abi::frameBuf(destination);
    if(input.width!=192||input.height!=320||output.width!=240||output.height!=400)return false;
    // The HUD and its item models get a fresh depth plane. The previous
    // world plane stays available for the next picture's queued depth peeks.
    if(!platformClearFramebuffer(destination,0,0)||platformReserveGpuEntries(2,500000000)!=GpuCompletion::complete)return false;
    const u32 bytesPerTileRow=input.width*8*4;
    const u32 gapBytes=(sceneScaleColor.width-input.width)*8*4;
    C3D_SyncTextureCopy(static_cast<u32*>(input.colorBuf),GX_BUFFER_DIM(bytesPerTileRow/16,0),
                        static_cast<u32*>(sceneScaleColor.data),GX_BUFFER_DIM(bytesPerTileRow/16,gapBytes/16),
                        std::size_t(input.width)*input.height*4,8);
    if(!platformBindFramebuffer(destination)||!platformPrepareGpuDraw())return false;
    disableStencil();
    C3D_FogGasMode(GPU_NO_FOG,GPU_PLAIN_DENSITY,false);
    C3D_SetViewport(0,0,output.width,output.height);
    C3D_SetScissor(GPU_SCISSOR_DISABLE,0,0,0,0);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthMap(true,-1,0);
    C3D_EarlyDepthTest(false,GPU_EARLYDEPTH_GREATER,0);
    C3D_DepthTest(false,GPU_ALWAYS,GPU_WRITE_COLOR);
    C3D_AlphaTest(false,GPU_ALWAYS,0);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_TexEnvBufUpdate(C3D_Both,0);
    C3D_TexBind(0,&sceneScaleColor);
    (void)pruneUnusedGxTextureUnits(1);
    for(int stage=0;stage<6;++stage)C3D_TexEnvInit(C3D_GetTexEnv(stage));
    auto* env=C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env,C3D_Both,GPU_TEXTURE0,GPU_PRIMARY_COLOR,GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env,C3D_Both,GPU_REPLACE);
    // Stay inside the populated rectangle, including the bilinear footprint.
    const float left=0.5f/sceneScaleColor.width,right=(input.width-0.5f)/sceneScaleColor.width;
    const float top=1-0.5f/sceneScaleColor.height,bottom=1-(input.height-0.5f)/sceneScaleColor.height;
    std::array<std::array<std::array<float,2>,4>,3> coordinates{};
    coordinates[0]={{{left,bottom},{right,bottom},{right,top},{left,top}}};
    const bool composed=screenQuad(coordinates);
    invalidatePicaCommandState();
    return composed;
}
bool prepareGxScreenProjectors(const gx::ScreenProjectors& projectors,const std::array<gx::Texture,2>& textures,
                               std::array<float,2>& extent){
    auto* framebuffer=activeFramebuffer();
    if(!ready||!framebuffer||framebuffer!=mainFramebuffer()||!alphaIntervalCopySafe())
        return reject("PICA screen projector target unavailable");
    const auto& fb=*abi::frameBuf(framebuffer);
    const unsigned width=fb.width,height=fb.height;
    constexpr unsigned textureWidth=256,textureHeight=512;
    if(!width||!height||width>textureWidth||height>textureHeight||abi::isBlock32(&fb))
        return reject("PICA screen projector extent unsupported");
    const auto sampler=[](const gx::Texture& t){return (unsigned(t.wrapS)<<4)|(unsigned(t.wrapT)<<2)|t.minFilter;};
    const ScreenProjectorKey key{projectors.corners,{textures[0].handle,textures[1].handle},
                                 {sampler(textures[0]),sampler(textures[1])},width,height};
    const auto bind=[&]{
        C3D_TexBind(0,&screenProjectorTexture);
        invalidateGxTextureBindings();
        extent={float(width)/textureWidth,float(height)/textureHeight};
        return true;
    };
    // Each matrix group can reuse the same bytes. Both sources are immutable,
    // and the whole viewport is filled independently of the draw's geometry.
    if(screenProjectorKey==key)return bind();
    if(!screenProjectorTarget){
        if(!C3D_TexInitWithParams(&screenProjectorTexture,nullptr,
                                  {textureWidth,textureHeight,0,GPU_RGBA8,GPU_TEX_2D,true}))
            return reject("PICA screen projector VRAM allocation failed");
        screenProjectorTarget=C3D_RenderTargetCreateFromTex(&screenProjectorTexture,GPU_TEXFACE_2D,0,C3D_DEPTHTYPE(-1));
        if(!screenProjectorTarget){
            C3D_TexDelete(&screenProjectorTexture);screenProjectorTexture={};
            return reject("PICA screen projector target allocation failed");
        }
        C3D_TexSetFilter(&screenProjectorTexture,GPU_NEAREST,GPU_NEAREST);
        C3D_TexSetWrap(&screenProjectorTexture,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
        screenProjectorTexture.param=(screenProjectorTexture.param&~GPU_TEXTURE_MODE(7))|GPU_TEXTURE_MODE(GPU_TEX_PROJECTION);
    }
    GxTextureDrawScope sourceTextures(textures);
    if(!sourceTextures)return reject(gxTextureFailure());
    screenProjectorKey={}; // A failed pass may have overwritten the image.
    if(!platformPrepareGpuDraw()||!C3D_FrameDrawOn(screenProjectorTarget))
        return reject("PICA screen projector target bind failed");
    invalidatePicaCommandState();
    const bool drawn=[&]{
        std::array<std::array<std::array<float,2>,4>,3> coordinates{};
        for(unsigned i=0;i<2;++i){
            float u{},v{};
            if(!bindGxTexture(textures[i],u,v,i)||u!=1||v!=1)return false;
            for(unsigned n=0;n<4;++n)coordinates[i][n]={projectors.corners[i][n][0],1-projectors.corners[i][n][1]};
        }
        disableStencil();
        C3D_FogGasMode(GPU_NO_FOG,GPU_PLAIN_DENSITY,false);
        C3D_SetViewport(0,0,width,height);
        C3D_SetScissor(GPU_SCISSOR_DISABLE,0,0,0,0);
        C3D_CullFace(GPU_CULL_NONE);
        C3D_DepthMap(true,-1,0);
        C3D_EarlyDepthTest(false,GPU_EARLYDEPTH_GREATER,0);
        C3D_DepthTest(false,GPU_ALWAYS,GPU_WRITE_COLOR);
        C3D_AlphaTest(false,GPU_ALWAYS,0);
        C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
        C3D_TexEnvBufUpdate(C3D_Both,0);
        for(int n=0;n<6;++n)C3D_TexEnvInit(C3D_GetTexEnv(n));
        auto* env=C3D_GetTexEnv(0);
        C3D_TexEnvSrc(env,C3D_RGB,GPU_TEXTURE0,GPU_PRIMARY_COLOR,GPU_PRIMARY_COLOR);
        C3D_TexEnvSrc(env,C3D_Alpha,GPU_TEXTURE1,GPU_PRIMARY_COLOR,GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(env,C3D_Both,GPU_REPLACE);
        return screenQuad(coordinates);
    }();
    if(!platformBindFramebuffer(framebuffer)||!drawn)return reject("PICA screen projector pass failed");
    // Target switches flush the previous framebuffer. Binding the completed
    // target for sampling also clears the PICA texture cache.
    screenProjectorKey=key;
    return bind();
}
#endif
namespace {
// Heat haze grid over the whole target: the frame copy with texture
// coordinates that sway inside the picture and stay put on its border.
bool hazeGrid(float us,float vt,float amplitude,unsigned phase){
    constexpr unsigned columns=12,rows=8;
    C3D_Mtx identityMatrix;Mtx_Identity(&identityMatrix);
    bindProgram(&program);C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,transformLocation,&identityMatrix);
    gx::GpuGeometryBatch batch;
    if(!reserveGxGeometry((columns+1)*(rows+1),columns*rows*6,batch))return false;
    const float time=float(phase%4096)*0.19f;
    for(unsigned j=0;j<=rows;++j)for(unsigned i=0;i<=columns;++i){
        const float a=float(i)/columns,b=float(j)/rows;
        const bool border=!i||!j||i==columns||j==rows;
        const float shiftS=border?0:amplitude*std::sin(time+b*19.0f+a*5.0f);
        const float shiftT=border?0:amplitude*std::cos(time*1.31f+a*23.0f-b*7.0f);
        auto& v=batch.vertices[j*(columns+1)+i];v={};
        v.position={a*2-1,b*2-1,-0.5f,1};v.color={1,1,1,1};
        v.texcoord[0]={(a+shiftS)*us,1-(1-(b+shiftT))*vt};
    }
    unsigned n=0;
    for(unsigned j=0;j<rows;++j)for(unsigned i=0;i<columns;++i){
        const std::uint16_t corner=std::uint16_t(j*(columns+1)+i);
        const std::uint16_t cell[6]{corner,std::uint16_t(corner+1),std::uint16_t(corner+columns+2),corner,std::uint16_t(corner+columns+2),std::uint16_t(corner+columns+1)};
        for(const auto index:cell)batch.indices[n++]=index;
    }
    if(!submitGxGeometry(batch)){cancelGxGeometry(batch);return false;}
    ++drawCount;return true;
}
u32 gray(unsigned value){value=std::min(value,255u);return value|(value<<8)|(value<<16)|(value<<24);}
}
namespace {
// Bloom passes as queued jobs (gx_worker_sync.hpp gxJobBloom). The game is
// only told whether a pass was issued (a counter): once the surfaces exist a
// pass is queued behind the draws it copies, and the thread that draws runs
// it in its place. The surfaces are created by a pass run on the game thread
// after a sync (the first one), and `bloom` is written only there.
bool bloomJobs{true};
std::atomic<bool> bloomProven{};
std::uint64_t bloomQueued{};std::atomic<std::uint64_t> bloomJobFailures{};
bool runBloom(const BloomSettings& settings);
// The game thread's pass: every draw issued so far is drawn first (a sync),
// then the pass runs here. Its own function: the shared-state audit takes it
// as a barrier (Tools/3ds/shared_state_roots.tsv).
[[gnu::noinline]] bool drawGxBloomNow(const BloomSettings& settings){
    syncGxWorker();
    return runBloom(settings);
}
}
void setGxBloomJobs(bool on){bloomJobs=on;}
void gxBloomJobStatistics(std::uint64_t& queued,std::uint64_t& failed){queued=bloomQueued;failed=bloomJobFailures.load(std::memory_order_relaxed);}
void runGxBloomJob(const void* arguments,std::size_t bytes){
    BloomSettings settings;
    if(bytes!=sizeof(settings))return;
    std::memcpy(static_cast<void*>(&settings),arguments,sizeof(settings));
    if(!runBloom(settings)){bloomProven.store(false,std::memory_order_relaxed);bloomJobFailures.fetch_add(1,std::memory_order_relaxed);}
}
namespace {
bool drawGxBloomBody(const BloomSettings& settings);
void drawGxBloomWritten(BloomSettings settings){(void)drawGxBloomBody(settings);}
}
bool drawGxBloom(const BloomSettings& settings){
    namespace front=dusk::native::front;
    if(!settings.glow&&!settings.mono[3]&&!settings.haze)return false;
    // The second painter (gx_front.hpp): a pass that goes to the worker's
    // queue (one on this thread succeeded before) is written for the front
    // thread; the first one is made here once the front end is back.
    if(front::recording||front::wantRecording(front::siteOf(__builtin_return_address(0)))){
        if(bloomJobs&&bloomProven.load(std::memory_order_relaxed)&&front::defer<&drawGxBloomWritten>(settings))return true;
        front::endRun(front::EndCause::claim);
    }
    return drawGxBloomBody(settings);
}
namespace {
bool drawGxBloomBody(const BloomSettings& settings){
    if(!settings.glow&&!settings.mono[3]&&!settings.haze)return false;
    // Queued after a pass on the game thread succeeded (its surfaces exist);
    // one that fails later puts the passes back on the game thread.
    static_assert(std::is_trivially_copyable_v<BloomSettings>);
    if(bloomJobs&&bloomProven.load(std::memory_order_relaxed)&&queueGxJob(gxJobBloom,&settings,sizeof(settings))){++bloomQueued;return true;}
    // The frame it copies holds every draw issued so far (gx_worker_sync.hpp).
    const bool drawn=drawGxBloomNow(settings);
    bloomProven.store(drawn,std::memory_order_relaxed);
    return drawn;
}
}
namespace {
// The thread that draws: every draw issued before the pass has been drawn.
bool runBloom(const BloomSettings& settings){
    // The bloom copies the frame with the transfer engine: off on a console
    // where that engine stopped (GPU guard level 1).
    if(gpuCanaryTransferLevel())return false;
    auto* framebuffer=activeFramebuffer();
    if((!settings.glow&&!settings.mono[3]&&!settings.haze)||!ready||bloom.failed||!framebuffer||framebuffer!=mainFramebuffer()||!alphaIntervalCopySafe())return false;
    const auto& fb=*abi::frameBuf(framebuffer);
    if(abi::colorFormat(&fb)!=GPU_RB_RGBA8||abi::isBlock32(&fb)||(fb.width&7)||(fb.height&7))return false;
    const unsigned sw=pow2(fb.width),sh=pow2(fb.height);
    if(sw>1024||sh>1024)return false;
    if(!bloom.scratch.data){
        // The targets keep the frame's memory orientation (portrait).
        C3D_DEPTHTYPE none(-1);
        const bool created=C3D_TexInitWithParams(&bloom.scratch,nullptr,{u16(sw),u16(sh),0,GPU_RGBA8,GPU_TEX_2D,false})&&
            C3D_TexInitWithParams(&bloom.bright,nullptr,{64,128,0,GPU_RGBA8,GPU_TEX_2D,true})&&
            C3D_TexInitWithParams(&bloom.blurred,nullptr,{32,64,0,GPU_RGBA8,GPU_TEX_2D,true})&&
            (bloom.brightTarget=C3D_RenderTargetCreateFromTex(&bloom.bright,GPU_TEXFACE_2D,0,none))&&
            (bloom.blurredTarget=C3D_RenderTargetCreateFromTex(&bloom.blurred,GPU_TEXFACE_2D,0,none));
        if(!created){
            if(bloom.brightTarget)C3D_RenderTargetDelete(bloom.brightTarget);
            if(bloom.blurredTarget)C3D_RenderTargetDelete(bloom.blurredTarget);
            if(bloom.scratch.data)C3D_TexDelete(&bloom.scratch);
            if(bloom.bright.data)C3D_TexDelete(&bloom.bright);
            if(bloom.blurred.data)C3D_TexDelete(&bloom.blurred);
            bloom={};bloom.failed=true;return captureFail(30);
        }
        for(auto* texture:{&bloom.scratch,&bloom.bright,&bloom.blurred}){
            C3D_TexSetFilter(texture,GPU_LINEAR,GPU_LINEAR);C3D_TexSetWrap(texture,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
        }
    }
    // Earlier draws must reach the queue before the transfer reads the frame.
    if(!flushGxGeometry()||platformReserveGpuEntries(2,500000000)!=GpuCompletion::complete)return captureFail(31);
    const u32 line=fb.width*8*4/16,gap=(sw-fb.width)*8*4/16;
    C3D_SyncTextureCopy(static_cast<u32*>(fb.colorBuf),GX_BUFFER_DIM(line,0),static_cast<u32*>(bloom.scratch.data),
                        GX_BUFFER_DIM(line,gap),std::size_t(fb.width)*fb.height*4,8);
    if(!platformPrepareGpuDraw())return captureFail(32);
    if(settings.glow&&!C3D_FrameDrawOn(bloom.brightTarget))return captureFail(32);
    invalidatePicaCommandState();
    disableStencil();
    C3D_FogGasMode(GPU_NO_FOG,GPU_PLAIN_DENSITY,false);
    C3D_SetScissor(GPU_SCISSOR_DISABLE,0,0,0,0);
    C3D_CullFace(GPU_CULL_NONE);C3D_DepthMap(true,-1,0);C3D_EarlyDepthTest(false,GPU_EARLYDEPTH_GREATER,0);
    C3D_DepthTest(false,GPU_ALWAYS,GPU_WRITE_COLOR);C3D_AlphaTest(false,GPU_ALWAYS,0);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_TexEnvBufUpdate(C3D_Both,0);
    auto stage=[](int index){auto* env=C3D_GetTexEnv(index);C3D_TexEnvInit(env);return env;};
    // Frame memory: column = s, row counted from t = 1.
    const float us=float(fb.width)/sw,vt=float(fb.height)/sh;
    std::array<std::array<std::array<float,2>,4>,3> coordinates{};
    const float cornerS[4]{0,1,1,0},cornerT[4]{0,0,1,1};
    bool okay=true;
    if(settings.glow){
        // 1. Brightness above the threshold, times the colour:
        //    (R/4 + G/4 + B/2 - point) * colour * gain, as the original's first filter.
        C3D_SetViewport(0,0,bloom.bright.width,bloom.bright.height);
        // Units 1 and 2 are never unbound: Citro3D reads the texture it is given
        // for those units. A unit no TEV stage names costs nothing.
        C3D_TexBind(0,&bloom.scratch);
        {
            auto* env=stage(0);
            C3D_TexEnvSrc(env,C3D_RGB,GPU_TEXTURE0,GPU_TEXTURE0,GPU_CONSTANT);
            C3D_TexEnvOpRgb(env,GPU_TEVOP_RGB_SRC_R,GPU_TEVOP_RGB_SRC_G,GPU_TEVOP_RGB_SRC_COLOR);
            C3D_TexEnvFunc(env,C3D_RGB,GPU_INTERPOLATE);C3D_TexEnvColor(env,gray(128));
            C3D_TexEnvSrc(env,C3D_Alpha,GPU_CONSTANT,GPU_CONSTANT,GPU_CONSTANT);C3D_TexEnvFunc(env,C3D_Alpha,GPU_REPLACE);
            env=stage(1);
            C3D_TexEnvSrc(env,C3D_RGB,GPU_TEXTURE0,GPU_PREVIOUS,GPU_CONSTANT);
            C3D_TexEnvOpRgb(env,GPU_TEVOP_RGB_SRC_B,GPU_TEVOP_RGB_SRC_COLOR,GPU_TEVOP_RGB_SRC_COLOR);
            C3D_TexEnvFunc(env,C3D_RGB,GPU_INTERPOLATE);C3D_TexEnvColor(env,gray(128));
            env=stage(2);
            C3D_TexEnvSrc(env,C3D_RGB,GPU_PREVIOUS,GPU_CONSTANT,GPU_CONSTANT);
            C3D_TexEnvFunc(env,C3D_RGB,GPU_SUBTRACT);C3D_TexEnvColor(env,gray(settings.point));
            env=stage(3);
            C3D_TexEnvSrc(env,C3D_RGB,GPU_TEXTURE0,GPU_PREVIOUS,GPU_PREVIOUS);
            C3D_TexEnvFunc(env,C3D_RGB,GPU_MODULATE);
            // Eight taps of weight ratio/255 in the original: gain 8*ratio/255.
            env=stage(4);
            C3D_TexEnvSrc(env,C3D_RGB,GPU_PREVIOUS,GPU_CONSTANT,GPU_CONSTANT);
            C3D_TexEnvFunc(env,C3D_RGB,GPU_MODULATE);C3D_TexEnvScale(env,C3D_RGB,GPU_TEVSCALE_4);
            C3D_TexEnvColor(env,gray(settings.blurRatio*2));
            stage(5);
        }
        for(unsigned n=0;n<4;++n)coordinates[0][n]={cornerS[n]*us,1-(1-cornerT[n])*vt};
        okay=screenQuad(coordinates);
        // 2. Three taps around each texel into the half-size target.
        if(okay&&platformPrepareGpuDraw()&&C3D_FrameDrawOn(bloom.blurredTarget)){
            C3D_SetViewport(0,0,bloom.blurred.width,bloom.blurred.height);
            C3D_TexBind(0,&bloom.bright);C3D_TexBind(1,&bloom.bright);C3D_TexBind(2,&bloom.bright);
            auto* env=stage(0);
            C3D_TexEnvSrc(env,C3D_RGB,GPU_TEXTURE0,GPU_CONSTANT,GPU_CONSTANT);C3D_TexEnvFunc(env,C3D_RGB,GPU_MODULATE);C3D_TexEnvColor(env,gray(85));
            C3D_TexEnvSrc(env,C3D_Alpha,GPU_CONSTANT,GPU_CONSTANT,GPU_CONSTANT);C3D_TexEnvFunc(env,C3D_Alpha,GPU_REPLACE);
            env=stage(1);
            C3D_TexEnvSrc(env,C3D_RGB,GPU_TEXTURE1,GPU_CONSTANT,GPU_PREVIOUS);C3D_TexEnvFunc(env,C3D_RGB,GPU_MULTIPLY_ADD);C3D_TexEnvColor(env,gray(85));
            env=stage(2);
            C3D_TexEnvSrc(env,C3D_RGB,GPU_TEXTURE2,GPU_CONSTANT,GPU_PREVIOUS);C3D_TexEnvFunc(env,C3D_RGB,GPU_MULTIPLY_ADD);C3D_TexEnvColor(env,gray(86));
            stage(3);stage(4);stage(5);
            // Radius in frame pixels (the original offsets by size/6400 of a 640-wide image).
            const float radius=std::max(float(settings.blurSize)/16,2.0f)*float(fb.height)/640;
            const float tapS[3]{0,0.866f,-0.866f},tapT[3]{1,-0.5f,-0.5f};
            for(unsigned unit=0;unit<3;++unit)for(unsigned n=0;n<4;++n)
                coordinates[unit][n]={cornerS[n]+tapS[unit]*radius/fb.width,cornerT[n]+tapT[unit]*radius/fb.height};
            okay=screenQuad(coordinates);
        }else okay=false;
    }
    // 3. Back on the frame: the monochrome filter, then the glow.
    if(!platformBindFramebuffer(framebuffer))return captureFail(33);
    if(okay&&platformPrepareGpuDraw()){
        disableStencil();
        C3D_FogGasMode(GPU_NO_FOG,GPU_PLAIN_DENSITY,false);
        C3D_SetViewport(0,0,fb.width,fb.height);
        C3D_SetScissor(GPU_SCISSOR_DISABLE,0,0,0,0);
        C3D_CullFace(GPU_CULL_NONE);C3D_DepthMap(true,-1,0);C3D_EarlyDepthTest(false,GPU_EARLYDEPTH_GREATER,0);
        C3D_DepthTest(false,GPU_ALWAYS,static_cast<GPU_WRITEMASK>(GPU_WRITE_RED|GPU_WRITE_GREEN|GPU_WRITE_BLUE));
        C3D_AlphaTest(false,GPU_ALWAYS,0);
        C3D_TexEnvBufUpdate(C3D_Both,0);
    }else okay=false;
    if(okay&&settings.haze){
        // Heat haze first: the filters below still read the copy made before it.
        C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_SRC_ALPHA,GPU_ONE_MINUS_SRC_ALPHA,GPU_ZERO,GPU_ONE);
        C3D_TexBind(0,&bloom.scratch);
        auto* env=stage(0);
        C3D_TexEnvSrc(env,C3D_RGB,GPU_TEXTURE0,GPU_TEXTURE0,GPU_TEXTURE0);C3D_TexEnvFunc(env,C3D_RGB,GPU_REPLACE);
        C3D_TexEnvSrc(env,C3D_Alpha,GPU_CONSTANT,GPU_CONSTANT,GPU_CONSTANT);C3D_TexEnvFunc(env,C3D_Alpha,GPU_REPLACE);
        C3D_TexEnvColor(env,u32(std::min(settings.haze,255u))<<24);
        for(int index=1;index<6;++index)stage(index);
        okay=hazeGrid(us,vt,settings.hazeAmplitude,settings.hazePhase)&&platformPrepareGpuDraw();
    }
    if(okay&&settings.mono[3]){
        C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_SRC_ALPHA,GPU_ONE_MINUS_SRC_ALPHA,GPU_ZERO,GPU_ONE);
        C3D_TexBind(0,&bloom.scratch);
        auto* env=stage(0);
        C3D_TexEnvSrc(env,C3D_RGB,GPU_TEXTURE0,GPU_CONSTANT,GPU_CONSTANT);
        C3D_TexEnvOpRgb(env,GPU_TEVOP_RGB_SRC_R,GPU_TEVOP_RGB_SRC_COLOR,GPU_TEVOP_RGB_SRC_COLOR);
        C3D_TexEnvFunc(env,C3D_RGB,GPU_MODULATE);
        C3D_TexEnvSrc(env,C3D_Alpha,GPU_CONSTANT,GPU_CONSTANT,GPU_CONSTANT);C3D_TexEnvFunc(env,C3D_Alpha,GPU_REPLACE);
        C3D_TexEnvColor(env,u32(settings.mono[0])|(u32(settings.mono[1])<<8)|(u32(settings.mono[2])<<16)|(u32(settings.mono[3])<<24));
        for(int index=1;index<6;++index)stage(index);
        for(unsigned n=0;n<4;++n)coordinates[0][n]={cornerS[n]*us,1-(1-cornerT[n])*vt};
        okay=screenQuad(coordinates)&&platformPrepareGpuDraw();
    }
    if(okay&&settings.glow){
        C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,settings.mode==1?GPU_ONE_MINUS_DST_COLOR:GPU_ONE,GPU_SRC_ALPHA,GPU_ZERO,GPU_ONE);
        C3D_TexBind(0,&bloom.blurred);
        auto* env=stage(0);
        C3D_TexEnvSrc(env,C3D_RGB,GPU_TEXTURE0,GPU_CONSTANT,GPU_CONSTANT);C3D_TexEnvFunc(env,C3D_RGB,GPU_MODULATE);
        C3D_TexEnvSrc(env,C3D_Alpha,GPU_CONSTANT,GPU_CONSTANT,GPU_CONSTANT);C3D_TexEnvFunc(env,C3D_Alpha,GPU_REPLACE);
        C3D_TexEnvColor(env,u32(settings.blend[0])|(u32(settings.blend[1])<<8)|(u32(settings.blend[2])<<16)|(u32(settings.blend[3])<<24));
        for(int index=1;index<6;++index)stage(index);
        for(unsigned n=0;n<4;++n)coordinates[0][n]={cornerS[n],cornerT[n]};
        okay=screenQuad(coordinates);
    }
    invalidatePicaCommandState();
    return okay;
}
}
bool gpuRenderDestination(const void* identity,gx::TextureHandle& handle); // gx_copy_execution.cpp
// The thread that draws: the shapes queued before the start were drawn, and
// what they remembered is forgotten.
void runGxShadowArmJob(){casterDrawCount=casterRowCount=0;}
namespace {
bool shadowArmJobs{true};
// The game thread's start: a sync, then the start here (a barrier of the
// shared-state audit, as drawGxBloomNow).
[[gnu::noinline]] void armGxShadowCastersNow(){
    syncGxWorker();
    runGxShadowArmJob();
}
}
void setGxShadowArmJobs(bool on){shadowArmJobs=on;}
namespace {
// The second painter (gx_front.hpp): while its front thread owns the front
// end, arming and the caster pass are written for it in their place among
// the calls; this is the game thread's own copy of `casterArmed`, from which
// drawGxShadowCasters gives the game the answer the front thread will.
bool gameCasterArmed{};
void armGxShadowCastersBody();
}
void armGxShadowCasters(){
    // The game thread's copies of what the body sets (it may run on the
    // front thread): the armed state and this thread's slot.
    gameCasterArmed=ready;casterSlot=0;
    if(dusk::native::front::recording||dusk::native::front::wantRecording(dusk::native::front::siteOf(__builtin_return_address(0)))){
        if(dusk::native::front::defer<&armGxShadowCastersBody>())return;
        dusk::native::front::endRun(dusk::native::front::EndCause::full);
    }
    armGxShadowCastersBody();
}
namespace {
void armGxShadowCastersBody(){
    // The game thread's side: shapes issued from here on belong to their
    // caster (selectGxShadowCaster reads it on this thread only).
    casterArmed=ready;casterSlot=0;
    // The list starts again behind every shape issued so far: in the queue,
    // or here once they are drawn (gx_worker_sync.hpp). The painter arms
    // before its 3D lists.
    const unsigned char none=0;
    if(shadowArmJobs&&queueGxJob(gxJobShadowArm,&none,sizeof(none)))return;
    armGxShadowCastersNow();
}
}
void selectGxShadowCaster(unsigned slot){casterSlot=casterArmed?slot:0;}
void selectGameShadowCaster(unsigned slot){casterSlot=gameCasterArmed?slot:0;}
unsigned gxShadowCasterSlot(){return casterSlot;}
void setGxShadowCasterSlot(unsigned slot){casterSlot=slot;}
unsigned gxDrawFade(){return drawFade;}
void setGxDrawFade(unsigned fade){drawFade=fade<255?fade:255;}
void reportGxFade(){
    static unsigned pictures;
    if(++pictures<300)return;
    const double n=pictures;pictures=0;
    const auto take=[](std::atomic<std::uint32_t>& value){return value.exchange(0,std::memory_order_relaxed);};
    const auto states=take(fadeStates),constant=take(fadeConstant),combiner=take(fadeCombiner),kept=take(fadeKept),multipass=take(fadeMultipass);
    if(!states&&!multipass)return;
    OSReport("Native fade, last %u pictures, per picture: faded states %.1f (constant blend %.1f, combiner %.1f, kept opaque %.1f), "
        "two-pass draws kept opaque %.1f\n",unsigned(n),states/n,constant/n,combiner/n,kept/n,multipass/n);
}
namespace {
// What the game thread gave drawGxShadowCasters, for a pass run later.
struct CasterPass {
    const void* identity{};
    unsigned width{},height{};
    std::uint8_t count{};
    GpuShadowProfileMode profile{};
    std::array<ShadowCasterView,8> views{};
};
// The job is copied within one process. Its texture identity is a native
// pointer, four bytes on the console and eight in the host renderer tests.
static_assert(sizeof(CasterPass) == (sizeof(void*) == 4 ? 400 : 408));
// A pass is queued only after one succeeded: the game is then told at once
// that it will draw (it does not wait), which is what a pass on the same
// image did last. A queued pass that fails after all leaves the receivers of
// that one picture with the previous shadow image, and the passes go back to
// the game thread until one succeeds again.
std::atomic<bool> casterPassProven{};
std::uint64_t casterPassesQueued{};std::atomic<std::uint64_t> casterPassFailures{};
bool runCasterPass(const void* identity,unsigned width,unsigned height,std::span<const ShadowCasterView> views,
                   GpuShadowProfileMode profile);
}
void runGxShadowCasterJob(const void* arguments,std::size_t bytes){
    CasterPass pass;
    if(bytes!=sizeof(pass))return;
    std::memcpy(&pass,arguments,sizeof(pass));
    if(pass.count>pass.views.size()||!runCasterPass(pass.identity,pass.width,pass.height,{pass.views.data(),pass.count},pass.profile)){
        casterPassProven.store(false,std::memory_order_relaxed);casterPassFailures.fetch_add(1,std::memory_order_relaxed);
    }
}
void gxShadowCasterJobStatistics(std::uint64_t& queued,std::uint64_t& failed){queued=casterPassesQueued;failed=casterPassFailures.load(std::memory_order_relaxed);}
ShadowCasterStatistics takeGxShadowCasterStatistics(){
    const auto result=casterStats;
    casterStats={};
    return result;
}
namespace {
bool drawGxShadowCastersBody(const void* identity,unsigned width,unsigned height,std::span<const ShadowCasterView> views);
struct CasterPassCall {const void* identity;unsigned width,height;std::uint8_t count;std::array<ShadowCasterView,8> views;};
void drawGxShadowCastersWritten(CasterPassCall c){(void)drawGxShadowCastersBody(c.identity,c.width,c.height,{c.views.data(),c.count});}
}
bool drawGxShadowCasters(const void* identity,unsigned width,unsigned height,std::span<const ShadowCasterView> views){
    namespace front=dusk::native::front;
    const bool armed=gameCasterArmed;gameCasterArmed=false;casterSlot=0;
    if(front::recording||front::wantRecording(front::siteOf(__builtin_return_address(0)))){
        // The answer the front thread's pass will give: false when nothing is
        // armed; true when the pass goes to the worker's queue (a pass on this
        // thread succeeded before, the views fit). The first pass, and one
        // after a failure, is made here once the front end is back.
        const bool queued=ready&&armed&&casterPassProven.load(std::memory_order_relaxed);
        if((!ready||!armed||queued)&&views.size()<=CasterPassCall{}.views.size()){
            CasterPassCall c{identity,width,height,std::uint8_t(views.size()),{}};
            std::copy(views.begin(),views.end(),c.views.begin());
            if(front::defer<&drawGxShadowCastersWritten>(c))return ready&&armed;
        }
        front::endRun(front::EndCause::claim);
    }
    return drawGxShadowCastersBody(identity,width,height,views);
}
namespace {
bool drawGxShadowCastersBody(const void* identity,unsigned width,unsigned height,std::span<const ShadowCasterView> views){
    // The game thread's side: shapes issued from here on belong to no caster.
    const bool armed=casterArmed;
    casterArmed=false;casterSlot=0;
    // Not armed: no shape was given a caster since the last pass emptied the
    // list, so there is nothing to draw and nothing to empty.
    if(!ready||!armed)return false;
    // The casters are remembered as their shapes are drawn, so the pass comes
    // after every shape issued so far: in the queue behind them, or here once
    // they are drawn (gx_worker_sync.hpp).
    const auto profile=gpuShadowProfileMode;
    if(casterPassProven.load(std::memory_order_relaxed)&&views.size()<=CasterPass{}.views.size()){
        CasterPass pass{identity,width,height,std::uint8_t(views.size()),profile,{}};
        std::copy(views.begin(),views.end(),pass.views.begin());
        if(queueGxJob(gxJobShadowCasters,&pass,sizeof(pass))){++casterPassesQueued;return true;}
    }
    syncGxWorker();
    const bool drawn=runCasterPass(identity,width,height,views,profile);
    casterPassProven.store(drawn,std::memory_order_relaxed);
    return drawn;
}
}
namespace {
unsigned casterProfilePassTag(unsigned draws,std::span<const ShadowCasterView> views,GpuShadowProfileMode profile){
    bool link=false,other=false;
    for(unsigned n=0;n<draws;++n){
        const auto slot=casterDraws[n].slot;
        if(!slot||slot>views.size()||!views[slot-1].used)continue;
        const auto owner=views[slot-1].owner;
        link|=owner!=ShadowCasterOwner::other;
        other|=owner!=ShadowCasterOwner::link;
    }
    if(!link)return DUSK_SHADOW_GPU_OTHER_PASS;
    if(!other)return DUSK_SHADOW_GPU_LINK_PASS;
    return profile==GpuShadowProfileMode::runs?DUSK_SHADOW_GPU_SHARED_CLEAR:DUSK_SHADOW_GPU_MIXED_PASS;
}
unsigned casterProfileRunTag(ShadowCasterOwner owner){
    switch(owner){
        case ShadowCasterOwner::link:return DUSK_SHADOW_GPU_LINK_RUN;
        case ShadowCasterOwner::other:return DUSK_SHADOW_GPU_OTHER_RUN;
        case ShadowCasterOwner::shared:return DUSK_SHADOW_GPU_SHARED_CASTER;
    }
    return DUSK_SHADOW_GPU_SHARED_CASTER;
}
struct CasterProfileTag {
    unsigned tag{};
    void set(unsigned next){tag=next;platformSetGpuShadowTag(next);}
    ~CasterProfileTag(){if(tag)platformSetGpuShadowTag(0);}
};
#if defined(__3DS__)
constexpr unsigned casterBatchSources=4,casterBatchMatrices=24;
struct CasterBatchSource {
    const void* vertices{};
    const std::uint16_t* indices{};
    unsigned count{},matrices{};
    std::array<std::int8_t,skin::maxMatrices> rows{};
    bool operator==(const CasterBatchSource&)const=default;
};
struct CasterBatch {
    std::array<CasterBatchSource,casterBatchSources> source{};
    const gx::CompactRigidVertexMT* vertices{};
    const std::uint16_t* indices{};
    unsigned count{};
};
const CasterBatch* prepareCasterBatch(std::span<const CasterDraw* const> draws,const gx::StaticCompactCache& vertices){
    static_assert(offsetof(gx::CompactRigidVertex,matrix)==offsetof(gx::CompactRigidVertexMT,matrix));
    static std::array<CasterBatch,32> batches{};
    static unsigned count{},cursor{};
    static std::uint32_t vertexEpoch{},indexEpoch{};
    constexpr unsigned capacity=192*1024;
    if(!casterBatchStorage||vertexEpoch!=vertices.epoch||indexEpoch!=residentIndexEpoch()){
        count=cursor=0;
        vertexEpoch=vertices.epoch;
        indexEpoch=residentIndexEpoch();
    }
    CasterBatch next;
    for(unsigned i=0;i<draws.size();++i){
        const auto& d=*draws[i];
        next.source[i]={d.vertices,d.indices,d.indexCount,d.matrices,d.offsets};
    }
    for(unsigned i=0;i<count;++i)if(batches[i].source==next.source)return &batches[i];
    if(count==batches.size())return nullptr;
    std::array<unsigned,casterBatchSources> spans{};
    unsigned totalVertices=0;
    for(unsigned i=0;i<draws.size();++i){
        const auto& d=*draws[i];
        if(!residentIndexRange(d.indices,d.indexCount))return nullptr;
        spans[i]=1+*std::max_element(d.indices,d.indices+d.indexCount);
        if(!vertices.contains(d.vertices,spans[i]*sizeof(gx::CompactRigidVertexMT)))return nullptr;
        totalVertices+=spans[i];next.count+=d.indexCount;
    }
    const auto vertexBytes=totalVertices*sizeof(gx::CompactRigidVertexMT);
    const auto bytes=(vertexBytes+next.count*sizeof(std::uint16_t)+31u)&~std::size_t(31);
    if(totalVertices>65535||bytes>capacity-cursor)return nullptr;
    if(!casterBatchStorage)casterBatchStorage=linearMemAlign(capacity,32);
    if(!casterBatchStorage)return nullptr;
    auto* at=static_cast<std::byte*>(casterBatchStorage)+cursor;
    auto* outVertices=reinterpret_cast<gx::CompactRigidVertexMT*>(at);
    auto* outIndices=reinterpret_cast<std::uint16_t*>(at+vertexBytes);
    next.vertices=outVertices;next.indices=outIndices;
    unsigned base=0,matrix=0;
    for(unsigned i=0;i<draws.size();++i){
        const auto& d=*draws[i];
        for(unsigned j=0;j<d.indexCount;++j){
            const auto source=d.indices[j];
            gx::CompactRigidVertexMT v;
            std::memcpy(&v,static_cast<const std::byte*>(d.vertices)+source*sizeof(v),sizeof(v));
            const auto* offset=std::find(d.offsets.data(),d.offsets.data()+d.matrices,v.matrix[0]);
            if(offset==d.offsets.data()+d.matrices)return nullptr;
            v.matrix[0]=std::int8_t(10+3*(matrix+unsigned(offset-d.offsets.data())));
            outVertices[base+source]=v;
            *outIndices++=std::uint16_t(base+source);
        }
        base+=spans[i];matrix+=d.matrices;
    }
    if(R_FAILED(GSPGPU_FlushDataCache(at,bytes)))return nullptr;
    cursor+=bytes;batches[count]=next;return &batches[count++];
}
#endif
// The thread that draws: every shape issued before the pass has been drawn.
bool runCasterPass(const void* identity,unsigned width,unsigned height,std::span<const ShadowCasterView> views,
                   GpuShadowProfileMode profile){
    const unsigned draws=casterDrawCount;
    casterDrawCount=casterRowCount=0;
    if(!activeFramebuffer()||!alphaIntervalCopySafe())return false;
    if(!publishGxCasterGeometry()){++casterStats.publishFailed;return captureFail(27);}
    gx::TextureHandle handle{};
    if(!gpuRenderDestination(identity,handle))return captureFail(20);
    // The PICA renders straight into the image's own texture, moved once into
    // VRAM: no transfer-engine copy. Alpha 0 rendered into a VRAM twin and
    // copied it to the linear texture every frame; on the console that copy
    // never finished on the first gameplay frame (run 10, job type 4 silent).
    unsigned dw{},dh{};auto* dst=static_cast<C3D_Tex*>(gpuCaptureVramTexture(handle,dw,dh));
    if(!dst||dw!=width||dh!=height||dst->width!=width||dst->height!=height)return captureFail(21);
    // VRAM images are never evicted, so the target lives as long as the image.
    static C3D_RenderTarget* shadowTarget{};static const void* shadowTargetData{};
    if(!shadowTarget||shadowTargetData!=dst->data){
        C3D_DEPTHTYPE none(-1);
        shadowTarget=C3D_RenderTargetCreateFromTex(dst,GPU_TEXFACE_2D,0,none);
        if(!shadowTarget){shadowTargetData=nullptr;return captureFail(24);}
        shadowTargetData=dst->data;
    }
    // The pass gets its own command lists: the scene before it is handed to
    // the GPU first, and the GPU guard can tell a stop in the pass from one in
    // the scene (it finds the shadow image as colour target in the list).
    const bool profiling=profile!=GpuShadowProfileMode::off;
    if(!(profiling?platformSubmitGpuShadowBoundary():platformSubmitGpu()))return captureFail(25);
    CasterProfileTag profileTag;
    const unsigned passTag=profiling?casterProfilePassTag(draws,views,profile):0;
    if(profiling)profileTag.set(passTag);
    gpuCanaryShadowTarget(osConvertVirtToPhys(dst->data));
    // Every list queued from here to the end of the pass belongs to it.
    struct PassMark {PassMark(){gpuCanaryShadowPass(true);}~PassMark(){gpuCanaryShadowPass(false);}} passMark;
    if(!platformPrepareGpuDraw()||!C3D_FrameDrawOn(shadowTarget))return captureFail(25);
    invalidatePicaCommandState();
    disableStencil();
    C3D_FogGasMode(GPU_NO_FOG,GPU_PLAIN_DENSITY,false);
    C3D_SetViewport(0,0,dst->width,dst->height);
    C3D_SetScissor(GPU_SCISSOR_DISABLE,0,0,0,0);
    C3D_CullFace(GPU_CULL_NONE);C3D_DepthMap(true,-1,0);C3D_EarlyDepthTest(false,GPU_EARLYDEPTH_GREATER,0);
    C3D_DepthTest(false,GPU_ALWAYS,GPU_WRITE_COLOR);C3D_AlphaTest(false,GPU_ALWAYS,0);
    C3D_AlphaBlend(GPU_BLEND_ADD,GPU_BLEND_ADD,GPU_ONE,GPU_ZERO,GPU_ONE,GPU_ZERO);
    C3D_TexEnv* env=C3D_GetTexEnv(0);C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env,C3D_Both,GPU_PRIMARY_COLOR,GPU_PRIMARY_COLOR,GPU_PRIMARY_COLOR);C3D_TexEnvFunc(env,C3D_Both,GPU_REPLACE);
    for(int stage=1;stage<6;++stage)C3D_TexEnvInit(C3D_GetTexEnv(stage));
    // Clear with a quad: a memory fill would need its own command-list split.
    bool okay=true;
    {
        C3D_Mtx identityMatrix;Mtx_Identity(&identityMatrix);
        bindProgram(&program);C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER,transformLocation,&identityMatrix);
        gx::GpuGeometryBatch batch;
        if(reserveGxGeometry(4,6,batch)){
            const float corner[4][2]{{-1,-1},{1,-1},{1,1},{-1,1}};
            for(unsigned n=0;n<4;++n){auto& v=batch.vertices[n];v={};v.position={corner[n][0],corner[n][1],-0.5f,1};v.color={0,0,0,0};}
            const std::uint16_t quad[6]{0,1,2,0,2,3};std::copy(quad,quad+6,batch.indices.begin());
            if(!submitGxGeometry(batch)){cancelGxGeometry(batch);okay=false;}
        }else okay=false;
    }
    if(okay){
        // Fetch the stage again: Citro3D only re-sends a stage that was
        // fetched after the last draw.
        env=C3D_GetTexEnv(0);C3D_TexEnvInit(env);
        C3D_TexEnvSrc(env,C3D_Both,GPU_CONSTANT,GPU_CONSTANT,GPU_CONSTANT);C3D_TexEnvFunc(env,C3D_Both,GPU_REPLACE);
        C3D_TexEnvColor(env,0xffffffff);
        unsigned scissorSlot=0;
#if defined(__3DS__)
        std::array<bool,casterDrawCapacity> covered{};
        const bool mergeAdjacent=!profiling&&features::on(features::More::casterBatch);
        const bool mergeBeasts=!profiling&&features::mirrorChamber&&features::on(features::More::beastCasters);
#endif
        const float fw=float(width),fh=float(height);
        const bool outerReplaying=gxReplaying;const std::uint16_t outerOwner=gxReplayOwner;
        gxCasterPassNow=true;
        for(unsigned n=0;n<draws&&okay;++n){
            const auto& d=casterDraws[n];
#if defined(__3DS__)
            if(covered[n])continue;
#endif
            if(!d.slot||d.slot>views.size()||!views[d.slot-1].used)continue;
            const auto& view=views[d.slot-1];
            if(passTag==DUSK_SHADOW_GPU_SHARED_CLEAR){
                const unsigned next=casterProfileRunTag(view.owner);
                if(next!=profileTag.tag){
                    if(!platformSubmitGpuShadowBoundary()){okay=false;break;}
                    profileTag.set(next);
                }
            }
            // Measured dump: the caster's list carries the owner of its model.
            gxReplaying=true;gxReplayOwner=d.owner;
            if(!platformPrepareGpuDraw()){okay=false;break;}
            if(scissorSlot!=d.slot){
                C3D_SetScissor(GPU_SCISSOR_NORMAL,view.x,height-view.y-view.size,view.x+view.size,height-view.y);
                scissorSlot=d.slot;
            }
            const bool mt=d.mt;multiProjectedDraw=false;
            // Position only (gx_caster.v.pica): the rigid shaders also read
            // normal rows, flags, fog and texture rows this pass never sends.
            bindProgram(&casterProgram);
            const int uniforms=casterUniforms;
            const auto* rows=&casterRows[d.firstRow];
            // Uniform registers are shared by every program: a row that
            // already holds the value is not sent again.
            // Camera space -> clip space of the tile; depth is not used.
            const float sx=2*view.size/fw,sy=-2*float(view.size)/fh;
            const float ox=2*view.x/fw-1,oy=1-2*view.y/fh;
            setUniformRow(uniforms+6,{sx*view.st[0][0],sx*view.st[0][1],sx*view.st[0][2],sx*view.st[0][3]+ox},false);
            setUniformRow(uniforms+7,{sy*view.st[1][0],sy*view.st[1][1],sy*view.st[1][2],sy*view.st[1][3]+oy},false);
            setUniformRow(uniforms+8,{0,0,0,-0.5f},false);
            setUniformRow(uniforms+9,{0,0,0,1},false);
#if defined(__3DS__)
            if((mergeAdjacent||(mergeBeasts&&d.owner==features::shadowBeastOwner))&&
               !d.retained&&d.matrices&&d.matrices<=casterBatchMatrices){
                std::array<const CasterDraw*,casterBatchSources> sources{&d};
                std::array<unsigned,casterBatchSources> places{n};
                unsigned take=1,matrices=d.matrices;
                for(unsigned other=n+1;other<draws&&take<sources.size();++other){
                    const auto& next=casterDraws[other];
                    if(covered[other]||next.owner!=d.owner||next.slot!=d.slot||next.retained||
                       !next.matrices||next.matrices>casterBatchMatrices-matrices){
                        if(mergeAdjacent)break;
                        continue;
                    }
                    sources[take]=&next;places[take++]=other;matrices+=next.matrices;
                }
                const auto* cache=gx::staticCompactCache();
                const auto* batch=take>1&&cache?prepareCasterBatch({sources.data(),take},*cache):nullptr;
                if(batch){
                    unsigned row=10;
                    for(unsigned k=0;k<take;++k){
                        const auto& src=*sources[k];
                        covered[places[k]]=true;
                        for(unsigned r=0;r<3u*src.matrices;++r)setUniformRow(uniforms+row++,casterRows[src.firstRow+r],false);
                    }
                    okay=drawResidentRigid(batch->vertices,batch->indices,batch->count,true);
                    casterBatches.fetch_add(1,std::memory_order_relaxed);
                    casterSaved.fetch_add(take-1,std::memory_order_relaxed);
                    ++drawCount;
                    continue;
                }
            }
#endif
            // A merged draw already uploaded all position matrices with remapped offsets.
            for(unsigned m=0;m<d.matrices;++m)
                for(unsigned r=0;r<3;++r)setUniformRow(uniforms+d.offsets[m]+r,rows[3*m+r],false);
            bool drawn=false;
#if defined(__3DS__)
            if(features::stripShadowBeast(d.owner))drawn=drawResidentRigidStrip(d.vertices,d.indices,d.indexCount,mt);
#endif
            if(!drawn&&!drawResidentRigid(d.vertices,d.indices,d.indexCount,mt))okay=false;
            else {
                ++drawCount;
                if(d.retained){
                    ++casterStats.retainedReplays;
                    if(d.generation!=gxGeometryArenaGeneration())++casterStats.reclaimedReplays;
                }
            }
        }
        gxReplaying=outerReplaying;gxReplayOwner=outerOwner;
        gxCasterPassNow=false;
    }
    uniformOwner=nullptr;
    // The receivers sample this target next: write the PICA's framebuffer
    // cache back to VRAM before switching (rebinding the textures afterwards
    // clears the texture cache).
    if(okay){GPUCMD_AddWrite(GPUREG_FRAMEBUFFER_FLUSH,1);GPUCMD_AddWrite(GPUREG_FRAMEBUFFER_INVALIDATE,1);}
    if(!(profiling?platformSubmitGpuShadowBoundary():platformSubmitGpu()))okay=false;
    if(profiling)profileTag.set(0);
    // Back to the game's target; this also invalidates every filtered state.
    if(!platformBindFramebuffer(activeFramebuffer())||!okay)return captureFail(26);
    gpuCaptureCommit(handle);++casterStats.passes;
    // Development dump of the shadow image (SD switch shadow-dump.txt = pass number).
    static int dumpAt=-2;static unsigned dumpPass;
    if(dumpAt==-2){dumpAt=-1;if(auto* f=std::fopen("sdmc:/3ds/dusklight/shadow-dump.txt","rb")){int v=0;if(std::fscanf(f,"%d",&v)==1)dumpAt=v;std::fclose(f);}}
    if(dumpAt>=0&&int(++dumpPass)==dumpAt&&platformCompleteGpu(500000000)==GpuCompletion::complete){
        const std::size_t bytes=C3D_TexCalcTotalSize(dst->size,0);
        GSPGPU_InvalidateDataCache(dst->data,bytes);
        if(auto* f=std::fopen("sdmc:/3ds/dusklight/shadow-atlas.bin","wb")){std::fwrite(dst->data,1,bytes,f);std::fclose(f);}
        OSReport("Native shadow image dumped: %ux%u draws=%u\n",unsigned(dst->width),unsigned(dst->height),draws);
        for(unsigned n=0;n<views.size();++n)if(views[n].used)OSReport("Native shadow view %u tile=%u,%u,%u s=%f %f %f %f t=%f %f %f %f\n",n,views[n].x,views[n].y,views[n].size,
            views[n].st[0][0],views[n].st[0][1],views[n].st[0][2],views[n].st[0][3],views[n].st[1][0],views[n].st[1][1],views[n].st[1][2],views[n].st[1][3]);
        for(unsigned n=0;n<draws&&n<6;++n){const auto& d=casterDraws[n];
            OSReport("Native shadow draw %u slot=%u mt=%u indices=%u matrices=%u\n",n,d.slot,d.mt,unsigned(d.indexCount),d.matrices);}
    }
    return true;
}
}

// Step 0.5 of PICA_PROTOCOL.md (gx_pica.hpp runPicaProbe). The draw goes
// through the steps submitNativeRigid takes for a resident record, without
// its cull, level and caster work: palette rows written into the plan,
// platformPrepareGpuDraw, program bind, uploadRigidUniforms (the row filter
// against Citro3D's mirror), applyCommandState, drawResidentRigid (the
// guarded C3D_DrawElements, where Citro3D sends the dirty rows and state).
namespace {
constexpr unsigned probeRings=15,probeSegments=20,probeVertices=probeRings*probeSegments; // 300
constexpr unsigned probeIndices=1002,probeBones=20,probeLights=4;
static_assert(probeIndices%6==0&&probeIndices/6<=(probeRings-1)*probeSegments);
static_assert(skin::row(probeBones-1)+3<=89&&skin::paletteRow==19+4*probeLights);
struct PicaProbe {
    gx::RigidVertexPlan plan;
    std::array<std::array<std::array<float,4>,3*probeBones>,2> poses; // two poses, alternated draw by draw
    gx::RasterPlan raster;
    std::array<gx::PicaMaterialPlan,2> material; // alternated: every draw applies its state
    std::array<std::array<float,4>,2> ambient,materialColor;
    gx::CompactRigidVertex* vertices;std::uint16_t* indices;
    std::uint64_t reportTick,tickCost;
    std::uint32_t serial;
    // Since the last report (once a second).
    struct Stats {
        std::array<std::uint32_t,1024> histogram; // total microseconds per draw, last bin = 1023 and more
        std::uint64_t ticks,maxTicks,prepTicks,uploadTicks,stateTicks,drawTicks,rows,words;
        std::uint32_t draws,wordSamples,pictures,skipped,failed;
        const char* skip;
    } s;
};
PicaProbe* picaProbe{};
bool picaProbeMt{},picaProbeBroken{};
}
extern "C" OSThread* OSGetCurrentThread();
namespace gx {bool finishCompactRigidUniforms(RigidVertexPlan&,const std::array<float,2>&);}
void setPicaProbe(unsigned draws,bool multiTexture){picaProbeDraws=draws;picaProbeMt=multiTexture;}
namespace {
// The prepared mesh and its rows, built once at the first picture.
// The port's own heap (std::malloc), never a game (JKR) heap: global new
// takes the game's current heap.
static_assert(std::is_trivially_destructible_v<PicaProbe>);
PicaProbe* buildPicaProbe(){
    void* memory=std::malloc(sizeof(PicaProbe));
    if(!memory)return nullptr;
    auto* p=new(memory) PicaProbe{};
    p->vertices=static_cast<gx::CompactRigidVertex*>(linearAlloc(probeVertices*sizeof(gx::CompactRigidVertex)));
    p->indices=static_cast<std::uint16_t*>(linearAlloc(probeIndices*sizeof(std::uint16_t)));
    if(!p->vertices||!p->indices){
        if(p->vertices)linearFree(p->vertices);
        if(p->indices)linearFree(p->indices);
        std::free(p);return nullptr;
    }
    // A tube 50 units wide and 120 tall (Link's body is about 140), bones in
    // patches of 15 vertices, every vertex one matrix (3 rows, compact palette).
    for(unsigned r=0;r<probeRings;++r)for(unsigned s=0;s<probeSegments;++s){
        const unsigned n=r*probeSegments+s,bone=n*probeBones/probeVertices;
        const float a=6.2831853f*float(s)/probeSegments,c=std::cos(a),sn=std::sin(a);
        auto& v=p->vertices[n];
        v={};v.position={25.f*c,-60.f+120.f*float(r)/(probeRings-1),25.f*sn};
        v.normal={std::int16_t(16383.f*c),0,std::int16_t(16383.f*sn)};
        v.texcoord={std::int16_t(s*64),std::int16_t(r*64)};
        v.matrix={std::int8_t(skin::row(bone)),std::int8_t(skin::row(bone))};
        v.color={255,255,255,255};
    }
    for(unsigned q=0,at=0;at<probeIndices;++q){
        const unsigned r=q/probeSegments,s=q%probeSegments,s1=(s+1)%probeSegments;
        const auto i0=std::uint16_t(r*probeSegments+s),i1=std::uint16_t(r*probeSegments+s1);
        const auto i2=std::uint16_t(i0+probeSegments),i3=std::uint16_t(i1+probeSegments);
        for(const auto i:{i0,i2,i1,i1,i2,i3})p->indices[at++]=i;
    }
    if(R_FAILED(GSPGPU_FlushDataCache(p->vertices,probeVertices*sizeof(gx::CompactRigidVertex)))||
       R_FAILED(GSPGPU_FlushDataCache(p->indices,probeIndices*sizeof(std::uint16_t)))){
        linearFree(p->vertices);linearFree(p->indices);std::free(p);return nullptr;
    }
    // Two poses: each bone turned a little about z and moved, so that every
    // palette row differs from the draw before (all 60 are sent each draw).
    for(unsigned pose=0;pose<2;++pose)for(unsigned k=0;k<probeBones;++k){
        const float t=(pose?0.02f:-0.02f)*float(k%5),c=std::cos(t),sn=std::sin(t);
        auto* m=&p->poses[pose][3*k];
        m[0]={c,-sn,0,pose*0.5f};m[1]={sn,c,0,0.25f*float(k)*float(pose)};m[2]={0,0,1,0};
    }
    auto& rigid=p->plan;
    rigid.matrixOffsets.fill(-1);rigid.normalOffsets.fill(-1);
    rigid.multiTexture=picaProbeMt;rigid.multiRowUnits=0; // no texture unit rows: palette up to row 92
    rigid.lights=probeLights;rigid.indexedMatrices=true;
    rigid.compactPalette=true;rigid.matrices=probeBones;rigid.skinEntries=probeBones;rigid.skinPaletteBase=skin::paletteRow;
    rigid.paletteEnd=skin::rowsReached(probeBones);
    rigid.decodedNormalScale=1.f/16384.f;rigid.decodedTex0Scale=1.f/256.f;
    rigid.color.lit=1;rigid.color.material={1,1,1,1};rigid.color.ambient={0.2f,0.2f,0.2f,1};
    auto& u=rigid.uniforms;
    // Clip = (x/125, y/125, -w/2, 1): on screen, inside the reversed depth range.
    u[6]={0.008f,0,0,0};u[7]={0,0.008f,0,0};u[8]={0,0,0,-0.5f};u[9]={0,0,0,1};
    u[10]=rigid.color.ambient;
    for(unsigned i=0;i<probeLights;++i){
        const unsigned n=19+4*i;
        u[n]={150.f*float(i)-225.f,200.f,300.f,1};u[n+1]={0.3f,0.3f,0.3f,1};u[n+2]={0,0,1,0};u[n+3]={1,0,0,0};
    }
    for(unsigned k=0;k<probeBones;++k)std::copy_n(&p->poses[0][3*k],3,&u[skin::row(k)]);
    if(!gx::finishCompactRigidUniforms(rigid,{1.f,1.f})||rigid.uniformCount()!=skin::rowsReached(probeBones)){
        linearFree(p->vertices);linearFree(p->indices);std::free(p);return nullptr;
    }
    p->ambient={std::array<float,4>{0.2f,0.2f,0.2f,1},{0.25f,0.2f,0.2f,1}};
    p->materialColor={std::array<float,4>{0.9f,0.8f,0.7f,1},{0.7f,0.8f,0.9f,1}};
    // Off-screen: alpha test NEVER kills every fragment after the combiners;
    // depth test NEVER and no colour, alpha or depth write keep any pixel out
    // even without it. No stencil, no blend, no fog (applyCommandRaster).
    auto& r=p->raster;
    r.scissor=gx::picaScissor({0,0,gx::currentTargetExtent.logicalWidth,gx::currentTargetExtent.logicalHeight});
    r.depth={true,0,false};r.alpha={0,0};r.alphaSecond={7,0};r.cull=0;r.writeRgb=false;r.writeAlpha=false;
    for(unsigned m=0;m<2;++m){
        auto& mat=p->material[m];
        mat.stageCount=std::uint8_t(1+m);
        mat.stages[0].rgb={gx::MaterialFunction::replace,{{{gx::MaterialSource::primary,gx::MaterialOperand::color}}}};
        mat.stages[0].alpha={gx::MaterialFunction::replace,{{{gx::MaterialSource::primary,gx::MaterialOperand::alpha}}}};
        mat.stages[0].constant={10,20,30,255};
        if(m){
            mat.stages[1].rgb={gx::MaterialFunction::modulate,{{{gx::MaterialSource::previous,gx::MaterialOperand::color},{gx::MaterialSource::constant,gx::MaterialOperand::color}}}};
            mat.stages[1].alpha={gx::MaterialFunction::replace,{{{gx::MaterialSource::previous,gx::MaterialOperand::alpha}}}};
            mat.stages[1].constant={200,100,50,255};
        }
    }
    // Cost of one svcGetSystemTick, to read the parts (four inside each timed draw).
    const std::uint64_t first=svcGetSystemTick();
    std::uint64_t last=first;
    for(unsigned n=0;n<16;++n)last=svcGetSystemTick();
    p->tickCost=(last-first)/16;
    p->reportTick=last;
    return p;
}
void reportPicaProbe(PicaProbe& probe,std::uint64_t now){
    if(now-probe.reportTick<SYSCLOCK_ARM11)return;
    auto& p=probe.s;
    const double us=1e6/double(SYSCLOCK_ARM11),n=p.draws?double(p.draws):1.0;
    unsigned p95=0;
    if(p.draws){
        const std::uint64_t want=(std::uint64_t(p.draws)*95+99)/100;
        std::uint64_t seen=0;
        while(p95+1<p.histogram.size()&&(seen+=p.histogram[p95])<want)++p95;
    }
    const char* program=picaProbeMt?"multi-texture":"rigid";
    OSReport("Native PICA probe: program=%s draws=%lu pictures=%lu skipped=%lu us/draw mean=%.1f p95=%u max=%.0f parts prep=%.1f upload=%.1f state=%.1f draw=%.1f\n",
        program,static_cast<unsigned long>(p.draws),static_cast<unsigned long>(p.pictures),static_cast<unsigned long>(p.skipped),
        double(p.ticks)*us/n,p95,double(p.maxTicks)*us,double(p.prepTicks)*us/n,double(p.uploadTicks)*us/n,double(p.stateTicks)*us/n,double(p.drawTicks)*us/n);
    const std::uint64_t elapsed=now-probe.reportTick;
    OSReport("Native PICA probe uniforms: rows/draw=%.1f bytes/draw=%.0f bytes/s=%llu; command words/draw=%.0f; tick=%.2f us (4 in each draw)%s%s\n",
        double(p.rows)/n,16.0*double(p.rows)/n,static_cast<unsigned long long>(16*p.rows*SYSCLOCK_ARM11/elapsed),
        p.wordSamples?double(p.words)/p.wordSamples:0.0,double(probe.tickCost)*us,p.failed?"; draw refused: ":"",p.failed?gxPicaFailure():"");
    if(p.skip)OSReport("Native PICA probe: pictures skipped or cut short: %s\n",p.skip);
    p={};probe.reportTick=now;
}
}
void runPicaProbe(){
    if(!picaProbeDraws||picaProbeBroken)return;
    if(!picaProbe){
        if(!ready||!(picaProbeMt?rigidMtProgramCreated:rigidProgramCreated))return;
        // A stop of the single-texture program learned by the GPU guard: the
        // next start must not draw it again (it would stop again).
        if(!picaProbeMt&&gpuCanaryRigidSingleRefused()){
            picaProbeBroken=true;
            OSReport("Native PICA probe: off, the GPU guard learned a stop of the single-texture rigid program on this console\n");
            return;
        }
        // With the canaries off (the default) a stop in a probe draw is
        // recorded unattributed and teaches the guard nothing: a start after
        // any GPU stop runs without the probe, so a stop never repeats.
        if(gpuCanaryPreviousStartStoppedGpu()){
            picaProbeBroken=true;
            OSReport("Native PICA probe: off for this start: the start before ended on a GPU stop (gpu-hangs.txt); the next start draws it again\n");
            return;
        }
        picaProbe=buildPicaProbe();
        if(!picaProbe){picaProbeBroken=true;OSReport("Native PICA probe: off, no memory for the mesh\n");return;}
        OSReport("Native PICA probe: on, %u draws a picture, program %s, %u vertices %u indices %u bones %u lights, %u uniform rows\n",
            picaProbeDraws,picaProbeMt?"gx_rigid_mt.v.pica":"gx_rigid.v.pica",probeVertices,probeIndices,probeBones,probeLights,
            picaProbe->plan.uniformCount());
    }
    auto& probe=*picaProbe;auto& p=probe.s;
    ++p.pictures;
    // The caller holds the GPU (after the picture's sync); a loan to the
    // worker would end here (platformGpuOwner syncs on the game thread).
    if(!ready||!alphaIntervalCopySafe()||!gx::currentTargetExtent.valid()||platformGpuOwner()!=OSGetCurrentThread()){
        ++p.skipped;p.skip=!ready?"renderer not ready":"alpha interval, target or GPU owner";
        reportPicaProbe(probe,svcGetSystemTick());return;
    }
    auto& plan=probe.plan;
    const auto chosen=rigidProgramFor(plan,false,true);
    const bool mt=plan.multiTexture;
    const int uniforms=mt?rigidMtUniforms:rigidUniforms,loop=mt?rigidMtLoop:rigidLoop;
    const unsigned count=plan.uniformCount();
    const bool retained=retainedDraw::compiled&&features::on(features::Id::retainedShapes);
    const unsigned savedFade=drawFade;drawFade=255;
    auto& u=plan.uniforms;
    for(unsigned d=0;d<picaProbeDraws;++d){
        const std::uint64_t t0=svcGetSystemTick();
        // The bones of this draw, its material colour and ambient.
        const auto& pose=probe.poses[(probe.serial+d)&1];
        for(unsigned k=0;k<probeBones;++k)std::memcpy(&u[skin::row(k)],&pose[3*k],3*sizeof(u[0]));
        const unsigned m=d&1;
        u[10]=probe.ambient[m];u[93]=probe.materialColor[m];
        ++gxPicaStateSerial; // never a continuation of the draw before
        if(!platformPrepareGpuDraw()){++p.failed;break;}
        u32* buffer{};u32 size{},start{};GPUCMD_GetBuffer(&buffer,&size,&start);
        const std::uint64_t t1=svcGetSystemTick();
        const bool fresh=uniformOwner!=chosen.layout;
        const auto rowsBefore=uniformRowsWritten;
        bindProgram(chosen.program);uniformOwner=chosen.layout;
        uploadRigidUniforms(plan,uniforms,loop,count,mt,fresh);
        p.rows+=uniformRowsWritten-rowsBefore;
        const std::uint64_t t2=svcGetSystemTick();
        applyCommandState(probe.raster,probe.material[m]);
        const std::uint64_t t3=svcGetSystemTick();
        if(!drawResidentRigid(probe.vertices,probe.indices,probeIndices,mt,retained)){++p.failed;break;}
        const std::uint64_t t4=svcGetSystemTick();
        u32* after{};u32 afterSize{},end{};GPUCMD_GetBuffer(&after,&afterSize,&end);
        if(after==buffer&&end>=start){p.words+=end-start;++p.wordSamples;}
        const std::uint64_t total=t4-t0;
        p.ticks+=total;p.maxTicks=std::max(p.maxTicks,total);
        p.prepTicks+=t1-t0;p.uploadTicks+=t2-t1;p.stateTicks+=t3-t2;p.drawTicks+=t4-t3;
        ++p.histogram[std::min<std::uint64_t>(total*1000000/SYSCLOCK_ARM11,p.histogram.size()-1)];
        ++p.draws;
    }
    drawFade=savedFade;++probe.serial;
    if(p.failed)p.skip="a draw was refused (reason on the uniforms line)";
    reportPicaProbe(probe,svcGetSystemTick());
}

int gxBoundProgramKind(){
    for(unsigned n=1;n<variantPrograms.size();++n)if(boundProgram==&variantPrograms[n])return 4;
    return boundProgram==&program?0:boundProgram==&rigidProgram?1:boundProgram==&rigidMtProgram?2:boundProgram==&casterProgram?3:-1;
}
bool gxDrawMultiProjected(){return multiProjectedDraw;}
std::uint32_t gxProgramCodeHash(int kind){
    // The variants (4) are programs of the multi-texture binary: its code.
    const DVLB_s* blob=kind==0?shader:kind==1?rigidShader:kind==2||kind==4?rigidMtShader:kind==3?casterShader:nullptr;
    if(!blob||!blob->DVLP.codeData)return 0;
    // Same mixing as the guard's hash of an uploaded program (gpu_canary_ctru.cpp).
    std::uint32_t h=0x811C9DC5u;
    for(u32 i=0;i<blob->DVLP.codeSize;++i){h=(h^blob->DVLP.codeData[i])*0x9E3779B1u;h^=h>>15;}
    return h;
}
}
extern "C" void duskNativeShadowCaster(unsigned slot){dusk::native::selectGxShadowCaster(slot);}
// J3DShapePacket: the opacity of the shape it draws next (rule "fade").
extern "C" void duskNativeDrawFade(unsigned fade){dusk::native::setGxDrawFade(fade);}
