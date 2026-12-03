// Mac-only unit test of the level-of-detail pieces that need no disc
// (Tools/3ds/model_lod.py --unit): the simplifier keeps every promise its
// header makes on small meshes whose answer is known, and the runtime's
// record parser refuses every malformed record it is shown.
#include "model_lod_batches.hpp"
#include "model_lod_simplify.hpp"
#include "model_lod_join.hpp"
#include "model_lod_warp.hpp"
#include "../../Source/platforms/3ds/runtime/model_lod_store.hpp"
#include <cassert>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <set>
#include <vector>

using namespace modellod;

namespace {
// An n x n grid of quads on z = height(x, y), one record per point.
Mesh grid(unsigned n, double (*height)(double, double)) {
    Mesh m;
    for (unsigned y = 0; y <= n; ++y)
        for (unsigned x = 0; x <= n; ++x) {
            m.position.push_back({double(x), double(y), height(x, y)});
            m.skin.push_back(0);
            m.locked.push_back(0);
            m.normal.push_back({0, 0, 1});
            m.color.push_back({1, 1, 1, 1});
        }
    for (unsigned y = 0; y < n; ++y)
        for (unsigned x = 0; x < n; ++x) {
            const std::uint32_t a = y * (n + 1) + x, b = a + 1, c = a + n + 1, d = c + 1;
            m.triangles.push_back({a, b, d});
            m.triangles.push_back({a, d, c});
        }
    return m;
}
double flat(double, double) { return 0; }
double bumpy(double x, double y) { return ((int(x) * 7 + int(y) * 13) % 5) * 0.3; }
std::set<std::uint32_t> used(const Level& l) {
    std::set<std::uint32_t> v;
    for (const auto& t : l.triangles) v.insert(t.begin(), t.end());
    return v;
}
void putLe(std::vector<std::uint8_t>& o, std::uint64_t v, unsigned bytes) { for (unsigned i = 0; i < bytes; ++i) o.push_back(std::uint8_t(v >> (8 * i))); }
// One shape, one group, one batch of 4 records; full list of 2 triangles,
// level 1 one triangle.
std::vector<std::uint8_t> record(std::uint16_t badIndex = 0, bool badCount = false) {
    std::vector<std::uint8_t> r;
    putLe(r, dusk::native::modelLodRecordMagic, 4); putLe(r, 1, 2); putLe(r, 1, 2); putLe(r, 1, 4); putLe(r, 3, 4);
    putLe(r, 0, 2); putLe(r, 1, 1); putLe(r, 1, 1);
    const float e = 0.5f; std::uint32_t ev; std::memcpy(&ev, &e, 4); putLe(r, ev, 4); putLe(r, 0, 4); putLe(r, 0, 4);
    putLe(r, 0x1122334455667788ull, 8); putLe(r, 64, 4); putLe(r, 0, 2); putLe(r, 1, 2);
    const std::uint16_t full[6] = {0, 1, 2, 0, 2, 3};
    putLe(r, 4, 2); putLe(r, 0, 2); putLe(r, 6, 4); putLe(r, dusk::native::modelLodIndexHash(full, 6), 4);
    putLe(r, badCount ? 4 : 3, 4); putLe(r, 0, 4); putLe(r, 0, 4);
    putLe(r, 0, 2); putLe(r, 1, 2); putLe(r, badIndex ? badIndex : 3, 2);
    return r;
}
// The same model in format 2: header with three materials, their classes after the indices.
std::vector<std::uint8_t> record2(std::vector<std::uint16_t> classes = {0, 0xFFFF, 0}) {
    auto one = record();
    std::vector<std::uint8_t> r;
    putLe(r, dusk::native::modelLodRecordMagic2, 4);
    r.insert(r.end(), one.begin() + 4, one.begin() + 16);
    putLe(r, classes.size(), 2); putLe(r, 0, 2);
    r.insert(r.end(), one.begin() + 16, one.end());
    for (const auto c : classes) putLe(r, c, 2);
    return r;
}
// A format 2 record with classes only: one shape without levels, no batches, no indices.
std::vector<std::uint8_t> joinOnly() {
    std::vector<std::uint8_t> r;
    putLe(r, dusk::native::modelLodRecordMagic2, 4); putLe(r, 1, 2); putLe(r, 1, 2); putLe(r, 0, 4); putLe(r, 0, 4);
    putLe(r, 2, 2); putLe(r, 0, 2);
    putLe(r, 0, 2); putLe(r, 1, 1); putLe(r, 0, 1); putLe(r, 0, 4); putLe(r, 0, 4); putLe(r, 0, 4);
    putLe(r, 0x1122334455667788ull, 8); putLe(r, 64, 4); putLe(r, 0, 2); putLe(r, 0, 2);
    putLe(r, 0, 2); putLe(r, 0, 2);
    return r;
}
// A store file around the given records (what model_lod_build writes), with
// the header's format version.
std::vector<std::uint8_t> storeFile(std::uint32_t version, const std::vector<std::vector<std::uint8_t>>& records) {
    using namespace dusk::native;
    std::vector<std::uint8_t> out(modelLodHeaderBytes, 0);
    const std::size_t indexAt = out.size();
    out.resize(indexAt + records.size() * modelLodIndexBytes);
    const std::size_t dataAt = out.size();
    std::uint32_t largest = 0;
    for (std::size_t n = 0; n < records.size(); ++n) {
        while (out.size() % 4) out.push_back(0);
        const std::uint64_t offset = out.size() - dataAt;
        out.insert(out.end(), records[n].begin(), records[n].end());
        std::vector<std::uint8_t> e;
        putLe(e, 100 + n, 8); putLe(e, 1, 4); putLe(e, 64, 4); putLe(e, offset, 4); putLe(e, records[n].size(), 4);
        std::copy(e.begin(), e.end(), out.begin() + indexAt + n * modelLodIndexBytes);
        largest = std::max<std::uint32_t>(largest, std::uint32_t(records[n].size()));
    }
    while (out.size() % 4) out.push_back(0);
    const std::uint64_t fileBytes = out.size() + modelLodTrailerBytes;
    std::vector<std::uint8_t> h(modelLodMagic, modelLodMagic + 8);
    putLe(h, version, 4); putLe(h, modelLodBatchRule, 4); putLe(h, records.size(), 4); putLe(h, largest, 4);
    putLe(h, modelLodHeaderBytes, 8); putLe(h, dataAt, 8); putLe(h, fileBytes, 8); putLe(h, 0, 8);
    putLe(h, modelLodCrc32(0, out.data() + indexAt, records.size() * modelLodIndexBytes), 4); putLe(h, 0, 4);
    const auto crc = modelLodCrc32(0, h.data(), h.size());
    for (int i = 0; i < 4; ++i) h[60 + i] = std::uint8_t(crc >> (8 * i));
    std::copy(h.begin(), h.end(), out.begin());
    std::vector<std::uint8_t> t(modelLodTrailerMagic, modelLodTrailerMagic + 8);
    putLe(t, version, 4); putLe(t, 0, 4); putLe(t, fileBytes, 8);
    t.resize(modelLodTrailerBytes, 0);
    const auto tcrc = modelLodCrc32(0, t.data(), t.size());
    for (int i = 0; i < 4; ++i) t[60 + i] = std::uint8_t(tcrc >> (8 * i));
    out.insert(out.end(), t.begin(), t.end());
    return out;
}

// A J3D file with one MAT3 block: `colors` material colours (4 bytes each),
// materials whose init data differ only in the colour entry they select,
// an indirect block per material (byte `indirect[m]` set in it).
struct JoinFixture { modelprep::Bytes file; modelprep::Model model; };
JoinFixture joinFixture(const std::vector<std::uint32_t>& colors, const std::vector<unsigned>& colorOf,
                        const std::vector<std::uint8_t>& indirect, const std::vector<unsigned>& vcdOf) {
    const unsigned n = unsigned(colorOf.size());
    std::vector<std::uint8_t> mat3(0x84, 0);
    auto be16put = [](std::vector<std::uint8_t>& v, std::size_t at, unsigned x) { v[at] = std::uint8_t(x >> 8); v[at + 1] = std::uint8_t(x); };
    auto be32put = [](std::vector<std::uint8_t>& v, std::size_t at, std::uint32_t x) {
        for (int i = 0; i < 4; ++i) v[at + i] = std::uint8_t(x >> (24 - 8 * i));
    };
    std::memcpy(mat3.data(), "MAT3", 4);
    be16put(mat3, 8, n);
    const std::size_t initAt = mat3.size();
    mat3.resize(initAt + std::size_t(n) * 0x14C, 0);
    for (unsigned m = 0; m < n; ++m) {
        std::uint8_t* d = mat3.data() + initAt + std::size_t(m) * 0x14C;
        for (const auto& f : modellod::joindetail::fields)
            for (unsigned i = 0; i < f.count; ++i) {
                if (f.width == 1) d[f.at + i] = 0xFF;
                else { d[f.at + 2 * i] = 0xFF; d[f.at + 2 * i + 1] = 0xFF; }
            }
        d[0] = 1;
        d[0x008] = std::uint8_t(colorOf[m] >> 8); d[0x009] = std::uint8_t(colorOf[m]);
    }
    const std::size_t remapAt = mat3.size();
    mat3.resize(remapAt + 2 * n + (n & 1) * 2, 0);
    for (unsigned m = 0; m < n; ++m) be16put(mat3, remapAt + 2 * m, m);
    const std::size_t colorAt = mat3.size();
    mat3.resize(colorAt + 4 * colors.size(), 0);
    for (std::size_t c = 0; c < colors.size(); ++c) be32put(mat3, colorAt + 4 * c, colors[c]);
    const std::size_t indAt = mat3.size();
    mat3.resize(indAt + std::size_t(n) * 0x138, 0);
    for (unsigned m = 0; m < n; ++m) mat3[indAt + std::size_t(m) * 0x138 + 5] = indirect[m];
    be32put(mat3, 0x0C, std::uint32_t(initAt));
    be32put(mat3, 0x10, std::uint32_t(remapAt));
    be32put(mat3, 0x18, std::uint32_t(indAt));
    be32put(mat3, 0x20, std::uint32_t(colorAt));
    be32put(mat3, 4, std::uint32_t(mat3.size()));
    JoinFixture fx;
    fx.file.assign(32, 0);
    std::memcpy(fx.file.data(), "J3D2bmd3", 8);
    fx.file[15] = 1;   // one block
    fx.file.insert(fx.file.end(), mat3.begin(), mat3.end());
    for (unsigned m = 0; m < n; ++m) {
        modelprep::Material mat;
        mat.remap = std::uint16_t(m);
        mat.shape = int(m);
        fx.model.materials.push_back(mat);
        modelprep::Shape shape;
        shape.material = int(m);
        shape.vcd = {0, 0, 0, 9, 0, 0, 0, std::uint8_t(vcdOf[m]), 0, 0, 0, 0xFF, 0, 0, 0, 0};
        fx.model.shapes.push_back(shape);
    }
    return fx;
}
}
int main() {
    // A flat plane loses triangles at no error, and its corners never move
    // (they are border points that cannot slide anywhere).
    {
        const Mesh m = grid(8, flat);
        const auto levels = simplify(m, {});
        assert(levels.size() == 3);
        for (const auto& l : levels) {
            assert(l.error < 1e-9);
            const auto v = used(l);
            for (std::uint32_t corner : {0u, 8u, 72u, 80u}) assert(v.count(corner));
            for (const auto& t : l.triangles) for (auto i : t) assert(i < m.position.size());
        }
        assert(levels[0].triangles.size() <= 64 && levels[2].triangles.size() <= 16);
    }
    // Locked points stay; collapses never cross skins.
    {
        Mesh m = grid(8, bumpy);
        for (std::uint32_t v = 0; v < m.position.size(); ++v) {
            m.locked[v] = (v % 9) == 4;
            m.skin[v] = m.position[v][0] < 4 ? 1 : 2;
        }
        const auto levels = simplify(m, {});
        assert(!levels.empty());
        for (const auto& l : levels) {
            const auto v = used(l);
            for (std::uint32_t p = 0; p < m.position.size(); ++p) if (m.locked[p]) assert(v.count(p));
            assert(l.error > 0);
        }
    }
    // A texture seam: the grid's middle column has two records per point
    // (left and right halves); every reduced triangle keeps its side's record.
    {
        Mesh m = grid(8, flat);
        const std::uint32_t base = std::uint32_t(m.position.size());
        for (unsigned y = 0; y <= 8; ++y) {
            m.position.push_back(m.position[y * 9 + 4]);
            m.skin.push_back(0); m.locked.push_back(0); m.normal.push_back({0, 0, 1}); m.color.push_back({1, 1, 1, 1});
        }
        // Triangles right of x = 4 use the right records of the seam.
        for (auto& t : m.triangles) {
            double cx = 0;
            for (auto i : t) cx += m.position[i][0] / 3;
            if (cx > 4) for (auto& i : t) if (m.position[i][0] == 4 && i < base) i = base + std::uint32_t(m.position[i][1]);
        }
        const auto levels = simplify(m, {});
        assert(!levels.empty());
        for (const auto& l : levels)
            for (const auto& t : l.triangles) {
                double cx = 0;
                for (auto i : t) cx += m.position[i][0] / 3;
                for (auto i : t) if (m.position[i][0] == 4) assert((cx > 4) == (i >= base));
            }
    }
    // Determinism.
    {
        const Mesh m = grid(12, bumpy);
        const auto a = simplify(m, {}), b = simplify(m, {});
        assert(a.size() == b.size());
        for (std::size_t i = 0; i < a.size(); ++i) assert(a[i].triangles == b[i].triangles && a[i].error == b[i].error);
    }
    // The runtime's batching of a list: two strips are one draw with shared
    // records; a lone strip keeps its raw vertices.
    {
        // Stride 1 (one INDEX8 position). Strip 0 1 2 3, strip 2 3 4 5.
        const std::uint8_t two[] = {0x98, 0, 4, 0, 1, 2, 3, 0x98, 0, 4, 2, 3, 4, 5, 0, 0};
        std::vector<RuntimeBatch> out;
        assert(runtimeBatches(two, sizeof(two), 1, out) && out.size() == 1);
        assert(out[0].tuple.size() == 6 && out[0].indices.size() == 12);
        assert((out[0].indices == std::vector<std::uint16_t>{0, 1, 2, 2, 1, 3, 2, 3, 4, 4, 3, 5}));
        const std::uint8_t one[] = {0x98, 0, 4, 9, 8, 9, 7};
        assert(runtimeBatches(one, sizeof(one), 1, out) && out.size() == 1 && out[0].tuple.size() == 4);
        assert((out[0].indices == std::vector<std::uint16_t>{0, 1, 2, 2, 1, 3}));
    }
    // Record parser: the good record, then each defect refused.
    {
        dusk::native::ModelLodRecord r;
        auto good = record();
        assert(r.parse(good) && r.shapes() == 1 && r.groups() == 1 && r.batches() == 1);
        const auto b = r.batch(0);
        assert(b.vertexCount == 4 && b.fullIndices == 6 && b.count[0] == 3 && b.indices[0][2] == 3 && !b.indices[1]);
        assert(r.shape(0).levels == 1 && r.shape(0).error[0] == 0.5f && r.group(0).listBytes == 64);
        auto badIndex = record(4);
        assert(!r.parse(badIndex));                       // index past the batch's records
        auto badCount = record(0, true);
        assert(!r.parse(badCount));                       // not whole triangles / past the words
        auto shortRecord = good;
        shortRecord.pop_back();
        assert(!r.parse(shortRecord));
        auto badMagic = good;
        badMagic[0] ^= 1;
        assert(!r.parse(badMagic));
        auto noBatches = good;
        noBatches[8] = 0;                                 // a shape with levels needs its batches
        assert(!r.parse(noBatches));
    }
    // Format 2 records; format 1 stays exactly as it was (a format 1 store
    // never gives join classes, and each format refuses the other's records).
    {
        dusk::native::ModelLodRecord r;
        const auto one = record();
        assert(r.parse(one) && r.parse(one, 1) && r.materials() == 0 && !r.joinClassBytes());
        assert(r.joinClass(0) == dusk::native::modelLodJoinNone);
        assert(!r.parse(one, 2) && !r.parse(one, 3) && !r.parse(one, 0));
        const auto two = record2();
        assert(!r.parse(two, 1));
        assert(r.parse(two, 2) && r.shapes() == 1 && r.batches() == 1 && r.materials() == 3);
        assert(r.joinClass(0) == 0 && r.joinClass(1) == dusk::native::modelLodJoinNone && r.joinClass(2) == 0 &&
               r.joinClass(3) == dusk::native::modelLodJoinNone);
        const auto b = r.batch(0);
        assert(b.vertexCount == 4 && b.count[0] == 3 && b.indices[0][2] == 3 && r.shape(0).error[0] == 0.5f);
        assert(!r.shape(0).protectedRim);
        auto protectedShape = two;
        protectedShape[dusk::native::modelLodRecordHeader2 + 3] |= dusk::native::modelLodProtectedRim;
        assert(r.parse(protectedShape, 2) && r.shape(0).protectedRim && r.shape(0).levels == 1);
        protectedShape[dusk::native::modelLodRecordHeader2 + 3] = dusk::native::modelLodProtectedRim;
        assert(!r.parse(protectedShape, 2));
        assert(!r.parse(record2({0, 3, 0}), 2));            // a class past the material count
        auto shortTwo = two;
        shortTwo.pop_back();
        assert(!r.parse(shortTwo, 2));
        auto longTwo = two;
        longTwo.push_back(0); longTwo.push_back(0);
        assert(!r.parse(longTwo, 2));
        auto noMaterials = two;
        noMaterials[16] = 0;
        assert(!r.parse(noMaterials, 2));
        const auto bare = joinOnly();
        assert(r.parse(bare, 2) && r.batches() == 0 && r.materials() == 2 && r.joinClass(1) == 0 && r.shape(0).levels == 0);
        auto bareV1 = bare;
        std::memcpy(bareV1.data(), &dusk::native::modelLodRecordMagic, 4);
        assert(!r.parse(bareV1, 1));                      // format 1 never had a record without batches
    }
    // Store files: format 1 and 2 open, anything else is stale; records parse
    // with the store's format.
    {
        const char* path = "model_lod_unit_test.store.tmp";
        auto openWith = [&](std::uint32_t version, const std::vector<std::vector<std::uint8_t>>& records,
                            dusk::native::ModelLodStore& store) {
            const auto bytes = storeFile(version, records);
            std::FILE* f = std::fopen(path, "wb");
            assert(f && std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size());
            std::fclose(f);
            return store.open(path);
        };
        using Status = dusk::native::ModelLodStore::Status;
        for (const std::uint32_t version : {1u, 2u}) {
            dusk::native::ModelLodStore store;
            const auto rec = version == 1 ? record() : record2();
            assert(openWith(version, {rec}, store) == Status::ready && store.formatVersion() == version);
            dusk::native::ModelLodEntry entry;
            assert(store.find(100, entry) && entry.bytes == rec.size());
            std::vector<std::uint8_t> back(entry.bytes);
            assert(store.read(entry, back.data(), back.size()) && back == rec);
            dusk::native::ModelLodRecord r;
            assert(r.parse(back, store.formatVersion()) && (version == 1 ? r.materials() == 0 : r.materials() == 3));
        }
        for (const std::uint32_t version : {0u, 3u}) {
            dusk::native::ModelLodStore store;
            assert(openWith(version, {record()}, store) == Status::stale && !store.ready() && store.formatVersion() == 0);
        }
        std::remove(path);
    }
    // Join classes (model_lod_join.hpp): materials 0, 1, 4 and 5 select
    // equal colours from different entries and are one class (5's shape has
    // another vertex description: no matter); 2 selects another colour; 3
    // has another indirect block.
    {
        const auto fx = joinFixture({0x11223344, 0x11223344, 0x55667788}, {0, 1, 2, 0, 1, 0}, {0, 0, 0, 7, 0, 0},
                                    {3, 3, 3, 3, 3, 2});
        const auto classes = modellod::joinClasses(fx.file, fx.model);
        assert((classes == std::vector<std::uint16_t>{0, 0, modellod::joinNone, modellod::joinNone, 0, 0}));
        assert(modellod::materialSignature(fx.file, fx.model, 0) == modellod::materialSignature(fx.file, fx.model, 1));
        assert(modellod::materialSignature(fx.file, fx.model, 0) != modellod::materialSignature(fx.file, fx.model, 2));
        // Two classes numbered by their first material.
        const auto fx2 = joinFixture({1, 2, 1, 2}, {1, 0, 3, 2}, {0, 0, 0, 0}, {3, 3, 3, 3});
        assert((modellod::joinClasses(fx2.file, fx2.model) == std::vector<std::uint16_t>{0, 1, 0, 1}));
        // A material without a shape, or an index past the block, joins nothing.
        auto fx3 = joinFixture({1, 1}, {0, 1}, {0, 0}, {3, 3});
        fx3.model.materials[1].shape = -1;
        assert((modellod::joinClasses(fx3.file, fx3.model) == std::vector<std::uint16_t>{modellod::joinNone, modellod::joinNone}));
        const auto fx4 = joinFixture({1, 1}, {0, 0x4000}, {0, 0}, {3, 3}); // past the block
        assert(modellod::materialSignature(fx4.file, fx4.model, 1).empty());
        assert((modellod::joinClasses(fx4.file, fx4.model) == std::vector<std::uint16_t>{modellod::joinNone, modellod::joinNone}));
    }
    // Warp models (model_lod_warp.hpp): J3DShapeDraw::addTexMtxIndexInDL's
    // rewrite. Vertices of 3 bytes (matrix index, position, texture), the
    // new byte after the first: each vertex becomes index, index, position,
    // texture; padding commands are copied; the list is padded to 32 bytes.
    {
        std::vector<std::uint8_t> list = {0x90, 0x00, 0x03, 0x00, 1, 2, 0x03, 3, 4, 0x06, 5, 6};
        list.resize(32, 0);
        const auto out = modellod::addTexMtxIndexInList(list.data(), std::uint32_t(list.size()), 3, 1, 0);
        std::vector<std::uint8_t> want = {0x90, 0x00, 0x03, 0x00, 0x00, 1, 2, 0x03, 0x03, 3, 4, 0x06, 0x06, 5, 6};
        want.resize(15 + 20, 0);   // the original's 20 padding commands
        want.resize(64, 0);
        assert(out == want);
        // A command the reader refuses: the rest is copied as it is.
        std::vector<std::uint8_t> bad = {0x90, 0x00, 0x03, 0x00, 1, 2, 0x03, 3, 4, 0x06, 5, 6, 0x88, 0x00, 0x01, 9, 9, 9};
        const auto kept = modellod::addTexMtxIndexInList(bad.data(), std::uint32_t(bad.size()), 3, 1, 0);
        assert(kept.size() == 32 && kept[15] == 0x88 && kept[17] == 0x01 && kept[18] == 9 && kept[20] == 9 && kept[21] == 0);
        // A whole model: the shape with per-vertex matrices gets the byte
        // (texture coordinate count 0: GX_VA_TEX0MTXIDX, attribute 1) and
        // the attribute in its description; a shape without keeps its list.
        auto fx = joinFixture({1, 1}, {0, 1}, {0, 0}, {3, 3});
        auto& withMatrices = fx.model.shapes[0];
        withMatrices.vcd = {0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 9, 0, 0, 0, 2, 0, 0, 0, 0xFF, 0, 0, 0, 0};
        withMatrices.stride = 2;
        auto& without = fx.model.shapes[1];
        without.vcd = {0, 0, 0, 9, 0, 0, 0, 2, 0, 0, 0, 0xFF, 0, 0, 0, 0};
        without.stride = 1;
        const std::uint32_t at = std::uint32_t(fx.file.size());
        const std::uint8_t lists[] = {0x90, 0x00, 0x03, 0x03, 7, 0x06, 8, 0x09, 9, 0, 0, 0, 0x90, 0x00, 0x03, 1, 2, 3};
        fx.file.insert(fx.file.end(), lists, lists + sizeof(lists));
        modelprep::Group a, b;
        a.dlOffset = at; a.dlSize = 12;
        b.dlOffset = at + 12; b.dlSize = 6;
        withMatrices.groups = {a};
        without.groups = {b};
        assert(modellod::applyWarpLists(fx.file, fx.model));
        const auto& g = fx.model.shapes[0].groups[0];
        const std::uint8_t wantList[] = {0x90, 0x00, 0x03, 0x03, 0x03, 7, 0x06, 0x06, 8, 0x09, 0x09, 9, 0, 0, 0};
        assert(g.dlSize == 32 && !std::memcmp(fx.file.data() + g.dlOffset, wantList, sizeof(wantList)));
        assert(fx.model.shapes[0].stride == 3 && fx.model.shapes[0].vcd.size() == 32 && fx.model.shapes[0].vcd[11] == 1 &&
               fx.model.shapes[0].vcd[15] == 1 && fx.model.shapes[0].vcd[19] == 9);
        assert(fx.model.shapes[1].groups[0].dlOffset == at + 12 && fx.model.shapes[1].groups[0].dlSize == 6 &&
               fx.model.shapes[1].stride == 1);
        assert(modellod::isWarpFolder(modellod::folderType("BMWR")) && modellod::isWarpFolder(modellod::folderType("BMWE")) &&
               !modellod::isWarpFolder(modellod::folderType("BMDR")));
    }
    std::printf("model_lod_unit_test: ok\n");
    return 0;
}
