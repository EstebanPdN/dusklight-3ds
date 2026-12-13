// Property test: both GX raster colours reach the PICA combiner for every
// channel setup (commit 4ecae88, "PAL data and dual-raster GX rendering"; P12).
//
// A dual-raster draw (a TEV stage reads raster channel 1) takes the lookup
// carrier of gx_command_draw.cpp: raster 0 is evaluated by
// planRasterColorChannel(regs,0,mask0) into the primary colour, raster 1 by
// planRasterColorChannel(regs,1,mask1) into two lookup UV pairs
// (native/color_lookup.hpp) that stage 0 of planRasterLookupMaterial adds into
// the combiner buffer; the original stages read raster 1 from that buffer.
//
// Properties:
// - P12-a channel controls, exhaustive over the space J3D/GXSetChanCtrl can
//   encode (material source, lighting on/off, 8-bit light mask, ambient source,
//   diffuse function, attenuation function: 18,432 tuples) for each raster
//   channel and each component (RGB, alpha): with complete lighting state the
//   channel plans, and its colour equals an independent GX reference (Dolphin's
//   lighting equations, double precision) on random vertices;
// - P12-b every raw 15-bit control word plans or refuses only for the reserved
//   diffuse function 3 with lighting on, and never crashes (32,768 x 2 x 2);
// - P12-c a channel's colour depends only on its own registers and vertex
//   colour: randomising the other channel's control, ambient, material and
//   vertex colour changes nothing (channel 1 never takes channel 0's state),
//   and components not requested stay zero;
// - P12-d raster 1 with numChans < 2 refuses (never substitutes channel 0);
// - P12-e the lookup carrier evaluates raster colours with the strictFinite
//   drawGxCommand passes (rasterCarrierStrictFinite(true), gx_raster_color.hpp),
//   the ordinary single-raster route (planRasterColor) without it. Whenever the
//   ordinary evaluation gives a colour the carrier must give the same colour,
//   and the carrier must never refuse what the ordinary route draws: lights
//   with all-zero distance coefficients (the game leaves such lights on in
//   Hyrule Castle) and vertices exactly at a light are generated on purpose.
//   This was counterexample I-RASTER-1 until P29 (the carrier planned with the
//   strict default and refused the whole draw: 2,940 refusals). Negative
//   control: `--old-carrier` evaluates the carrier as before the fix (strict)
//   and must fail with I-RASTER-1 counterexamples;
// - P12-f combiner: for random dual-raster TEV materials and, exhaustively, for
//   every raster selector pair, colour/alpha raster argument and the 256 raster
//   swap tables of a two-stage material, a lookup plan computes the GX TEV
//   result with raster 0 in the primary colour and raster 1 through the lookup
//   textures (material_equivalence.hpp reference), and rasterReadMask covers
//   every raster component the GX result depends on (so evaluating only the
//   masked components in the vertex loop is sound);
// - P12-g the lookup textures return every raster-1 byte pair exactly
//   (bilinear reconstruction at colorLookupUv, all 65,536 pairs per plane).
//
// What it does not cover: the glue in drawGxCommand itself (it is checked by
// source in Tools/3ds/test_raster_channels.py: channel 0 takes rasterReadMask[0]
// into the primary colour, channel 1 rasterReadMask[1] into the lookup UVs),
// PICA integer rounding and filtering on the console, and fog/indirect stages.
#include "material_equivalence.hpp"
#include "../runtime/gx_raster_color.hpp"
#include "../runtime/gx_vertex_decode.hpp"
#include "../runtime/gx_vertex_transform.hpp"
#include "../runtime/gx_commands.hpp"
#include "../native/color_lookup.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace dusk::native::gx;
using material_test::Color;
using material_test::Samples;

namespace {

struct Random {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return unsigned(next() % n); }
    double unit() { return double(next() >> 11) / double(1ull << 53); }
    double range(double a, double b) { return a + (b - a) * unit(); }
};

int failures = 0;
unsigned long long carrierRefusals = 0;  // I-RASTER-1 (fixed in P29): must stay 0
bool oldCarrier = false;                 // --old-carrier: the negative control
void fail(const char* what, unsigned long long seed, unsigned long long a, unsigned long long b, double x, double y) {
    if (++failures <= 25)
        std::printf("COUNTEREXAMPLE %s seed=%llu values=0x%llx 0x%llx %.9g %.9g\n", what, seed, a, b, x, y);
}

// ---------------------------------------------------------------- lighting
enum class Attn { spec, spot, none };  // GX_AF_SPEC, GX_AF_SPOT, GX_AF_NONE
struct Control {
    unsigned matSrc, enable, mask, ambSrc, diffuse;
    Attn attn;
};
// J3DColorChan::calcColorChanID / GXSetChanCtrl.
unsigned encode(const Control& c) {
    const unsigned diffuse = c.attn == Attn::spec ? 0 : c.diffuse;
    return c.matSrc | c.enable << 1 | (c.mask & 15) << 2 | c.ambSrc << 6 | diffuse << 7 |
           unsigned(c.attn != Attn::none) << 9 | unsigned(c.attn != Attn::spec) << 10 | (c.mask >> 4) << 11;
}

struct Light {
    std::array<double, 4> color;
    std::array<double, 3> position, direction, cosine, distance;
};
struct Setup {
    unsigned numChans = 2;
    std::array<std::array<unsigned, 2>, 2> control{};  // [alpha][channel]
    std::array<std::uint32_t, 2> ambient{}, material{};
    std::array<Light, 8> lights{};
};
struct Vertex {
    std::array<std::array<float, 4>, 2> color;
    std::array<float, 3> position, normal;
};

std::uint32_t rgba(Random& r) { return std::uint32_t(r.next()); }
std::uint32_t pack(const std::array<double, 4>& c) {
    std::uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i) v = v << 8 | std::uint32_t(std::lround(c[i] * 255));
    return v;
}
std::array<double, 3> unitVector(Random& r) {
    for (;;) {
        std::array<double, 3> v{r.range(-1, 1), r.range(-1, 1), r.range(-1, 1)};
        const double n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (n > .2 && n <= 1) return {v[0] / n, v[1] / n, v[2] / n};
    }
}
Light randomLight(Random& r, bool zeroDistance) {
    Light l{};
    for (auto& c : l.color) c = double(1 + r.below(255)) / 255;  // every component contributes
    for (auto& c : l.position) c = r.range(-200, 200);
    l.direction = unitVector(r);
    l.cosine = {r.range(.05, 1), r.range(-.5, 1), r.range(-.5, .5)};
    l.distance = zeroDistance ? std::array<double, 3>{0, 0, 0}
                              : std::array<double, 3>{r.range(.1, 2), r.range(0, .05), r.range(0, .001)};
    return l;
}
Setup randomSetup(Random& r, bool zeroDistanceLights) {
    Setup s{};
    for (auto& a : s.control)
        for (auto& c : a) c = encode({r.below(2), r.below(2), r.below(256), r.below(2), r.below(3), Attn(r.below(3))});
    for (auto& v : s.ambient) v = rgba(r);
    for (auto& v : s.material) v = rgba(r);
    for (unsigned i = 0; i < 8; ++i) s.lights[i] = randomLight(r, zeroDistanceLights && r.below(2));
    return s;
}
Vertex randomVertex(Random& r) {
    Vertex v{};
    for (auto& c : v.color)
        for (auto& x : c) x = float(r.below(256)) / 255;
    for (auto& x : v.position) x = float(r.range(-50, 50));
    const auto n = unitVector(r);
    for (unsigned i = 0; i < 3; ++i) v.normal[i] = float(n[i]);
    return v;
}

void install(const Setup& s, CommandRegisters& r) {
    r = {};
    auto word = [&](unsigned at, std::uint32_t v) { r.xf[at] = v; r.xfValid.set(at); };
    auto scalar = [&](unsigned at, double v) { word(at, std::bit_cast<std::uint32_t>(float(v))); };
    word(0x1009, s.numChans);
    for (unsigned ch = 0; ch < 2; ++ch) {
        word(0x100e + ch, s.control[0][ch]);
        word(0x1010 + ch, s.control[1][ch]);
        word(0x100a + ch, s.ambient[ch]);
        word(0x100c + ch, s.material[ch]);
    }
    for (unsigned i = 0; i < 8; ++i) {
        const auto& l = s.lights[i];
        const unsigned at = 0x600 + 16 * i;
        word(at + 3, pack(l.color));
        for (unsigned c = 0; c < 3; ++c) {
            scalar(at + 4 + c, l.cosine[c]);
            scalar(at + 7 + c, l.distance[c]);
            scalar(at + 10 + c, l.position[c]);
            scalar(at + 13 + c, l.direction[c]);
        }
    }
}
void decoded(const Vertex& v, DecodedVertex& d, TransformedVertex& t) {
    d = {};
    d.present = 1u << GX_VA_CLR0 | 1u << GX_VA_CLR1;
    for (unsigned ch = 0; ch < 2; ++ch)
        for (unsigned c = 0; c < 4; ++c) d.color[ch][c] = v.color[ch][c];
    t = {};
    for (unsigned c = 0; c < 3; ++c) {
        t.viewPosition[c] = v.position[c];
        t.viewNormal[c] = v.normal[c];
    }
    t.normalValid = true;
}

// Independent reference: Dolphin's LightingShaderGen equations on the decoded
// tuple (not the register bits), in double. A zero denominator gives n/0 = 1
// for n > 0, else 0 (the reference software renderer, see gx_raster_color.cpp).
std::array<double, 4> reference(const Setup& s, const std::array<Control, 2>& controls, unsigned ch, unsigned required, const Vertex& v) {
    std::array<double, 4> out{};
    auto byte = [](std::uint32_t word, unsigned c) { return double((word >> (24 - 8 * c)) & 255) / 255; };
    for (unsigned alpha = 0; alpha < 2; ++alpha) {
        if (!(required & (1u << alpha))) continue;
        const auto& k = controls[alpha];
        const unsigned first = alpha ? 3 : 0, last = alpha ? 4 : 3;
        std::array<double, 4> material{}, light{};
        for (unsigned c = first; c < last; ++c) {
            material[c] = k.matSrc ? double(v.color[ch][c]) : byte(s.material[ch], c);
            light[c] = k.ambSrc ? double(v.color[ch][c]) : byte(s.ambient[ch], c);
        }
        if (k.enable) {
            const unsigned diffuse = k.attn == Attn::spec ? 0 : k.diffuse;
            for (unsigned i = 0; i < 8; ++i) {
                if (!(k.mask & (1u << i))) continue;
                const auto& L = s.lights[i];
                std::array<double, 3> d{};
                double dist2 = 0;
                for (unsigned c = 0; c < 3; ++c) {
                    d[c] = double(float(L.position[c])) - double(v.position[c]);
                    dist2 += d[c] * d[c];
                }
                const double dist = std::sqrt(dist2);
                for (auto& c : d) c /= dist;
                auto dot = [](const auto& a, const auto& b) { return double(a[0]) * b[0] + double(a[1]) * b[1] + double(a[2]) * b[2]; };
                std::array<double, 3> lightDir{}, cosine{}, distance{};
                for (unsigned c = 0; c < 3; ++c) {
                    lightDir[c] = double(float(L.direction[c]));
                    cosine[c] = double(float(L.cosine[c]));
                    distance[c] = double(float(L.distance[c]));
                }
                double attn = 1;
                if (k.attn != Attn::none) {
                    double a, den;
                    if (k.attn == Attn::spot) {
                        a = std::max(0.0, dot(d, lightDir));
                        den = distance[0] + distance[1] * dist + distance[2] * dist2;
                    } else {
                        a = dot(v.normal, d) >= 0 ? std::max(0.0, dot(v.normal, lightDir)) : 0;
                        den = std::max(0.0, distance[0] + distance[1] * a + distance[2] * a * a);
                    }
                    const double num = cosine[0] + cosine[1] * a + cosine[2] * a * a;
                    attn = den == 0 ? (num > 0 ? 1 : 0) : std::max(0.0, num / den);
                }
                double weight = attn;
                if (diffuse == 1) weight *= dot(v.normal, d);
                if (diffuse == 2) weight *= std::max(0.0, dot(v.normal, d));
                for (unsigned c = first; c < last; ++c) light[c] += weight * L.color[c];
            }
            for (unsigned c = first; c < last; ++c) material[c] *= std::clamp(light[c], 0.0, 1.0);
        }
        for (unsigned c = first; c < last; ++c) out[c] = material[c];
    }
    return out;
}

bool evaluate(const CommandRegisters& r, unsigned ch, unsigned required, const Vertex& v, bool strict,
              std::array<float, 4>& out, RasterColorError& error) {
    RasterColorPlan plan;
    if (!planRasterColorChannel(r, ch, std::uint8_t(required), plan, &error, strict)) return false;
    DecodedVertex d;
    TransformedVertex t;
    decoded(v, d, t);
    return evaluateRasterColor(plan, d, out, &error, &t);
}

unsigned long long lightingChecks = 0, independenceChecks = 0, rawControls = 0, strictChecks = 0;

void checkChannel(Setup s, unsigned ch, unsigned alpha, const Control& k, Random& random, std::uint64_t seed) {
    s.control[alpha][ch] = encode(k);
    std::array<Control, 2> controls{};
    controls[alpha] = k;
    const unsigned required = 1u << alpha;
    CommandRegisters r;
    install(s, r);
    for (unsigned n = 0; n < 2; ++n) {
        const Vertex v = randomVertex(random);
        std::array<float, 4> out;
        RasterColorError error;
        ++lightingChecks;
        if (!evaluate(r, ch, required, v, true, out, error)) {
            fail("P12-a encodable control refused", seed, encode(k), ch * 2 + alpha, double(unsigned(error)), 0);
            continue;
        }
        const auto expected = reference(s, controls, ch, required, v);
        for (unsigned c = 0; c < 4; ++c) {
            const bool consumed = (c == 3) == (alpha == 1);
            if (!consumed && out[c] != 0) fail("P12-c unrequested component not zero", seed, encode(k), ch * 4 + c, out[c], 0);
            if (consumed && !(std::abs(double(out[c]) - expected[c]) <= 2e-4))
                fail("P12-a colour differs from the GX reference", seed, encode(k), ch * 4 + c, out[c], expected[c]);
        }
        // P12-c: the other channel's registers and vertex colour change nothing.
        Setup other = s;
        other.control[0][1 - ch] = std::uint32_t(random.next()) & 0x7fff;
        other.control[1][1 - ch] = std::uint32_t(random.next()) & 0x7fff;
        other.ambient[1 - ch] = rgba(random);
        other.material[1 - ch] = rgba(random);
        Vertex w = v;
        for (auto& x : w.color[1 - ch]) x = float(random.below(256)) / 255;
        CommandRegisters q;
        install(other, q);
        std::array<float, 4> again;
        ++independenceChecks;
        if (!evaluate(q, ch, required, w, true, again, error) || again != out)
            fail("P12-c channel read the other channel's state", seed, encode(k), ch * 2 + alpha, out[alpha ? 3 : 0], again[alpha ? 3 : 0]);
    }
}

// ---------------------------------------------------------------- combiner
unsigned long long materialsTried = 0, materialsPlanned = 0, materialSamples = 0, exhaustiveSetups = 0, exhaustivePlanned = 0;

Samples randomSamples(Random& r, unsigned n) {
    Samples in{};
    auto v = [&] { return n == 0 ? 0.0 : n == 1 ? 1.0 : double(r.below(256)) / 255; };
    for (auto& c : in.raster) c = v();
    for (auto& c : in.secondary) c = v();
    for (auto& map : in.texture)
        for (auto& uv : map)
            for (auto& c : uv) c = v();
    return in;
}

void checkPlan(const MaterialState& state, const PicaMaterialPlan& plan, Random& random, std::uint64_t seed, const char* where) {
    if (!material_test::referenceEvaluable(state)) return;
    for (unsigned n = 0; n < 48; ++n) {
        const auto in = randomSamples(random, n);
        const auto gx = material_test::gxEvaluate(state, in), pica = material_test::picaEvaluate(plan, in);
        ++materialSamples;
        for (unsigned c = 0; c < 4; ++c)
            if (!(std::abs(gx[c] - pica[c]) < 1e-9)) fail(where, seed, n, c, gx[c], pica[c]);
        // Mask soundness: components outside rasterReadMask do not matter.
        auto masked = in;
        for (unsigned ch = 0; ch < 2; ++ch) {
            auto& color = ch ? masked.secondary : masked.raster;
            if (!(plan.rasterReadMask[ch] & 1)) color[0] = color[1] = color[2] = random.unit();
            if (!(plan.rasterReadMask[ch] & 2)) color[3] = random.unit();
        }
        const auto again = material_test::gxEvaluate(state, masked);
        for (unsigned c = 0; c < 4; ++c)
            if (!(std::abs(gx[c] - again[c]) < 1e-9))
                fail("P12-f rasterReadMask misses a component the GX result reads", seed, plan.rasterReadMask[0] | plan.rasterReadMask[1] << 2, c, gx[c], again[c]);
    }
}

bool readsRaster1(const MaterialState& state) {
    bool read = false;
    for (unsigned i = 0; i < state.stageCount; ++i)
        if (state.stages[i].raster == 1) {
            for (auto id : state.stages[i].color) read |= id == 10 || id == 11;
            for (auto id : state.stages[i].alpha) read |= id == 5;
        }
    return read;
}

MaterialState baseMaterial(Random& r) {
    MaterialState m{};
    m.texgenCount = 1;
    m.channelCount = 2;
    m.colorValid = m.konstValid = m.swapValid = 15;
    for (auto& c : m.colors)
        for (auto& x : c) x = std::int16_t(r.below(256));
    for (auto& c : m.konst)
        for (auto& x : c) x = std::uint8_t(r.below(256));
    m.swaps[0] = {0, 1, 2, 3};
    for (unsigned t = 1; t < 4; ++t) {
        const auto b = std::uint8_t(r.below(4));
        m.swaps[t] = r.below(2) ? std::array<std::uint8_t, 4>{b, b, b, std::uint8_t(r.below(4))}
                                : std::array<std::uint8_t, 4>{0, 1, 2, std::uint8_t(r.below(4))};
    }
    for (auto& st : m.stages) {
        st.colorOp = {0, 0, 0, 1, 0};
        st.alphaOp = {0, 0, 0, 1, 0};
        st.texture = 0;
        st.coordinate = 0;
        st.raster = 7;
        st.konstColor = 12;
        st.konstAlpha = 16;
    }
    return m;
}

MaterialState randomMaterial(Random& r) {
    auto m = baseMaterial(r);
    m.stageCount = std::uint8_t(1 + r.below(4));
    constexpr std::uint8_t colorArgs[]{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 10, 11, 12, 14, 15, 15};
    constexpr std::uint8_t alphaArgs[]{0, 1, 2, 3, 4, 5, 5, 6, 7, 7};
    for (unsigned i = 0; i < m.stageCount; ++i) {
        auto& st = m.stages[i];
        for (auto& a : st.color) a = colorArgs[r.below(sizeof colorArgs)];
        for (auto& a : st.alpha) a = alphaArgs[r.below(sizeof alphaArgs)];
        constexpr std::uint8_t rasters[]{0, 1, 1, 7};
        st.raster = rasters[r.below(4)];
        st.rasterSwap = std::uint8_t(r.below(4));
        st.textureEnabled = r.below(2);
        st.konstColor = std::uint8_t(12 + r.below(20));
        st.konstAlpha = std::uint8_t(16 + r.below(16));
        for (auto* op : {&st.colorOp, &st.alphaOp}) {
            // Mostly the game's common form (add, no bias, scale 1, clamp, PREV);
            // the planner refuses most other operations in dual-raster plans.
            *op = {0, 0, 0, 1, 0};
            if (r.below(4) == 0) {
                op->operation = std::uint8_t(r.below(2));
                op->bias = std::uint8_t(r.below(3));
                op->scale = std::uint8_t(r.below(4));
                op->clamp = std::uint8_t(r.below(4) != 0);
            }
            if (i + 1 < m.stageCount && r.below(4) == 0) op->output = std::uint8_t(r.below(4));
        }
    }
    return m;
}

// Exhaustive raster setups of a two-stage material: stage 0 passes a raster
// colour/alpha through (D input), stage 1 multiplies it with the other raster.
void exhaustiveRasterSetups(Random& random) {
    for (unsigned r0 : {0u, 1u, 7u})
        for (unsigned r1 : {0u, 1u, 7u})
            for (unsigned arg0 : {10u, 11u})
                for (unsigned arg1 : {10u, 11u})
                    for (unsigned swizzle = 0; swizzle < 256; ++swizzle) {
                        auto m = baseMaterial(random);
                        m.stageCount = 2;
                        m.swaps[1] = {std::uint8_t(swizzle & 3), std::uint8_t(swizzle >> 2 & 3), std::uint8_t(swizzle >> 4 & 3), std::uint8_t(swizzle >> 6)};
                        auto& s0 = m.stages[0];
                        s0.raster = std::uint8_t(r0);
                        s0.rasterSwap = 1;
                        s0.color = {15, 15, 15, std::uint8_t(arg0)};
                        s0.alpha = {7, 7, 7, 5};
                        auto& s1 = m.stages[1];
                        s1.raster = std::uint8_t(r1);
                        s1.rasterSwap = 0;
                        s1.color = {15, 0, std::uint8_t(arg1), 15};
                        s1.alpha = {7, 0, 5, 7};
                        if (!readsRaster1(m)) continue;
                        ++exhaustiveSetups;
                        PicaMaterialPlan plan;
                        MaterialPlanError error;
                        if (!planRasterLookupMaterial(m, plan, &error)) continue;
                        ++exhaustivePlanned;
                        checkPlan(m, plan, random, swizzle | r0 << 8 | r1 << 12 | arg0 << 16 | arg1 << 20, "P12-f exhaustive setup: PICA differs from GX");
                    }
}

// ---------------------------------------------------------------- lookup
void lookupBytes() {
    constexpr std::array images{dusk::pica::colorLookupImage(0), dusk::pica::colorLookupImage(1)};
    auto texel = [&](unsigned plane, int x, int y, unsigned component) {
        x = std::clamp(x, 0, 7);
        y = 7 - std::clamp(y, 0, 7);
        constexpr unsigned spread[]{0, 1, 4, 5, 16, 17, 20, 21};
        return double(images[plane][4 * (spread[x] + 2 * spread[y]) + 3 - component]) / 255.;
    };
    auto sample = [&](unsigned plane, double u, double v, unsigned component) {
        const double x = u * 8 - .5, y = v * 8 - .5;
        const int ix = int(std::floor(x)), iy = int(std::floor(y));
        const double fx = x - ix, fy = y - iy;
        return (1 - fy) * ((1 - fx) * texel(plane, ix, iy, component) + fx * texel(plane, ix + 1, iy, component)) +
               fy * ((1 - fx) * texel(plane, ix, iy + 1, component) + fx * texel(plane, ix + 1, iy + 1, component));
    };
    for (unsigned a = 0; a < 256; ++a)
        for (unsigned b = 0; b < 256; ++b) {
            const float x = float(a) / 255, y = float(b) / 255;
            const auto uv = dusk::pica::colorLookupUv(x, y);
            // Plane 0 carries (R,G), plane 1 (B,A); stage 0 adds them.
            const double rg[2]{sample(0, uv[0], uv[1], 0) + sample(1, uv[0], uv[1], 0), sample(0, uv[0], uv[1], 1) + sample(1, uv[0], uv[1], 1)};
            const double ba[2]{sample(1, uv[0], uv[1], 2) + sample(0, uv[0], uv[1], 2), sample(1, uv[0], uv[1], 3)};
            if (std::abs(rg[0] - x) > 1e-6 || std::abs(rg[1] - y) > 1e-6 || std::abs(ba[0] - x) > 1e-6 || std::abs(ba[1] - y) > 1e-6)
                fail("P12-g lookup does not return the byte pair", 0, a, b, rg[0], rg[1]);
        }
}

}  // namespace

int main(int argc, char** argv) {
    unsigned seeds = 2000;
    for (int n = 1; n < argc; ++n) {
        if (std::strcmp(argv[n], "--old-carrier") == 0) oldCarrier = true;
        else seeds = unsigned(std::strtoul(argv[n], nullptr, 10));
    }
    // The diagnostic carrier keeps the strict evaluation; the lookup carrier does not.
    static_assert(rasterCarrierStrictFinite(false) && !rasterCarrierStrictFinite(true));
    const bool carrierStrict = oldCarrier ? true : rasterCarrierStrictFinite(true);
    Random random{0x51e3a7c1u};

    // P12-a/c: exhaustive over the encodable controls, per channel and component.
    unsigned long long controls = 0;
    for (unsigned ch = 0; ch < 2; ++ch)
        for (unsigned alpha = 0; alpha < 2; ++alpha)
            for (unsigned matSrc = 0; matSrc < 2; ++matSrc)
                for (unsigned enable = 0; enable < 2; ++enable)
                    for (unsigned mask = 0; mask < 256; ++mask)
                        for (unsigned ambSrc = 0; ambSrc < 2; ++ambSrc)
                            for (unsigned diffuse = 0; diffuse < 3; ++diffuse)
                                for (unsigned attn = 0; attn < 3; ++attn, ++controls) {
                                    const std::uint64_t seed = controls;
                                    Random local{seed * 0x9e3779b97f4a7c15ull + 11};
                                    const Setup s = randomSetup(local, false);
                                    checkChannel(s, ch, alpha, {matSrc, enable, mask, ambSrc, diffuse, Attn(attn)}, local, seed);
                                }

    // P12-b: every raw 15-bit control word.
    for (unsigned ch = 0; ch < 2; ++ch)
        for (unsigned alpha = 0; alpha < 2; ++alpha) {
            Random local{0xabcdefull + ch * 2 + alpha};
            Setup s = randomSetup(local, false);
            const Vertex v = randomVertex(local);
            for (unsigned word = 0; word < 0x8000; ++word, ++rawControls) {
                s.control[alpha][ch] = word;
                CommandRegisters r;
                install(s, r);
                std::array<float, 4> out;
                RasterColorError error{};
                const bool ok = evaluate(r, ch, 1u << alpha, v, false, out, error);
                const bool reserved = (word & 2) && ((word >> 7) & 3) == 3;
                if (ok == reserved) fail("P12-b raw control planned/refused unexpectedly", word, word, ch * 2 + alpha, double(unsigned(error)), 0);
                if (!ok && error != RasterColorError::lighting) fail("P12-b raw control refused for another reason", word, word, unsigned(error), 0, 0);
            }
        }

    // P12-d: raster 1 needs numChans 2.
    for (unsigned numChans = 0; numChans < 4; ++numChans) {
        Random local{numChans + 99};
        Setup s = randomSetup(local, false);
        s.numChans = numChans;
        CommandRegisters r;
        install(s, r);
        std::array<float, 4> out;
        RasterColorError error{};
        for (unsigned required = 1; required < 4; ++required) {
            const bool ok1 = evaluate(r, 1, required, randomVertex(local), true, out, error);
            if (ok1 != (numChans == 2)) fail("P12-d raster 1 with numChans != 2", numChans, required, ok1, 0, 0);
            const bool ok0 = evaluate(r, 0, required, randomVertex(local), true, out, error);
            if (ok0 != (numChans == 1 || numChans == 2)) fail("P12-d raster 0 with numChans out of 1..2", numChans, required, ok0, 0, 0);
        }
    }

    // P12-e: the lookup carrier against the ordinary evaluation, random setups
    // with some all-zero distance lights, and vertices sometimes at a light.
    unsigned long long refusedZeroDistance = 0, refusedAtLight = 0, casesAtLight = 0;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        Random local{seed * 0xd1b54a32d192ed03ull + 5};
        const Setup s = randomSetup(local, seed % 2 == 0);
        CommandRegisters r;
        install(s, r);
        for (unsigned n = 0; n < 8; ++n) {
            Vertex v = randomVertex(local);
            const bool atLight = local.below(16) == 0;
            if (atLight) {
                ++casesAtLight;
                for (unsigned c = 0; c < 3; ++c) v.position[c] = float(s.lights[local.below(8)].position[c]);
            }
            const unsigned ch = local.below(2), required = 1 + local.below(3);
            std::array<float, 4> ordinary, carrier;
            RasterColorError e1{}, e2{};
            ++strictChecks;
            if (!evaluate(r, ch, required, v, false, ordinary, e1)) continue;
            if (!evaluate(r, ch, required, v, carrierStrict, carrier, e2)) {
                ++carrierRefusals;
                ++failures;
                (atLight ? refusedAtLight : refusedZeroDistance)++;
                if (carrierRefusals <= 3)
                    std::printf("COUNTEREXAMPLE I-RASTER-1 seed=%llu channel=%u required=%u: the ordinary route gives (%.4f %.4f %.4f %.4f), the lookup carrier refuses the draw (%s)%s\n",
                                static_cast<unsigned long long>(seed), ch, required, ordinary[0], ordinary[1], ordinary[2], ordinary[3],
                                rasterColorErrorText(e2), atLight ? ", vertex at a light" : ", a light with zero distance coefficients");
                continue;
            }
            if (carrier != ordinary) fail("P12-e carrier colour differs from the ordinary route", seed, ch, required, carrier[0], ordinary[0]);
        }
    }

    // P12-f: combiner, random materials and the exhaustive raster setups.
    for (std::uint64_t seed = 1; seed <= seeds * 20; ++seed) {
        Random local{seed * 0x2545f4914f6cdd1dull + 9};
        const auto m = randomMaterial(local);
        if (!readsRaster1(m)) continue;
        ++materialsTried;
        PicaMaterialPlan plan;
        MaterialPlanError error;
        if (!planRasterLookupMaterial(m, plan, &error)) continue;
        ++materialsPlanned;
        checkPlan(m, plan, local, seed, "P12-f random material: PICA differs from GX");
    }
    exhaustiveRasterSetups(random);

    // P12-g
    lookupBytes();

    std::printf("raster channel properties: %llu encodable controls (%llu colour checks, %llu independence checks), %llu raw control words, "
                "%llu strict/ordinary checks, %llu dual-raster materials planned of %llu (%llu samples), exhaustive raster setups %llu planned of %llu, "
                "65536 lookup byte pairs, %d counterexamples; I-RASTER-1%s: %llu carrier refusals (%llu zero-distance lights, %llu vertices at a light; %llu cases at a light)\n",
                controls, lightingChecks, independenceChecks, rawControls, strictChecks, materialsPlanned, materialsTried, materialSamples,
                exhaustivePlanned, exhaustiveSetups, failures, oldCarrier ? " (negative control: carrier as before P29)" : "",
                carrierRefusals, refusedZeroDistance, refusedAtLight, casesAtLight);
    return failures ? 1 : 0;
}
