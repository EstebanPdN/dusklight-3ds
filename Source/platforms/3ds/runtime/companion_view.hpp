#pragma once
#include <cstdint>
#include "companion_model.hpp"

// Draws the companion's Functional layout from a Snapshot (painter thread, or
// the Mac preview tool). Geometry is in the companion's logical canvas units
// (597.333 x 448), scaled once to the 320x240 lower screen.
namespace dusk::companion {

struct Assets {
    lower::Image block;       // clctres TT_BLOCK128_00: stone backdrop
    lower::Image plate;       // clctres IM_DUNGEON_MAP_FLOOR_PARTS_10: tab/context plates
    lower::Image line;        // clctres TT_LINE2: rules
    lower::Image mottle;      // clctres TT_YAKUSHIMA: window backing
    lower::Image flourish;    // clctres TT_KAZARI_2ND_OKAN_64
    lower::Image cell;        // clctres TT_SPOT_SQUARE3: item cell plate
    lower::Image digits[10];  // Main2D HUD digits
    lower::Image buttonBase;  // Main2D A-button base, for the X/Y faces
    lower::Rgba xyBlack[2], xyWhite[2];
    bool xyTint = false;
    lower::Image faceLink, faceWolf;  // transform corner portraits
    lower::Image heartBase, heartPart[4];
    // Item icons by item number (one composited image per item).
    const lower::Image* (*icon)(int item) = nullptr;
};
Assets& assets();

// Text tiers: exact divisions of the font's 24-pixel cells at k = 15/28.
constexpr float TEXT_S = 14.933f;  // 8 px
constexpr float TEXT_M = 22.4f;    // 12 px

// Fixed geometry, shared with the touch logic.
namespace layout {
constexpr float W = CANVAS_W, H = CANVAS_H;
constexpr float TOPBAR_H = 28, TABS_H = 44, CORNER = 84, GAP = 6;
constexpr float WX0 = 96, WX1 = W - 96, WY0 = 32, WY1 = H - TABS_H - 4;
constexpr float TAB_W = (WX1 - WX0 - 6) / 3, TAB_TOP = H - TABS_H;
// Corners: 0 transform (TL), 1 slot I (TR), 2 Z (BL), 3 slot II (BR)
constexpr float CORNER_X[4] = {GAP, W - GAP - CORNER, GAP, W - GAP - CORNER};
constexpr float CORNER_Y[4] = {TOPBAR_H + GAP, TOPBAR_H + GAP, H - GAP - CORNER, H - GAP - CORNER};
// Both faces occupy the same 41-pixel square on the physical screen.
constexpr float PIXEL = CANVAS_H / 240;
constexpr float BTN = 41 * PIXEL;
constexpr float XY_X[2] = {274 * PIXEL, 274 * PIXEL};
constexpr float XY_Y[2] = {78 * PIXEL, 136 * PIXEL};
// Left column
constexpr float RUPEE_Y0 = 126, RUPEE_Y1 = 170;
constexpr float CTX_X0 = 6, CTX_Y0 = 186, CTX_X1 = 96, CTX_Y1 = 230;
constexpr float INFO_Y0 = 246, INFO_Y1 = 350;
// ITEMS page grid
constexpr float PAGE_X0 = 100, PAGE_Y0 = 40, PAGE_X1 = WX1 - 2, PAGE_Y1 = 392;
constexpr float CELL = 62, GRID_X = (PAGE_X0 + PAGE_X1) * 0.5f - 155, GRID_Y = 40;
float cellX(int gx);
float cellY(int gy);
}  // namespace layout

// The 5x5 inventory table: slot per cell (-1 empty cell).
extern const int INV_CELL_SLOT[25];

// Repaints the tiles that changed; returns how many rectangles were drawn.
int drawDashboard(const Snapshot& s);
// Section times of drawDashboard: background, top bar, window and page,
// corners, left column, X/Y, tabs, map overlay, dry pass. gSectionClock unset = off.
constexpr int SECTION_COUNT = 9;  // 8: the dry pass
extern std::uint64_t (*gSectionClock)();
extern std::uint64_t gSectionTicks[SECTION_COUNT];

}  // namespace dusk::companion
