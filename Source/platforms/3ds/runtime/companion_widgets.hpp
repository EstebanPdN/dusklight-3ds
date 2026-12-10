#pragma once
#include "companion_view.hpp"

// Shared look of the companion: palette and widgets (companion_view.cpp), for
// the page modules (MAP, COLLECTION). Painter thread / Mac preview only.
namespace dusk::companion {
using lower::Rgba;
using lower::rgba;
using lower::hex;

// Palette (companion_internal.h:115-129, companion_gfx.cpp:315-364)
inline constexpr Rgba COL_BG = rgba(17, 17, 16);
inline constexpr Rgba COL_WINDOW = rgba(24, 24, 22, 248);
inline constexpr Rgba COL_FRAME = rgba(108, 102, 90);
inline constexpr Rgba COL_SIDE_RULE = rgba(74, 68, 58, 235);
inline constexpr Rgba TEXT_MAIN = hex(0xF0E8D0FF);
inline constexpr Rgba TEXT_DIM = hex(0xA69C82FF);
inline constexpr Rgba TEXT_ACCENT = hex(0xE9CE8EFF);
inline constexpr Rgba TEXT_TAB_ACTIVE = hex(0x2E2415FF);
inline constexpr Rgba TEXT_WARN = hex(0xF0A050FF);
inline constexpr Rgba RIM_GOLD = rgba(198, 166, 104), RIM_GREY = rgba(104, 99, 88);
inline constexpr Rgba CELL_SEL = rgba(236, 208, 84);
inline constexpr Rgba CHIP = rgba(10, 9, 7, 210);
inline constexpr Rgba RING_HOT = rgba(235, 200, 90);
inline constexpr Rgba RING_XY[2] = {rgba(110, 145, 210), rgba(105, 190, 130)};
inline constexpr Rgba SLOT_FRAME = rgba(110, 145, 210, 235);
inline constexpr Rgba TRANSPARENT = rgba(0, 0, 0, 0);


Rgba withAlpha(Rgba c, int a);
Rgba lift(Rgba c, int add, int a);
// Gold-rimmed bevelled button (companion_gfx.cpp:349); m = chamfered corners.
void beveledButton(float x0, float y0, float x1, float y1, bool enabled, unsigned m = 15);
void beveledBorder(float x0, float y0, float x1, float y1, bool enabled, unsigned m);
// Tab/context plate art inside a chamfered shape (companion_gfx.cpp:430).
void chamferPlate(float x0, float y0, float x1, float y1, float ch, bool selected, unsigned m);
// The game's item cell plate tinted to `fill` (companion_gfx.cpp:1025).
void menuBox(float x0, float y0, float x1, float y1, Rgba fill);
void lineRule(float x, float y, float w, float h, float alpha, Rgba black, Rgba white);
// Item icon (or ICON_MIDNA) contained in a size x size square at (x, y).
void icon(int item, float x, float y, float size, float opacity = 1.0f);
// The game's HUD digits; y is the glyph top.
float hudNumberWidth(int value, float digitH);
void hudNumber(int value, float x, float y, float digitH, float opacity = 1.0f);
void ammoChip(int ammo, float cx, float bottom, float digitH);

}  // namespace dusk::companion
