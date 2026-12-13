// I-HUD-16 part A (docs/INVARIANTS.md, protocol item P19): the uniform words a
// retained 2D screen's draw sends depend only on what its key covers.
//
// Console counterexample (screen-tape.txt v, cases 82, 90, 112): a recording
// and a fresh draw of a screen under an equal fingerprint and an equal
// gx::screenBankKey differed in uniform rows 3 and 4 (PICA register 0x2c1):
// 2D panes are drawn on the multi-texture rigid route (unlit), whose first
// matrix takes six rows, three position rows and three normal rows, and the
// normal rows were read from the XF normal matrix memory (0x400 + 3 x index).
// A 2D pane never loads a normal matrix: the rows held whatever the 3D scene
// left in the slot (the camera's turn, the last model's normal matrix). The
// key leaves the matrix memory out (P42), the fingerprint mixes only the
// projection and viewport words of XF, so a replay sent stale rows.
//
// The test runs the real planner (gx_rigid_vertex.hpp planRigidMultiVertex,
// gx_vertex_transform.cpp) and the real key (gx_commands.cpp screenBankKey)
// over random 2D draw banks P1 and P2 that differ only in the normal matrix
// memory (as two pictures between which the 3D scene moved):
//   1. screenBankKey(P1) == screenBankKey(P2) (the key cannot see it);
//   2. for draws that read no normal (unlit, lit by ambient alone) the plans
//      of P1 and P2 are equal row for row, bit for bit: what a replay of P1's
//      recording sends is what a fresh draw under P2 sends (exact);
//   3. control: lit draws still take the normal rows from the registers;
//   4. negative control: the rule before P19 (old_place.inc, the function
//      text with the P19 line taken out by Tools/3ds/test_screen_key_inputs.py)
//      gives different rows 3-5 under an equal key: the console's stale replay.
// The runner then executes the assembled vertex programs on the old and the
// new rows (pica_vertex_interp.py) to show the stale rows never reached an
// output (no pixel differed) and the zero rows change no output either.
#include "../runtime/gx_commands.hpp"
#include "../runtime/gx_compact_cache.hpp"
#include "../runtime/gx_vertex_decode.hpp"
#include "../runtime/gx_vertex_transform.hpp"
#include "../runtime/gx_rigid_vertex.hpp"
#include "../runtime/gx_vertex_variant.hpp"
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

using namespace dusk::native::gx;
extern "C" void OSPanic(const char*, int, const char* message, ...) { throw std::runtime_error(message); }
extern "C" void DCFlushRange(void*, u32) {}

namespace dusk::native::gx::old_rule {
// placeRigidMatrix as it was before P19 (extracted and changed by the runner).
#include "old_place.inc"
}

namespace {
struct Random {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    float uniform(float a, float b) { return a + (b - a) * float(next() >> 40) / float(1u << 24); }
    unsigned below(unsigned n) { return unsigned(next() % n); }
    bool chance(unsigned percent) { return below(100) < percent; }
};
void setf(CommandRegisters& r, unsigned at, float v) { r.xf[at] = std::bit_cast<u32>(v); r.xfValid.set(at); }
using Rows = std::array<std::array<float, 4>, 94>;
bool sameRows(const Rows& a, const Rows& b, unsigned& first) {
    for (unsigned row = 0; row < 94; ++row)
        for (unsigned c = 0; c < 4; ++c)
            if (std::bit_cast<u32>(a[row][c]) != std::bit_cast<u32>(b[row][c])) { first = row; return false; }
    return true;
}
// The normal matrix memory as the 3D scene leaves it: most words valid,
// rotations and scales of either sign, now and then exactly 1 or 0.
void sceneNormals(CommandRegisters& r, Random& rng) {
    for (unsigned at = 0x400; at < 0x45a; ++at) {
        if (rng.chance(5)) { r.xfValid.reset(at); r.xf[at] = 0; continue; }
        const unsigned kind = rng.below(10);
        setf(r, at, kind == 0 ? 1.f : kind == 1 ? 0.f : rng.uniform(-1.5f, 1.5f));
    }
}
// P2's normal memory against P1's: a camera that turned a little (words a few
// units in the last place away), another model drawn last (new values), or
// words left invalid.
void moveScene(CommandRegisters& r, Random& rng) {
    const unsigned how = rng.below(3);
    for (unsigned at = 0x400; at < 0x45a; ++at) {
        if (how == 0 && r.xfValid[at]) {
            const u32 w = r.xf[at];
            r.xf[at] = w + u32(rng.below(31)) - 15u;
        } else if (how == 1 && rng.chance(60)) {
            setf(r, at, rng.uniform(-1.5f, 1.5f));
        } else if (how == 2 && rng.chance(20)) {
            r.xfValid.reset(at); r.xf[at] = 0;
        }
    }
}
// A J2D pane's draw state (J2DOrthoGraph::setPort, J2DPane::draw): an ortho
// projection, the pane's global matrix in PNMTX0, TEX0 through an identity
// texgen, no normal matrix loaded by the pane.
CommandRegisters paneBank(Random& rng) {
    CommandRegisters r{};
    const float width = rng.chance(50) ? 608.f : 640.f, height = 448.f;
    const std::array<float, 6> ortho{2.f / width, -1.f + rng.uniform(-.01f, .01f), -2.f / height, 1.f, -1.f / 10000.f, -.5f};
    for (unsigned i = 0; i < 6; ++i) setf(r, 0x1020 + i, ortho[i]);
    r.xf[0x1026] = 1; r.xfValid.set(0x1026);
    for (unsigned i = 0; i < 6; ++i) setf(r, 0x101a + i, std::array{160.f, -120.f, 0.f, 502.f, 462.f, 16777215.f}[i]);
    r.xf[0x103f] = 1; r.xfValid.set(0x103f);
    for (unsigned c = 0; c < 3; ++c) {
        r.xf[0x1040 + c] = 5u << 7; r.xfValid.set(0x1040 + c);
        r.xf[0x1050 + c] = 61; r.xfValid.set(0x1050 + c);
    }
    const float angle = rng.chance(70) ? 0.f : rng.uniform(-3.14159f, 3.14159f);
    const float sx = rng.uniform(.25f, 2.f), sy = rng.uniform(.25f, 2.f);
    const std::array<float, 12> m{sx * std::cos(angle), -sy * std::sin(angle), 0, rng.uniform(0, 608),
                                  sx * std::sin(angle), sy * std::cos(angle), 0, rng.uniform(0, 448), 0, 0, 1, rng.uniform(-1, 0)};
    for (unsigned k = 0; k < 12; ++k) setf(r, k, m[k]);
    r.matrixIndex[0] = 0 | (60u << 6) | (60u << 12) | (60u << 18) | (60u << 24);
    r.matrixIndexValid.set(0);
    sceneNormals(r, rng);
    return r;
}
// 0 unlit (vertex or material colour), 1 lit by its ambient alone, 2 lit by a
// light (control: the normal rows are read).
bool plan(const CommandRegisters& r, unsigned kind, unsigned textures, Random& rng, RigidVertexPlan& out) {
    RasterColorPlan color{};
    color.material = {rng.uniform(0, 1), rng.uniform(0, 1), rng.uniform(0, 1), 1};
    color.ambient = {rng.uniform(0, 1), rng.uniform(0, 1), rng.uniform(0, 1), 1};
    color.required = 1;
    color.vertex = std::uint8_t(rng.below(2));
    if (kind >= 1) {
        color.lit = 1;
        color.channels[0] = {std::uint8_t(kind == 2 ? 1 : 0), 2, 1};
        color.lights[0].color = {.6f, .5f, .4f, 1};
        color.lights[0].position = {10, 20, -30};
        color.lights[0].direction = {0, 0, 1};
        color.lights[0].cosine = {1, 0, 0};
        color.lights[0].distance = {1, 0, 0};
    }
    PicaMaterialPlan material{};
    material.textureCount = std::uint8_t(textures);
    for (unsigned u = 0; u < textures; ++u) material.textures[u] = {std::uint8_t(u), 0};
    DecodedVertex first{};
    first.present = (1u << GX_VA_POS) | (1u << GX_VA_CLR0) | (1u << GX_VA_TEX0);
    if (kind == 2) { first.present |= 1u << GX_VA_NRM; first.normalCount = 1; }
    VertexTransformPlan transform;
    VertexTransformError error{};
    if (!planVertexTransform(r, std::uint8_t(textures ? 1 : 0), transform, &error)) return false;
    const std::array<std::array<float, 2>, 3> scales{{{1, 1}, {1, 1}, {1, 1}}};
    return planRigidMultiVertex(r, first, transform, color, VertexFogPlan{}, false, 400, material, textures, scales, -1, out);
}
// The rule before P19 on the same plan: the first matrix placed again.
bool oldRows(const CommandRegisters& r, const RigidVertexPlan& now, Rows& rows) {
    RigidVertexPlan p{};
    p.multiTexture = now.multiTexture; p.normalsUnused = now.normalsUnused; p.pairedUnits = now.pairedUnits;
    p.multiRowUnits = now.multiRowUnits; p.projectedTexture = now.projectedTexture;
    p.matrixOffsets.fill(-1); p.normalOffsets.fill(-1);
    if (!old_rule::placeRigidMatrix<false>(r, 0, p)) return false;
    rows = now.uniforms;
    for (unsigned row = 0; row < 6; ++row) rows[row] = p.uniforms[row];
    return true;
}
void printRows(const Rows& rows) {
    std::printf("[");
    for (unsigned row = 0; row < 94; ++row)
        std::printf("%s[%.9g,%.9g,%.9g,%.9g]", row ? "," : "", double(rows[row][0]), double(rows[row][1]), double(rows[row][2]),
                    double(rows[row][3]));
    std::printf("]");
}
}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 20000;
    const unsigned keep = argc > 2 ? unsigned(std::strtoul(argv[2], nullptr, 10)) : 240;
    unsigned planned[3]{}, refused[3]{}, keyEqual = 0, exact = 0, failures = 0, litRead = 0, oldStale = 0, oldRefused = 0,
             oldStaleRow3 = 0, kept = 0;
    std::printf("{\"cases\":[");
    for (unsigned seed = 1; seed <= seeds; ++seed) {
        Random rng{0x9e3779b97f4a7c15ull * seed};
        const unsigned kind = seed % 3, textures = rng.below(3);
        const CommandRegisters p1 = paneBank(rng);
        CommandRegisters p2 = p1;
        moveScene(p2, rng);
        if (screenBankKey(p1) != screenBankKey(p2)) {
            std::fprintf(stderr, "seed %u: the key saw the normal matrix memory\n", seed);
            ++failures;
            continue;
        }
        ++keyEqual;
        Random colors{seed};
        Random colors2 = colors;
        RigidVertexPlan a{}, b{};
        const bool okA = plan(p1, kind, textures, colors, a), okB = plan(p2, kind, textures, colors2, b);
        if (kind < 2 && okA != okB) {
            std::fprintf(stderr, "COUNTEREXAMPLE seed %u: kind %u planned under one bank only\n", seed, kind);
            ++failures;
            continue;
        }
        if (!okA || !okB) { ++refused[kind]; continue; }
        ++planned[kind];
        unsigned row = 0;
        if (kind == 2) {
            // Control: a lit draw reads its normal matrix (rows 3-5 = XF 0x400-0x408).
            for (unsigned n = 0; n < 9; ++n)
                if (std::bit_cast<u32>(a.uniforms[3 + n / 3][n % 3]) != p1.xf[0x400 + n]) {
                    std::fprintf(stderr, "seed %u: a lit draw lost its normal rows\n", seed);
                    ++failures;
                    break;
                }
            ++litRead;
            continue;
        }
        if (!a.normalsUnused) { std::fprintf(stderr, "seed %u: kind %u not normalsUnused\n", seed, kind); ++failures; continue; }
        if (!sameRows(a.uniforms, b.uniforms, row) || a.lights != b.lights) {
            std::fprintf(stderr, "COUNTEREXAMPLE seed %u kind %u: equal key, row %u differs (%08lx/%08lx)\n", seed, kind, row,
                         static_cast<unsigned long>(std::bit_cast<u32>(a.uniforms[row][0])),
                         static_cast<unsigned long>(std::bit_cast<u32>(b.uniforms[row][0])));
            ++failures;
            continue;
        }
        ++exact;
        for (unsigned r = 3; r < 6; ++r)
            if (a.uniforms[r] != std::array<float, 4>{}) { std::fprintf(stderr, "seed %u: normal row %u not zero\n", seed, r); ++failures; }
        Rows old1{}, old2{};
        if (!oldRows(p1, a, old1) || !oldRows(p2, b, old2)) { ++oldRefused; continue; }
        // The new rows equal the old ones but for the normal rows.
        for (unsigned r = 0; r < 94; ++r)
            if (r < 3 || r > 5)
                for (unsigned c = 0; c < 4; ++c)
                    if (std::bit_cast<u32>(old1[r][c]) != std::bit_cast<u32>(a.uniforms[r][c])) {
                        std::fprintf(stderr, "seed %u: row %u changed by P19\n", seed, r);
                        ++failures;
                    }
        const bool stale = !sameRows(old1, old2, row);
        if (stale) {
            ++oldStale;
            oldStaleRow3 += row == 3;
            if (oldStale == 1)
                std::fprintf(stderr, "NEGATIVE CONTROL seed %u: the rule before P19, equal screenBankKey %016llx, recorded row %u %08lx, fresh %08lx (register 0x2c1)\n",
                             seed, static_cast<unsigned long long>(screenBankKey(p1)), row,
                             static_cast<unsigned long>(std::bit_cast<u32>(old1[row][0])),
                             static_cast<unsigned long>(std::bit_cast<u32>(old2[row][0])));
        }
        if (kept < keep && (stale || kept < keep / 4)) {
            const unsigned variant = vertexVariantFor(vertexPlanKey(a.uniforms, a.lights, false));
            const unsigned oldVariant = vertexVariantFor(vertexPlanKey(old1, a.lights, false));
            std::printf("%s{\"seed\":%u,\"kind\":%u,\"lights\":%u,\"variant\":%u,\"oldVariant\":%u,\"new\":", kept ? "," : "", seed, kind,
                        a.lights, variant, oldVariant);
            printRows(a.uniforms);
            std::printf(",\"old1\":");
            printRows(old1);
            std::printf(",\"old2\":");
            printRows(old2);
            std::printf("}");
            ++kept;
        }
    }
    std::printf("],\"summary\":{\"seeds\":%u,\"keyEqual\":%u,\"unlit\":%u,\"ambientOnly\":%u,\"lit\":%u,\"refused\":[%u,%u,%u],"
                "\"exact\":%u,\"litRead\":%u,\"oldStale\":%u,\"oldStaleRow3\":%u,\"oldRefused\":%u,\"failures\":%u}}\n",
                seeds, keyEqual, planned[0], planned[1], planned[2], refused[0], refused[1], refused[2], exact, litRead, oldStale,
                oldStaleRow3, oldRefused, failures);
    std::fprintf(stderr, "I-HUD-16 normal rows: %u screens drawn over two banks with an equal key; %u unlit and %u ambient-only plans exact (old rule: %u stale, %u of them first in row 3); %u lit controls read their rows; failures=%u\n",
                 keyEqual, planned[0], planned[1], oldStale, oldStaleRow3, litRead, failures);
    return failures ? 1 : 0;
}
