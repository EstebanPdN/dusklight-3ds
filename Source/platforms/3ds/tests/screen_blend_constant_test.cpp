// I-HUD-16 part B (docs/INVARIANTS.md, protocol item P19): the blend constant
// (PICA register 0x103) in retained-screen recordings.
//
// Console counterexample (screen-tape.txt v, cases 82 and 112): a recording
// and a fresh draw of a screen under an equal key differed first at register
// 0x103 (alpha byte 0x3a/0x3b, 0x0a/0x2a). A recording starts with every
// Citro3D group marked changed (tape_context.hpp), so its first draw sends
// the whole effect group, the blend constant with it, and the constant held
// the opacity of the last actor drawn with rule "fade" (gx_blend_pica.hpp
// applyPicaFadeBlend, the only reader and writer of the constant).
//
// The runner extracts from gx_pica.cpp the applied-state filter
// (applyCommandState and what it calls) and resetPicaBlendConstant, and
// compiles them with Citro3D stubs and the real applyPicaMaterial. Random
// sequences of faded and unfaded actor draws, retained-screen recordings
// (some empty: every pane hidden), plain 2D draws and invalidations check:
//   1. every faded draw on the constant route finds its own opacity in the
//      constant when it draws (safety of the reset);
//   2. two recordings of the same screen carry the same constant (exact
//      words; the console's verify mismatches);
//   3. no draw without an opacity (every 2D draw) uses a constant blend
//      factor, for every blend the plans can hold: the stale constant of the
//      old recordings never reached a pixel.
// P19_EXPECT selects the build: 0 the tree; 1 the rule before P19 (no reset:
// property 2 must fail, the negative control); 2 the reset that keeps a faded
// applied state (property 1 must fail).
#include "../runtime/gx_raster_plan.hpp"
#include "../runtime/gx_pica_material.hpp"
#include "../runtime/gx_fade.hpp"
#include "../runtime/gx_pica_math.hpp"
#include "../runtime/gx_target_extent.hpp"
#include "../runtime/gx_state_serial.hpp"
#include "../gx_blend_pica.hpp"
#include "../gx_material_pica.hpp"
#include <3ds/types.h>
#include <3ds/gpu/enums.h>
extern "C" {
#include <c3d/texenv.h>
#include <c3d/effect.h>
#include <c3d/fog.h>
}
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifndef P19_EXPECT
#define P19_EXPECT 0
#endif

static C3D_TexEnv envs[6];
static std::array<unsigned, 6> blendRegisters;
static u32 blendColor;
void C3D_AlphaBlend(GPU_BLENDEQUATION rgb, GPU_BLENDEQUATION alpha, GPU_BLENDFACTOR src, GPU_BLENDFACTOR dst, GPU_BLENDFACTOR srcAlpha,
                    GPU_BLENDFACTOR dstAlpha) {
    blendRegisters = {unsigned(rgb), unsigned(alpha), unsigned(src), unsigned(dst), unsigned(srcAlpha), unsigned(dstAlpha)};
}
void C3D_BlendingColor(u32 color) { blendColor = color; }
C3D_TexEnv* C3D_GetTexEnv(int id) { assert(id >= 0 && id < 6); return &envs[id]; }
void C3D_TexEnvBufUpdate(int, int) {}
void C3D_TexEnvBufColor(u32) {}
void C3D_FogGasMode(GPU_FOGMODE, GPU_GASMODE, bool) {}
void C3D_CullFace(GPU_CULLMODE) {}
void C3D_DepthMap(bool, float, float) {}
void C3D_EarlyDepthTest(bool, GPU_EARLYDEPTHFUNC, u32) {}
void C3D_DepthTest(bool, GPU_TESTFUNC, GPU_WRITEMASK) {}
void C3D_AlphaTest(bool, GPU_TESTFUNC, int) {}
extern "C" void C3D_SetViewport(u32, u32, u32, u32) {}
extern "C" void C3D_SetScissor(GPU_SCISSORMODE, u32, u32, u32, u32) {}

namespace dusk::native {
bool pruneUnusedGxTextureUnits(unsigned) { return true; }
namespace {
void disableStencil() {}
constexpr GPU_TESTFUNC comparisons[8] = {GPU_NEVER, GPU_LESS, GPU_EQUAL, GPU_LEQUAL, GPU_GREATER, GPU_NOTEQUAL, GPU_GEQUAL, GPU_ALWAYS};
constexpr GPU_TESTFUNC reversedComparisons[8] = {GPU_NEVER, GPU_GREATER, GPU_EQUAL, GPU_GEQUAL, GPU_LESS, GPU_NOTEQUAL, GPU_LEQUAL,
                                                 GPU_ALWAYS};
}  // namespace
// gx_pica.cpp: the applied-state filter and resetPicaBlendConstant (text).
#include "pica_applied_state.inc"
}  // namespace dusk::native

namespace {
using namespace dusk::native;
struct Random {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return unsigned(next() % n); }
};
bool readsConstant() {
    for (unsigned i = 2; i < 6; ++i)
        if (blendRegisters[i] >= GPU_CONSTANT_COLOR && blendRegisters[i] <= GPU_ONE_MINUS_CONSTANT_ALPHA) return true;
    return false;
}
gx::RasterPlan raster(unsigned kind) {
    gx::RasterPlan p{};
    p.alpha.comparison = 7;
    p.writeRgb = true;
    p.depth.enabled = kind < 4;
    p.depth.write = kind < 2;
    switch (kind % 4) {
    case 0: break;                                   // opaque: the constant route when faded
    case 1: p.blend = {1, 4, 5, 0}; break;           // mixing by source alpha
    case 2: p.blend = {1, 1, 1, 0}; break;           // adding
    case 3: p.blend = {1, 4, 5, 0}; p.subtractBlend = kind > 4; break;
    }
    return p;
}
gx::PicaMaterialPlan material(unsigned kind) {
    gx::PicaMaterialPlan m{};
    m.stageCount = std::uint8_t(1 + kind % 2);
    m.stages[0].constant = {std::uint8_t(kind), 2, 3, 4};
    return m;
}
// Plans are compared as bytes (applied state): kept in zero-initialised
// storage, so that their padding is equal from draw to draw as in the game.
std::array<gx::RasterPlan, 6> rasters;
std::array<gx::PicaMaterialPlan, 6> materials;
}  // namespace

int main(int argc, char** argv) {
    for (unsigned k = 0; k < 6; ++k) { rasters[k] = raster(k); materials[k] = material(k); }
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 20000;
    // 3. every blend a draw without an opacity can be given (applyPicaBlend).
    unsigned blends = 0;
    for (unsigned mode = 0; mode < 2; ++mode)
        for (unsigned src = 0; src < 8; ++src)
            for (unsigned dst = 0; dst < 8; ++dst)
                for (unsigned flags = 0; flags < 4; ++flags) {
                    gx::RasterPlan p{};
                    p.blend = {std::uint8_t(mode), std::uint8_t(src), std::uint8_t(dst), 0};
                    p.storesAlpha = flags & 1;
                    p.subtractBlend = flags & 2;
                    applyPicaBlend(p);
                    if (readsConstant()) { std::fprintf(stderr, "a blend without an opacity reads the constant\n"); return 1; }
                    ++blends;
                }
    std::uint64_t fadedConstant = 0, wrong = 0, recordings = 0, verified = 0, mismatches = 0, empty = 0, twoD = 0, read2D = 0;
    const unsigned fades[] = {255, 255, 40, 90, 200};
    for (unsigned seed = 1; seed <= seeds; ++seed) {
        Random rng{0x2545f4914f6cdd1dull * seed};
        appliedState = {};
        drawFade = 255;
        blendColor = u32(rng.below(256)) << 24;
        // Screen n draws n % 4 panes (screen 0: every pane hidden, no words).
        std::array<bool, 6> seen{};
        std::array<u32, 6> constant{};
        for (unsigned step = 0; step < 120; ++step) {
            const unsigned event = rng.below(100);
            if (event < 45) {
                // An actor, faded or not (rule "fade" scopes the opacity to its draw).
                const unsigned fade = fades[rng.below(5)], kind = rng.below(6), m = rng.below(2);
                drawFade = fade;
                const auto& r = rasters[kind];
                const auto& mat = materials[m];
                applyCommandState(r, mat);
                drawFade = 255;
                if (fade < 255 && gx::fadeRoute(r, mat) == gx::FadeRoute::constantBlend) {
                    ++fadedConstant;
                    if (blendColor != u32(fade) << 24) ++wrong;
                }
            } else if (event < 80) {
                // A retained screen recorded (screen_tape_ctru.cpp beginSynced/drawRecordingBegin).
                const unsigned screen = rng.below(6);
                resetPicaBlendConstant();
                ++recordings;
                const unsigned panes = screen % 4;
                if (!panes) { ++empty; continue; }
                u32 sent = 0;
                for (unsigned n = 0; n < panes; ++n) {
                    applyCommandState(rasters[1 + (screen + n) % 3], materials[(screen + n) % 6]);
                    ++twoD;
                    read2D += readsConstant();
                    // The first draw sends the whole effect group: the constant is in the words.
                    if (n == 0) sent = blendColor;
                }
                if (seen[screen]) {
                    ++verified;
                    if (constant[screen] != sent) ++mismatches;
                } else {
                    seen[screen] = true;
                    constant[screen] = sent;
                }
            } else if (event < 92) {
                // A plain 2D draw (a screen drawn without recording).
                applyCommandState(rasters[1 + rng.below(3)], materials[rng.below(2)]);
                ++twoD;
                read2D += readsConstant();
            } else if (event < 96) {
                invalidateAppliedState();
            }
            // else: a replay; it changes no CPU-side state (tapeMarkContextChanged marks Citro3D's groups only).
        }
    }
    const char* rule = P19_EXPECT == 0 ? "the tree" : P19_EXPECT == 1 ? "rule before P19" : "reset keeping a faded applied state";
    std::fprintf(stderr,
                 "I-HUD-16 B (%s): %u seeds, %llu recordings (%llu empty), %llu checked against an earlier one, %llu carried another "
                 "constant; %llu faded draws on the constant route, %llu read another opacity; %llu 2D draws, %llu read the constant "
                 "(and %u blends without an opacity: none); state filter skips %llu\n",
                 rule, seeds, static_cast<unsigned long long>(recordings), static_cast<unsigned long long>(empty),
                 static_cast<unsigned long long>(verified), static_cast<unsigned long long>(mismatches),
                 static_cast<unsigned long long>(fadedConstant), static_cast<unsigned long long>(wrong),
                 static_cast<unsigned long long>(twoD), static_cast<unsigned long long>(read2D), blends,
                 static_cast<unsigned long long>(appliedSkips));
    if (read2D || !verified || !fadedConstant) return 1;
    switch (P19_EXPECT) {
    case 0: return wrong || mismatches ? 1 : 0;
    case 1: return !wrong && mismatches ? 0 : 1;  // the console's mismatches, still safe
    default: return wrong ? 0 : 1;                // forgetting the faded state is required
    }
}
