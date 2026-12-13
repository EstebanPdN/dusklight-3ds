// The LOD bias of generated levels (I-PICA-19, protocol.md P23):
// runtime/gx_world_mip_bias.hpp, which bindGxTexture (gx_texture_pica.cpp)
// and the startup's texture-levels-bias.txt reader (game_startup.cpp) call.
//
// Exhaustive over every GX sampler bias the bind accepts (k/32 for k in
// [-128, 127], the register's s2.5 values) times the 16 combinations of
// sampleLevels, authoredChain, mipsharp and the spring's terrain, for world
// biases on every 1/256 of [-2, 2] plus 20,000 random floats of that range
// (fixed seed, xorshift32) and its edges:
// 1. The default is -0.5 and mipsharp adds 0 (Alpha 24 bias; 2026-12-02 log).
// 2. Generated levels (sampleLevels and not authored) are read at game bias +
//    world bias (+0.5 on the spring's terrain), bit for bit the same with and
//    without mipsharp, and so is the register word Citro3D programs.
// 3. Anything else reads the game's own bias (+0.5 spring), whatever the
//    world bias and mipsharp.
// 4. The file: every value of [-2, 2] is accepted and kept by the clamp, so
//    texture-levels-bias.txt moves both reads; NaN and values outside keep
//    the default.
// 5. Negative control: the Alpha 25 mipsharp (-0.5 more) and a mipsharp that
//    ignores the file (-1.0 fixed) must both fail 2.
#include "../runtime/gx_world_mip_bias.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
namespace native = dusk::native;
using u32 = std::uint32_t;

u32 state = 1;
u32 next() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

// Citro3D 1.7.1 C3D_TexSetLodBias (c3d/texture.h): the register word.
u32 c3dLodBias(float lodBias) {
    int i = int(lodBias * 0x100);
    if (i > 0xFFF) i = 0xFFF;
    else if (i < -0x1000) i = -0x1000;
    return u32(i) & 0x1FFF;
}
bool same(float a, float b) { return std::bit_cast<u32>(a) == std::bit_cast<u32>(b); }

using Bias = float (*)(float, bool, bool, bool, bool, float);
float real(float g, bool s, bool a, bool sharp, bool spring, float w) { return native::worldMipSamplerBias(g, s, a, sharp, spring, w); }
float alpha25(float g, bool s, bool a, bool sharp, bool spring, float w) {
    float b = g;
    if (s && !a) b += w + (sharp ? -0.5f : 0.0f);
    return b + (spring ? 0.5f : 0.0f);
}
float fixedSharp(float g, bool s, bool a, bool sharp, bool spring, float w) {
    float b = g;
    if (s && !a) b += sharp ? -1.0f : w;
    return b + (spring ? 0.5f : 0.0f);
}

long long check(Bias bias, const std::vector<float>& worlds, long long& cases, bool print, const char* name) {
    long long found = 0;
    auto fail = [&](const char* what, float g, unsigned flags, float w) {
        if (print && ++found <= 10)
            std::printf("COUNTEREXAMPLE %s seed=0x5eedb1a5: %s game=%a flags=%u world=%a\n", name, what, double(g), flags, double(w));
        else if (!print) ++found;
    };
    for (int k = -128; k < 128; ++k) {
        const float g = float(k) / 32;
        for (const float w : worlds)
            for (unsigned flags = 0; flags < 16; ++flags) {
                const bool s = flags & 1, a = flags & 2, sharp = flags & 4, spring = flags & 8;
                const float got = bias(g, s, a, sharp, spring, w);
                ++cases;
                if (s && !a) {
                    const float want = (g + w) + (spring ? 0.5f : 0.0f);
                    if (!same(got, want)) fail("generated levels not read at game + world bias", g, flags, w);
                    const float other = bias(g, s, a, !sharp, spring, w);
                    if (!same(got, other) || c3dLodBias(got) != c3dLodBias(other))
                        fail("mipsharp reads generated levels at another bias", g, flags, w);
                } else {
                    const float want = g + (spring ? 0.5f : 0.0f);
                    if (!same(got, want)) fail("a read without generated levels moved", g, flags, w);
                }
            }
    }
    return found;
}

}  // namespace

int main() {
    long long failures = 0;
    // 1. The Alpha 24 bias.
    if (!same(native::worldMipDefaultBias, -0.5f) || !same(native::worldMipSharpBias, 0.0f)) {
        std::printf("COUNTEREXAMPLE defaults: world bias %a, mipsharp %a (want -0.5 and 0)\n",
                    double(native::worldMipDefaultBias), double(native::worldMipSharpBias));
        ++failures;
    }
    // World biases: every 1/256 of [-2, 2], the edges, random floats.
    std::vector<float> worlds;
    for (int k = -512; k <= 512; ++k) worlds.push_back(float(k) / 256);
    worlds.push_back(std::nextafter(-2.0f, 0.0f));
    worlds.push_back(std::nextafter(2.0f, 0.0f));
    worlds.push_back(-0.0f);
    state = 0x5eedb1a5u;
    for (int n = 0; n < 20000; ++n) {
        const float w = -2.0f + 4.0f * float(next() >> 8) / float(1u << 24);
        if (native::worldMipBiasAccepted(w)) worlds.push_back(w);
    }
    // 4. The file's values: accepted and kept; others refused.
    long long fileCases = 0;
    for (const float w : worlds) {
        ++fileCases;
        if (!native::worldMipBiasAccepted(w) || !same(native::clampWorldMipBias(w), w)) {
            if (++failures <= 10) std::printf("COUNTEREXAMPLE file: %a not kept as written\n", double(w));
        }
    }
    for (const float w : {std::nextafter(2.0f, 3.0f), std::nextafter(-2.0f, -3.0f), 2.5f, -7.0f,
                          std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                          std::numeric_limits<float>::quiet_NaN()}) {
        ++fileCases;
        if (native::worldMipBiasAccepted(w)) {
            if (++failures <= 10) std::printf("COUNTEREXAMPLE file: %a accepted outside [-2, 2]\n", double(w));
        }
    }
    // 2 and 3, the code the game runs; 5, the mutants.
    long long cases = 0, controlCases = 0;
    failures += check(real, worlds, cases, true, "bias");
    const long long sharpOld = check(alpha25, worlds, controlCases, false, "alpha25");
    const long long sharpFixed = check(fixedSharp, worlds, controlCases, false, "fixed");
    if (!sharpOld || !sharpFixed) {
        std::printf("COUNTEREXAMPLE negative control: a mutant mipsharp passed (alpha25=%lld fixed=%lld)\n", sharpOld, sharpFixed);
        ++failures;
    }
    std::printf("world mip bias: %lld binds (exhaustive game bias x flags, %zu world biases), %lld file values, "
                "mutants failing: alpha25 mipsharp=%lld fixed mipsharp=%lld, failures=%lld\n",
                cases, worlds.size(), fileCases, sharpOld, sharpFixed, failures);
    return failures ? 1 : 0;
}

// Cutout filtering cannot affect authored chains or binds without generated levels.
static_assert(dusk::native::worldMipSamplerBias(0,true,false,false,false,-0.5f,true)==0.5f);
static_assert(dusk::native::worldMipSamplerBias(0,true,false,false,false,1.5f,true)==2.0f);
static_assert(dusk::native::worldMipSamplerBias(0,true,true,false,false,-0.5f,true)==0.0f);
static_assert(dusk::native::worldMipSamplerBias(0,false,false,false,false,-0.5f,true)==0.0f);
