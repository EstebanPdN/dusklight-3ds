#pragma once
// worldMips (perf_features.hpp): how one texture unit of a draw is used, as
// the drawing code passes it to bindGxTexture. Which draws are world uses is
// decided from their registers in gx_world_mips.hpp.
#include <cstdint>

namespace dusk::native {
struct GxWorldMipUse {
    bool world{};             // plain world-model use: generated levels allowed
    bool thresholdKnown{};    // the alpha test passes exactly when alpha >= reference
    std::uint8_t reference{}; // 0: no test (passes always)
    bool affinePosition{};    // fixed affine position texgen in an opaque model draw
    // Diagnostics only (the log's "other images" line): why a use is not a
    // world use. 0: not a model draw (2D, particles, copies); 1: projector
    // pair, derived or added image; 2: indirect warp; 3: geometry the CPU
    // rewrites (not a static list); 4: the draw's registers (orthographic,
    // an indirect stage); 5: the unit's texgen (environment, projection,
    // post matrix); 6: a unit the adapter added.
    std::uint8_t why{};
    bool opaqueDepth{};       // depth-writing draw without blend or alpha cutouts
};
// The last level of an image a GX sampler reads: the base level without a
// mipmap filter (GX_NEAR, GX_LINEAR), else its max LOD. Generated levels
// (worldMips) stand in for that level seen from farther away, so they are
// made from it (texture_gx.hpp mipKept) and read only by binds that read no
// level after the one they were made from: the authored levels after it need
// not be the same picture. Midna's eyeball has a plain yellow disc as level
// 1 and the wolf's a dark disc as level 2, and the game clamps both to max
// LOD 0 (d_a_midna.cpp, d_a_alink_wolf.inc, J3DModelLoader.cpp); 92 other
// chains of the disc are sampled with no mipmap filter, eye highlights whose
// level 1 has no highlight among them. Alpha 23-24 read those levels
// wherever such a texture was minified (Midna's yellow eye in the Alpha 24
// console test).
constexpr unsigned gxLastLevelRead(unsigned minFilter,unsigned maxLod){return minFilter<2?0:maxLod;}
}
