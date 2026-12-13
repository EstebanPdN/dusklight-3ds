#include "companion_pages.hpp"
#include "companion_widgets.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// COLLECTION page drawing (painter thread and the Mac preview): the overview of
// gear, heart pieces, counters, scent and Fused Shadows; the Bugs, Fish, Skills
// and Mail sections, which grow out of their overview cell; the skill and letter
// reader, which grows out of its row. Port of companion_collect.cpp (PC companion,
// Functional layout). Everything drawn comes from s.collect: no game memory here.
namespace dusk::companion {
using namespace dusk::native::lower;
using namespace layout;
using namespace collect;

static_assert(X0 == PAGE_X0 && Y0 == PAGE_Y0 && X1 == PAGE_X1 && Y1 == PAGE_Y1, "collect page rect");
static_assert(COLLECT_ART_KEY == ICON_EXTRA_BASE + 64 && COLLECT_ART_KEY + ART_COUNT <= ICON_EXTRA_BASE + ICON_EXTRA_COUNT,
              "collect art keys");
static_assert(ART_MSG + COLLECT_MSG_TEXTURES == ART_COUNT, "message icon keys");
static_assert(sizeof(CollectSnapshot) % 4 == 0, "no tail padding in the snapshot");

namespace {
constexpr Rgba CELL_FILL = hex(0x22201DFF);    // overview cell plate (companion_collect.cpp:25)
constexpr Rgba ROW_PRESSED = hex(0x5A4A2AFF);  // list row under the finger
constexpr Rgba BOX_FRAME = rgba(90, 84, 74, 210);
constexpr Rgba BAR_BG = rgba(10, 9, 7, 210), BAR_FILL = rgba(235, 200, 90);
constexpr Rgba SCROLL_KNOB = rgba(166, 156, 130, 120);
constexpr float DIM = 55.0f / 255.0f;  // not-yet-owned art
constexpr float PX = 28.0f / 15.0f;    // one 3DS pixel in logical units

int bitCount(std::uint32_t v) {
    int n = 0;
    for (; v; v &= v - 1) {
        ++n;
    }
    return n;
}
float lerp(float a, float b, float t) { return a + (b - a) * t; }

// The page draws inside the lead's content-window clip and fade: both are
// narrowed here and put back, never replaced.
struct AlphaScope {
    float prev;
    explicit AlphaScope(float mul) : prev(alpha()) { setAlpha(prev * mul); }
    ~AlphaScope() { setAlpha(prev); }
};
struct ClipScope {
    float prev[4];
    ClipScope(float x0, float y0, float x1, float y1) {
        getClip(prev);
        setClip(std::max(x0, prev[0]), std::max(y0, prev[1]), std::min(x1, prev[2]), std::min(y1, prev[3]));
    }
    ~ClipScope() { setClip(prev[0], prev[1], prev[2], prev[3]); }
};

// Archive art the game side decoded for this page; null until it is.
const Image* art(const CollectSnapshot& c, int n) {
    if (n < 0 || n >= ART_COUNT || !(c.art & (1u << n)) || !assets().icon) {
        return nullptr;
    }
    const Image* im = assets().icon(COLLECT_ART_KEY + n);
    return im && im->valid() ? im : nullptr;
}
// Stretched to the square, as drawTimg does (companion_gfx.cpp:868).
void drawArt(const CollectSnapshot& c, int n, float x, float y, float size, float opacity) {
    if (const Image* im = art(c, n)) {
        drawImage(*im, x, y, x + size, y + size, opacity);
    }
}
// The skills scroll, tilted top-right to bottom-left as in the pause menu, its
// height `size`, centred in the size x size slot (companion_collect.cpp:51-58).
void drawScroll(const CollectSnapshot& c, float x, float y, float size, float opacity) {
    if (const Image* im = art(c, ART_SCROLL)) {
        const float side = size * COLLECT_TILT_PAD, cx = x + size * 0.5f, cy = y + size * 0.5f;
        drawImage(*im, cx - side * 0.5f, cy - side * 0.5f, cx + side * 0.5f, cy + side * 0.5f, opacity);
    }
}

// Text never shrinks below TEXT_S (8 px): what does not fit is cut with "...".
void textFit(const char* text, float x, float baseline, float size, float maxW, Rgba color,
             TextAlign align = alignLeft) {
    if (!text || !text[0]) {
        return;
    }
    if (textWidth(text, size) <= maxW) {
        drawText(text, x, baseline, size, color, align);
        return;
    }
    char buf[128];
    const float room = maxW - textWidth("...", size);
    int n = 0;
    float w = 0;
    for (; text[n] && n < int(sizeof(buf)) - 4; ++n) {
        const char one[2] = {text[n], 0};
        const float cw = textWidth(one, size);
        if (w + cw > room) {
            break;
        }
        w += cw;
    }
    while (n > 0 && text[n - 1] == ' ') {
        --n;
    }
    std::memcpy(buf, text, std::size_t(n));
    std::memcpy(buf + n, "...", 4);
    drawText(buf, x, baseline, size, color, align);
}

// The item cell plate for the page's wide boxes (counters, panels, rows): caps
// at the plate's natural aspect, only its centre column stretched between them,
// so the rounded ends keep their shape (drawMenuBox, companion_gfx.cpp:1066-1090).
// Square boxes go through the shared menuBox.
void cellBox(float x0, float y0, float x1, float y1, Rgba fill) {
    const Image& plate = assets().cell;
    const float w = x1 - x0, h = y1 - y0;
    const float natW = plate.valid() ? h * float(plate.width) / float(plate.height) : w;
    if (w <= natW + 2) {
        menuBox(x0, y0, x1, y1, fill);
        return;
    }
    fillChamfer(x0 + 1, y0 + 1, x1 - 1, y1 - 1, std::min(7.0f, std::min(w, h) * 0.12f), fill);
    const Rgba black = lift(fill, -6, 0), white = lift(fill, 82, 255);
    const float op = fill.a / 255.0f, cap = natW * 0.45f;
    {
        ClipScope clip(x0, y0, x0 + cap, y1);
        drawImage(plate, x0, y0, x0 + natW, y1, black, white, op);
    }
    {
        ClipScope clip(x1 - cap, y0, x1, y1);
        drawImage(plate, x1 - natW, y0, x1, y1, black, white, op);
    }
    ClipScope clip(x0 + cap, y0, x1 - cap, y1);
    const float bigW = (w - 2 * cap) / 0.10f, mid = (x0 + x1) * 0.5f;
    drawImage(plate, mid - bigW * 0.5f, y0, mid + bigW * 0.5f, y1, black, white, op);
}

void detailBox(float x0, float y0, float x1, float y1) {  // companion_gfx.cpp:386
    fillRect(x0, y0, x1, y1, COL_WINDOW);
    drawChamferFrame(x0, y0, x1, y1, 0, PX, BOX_FRAME);
}

void scrollHint(float x1, float y0, float y1, float scroll, float maxScroll, float viewH, float contentH) {
    if (maxScroll <= 0) {  // companion_gfx.cpp:541, two pixels wide here
        return;
    }
    const float track = y1 - y0 - 8, knobH = track * viewH / contentH;
    const float knobY = y0 + 4 + (track - knobH) * (scroll / maxScroll);
    fillRect(x1 - 2 - 2 * PX, knobY, x1 - 2, knobY + knobH, SCROLL_KNOB);
}

// The reader header's "< Back" plate: the Save/Options plate, cream when lit
// (drawTabPlate, companion_gfx.cpp:1110).
void backPlate(float x, float y) {
    const Image& plate = assets().plate;
    if (plate.valid()) {
        drawImage(plate, x, y, x + BACK_W, y + BACK_H, hex(0x726C60FF), hex(0xF4EEDEFF));
    } else {
        fillRect(x, y, x + BACK_W, y + BACK_H, rgba(214, 206, 186));
    }
    drawText("< Back", x + BACK_W * 0.5f, y + BACK_H * 0.5f + 5, TEXT_S, TEXT_TAB_ACTIVE, alignCenter);
}

// Section identity on the right, right-aligned before its icon; the Back plate
// on the left in a reader only. Returns the icon's left edge.
float sectionHeader(float x0, float y0, float x1, float iconSize, const char* title, bool detail) {
    if (detail) {
        backPlate(x0 + (BACK_X0 - X0), y0 + (BACK_Y0 - TOP));
    }
    const float iconX = x1 - 6 - iconSize;
    const float leftLimit = x0 + (detail ? (BACK_X0 - X0) + BACK_W + 8 : 6);
    textFit(title, iconX - 8, y0 + 19, TEXT_S, iconX - 8 - leftLimit, TEXT_DIM, alignRight);
    return iconX;
}

// ------------------------------------------------------------ overview
void counterGrid(const Snapshot& s, const Overview& o) {
    const CollectSnapshot& c = s.collect;
    const float iconSize = ROW_H - 18;
    for (int cell = 0; cell < 6; ++cell) {
        float r[4];
        counterCell(o, cell, r);
        cellBox(r[0], r[1], r[2], r[3], CELL_FILL);
        const float ix = r[0] + 8, iy = r[1] + (ROW_H - iconSize) * 0.5f;
        float pad = 8;
        char text[16] = "-";
        switch (cell) {
        case CELL_QUIVER:
            drawArt(c, ART_QUIVER + std::min<int>(c.quiver, 2), ix, iy, iconSize, c.hasBow ? 1.0f : DIM);
            if (c.hasBow) {
                std::snprintf(text, sizeof(text), "%d", c.arrowMax);
            }
            break;
        case CELL_BUGS: {
            const int bugs = bitCount(c.bugs);
            icon(ITEM_M_BEETLE, ix, iy, iconSize, bugs > 0 ? 1.0f : DIM);
            std::snprintf(text, sizeof(text), "%d/24", bugs);
            break;
        }
        case CELL_SKILLS: {
            const int skills = bitCount(c.skills);
            const float sc = iconSize * 0.82f;  // tilted: its box is taller than the slot
            drawScroll(c, ix + (iconSize - sc) * 0.5f, iy + (iconSize - sc) * 0.5f, sc, skills > 0 ? 1.0f : DIM);
            pad = 12;
            std::snprintf(text, sizeof(text), "%d/7", skills);
            break;
        }
        case CELL_POE:
            icon(ITEM_POU_SPIRIT, ix, iy, iconSize, s.poes > 0 ? 1.0f : DIM);
            if (s.poes > 0) {
                std::snprintf(text, sizeof(text), "%d", s.poes);
            }
            break;
        case CELL_FISH:
            drawArt(c, ART_FISH, ix, iy, iconSize, c.fish > 0 ? 1.0f : DIM);
            std::snprintf(text, sizeof(text), "%d/6", c.fish);
            break;
        default:
            drawArt(c, ART_LETTER, ix, iy, iconSize, c.letters > 0 ? 1.0f : DIM);
            if (c.letters > 0) {
                std::snprintf(text, sizeof(text), "%d", c.letters);
            }
            break;
        }
        drawText(text, ix + iconSize + pad, r[1] + ROW_H * 0.5f + 5, TEXT_S, TEXT_MAIN);
    }
}

// Half-width Scent panel and half-width Fused Shadows / Mirror Shards meter.
void scentAndShadows(const CollectSnapshot& c, const Overview& o) {
    const float x0 = o.gridX0, x1 = o.gridX1, rowY = o.row5;
    const float half = (x1 - x0 - CELL_GAP) * 0.5f;
    cellBox(x0, rowY, x0 + half, rowY + ROW_H, CELL_FILL);
    const float sIcon = 30, iy = rowY + (ROW_H - sIcon) * 0.5f;
    const bool scent = c.scent < 5;
    drawArt(c, ART_SCENT + (scent ? c.scent : 0), x0 + 10, iy, sIcon, scent ? 1.0f : DIM);
    const float scentX = x0 + 10 + sIcon + 6;
    textFit(scent && c.scentName[0] ? c.scentName : "-", scentX, rowY + ROW_H * 0.5f + 5, TEXT_S,
            x0 + half - 6 - scentX, TEXT_MAIN);

    const float fx0 = x0 + half + CELL_GAP;
    cellBox(fx0, rowY, x1, rowY + ROW_H, CELL_FILL);
    const char* label = c.mask == 2 ? "Mirror Shards" : "Fused Shadows";
    char count[8] = "-";
    if (c.mask != 0) {
        std::snprintf(count, sizeof(count), "%d/%d", c.maskHave, c.maskTotal);
    }
    const float countX = x1 - 10 - textWidth(count, TEXT_S);
    textFit(label, fx0 + 10, rowY + 19, TEXT_S, countX - 8 - (fx0 + 10), c.mask ? TEXT_MAIN : TEXT_DIM);
    drawText(count, countX, rowY + 19, TEXT_S, c.mask ? TEXT_ACCENT : TEXT_DIM);
    const float bx0 = fx0 + 10, bx1 = x1 - 10;
    fillRect(bx0, rowY + 26, bx1, rowY + 38, BAR_BG);
    if (c.mask != 0 && c.maskHave > 0 && c.maskTotal > 0) {
        const float f = std::min(1.0f, float(c.maskHave) / float(c.maskTotal));
        fillRect(bx0 + 1, rowY + 27, bx0 + 1 + (bx1 - bx0 - 2) * f, rowY + 37, BAR_FILL);
    }
}

void drawOverview(const Snapshot& s, float x0, float y0, float x1, float y1) {
    const CollectSnapshot& c = s.collect;
    const Overview o = collect::overview(x0, y0, x1);
    for (int i = 0; i < 7; ++i) {  // swords, shields, clothes: tap to equip
        float bx, by;
        gearBox(o, i, bx, by);
        menuBox(bx, by, bx + GEAR_S, by + GEAR_S, (c.gearWorn >> i & 1) ? CELL_SEL : CELL_FILL);
        icon(c.gearItem[i], bx + 3, by + 3, GEAR_S - 6, (c.gearOwned >> i & 1) ? 1.0f : DIM);
    }
    // Heart pieces: the pause menu's base plus one cumulative wedge per piece.
    const float leftEdge = o.gearX + 2 * (GEAR_S + GEAR_GAP);
    const float cx = std::min((leftEdge + x1) * 0.5f + 25, x1 - 14 - HEART * 0.5f);
    const float hx = cx - HEART * 0.5f, hy = (o.blockTop + o.blockBottom) * 0.5f - HEART * 0.5f;
    const Assets& a = assets();
    if (a.heartBase.valid()) {
        drawImage(a.heartBase, hx, hy, hx + HEART, hy + HEART);
        for (int i = 0; i < std::min(s.heartPieces, 4); ++i) {
            if (a.heartPart[i].valid()) {
                drawImage(a.heartPart[i], hx, hy, hx + HEART, hy + HEART);
            }
        }
    }
    counterGrid(s, o);
    scentAndShadows(c, o);
    if (s.ui.messageFrames > 0 && s.ui.message[0]) {  // equip feedback under the last row
        textFit(s.ui.message, o.gridX0, (o.row5 + ROW_H + y1) * 0.5f + 5, TEXT_S, o.gridX1 - o.gridX0, TEXT_WARN);
    }
}

// ------------------------------------------------------------ sections
void drawBugs(const CollectSnapshot& c, float x0, float y0, float x1) {
    char title[64];
    std::snprintf(title, sizeof(title), "%s  %d/24", c.title, bitCount(c.bugs));
    const float iconX = sectionHeader(x0, y0, x1, HEAD_ICON, title, false);
    icon(ITEM_M_BEETLE, iconX, y0 + 2, HEAD_ICON);
    y0 += HEAD_ICON + 14;
    const float cell = (x1 - x0) / 6, bugIcon = std::min(44.0f, cell - 8);
    for (int i = 0; i < 24; ++i) {
        if (!(c.bugArt >> i & 1)) {
            continue;
        }
        const float bx = x0 + float(i % 6) * cell + (cell - bugIcon) * 0.5f;
        const float by = y0 + 4 + float(i / 6) * (bugIcon + 6);
        icon(ITEM_M_BEETLE + i, bx, by, bugIcon, (c.bugs >> i & 1) ? 1.0f : DIM);
    }
}

void drawFish(const CollectSnapshot& c, float x0, float y0, float x1) {
    char title[64];
    std::snprintf(title, sizeof(title), "%s  %d/6", c.title, c.fish);
    const float iconX = sectionHeader(x0, y0, x1, HEAD_ICON, title, false);
    drawArt(c, ART_FISH, iconX, y0 + 2, HEAD_ICON, 1);
    const float w = x1 - x0, colName = x0 + 10, colCaught = x0 + w * 0.58f, colRecord = x0 + w * 0.80f;
    const float headY = y0 + HEAD_ICON + 28;
    drawText("Species", colName, headY, TEXT_S, TEXT_DIM);
    drawText("Caught", colCaught, headY, TEXT_S, TEXT_DIM);
    drawText("Record", colRecord, headY, TEXT_S, TEXT_DIM);
    for (int i = 0; i < 6; ++i) {
        const float fy = headY + 26 + 26 * float(i);
        const int num = c.fishNum[i];
        const Rgba col = num > 0 ? TEXT_MAIN : TEXT_DIM;
        textFit(c.fishName[i][0] ? c.fishName[i] : "-", colName, fy, TEXT_S, colCaught - 8 - colName, col);
        char n[8] = "-", size[8] = "-";
        if (num > 0) {
            std::snprintf(n, sizeof(n), "%d", num);
            std::snprintf(size, sizeof(size), "%d", c.fishSize[i]);
        }
        drawText(n, colCaught, fy, TEXT_S, col);
        drawText(size, colRecord, fy, TEXT_S, col);
    }
}

void drawSkillsList(const CollectSnapshot& c, float x0, float y0, float x1, float y1) {
    char title[64];
    std::snprintf(title, sizeof(title), "%s  %d/7", c.title, bitCount(c.skills));
    const float iconX = sectionHeader(x0, y0, x1, HEAD_ICON, title, false);
    drawScroll(c, iconX, y0 + 2, HEAD_ICON, 1);
    y0 += HEAD_ICON + 14;
    const float viewH = y1 - y0, contentH = listContentH(7, SKILL_ROW_H, SKILL_GAP);
    const float maxScroll = std::max(0.0f, contentH - viewH);
    const float scroll = std::clamp(c.listScroll, 0.0f, maxScroll);
    const float rx1 = x1 - ROWS_RIGHT;
    {
        ClipScope clip(x0, y0, x1, y1);
        for (int i = 0; i < 7; ++i) {
            const float ry = y0 + float(i) * (SKILL_ROW_H + SKILL_GAP) - scroll, base = ry + SKILL_ROW_H * 0.5f + 5;
            if (ry < y0 - SKILL_ROW_H || ry > y1) {
                continue;
            }
            cellBox(x0, ry, rx1, ry + SKILL_ROW_H, i == c.pressRow ? ROW_PRESSED : CELL_FILL);
            const bool got = c.skills >> i & 1;
            drawScroll(c, x0 + 12, ry + (SKILL_ROW_H - 28) * 0.5f, 28, got ? 1.0f : DIM);
            constexpr float ORD_X = 54, NAME_X = 210;  // two fixed columns
            textFit(c.skillOrdinal[i], x0 + ORD_X, base, TEXT_S, NAME_X - ORD_X - 6, got ? TEXT_MAIN : TEXT_DIM);
            if (got) {
                textFit(c.skillName[i], x0 + NAME_X, base, TEXT_S, rx1 - 34 - (x0 + NAME_X), TEXT_ACCENT);
                drawText(">", rx1 - 26, base, TEXT_S, TEXT_DIM);
            } else {
                drawText("???", x0 + NAME_X, base, TEXT_S, TEXT_DIM);
            }
        }
    }
    scrollHint(x1, y0, y1, scroll, maxScroll, viewH, contentH);
}

void drawMailList(const CollectSnapshot& c, float x0, float y0, float x1, float y1) {
    char title[64];
    std::snprintf(title, sizeof(title), "%s  %d", c.title, c.letters);
    const float iconX = sectionHeader(x0, y0, x1, HEAD_ICON, title, false);
    drawArt(c, ART_LETTER, iconX, y0 + 2, HEAD_ICON, 1);
    y0 += HEAD_ICON + 14;
    const int n = std::min<int>(c.mailCount, COLLECT_MAIL_MAX);
    if (n == 0) {
        drawText("No letters yet.", (x0 + x1) * 0.5f, (y0 + y1) * 0.5f, TEXT_S, TEXT_DIM, alignCenter);
        return;
    }
    const float viewH = y1 - y0, contentH = listContentH(n, MAIL_ROW_H, MAIL_GAP);
    const float maxScroll = std::max(0.0f, contentH - viewH);
    const float scroll = std::clamp(c.listScroll, 0.0f, maxScroll);
    const float rx1 = x1 - ROWS_RIGHT;
    {
        ClipScope clip(x0, y0, x1, y1);
        for (int i = 0; i < n; ++i) {
            const float ry = y0 + float(i) * (MAIL_ROW_H + MAIL_GAP) - scroll, base = ry + MAIL_ROW_H * 0.5f + 5;
            if (ry < y0 - MAIL_ROW_H || ry > y1) {
                continue;
            }
            cellBox(x0, ry, rx1, ry + MAIL_ROW_H, c.mailLetter[i] == c.pressRow ? ROW_PRESSED : CELL_FILL);
            drawArt(c, ART_LETTER, x0 + 12, ry + (MAIL_ROW_H - 28) * 0.5f, 28, 1);
            // Sender right-aligned and capped at 40% of the lane; the subject takes the rest.
            const float textX = x0 + 52, laneW = rx1 - 30 - textX;
            float senderW = 0;
            if (c.mailSender[i][0]) {
                senderW = std::min(textWidth(c.mailSender[i], TEXT_S), laneW * 0.4f);
                textFit(c.mailSender[i], rx1 - 30 - senderW, base, TEXT_S, senderW, TEXT_DIM);
                senderW += 12;
            }
            textFit(c.mailSubject[i], textX, base, TEXT_S, laneW - senderW, TEXT_MAIN);
            drawText(">", rx1 - 20, base, TEXT_S, TEXT_DIM);
        }
    }
    scrollHint(x1, y0, y1, scroll, maxScroll, viewH, contentH);
}

// ------------------------------------------------------------ reader
struct Tint {
    Rgba black, white;
};
// COutFont_c::createPane (d_msg_out_font.cpp): the controller buttons are tinted.
Tint msgTint(int idx) {
    switch (idx) {
    case 0: return {rgba(255, 255, 255, 0), rgba(98, 163, 46)};   // A
    case 1: return {rgba(255, 255, 255, 0), rgba(200, 39, 39)};   // B
    case 2: return {rgba(0, 0, 0, 0), rgba(255, 200, 50)};        // C
    case 3: case 4: case 5: case 6: case 8:                       // L R X Y D-pad
        return {rgba(0, 0, 0, 0), rgba(200, 200, 200)};
    case 7: return {rgba(255, 255, 255, 0), rgba(80, 70, 165)};   // Z
    default: return {rgba(0, 0, 0, 0), rgba(255, 255, 255)};
    }
}
// Stand-in while an icon's art is missing: its letter in the button's colour.
const char* msgLetter(int idx) {
    static const char* const letters[10] = {"A", "B", "C", "L", "R", "X", "Y", "Z", "+", "o"};
    if (idx >= 0 && idx < 10) {
        return letters[idx];
    }
    return idx == 42 ? "-" : idx == 43 ? "" : "*";
}

void msgIcon(const CollectSnapshot& c, int idx, float x, float baseline) {
    const int slot = idx >= 0 && idx < COLLECT_MSG_ICONS ? COLLECT_MSG_SLOT[idx] : -1;
    const Tint tint = msgTint(idx);
    if (const Image* im = slot >= 0 ? art(c, ART_MSG + slot) : nullptr) {
        const float y = baseline - 14;
        drawImage(*im, x + 1, y, x + 1 + MSG_ICON, y + MSG_ICON, tint.black, tint.white);
        return;
    }
    drawText(msgLetter(idx), x + MSG_SLOT * 0.5f, baseline, TEXT_S, idx < 10 ? tint.white : TEXT_DIM, alignCenter);
}

// One stored body line [p, end): text runs plus inline icons (0x02, index + 1).
void bodyLine(const CollectSnapshot& c, const char* p, const char* end, float x, float baseline) {
    char run[192];
    int rl = 0;
    auto flush = [&] {
        if (rl > 0) {
            run[rl] = 0;
            drawText(run, x, baseline, TEXT_S, TEXT_MAIN);
            x += textWidth(run, TEXT_S);
            rl = 0;
        }
    };
    while (p < end) {
        if (*p == 0x02 && p + 1 < end) {
            flush();
            msgIcon(c, std::uint8_t(p[1]) - 1, x, baseline);
            x += MSG_SLOT;
            p += 2;
            continue;
        }
        if (rl < int(sizeof(run)) - 1) {
            run[rl++] = *p;
        }
        ++p;
    }
    flush();
}

// The end of the stored line that starts at p (icon pairs may hold a '\n' byte).
const char* lineEnd(const char* p, const char* limit) {
    while (p < limit && *p && *p != '\n') {
        p += *p == 0x02 && p + 1 < limit && p[1] ? 2 : 1;
    }
    return p;
}

void drawReader(const CollectSnapshot& c, int view, float x0, float y0, float x1, float y1) {
    AlphaScope fade(1);
    if (c.readerT < 1 && c.readerFrom[2] > c.readerFrom[0]) {  // pops out of its row
        const float t = c.readerT;
        x0 = lerp(c.readerFrom[0], x0, t);
        y0 = lerp(c.readerFrom[1], y0, t);
        x1 = lerp(c.readerFrom[2], x1, t);
        y1 = lerp(c.readerFrom[3], y1, t);
        setAlpha(alpha() * t);
    }
    ClipScope clip(x0, y0 - 4, x1, y1);
    const float hIcon = 22;
    const float iconX = sectionHeader(x0, y0, x1, hIcon, c.title, true);
    if (view == COLLECT_SKILLS) {
        drawScroll(c, iconX, y0 + 2, hIcon, 1);
    } else {
        drawArt(c, ART_LETTER, iconX, y0 + 2, hIcon, 1);
    }
    // Title (skill ordinal / subject) at 12 px when it fits, the corner (technique / sender) right.
    const float headY = y0 + (READER_HEAD - TOP), base = headY + 19;
    const float cornerW = c.readerCorner[0] ? std::min(textWidth(c.readerCorner, TEXT_S), (x1 - x0) * 0.45f) : 0;
    const float titleMax = x1 - 6 - (cornerW > 0 ? cornerW + 12 : 0) - (x0 + 4);
    const float ts = textWidth(c.readerTitle, TEXT_M) <= titleMax ? TEXT_M : TEXT_S;
    textFit(c.readerTitle, x0 + 4, base, ts, titleMax, TEXT_ACCENT);
    if (cornerW > 0) {
        textFit(c.readerCorner, x1 - 6 - cornerW, base, TEXT_S, cornerW, TEXT_MAIN);
    }
    const float by0 = y0 + (READER_BOX_Y0 - TOP), by1 = y1 - 2;
    detailBox(x0, by0, x1, by1);
    const float textBottom = by1 - 6, viewH = textBottom - by0 - 12;
    const float contentH = float(c.bodyLines) * READER_LINE_H;
    const float maxScroll = std::max(0.0f, contentH - viewH);
    const float scroll = std::clamp(c.bodyScroll, 0.0f, maxScroll);
    {
        ClipScope body(x0, by0 + 6, x1, textBottom);
        const char* p = c.body;
        const char* limit = c.body + sizeof(c.body);
        for (int i = 0; i < c.bodyLines && p < limit; ++i) {
            const char* e = lineEnd(p, limit);
            const float ly = by0 + 22 + float(i) * READER_LINE_H - scroll;
            if (ly > by0 - READER_LINE_H && ly < textBottom + READER_LINE_H) {
                const bool hang = c.bodyHang[i >> 5] >> (i & 31) & 1;
                bodyLine(c, p, e, x0 + 16 + (hang ? MSG_SLOT : 0), ly);
            }
            if (e >= limit || *e != '\n') {
                break;
            }
            p = e + 1;
        }
    }
    scrollHint(x1 - 4, by0 + 4, textBottom - 4, scroll, maxScroll, viewH, contentH);
}

// Skills / Mail: the list, and over it the reader of the entry tapped. While the
// reader travels the list stays underneath, easing back and fading out.
void drawListAndReader(const CollectSnapshot& c, int view, float x0, float y0, float x1, float y1) {
    const bool reader = c.reader >= 0;
    const bool travelling = reader && c.readerT < 1 && c.readerFrom[2] > c.readerFrom[0];
    if (!reader || travelling) {
        const float t = reader ? c.readerT : 0, ox = (x1 - x0) * 0.03f * t, oy = (y1 - y0) * 0.03f * t;
        AlphaScope fade(1 - t);
        if (view == COLLECT_SKILLS) {
            drawSkillsList(c, x0 + ox, y0 + oy, x1 - ox, y1 - oy);
        } else {
            drawMailList(c, x0 + ox, y0 + oy, x1 - ox, y1 - oy);
        }
    }
    if (reader) {
        drawReader(c, view, x0, y0, x1, y1);
    }
}

// ------------------------------------------------------------ body wrap
bool isBullet(const char* p) { return p[0] == 0x02 && (std::uint8_t(p[1]) == 43 || std::uint8_t(p[1]) == 44); }

// Width of a body segment: text runs measured, icon pairs at the slot width.
float bodyWidth(const char* s) {
    float w = 0;
    char run[256];
    int rl = 0;
    for (const char* p = s;; ++p) {
        if (*p == 0x02 && p[1] != 0) {
            run[rl] = 0;
            w += textWidth(run, TEXT_S) + MSG_SLOT;
            rl = 0;
            ++p;
            continue;
        }
        if (*p == 0) {
            break;
        }
        if (rl < int(sizeof(run)) - 1) {
            run[rl++] = *p;
        }
    }
    run[rl] = 0;
    return w + textWidth(run, TEXT_S);
}
// Width of the source span [b, e); e never splits an icon pair.
float spanWidth(const char* b, const char* e) {
    char span[256];
    const int n = std::min<int>(int(e - b), int(sizeof(span)) - 1);
    std::memcpy(span, b, std::size_t(n));
    span[n] = 0;
    return bodyWidth(span);
}
// End of the source line or word at p: the next newline (or space), icon pairs kept whole.
const char* spanEnd(const char* p, bool word) {
    while (*p && *p != '\n' && !(word && *p == ' ')) {
        p += *p == 0x02 && p[1] ? 2 : 1;
    }
    return p;
}

struct BodyOut {
    CollectSnapshot& c;
    int used = 0;
    void push(const char* line, bool hang) {
        const int n = int(std::strlen(line)), sep = c.bodyLines > 0 ? 1 : 0;
        if (c.bodyLines >= COLLECT_BODY_LINES || used + sep + n >= COLLECT_BODY_MAX) {
            return;
        }
        if (sep) {
            c.body[used++] = '\n';
        }
        std::memcpy(c.body + used, line, std::size_t(n));
        used += n;
        if (hang) {
            c.bodyHang[c.bodyLines >> 5] |= 1u << (c.bodyLines & 31);
        }
        ++c.bodyLines;
    }
};
}  // namespace

// companion_collect.cpp:640-802. The source strings are hard-wrapped for the
// game's narrow dialog box: a single newline only breaks after a sentence or
// before a bullet, a blank line is a paragraph, bullets hang their continuation.
// 3DS addition: a break the author made although the next word would still
// have fit the box (a heading such as "Iza's Rapid Ride") is kept too. The
// box width is taken as the widest source line, so a full line never counts;
// lines holding the player's name are left out, as the author kept room there
// for a longer name ("Link, there are some" / "folks I want you to meet").
void collectWrapBody(const char* text, CollectSnapshot& c, const char* playerName) {
    std::memset(c.body, 0, sizeof(c.body));
    c.bodyLines = 0;
    c.bodyHang[0] = c.bodyHang[1] = 0;
    if (!text) {
        return;
    }
    float boxW = 0;
    for (const char* l = text;;) {
        const char* e = spanEnd(l, false);
        boxW = std::max(boxW, spanWidth(l, e));
        if (!*e) {
            break;
        }
        l = e + 1;
    }
    const float slack = textWidth(" ", TEXT_S) + 4;  // the box's own letter spacing is not ours
    const std::size_t nameLen = playerName ? std::strlen(playerName) : 0;
    auto holdsName = [&](const char* b, const char* e) {
        return nameLen > 0 && std::search(b, e, playerName, playerName + nameLen) != e;
    };
    constexpr int BODY_LINE_MAX = 228;
    BodyOut out{c};
    char cur[BODY_LINE_MAX] = "";
    const char* p = text;
    const char* lineStart = text;
    // Starts as if after a blank: blank lines before the first word are dropped.
    bool lastBlank = true, newPara = true, curHang = false, hang = false;
    while (*p && c.bodyLines < COLLECT_BODY_LINES) {
        if (*p == '\n') {
            const char* sourceLine = lineStart;
            lineStart = p + 1;
            const char* scan = p + 1;
            while (*scan == ' ') {
                ++scan;
            }
            if (*scan == '\n') {  // blank line: finish the paragraph, one separator
                if (cur[0]) {
                    out.push(cur, curHang);
                    cur[0] = 0;
                }
                if (!lastBlank) {
                    out.push("", false);
                    lastBlank = true;
                }
                curHang = hang = false;
                newPara = true;
                ++p;
                continue;
            }
            char last = 0;
            for (const char* t = cur; *t; ++t) {
                if (*t != ' ') {
                    last = *t;
                }
            }
            if (isBullet(scan) || last == '.' || last == '!' || last == '?') {
                if (cur[0]) {  // after a blank line there is nothing to finish (PC added a 2nd blank)
                    out.push(cur, curHang);
                    cur[0] = 0;
                    lastBlank = false;
                }
                curHang = hang = false;
                newPara = true;
            } else if (cur[0] && *scan && !holdsName(sourceLine, p) &&
                       spanWidth(sourceLine, p) + spanWidth(scan, spanEnd(scan, true)) + slack <= boxW) {
                out.push(cur, curHang);  // a deliberate break: the item goes on, still hanging
                cur[0] = 0;
                curHang = hang;
                lastBlank = false;
            }
            ++p;
            continue;
        }
        char word[96];
        int wl = 0;
        while (*p && *p != ' ' && *p != '\n' && wl < 94) {
            if (*p == 0x02 && p[1] != 0) {  // keep an icon pair whole
                word[wl++] = *p++;
                word[wl++] = *p++;
                continue;
            }
            word[wl++] = std::uint8_t(*p) < 0x20 ? ' ' : *p;
            ++p;
        }
        word[wl] = 0;
        while (*p == ' ') {
            ++p;
        }
        if (wl == 0) {
            continue;  // a line of centring spaces: not text, so a blank run stays one blank
        }
        lastBlank = false;
        if (newPara) {  // the first word of an item decides whether it hangs
            hang = isBullet(word);
            curHang = false;
            newPara = false;
        }
        char cand[BODY_LINE_MAX];
        if (cur[0]) {
            std::snprintf(cand, sizeof(cand), "%s %s", cur, word);
        } else {
            std::snprintf(cand, sizeof(cand), "%s", word);
        }
        if (cur[0] && bodyWidth(cand) > WRAP_W - (curHang ? MSG_SLOT : 0)) {
            out.push(cur, curHang);
            curHang = hang;
            std::snprintf(cur, sizeof(cur), "%s", word);
        } else {
            std::snprintf(cur, sizeof(cur), "%s", cand);
        }
    }
    if (cur[0]) {
        out.push(cur, curHang);
    }
}

// The scroll art is stored upright (32x80); the pause menu tilts it 40 degrees,
// top to the right (drawTimgRotatedRect(..., -40), J2DPane::makeMatrix). Done
// once into a square COLLECT_TILT_PAD times its height, premultiplied bilinear.
Image collectTiltScroll(const Image& src) {
    Image out;
    if (!src.valid()) {
        return out;
    }
    const int side = int(std::ceil(float(src.height) * COLLECT_TILT_PAD));
    out.pixels = static_cast<std::uint8_t*>(std::calloc(std::size_t(side) * side, 4));
    if (!out.pixels) {
        return out;
    }
    out.width = out.height = side;
    const float a = 40.0f * 3.14159265f / 180.0f, ca = std::cos(a), sa = std::sin(a);
    const float half = float(side) * 0.5f;
    auto texel = [&](int x, int y, int ch) -> float {
        if (x < 0 || y < 0 || x >= src.width || y >= src.height) {
            return 0;
        }
        return src.pixels[(y * src.width + x) * 4 + ch];
    };
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            const float dx = float(x) + 0.5f - half, dy = float(y) + 0.5f - half;
            const float u = ca * dx + sa * dy + float(src.width) * 0.5f - 0.5f;
            const float v = -sa * dx + ca * dy + float(src.height) * 0.5f - 0.5f;
            const int u0 = int(std::floor(u)), v0 = int(std::floor(v));
            const float fu = u - float(u0), fv = v - float(v0);
            float sum[4] = {};
            for (int k = 0; k < 4; ++k) {
                const int tx = u0 + (k & 1), ty = v0 + (k >> 1);
                const float w = ((k & 1) ? fu : 1 - fu) * ((k >> 1) ? fv : 1 - fv);
                const float al = texel(tx, ty, 3) * w;
                sum[0] += texel(tx, ty, 0) * al;
                sum[1] += texel(tx, ty, 1) * al;
                sum[2] += texel(tx, ty, 2) * al;
                sum[3] += al;
            }
            std::uint8_t* d = out.pixels + (std::size_t(y) * side + x) * 4;
            if (sum[3] > 0.5f) {
                d[0] = std::uint8_t(std::clamp(sum[0] / sum[3], 0.0f, 255.0f));
                d[1] = std::uint8_t(std::clamp(sum[1] / sum[3], 0.0f, 255.0f));
                d[2] = std::uint8_t(std::clamp(sum[2] / sum[3], 0.0f, 255.0f));
                d[3] = std::uint8_t(std::clamp(sum[3], 0.0f, 255.0f));
            }
        }
    }
    return out;
}

void drawCollectionPage(const Snapshot& s) {
    const CollectSnapshot& c = s.collect;
    if (c.view == COLLECT_OVERVIEW || c.view > COLLECT_MAIL) {
        drawOverview(s, X0, TOP, X1, Y1);
        return;
    }
    // A section grows out of (and shrinks back into) its overview cell; the
    // overview stays underneath, easing back and fading (companion_collect.cpp:1299-1371).
    float ax0 = X0, ay0 = Y0, ax1 = X1, ay1 = Y1;
    AlphaScope outer(1);
    float clip[4];
    getClip(clip);
    if (c.zoomT < 1 && c.zoomFrom[2] > c.zoomFrom[0]) {
        const float t = c.zoomT, ow = (X1 - X0) * 0.03f * t, oh = (Y1 - Y0) * 0.03f * t;
        {
            AlphaScope fade(1 - t);
            drawOverview(s, X0 + ow, TOP + oh, X1 - ow, Y1 - oh);
        }
        ax0 = lerp(c.zoomFrom[0], X0, t);
        ay0 = lerp(c.zoomFrom[1], Y0, t);
        ax1 = lerp(c.zoomFrom[2], X1, t);
        ay1 = lerp(c.zoomFrom[3], Y1, t);
        setAlpha(outer.prev * t);
        setClip(std::max(ax0, clip[0]), std::max(ay0, clip[1]), std::min(ax1, clip[2]), std::min(ay1, clip[3]));
    }
    switch (c.view) {
    case COLLECT_BUGS: drawBugs(c, ax0, ay0 + 4, ax1); break;
    case COLLECT_FISH: drawFish(c, ax0, ay0 + 4, ax1); break;
    default: drawListAndReader(c, c.view, ax0, ay0 + 4, ax1, ay1); break;
    }
    setClip(clip[0], clip[1], clip[2], clip[3]);
}

// The context tab: nothing on the overview; "< COLLECTION" goes home from any depth.
Context collectContext(const Snapshot& s, bool& clickable) {
    clickable = s.collect.view != COLLECT_OVERVIEW;
    return clickable ? Context::home : Context::none;
}
// "< COLLECTION" needs 108 units at 8 px and the plate holds 80: name the destination.
const char* collectContextLabel(const Snapshot& s) { return s.collect.view != COLLECT_OVERVIEW ? "< Overview" : nullptr; }

}  // namespace dusk::companion
