#pragma once
// worldMips (perf_features.hpp): the LOD bias a texture bind programs
// (C3D_TexSetLodBias in gx_texture_pica.cpp bindGxTexture), I-PICA-19.
// Pure code: tests/world_mip_bias_test.cpp (Tools/3ds/test_world_mip_bias.py)
// runs it over every game bias, switch and file value.
//
// Levels the port generated for an image the game authored with one level
// are read at worldMipDefaultBias (Alpha 24: -0.5 level, half a level sharper
// than the game's own chains); `mipsharp` adds worldMipSharpBias (0 since
// 2026-12-02, it was -0.5). The SD file texture-levels-bias.txt replaces the
// world bias for a session (game_startup.cpp, before the first bind), so it
// moves the plain and the `mipsharp` reads alike. A chain the game authored
// keeps the game's own bias; the spring's terrain adds half a level.
#include <algorithm>

namespace dusk::native {
inline constexpr float worldMipDefaultBias=-0.5f;
inline constexpr float worldMipSharpBias=0.0f;
// The values texture-levels-bias.txt may hold (others keep the default).
inline constexpr float worldMipBiasMin=-2.0f,worldMipBiasMax=2.0f;
constexpr bool worldMipBiasAccepted(float levels){return levels>=worldMipBiasMin&&levels<=worldMipBiasMax;}
constexpr float clampWorldMipBias(float levels){return std::clamp(levels,worldMipBiasMin,worldMipBiasMax);}
// `gameBias`: the GX sampler's LOD bias; `sampleLevels`: this bind reads
// generated levels; `authoredChain`: the image has the game's own levels and
// a mipmap filter; `worldBias`: the session's world bias.
constexpr float worldMipSamplerBias(float gameBias,bool sampleLevels,bool authoredChain,bool sharp,bool springMinify,
                                    float worldBias,bool cutout=false){
    float lodBias=gameBias;
    if(sampleLevels&&!authoredChain){
        const float bias=cutout?clampWorldMipBias(worldBias+1.0f):worldBias;
        lodBias+=bias+(sharp?worldMipSharpBias:0.0f);
    }
    return lodBias+(springMinify?0.5f:0.0f);
}
}
