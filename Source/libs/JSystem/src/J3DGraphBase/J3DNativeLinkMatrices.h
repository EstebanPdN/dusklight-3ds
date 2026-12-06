#pragma once
// The native Link (platforms/3ds/runtime/link_native.hpp): the matrices of
// one matrix group without GX.
//
// What J3DShapeMtxConcatView::load and J3DShapeMtxMultiConcatView::load give
// GX on pipeline 0 without NBT, the model's LOD flag or differed texture
// matrices, as the same calls in the same order with the same words, for any
// output that takes them (a packet's notes; a test's recorder):
//
//   out.bind(table, count)        j3dSys.setModelDrawMtx: the position matrix
//                                 array (slot 12) on that table
//   out.xf(address, words, count) GXNativeLoadXf
//
// The arithmetic is the walk's own: the matrix product and the normal matrix
// come from SkinMatrixProducts::resolve (J3DNativeSkinMatrixRuns.h), which
// the walk's run helper uses, and which is, value for value, what the
// per-slot code computes (MTXConcat of the base and the draw matrix; the
// product's rows for a unit scale, else zero then J3DPSCalcInverseTranspose).
// The memo it keeps holds results by the bytes of their inputs, so sharing
// it with the walk changes no word.
//
// The including file provides what J3DNativeSkinMatrixRuns.h needs.
#include "J3DNativeSkinMatrixRuns.h"

namespace {
struct LinkMatrixInputs {
    const u8* scale;          // J3DShapeMtx::sCurrentScaleFlag
    MtxP base;                // *shapePacket->getBaseMtxPtr()
    const J3DModelData* model;
    MtxP tables[2];           // J3DShapeMtxConcatView::sMtxPtrTbl
    bool repeatBinds;         // !features::on(packetPaint)
    bool normalToTexture;     // J3DShapeMtx::sTexMtxLoadType == 0x2000
    bool runs;                // skinMatrixRunsEnabled()
};

// One slot as the per-slot code loads it (J3DShapeMtxConcatView::load with
// slot 0; the loop of J3DShapeMtxMultiConcatView::load): the binding, the
// position matrix, the normal as a texture matrix where the shape asks for
// it, the normal matrix.
template <class Out>
void linkLoadSlot(Out& out, int slot, u16 index, const LinkMatrixInputs& in) {
    const u16 drawIndex = in.model->getDrawMtxIndex(index);
    const unsigned table = in.model->getDrawMtxFlag(index);
    const unsigned count = table ? in.model->getWEvlpMtxNum() : in.model->getJointNum();
    out.bind(in.tables[table], count);
    auto& joint = skinMatrixProducts().resolve(drawIndex, table, in.tables[table] + 3 * drawIndex, in.scale[drawIndex] == 1);
    u32 words[12];
    std::memcpy(words, joint.position, sizeof(joint.position));
    out.xf(12 * slot, words, 12);
    if (in.normalToTexture) {
        u32 texture[12]{};
        for (int row = 0; row < 3; ++row)
            std::memcpy(texture + 4 * row, joint.normal[row], sizeof(joint.normal[row]));
        out.xf(4 * GX_TEXMTX0 + 12 * slot, texture, 12);
    }
    std::memcpy(words, joint.normal, sizeof(joint.normal));
    out.xf(0x400 + 9 * slot, words, 9);
}

// J3DShapeMtxConcatView::load.
template <class Out>
void linkLoadConcatView(Out& out, u16 index, const LinkMatrixInputs& in) {
    skinMatrixProducts().beginView(in.base);
    linkLoadSlot(out, 0, index, in);
}

// J3DShapeMtxMultiConcatView::load: its runs where the walk takes them, else
// slot by slot.
template <class Out>
void linkLoadMultiConcatView(Out& out, const BE(u16)* indices, int slots, const LinkMatrixInputs& in) {
    if (slots > 1 && slots <= skinMatrixSlots && in.runs) {
        loadSkinMatrixRunsTo(out, indices, slots, in.scale, in.base, *in.model, in.tables, in.repeatBinds,
                             SkinTextureLoads{false, in.normalToTexture, false});
        return;
    }
    skinMatrixProducts().beginView(in.base);
    for (int i = 0; i < slots; i++) {
        if (indices[i] != 0xffff)
            linkLoadSlot(out, i, indices[i], in);
    }
}
} // namespace
