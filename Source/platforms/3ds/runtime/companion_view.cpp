#include "companion_view.hpp"
#include "companion_pages.hpp"
#include "companion_widgets.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// The Functional layout of the dual-screen companion (igawa6/dusklight
// v2.0.3-ds-3.0.3), drawn in software for the 3DS lower screen. Numbers are the
// companion's own logical units; references are to its source files.
namespace dusk::companion {
using namespace dusk::native::lower;
using namespace layout;

namespace {
Assets gAssets;
}  // namespace

Rgba withAlpha(Rgba c, int a) { return rgba(c.r, c.g, c.b, a); }
Rgba lift(Rgba c, int add, int a) {
    return rgba(std::clamp(c.r + add, 0, 255), std::clamp(c.g + add, 0, 255), std::clamp(c.b + add, 0, 255), a);
}

// ------------------------------------------------------------ primitives
namespace {
struct ButtonFinish {
    Rgba rim, top, bottom;
};
constexpr ButtonFinish buttonFinish(bool lit) {
    return lit ? ButtonFinish{RIM_GOLD, rgba(80, 75, 65), rgba(37, 35, 30)}
               : ButtonFinish{RIM_GREY, rgba(52, 50, 46), rgba(31, 30, 27)};
}
constexpr float rimWidth = 2.5f;
constexpr Rgba bevelLight = rgba(112, 105, 92, 130), bevelShade = rgba(0, 0, 0, 90);
constexpr Rgba buttonShadow = rgba(0, 0, 0, 150);
}  // namespace

float bevelChamfer(float x0, float y0, float x1, float y1) { return std::min(14.0f, 0.16f * std::min(x1 - x0, y1 - y0)); }
void bevelInnerFrames(float x0, float y0, float x1, float y1, float ch, unsigned m) {
    const float r = rimWidth, fch = std::max(0.0f, ch - r * 0.6f);
    drawChamferFrame(x0 + r, y0 + r, x1 - r - 1, y1 - r - 1, fch, 1.2f, bevelLight, m);
    drawChamferFrame(x0 + r + 1, y0 + r + 1, x1 - r, y1 - r, fch, 1.2f, bevelShade, m);
}
// companion_gfx.cpp:349
void beveledButton(float x0, float y0, float x1, float y1, bool enabled, unsigned m) {
    const float ch = bevelChamfer(x0, y0, x1, y1);
    const ButtonFinish face = buttonFinish(enabled);
    fillChamfer(x0 - 1, y0 - 1, x1 + 1, y1 + 1, ch + 1, buttonShadow, m);
    fillChamfer(x0, y0, x1, y1, ch, face.rim, m);
    const float r = rimWidth, fch = std::max(0.0f, ch - r * 0.6f);
    fillChamferVGrad(x0 + r, y0 + r, x1 - r, y1 - r, fch, face.top, face.bottom, m);
    if (enabled) {
        bevelInnerFrames(x0, y0, x1, y1, ch, m);
    }
}
void beveledBorder(float x0, float y0, float x1, float y1, bool enabled, unsigned m) {
    const float ch = bevelChamfer(x0, y0, x1, y1);
    drawChamferFrame(x0, y0, x1, y1, ch, 2.5f, enabled ? RIM_GOLD : RIM_GREY, m);
    if (enabled) {
        bevelInnerFrames(x0, y0, x1, y1, ch, m);
    }
}
// companion_gfx.cpp:430: the plate art over-scaled 1.7x inside a chamfered shape.
void chamferPlate(float x0, float y0, float x1, float y1, float ch, bool selected, unsigned m) {
    const Image& plate = gAssets.plate;
    if (!plate.valid()) {
        fillChamfer(x0, y0, x1, y1, ch, selected ? rgba(214, 206, 186) : rgba(38, 36, 32, 215), m);
        return;
    }
    const float bw = x1 - x0, bh = y1 - y0, ow = bw * 1.7f, oh = bh * 1.7f;
    const float ox = x0 - (ow - bw) * 0.5f, oy = y0 - (oh - bh) * 0.5f;
    float p[16];
    const int n = chamferOutline(x0, y0, x1, y1, ch, m, p);
    fillPolygonImage(p, n, plate, ox, oy, ox + ow, oy + oh, selected ? hex(0x726C60FF) : hex(0x1A1814FF),
                     selected ? hex(0xF4EEDEFF) : hex(0x5A5448FF), selected ? 1.0f : 230.0f / 255.0f);
}
// companion_gfx.cpp:1025: the game's item cell plate tinted to `fill`.
void menuBox(float x0, float y0, float x1, float y1, Rgba fill) {
    const float w = x1 - x0, h = y1 - y0;
    if (!gAssets.cell.valid()) {
        const float ch = std::clamp(0.18f * std::min(w, h), 4.0f, 9.0f);
        fillChamfer(x0, y0, x1, y1, ch, fill);
        drawChamferFrame(x0, y0, x1, y1, ch, 1.5f, rgba(110, 104, 92, 190));
        return;
    }
    fillChamfer(x0 + 1, y0 + 1, x1 - 1, y1 - 1, std::min(7.0f, std::min(w, h) * 0.12f), fill);
    drawImage(gAssets.cell, x0, y0, x1, y1, lift(fill, -6, 0), lift(fill, 82, 255), fill.a / 255.0f);
}
void lineRule(float x, float y, float w, float h, float alpha, Rgba black, Rgba white) {
    if (gAssets.line.valid()) {
        drawImage(gAssets.line, x, y, x + w, y + h, black, white, alpha / 255.0f);
    } else {
        fillRect(x, y + h * 0.4f, x + w, y + h * 0.6f, withAlpha(white, int(alpha)));
    }
}
void icon(int item, float x, float y, float size, float opacity) {
    if (item == NO_ITEM || !gAssets.icon) {
        return;
    }
    const Image* im = gAssets.icon(item);
    if (!im || !im->valid()) {
        return;
    }
    float w = size, h = size * float(im->height) / float(im->width);
    if (h > size) {
        h = size;
        w = size * float(im->width) / float(im->height);
    }
    drawImage(*im, x + (size - w) * 0.5f, y + (size - h) * 0.5f, x + (size + w) * 0.5f, y + (size + h) * 0.5f, opacity);
}
// The game's own HUD digits (companion_gfx.cpp:1255): y is the glyph top.
float hudNumberWidth(int value, float digitH) {
    char text[12];
    const int n = std::snprintf(text, sizeof(text), "%d", std::max(0, value));
    const float dw = digitH * 0.72f;
    return dw * (0.9f * float(n - 1) + 1.0f);
}
void hudNumber(int value, float x, float y, float digitH, float opacity) {
    char text[12];
    std::snprintf(text, sizeof(text), "%d", std::max(0, value));
    const float dw = digitH * 0.72f;
    for (const char* c = text; *c; ++c) {
        const Image& d = gAssets.digits[*c - '0'];
        if (d.valid()) {
            drawImage(d, x, y, x + dw, y + digitH, opacity);
        } else {
            const char one[2] = {*c, 0};
            drawText(one, x, y + digitH * 0.85f, digitH, rgba(255, 255, 255, int(255 * opacity)));
        }
        x += dw * 0.9f;
    }
}
void ammoChip(int ammo, float cx, float bottom, float digitH) {
    if (ammo < 0) {
        return;
    }
    const float w = hudNumberWidth(ammo, digitH), x0 = cx - w * 0.5f, y0 = bottom - digitH;
    fillRect(x0 - 4, y0 - 2, x0 + w + 4, bottom + 2, CHIP);
    hudNumber(ammo, x0, y0, digitH);
}
float denyAlpha(int frames) { return 255.0f * float(frames) / 14.0f; }

namespace {
// Text never goes below 8 px: what still overflows at TEXT_S is cut with "...".
const char* fitOrCut(const char* text, float size, float maxW, char* buf, int cap) {
    if (textWidth(text, size) <= maxW) {
        return text;
    }
    int n = std::snprintf(buf, cap, "%s", text);
    while (n > 0) {
        std::snprintf(buf + n, cap - n, "...");
        if (textWidth(buf, size) <= maxW) {
            return buf;
        }
        --n;
    }
    return "";
}
// drawText at TEXT_S, cut with "..." when wider than maxW.
void drawFit(const char* text, float x, float y, float maxW, Rgba color, TextAlign align = alignLeft) {
    char cut[128];
    drawText(fitOrCut(text, TEXT_S, maxW, cut, sizeof(cut)), x, y, TEXT_S, color, align);
}
// ------------------------------------------------------------ chrome
void backdrop() {
    clear(COL_BG);
    tileImage(gAssets.block, 0, 0, W, H, 0, 0, 172, 172, hex(0x1B1B1AFF), hex(0x605D57FF));
}

void topBar(const Snapshot& s) {
    fillRect(0, 0, W, TOPBAR_H, rgba(11, 10, 8, 170));
    lineRule(0, 25, W, 5, 150, TRANSPARENT, hex(0xA89C74FF));
    // FPS, always on. 3DS thresholds: the game runs at 30 Hz.
    char fps[16];
    std::snprintf(fps, sizeof(fps), "%d FPS", int(s.fps + 0.5f));
    const Rgba fpsColor = s.fps >= 28 ? rgba(150, 214, 120) : s.fps >= 20 ? rgba(244, 186, 84) : rgba(224, 80, 64);
    drawText(fps, 8, 20, TEXT_S, fpsColor);
    // The release being played, where the companion shows the battery.
    drawText(s.release, W - 6, 20, TEXT_S, TEXT_DIM, alignRight);
    if (s.meter == Meter::none) {
        return;
    }
    // Oxygen or lantern oil (companion.cpp:288-369), shortened to clear the release name.
    const float laneX0 = WX0, laneX1 = std::min(WX1, W - 6 - textWidth(s.release, TEXT_S) - 10);
    float x0 = laneX0;
    const float cy = 14, barH = 14;
    if (s.meter == Meter::oil) {
        icon(ITEM_KANTERA, x0, cy - (barH + 10) * 0.5f, barH + 10);
        x0 += barH + 10 + 6;
    }
    const float y0 = cy - barH * 0.5f, y1 = cy + barH * 0.5f;
    fillRect(x0, y0, laneX1, y1, rgba(12, 11, 9, 230));
    Rgba fill = s.meter == Meter::oxygen ? (s.meterLow ? rgba(255, 70, 60) : rgba(80, 180, 255)) : rgba(230, 170, 40);
    fillRect(x0 + 1.5f, y0 + 1.5f, x0 + 1.5f + (laneX1 - x0 - 3) * std::clamp(s.meterFrac, 0.0f, 1.0f), y1 - 1.5f, fill);
    drawChamferFrame(x0, y0, laneX1, y1, 0, 1, COL_FRAME);
}

void windowOrnaments() {
    const float w = WX1 - WX0;
    lineRule(WX0, WY0 - 1, w, 5, 235, TRANSPARENT, hex(0x9A8F79FF));
    lineRule(WX0, WY0 + 3, w, 4, 185, TRANSPARENT, hex(0x6E6555FF));
    lineRule(WX0, WY1 - 4, w, 5, 235, TRANSPARENT, hex(0x9A8F79FF));
    fillRect(WX0 + 0.5f, WY0, WX0 + 2.5f, WY1, COL_SIDE_RULE);
    fillRect(WX1 - 2.5f, WY0, WX1 - 0.5f, WY1, COL_SIDE_RULE);
    if (gAssets.flourish.valid()) {
        const float kw = 40, kh = 40 * float(gAssets.flourish.height) / float(gAssets.flourish.width);
        drawImage(gAssets.flourish, WX0 + 3, WY0 + 3 - kh * 0.25f, WX0 + 3 + kw, WY0 + 3 + kh * 0.75f, TRANSPARENT,
                  hex(0xB6A886FF), 210.0f / 255.0f);
    }
}

const char* const TAB_NAME[3] = {"COLLECTION", "MAP", "ITEMS"};

void tabs(const Snapshot& s) {
    const float bedY0 = TAB_TOP - 8;
    fillRect(WX0, bedY0, WX1, H, COL_WINDOW);
    fillRect(WX0 + 0.5f, bedY0, WX0 + 2.5f, H, COL_SIDE_RULE);
    fillRect(WX1 - 2.5f, bedY0, WX1 - 0.5f, H, COL_SIDE_RULE);
    if (gAssets.flourish.valid()) {  // bottom-left flourish, mirrored
        const float kw = 40, kh = 40 * float(gAssets.flourish.height) / float(gAssets.flourish.width);
        const float y = WY1 - kh - 3 + kh * 0.75f;
        drawImage(gAssets.flourish, WX0 + 3, y, WX0 + 3 + kw, y + kh, TRANSPARENT, hex(0xB6A886FF), 210.0f / 255.0f,
                  mirrorY);
    }
    float size = TEXT_S;
    for (int i = 0; i < 3; ++i) {
        size = std::min(size, fittedTextSize(TEXT_S, TEXT_S, TAB_W - 12, TAB_NAME[i]));
    }
    for (int i = 0; i < 3; ++i) {
        const bool active = int(s.ui.page) == i;
        const float x = WX0 + float(i) * (TAB_W + 3), ty0 = TAB_TOP + 4 - s.ui.tabRaise[i];
        chamferPlate(x, ty0, x + TAB_W, H + 8, 10, active, 1 | 2);
        beveledBorder(x, ty0, x + TAB_W, H + 8, active, 1 | 2);
        drawText(TAB_NAME[i], x + TAB_W * 0.5f, (ty0 + H - 6) * 0.5f + 5, size, active ? TEXT_TAB_ACTIVE : TEXT_DIM,
                 alignCenter);
    }
}

// Corner box label, size 12 in the companion; 8 px here.
void cornerLabel(const char* text, float x0, float y0, bool enabled) {
    drawText(text, x0 + 8, y0 + 19, TEXT_S, enabled ? TEXT_MAIN : TEXT_DIM);
}

void equipFrame(const Snapshot& s, int b, float x0, float y0, float x1, float y1) {
    if (s.ui.deny[b] > 0) {
        drawChamferFrame(x0, y0, x1, y1, 14, 3, rgba(225, 62, 50, int(denyAlpha(s.ui.deny[b]))));
    }
}

bool equipMode(const Snapshot& s) {
    return s.ui.page == Page::items && s.ui.infoSlot < 0 && (s.ui.dragging || s.ui.selSlot >= 0) && !s.wolf &&
           !s.menuOpen;
}

void slotCorner(const Snapshot& s, int i) {  // i 0 = I, 1 = II
    const int corner = i == 0 ? 1 : 3, b = 2 + i;
    const float x0 = CORNER_X[corner], y0 = CORNER_Y[corner], x1 = x0 + CORNER, y1 = y0 + CORNER;
    if (s.wolf) {
        beveledButton(x0, y0, x1, y1, false);
        if (i == 0) {
            cornerLabel("Scent", x0, y0, false);
            const float sz = 0.55f * CORNER;
            icon(s.scentItem, x0 + (CORNER - sz) * 0.5f, y0 + (CORNER - sz) * 0.45f, sz, s.scentItem != NO_ITEM ? 1 : 0.22f);
            if (s.scentName[0]) {
                drawFit(s.scentName, (x0 + x1) * 0.5f, y1 - 6, CORNER - 8,
                         TEXT_MAIN, alignCenter);
            }
        } else {
            cornerLabel("Poe", x0, y0, false);
            const float w = 32 + 4 + hudNumberWidth(s.poeCount, 17);
            const float gx = (x0 + x1 - w) * 0.5f, cy = (y0 + y1) * 0.5f + 4;
            icon(ITEM_POU_SPIRIT, gx, cy - 16, 32);
            hudNumber(s.poeCount, gx + 36, cy - 8.5f, 17);
        }
        return;
    }
    const ButtonState& bs = s.button[b];
    const bool lit = bs.bound && !s.xyHidden;
    beveledButton(x0, y0, x1, y1, lit);
    cornerLabel(i == 0 ? "I" : "II", x0, y0, lit);
    const float pin = CORNER * (0.07f * s.ui.press[b] - 0.05f * s.ui.pop[b]);
    if (bs.item != NO_ITEM && !s.xyHidden) {
        const float sz = 0.62f * CORNER - pin;
        icon(bs.item, x0 + (CORNER - sz) * 0.5f, y0 + (CORNER - sz) * 0.55f, sz, bs.usable ? 1.0f : 0.5f);
        ammoChip(bs.ammo, (x0 + x1) * 0.5f, y1 - 8, 12);
    }
    if (equipMode(s)) {
        drawChamferFrame(x0, y0, x1, y1, 14, 3, s.ui.hotTarget == b ? RING_HOT : SLOT_FRAME);
    }
    equipFrame(s, b, x0, y0, x1, y1);
}

void transformCorner(const Snapshot& s) {
    const float x0 = CORNER_X[0], y0 = CORNER_Y[0], x1 = x0 + CORNER, y1 = y0 + CORNER;
    beveledButton(x0, y0, x1, y1, s.transformUnlocked && s.transformOk);
    if (!s.transformUnlocked) {
        return;
    }
    const Image& from = s.wolf ? gAssets.faceWolf : gAssets.faceLink;
    const Image& to = s.wolf ? gAssets.faceLink : gAssets.faceWolf;
    const float pin = CORNER * 0.07f * s.ui.press[4];
    const float fw = BTN * 0.64f - pin, fh = fw * 41.0f / 40.0f;
    const float fx = (x0 + x1 - fw) * 0.5f, fy = (y0 + y1 - fh) * 0.5f;
    const float op = s.transformOk ? 1.0f : 120.0f / 255.0f;
    if (from.valid() && to.valid()) {
        float clip[4];
        getClip(clip);
        setClip(fx, fy, fx + fw * 0.5f, fy + fh);
        drawImage(from, fx, fy, fx + fw, fy + fh, op, nearest);
        setClip(fx + fw * 0.5f, fy, fx + fw, fy + fh);
        drawImage(to, fx, fy, fx + fw, fy + fh, op, nearest);
        setClip(clip[0], clip[1], clip[2], clip[3]);
    }
}

void zCorner(const Snapshot& s) {
    const float x0 = CORNER_X[2], y0 = CORNER_Y[2], x1 = x0 + CORNER, y1 = y0 + CORNER;
    beveledButton(x0, y0, x1, y1, s.midnaLit);
    cornerLabel("Z", x0, y0, s.midnaLit);
    if (s.midnaAvailable && gAssets.icon) {
        // Midna's portrait: the game's own HUD art when available.
        if (const Image* m = gAssets.icon(ICON_MIDNA)) {
            const float sz = CORNER * 0.72f - CORNER * 0.07f * s.ui.press[5];
            drawImage(*m, (x0 + x1 - sz) * 0.5f, (y0 + y1 - sz) * 0.5f + 4, (x0 + x1 + sz) * 0.5f, (y0 + y1 + sz) * 0.5f + 4,
                      s.midnaLit ? 1.0f : 0.4f);
        }
    }
}

void xyButton(const Snapshot& s, int xy) {
    const float bx = XY_X[xy], by = XY_Y[xy];
    const float pin = BTN * (0.07f * s.ui.press[xy] - 0.05f * s.ui.pop[xy]);
    const float cx = bx + BTN * 0.5f, cy = by + BTN * 0.5f;
    const ButtonState& b = s.button[xy];
    const bool lit = b.bound && !s.xyHidden && !s.wolf;
    const ButtonFinish face = buttonFinish(lit);
    // Like I/II, keep the frame fixed when the icon pulses on press or assignment.
    const float radius = BTN * 0.5f;
    fillDisc(cx, cy, radius + 1, buttonShadow);
    fillDisc(cx, cy, radius, face.rim);
    fillDiscVGrad(cx, cy, radius - rimWidth, face.top, face.bottom);
    if (lit) {
        drawRing(cx - 0.5f, cy - 0.5f, radius - rimWidth - 0.5f, 1.2f, bevelLight);
        drawRing(cx + 0.5f, cy + 0.5f, radius - rimWidth - 0.5f, 1.2f, bevelShade);
    }
    const int item = (s.wolf || s.xyHidden) ? NO_ITEM : b.item;
    if (item != NO_ITEM) {
        const float sz = BTN * 0.74f - pin;
        icon(item, cx - sz * 0.5f, cy - sz * 0.5f, sz, b.usable ? 1.0f : 0.5f);
        ammoChip(b.ammo, cx, by + BTN - 8, 12);
    }
    if (s.wolf && !s.menuOpen && s.actionText[xy][0]) {
        drawTextOutlined(s.actionText[xy], cx, cy + 5, TEXT_S, rgba(255, 255, 255), rgba(0, 0, 0, 192), 1, alignCenter);
    }
    drawText(xy == 0 ? "X" : "Y", bx + 6, by + 13, TEXT_S, lit ? TEXT_MAIN : TEXT_DIM, alignCenter);
    if (equipMode(s)) {
        drawRing(cx, cy, radius, 3, s.ui.hotTarget == xy ? RING_HOT : SLOT_FRAME);
    }
    if (s.ui.deny[xy] > 0) {
        drawRing(cx, cy, radius, 3, rgba(225, 62, 50, int(denyAlpha(s.ui.deny[xy]))));
    }
}

// ------------------------------------------------------------ left column
void bleedPanel(float y0, float y1) {
    fillChamfer(0, y0, 90, y1, 10, rgba(17, 16, 14, 224), 2 | 4);
    drawChamferFrame(-2, y0, 90, y1, 10, 1.5f, rgba(74, 70, 62, 235), 2 | 4);
}

void rupeeBox(const Snapshot& s) {
    bleedPanel(RUPEE_Y0, RUPEE_Y1);
    const float iconSz = 32, digitH = 17;
    float total = iconSz + 2 + hudNumberWidth(s.ui.rupeeShown, digitH);
    const float shrink = total > 80 ? 80 / total : 1.0f;
    total *= shrink;
    const float x = (90 - total) * 0.5f, cy = (RUPEE_Y0 + RUPEE_Y1) * 0.5f;
    icon(ITEM_GREEN_RUPEE, x, cy - iconSz * shrink * 0.5f, iconSz * shrink);
    hudNumber(s.ui.rupeeShown, x + (iconSz + 2) * shrink, cy - digitH * shrink * 0.5f, digitH * shrink);
}

const char* contextLabel(const Snapshot& s, Context c) {
    switch (c) {
    case Context::info: return "Info";
    case Context::back: return "Back";
    case Context::home: return "< COLLECTION";
    case Context::warp: return "Warp";
    case Context::floor: return "Floors";
    default: return "";
    }
    (void)s;
}

Context contextFor(const Snapshot& s, bool& clickable) {
    clickable = false;
    switch (s.ui.page) {
    case Page::items:
        if (s.ui.infoSlot >= 0) {
            clickable = true;
            return Context::back;
        }
        clickable = s.ui.selSlot >= 0 && s.inventory[s.ui.selSlot] != NO_ITEM;
        return Context::info;
    case Page::map: return mapContext(s, clickable);
    case Page::collection: return collectContext(s, clickable);
    default: return Context::none;
    }
}

void contextTab(const Snapshot& s) {
    fillChamfer(0, 180, 98, 236, 14, COL_WINDOW, 1 | 8);
    float clip[4];
    getClip(clip);
    setClip(0, 0, 96, H);
    drawChamferFrame(-2, 180, 98, 236, 14, 1.5f, COL_FRAME, 1 | 8);
    setClip(clip[0], clip[1], clip[2], clip[3]);
    bool clickable = false;
    const Context c = contextFor(s, clickable);
    chamferPlate(CTX_X0, CTX_Y0, CTX_X1, CTX_Y1, 12, clickable, 1 | 8);
    fillRect(WX0 + 0.5f, 180, WX0 + 2.5f, 236, COL_SIDE_RULE);
    const char* custom = s.ui.page == Page::map ? mapContextLabel(s) : s.ui.page == Page::collection ? collectContextLabel(s) : nullptr;
    const char* label = custom ? custom : contextLabel(s, c);
    if (label[0]) {
        const float cx = (CTX_X0 + CTX_X1) * 0.5f, cy = (CTX_Y0 + CTX_Y1) * 0.5f;
        drawFit(label, cx, cy + 5, 80, clickable ? TEXT_TAB_ACTIVE : TEXT_DIM, alignCenter);
    }
}

void sunMoon(float cx, float cy, float r, int hour) {
    if (hour >= 6 && hour < 18) {
        const Rgba sun = rgba(236, 206, 122);
        fillDisc(cx, cy, r, sun);
        for (int i = 0; i < 8; ++i) {
            const float a = float(i) * 3.14159265f / 4;
            const float c = std::cos(a), sn = std::sin(a);
            const float w = 0.9f;
            const float q[8] = {cx + c * r * 1.15f - sn * w, cy + sn * r * 1.15f + c * w, cx + c * r * 1.7f - sn * w,
                                cy + sn * r * 1.7f + c * w, cx + c * r * 1.7f + sn * w, cy + sn * r * 1.7f - c * w,
                                cx + c * r * 1.15f + sn * w, cy + sn * r * 1.15f - c * w};
            fillPolygon(q, 4, sun, sun, cy - r * 2, cy + r * 2);
        }
    } else {
        fillDisc(cx, cy, r, rgba(206, 214, 230));
        fillDisc(cx + 0.52f * r, cy - 0.22f * r, r * 0.86f, rgba(17, 16, 14));
    }
}

void infoBox(const Snapshot& s) {
    bleedPanel(INFO_Y0, INFO_Y1);
    float clip[4];
    getClip(clip);
    setClip(0, INFO_Y0, 90, INFO_Y1);
    const float dy = s.ui.leftDrag;
    char text[32];
    switch (s.ui.leftPage) {
    case LeftPage::context:
        if (s.vessel) {
            std::snprintf(text, sizeof(text), "%d / %d", s.vesselHave, s.vesselNeed);
            drawText("Tears", 38, 280 + dy, TEXT_S, TEXT_DIM, alignCenter);
            drawText(text, 38, 312 + dy, TEXT_M, TEXT_ACCENT, alignCenter);
        } else {
            if (s.dungeonItems) {
                icon(ITEM_MAP, 24 - 15.5f, 278 - 15.5f + dy, 31, s.hasMap ? 1 : 0.22f);
                icon(ITEM_COMPASS, 62 - 15.5f, 278 - 15.5f + dy, 31, s.hasCompass ? 1 : 0.22f);
                icon(ITEM_BOSS_KEY, 62 - 15.5f, 318 - 15.5f + dy, 31, s.hasBossKey ? 1 : 0.22f);
            }
            if (s.keyVisible) {
                const float kx = s.dungeonItems ? 24 : 43, ky = s.dungeonItems ? 318 : 298;
                icon(ITEM_SMALL_KEY, kx - 16, ky - 14 + dy, 24);
                hudNumber(s.keys, kx + 4, ky - 4 + dy, 15);
            }
        }
        break;
    case LeftPage::place: {
        sunMoon(38, 272 + dy, 8, s.hour);
        std::snprintf(text, sizeof(text), "%02d:%02d", s.hour, s.minute / 5 * 5);
        drawText(text, 38, 302 + dy, TEXT_S, TEXT_MAIN, alignCenter);
        // Area name, up to two lines.
        const float maxW = 72;
        char line1[48], line2[48];
        std::snprintf(line1, sizeof(line1), "%s", s.area);
        line2[0] = 0;
        if (textWidth(line1, TEXT_S) > maxW) {
            char* best = nullptr;
            for (char* c = line1; *c; ++c) {
                if (*c == ' ') {
                    *c = 0;
                    if (textWidth(line1, TEXT_S) <= maxW) {
                        best = c;
                    }
                    *c = ' ';
                }
            }
            if (best) {
                *best = 0;
                std::snprintf(line2, sizeof(line2), "%s", best + 1);
            }
        }
        drawFit(line1, 38, 324 + dy, maxW, TEXT_DIM, alignCenter);
        if (line2[0]) {
            drawFit(line2, 38, 340 + dy, maxW, TEXT_DIM, alignCenter);
        }
        break;
    }
    case LeftPage::progress: {
        const int item[3] = {ITEM_POU_SPIRIT, ITEM_M_BEETLE, -1};
        const int have[3] = {s.poes, s.bugs, s.maxHearts};
        const int max[3] = {60, 24, 20};
        for (int r = 0; r < 3; ++r) {
            const float y = INFO_Y0 + 4 + 34.7f * r + dy;
            if (item[r] >= 0) {
                icon(item[r], 6, y + 5, 22);
            } else if (gAssets.heartBase.valid()) {
                drawImage(gAssets.heartBase, 6, y + 5, 28, y + 27);
                for (int p = 0; p < s.heartPieces && p < 4; ++p) {
                    drawImage(gAssets.heartPart[p], 6, y + 5, 28, y + 27);
                }
            }
            std::snprintf(text, sizeof(text), "%d/%d", have[r], max[r]);
            drawText(text, 33, y + 22, TEXT_S, TEXT_MAIN);
        }
        break;
    }
    }
    setClip(clip[0], clip[1], clip[2], clip[3]);
    // Page dots
    const int pages = hasContextPage(s) ? 3 : 2;
    const int current = pages == 3 ? int(s.ui.leftPage) : int(s.ui.leftPage) - 1;
    const float top = (INFO_Y0 + INFO_Y1) * 0.5f - 11 * (pages - 1) * 0.5f;
    for (int i = 0; i < pages; ++i) {
        fillDisc(83, top + 11 * i, 2.5f, i == current ? rgba(230, 222, 200) : rgba(110, 104, 92, 200));
    }
}

// ------------------------------------------------------------ pages
void itemsCaption(const Snapshot& s) {
    const float x = PAGE_X0 + 18, y = 387;
    if (s.ui.messageFrames > 0 && s.ui.message[0]) {
        drawFit(s.ui.message, x, y, PAGE_X1 - x - 8,
                 s.ui.messageWarn ? TEXT_WARN : TEXT_MAIN);
    } else if (s.itemName[0]) {
        drawFit(s.itemName, x, y, PAGE_X1 - x - 8, TEXT_MAIN);
    } else {
        const char* hint = "Drag an item onto X, Y, I or II";
        drawFit(hint, x, y, PAGE_X1 - x - 8, TEXT_DIM);
    }
}

constexpr Rgba GROUP_TINT[5] = {rgba(45, 41, 33), rgba(38, 44, 40), rgba(54, 36, 30), rgba(52, 44, 28), rgba(42, 42, 34)};
int groupOf(int slot) {
    if (slot >= 11 && slot <= 14) return 1;  // bottles
    if (slot >= 15 && slot <= 17) return 2;  // bomb bags
    if (slot >= 18 && slot <= 22) return 3;  // quest
    if (slot == 20 || slot == 23) return 4;  // rod, slingshot
    return 0;
}

void itemsPage(const Snapshot& s) {
    for (int c = 0; c < 25; ++c) {
        const int slot = INV_CELL_SLOT[c];
        if (slot < 0) {
            continue;
        }
        const float cx = cellX(c % 5), cy = cellY(c / 5);
        const int item = s.inventory[slot];
        const bool sel = s.ui.selSlot == slot || (s.ui.dragging && s.ui.dragSlot == slot);
        menuBox(cx + 2, cy + 2, cx + CELL - 2, cy + CELL - 2, sel ? CELL_SEL : GROUP_TINT[groupOf(slot)]);
        if (item == NO_ITEM) {
            continue;
        }
        const float pad = CELL * 0.08f + 2, sz = CELL - 2 * pad;
        icon(item, cx + pad, cy + pad, sz, s.ui.dragging && s.ui.dragSlot == slot ? 0.35f : 1.0f);
        if (s.inventoryAmmo[slot] >= 0) {
            ammoChip(s.inventoryAmmo[slot], cx + CELL - 16, cy + CELL - 5, 14);
        }
    }
    itemsCaption(s);
}

void itemReader(const Snapshot& s) {
    const int item = s.ui.infoSlot >= 0 ? s.inventory[s.ui.infoSlot] : NO_ITEM;
    icon(item, PAGE_X1 - 52, 42, 48);
    drawText(s.readerName, PAGE_X1 - 60, 74, fittedTextSize(TEXT_M, TEXT_S, 280, s.readerName), TEXT_ACCENT, alignRight);
    const float bx0 = PAGE_X0, by0 = 96, bx1 = PAGE_X1, by1 = 390;
    fillRect(bx0, by0, bx1, by1, COL_WINDOW);
    drawChamferFrame(bx0, by0, bx1, by1, 0, 1, rgba(90, 84, 74, 210));
    float clip[4];
    getClip(clip);
    setClip(bx0, by0 + 6, bx1, by1 - 6);
    // Word-wrapped body, 8 px text, 12 px pitch.
    const float maxW = bx1 - bx0 - 24, pitch = 22.4f;
    float y = by0 + 22 - float(s.ui.bodyScroll);
    char line[160];
    const char* p = s.readerBody;
    while (*p) {
        int n = 0, lastSpace = -1;
        while (p[n] && p[n] != '\n' && n < int(sizeof(line)) - 1) {
            line[n] = p[n];
            line[n + 1] = 0;
            if (p[n] == ' ') {
                lastSpace = n;
            }
            if (textWidth(line, TEXT_S) > maxW && lastSpace > 0) {
                n = lastSpace;
                break;
            }
            ++n;
        }
        line[n] = 0;
        drawText(line, bx0 + 12, y, TEXT_S, TEXT_MAIN);
        y += pitch;
        p += n;
        while (*p == ' ' || *p == '\n') {
            ++p;
        }
    }
    setClip(clip[0], clip[1], clip[2], clip[3]);
}

void page(const Snapshot& s, Page p) {
    switch (p) {
    case Page::items:
        if (s.ui.infoSlot >= 0 && s.ui.readerT > 0.5f) {
            itemReader(s);
        } else {
            itemsPage(s);
        }
        break;
    case Page::map: drawMapPage(s); break;
    case Page::collection: drawCollectionPage(s); break;
    }
}

void windowBase() {
    fillRect(WX0, WY0, WX1, WY1, COL_WINDOW);
    if (gAssets.mottle.valid()) {
        drawImage(gAssets.mottle, WX0 + 1.5f, WY0 + 1.5f, WX1 - 1.5f, WY1 - 1.5f, hex(0x0C0B0AFF), hex(0x1F1D19FF),
                  160.0f / 255.0f);
    }
}
// The stone backdrop and the window base never change: drawn once, then copied.
std::uint32_t* gStaticLayer = nullptr;
const std::uint8_t* gStaticFrom[2] = {};
std::uint64_t gStaticVersion = 0;
// Outside the tiled passes: builds the layer once (and again when its art changes).
void ensureStaticLayer() {
    if (gStaticLayer && gStaticFrom[0] == gAssets.block.pixels && gStaticFrom[1] == gAssets.mottle.pixels) {
        return;
    }
    const std::size_t bytes = 320 * 240 * sizeof(std::uint32_t);
    clearClip();
    setAlpha(1);
    backdrop();
    windowBase();
    if (!gStaticLayer) {
        gStaticLayer = static_cast<std::uint32_t*>(std::malloc(bytes));
    }
    if (gStaticLayer) {
        std::memcpy(gStaticLayer, pixels(), bytes);
        gStaticFrom[0] = gAssets.block.pixels;
        gStaticFrom[1] = gAssets.mottle.pixels;
        ++gStaticVersion;
    }
    invalidateTiles();  // the canvas was drawn outside a tiled repaint
}
void staticLayer() {
    if (gStaticLayer) {
        copyLayer(gStaticLayer, gStaticVersion);
    } else {
        backdrop();
        windowBase();
    }
}

void contentWindow(const Snapshot& s) {
    setClip(WX0, WY0, WX1, WY1);
    const float t = s.ui.pageT;
    if (t < 0.97f && s.ui.prevPage != s.ui.page) {
        setAlpha(1 - t);
        page(s, s.ui.prevPage);
        setAlpha(1);
    }
    if (t > 0.2f) {
        setAlpha(std::min(1.0f, (t - 0.2f) / 0.6f));
        page(s, s.ui.page);
        setAlpha(1);
    }
    clearClip();
    windowOrnaments();
}

void dragGhost(const Snapshot& s) {
    if (!s.ui.dragging || s.ui.dragSlot < 0) {
        return;
    }
    const int item = s.inventory[s.ui.dragSlot];
    const float g = 52;
    fillDisc(s.ui.dragX, s.ui.dragY, g * 0.5f + 4, rgba(235, 200, 90, 90));
    icon(item, s.ui.dragX - g * 0.5f, s.ui.dragY - g * 0.5f, g);
}
}  // namespace

Assets& assets() { return gAssets; }

const int INV_CELL_SLOT[25] = {0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 15, 16, 17, 20, 23, 18, 19, 11, 12, -1, 21, 22, 13, 14, -1};

float layout::cellX(int gx) { return GRID_X + CELL * float(gx); }
float layout::cellY(int gy) { return GRID_Y + CELL * float(gy) + (gy >= 2 ? 8.0f : 0.0f) + (gy >= 3 ? 8.0f : 0.0f); }

// Section times of the repaints (companion_game.cpp painterMain prints them):
// a tick source set by the painter, 0 on hosts without one.
std::uint64_t (*gSectionClock)() = nullptr;
std::uint64_t gSectionTicks[SECTION_COUNT] = {};

namespace {
void dashboard(const Snapshot& s, bool timed) {
    std::uint64_t last = timed && gSectionClock ? gSectionClock() : 0;
    auto mark = [&last, timed](int section) {
        if (timed && gSectionClock) {
            const std::uint64_t now = gSectionClock();
            gSectionTicks[section] += now - last;
            last = now;
        }
    };
    clearClip();
    setAlpha(1);
    staticLayer();
    mark(0);
    topBar(s);
    mark(1);
    contentWindow(s);
    mark(2);
    slotCorner(s, 0);
    slotCorner(s, 1);
    transformCorner(s);
    zCorner(s);
    mark(3);
    rupeeBox(s);
    contextTab(s);
    infoBox(s);
    mark(4);
    if (s.clusterVisible) {
        xyButton(s, 0);
        xyButton(s, 1);
    }
    mark(5);
    tabs(s);
    mark(6);
    if (s.ui.page == Page::map) {
        drawMapOverlay(s);
    }
    dragGhost(s);
    mark(7);
}
}  // namespace

int drawDashboard(const Snapshot& s) {
    if (!canvasReady()) {
        return 0;
    }
    setScale(320.0f / CANVAS_W);
    ensureStaticLayer();
    // Dry pass: which 32x30 tiles would change. Then only those are drawn.
    const std::uint64_t t0 = gSectionClock ? gSectionClock() : 0;
    beginDryPass();
    dashboard(s, false);
    const int rects = endDryPass(false);
    if (gSectionClock) {
        gSectionTicks[8] += gSectionClock() - t0;
    }
    const PixelRect* r = dirtyRects();
    for (int i = 0; i < rects; ++i) {
        setTileClip(r[i]);
        dashboard(s, true);
    }
    clearTileClip();
    clearClip();
    return rects;
}

}  // namespace dusk::companion
