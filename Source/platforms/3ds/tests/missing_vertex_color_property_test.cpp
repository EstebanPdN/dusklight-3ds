// Property test of absent vertex colours (I-PICA-15, protocol.md P23): a
// lighting channel that reads a vertex colour the format does not carry
// draws the colour rasterVertexColor gives (runtime/gx_raster_color.hpp:
// CLR1 for channel 0 when CLR0 is absent, else Dolphin's opaque white),
// and is never refused for it. Before 2026-11-16 such draws were refused
// (Darkhammer's room, D_MN11B r49, was left out whole).
//
// Random formats (fixed seeds, xorshift32): POS and NRM and TEX0 indexed,
// CLR0 and CLR1 each present or absent, RGBA8 or RGB8, and plans whose
// channel 0 reads the vertex colour for RGB, alpha, both, or the ambient.
// For every vertex the routes the game has must agree with the reference
// rasterVertexColor over the generic decoder (decodeVertex):
// 1. evaluateRasterColor (CPU vertex route): succeeds, and lights as a vertex
//    that carries the reference as its CLR0;
// 2. packRigidVertex (single-texture rigid records): succeeds, same colour;
// 3. decodeCompactRigidBatchMT (the multi-texture compact records that carry
//    most draws, gx_rigid_decode.cpp): succeeds (no reject), and the record
//    colour is the reference's bytes for every component the plan reads;
// 4. decodeCompactRigidBatch (single-texture compact records): it may refuse
//    a format with CLR1 (the route falls back, the draw is not refused);
//    when it decodes, the same bytes.
// Tools/3ds/test_missing_vertex_color.py also builds this test against the
// multi-texture decoder before the 2026-12-04 fix (CLR1 left unread there:
// white) and requires that build to fail (negative control).
#include "../runtime/gx_vertex_decode.hpp"
#include "../runtime/gx_rigid_vertex.hpp"
#include "../runtime/gx_raster_color.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
namespace gx = dusk::native::gx;
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using aurora::gx::dl::VtxLayout;

u32 state = 1;
u32 next() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

constexpr unsigned vertexCount = 24, arrayCount = 17;

struct Fixture {
    std::vector<u8> positions, normals, colors[2], uv, packed;
    gx::VertexArrays arrays{};
    gx::VertexDecodePlan plan;
    bool clr[2]{};
    GXCompType colorType[2]{GX_RGBA8, GX_RGBA8};
    bool make(bool clr0, bool clr1) {
        clr[0] = clr0;
        clr[1] = clr1;
        VtxLayout layout{};
        unsigned cursor = 0;
        std::vector<GXVtxAttrFmtList> formats;
        auto add = [&](GXAttr attr, GXCompCnt cnt, GXCompType type, u8 fraction) {
            layout.attrs[attr] = {u8(cursor++), 1, GX_INDEX8};
            formats.push_back({attr, cnt, type, fraction});
        };
        add(GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
        add(GX_VA_NRM, GX_NRM_XYZ, GX_S16, 14);
        for (unsigned c = 0; c < 2; ++c)
            if (clr[c]) {
                colorType[c] = next() & 1 ? GX_RGBA8 : GX_RGB8;
                add(GXAttr(GX_VA_CLR0 + c), colorType[c] == GX_RGBA8 ? GX_CLR_RGBA : GX_CLR_RGB, colorType[c], 0);
            }
        add(GX_VA_TEX0, GX_TEX_ST, GX_S16, 8);
        layout.stride = cursor;
        if (!gx::planVertexDecode(layout, formats, plan)) return false;
        for (unsigned i = 0; i < arrayCount; ++i) {
            for (unsigned c = 0; c < 3; ++c) {
                const float v = float(int(next() % 2001) - 1000) * 0.25f;
                const auto* b = reinterpret_cast<const u8*>(&v);
                positions.insert(positions.end(), b, b + 4);
            }
            for (unsigned c = 0; c < 3; ++c) {
                const std::int16_t v = std::int16_t(int(next() % 30001) - 15000);
                const auto* b = reinterpret_cast<const u8*>(&v);
                normals.insert(normals.end(), b, b + 2);
            }
            for (unsigned k = 0; k < 2; ++k)
                for (unsigned c = 0; c < (colorType[k] == GX_RGBA8 ? 4u : 3u); ++c) colors[k].push_back(u8(next()));
            for (unsigned c = 0; c < 2; ++c) {
                const std::int16_t v = std::int16_t(int(next() % 2001) - 1000);
                const auto* b = reinterpret_cast<const u8*>(&v);
                uv.insert(uv.end(), b, b + 2);
            }
        }
        arrays[GX_VA_POS] = {positions, 12, true};
        arrays[GX_VA_NRM] = {normals, 6, true};
        for (unsigned k = 0; k < 2; ++k)
            if (clr[k]) arrays[GX_VA_CLR0 + k] = {colors[k], colorType[k] == GX_RGBA8 ? 4u : 3u, true};
        arrays[GX_VA_TEX0] = {uv, 4, true};
        for (unsigned n = 0; n < vertexCount; ++n)
            for (unsigned a = 0; a < cursor; ++a) packed.push_back(u8(next() % arrayCount));
        return true;
    }
};

gx::RasterColorPlan colorPlan(unsigned vertex, unsigned ambientVertex) {
    gx::RasterColorPlan c;
    c.material = {0.25f, 0.5f, 0.75f, 0.5f};
    c.required = u8(vertex | ambientVertex | 1);
    c.vertex = u8(vertex);
    c.ambientVertex = u8(ambientVertex);
    c.lit = u8(ambientVertex);  // an ambient vertex colour belongs to a lit channel (no lights here)
    c.rasterChannel = 0;
    return c;
}
gx::RigidVertexPlan rigidPlan(bool multi, const gx::RasterColorPlan& color) {
    gx::RigidVertexPlan p;
    p.color = color;
    p.multiTexture = multi;
    p.matrixOffsets.fill(-1);
    p.normalOffsets.fill(-1);
    p.matrixOffsets[0] = 0;
    p.normalOffsets[0] = 3;
    p.matrices = 1;
    p.lights = 1;
    if (multi) {
        gx::multiRole(p, 0) = 1;
        p.unitSource = {0, 0, 0};
    }
    return p;
}
u8 byteOf(float v) { return u8(std::lround(v * 255.f)); }

}  // namespace

int main(int argc, char** argv) {
    const unsigned cases = argc > 1 ? unsigned(std::atoi(argv[1])) : 4000;
    const u32 seed = 0xc01022edu;
    state = seed;
    unsigned long long vertices = 0, absentReads = 0, clr1Reads = 0, stRefusals = 0, failures = 0;
    unsigned formats[4]{};
    auto report = [&](unsigned index, const char* route, const char* what, unsigned n, unsigned fmt, unsigned vertex,
                      unsigned ambient) {
        if (++failures <= 12)
            std::printf("COUNTEREXAMPLE seed=0x%x case=%u vertex=%u route=%s: %s (CLR0=%u CLR1=%u vertex=%u ambientVertex=%u)\n",
                        seed, index, n, route, what, fmt & 1, fmt >> 1, vertex, ambient);
    };
    for (unsigned index = 0; index < cases; ++index) {
        const unsigned fmt = next() % 4;  // bit 0 CLR0, bit 1 CLR1
        const unsigned vertex = next() % 4, ambient = next() % 2;
        if (!vertex && !ambient) continue;
        Fixture f;
        if (!f.make(fmt & 1, fmt & 2)) {
            report(index, "plan", "planVertexDecode refused the format", 0, fmt, vertex, ambient);
            continue;
        }
        ++formats[fmt];
        const auto color = colorPlan(vertex, ambient);
        const unsigned reads = vertex | ambient;  // bit 0 RGB, bit 1 alpha
        // 3. Multi-texture compact records.
        std::vector<gx::GpuVertex> mt(vertexCount);
        auto multi = rigidPlan(true, color);
        const bool mtDecoded = gx::decodeCompactRigidBatchMT(f.plan, f.packed, f.arrays, mt, multi, gx::CompactMTStorage::arena);
        if (!mtDecoded) report(index, "multi-texture compact", "decode refused", 0, fmt, vertex, ambient);
        // 4. Single-texture compact records.
        std::vector<gx::GpuVertex> st(vertexCount);
        auto single = rigidPlan(false, color);
        const bool stDecoded = gx::decodeCompactRigidBatch(f.plan, f.packed, f.arrays, st, {1.f, 1.f}, single);
        if (!stDecoded) {
            ++stRefusals;
            if (!(fmt & 2)) report(index, "single-texture compact", "decode refused a format without CLR1", 0, fmt, vertex, ambient);
        }
        for (unsigned n = 0; n < vertexCount; ++n) {
            gx::DecodedVertex v;
            if (!gx::decodeVertex(f.plan, std::span<const u8>(f.packed).subspan(n * f.plan.packedStride()), f.arrays, v)) {
                report(index, "reference", "decodeVertex failed", n, fmt, vertex, ambient);
                continue;
            }
            ++vertices;
            const float* reference = gx::rasterVertexColor(v, 0);
            absentReads += !(fmt & 1);
            clr1Reads += fmt == 2;
            // 1. CPU vertex route: the same result as a vertex that carries
            // the reference colour as its CLR0.
            std::array<float, 4> out{}, carried{};
            auto equivalent = v;
            equivalent.present |= 1u << GX_VA_CLR0;
            std::memcpy(equivalent.color[0], reference, sizeof(equivalent.color[0]));
            gx::RasterColorError error{};
            if (!gx::evaluateRasterColor(color, v, out, &error)) report(index, "CPU", "evaluateRasterColor refused", n, fmt, vertex, ambient);
            else if (!gx::evaluateRasterColor(color, equivalent, carried) || out != carried)
                report(index, "CPU", "colour differs from a vertex carrying rasterVertexColor's", n, fmt, vertex, ambient);
            // 2. Single-texture rigid records.
            gx::GpuVertex packed{};
            if (!gx::packRigidVertex(single, v, {1.f, 1.f}, packed)) report(index, "rigid", "packRigidVertex refused", n, fmt, vertex, ambient);
            else
                for (unsigned c = 0; c < 4; ++c)
                    if ((reads & (c == 3 ? 2 : 1)) && packed.color[c] != reference[c])
                        report(index, "rigid", "colour is not rasterVertexColor's", n, fmt, vertex, ambient);
            // 3 and 4: the record colour bytes.
            auto compare = [&](const char* route, const u8* record) {
                for (unsigned c = 0; c < 4; ++c)
                    if ((reads & (c == 3 ? 2 : 1)) && record[c] != byteOf(reference[c])) {
                        char what[96];
                        std::snprintf(what, sizeof(what), "record component %u is %u, rasterVertexColor gives %u", c, record[c],
                                      byteOf(reference[c]));
                        report(index, route, what, n, fmt, vertex, ambient);
                        return;
                    }
            };
            if (mtDecoded) {
                gx::CompactRigidVertexMT record;
                std::memcpy(&record, reinterpret_cast<const u8*>(mt.data()) + n * sizeof(record), sizeof(record));
                compare("multi-texture compact", record.color.data());
            }
            if (stDecoded) {
                gx::CompactRigidVertex record;
                std::memcpy(&record, reinterpret_cast<const u8*>(st.data()) + n * sizeof(record), sizeof(record));
                compare("single-texture compact", record.color.data());
            }
        }
    }
    std::printf("missing vertex colour property: %llu vertices in %u formats (none=%u CLR0=%u CLR1=%u both=%u), "
                "reads without CLR0=%llu (of them CLR1 only=%llu), single-texture compact fallbacks=%llu, failures=%llu\n",
                vertices, formats[0] + formats[1] + formats[2] + formats[3], formats[0], formats[1], formats[2], formats[3],
                absentReads, clr1Reads, stRefusals, failures);
    return failures ? 1 : 0;
}
