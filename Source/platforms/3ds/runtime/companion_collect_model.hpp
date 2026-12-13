#pragma once
#include <cstdint>

// COLLECTION page: the state carried in the Snapshot (plain data, memcmp-compared
// every frame) and the page geometry both sides need. The painter draws from it
// (companion_collect.cpp) and the game side hit-tests the very same rects
// (companion_collect_game.cpp), because the painter never reports anything back.
// Port of companion_collect.cpp / companion_touch.cpp:478-551 (PC companion).
namespace dusk::companion {

// Views of the page (the PC's s_collectTab).
enum : std::uint8_t { COLLECT_OVERVIEW, COLLECT_BUGS, COLLECT_FISH, COLLECT_SKILLS, COLLECT_MAIL };

constexpr int COLLECT_MAIL_MAX = 16;    // the game has 16 letters (dMenu_Letter::letter_data)
// Wrapped reader body, lines joined by '\n'. The longest text in the US game
// (letter 0x0A9C) wraps to 481 bytes and 18 lines; the Snapshot exists three
// times (game, published, painter), so this stays about three times that.
constexpr int COLLECT_BODY_MAX = 1536;
constexpr int COLLECT_BODY_LINES = 64;

// Archive art decoded by the game side under the extra icon keys
// COLLECT_ART_KEY + n (ICON_EXTRA_BASE + 64 .. + 95 belong to this page).
constexpr int COLLECT_ART_KEY = 0x101 + 64;
enum : int {
    ART_FISH = 0,     // clctres ni_item_icon_fish
    ART_SCROLL = 1,   // clctres ni_item_icon_makimono, pre-tilted (collectTiltScroll)
    ART_LETTER = 2,   // clctres ni_item_icon_letter
    ART_SCENT = 3,    // 3..7 clctres ni_nioi_{medicin, child, fish, iria, pou}
    ART_QUIVER = 8,   // 8..10 ItemIcon ni_yadutu{1,2,3}_48
    ART_MSG = 11,     // 11..31 message icons, one per texture (COLLECT_MSG_TEX)
    ART_COUNT = 32,
};
// The tilted scroll art is a square this much larger than the scroll's height.
constexpr float COLLECT_TILT_PAD = 1.08f;

// Inline message icons: getStringFull writes 0x02 followed by (COutFont_c index + 1).
// Index -> texture slot (COutFont_c::getBtiName, d_msg_out_font.cpp:803); -1 none.
constexpr int COLLECT_MSG_ICONS = 44;
constexpr std::int8_t COLLECT_MSG_SLOT[COLLECT_MSG_ICONS] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9,                    // A B C L R X Y Z D-pad stick
    10, 10, 10, 10, 9, 9, 9, 9, 9, 9,                // 10..19
    11, 11, 11, 12, 11, 13, 14, 15, 16, 10,          // 20..29: targets, warp, heart, quaver
    17, -1, -1, -1, -1, -1, -1, -1, -1, -1,          // 30 rupee
    -1, 18, 19, 20,                                  // 41 bomb bag, 42/43 bullets
};
constexpr int COLLECT_MSG_TEXTURES = 21;
constexpr const char* COLLECT_MSG_TEX[COLLECT_MSG_TEXTURES] = {
    "font_00", "font_01", "font_09", "font_04", "font_05", "font_02", "font_03", "font_06",
    "font_08", "font_07_01", "font_10", "font_15", "font_12", "im_map_icon_portal_4ia_40_05",
    "font_16_backlight", "font_13", "font_14", "im_zelda_item_icon_rupy_13", "st_bompoach_lv1",
    "font_46", "font_47",
};
constexpr int COLLECT_MSG_ITEMICON_SLOT = 18;  // the bomb bag lives in the ItemIcon archive

struct CollectSnapshot {
    // Four-byte members first, then two-byte, then bytes: no padding to compare.
    float zoomT = 1;          // section growing out of its overview cell, 0..1
    float zoomFrom[4] = {};   // that cell (x0 y0 x1 y1); none when x1 <= x0
    float readerT = 1;        // reader growing out of its row, 0..1
    float readerFrom[4] = {};
    float listScroll = 0;     // skills / mail list, logical units
    float bodyScroll = 0;     // reader body
    std::uint32_t art = 0;    // bit n: COLLECT_ART_KEY + n is decoded
    std::uint32_t bugs = 0;   // bit i: golden bug M_BEETLE + i caught
    std::uint32_t bugArt = 0; // bit i: its icon is decoded
    std::uint32_t bodyHang[2] = {};  // bit per body line: hangs under a bullet
    std::uint16_t fishNum[6] = {};
    std::uint16_t fishSize[6] = {};  // the record, in the game's own display unit
    std::uint8_t view = COLLECT_OVERVIEW;
    std::int8_t reader = -1;    // open entry: skill row 0..6 or save letter index
    std::int8_t pressRow = -1;  // row under a finger that may still become a tap
    bool zoomClosing = false;
    bool readerClosing = false;
    // Overview
    std::uint8_t gearItem[7] = {};             // dItemNo per gear box
    std::uint8_t gearOwned = 0, gearWorn = 0;  // bit per gear box
    std::uint8_t arrowMax = 0;
    std::uint8_t quiver = 0;  // quiver art 0..2
    bool hasBow = false;
    std::uint8_t skills = 0;  // learned bit per skill row (display order)
    std::uint8_t fish = 0;    // species caught
    std::uint8_t letters = 0;
    std::uint8_t scent = 0xFF;  // scent art 0..4, 0xFF none
    std::uint8_t mask = 0;      // 0 none, 1 Fused Shadows, 2 Mirror Shards
    std::uint8_t maskHave = 0, maskTotal = 3;
    // Sections and the reader (filled while they are open)
    std::uint8_t mailCount = 0;
    std::uint8_t bodyLines = 0;
    std::uint8_t mailLetter[COLLECT_MAIL_MAX] = {};  // save letter index per row, newest first
    char scentName[32] = "";
    char title[32] = "";  // the open section's own name
    char skillOrdinal[7][16] = {};
    char skillName[7][24] = {};
    char fishName[6][24] = {};
    char mailSubject[COLLECT_MAIL_MAX][40] = {};
    char mailSender[COLLECT_MAIL_MAX][20] = {};
    char readerTitle[48] = "";
    char readerCorner[32] = "";
    char body[COLLECT_BODY_MAX] = "";
};

// ---- Geometry (logical canvas units), shared by drawing and touch.
namespace collect {
// The page rect (layout::PAGE_X0.. in companion_view.hpp; checked there).
constexpr float X0 = 100, Y0 = 40, X1 = 597.333f - 96 - 2, Y1 = 392;
constexpr float TOP = Y0 + 4;  // overview and section content start here

// Overview (companion_collect.cpp:308-333)
constexpr float GEAR_S = 50, GEAR_GAP = 9, GEAR_PAD = 16;
constexpr float ROW_INSET = 16, ROW_H = 44, ROW_GAP = 8, CELL_GAP = 14;
constexpr float HEART = 132;
// Counter cells, row-major 3x2: 0 quiver, 1 bugs, 2 skills, 3 poe, 4 fish, 5 mail.
constexpr int CELL_QUIVER = 0, CELL_BUGS = 1, CELL_SKILLS = 2, CELL_POE = 3, CELL_FISH = 4, CELL_MAIL = 5;
struct Overview {
    float gearX, blockTop, blockBottom, row4, row5, gridX0, gridX1, cellW;
};
constexpr Overview overview(float x0, float y0, float x1) {
    const float blockTop = y0 + 2, blockBottom = blockTop + 3 * GEAR_S + 2 * GEAR_GAP;
    const float row4 = blockBottom + 8, row5 = row4 + 2 * ROW_H + ROW_GAP + 8;
    const float gx0 = x0 + ROW_INSET, gx1 = x1 - ROW_INSET;
    return {x0 + GEAR_PAD, blockTop, blockBottom, row4, row5, gx0, gx1, (gx1 - gx0 - 2 * CELL_GAP) / 3};
}
// Gear boxes: row 0 swords (2), row 1 shields (2), row 2 clothes (3).
inline void gearBox(const Overview& o, int i, float& x, float& y) {
    const int row = i < 2 ? 0 : i < 4 ? 1 : 2, col = i < 2 ? i : i < 4 ? i - 2 : i - 4;
    x = o.gearX + float(col) * (GEAR_S + GEAR_GAP);
    y = o.blockTop + float(row) * (GEAR_S + GEAR_GAP);
}
inline void counterCell(const Overview& o, int cell, float r[4]) {
    r[0] = o.gridX0 + float(cell % 3) * (o.cellW + CELL_GAP);
    r[1] = o.row4 + float(cell / 3) * (ROW_H + ROW_GAP);
    r[2] = r[0] + o.cellW;
    r[3] = r[1] + ROW_H;
}
// The overview cell each section grows out of.
constexpr int sectionCell(int view) {
    return view == COLLECT_BUGS ? CELL_BUGS : view == COLLECT_FISH ? CELL_FISH : view == COLLECT_SKILLS ? CELL_SKILLS : CELL_MAIL;
}

// Section header (companion_collect.cpp:473-520) and lists below it.
constexpr float HEAD_ICON = 26;
constexpr float LIST_TOP = TOP + HEAD_ICON + 14;
constexpr float LIST_VIEW_H = Y1 - LIST_TOP;
constexpr float ROWS_RIGHT = 12;    // rows stop short of x1: the scroll hint's lane
constexpr float ROW_MIN_SHOWN = 15; // a row must show this much to take a tap (8 px)
// 3DS: 38 + 6 instead of 44 + 8, so all seven skills fit without scrolling.
constexpr float SKILL_ROW_H = 38, SKILL_GAP = 6;
constexpr float MAIL_ROW_H = 40, MAIL_GAP = 6;
constexpr float listContentH(int rows, float rowH, float gap) {
    return rows > 0 ? float(rows) * rowH + float(rows - 1) * gap : 0;
}
// "< Back" plate of the reader header.
constexpr float BACK_X0 = X0 + 2, BACK_Y0 = TOP + 1, BACK_W = 84, BACK_H = 26;
// Reader (companion_collect.cpp:818-939): wrap width, boxed body, line pitch.
constexpr float WRAP_W = X1 - X0 - 36;
constexpr float READER_HEAD = TOP + 28;          // title row top
constexpr float READER_BOX_Y0 = READER_HEAD + 28, READER_BOX_Y1 = Y1 - 2;
constexpr float READER_TEXT_BOTTOM = READER_BOX_Y1 - 6;
constexpr float READER_LINE_H = 20.533f;         // 11 px
constexpr float READER_VIEW_H = READER_TEXT_BOTTOM - READER_BOX_Y0 - 12;
constexpr float MSG_ICON = 17, MSG_SLOT = 19;    // inline icon and the width it takes
// Slop before a pressed row turns into a scroll (companion_touch.cpp).
constexpr float TAP_SLOP = 10;
}  // namespace collect

}  // namespace dusk::companion
