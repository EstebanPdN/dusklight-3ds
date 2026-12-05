// Property test: J3D models without a TEX1 block load with an empty texture
// table and the warp material's texture step does not crash
// (libs/JSystem/src/J3DGraphLoader/J3DModelLoader.cpp; protocol row 011, P09).
//
// Bug it covers: a BMWR model without TEX1 (Link's Magic Armor in a random test
// loadout, F_SP108 room 2) left J3DMaterialTable::mTexture null, and
// dRes_info_c's addWarpMaterial (d_resorce.cpp) called J3DTexture::getNum on it:
// an ARM11 exception while creating Link. The 3DS build now gives such a model
// J3DTexture(0, NULL), as loadMaterialTable always did.
//
// The test links the original loader (J3DModelLoader, factories, J3DModelData,
// J3DJointTree, J3DTexture with its native texture registration, JKR heaps) and
// generates small valid big-endian model files in memory:
//   formats  'J3D2' 'bmd3' (load, v26), 'bmd2' (load, v21), 'bdl4'
//            (loadBinaryDisplayList) and material tables (loadMaterialTable);
//   blocks   INF1, VTX1, EVP1, DRW1, JNT1 (1-6 joints in a chain), MAT3/MAT2 and
//            SHP1 (no materials, no shapes), TEX1 present or absent (0-4 I4
//            textures, with or without a name table, sometimes "midona_eyeball"),
//            plus unknown filler blocks of random size;
//   order    random, within what the loader needs (INF1 before VTX1 and SHP1,
//            EVP1 before DRW1); block sizes padded by random multiples of 4.
// Properties:
// - P09-a every model loads, and its texture table exists with exactly the TEX1
//   texture count (0 without TEX1);
// - P09-b with TEX1 the table holds the file's textures and names; in models only
//   the texture named midona_eyeball gets maxLOD 0 (material tables keep it: the
//   clamp is in readTexture only, and the game never calls loadMaterialTable);
// - P09-c addWarpMaterial's texture step (getNum, then addResTIMG(1, warp - n))
//   gives n + 1 textures, the last one the warp texture;
// - P09-d the joint tree is built (joint count, root joint) and the loader
//   reported each unknown block once;
// - P09-e destroying the model's heap releases everything: the kernel heap and
//   the native texture resources return to their state before the model.
//
// What it does not cover: materials and shapes (the generated models have none;
// addWarpMaterial's per-material TEV changes are not run), the archive layer
// that hands the file to the loader, and the console's caches.
#include "../runtime/bootstrap.hpp"
#include "../runtime/clock.hpp"
#include "../runtime/gx_state.hpp"
#include "../runtime/texture_resources.hpp"
#include "d/d_native_logic.h"
#include <JSystem/J3DGraphAnimator/J3DModelData.h>
#include <JSystem/J3DGraphBase/J3DTexture.h>
#include <JSystem/J3DGraphLoader/J3DJointFactory.h>
#include <JSystem/J3DGraphLoader/J3DModelLoader.h>
#include <JSystem/JKernel/JKRExpHeap.h>
#include <JSystem/JKernel/JKRHeap.h>
#include <JSystem/JUtility/JUTNameTab.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// Draw-time hooks of J3DShape (game_startup.cpp / gx_command_draw.cpp on 3DS):
// loading never draws, so reaching one is a failure.
[[noreturn]] static void drawHookReached(const char* name) {
    std::printf("COUNTEREXAMPLE loading reached the draw hook %s\n", name);
    std::fflush(stdout);
    std::abort();
}
extern "C" {
void duskNativeStaticGeometry(u32, const void*) { drawHookReached("duskNativeStaticGeometry"); }
bool duskNativeDrawShape(u32, const void*, u32) { drawHookReached("duskNativeDrawShape"); }
void duskNativeLodSelect(const void*, unsigned, unsigned) { drawHookReached("duskNativeLodSelect"); }
void duskNativeZeroNormalize(const void*, float, float, float) {}
}
namespace dNativeLogic { Census census; }
namespace {
unsigned long long unknownReports = 0;
}
namespace dusk::native {
void logText(const char* text) {
    // The loader reports each unknown block ("Unknown data block"); count them.
    if (std::strstr(text, "Unknown data block")) { ++unknownReports; return; }
    std::fputs(text, stderr);
}
[[noreturn]] void fatal(const char* text) {
    std::printf("COUNTEREXAMPLE fatal: %s\n", text);
    std::fflush(stdout);
    std::abort();
}
void flushCache(void*, std::uint32_t) {}
// A fixed clock: loading reads no time.
std::uint64_t counterTicks() { return nativeTickFrequency; }
std::uint64_t wallMilliseconds() { return epoch1900To2000Ms; }
}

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
};

int failures = 0;
void fail(const char* what, std::uint64_t seed, long long a, long long b) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE %s seed=%llu values=%lld %lld\n", what, static_cast<unsigned long long>(seed), a, b);
}

using Bytes = std::vector<std::uint8_t>;
void put16(Bytes& b, std::size_t at, unsigned v) { b[at] = std::uint8_t(v >> 8); b[at + 1] = std::uint8_t(v); }
void put32(Bytes& b, std::size_t at, std::uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) b[at + i] = std::uint8_t(v >> (24 - 8 * i));
}
void tag(Bytes& b, const char* fourcc) { std::memcpy(b.data(), fourcc, 4); }
// A block of the given minimum size, padded by a random multiple of 4.
Bytes block(const char* fourcc, std::size_t size, Random& r) {
    size = (size + 3) & ~std::size_t(3);
    Bytes b(size + 4 * r.below(8));
    tag(b, fourcc);
    return b;
}
void finish(Bytes& b) { put32(b, 4, std::uint32_t(b.size())); }

// ResNTAB: count, pad, {key, offset} entries, then the strings.
void nameTable(Bytes& b, std::size_t at, const std::vector<std::string>& names) {
    put16(b, at, unsigned(names.size()));
    std::size_t text = 4 + 4 * names.size();
    for (unsigned i = 0; i < names.size(); ++i) {
        put16(b, at + 4 + 4 * i, 0);
        put16(b, at + 6 + 4 * i, unsigned(text));
        std::memcpy(b.data() + at + text, names[i].c_str(), names[i].size() + 1);
        text += names[i].size() + 1;
    }
}
std::size_t nameTableSize(const std::vector<std::string>& names) {
    std::size_t n = 4 + 4 * names.size();
    for (const auto& s : names) n += s.size() + 1;
    return n;
}

struct Model {
    enum Format { bmd3, bmd2, bdl4, materialTable } format{};
    unsigned joints{}, unknown{};
    int textures{-1};  // -1: no TEX1
    std::vector<std::string> names;
    int midona{-1};
    Bytes file;
};

Bytes inf1(const Model& m, Random& r) {
    // Joint chain: J0 { J1 { J2 ... } } then the end.
    std::vector<std::pair<unsigned, unsigned>> h{{0x10, 0}};
    for (unsigned i = 1; i < m.joints; ++i) {
        h.push_back({0x01, 0});
        h.push_back({0x10, i});
    }
    for (unsigned i = 1; i < m.joints; ++i) h.push_back({0x02, 0});
    h.push_back({0, 0});
    auto b = block("INF1", 0x18 + 4 * h.size(), r);
    put16(b, 8, 0);   // flags
    put32(b, 0x0c, 0);  // packets
    put32(b, 0x10, 0);  // vertices
    put32(b, 0x14, 0x18);
    for (unsigned i = 0; i < h.size(); ++i) {
        put16(b, 0x18 + 4 * i, h[i].first);
        put16(b, 0x1a + 4 * i, h[i].second);
    }
    finish(b);
    return b;
}
Bytes vtx1(Random& r) {
    auto b = block("VTX1", 0x40 + 16, r);
    put32(b, 8, 0x40);
    put32(b, 0x40, 0xff);  // GX_VA_NULL ends the attribute format list
    finish(b);
    return b;
}
Bytes evp1(Random& r) {
    auto b = block("EVP1", 0x1c, r);
    finish(b);
    return b;
}
Bytes drw1(const Model& m, Random& r) {
    const std::size_t flags = 0x14, index = (flags + m.joints + 1) & ~std::size_t(1);
    auto b = block("DRW1", index + 2 * m.joints, r);
    put16(b, 8, m.joints);
    put32(b, 0x0c, std::uint32_t(flags));
    put32(b, 0x10, std::uint32_t(index));
    for (unsigned i = 0; i < m.joints; ++i) put16(b, index + 2 * i, i);  // flag 0: rigid
    finish(b);
    return b;
}
Bytes jnt1(const Model& m, Random& r) {
    const std::size_t init = 0x18, index = init + sizeof(J3DJointInitData) * m.joints;
    auto b = block("JNT1", index + 2 * m.joints, r);
    put16(b, 8, m.joints);
    put32(b, 0x0c, std::uint32_t(init));
    put32(b, 0x10, std::uint32_t(index));
    for (unsigned i = 0; i < m.joints; ++i) put16(b, index + 2 * i, i);
    finish(b);
    return b;
}
Bytes mat3(Random& r) {
    auto b = block("MAT3", sizeof(J3DMaterialBlock), r);
    finish(b);
    return b;
}
Bytes mat2(Random& r) {
    auto b = block("MAT2", sizeof(J3DMaterialBlock_v21), r);
    finish(b);
    return b;
}
Bytes shp1(Random& r) {
    // The vertex descriptor list must end with GX_VA_NULL even without shapes
    // (J3DShapeFactory swaps it up to that entry).
    auto b = block("SHP1", 0x2c + 8, r);
    put32(b, 0x18, 0x2c);
    put32(b, 0x2c, 0xff);
    finish(b);
    return b;
}
// TEX1 with I4 8x8 textures, as the J3D texture host test builds them.
Bytes tex1(const Model& m, Random& r) {
    const unsigned count = unsigned(m.textures);
    const std::size_t headers = 0x20, images = headers + 32 * count, names = images + 32 * count;
    auto b = block("TEX1", names + (m.names.empty() ? 0 : nameTableSize(m.names)), r);
    put16(b, 8, count);
    put32(b, 0x0c, std::uint32_t(headers));
    put32(b, 0x10, m.names.empty() ? 0 : std::uint32_t(names));
    for (unsigned i = 0; i < count; ++i) {
        const std::size_t h = headers + 32 * i;
        b[h] = 0;  // I4
        put16(b, h + 2, 8);
        put16(b, h + 4, 8);
        b[h + 0x14] = b[h + 0x15] = 1;
        b[h + 0x17] = 8;  // maxLOD
        b[h + 0x18] = 1;
        put32(b, h + 0x1c, std::uint32_t(images + 32 * i - h));
        for (unsigned n = 0; n < 32; ++n) b[images + 32 * i + n] = std::uint8_t(17 * i + n + r.below(2));
    }
    if (!m.names.empty()) nameTable(b, names, m.names);
    finish(b);
    return b;
}
Bytes unknownBlock(Random& r) {
    static const char* const tags[]{"XYZ1", "PAD0", "EXT9", "NOP1"};
    auto b = block(tags[r.below(4)], 8 + 4 * r.below(16), r);
    for (std::size_t i = 8; i < b.size(); ++i) b[i] = std::uint8_t(r.next());
    finish(b);
    return b;
}

Model generate(std::uint64_t seed) {
    Random r{seed * 0x9e3779b97f4a7c15ull + 1};
    Model m;
    m.format = Model::Format(r.below(4));
    m.joints = 1 + r.below(6);
    m.textures = r.below(2) ? int(r.below(5)) : -1;
    if (m.textures > 0 && r.below(2)) {
        for (int i = 0; i < m.textures; ++i) m.names.push_back("tex" + std::to_string(i));
        if (r.below(2)) {
            m.midona = int(r.below(unsigned(m.textures)));
            m.names[m.midona] = "midona_eyeball";
        }
    }
    struct Piece { const char* name; Bytes bytes; };
    std::vector<Piece> pieces;
    if (m.format == Model::materialTable) {
        pieces.push_back({"MAT3", mat3(r)});
    } else {
        pieces.push_back({"INF1", inf1(m, r)});
        pieces.push_back({"VTX1", vtx1(r)});
        pieces.push_back({"EVP1", evp1(r)});
        pieces.push_back({"DRW1", drw1(m, r)});
        pieces.push_back({"JNT1", jnt1(m, r)});
        pieces.push_back({"SHP1", shp1(r)});
        pieces.push_back(m.format == Model::bmd2 ? Piece{"MAT2", mat2(r)} : Piece{"MAT3", mat3(r)});
    }
    if (m.textures >= 0) pieces.push_back({"TEX1", tex1(m, r)});
    m.unknown = r.below(3);
    for (unsigned i = 0; i < m.unknown; ++i) pieces.push_back({"????", unknownBlock(r)});
    // Random order within the loader's needs: INF1 before VTX1 and SHP1, EVP1 before DRW1.
    auto at = [&](const char* name) {
        for (unsigned i = 0; i < pieces.size(); ++i)
            if (!std::strcmp(pieces[i].name, name)) return int(i);
        return -1;
    };
    for (;;) {
        for (unsigned i = unsigned(pieces.size()); i > 1; --i) std::swap(pieces[i - 1], pieces[r.below(i)]);
        if (m.format == Model::materialTable) break;
        if (at("INF1") < at("VTX1") && at("INF1") < at("SHP1") && at("EVP1") < at("DRW1")) break;
    }
    Bytes file(0x20);
    static const char* const magic[]{"bmd3", "bmd2", "bdl4", "bmt3"};
    std::memcpy(file.data(), "J3D2", 4);
    std::memcpy(file.data() + 4, magic[m.format], 4);
    put32(file, 0x0c, std::uint32_t(pieces.size()));
    for (const auto& p : pieces) file.insert(file.end(), p.bytes.begin(), p.bytes.end());
    put32(file, 8, std::uint32_t(file.size()));
    m.file = std::move(file);
    return m;
}

// A warp texture as dRes_info_c::addWarpMaterial takes it from the "Always"
// archive: one I4 8x8 header with its image right after.
struct alignas(32) WarpTexture {
    std::array<std::uint8_t, 96> bytes{};  // header + 16x8 I4 image (64 bytes)
    WarpTexture() {
        bytes[0] = 0;
        bytes[3] = 16;  // width 16, distinguishes it from the model's textures
        bytes[5] = 8;
        bytes[0x14] = bytes[0x15] = 1;
        bytes[0x18] = 1;
        bytes[0x1f] = 32;  // image offset
        for (unsigned n = 32; n < 96; ++n) bytes[n] = std::uint8_t(n * 7);
    }
};

// One model heap for all models (the host lock pool is finite): freeAll runs
// the disposers (J3DTexture) and returns every block, as a solid resource heap's
// release does in the game.
JKRExpHeap* modelHeap = nullptr;
std::uint32_t modelHeapFree = 0;

void checkModel(std::uint64_t seed, unsigned long long& withTex1, unsigned long long& withoutTex1, unsigned long long& warpSteps) {
    Model m = generate(seed);
    const auto before = dusk::native::kernelStats();
    JKRHeap* root = JKRGetRootHeap();
    // The file lives outside the model's heap, as an archive's resource does.
    auto* file = static_cast<std::uint8_t*>(JKRAllocFromHeap(root, std::uint32_t(m.file.size()), 32));
    if (!file) { fail("P09 no memory for the file", seed, long(m.file.size()), 0); return; }
    std::memcpy(file, m.file.data(), m.file.size());
    auto* warpHolder = static_cast<WarpTexture*>(JKRAllocFromHeap(root, sizeof(WarpTexture), 32));
    new (warpHolder) WarpTexture();
    auto* warp = reinterpret_cast<ResTIMG*>(warpHolder->bytes.data());

    const auto unknownBefore = unknownReports;
    JKRExpHeap* heap = modelHeap;
    JKRHeap* previous = heap->becomeCurrentHeap();

    J3DTexture* texture = nullptr;
    JUTNameTab* names = nullptr;
    J3DModelData* model = nullptr;
    J3DMaterialTable* table = nullptr;
    // The flags the game loads models with (d_resorce.cpp, BMWR/BMWE = 0x59020010 ^ 0x60020,
    // f_ap_game.cpp, d_file_select.cpp) and the SoftImage/Maya matrix types.
    static const std::uint32_t flags[]{0x59020010, 0x59020030, 0x59020010 ^ 0x60020, 0x29020030,
                                       0x1010, 0x10000, 0x51020010, 0x00000001, 0x00000002};
    const std::uint32_t loadFlags = flags[seed % (sizeof flags / sizeof flags[0])];
    switch (m.format) {
    case Model::bmd3:
    case Model::bmd2:
        model = J3DModelLoaderDataBase::load(file, loadFlags);
        break;
    case Model::bdl4:
        model = J3DModelLoaderDataBase::loadBinaryDisplayList(file, loadFlags);
        break;
    case Model::materialTable: {
        J3DModelLoader_v26 loader;
        table = loader.loadMaterialTable(file);
        break;
    }
    }
    if (m.format != Model::materialTable) {
        if (!model) { fail("P09-a model did not load", seed, m.format, m.textures); }
        else {
            texture = model->getTexture();
            names = model->getTextureName();
            if (model->getJointNum() != m.joints) fail("P09-d joint count", seed, model->getJointNum(), m.joints);
            if (!model->getJointTree().getRootNode()) fail("P09-d no root joint", seed, m.joints, 0);
            if (model->getMaterialNum() != 0 || model->getShapeNum() != 0) fail("P09-d materials or shapes appeared", seed, model->getMaterialNum(), model->getShapeNum());
        }
    } else if (!table) {
        fail("P09-a material table did not load", seed, m.textures, 0);
    } else {
        texture = table->getTexture();
        names = table->getTextureName();
    }
    if (unknownReports - unknownBefore != m.unknown) fail("P09-d unknown blocks reported", seed, long(unknownReports - unknownBefore), m.unknown);
    const unsigned expected = m.textures < 0 ? 0 : unsigned(m.textures);
    (m.textures < 0 ? withoutTex1 : withTex1)++;
    if (!texture) {
        fail("P09-a texture table is null", seed, m.format, m.textures);
    } else {
        if (texture->getNum() != expected) fail("P09-a texture count", seed, texture->getNum(), expected);
        if (m.textures > 0) {
            for (unsigned i = 0; i < expected; ++i) {
                const ResTIMG* res = texture->getResTIMG(u16(i));
                if (!res || res->width != 8 || res->height != 8) { fail("P09-b texture header", seed, i, res ? long(res->width) : -1); continue; }
                // readTexture clamps midona_eyeball; readTextureTable (material
                // tables) does not, and the game loads no material tables.
                const int lod = int(i) == m.midona && m.format != Model::materialTable ? 0 : 8;
                if (res->maxLOD != lod) fail("P09-b maxLOD (midona_eyeball clamp)", seed, long(m.format) * 100 + i, res->maxLOD);
            }
        }
        if (bool(names) != !m.names.empty()) fail("P09-b texture name table", seed, names != nullptr, long(m.names.size()));
        if (names)
            for (unsigned i = 0; i < m.names.size(); ++i)
                if (!names->getName(u16(i)) || m.names[i] != names->getName(u16(i))) fail("P09-b texture name", seed, i, 0);
        // P09-c: dRes_info_c::addWarpMaterial's texture step, exactly as written.
        if (m.format != Model::materialTable) {
            const u16 textureNum = texture->getNum();
            texture->addResTIMG(1, warp - textureNum);
            ++warpSteps;
            if (texture->getNum() != textureNum + 1) fail("P09-c warp texture not added", seed, texture->getNum(), textureNum);
            else if (texture->getResTIMG(textureNum)->width != 16) fail("P09-c warp texture header", seed, texture->getResTIMG(textureNum)->width, 16);
        }
    }

    JKRHeap::setCurrentHeap(previous);
    heap->freeAll();
    if (heap->getTotalFreeSize() != modelHeapFree) fail("P09-e model heap not returned", seed, heap->getTotalFreeSize(), modelHeapFree);
    root->free(file);
    root->free(warpHolder);
    if (!dusk::native::collectTextureResources() || dusk::native::textureResourceBytes() != 0)
        fail("P09-e native textures not released", seed, long(dusk::native::textureResourceBytes()), 0);
    const auto after = dusk::native::kernelStats();
    if (after.free != before.free || !after.healthy) fail("P09-e heap not returned", seed, after.free, before.free);
}

}  // namespace

int main(int argc, char** argv) {
    const unsigned models = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 400;
    alignas(32) static std::array<unsigned char, 16 * 1024 * 1024> arena;
    if (!dusk::native::initializeKernel(arena.data(), arena.size())) {
        std::puts("kernel initialization failed");
        return 1;
    }
    dusk::native::gx::resetState();
    modelHeap = JKRExpHeap::create(512 * 1024, JKRGetRootHeap(), false);
    if (!modelHeap) {
        std::puts("model heap creation failed");
        return 1;
    }
    modelHeapFree = modelHeap->getTotalFreeSize();
    const auto start = dusk::native::kernelStats();
    unsigned long long withTex1 = 0, withoutTex1 = 0, warpSteps = 0;
    for (std::uint64_t seed = 1; seed <= models; ++seed) checkModel(seed, withTex1, withoutTex1, warpSteps);
    const auto end = dusk::native::kernelStats();
    if (end.free != start.free || !end.healthy) fail("P09-e kernel heap after all models", 0, end.free, start.free);
    std::printf("model loader TEX1 properties: %u generated models (%llu with TEX1, %llu without), %llu warp texture steps, %llu unknown blocks, %d counterexamples\n",
                models, withTex1, withoutTex1, warpSteps, unknownReports, failures);
    return failures ? 1 : 0;
}
