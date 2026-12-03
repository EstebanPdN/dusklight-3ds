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
void loadSkinMatrixRuns(const BE(u16)* indices, int slots, const u8* scale,
                        MtxP base, const J3DModelData& model, MtxP const (&tables)[2],
                        bool repeatBinds, SkinTextureLoads textures) {
    u32 positions[skinMatrixSlots * 12];
    u32 normals[skinMatrixSlots * 9];
    unsigned bound = 2;  // no table bound by this call yet
    bool loadDiffered = textures.differed;
    static SkinMatrixProducts products; // J3D builds its groups on the game thread.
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
                j3dSys.setModelDrawMtx(reinterpret_cast<Mtx*>(tables[table]), count);
                bound = table;
            }

            auto& joint = products.resolve(drawIndex, table, j3dSys.getModelDrawMtx(drawIndex), scale[drawIndex] == 1);
            if (loadDiffered) {
                J3DDifferedTexMtx::load(joint.position);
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
                GXNativeLoadXf(4 * GX_TEXMTX0 + 12 * slot, texture, 12);
            }
            ++slot;
        } while (slot < slots && indices[slot] != 0xffff);

        GXNativeLoadXf(12 * first, positions, 12 * (slot - first));
        GXNativeLoadXf(0x400 + 9 * first, normals, 9 * (slot - first));
    }
}
} // namespace
