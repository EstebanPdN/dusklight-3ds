// Game side of the lower-screen companion: reads the game state once per game
// frame, turns touches into the companion's actions (equip, use, transform,
// Midna, tabs), and hands a Snapshot to a low-priority painter thread that
// draws it (companion_view.cpp) only when something changed.
#include "companion_game.hpp"
#include "companion_brightness.hpp"
#include <atomic>
#include "companion_bridge.hpp"
#include "companion_pages.hpp"
#include "companion_view.hpp"
#include "lower_canvas.hpp"
#include "benchmark_input.hpp"
#include "release.hpp"
#include "dev_console.hpp"
#include "title_screen.hpp"
#include <3ds.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

#include "JSystem/J2DGraph/J2DPicture.h"
#include "JSystem/JKernel/JKRArchive.h"
#include "JSystem/JUtility/JUTResFont.h"
#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_player.h"
#include "d/d_com_inf_game.h"
#include "d/d_item_data.h"
#include "d/d_kankyo.h"
#include "d/d_meter2.h"
#include "d/d_meter2_draw.h"
#include "d/d_meter2_info.h"
#include "m_Do/m_Do_audio.h"
#include "m_Do/m_Do_ext.h"

extern "C" void OSReport(const char*, ...);

namespace dusk::companion {
namespace detail {
extern bool lowerHud;
extern std::uint32_t padHold;
extern std::uint8_t slotHold;
extern bool zPress, transformReq, warpReq, warpToggleReq, leftGameplay;
extern void (*frameHook)();
extern void (*soundHook)();
}  // namespace detail
using namespace detail;
namespace lower = dusk::native::lower;
using namespace layout;

namespace {
constexpr float K = 320.0f / CANVAS_W;
constexpr int TAP_HOLD_FRAMES = 24, DENY_FRAMES = 14;

// ------------------------------------------------------------ painter thread
Snapshot gState;      // game thread's working copy
Snapshot gPublished;  // last snapshot handed to the painter (game thread)
Snapshot gPaint;      // painter's copy
LightLock gLock;
LightLock gPresentLock;  // held while painting the screen and while giving it up
LightEvent gWake;
bool gPending = false;
std::atomic<int> gLevel{CompanionBrightness::dim};
std::atomic<bool> gOwns{false};
int gShownLevel = -1;  // protected by gPresentLock
CompanionBrightness brightness;
Thread gThread = nullptr;
bool gStarted = false;

u64 sectionClock() { return svcGetSystemTick(); }

void painterMain(void*) {
    gSectionClock = sectionClock;
    unsigned warmPasses = 0;
    for (;;) {
        LightEvent_Wait(&gWake);
        bool repaint = false;
        LightLock_Lock(&gLock);
        if (gPending) {
            std::memcpy(static_cast<void*>(&gPaint), &gPublished, sizeof(Snapshot));
            gPending = false;
            repaint = true;
        }
        LightLock_Unlock(&gLock);
        if (repaint) {
            static u64 spent = 0;
            static unsigned paints = 0, rects = 0;
            const u64 t0 = svcGetSystemTick();
            rects += unsigned(drawDashboard(gPaint));
            spent += svcGetSystemTick() - t0;
            if (++paints == 120) {
                const double ms = 1000.0 / double(SYSCLOCK_ARM11) / paints;
                OSReport("Companion: %u repaints, %.1f ms each, %.1f rectangles (dry %.2f, background %.1f, bar %.1f, "
                         "window %.1f, corners %.1f, left %.1f, xy %.1f, tabs %.1f, overlay %.1f)\n",
                         paints, double(spent) * ms, double(rects) / paints, double(gSectionTicks[8]) * ms,
                         double(gSectionTicks[0]) * ms, double(gSectionTicks[1]) * ms, double(gSectionTicks[2]) * ms,
                         double(gSectionTicks[3]) * ms, double(gSectionTicks[4]) * ms, double(gSectionTicks[5]) * ms,
                         double(gSectionTicks[6]) * ms, double(gSectionTicks[7]) * ms);
                spent = 0;
                paints = 0;
                rects = 0;
                for (auto& t : gSectionTicks) {
                    t = 0;
                }
            }
        }
        LightLock_Lock(&gPresentLock);
        const int level = gLevel.load();
        if (gOwns && (repaint || level != gShownLevel)) {
            lower::present(level, level != gShownLevel);
            gShownLevel = level;
        }
        LightLock_Unlock(&gPresentLock);
        // Do the expensive downsampling before the first Collection tap.
        // Service pending input and presentation between images. Bound the
        // work even if memory pressure evicts one of the prepared samples.
        if (!gPaint.overviewReady || !gOwns) {
            warmPasses = 0;
        } else if (warmPasses < 48 && gPaint.ui.page != Page::collection &&
                   gPaint.collect.view == COLLECT_OVERVIEW && lower::canvasReady()) {
            lower::beginImageWarm();
            lower::setClip(WX0, WY0, WX1, WY1);
            drawCollectionPage(gPaint);
            lower::clearClip();
            if (lower::endImageWarm() && ++warmPasses < 48) LightEvent_Signal(&gWake);
            else warmPasses = 48;
        }
    }
}

// ------------------------------------------------------------ assets
bool gAssetsReady = false;
J2DPicture* gPics[3] = {};
alignas(32) std::uint8_t gIconBuf[3][0xC00];
struct CachedIcon {
    lower::Image image;
    bool tried = false;
};
CachedIcon gIcons[0x101];  // by item number, plus Midna's portrait

// Archive art is copied into a scratch buffer (readResource), never fetched
// through the archive's cache: the game's own copies stay untouched.
constexpr u32 SCRATCH_SIZE = 160 * 1024;
std::uint8_t* gScratch = nullptr;
bool scratch() {
    if (!gScratch) {
        gScratch = static_cast<std::uint8_t*>(memalign(32, SCRATCH_SIZE));
    }
    return gScratch != nullptr;
}
void releaseScratch() {
    std::free(gScratch);
    gScratch = nullptr;
}
lower::Image decodeArchive(JKRArchive* arc, int index, const char* what) {
    if (!arc || !scratch()) {
        return {};
    }
    if (arc->readIdxResource(gScratch, SCRATCH_SIZE, u32(index)) == 0) {
        OSReport("Companion: %s missing from its archive\n", what);
        return {};
    }
    return lower::decodeTimg(gScratch);
}
lower::Image decodeNamed(JKRArchive* arc, const char* name) {
    if (!arc || !name || !scratch()) {
        return {};
    }
    if (arc->readResource(gScratch, SCRATCH_SIZE, 'TIMG', name) == 0) {
        OSReport("Companion: %s missing from its archive\n", name);
        return {};
    }
    return lower::decodeTimg(gScratch);
}

// Tinted composite of the 1-3 layers readItemTexture gives for an item.
void tintOver(lower::Image& dst, const lower::Image& src, JUtility::TColor black, JUtility::TColor white) {
    for (int y = 0; y < dst.height; ++y) {
        for (int x = 0; x < dst.width; ++x) {
            const int sx = x * src.width / dst.width, sy = y * src.height / dst.height;
            const std::uint8_t* s = src.pixels + (sy * src.width + sx) * 4;
            std::uint8_t* d = dst.pixels + (y * dst.width + x) * 4;
            const int r = black.r + (white.r - black.r) * s[0] / 255;
            const int g = black.g + (white.g - black.g) * s[1] / 255;
            const int b = black.b + (white.b - black.b) * s[2] / 255;
            const int a = black.a + (white.a - black.a) * s[3] / 255;
            const int inv = 255 - a, outA = a + d[3] * inv / 255;
            if (outA <= 0) {
                continue;
            }
            d[0] = std::uint8_t((r * a + d[0] * d[3] * inv / 255) / outA);
            d[1] = std::uint8_t((g * a + d[1] * d[3] * inv / 255) / outA);
            d[2] = std::uint8_t((b * a + d[2] * d[3] * inv / 255) / outA);
            d[3] = std::uint8_t(outA);
        }
    }
}

lower::Image loadItemIcon(int item) {
    if (!dComIfGp_getItemIconArchive()) {
        return {};
    }
    for (auto*& p : gPics) {
        if (!p) {
            p = new J2DPicture();
        }
    }
    int override = -1;
    if (item == dItemNo_SWORD_e) {
        override = 0x72;
    } else if (item == dItemNo_WOOD_SHIELD_e) {
        override = 0x73;
    }
    const int layers = dMeter2Info_readItemTexture(u8(item), gIconBuf[0], gPics[0], gIconBuf[1], gPics[1], gIconBuf[2],
                                                   gPics[2], nullptr, nullptr, override);
    if (layers <= 0) {
        return {};
    }
    lower::Image first = lower::decodeTimg(gIconBuf[0]);
    if (!first.valid()) {
        return {};
    }
    lower::Image out;
    out.width = first.width;
    out.height = first.height;
    out.pixels = static_cast<std::uint8_t*>(std::calloc(std::size_t(out.width) * out.height, 4));
    if (!out.pixels) {
        lower::freeScratchImage(first);
        return {};
    }
    tintOver(out, first, gPics[0]->getBlack(), gPics[0]->getWhite());
    lower::freeScratchImage(first);
    for (int l = 1; l < layers && l < 3; ++l) {
        lower::Image layer = lower::decodeTimg(gIconBuf[l]);
        if (layer.valid()) {
            tintOver(out, layer, gPics[l]->getBlack(), gPics[l]->getWhite());
        }
        lower::freeScratchImage(layer);
    }
    return out;
}

lower::Image gExtraIcons[ICON_EXTRA_COUNT];
const lower::Image* iconFor(int key) {
    if (key >= ICON_EXTRA_BASE && key < ICON_EXTRA_BASE + ICON_EXTRA_COUNT) {
        const lower::Image& im = gExtraIcons[key - ICON_EXTRA_BASE];
        return im.valid() ? &im : nullptr;
    }
    if (key < 0 || key > 0x100) {
        return nullptr;
    }
    const CachedIcon& c = gIcons[key];
    return c.image.valid() ? &c.image : nullptr;
}
// Game thread: make sure an item's icon is decoded before a snapshot names it.
void wantIcon(int item) {
    if (item < 0 || item >= 0xFF) {
        return;
    }
    CachedIcon& c = gIcons[item];
    if (c.tried) {
        return;
    }
    c.tried = true;
    c.image = loadItemIcon(item);
}

void captureFont() {
    lower::Font& f = lower::gameFont();
    if (f.ready) {
        return;
    }
    // The HUD holds the message font while it exists, so this get/remove pair
    // never creates or deletes it.
    JUTFont* any = mDoExt_getMesgFont();
    struct Release {
        ~Release() { mDoExt_removeMesgFont(); }
    } release;
    if (!any || !any->getResFont()) {
        return;
    }
    auto* font = static_cast<JUTResFont*>(any);
    f.cellW = font->getCellWidth();
    f.cellH = font->getCellHeight();
    f.ascent = font->getAscent();
    f.descent = font->getDescent();
    for (int c = 0x20; c < 256; ++c) {
        JUTFont::TWidth w;
        font->getWidthEntry(c, &w);
        lower::FontGlyph& g = f.glyphs[c];
        g.left = std::int8_t(-int(w.field_0x0));
        g.advance = w.field_0x1;
        const int code = font->getFontCode(c);
        for (int i = 0; i < font->mGly1BlockNum; ++i) {
            const ResFONT::GLY1* block = font->mpGlyphBlocks[i];
            if (code < (u16)block->startCode || code > (u16)block->endCode || (u16)block->textureFormat != GX_TF_I4) {
                continue;
            }
            const int rows = (u16)block->numRows, perSheet = rows * (u16)block->numColumns;
            const int index = code - (u16)block->startCode, sheet = index / perSheet;
            const int inSheet = index - sheet * perSheet, row = inSheet / rows;
            const u8* data = &block->data[sheet * (u32)block->textureSize];
            const int cx = (inSheet - row * rows) * (u16)block->cellWidth, cy = row * (u16)block->cellHeight;
            const int width = (u16)block->textureWidth;
            g.mask = static_cast<std::uint8_t*>(std::malloc(f.cellW * f.cellH));
            if (!g.mask) {
                break;
            }
            for (int y = 0; y < f.cellH; ++y) {
                for (int x = 0; x < f.cellW; ++x) {
                    const int X = cx + x, Y = cy + y;
                    const u8 pair = data[((Y / 8) * (width / 8) + X / 8) * 32 + (Y % 8) * 4 + (X % 8) / 2];
                    g.mask[y * f.cellW + x] = std::uint8_t(((X & 1) ? (pair & 15) : (pair >> 4)) * 17);
                }
            }
            break;
        }
        if (c == ' ' && g.mask) {
            std::free(g.mask);
            g.mask = nullptr;
        }
    }
    f.ready = true;
}

bool hudReady();
dMeter2Draw_c* meterDraw();
void loadAssets() {
    if (gAssetsReady || !hudReady()) {
        return;
    }
    JKRArchive* clct = dComIfGp_getCollectResArchive();
    JKRArchive* main2d = dComIfGp_getMain2DArchive();
    if (!clct || !main2d) {
        return;
    }
    captureFont();
    Assets& a = assets();
    a.block = decodeArchive(clct, 0x52, "TT_BLOCK128_00");
    a.plate = decodeArchive(clct, 0x32, "IM_DUNGEON_MAP_FLOOR_PARTS_10");
    a.line = decodeArchive(clct, 0x63, "TT_LINE2");
    a.mottle = decodeArchive(clct, 0x68, "TT_YAKUSHIMA");
    a.flourish = decodeArchive(clct, 0x60, "TT_KAZARI_2ND_OKAN_64");
    a.cell = decodeArchive(clct, 0x67, "TT_SPOT_SQUARE3");
    a.heartBase = decodeArchive(clct, 0x6D, "HEART_BASE");
    for (int i = 0; i < 4; ++i) {
        a.heartPart[i] = decodeArchive(clct, 0x6E + i, "HEART_PART");
    }
    for (int d = 0; d < 10; ++d) {
        a.digits[d] = decodeNamed(main2d, dMeter2Info_getNumberTextureName(d));
    }
    if (JKRArchive* dmap = dComIfGp_getDmapResArchive()) {
        a.faceLink = decodeNamed(dmap, "im_dungeon_map_icon_rink_ci8_44x45_04.bti");
        a.faceWolf = decodeNamed(dmap, "im_dungeon_map_icon_wolf_ci8_48x45_ind_06.bti");
    }
    if (dMeter2Draw_c* md = meterDraw()) {
        if (const ResTIMG* face = md->getMidnaIconTimg()) {
            gIcons[ICON_MIDNA].image = lower::decodeTimg(face);
            gIcons[ICON_MIDNA].tried = true;
        }
    }
    a.icon = iconFor;
    releaseScratch();
    gAssetsReady = true;
    OSReport("Companion: assets ready (font %s, digits %s)\n", lower::gameFont().ready ? "yes" : "no",
             a.digits[0].valid() ? "yes" : "no");
}

// ------------------------------------------------------------ game reads
dMeter2Draw_c* meterDraw() {
    dMeter2_c* meter = dMeter2Info_getMeterClass();
    return meter ? meter->getMeterDrawPtr() : nullptr;
}
bool hudReady() { return meterDraw() != nullptr; }
daAlink_c* link() { return dComIfGp_getLinkPlayer() ? daAlink_getAlinkActorClass() : nullptr; }
bool isWolf() {
    daPy_py_c* p = static_cast<daPy_py_c*>(dComIfGp_getLinkPlayer());
    return p && p->checkWolf();
}
bool anyMenuOpen() { return dComIfGp_isPauseFlag() || dMeter2Info_getWindowStatus() != 0; }

int ammoFor(int item, int button) {
    switch (item) {
    case dItemNo_BOW_e:
    case dItemNo_LIGHT_ARROW_e:
    case dItemNo_HAWK_ARROW_e: return dComIfGs_getArrowNum();
    case dItemNo_BOMB_ARROW_e:
        return button >= 0 ? std::min<int>(dComIfGp_getSelectItemNum(button), dComIfGs_getArrowNum()) : -1;
    case dItemNo_NORMAL_BOMB_e:
    case dItemNo_WATER_BOMB_e:
    case dItemNo_POKE_BOMB_e: return button >= 0 ? dComIfGp_getSelectItemNum(button) : -1;
    case dItemNo_PACHINKO_e: return dComIfGs_getPachinkoNum();
    default: return -1;
    }
}

// ------------------------------------------------------------ touch state
struct Touch {
    bool down = false, wasDown = false;
    float x = 0, y = 0, downX = 0, downY = 0;
    int holdButton = -1;  // 0..3 while a synthetic hold runs
    int holdFrames = 0;
    bool releaseReq = false;
    bool leftSwipe = false;
    bool pageTouch = false;  // a MAP/COLLECTION gesture owns this touch
} gTouch;

void sound(u32 id) { mDoAud_seStartMenu(id); }

void setMessage(const char* text, int frames, bool warn) {
    std::snprintf(gState.ui.message, sizeof(gState.ui.message), "%s", text);
    gState.ui.messageFrames = frames;
    gState.ui.messageWarn = warn;
}

void beginHold(int b) {
    gTouch.holdButton = b;
    gTouch.holdFrames = 0;
    gTouch.releaseReq = false;
    padHold = b == 0 ? PAD_BUTTON_X : b == 1 ? PAD_BUTTON_Y : 0;
    slotHold = b == 2 ? 1 : b == 3 ? 2 : 0;
}
void endHold() {
    gTouch.holdButton = -1;
    gTouch.releaseReq = false;
    padHold = 0;
    slotHold = 0;
}
void deny(int b) { gState.ui.deny[b] = DENY_FRAMES; }

bool inRect(float x, float y, float x0, float y0, float x1, float y1, float grace = 0) {
    return x >= x0 - grace && x < x1 + grace && y >= y0 - grace && y < y1 + grace;
}

void plainEquip(int btn, int slot) {
    const int oldSel = dComIfGs_getSelectItemIndex(btn), oldMix = dComIfGs_getMixItemIndex(btn);
    dComIfGs_setMixItemIndex(btn, 0xFF);
    for (int other = 0; other < 4; ++other) {
        if (other == btn) {
            continue;
        }
        if (dComIfGs_getSelectItemIndex(other) == slot || dComIfGs_getMixItemIndex(other) == slot) {
            dComIfGs_setSelectItemIndex(other, u8(oldSel));
            dComIfGs_setMixItemIndex(other, u8(oldMix));
        }
    }
    dComIfGs_setSelectItemIndex(btn, u8(slot));
    for (int b = 0; b < 4; ++b) {
        dComIfGp_setSelectItem(b);
    }
    if (btn < 2) {
        sound(btn == 0 ? Z2SE_SY_ITEM_SET_X : Z2SE_SY_ITEM_SET_Y);
    } else {
        char text[64];
        std::snprintf(text, sizeof(text), "Bound to slot %s", btn == 2 ? "I" : "II");
        setMessage(text, 60, false);
        sound(Z2SE_SY_CURSOR_OK);
    }
    gState.ui.pop[btn] = 1;
}

bool equipFromCompanion(int btn, int slot) {
    if (btn < 0 || slot < 0 || slot >= INV_SLOTS || (btn >= 2 && mapBorrowedSlot() == btn - 2)) {
        return false;
    }
    if (anyMenuOpen()) {
        setMessage("Close the menu to equip", 75, true);
        sound(Z2SE_SYS_ERROR);
        return false;
    }
    if (isWolf()) {
        setMessage("Wolf Link can't use items", 75, true);
        sound(Z2SE_SYS_ERROR);
        return false;
    }
    const int item = dComIfGs_getItem(slot, false);
    if (item == dItemNo_NONE_e) {
        return false;
    }
    if (btn >= 2 && daPy_py_c::checkTradeItem(item)) {
        setMessage("This item only goes on X or Y", 75, true);
        sound(Z2SE_SYS_ERROR);
        return false;
    }
    if (btn >= 2 && dComIfGs_getSelectItemIndex(btn) == slot) {
        dComIfGs_setMixItemIndex(btn, 0xFF);
        dComIfGs_setSelectItemIndex(btn, 0xFF);
        dComIfGp_setSelectItem(btn);
        setMessage(btn == 2 ? "Slot I cleared" : "Slot II cleared", 60, false);
        sound(Z2SE_SY_CURSOR_CANCEL);
        return true;
    }
    plainEquip(btn, slot);
    return true;
}

void handleXYTap(int xy) {
    dMeter2Draw_c* md = meterDraw();
    if (gState.ui.selSlot >= 0 && anyMenuOpen()) {
        setMessage("Close the menu to equip", 75, true);
        sound(Z2SE_SYS_ERROR);
        deny(xy);
        return;
    }
    if (isWolf()) {
        if (gState.actionText[xy][0] && !dComIfGp_event_runCheck()) {
            beginHold(xy);
        } else {
            deny(xy);
        }
        return;
    }
    if (!md || dComIfGp_getSelectItem(xy) == dItemNo_NONE_e) {
        deny(xy);
        return;
    }
    if (anyMenuOpen() || !gState.button[xy].usable) {
        sound(Z2SE_SYS_ERROR);
        deny(xy);
        return;
    }
    beginHold(xy);
}

void handleSlotTap(int i) {
    const int b = 2 + i;
    if (isWolf() || mapBorrowedSlot() == i) {
        return;
    }
    if (gState.ui.selSlot >= 0 && anyMenuOpen()) {
        setMessage("Close the menu to equip", 75, true);
        sound(Z2SE_SYS_ERROR);
        deny(b);
        return;
    }
    if (dComIfGs_getSelectItemIndex(b) >= INV_SLOTS) {
        deny(b);
        return;
    }
    if (anyMenuOpen() || !gState.button[b].usable) {
        sound(Z2SE_SYS_ERROR);
        deny(b);
        return;
    }
    beginHold(b);
}

int cellAt(float x, float y) {
    for (int c = 0; c < 25; ++c) {
        if (INV_CELL_SLOT[c] < 0) {
            continue;
        }
        const float cx = cellX(c % 5), cy = cellY(c / 5);
        if (inRect(x, y, cx, cy, cx + CELL, cy + CELL)) {
            return INV_CELL_SLOT[c];
        }
    }
    return -1;
}
int dropTargetAt(float x, float y) {
    for (int xy = 0; xy < 2; ++xy) {
        if (inRect(x, y, XY_X[xy], XY_Y[xy], XY_X[xy] + BTN, XY_Y[xy] + BTN, 8)) {
            return xy;
        }
    }
    for (int i = 0; i < 2; ++i) {
        const int corner = i == 0 ? 1 : 3;
        if (inRect(x, y, CORNER_X[corner], CORNER_Y[corner], CORNER_X[corner] + CORNER, CORNER_Y[corner] + CORNER, 8)) {
            return 2 + i;
        }
    }
    return -1;
}
bool equipMode() {
    return gState.ui.page == Page::items && gState.ui.infoSlot < 0 && (gState.ui.dragging || gState.ui.selSlot >= 0) &&
           !isWolf() && !anyMenuOpen();
}

void setPage(Page p) {
    if (p == gState.ui.page) {
        return;
    }
    gState.ui.prevPage = gState.ui.page;
    gState.ui.page = p;
    // The overview fills the whole window. Skip repainting both pages
    // through a cross-fade on the lower-screen painter.
    gState.ui.pageT = p == Page::collection ? 1.0f : 0.0f;
    gState.ui.selSlot = -1;
    gState.ui.dragging = false;
    gState.ui.dragSlot = -1;
    gState.ui.infoSlot = -1;
    mapPageChanged(gState);
    collectPageChanged(gState);
    sound(Z2SE_SY_MENU_CHANGE_WINDOW);
}

void contextTap() {
    switch (gState.ui.page) {
    case Page::items:
        if (gState.ui.infoSlot >= 0) {
            gState.ui.infoSlot = -1;
            gState.ui.readerT = 0;
            sound(Z2SE_SY_CURSOR_CANCEL);
        } else if (gState.ui.selSlot >= 0 && gState.inventory[gState.ui.selSlot] != NO_ITEM) {
            gState.ui.infoSlot = gState.ui.selSlot;
            gState.ui.readerT = 0;
            gState.ui.bodyScroll = 0;
            sound(Z2SE_SY_CURSOR_OK);
        } else {
            sound(Z2SE_SYS_ERROR);
        }
        break;
    case Page::map: mapContextTap(gState); break;
    case Page::collection: collectContextTap(gState); break;
    default: sound(Z2SE_SYS_ERROR); break;
    }
}

void touchDown(float x, float y) {
    if (dComIfGp_event_runCheck()) {
        return;
    }
    gTouch.pageTouch = false;
    if ((gState.ui.page == Page::map && mapModalTouch(gState, x, y)) ||
        (gState.ui.page == Page::collection && collectModalTouch(gState, x, y))) {
        return;
    }
    // Transform (only once unlocked), Z, slots I/II, X/Y, context tab, tabs.
    if (gState.transformUnlocked && inRect(x, y, CORNER_X[0], CORNER_Y[0], CORNER_X[0] + CORNER, CORNER_Y[0] + CORNER, 12)) {
        gState.ui.press[4] = 1;
        transformReq = true;
        return;
    }
    if (inRect(x, y, CORNER_X[2], CORNER_Y[2], CORNER_X[2] + CORNER, CORNER_Y[2] + CORNER, 12)) {
        gState.ui.press[5] = 1;
        zPress = true;
        sound(Z2SE_SY_CURSOR_OK);
        return;
    }
    for (int i = 0; i < 2; ++i) {
        const int corner = i == 0 ? 1 : 3;
        if (!equipMode() && inRect(x, y, CORNER_X[corner], CORNER_Y[corner], CORNER_X[corner] + CORNER, CORNER_Y[corner] + CORNER)) {
            handleSlotTap(i);
            return;
        }
    }
    if (gState.clusterVisible && !equipMode()) {
        for (int xy = 0; xy < 2; ++xy) {
            if (inRect(x, y, XY_X[xy], XY_Y[xy], XY_X[xy] + BTN, XY_Y[xy] + BTN)) {
                handleXYTap(xy);
                return;
            }
        }
    }
    if (inRect(x, y, CTX_X0, CTX_Y0, CTX_X1, CTX_Y1)) {
        contextTap();
        return;
    }
    for (int i = 0; i < 3; ++i) {
        const float tx = WX0 + float(i) * (TAB_W + 3);
        if (inRect(x, y, tx, TAB_TOP - 8, tx + TAB_W, H)) {
            setPage(Page(i));
            return;
        }
    }
    if (inRect(x, y, 0, INFO_Y0, 90, INFO_Y1)) {
        gTouch.leftSwipe = true;
        return;
    }
    if (gState.ui.page == Page::map && inRect(x, y, WX0, WY0, WX1, WY1)) {
        gTouch.pageTouch = mapTouchDown(gState, x, y);
        return;
    }
    if (gState.ui.page == Page::collection && inRect(x, y, WX0, WY0, WX1, WY1)) {
        gTouch.pageTouch = collectTouchDown(gState, x, y);
        return;
    }
    if (gState.ui.page == Page::items && gState.ui.infoSlot < 0 && y < TAB_TOP) {
        const int slot = cellAt(x, y);
        if (slot >= 0 && gState.inventory[slot] != NO_ITEM) {
            gState.ui.dragSlot = slot;
        }
    }
}

void touchMove(float x, float y) {
    if (gTouch.pageTouch) {
        if (gState.ui.page == Page::map) mapTouchMove(gState, x, y);
        if (gState.ui.page == Page::collection) collectTouchMove(gState, x, y);
        return;
    }
    if (gTouch.leftSwipe) {
        gState.ui.leftDrag = std::clamp(y - gTouch.downY, -47.0f, 47.0f);
        return;
    }
    if (gState.ui.dragSlot >= 0) {
        const float dx = x - gTouch.downX, dy = y - gTouch.downY;
        if (!gState.ui.dragging && dx * dx + dy * dy > 100) {
            gState.ui.dragging = true;
            gState.ui.selSlot = -1;
        }
        if (gState.ui.dragging) {
            gState.ui.dragX = x;
            gState.ui.dragY = y;
            gState.ui.hotTarget = dropTargetAt(x, y);
        }
    } else if (gState.ui.selSlot >= 0) {
        gState.ui.hotTarget = dropTargetAt(x, y);
    }
}

void touchUp(float x, float y) {
    if (gTouch.holdButton >= 0) {
        gTouch.releaseReq = true;
    }
    if (gTouch.pageTouch) {
        gTouch.pageTouch = false;
        if (gState.ui.page == Page::map) mapTouchUp(gState, x, y);
        if (gState.ui.page == Page::collection) collectTouchUp(gState, x, y);
        return;
    }
    if (gTouch.leftSwipe) {
        gTouch.leftSwipe = false;
        const float dy = y - gTouch.downY, dx = x - gTouch.downX;
        gState.ui.leftDrag = 0;
        const auto next = leftPageAfterTouch(gState.ui.leftPage, hasContextPage(gState), dx, dy);
        if (next != gState.ui.leftPage) {
            gState.ui.leftPage = next;
            sound(Z2SE_SY_CURSOR_ITEM);
        }
        return;
    }
    if (gState.ui.page != Page::items) {
        return;
    }
    if (gState.ui.dragging) {
        const int target = dropTargetAt(x, y);
        if (target >= 0 && !dComIfGp_event_runCheck()) {
            equipFromCompanion(target, gState.ui.dragSlot);
        }
        gState.ui.dragging = false;
        gState.ui.dragSlot = -1;
        gState.ui.hotTarget = -1;
        return;
    }
    gState.ui.dragSlot = -1;
    const int slot = cellAt(x, y);
    if (slot >= 0 && gState.ui.infoSlot < 0) {
        if (gState.inventory[slot] == NO_ITEM) {
            return;
        }
        gState.ui.selSlot = gState.ui.selSlot == slot ? -1 : slot;
        sound(gState.ui.selSlot >= 0 ? Z2SE_SY_CURSOR_ITEM : Z2SE_SY_CURSOR_CANCEL);
        return;
    }
    if (gState.ui.selSlot >= 0) {
        const int target = dropTargetAt(x, y);
        if (target >= 0) {
            equipFromCompanion(target, gState.ui.selSlot);
            gState.ui.selSlot = -1;
            gState.ui.hotTarget = -1;
        }
    }
}

void readTouch() {
    const auto& in = dusk::native::nativeGameInput();
    const bool down = (in.held & KEY_TOUCH) != 0;
    const float x = float(in.touchX) / K, y = float(in.touchY) / K;
    if (down && !gTouch.wasDown) {
        gTouch.downX = x;
        gTouch.downY = y;
        touchDown(x, y);
    } else if (down) {
        touchMove(x, y);
    } else if (gTouch.wasDown) {
        touchUp(gTouch.x, gTouch.y);
    }
    if (down) {
        gTouch.x = x;
        gTouch.y = y;
    }
    gTouch.wasDown = down;
}

// ------------------------------------------------------------ per-frame
// Once per game frame before the game runs (bridge beginFrame): synthetic holds.
void beginFrameHook() {
    const bool blocked = anyMenuOpen() || dMeter2Info_getItemExplainWindowStatus() != 0 || dComIfGp_event_runCheck();
    if (gTouch.holdButton >= 0) {
        if (blocked) {
            endHold();
        } else {
            ++gTouch.holdFrames;
            if (gTouch.releaseReq && gTouch.holdFrames >= TAP_HOLD_FRAMES) {
                endHold();
            }
        }
    }
}

void readButtons(dMeter2Draw_c* md) {
    const bool wolf = isWolf();
    gState.wolf = wolf;
    gState.wolfBlend += ((wolf ? 1.0f : 0.0f) - gState.wolfBlend) * 0.24f;
    const int winStatus = dMeter2Info_getWindowStatus();
    gState.winStatus = winStatus;
    gState.menuOpen = anyMenuOpen();
    gState.xyHidden = (dComIfGp_isPauseFlag() || winStatus != 0) && winStatus != 2;
    gState.clusterVisible = md && md->isButtonClusterVisible();
    for (int b = 0; b < 4; ++b) {
        ButtonState& bs = gState.button[b];
        int item = dComIfGp_getSelectItem(b);
        bs.borrowed = b >= 2 && mapBorrowedSlot() == b - 2;
        if (bs.borrowed) {  // Ooccoo holds this slot for a moment: show the player's own item
            const int own = mapBorrowedSelectIndex();
            item = own >= 0 && own < INV_SLOTS ? dComIfGs_getItem(own, false) : dItemNo_NONE_e;
        }
        bs.item = item == dItemNo_NONE_e ? NO_ITEM : item;
        bs.bound = b < 2 ? bs.item != NO_ITEM : (bs.borrowed || dComIfGs_getSelectItemIndex(b) < INV_SLOTS);
        if (!bs.bound) {
            bs.item = NO_ITEM;  // an unbound I/II slot reads as item 0x00/0x01 through getSelectItem
        }
        bs.usable = md && md->isItemUsable(b);
        bs.ammo = bs.item != NO_ITEM ? ammoFor(item, b) : -1;
        wantIcon(bs.item);
    }
    for (int xy = 0; xy < 2; ++xy) {
        gState.actionText[xy][0] = 0;
        if (md && wolf) {
            md->getActionTextXY(xy, gState.actionText[xy], sizeof(gState.actionText[xy]));
        }
    }
}

void readState() {
    dMeter2Draw_c* md = meterDraw();
    gState.live = md != nullptr;
    {
        static u64 lastFps = 0;
        const u64 now = svcGetSystemTick();
        if (now - lastFps > SYSCLOCK_ARM11 / 2) {
            float fps = 0;
            int speed = 0;
            dusk::native::devConsoleRates(fps, speed);
            gState.fps = std::round(fps);
            lastFps = now;
        }
    }
    // The release in capitals and the room being played (stage code and
    // room number), so the owner can name the exact place from the screen.
    {
        const char* stage = dComIfGp_getStartStageName();
        const int room = dComIfGp_roomControl_getStayNo();
        if (stage != nullptr && stage[0] != '\0' && room >= 0)
            std::snprintf(gState.release, sizeof(gState.release), "%s  %.8s R%d", DUSKLIGHT_RELEASE_UPPER, stage, room);
        else
            std::snprintf(gState.release, sizeof(gState.release), "%s", DUSKLIGHT_RELEASE_UPPER);
    }
    readButtons(md);
    // Meter: oxygen first, then lantern oil (companion.cpp:288-369).
    gState.meter = Meter::none;
    if (md && md->isOxygenActive() && dComIfGp_getMaxOxygen() > 0) {
        gState.meter = Meter::oxygen;
        gState.meterFrac = float(dComIfGp_getNowOxygen()) / float(dComIfGp_getMaxOxygen());
        gState.meterLow = gState.meterFrac <= 0.25f;
    } else if (!gState.wolf && dComIfGs_getMaxOil() > 0) {
        for (int b = 0; b < 4; ++b) {
            if (dComIfGp_getSelectItem(b) == dItemNo_KANTERA_e) {
                gState.meter = Meter::oil;
                gState.meterFrac = float(dComIfGs_getOil()) / float(dComIfGs_getMaxOil());
                gState.meterLow = gState.meterFrac <= 0.15f;
                wantIcon(dItemNo_KANTERA_e);
                break;
            }
        }
    }
    // Corners
    daAlink_c* l = link();
    gState.transformUnlocked = dComIfGs_isEventBit(dSv_event_flag_c::M_077);  // Midna lets Link transform
    gState.transformOk = l && !anyMenuOpen() && l->checkQuickTransformOK();
    // Midna rides along from the first twilight on: the Z corner shows her
    // portrait once she can be called or Link can transform.
    gState.midnaAvailable = gState.transformUnlocked || (md && md->isMidnaButtonLit());
    gState.midnaLit = md && md->isMidnaButtonLit();
    // Rupees roll toward the wallet (companion_functional.cpp:51-96).
    gState.rupees = dComIfGs_getRupee();
    const int diff = gState.rupees - gState.ui.rupeeShown;
    if (diff != 0) {
        const int step = std::max(1, std::abs(diff) / 12);
        gState.ui.rupeeShown += diff > 0 ? std::min(step, diff) : -std::min(step, -diff);
    }
    wantIcon(dItemNo_GREEN_RUPEE_e);
    // Left column
    stage_stag_info_class* info = dComIfGp_getStageStagInfo();
    const int keys = dComIfGs_getKeyNum();
    gState.keys = keys;
    // Tears of Light: the twilight vessel the top screen also shows.
    gState.vesselNeed = dComIfGp_getNeedLightDropNum();
    gState.vessel = gState.vesselNeed > 0;
    gState.vesselHave = gState.vessel ? dComIfGs_getLightDropNum(dComIfGp_getStartStageDarkArea()) : 0;
    gState.keyVisible = info && dStage_stagInfo_ChkKeyDisp(info) && (dStage_stagInfo_GetSTType(info) != ST_FIELD || keys != 0);
    gState.inDungeon = info && dStage_stagInfo_GetSTType(info) == ST_DUNGEON;
    gState.dungeonItems = gState.inDungeon;
    if (!hasContextPage(gState) && gState.ui.leftPage == LeftPage::context) {
        gState.ui.leftPage = LeftPage::place;
    }
    gState.hasMap = dComIfGs_isDungeonItemMap();
    gState.hasCompass = dComIfGs_isDungeonItemCompass();
    gState.hasBossKey = dComIfGs_isDungeonItemBossKey();
    if (gState.dungeonItems) {
        wantIcon(dItemNo_MAP_e);
        wantIcon(dItemNo_COMPUS_e);
        wantIcon(dItemNo_BOSS_KEY_e);
    }
    if (gState.keyVisible) {
        wantIcon(dItemNo_SMALL_KEY_e);
    }
    gState.hour = dKy_getdaytime_hour();
    gState.minute = dKy_getdaytime_minute();
    gState.poes = dComIfGs_getPohSpiritNum();
    int bugs = 0;
    for (int item = dItemNo_M_BEETLE_e; item <= dItemNo_F_MAYFLY_e; ++item) {
        bugs += dComIfGs_isItemFirstBit(u8(item)) ? 1 : 0;
    }
    gState.bugs = bugs;
    gState.maxHearts = dComIfGs_getMaxLife() / 5;
    gState.heartPieces = dComIfGs_getMaxLife() % 5;
    wantIcon(dItemNo_POU_SPIRIT_e);
    wantIcon(dItemNo_M_BEETLE_e);
    // Items page
    for (int slot = 0; slot < INV_SLOTS; ++slot) {
        const int item = dComIfGs_getItem(slot, false);
        gState.inventory[slot] = item == dItemNo_NONE_e ? NO_ITEM : item;
        gState.inventoryAmmo[slot] = -1;
        if (item != dItemNo_NONE_e) {
            wantIcon(item);
            if (slot >= 15 && slot <= 17) {
                gState.inventoryAmmo[slot] = dComIfGs_getBombNum(u8(slot - 15));
            } else if (item == dItemNo_BOW_e) {
                gState.inventoryAmmo[slot] = dComIfGs_getArrowNum();
            } else if (item == dItemNo_PACHINKO_e) {
                gState.inventoryAmmo[slot] = dComIfGs_getPachinkoNum();
            }
        }
    }
    const int named = gState.ui.dragging ? gState.ui.dragSlot : gState.ui.selSlot;
    gState.itemName[0] = 0;
    if (named >= 0 && gState.inventory[named] != NO_ITEM) {
        dMeter2Info_getString(0x165 + gState.inventory[named], TEXT_SPAN(gState.itemName, sizeof(gState.itemName)), nullptr);
    }
    if (gState.ui.infoSlot >= 0 && gState.inventory[gState.ui.infoSlot] != NO_ITEM) {
        const int item = gState.inventory[gState.ui.infoSlot];
        dMeter2Info_getString(0x165 + item, TEXT_SPAN(gState.readerName, sizeof(gState.readerName)), nullptr);
        dMeter2Info_getStringFull(0x265 + item, gState.readerBody, sizeof(gState.readerBody),
                                  dComIfGp_getSelectItem(1) == item);
    }
    readMap(gState);
    readCollection(gState);
    gState.eventRunning = dComIfGp_event_runCheck();
    gState.warpUnlocked = dComIfGs_isEventBit(dSv_event_flag_c::M_021);  // the portals open
    gState.warpAllowed = gState.warpUnlocked && !gState.inDungeon && !anyMenuOpen();
}

void animate() {
    Ui& ui = gState.ui;
    for (int i = 0; i < 3; ++i) {
        const float target = int(ui.page) == i ? 8.0f : 0.0f;
        ui.tabRaise[i] += (target - ui.tabRaise[i]) * 0.23f;
        if (std::fabs(target - ui.tabRaise[i]) < 0.1f) ui.tabRaise[i] = target;
    }
    if (ui.pageT < 1) {
        ui.pageT += (1 - ui.pageT) * 0.36f;
        if (ui.pageT > 0.97f) ui.pageT = 1;
    }
    if (ui.infoSlot >= 0 && ui.readerT < 1) {
        ui.readerT = std::min(1.0f, ui.readerT + 0.5f);
    }
    for (int b = 0; b < 4; ++b) {
        const bool held = gTouch.holdButton == b;
        ui.press[b] = held ? ui.press[b] + (1 - ui.press[b]) * 0.75f : ui.press[b] * 0.49f;
        if (ui.press[b] < 0.02f) ui.press[b] = 0;
        ui.pop[b] *= 0.64f;
        if (ui.pop[b] < 0.02f) ui.pop[b] = 0;
        if (ui.deny[b] > 0) --ui.deny[b];
    }
    for (int b = 4; b < 6; ++b) {
        ui.press[b] *= 0.64f;
        if (ui.press[b] < 0.02f) ui.press[b] = 0;
    }
    if (ui.messageFrames > 0) --ui.messageFrames;
    if (std::fabs(gState.wolfBlend - (gState.wolf ? 1.0f : 0.0f)) < 0.02f) gState.wolfBlend = gState.wolf ? 1.0f : 0.0f;
}

}  // namespace

void companionSound(unsigned id) { sound(id); }
void companionWantIcon(int item) { wantIcon(item); }
void companionMessage(const char* text, int frames, bool warn) { setMessage(text, frames, warn); }
void setExtraIcon(int key, lower::Image image) {
    if (key < ICON_EXTRA_BASE || key >= ICON_EXTRA_BASE + ICON_EXTRA_COUNT) {
        lower::freeScratchImage(image);
        return;
    }
    lower::Image& slot = gExtraIcons[key - ICON_EXTRA_BASE];
    if (slot.valid()) {
        lower::freeScratchImage(image);  // the painter may be drawing the first one
        return;
    }
    slot = image;
}

void startCompanion() {
    if (gStarted) {
        return;
    }
    gStarted = true;
    LightLock_Init(&gLock);
    LightLock_Init(&gPresentLock);
    LightEvent_Init(&gWake, RESET_ONESHOT);
    frameHook = beginFrameHook;
    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    // Off the game's core: there the game thread leaves it almost no time. Core 3
    // holds only audio and the freeze guard (both above it); core 2 the GX worker.
    const s32 painterPriority = 0x3F;
    int core = -2;
    for (const int c : {3, 2}) {
        if ((gThread = threadCreate(painterMain, nullptr, 32 * 1024, painterPriority, c, true)) != nullptr) {
            core = c;
            break;
        }
    }
    if (!gThread) {
        gThread = threadCreate(painterMain, nullptr, 32 * 1024, std::min<s32>(0x3F, priority + 10), -2, true);
    }
    OSReport("Companion: lower-screen painter %s (core %d)\n", gThread ? "started" : "unavailable", core);
}

// In-run A/B (dev_console.cpp abApply "companion"): held off, the lower
// screen goes back to the dev console and the top screen to the full HUD.
bool gHeldOff = false;
void setCompanionHeldOff(bool off) { gHeldOff = off; }

bool companionFrame(bool sceneChanging, bool cameraBlocked) {
    startCompanion();
    if (!gThread) {
        return false;
    }
    // Never on the title stage (F_SP102), whose play scene also has a HUD.
    const char* stage = dComIfGp_getStartStageName();
    const bool titleStage = dusk::native::titleScreenActive() || (stage && std::strcmp(stage, "F_SP102") == 0);
    const bool ready = hudReady() && !titleStage;
    static bool everLive = false;
    if (ready && !leftGameplay) {
        everLive = true;
    }
    const bool owns = everLive && !leftGameplay && !titleStage && !gHeldOff;
    if (!owns) {
        if (gOwns) {
            LightLock_Lock(&gPresentLock);
            gOwns = false;
            brightness = {};
            LightLock_Unlock(&gPresentLock);
            collectLeaveGameplay(gState);
            lowerHud = false;
            endHold();
            gState.ui.selSlot = -1;
            gState.ui.dragging = false;
            gState.ui.infoSlot = -1;
        }
        everLive = everLive && !leftGameplay;
        return false;
    }
    lowerHud = true;
    loadAssets();
    const bool transition = sceneChanging || !ready || !dComIfGp_getStageStagInfo();
    const bool paused = !transition && anyMenuOpen();
    const bool cinematic = !transition && (dComIfGp_event_runCheck() || (!paused && cameraBlocked));
    const int level = brightness.update(transition, cinematic, dusk::native::lowerScreenFade(),
                                        playerHasControl(), paused);
#if defined(DUSK_GAME_DIAGNOSTICS)
    // Log changes only. A room handoff can run without player or HUD objects.
    static unsigned picture = 0, lastMask = ~0u;
    static int lastLevel = -1;
    ++picture;
    const unsigned mask = unsigned(transition) | unsigned(cinematic) << 1 |
        unsigned(dusk::native::lowerScreenFade() > 0) << 2 | unsigned(playerHasControl()) << 3 |
        unsigned(paused) << 4 | unsigned(cameraBlocked) << 5;
    if (mask != lastMask || level != lastLevel || picture % 120 == 0) {
        OSReport("Lower light frame=%u stage=%.8s room=%d mask=%u cover=%d level=%d stable=%u\n",
                 picture, stage ? stage : "-", int(dComIfGp_roomControl_getStayNo()), mask,
                 dusk::native::lowerScreenFade(), level, brightness.playable);
        lastMask = mask;
        lastLevel = level;
    }
#endif
    // Publish brightness before waking the painter with a fresh HUD snapshot.
    const bool changed = gLevel.exchange(level) != level;
    const bool acquiring = !gOwns;
    if (acquiring) {
        LightLock_Lock(&gPresentLock);
        gShownLevel = -1;
        gOwns = true;
        LightLock_Unlock(&gPresentLock);
        gState.ui.rupeeShown = dComIfGs_getRupee();
    }
    if (ready) {
        readTouch();
        readState();
        animate();
        if (std::memcmp(&gState, &gPublished, sizeof(Snapshot)) != 0) {
            LightLock_Lock(&gLock);
            std::memcpy(static_cast<void*>(&gPublished), &gState, sizeof(Snapshot));
            gPending = true;
            LightLock_Unlock(&gLock);
            LightEvent_Signal(&gWake);
        }
    } else {
        gTouch = Touch{};
        endHold();
    }
    if (changed || acquiring) {
        LightEvent_Signal(&gWake);
    }
    return true;
}

bool companionOwnsLowerScreen() { return gOwns; }

}  // namespace dusk::companion
