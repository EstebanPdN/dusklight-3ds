#pragma once
#include "gx_vertex_transform.hpp"
#include "gx_bank_delta.hpp"
#include "gx_raster_color.hpp"
#include "gx_fog.hpp"
#include "gx_gpu_geometry.hpp"
#include "perf_features.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace dusk::native::gx {
// farLights (perf_features.hpp More::farLights). A light of the mask whose
// direction and attenuation are the same for every vertex near the camera
// within a fixed bound is summed by a 4-instruction loop of its own
// (gx_rigid_mt_parts.v.pica farLights) instead of the per-vertex loop's
// 20-26 instructions. The bound, for a vertex D <= farLightReach units from
// the eye (the light rows and the vertex are in camera space):
// - direction: the unit vector to the light from the eye instead of from the
//   vertex; the angle between them is at most asin(D / d) for a light at
//   distance d >= farLightDistance (0.0063 rad for D = 500, d = 80,000: 1.6
//   of 255 on a white light at most; 0.13 rad at D = 5,000, d = 40,000);
// - attenuation: GX's 1 / (k0 + k1 x + k2 x^2), spot off (angle terms 1, 0,
//   0), taken at x = d; it may move by at most 1/512 of itself between
//   d - farLightReach and d + farLightReach (a light that fails stays in the
//   loop).
// TP's sun and moon pass (80,000-94,000 units from the eye, STEEP at 10,000:
// k2 = 1e-13, the attenuation moves by about 1e-4 over that range); its
// room and point lights (a few thousand units) do not.
inline constexpr double farLightDistance=40000.0,farLightReach=5000.0;
// Counted by the planners (any thread, relaxed); the zone report prints them
// (game_startup.cpp `far_lights=`): lights the masks asked for, far lights
// among them, plans with one at least; with gx_pica.cpp the indices drawn
// times the far lights of each draw (each skips 16-22 instructions).
struct FarLightCounters {std::atomic<std::uint32_t> lights{},far{},plans{};std::atomic<std::uint64_t> lightIndices{};};
inline FarLightCounters farLightCounters;
// The far light's rows (direction, folded colour) for light rows n..n+3 as
// writeRigidLightRows wrote them (position xyz, colour, direction, distance
// coefficients; the angle coefficients in the w of rows n, n+2 and n+3).
// False: not a far light, the rows are left as they are.
inline bool farLightOf(const std::array<std::array<float,4>,94>& u,unsigned n,std::array<float,4>& direction,std::array<float,4>& colour){
    const auto& position=u[n];const auto& k=u[n+3];
    if(!(position[3]==1.f&&u[n+2][3]==0.f&&k[3]==0.f))return false; // spot off: angle terms (1, 0, 0)
    const double x=position[0],y=position[1],z=position[2];
    const double d=std::sqrt(x*x+y*y+z*z);
    if(!(d>=farLightDistance)||!std::isfinite(d))return false;
    auto denominator=[&](double at){return double(k[0])+double(k[1])*at+double(k[2])*at*at;};
    const double at=denominator(d),near=denominator(d-farLightReach),far=denominator(d+farLightReach);
    // Positive coefficients (the planner refused others): the denominator
    // grows with the distance, so its extremes over the range are its ends.
    if(!(near>0)||!(far>=near)||!std::isfinite(far)||(far-near)>near/512.0)return false;
    const double attenuation=1.0/at;
    direction={float(x/d),float(y/d),float(z/d),0.f};
    const auto& c=u[n+1];
    colour={float(c[0]*attenuation),float(c[1]*attenuation),float(c[2]*attenuation),0.f};
    for(float v:colour)if(!std::isfinite(v))return false;
    return true;
}
// Moves the far lights of `lights` records from row 19 behind the others (in
// their order) and returns how many; the loop keeps one light at least.
inline unsigned placeFarLights(std::array<std::array<float,4>,94>& u,unsigned lights){
    if(lights<2||lights>8)return 0;
    using Record=std::array<std::array<float,4>,4>;
    std::array<Record,8> original{},near{},far{};
    unsigned nearCount=0,farCount=0,firstFar=8;
    for(unsigned i=0;i<lights;++i){
        const unsigned n=19+4*i;
        original[i]={u[n],u[n+1],u[n+2],u[n+3]};
        std::array<float,4> direction,colour;
        if(farLightOf(u,n,direction,colour)){
            if(firstFar==8)firstFar=i;
            far[farCount++]={direction,colour,u[n+2],u[n+3]};
        }else near[nearCount++]=original[i];
    }
    if(!farCount)return 0;
    // The loop runs once at least: with every light far, the first one stays
    // in it as it was.
    if(!nearCount){
        near[nearCount++]=original[firstFar];
        std::copy(far.begin()+1,far.begin()+farCount,far.begin());--farCount;
    }
    unsigned row=19;
    for(unsigned i=0;i<nearCount;++i)for(const auto& r:near[i])u[row++]=r;
    for(unsigned i=0;i<farCount;++i)for(const auto& r:far[i])u[row++]=r;
    return farCount;
}
// Per-vertex warp of a draw whose indirect warp is on the GPU route
// (gx_indirect_gpu.hpp, planVertexWarp). The constant-offset plan gives every
// warped unit the warp's mean; the rest, what the warp map adds at each
// vertex, is sampled by the decoder as the CPU vertex route sampled it
// (gx_rigid_decode.cpp) and stored where a record keeps its second texture
// coordinate, which no unit of such a material reads (the record stays the
// 32-byte one). The shader adds it to each warped unit through coefficients
// in its rows, so the distortion again changes from vertex to vertex and
// with the map's scroll while the PICA transforms the vertices.
struct VertexWarpPlan {
    bool enabled{};
    // What the map's coordinate is generated from: GX_VA_POS or a GX_VA_TEXn.
    std::uint8_t sourceAttribute{};
    // The map's coordinate in images (texgen, post matrix and the indirect
    // scale folded in): rows on (x,y,z,1) for a position, (s,t,1,1) for a
    // texture coordinate. `projected`: the third row is the divisor of the
    // other two (a map projected from the position).
    std::array<std::array<float,4>,3> rows{};
    bool projected{};
    // The map as the vertex sampler reads it (sampleIndirectImage): one level,
    // or two blended by `blend` (the second weighs `blend`).
    struct Level {const std::uint8_t* texels{};std::uint32_t bytes{};std::uint16_t width{},height{};bool linear{};
        bool operator==(const Level&) const = default;
    };
    std::array<Level,2> levels{};
    float blend{};
    std::uint8_t format{},wrapS{},wrapT{};
    // The map's texels never change (Texture::immutablePixels): the numbers
    // sampled under this plan hold for later pictures too.
    bool constantMap{};
    // A vertex stores value[i] = recordScale * functional[i] . (sample - mean)
    // for i = 0, 1, rounded: two numbers that every warped unit's offset is a
    // combination of. The unit rows already hold 1 / recordScale.
    std::array<std::array<float,3>,2> functional{};
    std::array<float,3> mean{};
    float recordScale{};
    bool operator==(const VertexWarpPlan&) const = default;
};
// Diagnostics: vertices whose warp the pass without floats wrote
// (VertexWarpSampler::runTurns); the others took a float form.
inline std::uint64_t vertexWarpIntegerVertices{};
// A static batch drawn again under a warp it was already sampled with
// copies those warps (gx_rigid_decode.cpp, WarpStore). A/B switch (SD file
// warp-repeat-off.txt) and what it saved.
inline bool vertexWarpRepeats{true};
class StaticCompactCache;
// Read-only lookups cannot acquire an ID for a changed sampler or matrix.
// IDs are meaningful only with the geometry pool and epoch of the record.
unsigned residentWarpId(const StaticCompactCache&,const VertexWarpPlan&,bool create=false);
inline std::uint64_t warpRecords{},warpReplays{},warpReplayMisses{},warpProbes{};
inline std::uint64_t vertexWarpRepeatDraws{},vertexWarpRepeatVertices{},vertexWarpResidentVertices{};
// Why the last compact decode handed out no resident vertices (read by the
// key-miss detail): 0 it did, 1 not a static list, 2 a direct attribute,
// 3 a palette layout without a key, 4 no cache, 5 not in the cache yet (this
// draw stores it), 6 arena storage asked, 7 cache not resident, 8 a compact
// palette's later batch, 9 wide records, 10 a per-vertex warp.
inline std::uint8_t residentWhy{};
// Original rigid GX vertices: position/normal matrices, clamped spot lighting,
// identity TEX0 and linear perspective range fog executed by PICA. The shared
// 60-byte stream carries raw position.xyz/normal.z and normal.xy in UV1.
// Unsupported state falls back to the existing CPU adapter before submission.
struct RigidVertexPlan {
    std::array<std::array<float,4>,94> uniforms{};
    std::array<std::int8_t,10> matrixOffsets{};
    // Multi-texture only: uniform row of each matrix's normal 3x3 (v4.y).
    std::array<std::int8_t,10> normalOffsets{};
    unsigned matrices{};
    // Multi-texture palette overflow retry: 3 rows per matrix; the normal
    // reuses the position rows when proportional (the shader renormalizes).
    bool compactPalette{};
    unsigned paletteEnd{};
    bool indexedMatrices{};
    bool compact{};
    bool projectedTexture{};
    // Projected draws: texgen matrix of the unprojected base texture as
    // s'=a*s+b*t+c, t'=d*s+e*t+f (identity when the texgen uses none).
    std::array<float,6> baseTexgen{1,0,0,0,1,0};
    // Native static geometry: GPU-resident compact vertices to bind directly
    // instead of the per-frame arena copy (null when the arena holds them).
    const std::byte* staticVertices{};
    // Native multi-texture path (gx_rigid_mt.v.pica): GPU texgen for up to
    // three units. Unit n keeps its four rows at multiUnitRow(n) (unit 0
    // highest) and its role in a component the fog rows leave free
    // (multiRole); the palette may use every row below the lowest unit that
    // needs rows (multiRowUnits of them, counted from unit 0).
    bool multiTexture{};
    std::uint8_t multiRowUnits{3};
    // Per unit: 0 and 1 the record's first and second coordinate (role 1),
    // 2 the normal (role -1: 2x4 texgen on (normal,1), the J3D environment
    // maps; the shader scales the normal), 3 the third coordinate of a wide
    // record (role 1).
    std::array<std::uint8_t,3> unitSource{};
    // Units generated from the normal through a texture matrix chosen per
    // vertex, one per bone (pairedTexgenRows): bit n = unit n, and the same
    // by texture coordinate for the vertex decoder. Their rows act on the
    // normal after the bone's normal matrix (u[12].w = 1); pairedRows keep
    // them without the texture scale, so that every other bone the draw
    // places is checked against them (addRigidMatrix).
    std::uint8_t pairedUnits{},pairedSelectors{};
    std::array<std::uint8_t,3> pairedCoordinate{};
    std::array<std::array<std::array<float,4>,2>,3> pairedRows{};
    // The GX attributes the texture coordinates of a compact record are read
    // from. TEX0 and TEX1 unless a texgen of the material reads another one
    // (TEX2 and up): its sources then take the places in rising order
    // (buildRigidMultiVertex; the decoder follows).
    std::array<std::uint8_t,3> texcoordAttribute{GX_VA_TEX0,GX_VA_TEX1,GX_VA_TEX2};
    // The texgens read three GX coordinates: the records are
    // CompactRigidVertexMTWide, with the third coordinate in the upper half
    // of shader input v5. A unit that reads it (unitSource 3) keeps its
    // coefficients in z and w of its S1 and T1 rows, which the shader applies
    // to (second coordinate, third coordinate). Such a draw is decoded and
    // submitted every picture: its vertices never become resident, so no
    // native shape record, immediate record or shadow caster holds them
    // (those assume the 32-byte records).
    bool wideRecord{};
    std::size_t recordBytes()const{return wideRecord?sizeof(CompactRigidVertexMTWide):sizeof(CompactRigidVertexMT);}
    // The record's second coordinate holds the warp of each vertex instead
    // of a coordinate set (texcoordAttribute[1] then names no attribute).
    VertexWarpPlan vertexWarp;
    // Multi-texture: unit 0 is projected from the position (role 2): u[81..83]
    // are its S, T and Q rows on (position,1), u[84].xy the texture scales.
    bool multiProjected{};
    // Compact records store positions relative to this point (decoders set
    // it; finishCompactRigidUniforms folds it into every translation). The
    // console PICA computes with 24-bit floats: world coordinates near 40 000
    // lose half a unit per product, which shows as wobbling polygons.
    std::array<float,3> origin{};
    // The origin the rows currently carry (zero for rows freshly placed from
    // the registers): finishing a plan twice does not fold it twice.
    std::array<float,3> foldedOrigin{};
    bool normalsUnused{}; // unlit or ambient-only: zero normal rows (P19), the registers not read
    // Multi-texture: the combiner reads the lit alpha and no rasterized RGB
    // (Midna's shadow form). The light loop sums the alpha channel's lights in
    // x, y and z, which nothing reads, and the program multiplies the material
    // alpha by that clamped sum (u[17].w < 0), as GX lights an alpha. Until
    // Alpha 22 such a draw was rigid plan reject 4 (the CPU vertex route).
    bool litAlpha{};
    // A merged skin draw (runtime/gx_skin_palette.hpp): its palette entries,
    // three rows each at skin::row(k), named by the records' matrix bytes;
    // matrixOffsets are then unused. 0: the slot palette above.
    std::uint8_t skinEntries{};
    std::uint8_t skinPaletteBase{};
    // Unit 0 samples the view position through a post matrix whose last
    // row is exactly (0,0,0,1). The compact decoder
    // verifies that its GX texture selector equals the position selector.
    bool viewPositionTexgen{};
    // Fixed-point scales of the decoded compact records (native shape replay).
    float decodedNormalScale{},decodedTex0Scale{1},decodedTex1Scale{1},decodedTex2Scale{1};
    RasterColorPlan color;
    unsigned lights{};
    // Multi-texture, farLights (perf_features.hpp More::farLights): the last
    // farLights of the `lights` records are far lights (direction and folded
    // colour, read by gx_rigid_mt_parts.v.pica farLights under b1); the loop
    // (i0) runs over the lights - farLights before them. 0: as before.
    unsigned farLights{};
    unsigned projectionBase() const { return 19+4*lights; }
    // First row after the palette.
    unsigned paletteLimit() const { return multiTexture?81u+4u*(3u-multiRowUnits):93u; }
    // Projected: three projection rows, the texture scales, two base texgen rows.
    unsigned paletteBase() const { return projectionBase()+(projectedTexture?6:0); }
    unsigned uniformCount() const { return compactPalette?std::max(paletteEnd,paletteBase()):paletteBase()+6*(matrices?matrices-1:0); }
};
// The factor the decoders fold into the material alpha: the clamped ambient
// alpha of a lit alpha channel that has no lights (the planner refuses lights
// there, reject 7), or 1 when the program lights the alpha (litAlpha): its
// loop starts from the ambient alpha.
inline float foldedAmbientAlpha(const RigidVertexPlan& p){
    return (p.color.lit&2)&&!p.litAlpha?std::clamp(p.color.ambient[3],0.f,1.f):1.f;
}
// A/B switch (SD file mt-wide-palette-off.txt): off keeps the palette below
// row 81 whatever the number of texture units, as before 2026-11-14.
inline bool multiTextureWidePalette{true};
// A/B switch (SD file mt-normal-texgen-off.txt): off refuses units generated
// from the normal (reject 15, the CPU vertex route), as before 2026-11-16.
inline bool multiTextureNormalTexgen{true};
// A/B switch: constant-fog-ramp-off.txt keeps the original fog planner gates.
inline bool rigidConstantFogRamp{true};
inline std::uint64_t gxRigidConstantFogRampPlans{};
// A/B switch (SD file mt-single-attribute.txt, '0'): off refuses vertex
// formats with one attribute in decodeCompactRigidBatchMT (compact reject 58,
// the CPU vertex route), as before 2026-11-16.
inline bool gxCompactSingleAttribute{true};
// Diagnostics: one-attribute formats decoded (accepted by the switch above).
inline std::uint64_t gxCompactSingleAttributeDecodes{};
// Multi-texture uniform layout (gx_rigid_mt.v.pica).
constexpr unsigned multiUnitRow(unsigned unit){return 89-4*unit;}
inline float& multiRole(RigidVertexPlan& p,unsigned unit){return unit==0?p.uniforms[13][2]:unit==1?p.uniforms[13][3]:p.uniforms[18][3];}
inline float multiRole(const RigidVertexPlan& p,unsigned unit){return unit==0?p.uniforms[13][2]:unit==1?p.uniforms[13][3]:p.uniforms[18][3];}
inline constexpr float viewPositionRole=3.f;
// GX clip-disabled draws: the shader keeps clip z inside [-w,0].
inline void setMultiDepthClamp(RigidVertexPlan& p){p.uniforms[10][3]=1;}
// Diagnostics: first failing condition of planRigidMultiVertex (see game_startup).
inline std::array<std::uint32_t,64> gxRigidPlanRejects{};
// The reject counts the profiled-frame report has cleared so far, of the plans
// and of the compact decoders (the automatic test's zone reports add the
// current ones).
inline std::array<std::uint64_t,64> gxRigidPlanRejectsCleared{},gxCompactDecodeRejectsCleared{};
// Diagnostics: compact multi-texture decode failures (0-7 general, 8+slot*8+type unsupported field).
inline std::array<std::uint32_t,64> gxCompactDecodeRejects{};
// Diagnostics: accepted multi-texture plans with a unit generated from the
// normal (role -1); before 2026-11-16 these were rigid plan reject 15.
inline std::uint32_t gxRigidNormalTexgenPlans{};
// Diagnostics: accepted plans that light the alpha (RigidVertexPlan::litAlpha)
// and the alpha channel of the last lit-alpha draw refused (reject 4 with the
// switch off, 62 and 63 for a diffuse or attenuation function the program does
// not have): with the raster pass the drawing side prints beside it
// (gx_command_draw.cpp reportLitAlpha), the log names the material.
inline std::uint64_t gxRigidLitAlphaPlans{};
struct RefusedLitAlpha {
    std::uint32_t code{},alphaControl{},colorControl{};
    std::uint8_t mask{},diffuse{},attenuation{},vertex{},ambientVertex{},units{};
    float ambient{},material{};
};
inline RefusedLitAlpha gxRigidLastRefusedLitAlpha{};
// Diagnostics: the last texgen refused with reject 10, 15 or 16 (XF
// 0x1040+n and 0x1050+n words), to name the forms still left on the CPU.
struct RefusedTexgen {std::uint32_t gen{},post{},code{};};
inline RefusedTexgen gxRigidLastRefusedTexgen{};
// Diagnostics: the last draw refused for reading more GX coordinates than a
// record carries (reject 61): which TEXn (bit n), the texgen words of its
// units and what its lighting reads, to choose how to carry them.
struct RefusedSources {
    std::uint8_t mask{},units{},vertexColor{},ambientVertex{},lit{},required{},lightMask{},fog{};
    std::array<std::uint32_t,3> gen{};
};
inline RefusedSources gxRigidLastRefusedSources{};
// Diagnostics: the fog of the last draw refused with reject 20 (a fog the
// multi-texture shader cannot make: not linear and no unit free for the ramp,
// orthographic, or coefficients out of range).
struct RefusedFog {
    unsigned function{},units{};int fogUnit{};float a{},b{},c{};
    std::uint8_t orthographic{},vertexColor{},lit{},set{};
};
inline RefusedFog gxRigidLastRefusedFog{};
struct RefusedRigidUniform {
    unsigned row{},component{};
    float value{};
    std::array<std::uint32_t,5> fogWords{}; // BP e8, ee, ef, f0, f1
};
inline RefusedRigidUniform gxRigidLastRefusedUniform{};
// Environment maps on skinned models. J3D loads, beside the position matrix
// of each bone of a batch, a texture matrix made from that bone's matrix, and
// every vertex selects it (texture matrix selector = position selector + 30).
// GX then computes  uv = post . texture matrix[bone] . (normal,1).
// When texture matrix[bone] = E . normal matrix[bone] with one E for the
// draw, that is  uv = post . E . (normal matrix[bone] . normal, 1): the
// shader already forms that normal for lighting, so the unit needs only the
// rows post . E, the same for every bone. pairedTexgenRows gives those rows
// from one bone; addRigidMatrix compares every other bone the draw places
// (a batch whose bones disagree, a non-uniform scale for instance, stays on
// the CPU vertex route). SD switch mt-paired-texgen-off.txt. Until Alpha 8
// every such draw took the CPU route (plan reject 2): 84 draws a picture and
// 172 ms in a Lakebed Temple room (console zone 32 of seed 54737253).
inline bool multiTexturePairedTexgen{true};
// A material whose texgens read three GX coordinates (a lit room floor with
// two layers and a third set for its shading map: Kakariko's cellar,
// R_SP209 r7, 2,080 vertices) gets wide records (RigidVertexPlan::wideRecord)
// instead of plan reject 61 and the CPU vertex route, which took 38 ms of a
// 65 ms picture there. SD switch mt-third-coordinate-off.txt.
inline bool multiTextureThirdCoordinate{true};
inline std::uint64_t gxWideRecordPlans{};
inline std::uint64_t gxPairedTexgenPlans{},gxPairedTexgenRefusals{};
// False when a word is missing or not finite, the post matrix normalises or
// a non-copied texture matrix needs a normal matrix with no usable inverse.
inline bool pairedTexgenRows(const CommandRegisters& r,unsigned coordinate,unsigned index,std::array<std::array<float,4>,2>& rows){
    if(index>27||index%3||coordinate>7||!r.xfValid[0x1050+coordinate])return false;
    auto word=[&](unsigned at,double& value){
        if(!r.xfValid[at])return false;
        const float f=std::bit_cast<float>(r.xf[at]);
        if(!std::isfinite(f)||std::abs(f)>1e6f)return false;
        value=f;return true;
    };
    double t[2][4];
    for(unsigned row=0;row<2;++row)for(unsigned k=0;k<4;++k)if(!word(4*(index+30)+4*row+k,t[row][k]))return false;
    const auto post=r.xf[0x1050+coordinate];const unsigned postRow=post&63;
    if((post&0x100)||(postRow!=61&&(postRow>57||postRow%3)))return false;
    double n[3][3];
    for(unsigned row=0;row<3;++row)for(unsigned k=0;k<3;++k)if(!word(0x400+3*index+3*row+k,n[row][k]))return false;
    // J3D can load the same normal matrix into the texture slot. In that
    // case the texture reads x and y of the transformed normal directly,
    // even when an animation makes the normal matrix singular.
    const bool copied=std::equal(t[0],t[0]+3,n[0]) && std::equal(t[1],t[1]+3,n[1]);
    if(copied){
        t[0][0]=1;t[0][1]=t[0][2]=0;
        t[1][1]=1;t[1][0]=t[1][2]=0;
    }
    if(postRow!=61){
        // uv = P.(s',t',1,1), as for the texgens with one matrix.
        double composed[2][4];
        for(unsigned row=0;row<2;++row){
            double pr[4];
            for(unsigned k=0;k<4;++k)if(!word(0x500+4*(postRow+row)+k,pr[k]))return false;
            for(unsigned k=0;k<4;++k)composed[row][k]=pr[0]*t[0][k]+pr[1]*t[1][k];
            composed[row][3]+=pr[2]+pr[3];
        }
        for(unsigned row=0;row<2;++row)for(unsigned k=0;k<4;++k)t[row][k]=composed[row][k];
    }
    if(copied){
        for(unsigned row=0;row<2;++row)std::copy_n(t[row],4,rows[row].begin());
        return true;
    }
    const double c00=n[1][1]*n[2][2]-n[1][2]*n[2][1],c01=n[1][2]*n[2][0]-n[1][0]*n[2][2],c02=n[1][0]*n[2][1]-n[1][1]*n[2][0];
    const double det=n[0][0]*c00+n[0][1]*c01+n[0][2]*c02;
    if(!(std::abs(det)>1e-12))return false;
    const double inverse[3][3]{
        {c00/det,(n[0][2]*n[2][1]-n[0][1]*n[2][2])/det,(n[0][1]*n[1][2]-n[0][2]*n[1][1])/det},
        {c01/det,(n[0][0]*n[2][2]-n[0][2]*n[2][0])/det,(n[0][2]*n[1][0]-n[0][0]*n[1][2])/det},
        {c02/det,(n[0][1]*n[2][0]-n[0][0]*n[2][1])/det,(n[0][0]*n[1][1]-n[0][1]*n[1][0])/det}};
    for(unsigned row=0;row<2;++row){
        for(unsigned k=0;k<3;++k)rows[row][k]=float(t[row][0]*inverse[0][k]+t[row][1]*inverse[1][k]+t[row][2]*inverse[2][k]);
        rows[row][3]=float(t[row][3]);
    }
    return true;
}
// The bone at position selector `index` gives the rows the plan holds.
inline bool pairedTexgenHolds(const CommandRegisters& r,unsigned index,const RigidVertexPlan& p){
    for(unsigned unit=0;unit<3;++unit)if(p.pairedUnits&(1u<<unit)){
        std::array<std::array<float,4>,2> rows;
        if(!pairedTexgenRows(r,p.pairedCoordinate[unit],index,rows))return false;
        for(unsigned row=0;row<2;++row)for(unsigned k=0;k<4;++k){
            const float want=p.pairedRows[unit][row][k];
            if(!(std::abs(rows[row][k]-want)<=1e-3f+2e-3f*std::abs(want)))return false;
        }
    }
    return true;
}
template<bool checkPairedTexgen>
inline bool placeRigidMatrix(const CommandRegisters& r,unsigned index,RigidVertexPlan& p){
    if(index>27||index%3)return false;
    if(p.matrixOffsets[index/3]>=0)return true;
    if(p.matrices>=10)return false;
    if(checkPairedTexgen&&p.pairedUnits&&!pairedTexgenHolds(r,index,p)){++gxPairedTexgenRefusals;return false;}
    // A paired texgen reads the normal rows whatever the lighting does.
    const bool normalsUnused=p.normalsUnused&&!p.pairedUnits;
    if(registerMask(r.xfValid,4*index,12)!=0xfff)return false;
    if(!normalsUnused&&registerMask(r.xfValid,0x400+3*index,9)!=0x1ff)return false;
    std::array<std::array<float,4>,6> values{};
    for(unsigned row=0;row<3;++row){
        // GX stores IEEE-754 binary32. In magnitude order the finite limit
        // precedes infinities and NaNs, so each word needs one integer test.
        constexpr u32 limit=std::bit_cast<u32>(1e8f);
        for(unsigned c=0;c<4;++c){
            const auto at=4*index+4*row+c;
            if((r.xf[at]&0x7fffffffu)>limit)return false;
            values[row][c]=std::bit_cast<float>(r.xf[at]);
        }
        // P19 (I-HUD-16): a draw that reads no normal (unlit or lit by its
        // ambient alone: one dummy light of colour zero, u[12].w = 0) gets
        // zero normal rows, not the normal matrix memory. Nothing it computes
        // from them reaches an output, but the rows are sent: a 2D pane never
        // loads a normal matrix, so they carried whatever the 3D scene left
        // in the slot, outside the retained screens' fingerprint and bank key
        // (gx::screenBankKey leaves the matrix memory out), and a replay sent
        // other uniform words than a fresh draw (screen-tape verify, console:
        // register 0x2c1, uniform row 3).
        if(normalsUnused){values[3+row]={};continue;}
        for(unsigned c=0;c<3;++c){const auto at=0x400+3*index+3*row+c;
            if((r.xf[at]&0x7fffffffu)>limit)return false;
            values[3+row][c]=std::bit_cast<float>(r.xf[at]);}
    }
    if(p.compactPalette&&p.matrices){
        // Normal 3x3 == k * position 3x3 (k > 0) gives the same unit normal
        // (not the same normal: a paired texgen keeps its own rows).
        bool shared=normalsUnused;
        if(p.pairedUnits){
            // The shader uses dp3 for both lighting and the raw normal fed
            // to the texgen. Translation in the position rows is ignored.
            shared=true;
            for(unsigned row=0;row<3;++row)
                shared &= std::equal(values[row].begin(),values[row].begin()+3,values[3+row].begin());
        }
        if(!shared&&!p.pairedUnits){
            float num=0,den=0;
            for(unsigned row=0;row<3;++row)for(unsigned c=0;c<3;++c){num+=values[3+row][c]*values[row][c];den+=values[row][c]*values[row][c];}
            if(den>0&&num>0){
                const float k=num/den;float error=0,size=0;
                for(unsigned row=0;row<3;++row)for(unsigned c=0;c<3;++c){
                    const float d=values[3+row][c]-k*values[row][c];error+=d*d;size+=values[3+row][c]*values[3+row][c];}
                shared=error<=size*1e-8f;
            }
        }
        const unsigned base=std::max(p.paletteEnd,p.paletteBase()),rows=shared?3:6;
        if(base+rows>p.paletteLimit())return false;
        for(unsigned row=0;row<rows;++row)p.uniforms[base+row]=values[row];
        p.matrixOffsets[index/3]=std::int8_t(base);p.normalOffsets[index/3]=std::int8_t(shared?base:base+3);
        p.paletteEnd=base+rows;++p.matrices;return true;
    }
    const unsigned base=p.matrices?p.paletteBase()+6*(p.matrices-1):0;
    if(base+6>(p.multiTexture?p.paletteLimit():unsigned(p.uniforms.size())))return false;
    for(unsigned row=0;row<6;++row)p.uniforms[base+row]=values[row];
    p.matrixOffsets[index/3]=base;p.normalOffsets[index/3]=std::int8_t(base+3);++p.matrices;return true;
}
inline bool addRigidMatrix(const CommandRegisters& r,unsigned index,RigidVertexPlan& p){
    return placeRigidMatrix<true>(r,index,p);
}
// Restart a multi-texture palette in compact form, keeping the first matrix
// (rows 0..5) that the plan placed.
inline void restartCompactPalette(RigidVertexPlan& p){
    for(unsigned m=0;m<10;++m)if(p.matrixOffsets[m]>0){p.matrixOffsets[m]=-1;p.normalOffsets[m]=-1;}
    p.matrices=0;for(auto offset:p.matrixOffsets)if(offset==0)p.matrices=1;
    p.compactPalette=true;p.paletteEnd=p.paletteBase();
}
inline bool planRigidVertex(const CommandRegisters& r,const DecodedVertex& first,
    const VertexTransformPlan& transform,const RasterColorPlan& color,
    const VertexFogPlan& fog,bool primaryAlpha,unsigned logicalWidth,RigidVertexPlan& out,bool projectedTexture=false){
    out={};
    constexpr unsigned needed=(1u<<GX_VA_POS)|(1u<<GX_VA_NRM)|(1u<<GX_VA_TEX0);
    // First failing condition of a projected draw (codes 32-39): these have no
    // multi-texture route to fall back to and stay on the CPU vertex path.
    auto reject=[&](unsigned code){if(projectedTexture)++gxRigidPlanRejects[code];return false;};
    if((first.present&needed)!=needed||(first.present&2)||first.normalCount<1)return reject(32);
    if(!(color.required&1)||!(color.lit&1))return reject(33);
    if((color.ambientVertex&2)||color.channels[1].mask)return reject(34);
    if(color.channels[0].diffuse!=2||color.channels[0].attenuation!=1)return reject(35);
    if(!color.channels[0].mask)return reject(36);
    if(transform.coordinateMask()!=(projectedTexture?3:1)||transform.projectiveMask()!=(projectedTexture?2:0)||!r.matrixIndexValid[0])return reject(37);
    if(!r.xfValid[0x1040]||!r.xfValid[0x1050])return reject(38);
    const auto gen=r.xf[0x1040],post=r.xf[0x1050];
    // The base texture's texgen matrix is carried only by the projected form.
    const unsigned baseMatrix=(r.matrixIndex[0]>>6)&63;
    if(((gen>>4)&7)||((gen>>7)&31)!=5||(gen&2)||(post&0x13f)!=61||
       (baseMatrix!=60&&(!projectedTexture||baseMatrix>57||baseMatrix%3)))return reject(38);
    const unsigned position=first.present&1?first.matrix[0]:r.matrixIndex[0]&63;
    if(position>27||position%3)return reject(38);
    if(fog.enabled&&(fog.function!=2||fog.orthographic||fog.a<0||fog.b<=1))return reject(38);
    // Build in place (out was zeroed above): one 1.5 KiB uniform block per
    // draw instead of zeroing and copying a second one. Failure clears out.
    struct FailureReset {RigidVertexPlan& plan;bool keep=false;~FailureReset(){if(!keep)plan={};}} reset{out};
    auto& p=out;p.color=color;p.indexedMatrices=first.present&1;p.projectedTexture=projectedTexture;p.matrixOffsets.fill(-1);p.normalOffsets.fill(-1);
    if(!addRigidMatrix(r,position,p))return false;
    auto& u=p.uniforms;
    const auto& projection=transform.clipProjection();
    for(unsigned row=0;row<4;++row)for(unsigned c=0;c<4;++c)u[6+row][c]=projection[row*4+c];
    u[10]=color.ambient;
    // RGB ambient can come from the same original color attribute as material
    // RGB/alpha. Keep these sources independent until the light sum is clamped.
    u[93]=color.material;
    u[11]={float(fog.a),float(fog.b),float(fog.c),0};
    u[12]={float(fog.enabled),float(fog.rangeEnabled),float(primaryAlpha),0};
    if(fog.rangeEnabled){
        u[13]={float(-double(logicalWidth)/fog.viewportWidth),float((logicalWidth-2*fog.rangeCenter)/fog.viewportWidth),0,0};
        for(unsigned i=0;i<5;++i)u[14+i]={float(fog.rangeK[2*i]),float(fog.rangeK[2*i+1]),float(fog.rangeK[std::min(2*i+2,9u)]),0};
    }
    for(unsigned i=0;i<8;++i)if(color.channels[0].mask&(1u<<i)){
        const auto& l=color.lights[i];const unsigned n=19+4*p.lights++;
        // Prove the spot denominator is positive for every finite distance.
        if(l.distance[0]<=0||l.distance[1]<0||l.distance[2]<0)return false;
        // Pack the three spot coefficients into otherwise unused vector w.
        for(unsigned c=0;c<3;++c){u[n][c]=l.position[c];u[n+2][c]=l.direction[c];u[n+3][c]=l.distance[c];}
        u[n][3]=l.cosine[0];u[n+2][3]=l.cosine[1];u[n+3][3]=l.cosine[2];
        u[n+1]=l.color;
    }
    u[14][3]=float(color.vertex&1);
    u[17][3]=float(color.ambientVertex&1);
    if(projectedTexture){
        // The original background uses TEX0 unchanged and TEX1 generated from
        // original position by one 3x4 matrix, with an identity post transform.
        // PICA texture0 is the projected binding after material routing.
        if(first.present&(1u<<GX_VA_TEX1MTXIDX))return reject(39);
        if(!r.xfValid[0x1041]||!r.xfValid[0x1051])return reject(39);
        const auto gen1=r.xf[0x1041],post1=r.xf[0x1051];
        const unsigned selected=(r.matrixIndex[0]>>12)&63,base=p.projectionBase();
        if(((gen1>>4)&7)||((gen1>>7)&31)||!(gen1&2)||(post1&0x13f)!=61||selected>=60||selected%3||base+6>93)return reject(39);
        if(baseMatrix!=60){
            std::array<float,8> m;
            for(unsigned k=0;k<8;++k){
                const unsigned at=4*baseMatrix+k;if(!r.xfValid[at])return reject(39);
                m[k]=std::bit_cast<float>(r.xf[at]);if(!std::isfinite(m[k])||std::abs(m[k])>1e6f)return reject(39);
            }
            p.baseTexgen={m[0],m[1],m[2]+m[3],m[4],m[5],m[6]+m[7]};
        }
        for(unsigned row=0;row<3;++row)for(unsigned c=0;c<4;++c){
            const unsigned at=4*selected+4*row+c;if(!r.xfValid[at])return false;
            u[base+row][c]=std::bit_cast<float>(r.xf[at]);
        }
        u[18][3]=float(base);
    }
    // Only this contiguous prefix and the separate material uniform can be
    // uploaded. Unused light/palette slots stay zero and are never consumed;
    // later palette additions validate their own six rows in addRigidMatrix.
    for(unsigned row=0;row<p.uniformCount();++row)
        for(float value:u[row])if(!std::isfinite(value)||std::abs(value)>1e8f)return false;
    for(float value:u[93])if(!std::isfinite(value)||std::abs(value)>1e8f)return false;
    reset.keep=true;return true;
}
// The texgen part of planVertexTransform (gx_vertex_transform.cpp) for the
// native shape replay, which takes the clip projection from a cache instead
// of building a 2.7 KB transform plan per shape: the same conditions on the
// requested coordinates (count, form, source row, post matrix) and the same
// projective mask. Tools/3ds/test_gx_rigid_texgen.py compares the two over
// a sweep of register words.
inline bool replayTexgenMask(const CommandRegisters& r,std::uint8_t requested,std::uint8_t& projective){
    projective=0;
    if(requested){
        if(!r.xfValid[0x103f])return false;
        const auto count=r.xf[0x103f];if(count>8||(unsigned(requested)>>count))return false;
    }
    for(unsigned i=0;i<8;++i)if(requested&(1u<<i)){
        if(!r.xfValid[0x1040+i]||!r.xfValid[0x1050+i])return false;
        const auto config=r.xf[0x1040+i],post=r.xf[0x1050+i];
        const unsigned type=(config>>4)&7,row=(config>>7)&31,postRow=post&63;
        bool projection=(config>>1)&1;
        if(type==2||type==3)projection=false;
        else if(type!=0||row>12)return false;
        if(postRow!=61&&(postRow>57||postRow%3))return false;
        if(projection)projective|=std::uint8_t(1u<<i);
    }
    return true;
}
inline bool writeRigidLightRows(RigidVertexPlan& p,const RasterColorPlan& color,bool litAlpha,bool unlit,bool noNormals){
    const auto& channel=color.channels[litAlpha?1:0];
    auto& u=p.uniforms;
    p.lights=0;p.farLights=0;
    bool allQuadratic=true;
    if(noNormals){
        if(unlit)u[10]={1,1,1,1};
        const unsigned n=19+4*p.lights++;
        u[n]={0,0,0,0};u[n+1]={0,0,0,0};u[n+2]={0,0,0,0};u[n+3]={1,0,0,0};
    }else for(unsigned i=0;i<8;++i)if(channel.mask&(1u<<i)){
        const auto& l=color.lights[i];const unsigned n=19+4*p.lights++;
        auto distance=l.distance;auto cosine=l.cosine;
        // All-zero distance coefficients: GX divides by zero and the light is
        // not attenuated (see evaluateRasterColor). With a constant positive
        // angle term that is exactly a factor of one.
        if(distance[0]==0&&distance[1]==0&&distance[2]==0&&cosine[0]>0&&cosine[1]==0&&cosine[2]==0){distance={1,0,0};cosine={1,0,0};}
        if(distance[0]<=0||distance[1]<0||distance[2]<0)return false;
        for(unsigned c=0;c<3;++c){u[n][c]=l.position[c];u[n+2][c]=l.direction[c];u[n+3][c]=distance[c];}
        u[n][3]=cosine[0];u[n+2][3]=cosine[1];u[n+3][3]=cosine[2];
        u[n+1]=litAlpha?std::array{l.color[3],l.color[3],l.color[3],l.color[3]}:l.color;
        // The multi-texture shader reads only RGB from this light colour.
        // Mark lights whose angular term is one and whose distance term
        // depends only on squared distance. Keep the quadratic coefficient.
        const bool quadratic=cosine[0]==1&&cosine[1]==0&&cosine[2]==0&&distance[1]==0;
        u[n+1][3]=quadratic?-1.f:0.f;
        allQuadratic&=quadratic;
    }
    if(!noNormals&&features::on(features::More::farLights)){
        p.farLights=placeFarLights(u,p.lights);
        farLightCounters.lights.fetch_add(p.lights,std::memory_order_relaxed);
        if(p.farLights){farLightCounters.far.fetch_add(p.farLights,std::memory_order_relaxed);farLightCounters.plans.fetch_add(1,std::memory_order_relaxed);}
    }
    // u[20].w never contributes to colour. Tag only after far lights
    // have moved, so the first row still belongs to the near loop.
    // A mixed group keeps the individual -1 / 0 flags on every light.
    if(noNormals)u[20][3]=2.f;
    else if(allQuadratic&&p.lights)u[20][3]=1.f;
    return true;
}
// Body of planRigidMultiVertex (below). The clip projection and the mask of
// projected coordinates come from a VertexTransformPlan, or on the native
// shape replay from cached results of the same computation. `out` must hold
// a fresh plan's values in every field but `uniforms` and `color`, with rows
// 6-18 and 81-93 zero: the body writes every other row it reads or checks
// (0-5 through addRigidMatrix, the light records from 19, the unit rows), so
// rows it does not write are never read, checked or uploaded before the
// palette placement writes them (see prepareRigidMultiReuse).
inline bool buildRigidMultiVertex(const CommandRegisters& r,const DecodedVertex& first,
    std::uint8_t projectiveMask,const std::array<float,16>& projection,const RasterColorPlan& color,const VertexFogPlan& fog,bool primaryAlpha,
    unsigned logicalWidth,const PicaMaterialPlan& material,unsigned textureUnits,
    const std::array<std::array<float,2>,3>& scales,int fogUnit,RigidVertexPlan& out,bool allowProjected){
    // First failing condition per rejected draw (sparse-frame diagnostics).
    auto reject=[](unsigned code){++gxRigidPlanRejects[code];return false;};
    // Unlit draws (2D/UI, emissive meshes) use ambient 1 and a zero-color dummy
    // light: the PICA light loop cannot run zero iterations.
    // Lighting that only feeds an RGB the material never reads (and leaves
    // alpha unlit) is the same as no lighting: any RGB may be output.
    const bool unlit=!color.lit||(!(color.required&1)&&!(color.lit&2));
    // Lit alpha read alone (RigidVertexPlan::litAlpha): the loop lights the
    // alpha channel instead of the RGB one. Off, reject 4 as before Alpha 22.
    const bool litAlpha=!unlit&&!(color.required&1)&&features::on(features::Id::litAlpha);
    const auto& channel=color.channels[litAlpha?1:0];
    // Lit by ambient only: lighting is on but no light is in the channel mask
    // (dark-world scenery). The light sum is zero, so normals and the diffuse
    // and attenuation functions cannot matter; one zero-colour light keeps the
    // shader loop legal, exactly as for unlit draws.
    const bool ambientOnly=!unlit&&!channel.mask;
    const bool noNormals=unlit||ambientOnly;
    const unsigned needed=(1u<<GX_VA_POS)|(noNormals?0u:(1u<<GX_VA_NRM));
    if(textureUnits>3)return reject(0);
    if((first.present&needed)!=needed)return reject(1);
    if(!noNormals&&first.normalCount<1)return reject(3);
    // Unlit draws whose TEV ignores rasterized RGB (effects, billboards) may
    // output any RGB; only lit draws need the channel-0 colour itself.
    auto refuseLitAlpha=[&](unsigned code){
        gxRigidLastRefusedLitAlpha={code,r.xfValid[0x1010]?r.xf[0x1010]:~0u,r.xfValid[0x100e]?r.xf[0x100e]:~0u,
            color.channels[1].mask,color.channels[1].diffuse,color.channels[1].attenuation,color.vertex,color.ambientVertex,
            std::uint8_t(textureUnits),color.ambient[3],color.material[3]};
        return reject(code);
    };
    if(!(color.required&1)&&!unlit&&!litAlpha)return refuseLitAlpha(4);
    if(!unlit&&!litAlpha&&!(color.lit&1))return reject(5);
    if(!unlit&&(color.ambientVertex&2))return reject(6);
    if(color.channels[1].mask&&!litAlpha)return reject(7);
    // The program's loop: clamped diffuse, spot attenuation (as for RGB).
    if(!noNormals&&channel.diffuse!=2)return litAlpha?refuseLitAlpha(62):reject(8);
    if(!noNormals&&channel.attenuation!=1)return litAlpha?refuseLitAlpha(63):reject(9);
    // One texture projected from the position is planned, on unit 0 (where
    // routeProjectiveTexture puts it); the shader divides it per vertex.
    const bool projected=material.projectiveTexture0;
    if(projected){
        if(!allowProjected||!textureUnits||material.textures[0].coordinate>7||
           projectiveMask!=(1u<<material.textures[0].coordinate))return reject(11);
    }else if(projectiveMask)return reject(11);
    if(!r.matrixIndexValid[0])return reject(12);
    if(fogUnit>=0&&(fogUnit!=int(textureUnits)||fogUnit>2))return reject(13);
    struct Gen {std::array<std::array<float,4>,2> rows{};std::uint8_t source{};bool paired{};}; // source: 0 and 1 the record's coordinates, 2 normal
    std::array<Gen,3> gens{};
    std::uint8_t pairedUnits=0,pairedSelectors=0;
    bool viewPositionTexgen=false;
    // Which GX coordinates the texgens read (bit n: TEXn). A record carries
    // two: TEX0 and TEX1 in their places, as always; a material that reads
    // TEX2 or beyond gets its own two in rising order (until Alpha 8 such a
    // draw was plan reject 16, then the CPU vertex route: one room mesh of
    // 2,080 vertices cost 38 ms of a picture).
    std::uint8_t texcoordMask=0;
    for(unsigned u=0;u<textureUnits;++u){
        if(u==0&&material.projectiveTexture0)continue;
        const unsigned c=material.textures[u].coordinate;
        if(c>7||!r.xfValid[0x1040+c])continue; // refused in the loop below
        const auto gen=r.xf[0x1040+c];const unsigned source=(gen>>7)&31;
        if(!(gen&4)&&source>=5&&source<=12)texcoordMask|=std::uint8_t(1u<<(source-5));
    }
    std::array<std::uint8_t,3> texcoordAttribute{GX_VA_TEX0,GX_VA_TEX1,GX_VA_TEX2};
    bool wideRecord=false;
    if(texcoordMask&~3u){
        if(unsigned(__builtin_popcount(texcoordMask))>(multiTextureThirdCoordinate?3u:2u)){
            auto& d=gxRigidLastRefusedSources;d={};
            d.mask=texcoordMask;d.units=std::uint8_t(textureUnits);d.vertexColor=std::uint8_t(color.vertex);
            d.ambientVertex=std::uint8_t(color.ambientVertex);d.lit=std::uint8_t(color.lit);d.required=std::uint8_t(color.required);
            d.lightMask=std::uint8_t(color.channels[0].mask);d.fog=fog.enabled;
            for(unsigned u=0;u<textureUnits;++u){
                const unsigned c=material.textures[u].coordinate;
                if(c<=7&&r.xfValid[0x1040+c])d.gen[u]=r.xf[0x1040+c];
            }
            return reject(61);
        }
        unsigned placed=0;
        for(unsigned t=0;t<8;++t)if(texcoordMask&(1u<<t))texcoordAttribute[placed++]=std::uint8_t(GX_VA_TEX0+t);
        // One source: the other place takes a coordinate no texgen reads.
        if(placed==1)texcoordAttribute[1]=std::uint8_t(texcoordAttribute[0]==GX_VA_TEX7?int(GX_VA_TEX6):texcoordAttribute[0]+1);
        wideRecord=placed==3;
    }
    std::array<std::array<float,4>,3> projectedRows{};
    for(unsigned u=0;u<textureUnits;++u){
        const unsigned c=material.textures[u].coordinate;
        if(c>7||!r.xfValid[0x1040+c]||!r.xfValid[0x1050+c])return reject(27);
        const auto gen=r.xf[0x1040+c],post=r.xf[0x1050+c];
        const unsigned source=(gen>>7)&31;
        if(u==0&&projected&&(first.present&1)&&
           (first.present&(1u<<(GX_VA_TEX0MTXIDX+c)))&&
           first.matrix[1+c]==first.matrix[0]&&!((gen>>4)&7)&&(gen&2)&&source==0){
            // The projector's homogeneous divisor is identically one. Its
            // first matrix already lives in the position palette.
            const unsigned postRow=post&63;
            if((post&0x100)||postRow>57||postRow%3)return reject(2);
            const unsigned at=0x500+4*postRow;
            for(unsigned k=0;k<12;++k){
                if(!r.xfValid[at+k])return reject(2);
                const float value=std::bit_cast<float>(r.xf[at+k]);
                if(!std::isfinite(value)||std::abs(value)>1e6f)return reject(2);
                if(k<8)gens[u].rows[k/4][k%4]=value;
                else if(value!=float(k==11))return reject(2);
            }
            viewPositionTexgen=true;
            pairedSelectors|=std::uint8_t(1u<<c);
            continue;
        }
        // A per-vertex texture matrix selector is refused only for a
        // coordinate the material reads; formats often carry unused ones.
        // One kind stays: the 2x4 texgen from the normal whose selector
        // follows the position selector (pairedTexgenRows); the decoder
        // checks the selectors of every vertex.
        if(first.present&(1u<<(GX_VA_TEX0MTXIDX+c))){
            const bool paired=multiTexturePairedTexgen&&multiTextureNormalTexgen&&(first.present&1)&&!(u==0&&projected)&&
                !((gen>>4)&7)&&!(gen&2)&&(gen&4)&&source==1&&first.matrix[1+c]==first.matrix[0]+30&&
                (first.present&(1u<<GX_VA_NRM))&&first.normalCount>=1;
            if(!paired||!pairedTexgenRows(r,c,first.matrix[0],gens[u].rows))return reject(2);
            gens[u].source=2;gens[u].paired=true;
            pairedUnits|=std::uint8_t(1u<<u);pairedSelectors|=std::uint8_t(1u<<c);
            continue;
        }
        if((gen>>4)&7)return reject(14);
        if(u==0&&projected){
            // Regular 3x4 texgen from the position (matrix or none), then an
            // optional post matrix without normalisation: as transformVertex,
            // composed into three rows on (position,1).
            // The refused texgen goes to the report (which source a projected
            // unit that is not made from the position reads).
            if(!(gen&2)||source!=0){gxRigidLastRefusedTexgen={gen,post,16};return reject(16);}
            const unsigned postRow=post&63;
            if((post&0x100)||(postRow!=61&&(postRow>57||postRow%3)))return reject(17);
            if(c>=4&&!r.matrixIndexValid[1])return reject(28);
            const unsigned m=c<4?(r.matrixIndex[0]>>(6+6*c))&63:(r.matrixIndex[1]>>(6*(c-4)))&63;
            std::array<std::array<double,4>,3> rows{{{1,0,0,0},{0,1,0,0},{0,0,1,0}}};
            if(m!=60){
                if(m>=60||m%3)return reject(19);
                for(unsigned row=0;row<3;++row)for(unsigned k=0;k<4;++k){
                    const auto at=4*m+4*row+k;if(!r.xfValid[at])return reject(29);
                    const float value=std::bit_cast<float>(r.xf[at]);if(!std::isfinite(value)||std::abs(value)>1e6f)return reject(29);
                    rows[row][k]=value;
                }
            }
            if(postRow!=61){
                std::array<std::array<double,4>,3> composed{};
                for(unsigned row=0;row<3;++row){
                    double pr[4];
                    for(unsigned k=0;k<4;++k){
                        const auto at=0x500+4*(postRow+row)+k;if(!r.xfValid[at])return reject(29);
                        const float value=std::bit_cast<float>(r.xf[at]);if(!std::isfinite(value)||std::abs(value)>1e6f)return reject(29);
                        pr[k]=value;
                    }
                    for(unsigned k=0;k<4;++k)composed[row][k]=pr[0]*rows[0][k]+pr[1]*rows[1][k]+pr[2]*rows[2][k];
                    composed[row][3]+=pr[3];
                }
                rows=composed;
            }
            for(unsigned row=0;row<3;++row)for(unsigned k=0;k<4;++k)projectedRows[row][k]=float(rows[row][k]);
            continue;
        }
        auto refuse=[&](unsigned code){gxRigidLastRefusedTexgen={gen,post,code};return reject(code);};
        // A 3x4 (STQ) coordinate here shares the coordinate unit 0 projects
        // (routeProjectiveTexture routes the one projected coordinate there,
        // and the transform plan has no other): the PICA divides per pixel
        // on unit 0 only. Refused, reject 15.
        if(gen&2)return refuse(15);
        // ABC1 input form: GX feeds (row,1). From the normal this is the J3D
        // environment map, modes 6 and 10 (disc scan 2026-11-16: about 540
        // materials, among them the Master Sword, Freezards, Blizzeta's ice;
        // no binormal/tangent 2x4 texgen, one material from the position).
        // Position rows would need the compact origin folded in
        // (finishCompactRigidUniforms): refused, reject 10. The 3x4 env maps
        // from the normal (J3D mode 7: bottles, bow) are projected units,
        // refused above (16, or 11 with the projected unit off): their q
        // varies per pixel, so they stay on the CPU route.
        const bool fromNormal=gen&4;
        if(fromNormal&&!multiTextureNormalTexgen)return refuse(15);
        if(fromNormal?(source!=1):(source<5||source>12))return refuse(fromNormal?10:16);
        const unsigned postRow=post&63;
        if((post&0x100)||(postRow!=61&&(postRow>57||postRow%3)))return reject(17);
        const unsigned sourceAttribute=fromNormal?unsigned(GX_VA_NRM):unsigned(GX_VA_TEX0)+(source-5);
        const bool sourcePresent=fromNormal?((first.present&(1u<<GX_VA_NRM))&&first.normalCount>=1):bool(first.present&(1u<<sourceAttribute));
        if(!sourcePresent)return reject(18);
        if(c>=4&&!r.matrixIndexValid[1])return reject(28);
        const unsigned m=c<4?(r.matrixIndex[0]>>(6+6*c))&63:(r.matrixIndex[1]>>(6*(c-4)))&63;
        auto& g=gens[u];
        g.source=fromNormal?2:sourceAttribute==texcoordAttribute[0]?0:wideRecord&&sourceAttribute==texcoordAttribute[2]?3:1;
        if(m==60){g.rows[0]={1,0,0,0};g.rows[1]={0,1,0,0};}
        else{
            if(m>=60||m%3)return reject(19);
            for(unsigned row=0;row<2;++row)for(unsigned k=0;k<4;++k){
                const auto at=4*m+4*row+k;if(!r.xfValid[at])return reject(29);
                const float value=std::bit_cast<float>(r.xf[at]);if(!std::isfinite(value)||std::abs(value)>1e6f)return reject(29);
                g.rows[row][k]=value;
            }
        }
        // Non-normalized dual texgen: uv = P*(s',t',1,1) is linear in the
        // first-stage rows, so fold P into them (no shader cost).
        if(postRow!=61){
            std::array<std::array<float,4>,2> composed{};
            for(unsigned row=0;row<2;++row){
                float pr[4];
                for(unsigned k=0;k<4;++k){
                    const auto at=0x500+4*(postRow+row)+k;if(!r.xfValid[at])return reject(29);
                    pr[k]=std::bit_cast<float>(r.xf[at]);if(!std::isfinite(pr[k])||std::abs(pr[k])>1e6f)return reject(29);
                }
                for(unsigned k=0;k<4;++k)composed[row][k]=pr[0]*g.rows[0][k]+pr[1]*g.rows[1][k];
                composed[row][3]+=pr[2]+pr[3];
            }
            g.rows=composed;
        }
    }
    // One switch in the shader turns every unit of role -1: a draw is paired
    // in all its normal texgens or in none.
    if(viewPositionTexgen&&pairedUnits)return reject(2);
    if(pairedUnits)for(unsigned u=0;u<textureUnits;++u)if(gens[u].source==2&&!gens[u].paired&&!(u==0&&projected))return reject(2);
    if(!r.xfValid[0x1040]||!r.xfValid[0x1050])return reject(30);
    const unsigned position=first.present&1?first.matrix[0]:r.matrixIndex[0]&63;
    if(position>27||position%3)return reject(31);
    // The shader computes the linear ramp coordinate. A fog unit applies the
    // curve of the other functions from its ramp texture; a fog factor in
    // the primary colour has no such step.
    const bool zeroFogRamp=fog.enabled&&fog.zeroReverseRamp&&fogUnit>=0&&rigidConstantFogRamp;
    if(fog.enabled&&!zeroFogRamp&&((fog.function!=2&&fogUnit<0)||fog.orthographic||fog.a<0||fog.b<=1)){
        gxRigidLastRefusedFog={fog.function,textureUnits,fogUnit,float(fog.a),float(fog.b),float(fog.c),
            std::uint8_t(fog.orthographic),std::uint8_t(color.vertex),std::uint8_t(color.lit),1};
        return reject(20);
    }
    struct FailureReset {RigidVertexPlan& plan;bool keep=false;~FailureReset(){if(!keep)plan={};}} reset{out};
    auto& p=out;if(&p.color!=&color)p.color=color;
    p.indexedMatrices=first.present&1;p.multiTexture=true;p.normalsUnused=noNormals;p.litAlpha=litAlpha;p.matrixOffsets.fill(-1);p.normalOffsets.fill(-1);
    p.pairedUnits=pairedUnits;p.pairedSelectors=pairedSelectors;p.texcoordAttribute=texcoordAttribute;p.wideRecord=wideRecord;
    p.viewPositionTexgen=viewPositionTexgen;
    for(unsigned unit=0;unit<textureUnits;++unit)if(gens[unit].paired){
        p.pairedCoordinate[unit]=std::uint8_t(material.textures[unit].coordinate);p.pairedRows[unit]=gens[unit].rows;
    }
    // The comparison rows above came from this very selector. Further
    // bones, including the first bone of a replay, use addRigidMatrix.
    if(!placeRigidMatrix<false>(r,position,p))return reject(21);
    auto& u=p.uniforms;
    for(unsigned row=0;row<4;++row)for(unsigned c=0;c<4;++c)u[6+row][c]=projection[row*4+c];
    // Units that need rows: the textures (the fog ramp unit, after them,
    // only needs its role). Their count sets where the palette may end.
    p.multiRowUnits=std::uint8_t(multiTextureWidePalette?textureUnits:3);
    u[10]=color.ambient;u[93]=color.material;
    // The alpha channel's ambient in the lanes the loop adds its lights to.
    if(litAlpha)u[10]={color.ambient[3],color.ambient[3],color.ambient[3],0};
    // u[12].w: units of role -1 read the normal after the bone's matrix
    // (finishCompactRigidUniforms writes it again).
    // Castle sewers encodes linear fog with a very large positive A and C
    // exactly -1. In the accepted perspective path B > 1 and depth <= 1,
    // so A/(B-depth) is nonnegative, even after range adjustment. Adding
    // one clamps to one everywhere. Keep B, C and range rows validated.
    const float fogA=float(fog.a);
    const bool fullFogRamp=rigidConstantFogRamp&&fog.enabled&&fog.function==2&&fog.c==-1.0&&
        std::isfinite(fogA)&&fogA>1e8f;
    const bool constantFogRamp=zeroFogRamp||fullFogRamp;
    u[11]=zeroFogRamp?std::array<float,4>{}:std::array{fullFogRamp?1.f:fogA,float(fog.b),float(fog.c),0.f};
    u[12]={constantFogRamp?2.f:float(fog.enabled),float(fog.rangeEnabled&&!zeroFogRamp),
           float(primaryAlpha&&!zeroFogRamp),pairedUnits?1.f:0.f};
    if(fog.rangeEnabled&&!zeroFogRamp){
        u[13]={float(-double(logicalWidth)/fog.viewportWidth),float((logicalWidth-2*fog.rangeCenter)/fog.viewportWidth),0,0};
        for(unsigned i=0;i<5;++i)u[14+i]={float(fog.rangeK[2*i]),float(fog.rangeK[2*i+1]),float(fog.rangeK[std::min(2*i+2,9u)]),0};
    }
    if(!writeRigidLightRows(p,color,litAlpha,unlit,noNormals))return reject(22);
    if(p.paletteBase()>p.paletteLimit())return reject(23);
    u[14][3]=float(color.vertex&1);
    // Negative: the program multiplies the material alpha by the loop's sum
    // (no ambient vertex colour then: reject 6 refuses it).
    u[17][3]=litAlpha?-1.f:unlit?0.f:float(color.ambientVertex&1);
    // u[10].w is the depth clamp switch in this program (the ambient alpha
    // is folded into the material by the decoders).
    u[10][3]=0;
    // Texture units: role 1 = texgen rows on TEX0/TEX1, -1 = rows on the
    // normal, 0.5 = fog ramp coordinate.
    for(unsigned unit=0;unit<3;++unit){
        const unsigned base=multiUnitRow(unit);
        if(unit==0&&projected&&!viewPositionTexgen){
            const float su=scales[0][0],sv=scales[0][1];
            if(!std::isfinite(su)||!std::isfinite(sv)||su<=0||sv<=0)return reject(24);
            for(unsigned row=0;row<3;++row)u[base+row]=projectedRows[row];
            u[base+3]={su,sv,0,0};multiRole(p,0)=2;p.multiProjected=true;
        }else if(unit<textureUnits){
            const auto& g=gens[unit];const float su=scales[unit][0],sv=scales[unit][1];
            if(!std::isfinite(su)||!std::isfinite(sv)||su<=0||sv<=0)return reject(24);
            const auto& m0=g.rows[0];const auto& m1=g.rows[1];
            // TEX0 rows act on (s0,t0,1,1) and normal rows on (n,1): both take
            // the whole row, with the constant in w (the same values).
            if(g.source==3){
                // Third coordinate: z and w of the second input (wideRecord).
                u[base+0]={0,0,su*m0[2],su*m0[3]};u[base+1]={0,0,su*m0[0],su*m0[1]};
                u[base+2]={0,0,-sv*m1[2],1-sv*m1[3]};u[base+3]={0,0,-sv*m1[0],-sv*m1[1]};
            }else if(g.source!=1){
                u[base+0]={su*m0[0],su*m0[1],su*m0[2],su*m0[3]};u[base+1]={0,0,0,0};
                u[base+2]={-sv*m1[0],-sv*m1[1],-sv*m1[2],1-sv*m1[3]};u[base+3]={0,0,0,0};
            }else{
                u[base+0]={0,0,su*m0[2],su*m0[3]};u[base+1]={su*m0[0],su*m0[1],0,0};
                u[base+2]={0,0,-sv*m1[2],1-sv*m1[3]};u[base+3]={-sv*m1[0],-sv*m1[1],0,0};
            }
            p.unitSource[unit]=g.source;
            multiRole(p,unit)=unit==0&&viewPositionTexgen?viewPositionRole:g.source==2?-1.f:1.f;
        }else if(int(unit)==fogUnit)multiRole(p,unit)=0.5f;
    }
    for(unsigned row=0;row<p.uniformCount();++row)
        for(unsigned c=0;c<4;++c){
            const float value=u[row][c];
            if(!std::isfinite(value)||std::abs(value)>1e8f){
                gxRigidLastRefusedUniform={row,c,value,{r.bp[0xe8],r.bp[0xee],r.bp[0xef],r.bp[0xf0],r.bp[0xf1]}};
                return reject(25);
            }
        }
    for(unsigned row=p.paletteLimit();row<94;++row)for(float value:u[row])if(!std::isfinite(value)||std::abs(value)>1e8f)return reject(26);
    for(unsigned unit=0;unit<3;++unit)if(multiRole(p,unit)<0){++gxRigidNormalTexgenPlans;break;}
    if(pairedUnits)++gxPairedTexgenPlans;
    if(wideRecord)++gxWideRecordPlans;
    if(constantFogRamp)++gxRigidConstantFogRampPlans;
    if(litAlpha)++gxRigidLitAlphaPlans;
    reset.keep=true;return true;
}
// Native PICA engine: rigid draws whose material samples 1-3 textures through
// regular 2x4 GX texgens from TEX0/TEX1 or the normal with an identity or
// palette texture matrix and a non-normalizing post matrix (folded in). Unit 0
// may instead be projected from the position. Lighting/fog/palette match the rigid
// plan; texture rows fold texgen matrix, texture scale and the vertical flip.
// decodeCompactRigidBatchMT later folds the fixed-point TEX fractions in.
inline bool planRigidMultiVertex(const CommandRegisters& r,const DecodedVertex& first,
    const VertexTransformPlan& transform,const RasterColorPlan& color,const VertexFogPlan& fog,bool primaryAlpha,
    unsigned logicalWidth,const PicaMaterialPlan& material,unsigned textureUnits,
    const std::array<std::array<float,2>,3>& scales,int fogUnit,RigidVertexPlan& out,bool allowProjected=false){
    out={};
    return buildRigidMultiVertex(r,first,transform.projectiveMask(),transform.clipProjection(),color,fog,primaryAlpha,logicalWidth,
                                 material,textureUnits,scales,fogUnit,out,allowProjected);
}
// Native shape replay: one plan's storage serves every replayed shape. In
// place of `plan={}` (2.2 KB) only what buildRigidMultiVertex requires is
// reset: every field but `uniforms` and `color` (copied from a fresh plan,
// so fields added later are covered), and rows 6-18 and 81-93, which it
// reads or checks without always writing (fog range rows and unit roles,
// unit rows of absent units under the narrow palette). The rows a submission
// uploads are then the rows planRigidMultiVertex gives; the rest are palette
// rows the placement writes before any use.
inline constexpr RigidVertexPlan freshRigidVertexPlan{};
inline void prepareRigidMultiReuse(RigidVertexPlan& p){
    static_assert(offsetof(RigidVertexPlan,uniforms)==0&&offsetof(RigidVertexPlan,matrixOffsets)==sizeof(RigidVertexPlan::uniforms)&&
                  offsetof(RigidVertexPlan,color)<offsetof(RigidVertexPlan,lights));
    constexpr std::size_t head=offsetof(RigidVertexPlan,matrixOffsets),colorAt=offsetof(RigidVertexPlan,color);
    constexpr std::size_t tail=colorAt+sizeof(RasterColorPlan);
    auto* bytes=reinterpret_cast<std::byte*>(&p);const auto* source=reinterpret_cast<const std::byte*>(&freshRigidVertexPlan);
    std::memcpy(bytes+head,source+head,colorAt-head);
    std::memcpy(bytes+tail,source+tail,sizeof(RigidVertexPlan)-tail);
    std::fill(p.uniforms.begin()+6,p.uniforms.begin()+19,std::array<float,4>{});
    std::fill(p.uniforms.begin()+81,p.uniforms.end(),std::array<float,4>{});
}
inline bool packRigidVertex(const RigidVertexPlan& p,const DecodedVertex& v,
    const std::array<float,2>& scale,GpuVertex& out){
    constexpr unsigned needed=(1u<<GX_VA_POS)|(1u<<GX_VA_NRM)|(1u<<GX_VA_TEX0);
    if((v.present&needed)!=needed||(v.present&2)||v.normalCount<1)return false;
    for(float value:v.position)if(!std::isfinite(value)||std::abs(value)>1e7f)return false;
    for(float value:v.normal[0])if(!std::isfinite(value)||std::abs(value)>1e4f)return false;
    for(float value:v.texcoord[0])if(!std::isfinite(value)||std::abs(value)>1e8f)return false;
    auto color=p.color.material;
    // The colour evaluateRasterColor reads (rasterVertexColor: CLR1 or white
    // for a format without CLR0).
    const float* vertexColor=(p.color.vertex|p.color.ambientVertex)?rasterVertexColor(v,0):nullptr;
    for(unsigned c=0;c<4;++c)if((p.color.vertex|p.color.ambientVertex)&(c==3?2:1)){
        const float value=vertexColor[c];if(!std::isfinite(value)||value<0||value>1)return false;color[c]=value;
    }
    color[3]*=foldedAmbientAlpha(p);
    out={};out.position={v.position[0],v.position[1],v.position[2],v.normal[0][2]};out.color=color;
    out.texcoord[0]={v.texcoord[0][0]*scale[0],1-v.texcoord[0][1]*scale[1]};
    out.texcoord[1]={v.normal[0][0],v.normal[0][1]};
    out.texcoord[2]={0,3};
    if(p.indexedMatrices){
        const unsigned index=v.matrix[0];
        if(!(v.present&1)||index>27||index%3||p.matrixOffsets[index/3]<0)return false;
        out.texcoord[2]={float(p.matrixOffsets[index/3]),float(p.normalOffsets[index/3])};
    }else if(v.present&1)return false;
    return true;
}
// Projected draws: texture scales of the projected unit, and the base texgen
// rows rewritten to act on the final base coordinate (scaled, with the
// vertical flip): x'=X.(x,y,1), y'=Y.(x,y,1).
inline void setProjectedScales(RigidVertexPlan& p,const std::array<float,2>& projected,const std::array<float,2>& base){
    const unsigned at=p.projectionBase();
    p.uniforms[at+3]={projected[0],projected[1],0,0};
    p.uniforms[at+4]={1,0,0,0};p.uniforms[at+5]={0,1,0,0};
    const auto& m=p.baseTexgen;const float su=base[0],sv=base[1];
    if(!(su>0)||!(sv>0)||!std::isfinite(su)||!std::isfinite(sv))return;
    p.uniforms[at+4]={m[0],-su*m[1]/sv,su*(m[1]/sv+m[2]),0};
    p.uniforms[at+5]={-sv*m[3]/su,m[4],1-m[4]-sv*m[5],0};
}
inline bool validateRigidProjection(const RigidVertexPlan& p,std::span<const GpuVertex> vertices){
    if(!p.projectedTexture&&!p.multiProjected)return true;
    // Every compact record starts with the position; the two narrow ones
    // have one size, and wide records are never resident.
    static_assert(sizeof(CompactRigidVertexMT)==sizeof(CompactRigidVertex)&&offsetof(CompactRigidVertexMT,position)==0&&offsetof(CompactRigidVertex,position)==0&&
                  offsetof(CompactRigidVertexMTWide,position)==0);
    const std::size_t stride=p.multiTexture?p.recordBytes():sizeof(CompactRigidVertex);
    const auto& matrix=p.multiProjected?p.uniforms[multiUnitRow(0)+2]:p.uniforms[p.projectionBase()+2];
    const auto bytes=p.staticVertices?std::span<const std::byte>(p.staticVertices,vertices.size()*sizeof(CompactRigidVertex)):std::as_bytes(vertices);
    for(unsigned i=0;i<vertices.size();++i){
        std::array<float,3> pos;
        if(p.compact)std::memcpy(pos.data(),bytes.data()+i*stride,sizeof(pos));
        else for(unsigned c=0;c<3;++c)pos[c]=vertices[i].position[c];
        float q=0,magnitude=std::abs(matrix[3]);
        for(unsigned c=0;c<3;++c){const float term=matrix[c]*pos[c];q+=term;magnitude+=std::abs(term);}q+=matrix[3];
        // Ambiguous or camera-crossing projective divisors retain the complete
        // CPU transform/culling checks. Never feed PICA a nonpositive q.
        // Leave cancellation-sensitive divisors to the CPU too: float24
        // products and accumulation need headroom from the zero boundary.
        if(!std::isfinite(q)||!std::isfinite(magnitude)||q<=std::max(1e-5f,magnitude*1e-4f))return false;
    }
    return true;
}
// The projected unit 0 takes its divisor from the camera: q = k w with k > 0
// at every position, w being the clip w the shader computes for the same
// vertex (water that refracts the picture behind it is projected through the
// camera). Divided per pixel, such a unit needs no positive divisor at the
// vertices: the PICA cuts a triangle that crosses the camera plane at the
// near plane, where w is positive, interpolates s, t and q along the cut,
// and every pixel that is left divides by a positive q. Dividing it per
// vertex instead, with the divisor clamped, sampled the image's border over
// every such triangle (Ordon Spring in Alpha 8: flat water beside the
// camera). Compared on the rows the shader applies, the compact origin
// folded into both or into neither, for a draw with one position matrix
// (rows 0-2). The tolerance keeps q within a few hundredths of a unit of
// k w for a mesh 20,000 units from the camera.
inline bool projectedUnitFollowsCamera(const RigidVertexPlan& p){
    if(!p.multiTexture||!p.multiProjected||p.indexedMatrices||p.matrices!=1)return false;
    const auto& u=p.uniforms;
    std::array<double,4> w{};
    for(unsigned k=0;k<4;++k)for(unsigned c=0;c<3;++c)w[k]+=double(u[9][c])*double(u[c][k]);
    w[3]+=double(u[9][3]);
    const auto& q=u[multiUnitRow(0)+2];
    unsigned widest=0;
    for(unsigned k=1;k<3;++k)if(std::abs(w[k])>std::abs(w[widest]))widest=k;
    if(!(std::abs(w[widest])>0))return false; // orthographic: w does not follow the position
    const double factor=double(q[widest])/w[widest];
    if(!(factor>1e-6&&factor<1e6))return false;
    const double size=std::abs(w[widest])*factor;
    for(unsigned k=0;k<3;++k)if(!(std::abs(double(q[k])-factor*w[k])<=1e-5*size))return false;
    return std::abs(double(q[3])-factor*w[3])<=factor*(2e-6*std::abs(w[3])+1e-2);
}
}
