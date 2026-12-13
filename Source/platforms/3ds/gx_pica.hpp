#pragma once
#include "runtime/gx_resident_cull.hpp"
#include "runtime/gx_vertex_variant.hpp"
#include <cstdint>
#include <array>
namespace dusk::native::gx { struct RasterPlan; struct PicaMaterialPlan; struct GpuGeometryBatch; struct RigidVertexPlan; struct Texture; struct ScreenProjectors; }
namespace dusk::native {
bool submitStaticGxMesh(const gx::RasterPlan&,const gx::PicaMaterialPlan&,unsigned,const std::array<float,16>&);
bool initializeGxPica();
void destroyGxPica(); // Only after C3D_Fini / completed GPU work.
const char* gxPicaFailure();
// Containment guard only, NOT a fence. Preserve all queue completion, flush and
// cache/lifetime operations. False forbids copy/clear/rebind/reuse/presentation.
bool alphaIntervalCopySafe();
// Forget the last applied raster/TEV state (render target or external change).
void invalidatePicaCommandState();
void invalidatePicaTargetState();
#if defined(__3DS__)
bool prepareSceneScaleCopy();
bool compositeSceneScale(void* source,void* destination);
#endif
// P19: at the start of a command tape recording (screen_tape_ctru.cpp), the
// blend constant only faded draws read gets a fixed value (gx_pica.cpp).
void resetPicaBlendConstant();
// A/B switch: triangle fog as two whole-mesh passes (default) or one pair of
// draws per triangle.
void setTriangleFogMeshPass(bool enabled);
// Alpha-union draws ('LEQUAL a OR GEQUAL b' layers) whose blend makes the
// fragment order irrelevant (additive with a destination factor of one, no
// depth write): two whole-mesh passes instead of two draws per triangle.
// True only when that holds and the whole-mesh form is on.
bool picaAlphaUnionMesh(const gx::RasterPlan&);
// The same, and the rigid GPU submits may take the draw (two passes over the
// GPU-transformed mesh) instead of the CPU vertex path.
bool picaAlphaUnionGpu(const gx::RasterPlan&);
// A/B: mesh=false restores one pair of draws per triangle (and the CPU vertex
// path); gpu=false keeps the whole-mesh passes on the CPU vertex path.
void setAlphaUnionPasses(bool mesh,bool gpu);
// Profiled-frame lines: attribute/buffer re-sends saved, alpha-union draws by
// form, frame copies with filled padding. Cumulative counts.
void reportPicaSubmission();
void setPicaTextureUnitPruning(bool enabled);
void picaStateFilterStatistics(std::uint64_t& skips,std::uint64_t& applies);
void picaUniformStatistics(std::uint64_t& skipped,std::uint64_t& written);
// Command adapter supplies pretransformed PICA clip positions and fully planned
// draw state. RGB8 destination-alpha blend factors are resolved as constants.
bool submitGxCommandGeometry(const gx::RasterPlan&,const gx::PicaMaterialPlan&,const gx::GpuGeometryBatch&);
bool springFoliageCandidate(const gx::RasterPlan&,const void* vertices,unsigned indexCount);
// Renders both I4 projectors to a transient texture, then binds it to unit 0.
bool prepareGxScreenProjectors(const gx::ScreenProjectors&,const std::array<gx::Texture,2>&,std::array<float,2>&);
bool submitGxTriangleFogGeometry(const gx::RasterPlan&,const gx::PicaMaterialPlan&,const gx::RasterPlan&,const gx::PicaMaterialPlan&,const gx::GpuGeometryBatch&);
bool submitGxAdditiveTextureGeometry(const gx::RasterPlan& original,const gx::PicaMaterialPlan& base,
    const gx::RasterPlan& fog,const gx::PicaMaterialPlan* fogMaterial,const gx::PicaMaterialPlan& contribution,
    const gx::Texture& baseTexture,const gx::Texture& extraTexture,const gx::GpuGeometryBatch&,bool mesh);
bool submitGxRigidGeometry(const gx::RasterPlan&,const gx::PicaMaterialPlan&,const gx::GpuGeometryBatch&,const gx::RigidVertexPlan&);
// Triangle fog on the GPU: the multi-texture rigid draw, then the same
// geometry again as a fog overlay (the shader writes the fog factor to the
// primary alpha), with the stencil mark of the whole-mesh passes. Available
// only with the whole-mesh switch on and a stencil plane on the target.
bool picaRigidTriangleFogAvailable();
bool submitGxRigidFogGeometry(const gx::RasterPlan&,const gx::PicaMaterialPlan&,const gx::RasterPlan& fogRaster,const gx::PicaMaterialPlan& fogMaterial,
    const gx::GpuGeometryBatch&,const gx::RigidVertexPlan&,const gx::RigidVertexPlan& fogRigid);
// Levels of detail of a record's list (runtime/model_lod.hpp): index lists
// over the same vertices. `scene` is drawn only when it has fewer indices
// than the full list leaves after the off-screen cull, so a level never
// submits more than the draw would without it (and never takes a cull
// entry); `caster` is what the shadow caster replays (casters are not culled).
struct NativeRigidLevels {
    const std::uint16_t* scene{};unsigned sceneCount{};
    const std::uint16_t* caster{};unsigned casterCount{};
    const std::uint16_t* foliage{};unsigned foliageWords{}, vertexCount{};
    bool linkBody{};
};
bool submitNativeRigid(const gx::RasterPlan&,const gx::PicaMaterialPlan&,const gx::RigidVertexPlan&,const void* vertices,const std::uint16_t* indices,unsigned indexCount,unsigned caster,bool chained=false,
                       const NativeRigidLevels* levels=nullptr,bool verifyStableUniformRows=false);
// vertexOrder (perf_features.hpp): the list submitNativeRigid sends for a
// resident list under this raster plan: its ordered twin
// (gx_geometry_pica.hpp orderedResidentIndices) where the picture is free of
// the order of the triangles, else `indices`. Whoever prepares a draw apart
// (Native Link PICA, the levels of detail) asks this for the same answer.
const std::uint16_t* nativeOrderedIndices(const gx::RasterPlan&,const std::uint16_t* indices,unsigned indexCount);
// Off-screen culling of resident rigid draws (Alpha 16): submitNativeRigid
// leaves out the blocks of 64 triangles of a resident index list whose
// bounding box lies wholly outside one plane of the clip volume, under the
// draw's own position matrix and projection. Such triangles produce no
// fragment, so the picture is the same; the PICA no longer runs the vertex
// program for them (the console's cost, about 0.3 us per index in the Alpha 15
// dumps). On by default; sdmc:/3ds/DuskLight/gpu-cull-off.txt turns it off
// (set once at start). gpu-cull-refine.txt enables smaller bounds for large
// lists and whole-list tests across several matrices. reportGxCulling:
// one line per 300 pictures.
void setGxCulling(bool on,bool refine,bool spring);
void reportGxCulling();
// Rule "fade" (runtime/gx_fade.hpp): the opacity of the draws this thread
// issues or draws now (255: the original draw). The game thread sets it
// around a faded shape (duskNativeDrawFade); the thread that draws a queued
// shape sets the opacity it was issued with. reportGxFade: one line per 300
// pictures when faded draws happened.
unsigned gxDrawFade();
void setGxDrawFade(unsigned fade);
void reportGxFade();
// Multi-texture draws and indices per vertex plan kind and the program
// changes (gx_pica.cpp): one report per 300 pictures; SD file
// vertex-plans.txt records real plans for Tools/3ds/test_vertex_variants.py.
void reportVertexPlans();
// Variant vertex programs (features::Id::vertexVariants): false after a
// learned GPU hang of one (gpuCanaryVertexVariantsRefused); set at start.
void setVertexVariantsAllowed(bool allowed);
// Native PICA blocks (runtime/pica_blocks.hpp). After a request, the next
// submitNativeRigid of this thread sends its whole state and leaves its words
// in the command buffer: takePicaBlockCapture gives them (valid until the
// next PICA command) when they are one unbroken run. An alpha-union draw is
// never captured. cancel: no capture pending any more.
// `variant`: the vertex variant program the captured draw ran (0: the
// general program; only a capture that keeps the cull runs a variant).
struct PicaBlockCapture {const std::uint32_t* words{};unsigned count{};unsigned uniformBase{};bool multiTexture{};unsigned variant{};};
// `keepCull`: the captured draw keeps the resident cull (its runs end the
// words); otherwise the whole list is drawn.
void requestPicaBlockCapture(bool keepCull=false);
void cancelPicaBlockCapture();
bool takePicaBlockCapture(PicaBlockCapture& out);
// The last requested capture did not start: a texture unit the material does
// not sample held another renderer's image (never emptied by a null bind).
bool picaBlockCaptureForeignUnits();
// The last requested capture that keeps the cull drew nothing: the cull left
// the whole list out.
bool picaBlockCaptureCulledWhole();
// Copies a kept block into the command buffer (never a jump into it) and
// marks Citro3D's record of the state changed. False: nothing was sent.
bool submitPicaBlock(const std::uint32_t* words,unsigned count,bool multiTexture,const gx::RigidVertexPlan& palette,
                     const void* vertices,const std::uint16_t* indices,unsigned indexCount,unsigned caster);
// Native Link PICA (runtime/link_pica.hpp): a prepared draw of one of the
// player's shapes. The multi-texture program is bound in Citro3D (a pending
// code upload or framebuffer change is sent first through it), the prepared
// state words are copied into the command buffer and the draw's rows and
// colours written into the copy (linkpica::patchCopy), then one indexed draw
// per run of the resident cull is appended (through the GPU guard unless it
// watches nothing per draw and `parse` is off). Citro3D's record and this
// file's filters are invalidated after the words. `plan` holds the rows the
// copy gets (the cull and the shadow caster pass read them). Result: 0 drawn,
// 1 left out whole by the cull, -1 nothing sent (no room, or the context
// cannot take words it did not send), 2 the words went out but an indexed
// draw found no room after them (never expected: the room for the words and
// every draw is checked first; the shape is missing from this picture);
// `indices`: indices drawn.
namespace linkpica {struct Prepared;}
// The runs of the resident cull a prepared draw of `indices` sends under the
// rows of `plan` (the ones submitNativeRigid computes for the same shape);
// false: the whole list (no cull). Shared by submitLinkPica, its capture
// check and verify mode. Thread that draws.
bool linkPicaRuns(const void* vertices,const std::uint16_t* indices,unsigned indexCount,const gx::RigidVertexPlan& plan,
                  gx::resident_cull::Runs& runs);
// The vertex variant program today's draw of a multi-texture plan with these
// rows and light loop count runs (0: the general program; a variant while
// vertexVariants is on and the plan's key is accepted). A prepared draw is
// captured under the program today's draw runs and is drawn only under that
// one. Thread that draws.
unsigned linkPicaVariant(const gx::UniformRows& rows,unsigned lights);
// Native Link draws after which Citro3D's state was marked changed, and those
// that followed another native draw directly (its marks still set).
void linkPicaStateMarks(std::uint64_t& marked,std::uint64_t& kept,std::uint64_t& guarded);
// The indices a prepared draw sends in this picture: submitNativeRigid's
// choice for the player's shapes, levels of detail included. The full list
// after the resident cull (linkPicaRuns); with a scene level, the plain cull
// decides as today: the level's list when it has fewer indices than the
// culled full list (drawn whole, at its own index buffer word), else the
// full list's runs (the ordered ones where they are no longer). The shadow
// caster's list as today's draw remembers it, and the level counts it adds.
struct LinkPicaList {
    const std::uint16_t* indices{};unsigned count{};std::uint32_t address{};
    bool bounded{};gx::resident_cull::Runs runs{};
    const std::uint16_t* caster{};unsigned casterCount{};
    bool levels{},linkBody{};unsigned reduced{},saved{},shadowReduced{},shadowSaved{};
};
// False: a level's list has no index buffer word (the draw is left to today's path).
bool linkPicaList(const void* vertices,const std::uint16_t* indices,unsigned indexCount,std::uint32_t address,
                  const gx::RigidVertexPlan& plan,const NativeRigidLevels* levels,unsigned caster,LinkPicaList& out);
int submitLinkPica(const linkpica::Prepared& p,const std::uint32_t* words,const gx::RigidVertexPlan& plan,
                   const std::array<std::uint32_t,7>& konst,unsigned caster,bool parse,const LinkPicaList& list,unsigned& indices);
// Step 0.5 of PICA_PROTOCOL.md, "one native draw, measured" (SD switch
// pica-probe.txt = draws a picture, default 32; "N mt" uses the multi-texture
// program). Once a picture, on the game thread with the GPU owned, a prepared
// skinned mesh (300 vertices, 1002 indices, 20 bones, 4 lights) is drawn N
// times straight to the PICA through the replay's own steps: program bind,
// uploadRigidUniforms, applyCommandState, drawResidentRigid. Alpha test and
// depth test NEVER with every write mask off: the PICA runs the vertices and
// rasterizes, no pixel is written. Logs "Native PICA probe" once a second.
// Zero: off (nothing allocated, the call site tests the count).
inline unsigned picaProbeDraws{};
void setPicaProbe(unsigned draws,bool multiTexture);
void runPicaProbe();
// Original J2D code, compiled in a separate TU without libctru typedefs.
void drawJ2dPrimitiveProbe();
struct ColorCopyPlan;
// GPU-resident EFB colour capture into a copy image's resident texture.
bool gpuCaptureCopy(void* framebuffer,std::uint64_t handle,const ColorCopyPlan& plan,unsigned orient);
extern std::uint64_t gpuCaptures;
}
