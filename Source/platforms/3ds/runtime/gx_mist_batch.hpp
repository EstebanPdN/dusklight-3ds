#pragma once

#include "../../../include/helpers/native_mist_batch.h"
#include "gx_commands.hpp"
#include "gx_material.hpp"
#include "gx_pica_material.hpp"

namespace dusk::native::mist {

// Check the live material and direct vertex descriptors before making a
// private bank. No texture, view matrix or raster state is replaced here.
inline bool matches(const gx::CommandRegisters& bank) {
    gx::MaterialState state;
    if (!gx::decodeMaterial(bank, state) || state.stageCount != 1 || state.texgenCount != 1 ||
        state.channelCount != 1 || state.indirectCount || bank.bpMask != 0xffffff ||
        !bank.cpValid[0x50] || bank.cp[0x50] != ((GX_DIRECT << 9) | (GX_DIRECT << 13)) ||
        !bank.cpValid[0x60] || bank.cp[0x60] != GX_DIRECT || !bank.cpValid[0x80] ||
        !bank.xfValid[0x1041] || bank.xf[0x1041] != (6u << 7) ||
        !bank.xfValid[0x1051] || bank.xf[0x1051] != GX_PTIDENTITY - 64 ||
        !bank.matrixIndexValid[0] || ((bank.matrixIndex[0] >> 12) & 63) != GX_IDENTITY) return false;
    const auto& stage = state.stages[0];
    const auto add = [](const gx::MaterialOperation& op) {
        return op.operation == GX_TEV_ADD && op.bias == GX_TB_ZERO && op.scale == GX_CS_SCALE_1 &&
            op.clamp && op.output == GX_TEVPREV;
    };
    return stage.textureEnabled && stage.coordinate == 0 && stage.texture == 0 && stage.raster == 0 &&
        !stage.indirect && !stage.textureSwap && !stage.rasterSwap && state.swaps[0] ==
        std::array<std::uint8_t, 4>{0, 1, 2, 3} && add(stage.colorOp) && add(stage.alphaOp) &&
        stage.color == std::array<std::uint8_t, 4>{GX_CC_C1, GX_CC_RASC, GX_CC_TEXC, GX_CC_ZERO} &&
        stage.alpha == std::array<std::uint8_t, 4>{GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO};
}

inline bool configure(gx::CommandProcessor& processor, std::uint32_t paletteToken) {
    using u32 = std::uint32_t;
    const auto& bank = processor.registers();
    constexpr auto rgba = [](unsigned a, unsigned b, unsigned c, unsigned d, unsigned reg) {
        return (reg << 22) | (1u << 19) | (a << 12) | (b << 8) | (c << 4) | d;
    };
    constexpr auto alpha = [](unsigned a, unsigned b, unsigned c, unsigned d, unsigned reg) {
        return (reg << 22) | (1u << 19) | (a << 13) | (b << 10) | (c << 7) | (d << 4);
    };
    // The first GX stage aliases the base sample into an otherwise unused
    // register. The planner feeds the final PICA interpolation straight from
    // TEX0, so no intermediate TEV quantization touches the filtered sample.
    constexpr u32 stage0Rgb = rgba(GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC, GX_TEVREG2);
    constexpr u32 stage0Alpha = alpha(GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA, GX_TEVREG2);
    constexpr u32 stage1Rgb = rgba(GX_CC_TEXC, GX_CC_RASC, GX_CC_C2, GX_CC_ZERO, GX_TEVPREV);
    constexpr u32 stage1Alpha = alpha(GX_CA_ZERO, GX_CA_A2, GX_CA_RASA, GX_CA_ZERO, GX_TEVPREV);
    constexpr u32 unit1Order = 1 | (1 << 3) | (1 << 6); // map 1, coord 1, raster 0
    const u32 two = 2;
    const u32 vat = (bank.cp[0x80] & ~0x1ffu) | GX_TEX_ST | (GX_S16 << 1) | (fraction << 4);
    const u32 gen = (bank.bp[0] & ~((15u << 10) | 15u)) | (1u << 10) | 2u;
    const u32 order = (bank.bp[0x28] & ~(0x3ffu << 12)) | (unit1Order << 12);
    return processor.setDescriptor(GX_VA_TEX1, GX_DIRECT) && processor.writeCp(0x80, vat) &&
        processor.writeXf(0x103f, {&two, 1}) && processor.writeBp(0, gen) &&
        processor.writeBp(0x28, order) && processor.writeBp(0x11, 0) &&
        processor.writeBp(0xc0, stage0Rgb) && processor.writeBp(0xc1, stage0Alpha) &&
        processor.writeBp(0xc2, stage1Rgb) && processor.writeBp(0xc3, stage1Alpha) &&
        processor.writeBp(0xe0, 0) && processor.writeBp(0xe1, 0) && // unused first-stage PREV
        processor.writeBp(0x81, 0) && processor.writeBp(0x85, 0) && // nearest, clamp, no mipmaps
        processor.writeBp(0x89, (side - 1) | ((side - 1) << 10) | (GX_TF_RGBA8 << 20)) &&
        processor.writeBp(0x95, paletteToken);
}

inline bool keepsFragmentEquation(const gx::PicaMaterialPlan& plan) {
    using enum gx::MaterialSource;
    using enum gx::MaterialFunction;
    using Operand = gx::MaterialOperand;
    if (!plan.stageCount || plan.stageCount > 2 || plan.textureCount != 2 ||
        plan.textures[0] != gx::MaterialTextureBinding{0, 0} ||
        plan.textures[1] != gx::MaterialTextureBinding{1, 1} || plan.quantizedConstants ||
        plan.bufferUpdateAlpha || plan.bufferUpdateRgb || plan.projectiveTexture0) return false;
    const auto& stage = plan.stages[plan.stageCount - 1];
    return stage.rgb.function == interpolate && stage.rgb.scale == 0 &&
        stage.rgb.inputs == std::array<gx::MaterialInput, 3>{{{primary, Operand::color, false},
            {texture1, Operand::color, false}, {texture0, Operand::color, false}}} &&
        stage.alpha.function == modulate && stage.alpha.scale == 0 &&
        stage.alpha.inputs[0] == gx::MaterialInput{texture0, Operand::alpha, false} &&
        stage.alpha.inputs[1] == gx::MaterialInput{primary, Operand::alpha, false};
}

constexpr unsigned originalStride = sizeof(NativeWeatherQuad) / 4;
constexpr unsigned paletteStride = originalStride + 4;
using Wire = std::array<std::uint8_t, 3 + capacity * 4 * paletteStride>;

inline std::span<const std::uint8_t> encode(Wire& wire, const Batch& batch, unsigned first, unsigned end,
                                            bool withPalette) {
    const unsigned vertices = (end - first) * 4;
    wire[0] = std::uint8_t(GX_QUADS) | std::uint8_t(GX_VTXFMT0);
    wire[1] = vertices >> 8;
    wire[2] = vertices;
    auto* out = wire.data() + 3;
    if (!withPalette) {
        std::memcpy(out, batch.quads.data() + first, vertices * originalStride);
        return {wire.data(), 3 + vertices * originalStride};
    }
    for (unsigned i = first; i < end; ++i) {
        const unsigned at = batch.selectors[i];
        const unsigned s = 2 * (at % side) + 1, t = 2 * (at / side) + 1;
        auto* in = reinterpret_cast<const std::uint8_t*>(&batch.quads[i]);
        for (unsigned corner = 0; corner < 4; ++corner) {
            std::memcpy(out, in, originalStride);
            out[originalStride] = out[originalStride + 2] = 0;
            out[originalStride + 1] = s;
            out[originalStride + 3] = t;
            in += originalStride;
            out += paletteStride;
        }
    }
    return {wire.data(), 3 + vertices * paletteStride};
}

inline bool setEndpoint(gx::CommandProcessor& processor, GXColor c) {
    return processor.writeBp(0xfe, 0xffffff) && processor.writeBp(0xe4, c.r | (std::uint32_t(c.a) << 12)) &&
        processor.writeBp(0xe5, c.b | (std::uint32_t(c.g) << 12));
}

} // namespace dusk::native::mist
