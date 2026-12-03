// Mac-only: a model of an archive folder "bmwr" or "bmwe" (objects Midna can
// warp) as the game holds it in memory. dRes_info_c::loaderBasicBmd
// (d_resorce.cpp addWarpMaterial) gives every material one more texture
// coordinate, whose matrix index each vertex of a shape with per-vertex
// matrices now carries: J3DShape::addTexMtxIndexInDL rewrites the shape's
// display lists with that byte after the attributes before it
// (J3DShapeDraw::addTexMtxIndexInDL, TARGET_PC: the runtime's own
// aurora::gx::dl::Reader) and addTexMtxIndexInVcd adds it to the vertex
// description. The level store keys a model by the lists it holds, so the
// converter reproduces that rewrite, byte for byte, before keying, cutting
// and reducing such a model (model_lod_build.cpp, model_lod_batch_test.cpp).
#pragma once
#include "model_prep_bmd.hpp"
#include <aurora/dl.hpp>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace modellod {
inline constexpr std::uint32_t folderType(const char (&s)[5]) {
    return (std::uint32_t(std::uint8_t(s[0])) << 24) | (std::uint32_t(std::uint8_t(s[1])) << 16) |
           (std::uint32_t(std::uint8_t(s[2])) << 8) | std::uint32_t(std::uint8_t(s[3]));
}
inline bool isWarpFolder(std::uint32_t folder) { return folder == folderType("BMWR") || folder == folderType("BMWE"); }

// J3DShapeDraw::addTexMtxIndexInDL on one list: each vertex of every draw
// gets byte `valueBase + its first byte` (the position matrix index) at
// `attrOffs`; other commands are copied; after a command the reader refuses,
// the rest is copied as it is; the result is padded with zeros to 32 bytes.
inline std::vector<std::uint8_t> addTexMtxIndexInList(const std::uint8_t* list, std::uint32_t size, std::uint32_t stride,
                                                      std::uint32_t attrOffs, std::uint32_t valueBase) {
    std::vector<std::uint8_t> out;
    out.reserve(size + size / std::max<std::uint32_t>(stride, 1) + 32);
    aurora::gx::dl::Reader reader{list, size, static_cast<std::uint8_t>(stride)};
    while (const auto cmd = reader.next()) {
        if (cmd->kind == aurora::gx::dl::Command::Kind::Passthrough) {
            out.insert(out.end(), cmd->data, cmd->data + cmd->size);
            continue;
        }
        const auto& draw = cmd->draw;
        out.insert(out.end(), cmd->data, draw.vertices);
        for (std::uint32_t i = 0; i < draw.vtxCount; ++i) {
            const std::uint8_t* vtx = draw.vertices + stride * i;
            out.insert(out.end(), vtx, vtx + attrOffs);
            out.push_back(std::uint8_t(valueBase + vtx[0]));
            out.insert(out.end(), vtx + attrOffs, vtx + stride);
        }
    }
    if (reader.failed()) out.insert(out.end(), list + reader.pos(), list + size);
    while (out.size() % 32) out.push_back(0);
    return out;
}

// The material's texture coordinate count as its init data selects it
// (J3DMaterialFactory::newTexGenNum); -1 when out of bounds.
inline int texGenNum(const modelprep::Bytes& file, const modelprep::Model& model, unsigned material) {
    std::uint32_t n = 0;
    const std::uint8_t* mat3 = modelprep::blockOf(file, "MAT3", n);
    if (!mat3 || n < 0x38 || material >= model.materials.size()) return -1;
    const std::uint64_t init = modelprep::be32(mat3 + 12) + std::uint64_t(model.materials[material].remap) * 0x14C;
    if (init + 4 > n) return -1;
    const unsigned index = mat3[init + 3];
    if (index == 0xFF) return 0;
    const std::uint64_t at = std::uint64_t(modelprep::be32(mat3 + 0x34)) + index;
    return at < n ? mat3[at] : -1;
}

// Rewrites `model` (and appends the new lists to `file`, which its groups
// then point into) as addWarpMaterial leaves it. False when a material's
// texture coordinate count cannot be read (the caller leaves the model out).
inline bool applyWarpLists(modelprep::Bytes& file, modelprep::Model& model) {
    static const std::uint32_t kSize[4] = {0, 1, 1, 2};
    for (unsigned mi = 0; mi < model.materials.size(); ++mi) {
        const int si = model.materials[mi].shape;
        if (si < 0 || unsigned(si) >= model.shapes.size()) continue;
        const int gens = texGenNum(file, model, mi);
        if (gens < 0 || gens >= 4) return false;   // the game asserts texGenNum < 4
        const std::uint32_t attr = 1 + std::uint32_t(gens);   // GX_VA_TEX0MTXIDX + texGenNum
        auto& shape = model.shapes[unsigned(si)];
        // J3DShape::addTexMtxIndexInDL: offsets over the description in its order.
        int pnmtx = -1, attrOffs = -1;
        std::uint32_t stride = 0;
        std::size_t insertAt = std::size_t(-1);
        for (std::size_t k = 0; k + 8 <= shape.vcd.size(); k += 8) {
            const std::uint32_t a = modelprep::be32(shape.vcd.data() + k), t = modelprep::be32(shape.vcd.data() + k + 4);
            if (a == 0xFF) break;
            if (a == 0) pnmtx = int(stride);
            if (attr < a && attrOffs < 0) { attrOffs = int(stride); insertAt = k; }
            stride += t < 4 ? kSize[t] : 0;
        }
        if (pnmtx < 0) continue;   // a shape without per-vertex matrices keeps its lists
        if (attrOffs < 0) return false;
        for (auto& g : shape.groups) {
            const auto list = addTexMtxIndexInList(file.data() + g.dlOffset, g.dlSize, stride, std::uint32_t(attrOffs), 0);
            while (file.size() % 32) file.push_back(0);
            g.dlOffset = std::uint32_t(file.size());
            g.dlSize = std::uint32_t(list.size());
            file.insert(file.end(), list.begin(), list.end());
        }
        // addTexMtxIndexInVcd: the new attribute, direct, before the first larger one.
        const std::uint8_t entry[8] = {std::uint8_t(attr >> 24), std::uint8_t(attr >> 16), std::uint8_t(attr >> 8), std::uint8_t(attr), 0, 0, 0, 1};
        shape.vcd.insert(shape.vcd.begin() + std::ptrdiff_t(insertAt), entry, entry + 8);
        shape.stride += 1;
        for (auto& g : shape.groups) {
            modelprep::Group fresh;
            fresh.useMtx = g.useMtx;
            fresh.useMtxCount = g.useMtxCount;
            fresh.dlOffset = g.dlOffset;
            fresh.dlSize = g.dlSize;
            if (!shape.directAttributes && !modelprep::parseList(file.data() + g.dlOffset, g.dlSize, shape.stride, fresh)) return false;
            g = std::move(fresh);
        }
    }
    return true;
}
}
