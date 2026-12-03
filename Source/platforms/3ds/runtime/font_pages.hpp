#pragma once
#include <cstdint>
#include <span>

namespace dusk::native {
// The original GLY1 block remains caller-owned. This bounded render-owner
// adapter copies one validated page into a BTI and aliases its original image.
bool registerFontPage(const void* font,std::span<const std::uint8_t> gly1,unsigned page);
// Nine 128-pixel I4 pages share a 512-pixel texture. The eight-pixel gutters
// reproduce GX_CLAMP with linear filtering at the edge of each original page.
struct FontAtlas {
    static constexpr unsigned size = 512, pageSize = 128, gutter = 8;
    static constexpr unsigned stride = pageSize + 2 * gutter;
    static constexpr unsigned pageX(unsigned page) { return gutter + (page % 3) * stride; }
    static constexpr unsigned pageY(unsigned page) { return gutter + (page / 3) * stride; }
};
void* registerFontAtlas(const void* font, std::span<const std::uint8_t> gly1);
bool releaseFontPages(const void* font);
std::size_t fontPageBytes();
}
