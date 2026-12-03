// Mac-only: which materials of one J3D model draw the same, so that the
// runtime may paint the packets of their shapes as one (zelda.lod format 2,
// runtime/model_lod_store.hpp "join classes"; the J3D side is
// JSystem/J3DGraphBase/J3DDrawBuffer.cpp nativeJoinRun).
//
// Two materials are in one class when every value their init data selects
// from the MAT3 tables is the same (mode, cull, channel and texgen counts,
// colours, channel controls, lights, texgens and their matrices, textures,
// TEV orders, colours, constants, stages and swaps, fog, alpha test, blend,
// depth, dither, NBT scale) and their indirect blocks are byte for byte the
// same: J3D then builds the same display list and loads the same textures for
// both. The class only says where the runtime looks: it still compares the
// display lists, textures and shape state it is about to paint, every time.
// The shapes' vertex descriptions may differ: a shape painted behind another
// runs its own vertex setup when it is not the one loaded last
// (J3DShape::drawFast), as the shapes J3D itself chains to one packet do.
#pragma once
#include "model_prep_bmd.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <vector>

namespace modellod {
using modelprep::Bytes;
using modelprep::Model;
using modelprep::be16;
using modelprep::be32;
using modelprep::blockOf;
inline constexpr std::uint16_t joinNone = 0xFFFF;

namespace joindetail {
struct Field { unsigned at, count, width, table, elem; };
// J3DMaterialInitData (0x14C bytes): offset, entries, index width, MAT3
// offset of the table it indexes, table entry bytes.
inline constexpr Field fields[] = {
    {0x001, 1, 1, 0x1C, 4},   {0x002, 1, 1, 0x24, 1},   {0x003, 1, 1, 0x34, 1},   {0x004, 1, 1, 0x58, 1},
    {0x005, 1, 1, 0x78, 1},   {0x006, 1, 1, 0x74, 4},   {0x007, 1, 1, 0x7C, 1},   {0x008, 2, 2, 0x20, 4},
    {0x00C, 4, 2, 0x28, 8},   {0x014, 2, 2, 0x2C, 4},   {0x018, 8, 2, 0x30, 0x34}, {0x028, 8, 2, 0x38, 4},
    {0x038, 8, 2, 0x3C, 4},   {0x048, 10, 2, 0x40, 0x64}, {0x05C, 20, 2, 0x44, 0x64}, {0x084, 8, 2, 0x48, 2},
    {0x094, 4, 2, 0x54, 4},   {0x0BC, 16, 2, 0x4C, 4},  {0x0DC, 4, 2, 0x50, 8},   {0x0E4, 16, 2, 0x5C, 0x14},
    {0x104, 16, 2, 0x60, 4},  {0x124, 4, 2, 0x64, 4},   {0x144, 1, 2, 0x68, 0x2C}, {0x146, 1, 2, 0x6C, 8},
    {0x148, 1, 2, 0x70, 4},   {0x14A, 1, 2, 0x80, 0x10},
};
inline constexpr std::uint32_t initBytes = 0x14C, indirectBytes = 0x138;
}

// The values a material's init data selects, in a fixed order; empty when a
// table or index is out of bounds (the material then joins nothing).
inline Bytes materialSignature(const Bytes& file, const Model& model, unsigned material) {
    using namespace joindetail;
    std::uint32_t n = 0;
    const std::uint8_t* mat3 = blockOf(file, "MAT3", n);
    if (!mat3 || n < 0x84 || material >= model.materials.size()) return {};
    const std::uint64_t init = be32(mat3 + 12) + std::uint64_t(model.materials[material].remap) * initBytes;
    if (init + initBytes > n) return {};
    const std::uint8_t* d = mat3 + init;
    Bytes s;
    s.push_back(d[0]);                           // material mode
    s.insert(s.end(), d + 0x9C, d + 0xBC);       // constant colour and alpha selections
    s.insert(s.end(), d + 0x12C, d + 0x144);     // the remaining raw words
    for (const auto& f : fields) {
        const std::uint32_t table = be32(mat3 + f.table);
        for (unsigned i = 0; i < f.count; ++i) {
            const unsigned index = f.width == 1 ? d[f.at + i] : be16(d + f.at + 2 * i);
            if ((f.width == 1 ? index == 0xFF : index == 0xFFFF) || !table) { s.push_back(0xEE); continue; }
            const std::uint64_t at = table + std::uint64_t(index) * f.elem;
            if (at + f.elem > n) return {};
            s.push_back(0x11);
            s.insert(s.end(), mat3 + at, mat3 + at + f.elem);
        }
    }
    // The indirect block is read by material index, not by the shared init data.
    if (const std::uint32_t indirect = be32(mat3 + 0x18)) {
        const std::uint64_t at = indirect + std::uint64_t(material) * indirectBytes;
        if (at + indirectBytes > n) return {};
        s.insert(s.end(), mat3 + at, mat3 + at + indirectBytes);
    } else {
        s.push_back(0xEE);
    }
    return s;
}

// Join class of every material: materials whose shapes may share one packet
// get the same number (0, 1, ... in material order); joinNone for a material
// alone in its class, without a shape, or unreadable.
inline std::vector<std::uint16_t> joinClasses(const Bytes& file, const Model& model) {
    std::vector<std::uint16_t> out(model.materials.size(), joinNone);
    std::map<Bytes, std::vector<unsigned>> byKey;
    for (unsigned m = 0; m < model.materials.size(); ++m) {
        const int shape = model.materials[m].shape;
        if (shape < 0 || unsigned(shape) >= model.shapes.size()) continue;
        Bytes key = materialSignature(file, model, m);
        if (key.empty()) continue;
        byKey[std::move(key)].push_back(m);
    }
    // Numbered by first material so the output does not depend on key order.
    std::vector<std::vector<unsigned>> classes;
    for (auto& [key, members] : byKey)
        if (members.size() > 1) classes.push_back(members);
    std::sort(classes.begin(), classes.end(), [](const auto& a, const auto& b) { return a.front() < b.front(); });
    for (std::size_t c = 0; c < classes.size() && c < joinNone; ++c)
        for (const unsigned m : classes[c]) out[m] = std::uint16_t(c);
    return out;
}
}
