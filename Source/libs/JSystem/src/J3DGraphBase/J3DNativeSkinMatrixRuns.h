#pragma once

#include <cstring>

namespace {
constexpr int skinMatrixSlots = 10;
struct SkinTextureLoads {
    bool differed;
    bool normalToTexture;
    bool postMatrices{};
};

// Adjacent groups often select the same joints. The game can animate either
// matrix in place, so an address or joint index alone cannot identify a pose.
struct SkinMatrixProducts {
    struct Joint {
        bool valid, unitScale;
        Mtx source, position;
        Mtx33 normal;
    };
    Mtx view{};
    Joint joints[64]{};

    void beginView(MtxP current) {
        if (std::memcmp(view, current, sizeof(view)) != 0) {
            std::memcpy(view, current, sizeof(view));
            for (auto& joint : joints) joint.valid = false;
        }
    }
    Joint& resolve(unsigned index, unsigned table, MtxP source, bool unitScale) {
        auto& joint = joints[(2 * index + table) % 64];
        if (joint.valid && joint.unitScale == unitScale &&
            std::memcmp(joint.source, source, sizeof(joint.source)) == 0)
            return joint;
        joint.valid = true;
        joint.unitScale = unitScale;
        std::memcpy(joint.source, source, sizeof(joint.source));
        MTXConcat(view, source, joint.position);
        if (unitScale) {
            for (int row = 0; row < 3; ++row)
                std::memcpy(joint.normal[row], joint.position[row], sizeof(joint.normal[row]));
        } else {
            // The inverse-transpose function leaves its output alone when singular.
            std::memset(joint.normal, 0, sizeof(joint.normal));
            J3DPSCalcInverseTranspose(joint.position, joint.normal);
        }
        return joint;
    }
};

// Where the helper's bindings and XF loads go. SkinGxOut is the original
// path: GX. The native Link (J3DNativeLinkMatrices.h) gives one that writes
// the same calls into a packet's notes instead.
struct SkinGxOut {
    void bind(MtxP table, unsigned count) { j3dSys.setModelDrawMtx(reinterpret_cast<Mtx*>(table), count); }
    void xf(u16 address, const u32* words, u32 count) { GXNativeLoadXf(address, words, count); }
    void differed(MtxP position) { J3DDifferedTexMtx::load(position); }
};

// One memo for every caller on the game thread: its answers depend only on
// the matrices' bytes.
inline SkinMatrixProducts& skinMatrixProducts() {
    static SkinMatrixProducts products; // J3D builds its groups on the game thread.
    return products;
}

// Each contiguous run updates only the slots its shape supplied. Position and
// normal writes occupy disjoint XF ranges, and the position array bindings
// do not read either range. The binding calls keep their order.
//
// `repeatBinds` false (features::packetPaint): a slot whose table is the one
// the previous slot of this call bound does not bind it again. J3D binds the
// position matrix array once per matrix (up to ten times a group, nearly
// always the joint table); between two slots of one call only XF words are
// written, so the second call of the same arguments finds the binding and
// the stride (CP 0xBC) in place and changes no register, binding or epoch.
template <class Out>
void loadSkinMatrixRunsTo(Out& out, const BE(u16)* indices, int slots, const u8* scale,
                          MtxP base, const J3DModelData& model, MtxP const (&tables)[2],
                          bool repeatBinds, SkinTextureLoads textures) {
    u32 positions[skinMatrixSlots * 12];
    u32 normals[skinMatrixSlots * 9];
    unsigned bound = 2;  // no table bound by this call yet
    bool loadDiffered = textures.differed;
    SkinMatrixProducts& products = skinMatrixProducts();
    products.beginView(base);
    for (int slot = 0; slot < slots;) {
        if (indices[slot] == 0xffff) {
            ++slot;
            continue;
        }
        const int first = slot;
        do {
            const u16 index = indices[slot];
            const u16 drawIndex = model.getDrawMtxIndex(index);
            const unsigned table = model.getDrawMtxFlag(index);
            const unsigned count = table ? model.getWEvlpMtxNum() : model.getJointNum();
            if (repeatBinds || table != bound) {
                out.bind(tables[table], count);
                bound = table;
            }

            // The table just bound (or still bound) is this slot's.
            auto& joint = products.resolve(drawIndex, table, tables[table] + 3 * drawIndex, scale[drawIndex] == 1);
            if (loadDiffered) {
                out.differed(joint.position);
                // J3DDifferedTexMtx's post-matrix branch depends only on the
                // material and view. Bone writes do not touch its XF bank.
                loadDiffered = !textures.postMatrices;
            }
            std::memcpy(positions + 12 * (slot - first), joint.position, sizeof(joint.position));
            std::memcpy(normals + 9 * (slot - first), joint.normal, sizeof(joint.normal));
            // These words overlap differed texture registers and advance the
            // GX state epoch per changed write. Preserve their original order
            // and boundaries while batching the disjoint position and normals.
            if (textures.normalToTexture) {
                u32 texture[12]{};
                for (int row = 0; row < 3; ++row)
                    std::memcpy(texture + 4 * row, joint.normal[row], sizeof(joint.normal[row]));
                out.xf(4 * GX_TEXMTX0 + 12 * slot, texture, 12);
            }
            ++slot;
        } while (slot < slots && indices[slot] != 0xffff);

        out.xf(12 * first, positions, 12 * (slot - first));
        out.xf(0x400 + 9 * first, normals, 9 * (slot - first));
    }
}
void loadSkinMatrixRuns(const BE(u16)* indices, int slots, const u8* scale,
                        MtxP base, const J3DModelData& model, MtxP const (&tables)[2],
                        bool repeatBinds, SkinTextureLoads textures) {
    SkinGxOut out;
    loadSkinMatrixRunsTo(out, indices, slots, scale, base, model, tables, repeatBinds, textures);
}
} // namespace
