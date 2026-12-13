#include "companion_pages.hpp"
#include <3ds.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

#include "JSystem/JKernel/JKRArchive.h"
#include "JSystem/JKernel/JKRExpHeap.h"
#include "JSystem/JKernel/JKRMemArchive.h"
#include "SSystem/SComponent/c_counter.h"
#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_player.h"
#include "d/d_com_inf_game.h"
#include "d/d_item_data.h"
#include "d/d_map.h"
#include "d/d_map_path_dmap.h"
#include "d/d_menu_fmap.h"
#include "d/d_menu_window.h"
#include "d/d_meter2_info.h"
#include "d/d_meter_map.h"
#include "d/d_save.h"
#include "d/d_stage.h"
#include "d/d_tresure.h"
#include "m_Do/m_Do_audio.h"
#include "m_Do/m_Do_dvd_thread.h"
#include "m_Do/m_Do_ext.h"

// MAP page, game side: reads the field map (dMap_c / dMpath_c) and the dungeon
// floor map the way the game draws them, rasterises the paths into the map
// raster (companion_map.cpp) when the view changes, gathers markers, cursors,
// floors and the warp/Ooccoo state into Snapshot::map, and turns the page's
// touches into actions. Game thread only (companionFrame, between frames).
// Port of companion_dmap.cpp (dmapUpdate), companion_pages.cpp (floors, warp
// tab) and companion_touch.cpp (map gestures, Ooccoo quick-use) of the
// dual-screen companion, plus d_map.cpp / d_map_path_dmap.cpp for the field
// map's own rules (the 3DS draws it from a CPU raster, not a copy texture).
extern "C" unsigned duskNativeLogicTick __attribute__((weak));
u32 dMapRoomPositionBytes(const dDrawPath_c::room_class* room);  // d_map_path.cpp

namespace dusk::companion {
namespace detail {
extern std::uint32_t padHold;
extern std::uint8_t slotHold;
extern bool warpReq, warpToggleReq;
}  // namespace detail
using namespace maplayout;

namespace {
constexpr float TAU = 6.28318531f;
// 30 Hz animation rates of the dual-screen companion.
constexpr float RATE_FAST = 0.51f, DECAY_FAST = 0.49f, DECAY_SOFT = 0.64f, GLIDE = 0.2256f;
constexpr float DONE = 0.97f, ZERO = 0.03f;
constexpr int NO_MAP_GRACE = 45;  // pictures with the HUD up before "Loading map..." becomes "No map for this area"
constexpr int MESSAGE_FRAMES = 75;
constexpr int FOLLOW = MAP_NO_FLOOR;  // floor selection: Link's floor
constexpr float FIELD_ZOOM_MIN = 0.34f, FIELD_ZOOM_MAX = 3.0f, DUNGEON_ZOOM_MAX = 4.0f;
constexpr float DMAP_TEX = 448, DMAP_FIT = 0.92f;  // the dungeon render window (DMAP_TEX_SIZE, DMAP_FIT)
constexpr float PAN_SLOP = 10;
constexpr int RASTER_REFRESH = 45;  // pictures: switch-dependent paths are outside the key
constexpr int XZ_POINTS = 256;      // u8 point counts: one primitive always fits
// Ooccoo quick-use (companion_touch.cpp:564-690): her item lives in SLOT_18.
constexpr int TAP_HOLD = 24, RESTORE_MARGIN = TAP_HOLD + 12, RESTORE_CAP = TAP_HOLD + 180;

// Colour indices (dMap_c::getColor) and line widths (getLineWidthSub, 1/6 texel).
constexpr std::uint8_t COLOR_OFF[9] = {0x08, 0x0C, 0x10, 0x04, 0x14, 0x18, 0x1C, 0x20, 0x24};
constexpr std::uint8_t COLOR_ON[9] = {0x28, 0x2C, 0x30, 0x04, 0x34, 0x38, 0x3C, 0x40, 0x44};
constexpr std::uint8_t COLOR_STAY[9] = {0x48, 0x4C, 0x50, 0x04, 0x54, 0x58, 0x5C, 0x60, 0x64};
constexpr std::uint8_t WIDTH_OFF[5] = {0, 0, 6, 0, 0}, WIDTH_ON[5] = {6, 6, 6, 0, 0};
constexpr std::uint8_t WIDTH_STAY[5] = {6, 6, 12, 0, 0};
// renderingDmap_c::getLineWidthZoomBig: visited and stay rooms alike.
constexpr std::uint8_t DWIDTH_OFF[5] = {0, 0, 6, 0, 0}, DWIDTH_ON[5] = {6, 6, 12, 0, 0};
constexpr std::uint8_t BACK_INDEX = 4;  // getBackColor: palette group 1, clear
constexpr std::uint8_t DOOR_STAY = 100, DOOR_OTHER = 108;

// Field markers (renderingPlusDoorAndCursor_c::drawTreasure / AfterPlayer).
struct FieldIcon {
    std::uint8_t group, pattern, color;
};
constexpr FieldIcon ICONS_BEFORE[] = {{1, 2, 148}, {8, 5, 156}, {0, 1, 124}, {5, 3, 144}};
constexpr FieldIcon ICONS_AFTER[] = {{16, 4, 164}, {2, 4, 132}, {10, 4, 140}, {9, 4, 140},
                                     {14, 4, 140}, {13, 4, 140}, {15, 4, 140}, {11, 4, 140},
                                     {12, 4, 140}, {4, 4, 132},  {3, 4, 136}};
// renderingAmap_c::getIconSize times 100: marker side in map texels per type group.
constexpr std::uint8_t ICON_TEXELS[17] = {12, 12, 8, 12, 8, 16, 12, 0, 12, 8, 8, 8, 8, 8, 8, 8, 8};
// Dungeon markers in the pause map's order (companion_dmap.cpp gatherIcons).
struct DungeonIcon {
    std::uint8_t group, kind;
    bool firstOnly;
};
constexpr DungeonIcon DUNGEON_ICONS[] = {
    {1, MAP_ENTRANCE, false},     {8, MAP_LV8_WARP, false},   {3, MAP_BOSS, true},
    {0, MAP_CHEST, false},        {5, MAP_DESTINATION, false}, {12, MAP_LIGHT_BALL, false},
    {11, MAP_CANNON_BALL, false}, {2, MAP_KEY, false},        {9, MAP_MONKEY, false},
    {15, MAP_COPY_STATUE, false}, {16, MAP_OOCCOO, false}};
// The menu's floor names by floor + 5 (0: none, "B2"/"3F" is drawn instead).
constexpr std::uint16_t FLOOR_MSG[MAP_FLOORS] = {0,     0,     0x3DB, 0x3DA, 0x36B, 0x36C, 0x36D,
                                                 0x36E, 0x36F, 0x3DC, 0x3DD, 0x3D9, 0x3D8};
// res-d.arc dat/data.dat, first entry of each group: used only if that archive cannot be read.
constexpr int DMAP_GROUPS = 30;
constexpr std::uint16_t DMAP_PALETTE[DMAP_GROUPS] = {
    0x8000, 0x0000, 0x8000, 0x8000, 0x8000, 0x8000, 0x8000, 0xA208, 0x8000, 0x8000,
    0x8100, 0xA208, 0x8000, 0x98C6, 0x8110, 0xA208, 0xA00C, 0x9800, 0x8200, 0xC3F0,
    0x8000, 0xA108, 0x821F, 0xC3F0, 0xB012, 0xB000, 0xA108, 0xE318, 0x98C6, 0xC210};

// Archive art, decoded once: the field's 4-level patterns (Always.arc, as
// dMpath_n::dTexObjAggregate_c::create) and the dungeon map's icons.
constexpr int PATTERN_RES[MAP_PATTERNS] = {79, 80, 77, 78, 76, 81, 82};
struct Art {
    std::uint8_t kind;
    bool main2d;
    const char* name;
};
constexpr Art ART[] = {
    {MAP_ENTRANCE, false, "im_map_icon_enter_ci8_02.bti"},
    {MAP_LV8_WARP, false, "im_map_icon_warp_32_ci8_00.bti"},
    {MAP_BOSS, false, "tt_map_icon_boss_ci8_32_00.bti"},
    {MAP_CHEST, false, "tt_map_icon_box_ci8_32_00.bti"},
    {MAP_DESTINATION, false, "im_nijumaru_40x40_ind_01.bti"},
    {MAP_LIGHT_BALL, false, "im_zelda_map_icon_hikari_ball_03.bti"},
    {MAP_CANNON_BALL, false, "im_map_icon_iron_ball_ci8_32_00.bti"},
    {MAP_KEY, false, "tt_map_icon_key_ci8_32_00.bti"},
    {MAP_MONKEY, false, "tt_map_icon_monkey_ci8_32_00.bti"},
    {MAP_COPY_STATUE, false, "im_zelda_map_icon_copy_stone_statue_snup_try_00_04.bti"},
    {MAP_OOCCOO, false, "ni_obacyan.bti"},
    {MAP_RESTART, false, "tt_map_icon_enter_ci8_32_00.bti"},
    {MAP_LINK, false, "tt_map_icon_link_ci8_32_00.bti"},
    {MAP_BOSS_MARK, false, "im_dungeon_map_icon_boss_40x41_ind_01.bti"},
    {MAP_PORTAL, true, "im_map_icon_portal_4ia_40_05.bti"},
};
constexpr int ART_ICONS = int(sizeof(ART) / sizeof(ART[0]));
static_assert(ART[MAP_LV8_WARP].kind == MAP_LV8_WARP, "the portal fallback reads ART[MAP_LV8_WARP]");
constexpr int ART_COUNT = MAP_PATTERNS + ART_ICONS;
constexpr u32 ART_BUFFER = 8 * 1024;  // these BTIs are all under 7 KB

// What the shown raster was made from: a new one when this moves by a raster
// pixel or more, changes scale, or any room/door/visit state in it changes.
struct RasterKey {
    float cx, cz, cmPerPx, texelCm;
    std::int32_t floor, stay, single, f80, f84, f88;
    std::uint32_t visitedGen, rooms[4], doors;
    std::uint8_t mode, f8e, f8f, rendAll, disp, hasMap, pad[2];
};
static_assert(sizeof(RasterKey) == 72, "RasterKey must stay free of padding");

struct FieldView {
    float zoom = 1, offX = 0, offZ = 0;
    bool glide = false;  // Reset: easing home
};
struct DungeonView {
    int floorSel = FOLLOW;
    float zoom = 1, offX = 0, offZ = 0;
    bool follow = true, resetReq = true;
    int shown = MAP_NO_FLOOR;  // floor of the last picture (the veil)
    float fade = 0;
};
struct Pan {
    bool active = false, armed = false;
    float startX = 0, startY = 0, lastX = 0, lastY = 0;
};
struct Ooccoo {
    int frames = -1;  // logic ticks since the press, -1 idle
    int slot = -1;    // 0 = I, 1 = II
    bool borrowed = false, released = false;
    std::uint8_t savedSel = 0xFF, savedMix = 0xFF;
};
struct State {
    FieldView field;
    DungeonView dungeon;
    Pan pan;
    Ooccoo oc;
    bool pickOpen = false;
    float pickT = 0;
    char stage[12] = "";
    bool wasDungeon = false;
    int absent = 0;
    // Dungeon palette, read once from the menu's archive.
    mDoDvdThd_mountArchive_c* mount = nullptr;
    std::uint32_t dmapPalette[DMAP_GROUPS] = {};
    bool paletteReady = false;
    std::uint8_t mountTries = 0;
    char names[MAP_FLOORS][16] = {};
    std::uint8_t nameTries[MAP_FLOORS] = {};
    std::uint32_t artDone = 0;
    std::uint8_t artTries[ART_COUNT] = {};
    // Raster scheduling
    RasterKey key = {};
    bool keyValid = false;
    int sinceRaster = 0, minGap = 2, retryWait = 0;
    std::uint32_t pulse[2] = {};
    float cmPerUnit = 1;  // the view a pan step moves
    unsigned lastTick = 0, pictures = 0;
    bool tickSeen = false;
    float* xz = nullptr;  // primitive scratch, XZ_POINTS points
};
State gM;

float quantize(float v, float step) { return step > 0 ? std::round(v / step) * step : v; }
std::int16_t quantizeAngle(int a) { return std::int16_t((a + 128) & ~255); }
bool inBox(float x, float y, float x0, float y0, float x1, float y1, float grace = 0) {
    return x >= x0 - grace && x < x1 + grace && y >= y0 - grace && y < y1 + grace;
}
bool validRoom(int r) { return r >= 0 && r < 64; }
bool visited(int r) { return validRoom(r) && dMapInfo_n::isVisitedRoom(r); }
bool menuOpenNow() { return dComIfGp_isPauseFlag() || dMeter2Info_getWindowStatus() != 0; }
// renderingAmap_c::getDispType, refusing up-button values the game asserts on.
int dispType(stage_stag_info_class* info) {
    if (!info) {
        return -1;
    }
    switch (dStage_stagInfo_GetUpButton(info)) {
    case 0:
    case 5: return 0;
    case 1:
    case 7: return 1;
    case 2: return 2;
    case 3: return 3;
    case 4: return 4;
    case 6: return 5;
    default: return -1;
    }
}

// ------------------------------------------------------------ Ooccoo
int ooccooItem() {
    const int item = dComIfGs_getItem(SLOT_18, false);
    return item == dItemNo_DUNGEON_EXIT_e || item == dItemNo_DUNGEON_BACK_e ? item : -1;
}
bool ooccooAvailable(const Snapshot& s) {
    return gM.oc.frames < 0 && detail::padHold == 0 && detail::slotHold == 0 && ooccooItem() >= 0 && !s.wolf &&
           s.live && !menuOpenNow() && dMeter2Info_getItemExplainWindowStatus() == 0 && !dComIfGp_event_runCheck();
}
void ooccooRelease() {
    Ooccoo& o = gM.oc;
    if (!o.released && o.slot >= 0 && detail::slotHold == std::uint8_t(1u << o.slot)) {
        detail::slotHold = 0;  // only while the hold is still ours: a tap may have taken it over
    }
    o.released = true;
}
void ooccooRestore() {
    Ooccoo& o = gM.oc;
    ooccooRelease();
    if (o.borrowed && o.slot >= 0) {
        dComIfGs_setMixItemIndex(2 + o.slot, dItemNo_NONE_e);
        dComIfGs_setSelectItemIndex(2 + o.slot, o.savedSel < INV_SLOTS ? o.savedSel : u8(dItemNo_NONE_e));
        dComIfGs_setMixItemIndex(2 + o.slot, o.savedMix);
    }
    o = Ooccoo{};
}
// One tap uses her: the press goes through slot I or II (her own two-choice
// message is the confirm step). A slot already holding her is pressed as is;
// otherwise an empty slot (II first) or II is borrowed and put back once her
// event runs (procDungeonWarpReadyInit reads the button binding first).
bool ooccooRequest(const Snapshot& s) {
    if (!ooccooAvailable(s)) {
        return false;
    }
    Ooccoo& o = gM.oc;
    o = Ooccoo{};
    for (int w = 0; w < 2 && o.slot < 0; ++w) {
        if (dComIfGs_getSelectItemIndex(2 + w) == SLOT_18) {
            o.slot = w;
        }
    }
    if (o.slot < 0) {
        const bool emptyI = dComIfGs_getSelectItemIndex(2) >= INV_SLOTS;
        const bool emptyII = dComIfGs_getSelectItemIndex(3) >= INV_SLOTS;
        o.slot = emptyII ? 1 : emptyI ? 0 : 1;
        o.borrowed = true;
        o.savedSel = dComIfGs_getSelectItemIndex(2 + o.slot);
        o.savedMix = dComIfGs_getMixItemIndex(2 + o.slot);
        dComIfGs_setMixItemIndex(2 + o.slot, dItemNo_NONE_e);
        dComIfGs_setSelectItemIndex(2 + o.slot, SLOT_18);
    }
    o.frames = 0;
    detail::padHold = 0;
    detail::slotHold = std::uint8_t(1u << o.slot);
    return true;
}
void ooccooTick(int ticks, bool stageChanged) {
    Ooccoo& o = gM.oc;
    if (o.frames < 0) {
        return;
    }
    if (stageChanged) {
        ooccooRestore();
        return;
    }
    o.frames += ticks;
    const bool event = dComIfGp_event_runCheck();
    if (!o.released &&
        (o.frames >= TAP_HOLD || menuOpenNow() || dMeter2Info_getItemExplainWindowStatus() != 0 || event)) {
        ooccooRelease();
    }
    if (o.frames >= RESTORE_MARGIN && (event || o.frames >= RESTORE_CAP)) {
        ooccooRestore();
    }
}

// ------------------------------------------------------------ warp tab
bool warpUnlocked() { return dComIfGs_isEventBit(dSv_event_flag_c::M_021); }
// Portal warping from where Link stands (the field map's own warp button).
bool warpAllowed(stage_stag_info_class* info) {
    if (!warpUnlocked() || dComIfGp_event_runCheck() || !info) {
        return false;
    }
    const u32 type = dStage_stagInfo_GetSTType(info);
    if ((type != ST_FIELD && type != ST_CASTLE_TOWN) || !dComIfGp_getLinkPlayer()) {
        return false;
    }
    daAlink_c* link = daAlink_getAlinkActorClass();
    return link && daPy_py_c::getMidnaActor() && link->checkAcceptWarp();
}
bool warpMapMode() {
    dMw_c* window = dMeter2Info_getMenuWindowClass();
    dMenu_Fmap_c* fmap = window ? window->getMenuFmap() : nullptr;
    return fmap && fmap->isWarpMapMode();
}

// ------------------------------------------------------------ art and palette
bool artWanted(int n, bool dungeon, bool warp) {
    if (n < MAP_PATTERNS) {
        return !dungeon;
    }
    return ART[n - MAP_PATTERNS].kind == MAP_PORTAL ? warp && !dungeon : dungeon;
}
// One texture per picture, copied out of its archive (the menus evict them).
void loadArt(bool dungeon, bool warp) {
    for (int n = 0; n < ART_COUNT; ++n) {
        if ((gM.artDone >> n & 1) || gM.artTries[n] >= 3 || !artWanted(n, dungeon, warp)) {
            continue;
        }
        if (n < MAP_PATTERNS) {
            const void* res = dComIfG_getObjectRes("Always", PATTERN_RES[n]);
            if (!res) {
                return;
            }
            ++gM.artTries[n];
            lower::Image image = lower::decodeTimg(res);
            if (image.valid()) {
                mapSetPattern(n, image);
                gM.artDone |= 1u << n;
            }
            lower::freeScratchImage(image);
            return;
        }
        const Art& art = ART[n - MAP_PATTERNS];
        // The Warp tab's portal glyph falls back to the dungeon map's warp icon.
        const bool fallback = art.kind == MAP_PORTAL && gM.artTries[n] >= 2;
        JKRArchive* arc = art.main2d && !fallback ? dComIfGp_getMain2DArchive() : dComIfGp_getDmapResArchive();
        if (!arc) {
            continue;  // not mounted here: later
        }
        ++gM.artTries[n];
        void* buffer = memalign(32, ART_BUFFER);
        if (!buffer) {
            return;
        }
        lower::Image image;
        if (arc->readResource(buffer, ART_BUFFER, 'TIMG', fallback ? ART[MAP_LV8_WARP].name : art.name) != 0) {
            image = lower::decodeTimg(buffer);
        }
        std::free(buffer);
        if (image.valid()) {
            setExtraIcon(ICON_EXTRA_BASE + MAP_ICON_KEY0 + art.kind, image);
            gM.artDone |= 1u << n;
        }
        return;
    }
}
bool drainMount() {
    if (!gM.mount || !gM.mount->sync()) {
        return gM.paletteReady;
    }
    if (JKRMemArchive* arc = gM.mount->getArchive()) {
        const void* dat = arc->getResource("dat/data.dat");
        if (dat && arc->getResSize(dat) >= u32(DMAP_GROUPS * 8)) {
            const auto* p = static_cast<const std::uint8_t*>(dat);
            for (int g = 0; g < DMAP_GROUPS; ++g) {
                gM.dmapPalette[g] = mapRgb5a3(std::uint16_t(p[g * 8] << 8 | p[g * 8 + 1]));
            }
            gM.paletteReady = true;
        }
        JKRUnmountArchive(arc);
    }
    gM.mount->destroy();
    gM.mount = nullptr;
    return gM.paletteReady;
}
// The dungeon map's palette: its own archive, mounted once and let go at once.
bool ensurePalette() {
    if (gM.paletteReady) {
        return true;
    }
    if (!gM.mount) {
        if (gM.mountTries >= 3) {
            for (int g = 0; g < DMAP_GROUPS; ++g) {
                gM.dmapPalette[g] = mapRgb5a3(DMAP_PALETTE[g]);
            }
            gM.paletteReady = true;
            return true;
        }
        ++gM.mountTries;
        gM.mount = mDoDvdThd_mountArchive_c::create("/res/FieldMap/res-d.arc", 2, mDoExt_getJ2dHeap());
        if (!gM.mount) {
            return false;
        }
    }
    return drainMount();
}
// The field's decoration pulse (renderingAmap_c::draw), as setAmapPaletteColor stores it.
std::uint32_t pulseColor(const std::uint8_t a[4], const std::uint8_t b[4], int period) {
    float t = 0;
    if (period > 0) {
        t = float(g_Counter.mCounter0 % unsigned(period)) / float(period);
    }
    const float s = 0.5f + 0.5f * std::sin(TAU * t - TAU * 0.5f);
    int c[4];
    for (int i = 0; i < 4; ++i) {
        c[i] = int(std::uint8_t(float(a[i]) + s * (float(b[i]) - float(a[i]))));
    }
    const int v = c[3] >= 0xE0 ? 0x8000 | (c[0] & 0xF8) << 7 | (c[1] & 0xF8) << 2 | (c[2] & 0xF8) >> 3
                               : (c[0] & 0xF0) << 4 | (c[1] & 0xF0) | (c[2] & 0xF0) >> 4 | (c[3] & 0xE0) << 7;
    return mapRgb5a3(std::uint16_t(v));
}

// ------------------------------------------------------------ names
void fetchNames(int top, int bottom) {
    if (gM.pictures % 15 != 0) {
        return;  // a lookup every half second at most
    }
    for (int f = bottom; f <= top; ++f) {
        const int i = f + 5;
        if (i < 0 || i >= MAP_FLOORS || gM.names[i][0] || !FLOOR_MSG[i] || gM.nameTries[i] >= 8) {
            continue;
        }
        ++gM.nameTries[i];
        char raw[64] = "";
        dMeter2Info_getString(FLOOR_MSG[i], TEXT_SPAN(raw, sizeof(raw)), nullptr);
        int n = 0;
        for (int k = 0; raw[k] && k < int(sizeof(raw)) && n < 15; ++k) {
            const std::uint8_t c = std::uint8_t(raw[k]);
            if (c == 0x1A) {  // message control tag: its second byte is its length
                const int len = k + 1 < int(sizeof(raw)) ? std::uint8_t(raw[k + 1]) : 0;
                k += std::max(len, 2) - 1;
                continue;
            }
            if (c >= 0x20 && c < 0x7F && !(n == 0 && c == ' ')) {
                gM.names[i][n++] = char(c);
            }
        }
        while (n > 0 && gM.names[i][n - 1] == ' ') {
            --n;
        }
        gM.names[i][n] = 0;
        return;
    }
}

// ------------------------------------------------------------ raster
// The indexed points of one primitive, from the room's (x, z) vertex array.
int gatherPoints(const BE(f32)* v, int vcount, const BE(u16)* idx, int n) {
    if (!v || !idx || n > XZ_POINTS || !gM.xz) {
        return 0;
    }
    for (int i = 0; i < n; ++i) {
        const int k = std::uint16_t(idx[i]);
        if (k >= vcount) {
            return 0;
        }
        gM.xz[2 * i] = float(v[2 * k]);
        gM.xz[2 * i + 1] = float(v[2 * k + 1]);
    }
    return n;
}
// renderingDAmap_c::isSwitch
bool groupShown(const dDrawPath_c::group_class* g, int room) {
    if (g->mSwbit == 0xFF) {
        return true;
    }
    const bool on = dComIfGs_isSwitch(g->mSwbit, room) != 0;
    return g->field_0x1 == 0 ? !on : on;
}

struct FieldFrame {
    dMap_c* map;
    int disp, stay, single, floor, f80, f84, f88, f8e, f8f;
    bool rendAll;
    float texelCm;  // world cm per map texel at this zoom (line widths)
};
// dMap_c::getColor's three tables.
const std::uint8_t* fieldColors(const FieldFrame& f, int r) {
    if (f.f8e == 2 && f.f8f >= 1 && f.f8f <= 5) {
        if (f.stay == f.f88) {
            return r == f.f88 ? COLOR_STAY : r == f.f84 ? COLOR_ON : COLOR_OFF;
        }
        return r == f.f88 ? COLOR_ON : r == f.f84 ? COLOR_STAY : COLOR_OFF;
    }
    return r == f.stay ? COLOR_STAY : visited(r) ? COLOR_ON : COLOR_OFF;
}
// One room of the field map (renderingAmap_c::rendering): its floor's groups,
// polygons under lines; the trim pass seeds the kind-2 outlines only.
void fieldPaths(const FieldFrame& f, const dDrawPath_c::room_class* room, int r, bool trim) {
    const int vcount = int(dMapRoomPositionBytes(room) / 8);
    const BE(f32)* v = room->mpFloatData;
    if (vcount <= 0 || !v) {
        return;
    }
    const std::uint8_t* colors = fieldColors(f, r);
    const std::uint8_t* widths = r == f.stay ? WIDTH_STAY : visited(r) ? WIDTH_ON : WIDTH_OFF;
    const dMap_prm_res_s* res = f.map->m_res;
    const dDrawPath_c::floor_class* fl = room->mpFloor;
    for (int i = 0; fl && i < room->mFloorNum; ++i, ++fl) {
        if (fl->mFloorNo != f.floor) {
            continue;
        }
        const dDrawPath_c::group_class* g = fl->mpGroup;
        for (int j = 0; g && j < fl->mGroupNum; ++j, ++g) {
            if (!groupShown(g, r)) {
                continue;
            }
            if (!trim) {
                const dDrawPath_c::poly_class* p = g->mpPoly;
                for (int k = 0; p && k < g->mPolyNum; ++k, ++p) {
                    const int type = p->field_0x0;
                    if ((type & 0x80) || (type & 0x3F) > 8 || p->mDataNum < 3) {
                        continue;
                    }
                    if (const int n = gatherPoints(v, vcount, p->mpData, p->mDataNum)) {
                        mapRasterStrip(gM.xz, n, colors[type & 0x3F]);
                    }
                }
            }
            const dDrawPath_c::line_class* l = g->mpLine;
            for (int k = 0; l && k < g->mLineNum; ++k, ++l) {
                const int type = l->field_0x0, kind = l->field_0x1;
                if ((type & 0x80) || l->mDataNum < 2) {
                    continue;
                }
                if (trim) {
                    if (kind == 2) {
                        if (const int n = gatherPoints(v, vcount, l->mpData, l->mDataNum)) {
                            mapRasterTrimSeed(gM.xz, n);
                        }
                    }
                    continue;
                }
                if (kind == 4) {  // decoration: two round passes (renderingDecoration)
                    const int n = gatherPoints(v, vcount, l->mpData, l->mDataNum);
                    if (n && res->field_0x1a8 > 0) {
                        mapRasterLine(gM.xz, n, float(res->field_0x1a8) / 6.0f * f.texelCm, 0xB4, true);
                    }
                    if (n && res->field_0x1a9 > 0) {
                        mapRasterLine(gM.xz, n, float(res->field_0x1a9) / 6.0f * f.texelCm, 0xB8, true);
                    }
                    continue;
                }
                const int w = kind < 5 ? widths[kind] : 0;
                if (w <= 0 || (type & 0x3F) > 8) {
                    continue;
                }
                if (const int n = gatherPoints(v, vcount, l->mpData, l->mDataNum)) {
                    mapRasterLine(gM.xz, n, float(w) / 6.0f * f.texelCm, colors[type & 0x3F], false);
                }
            }
        }
    }
}
struct DungeonFrame {
    int stay, floor;
    bool hasMap;
    float cmPerPx;
};
// One room of the dungeon floor map (renderingDmap_c): every type drawn.
void dungeonPaths(const DungeonFrame& d, const dDrawPath_c::room_class* room, int r) {
    const int vcount = int(dMapRoomPositionBytes(room) / 8);
    const BE(f32)* v = room->mpFloatData;
    if (vcount <= 0 || !v) {
        return;
    }
    const bool seen = visited(r);
    const std::uint8_t* colors = r == d.stay ? COLOR_STAY : seen ? COLOR_ON : COLOR_OFF;
    const std::uint8_t* widths = r == d.stay || seen ? DWIDTH_ON : DWIDTH_OFF;
    const dDrawPath_c::floor_class* fl = room->mpFloor;
    for (int i = 0; fl && i < room->mFloorNum; ++i, ++fl) {
        if (fl->mFloorNo != d.floor) {
            continue;
        }
        const dDrawPath_c::group_class* g = fl->mpGroup;
        for (int j = 0; g && j < fl->mGroupNum; ++j, ++g) {
            if (!groupShown(g, r)) {
                continue;
            }
            const dDrawPath_c::poly_class* p = g->mpPoly;
            for (int k = 0; p && k < g->mPolyNum; ++k, ++p) {
                const int type = p->field_0x0 & 0x3F;
                if (type > 8 || p->mDataNum < 3) {
                    continue;
                }
                if (const int n = gatherPoints(v, vcount, p->mpData, p->mDataNum)) {
                    mapRasterStrip(gM.xz, n, colors[type]);
                }
            }
            const dDrawPath_c::line_class* l = g->mpLine;
            for (int k = 0; l && k < g->mLineNum; ++k, ++l) {
                const int type = l->field_0x0 & 0x3F, kind = l->field_0x1;
                const int w = kind < 5 ? widths[kind] : 0;
                if (w <= 0 || type > 8 || l->mDataNum < 2) {
                    continue;
                }
                // One screen pixel (two raster pixels) per GX line pixel (w / 6), never under one.
                const float px = std::max(2.0f, float(w) / 3.0f);
                if (const int n = gatherPoints(v, vcount, l->mpData, l->mDataNum)) {
                    mapRasterLine(gM.xz, n, px * d.cmPerPx, colors[type], false);
                }
            }
        }
    }
}
// renderingPlusDoor_c::checkDispDoorS
bool doorShown(int p0, int p1, float y, int floor, int stay, bool rendAll, bool hasMap) {
    if (rendAll) {
        if (!hasMap && !(visited(p0) || p0 == stay) && !(visited(p1) || p1 == stay)) {
            return false;
        }
    } else if (p0 != stay && p1 != stay) {
        return false;
    }
    return floor == dMapInfo_c::calcFloorNo(y, true, p0) || floor == dMapInfo_c::calcFloorNo(y, true, p1);
}
// drawDoor1/drawDoor2: a 600 cm square of pattern 0 per door, turned with it.
void rasterDoors(int floor, int stay, bool rendAll, bool hasMap) {
    const int stayNo = dComIfGp_roomControl_getStayNo();
    for (int pass = 0; pass < 2; ++pass) {
        const dStage_KeepDoorInfo* info = pass == 0 ? dStage_GetKeepDoorInfo() : dStage_GetRoomKeepDoorInfo();
        if (!info) {
            continue;
        }
        const int count = std::clamp(info->mNum, 0, 0x40);
        for (int i = 0; i < count; ++i) {
            const stage_tgsc_data_class& door = info->mDrTgData[i];
            const u32 prm = door.base.parameters;
            const int p0 = (prm >> 13) & 0x3F, p1 = (prm >> 19) & 0x3F;
            const float y = door.base.position.y;
            if (!doorShown(p0, p1, y, floor, stay, rendAll, hasMap)) {
                continue;
            }
            BE(Vec) pos;
            pos.x = float(door.base.position.x);
            pos.y = y;
            pos.z = float(door.base.position.z);
            if (pass == 0) {
                dMapInfo_n::correctionOriginPos(s8(p0), &pos);
            }
            const float angle = float(s16(door.base.angle.y)) * TAU / 65536.0f;
            mapRasterPattern(float(pos.x), float(pos.z), 300.0f, angle, 0,
                             p0 == stayNo || p1 == stayNo ? DOOR_STAY : DOOR_OTHER);
        }
    }
}
std::uint32_t doorsHash() {
    std::uint32_t h = 2166136261u;
    for (int pass = 0; pass < 2; ++pass) {
        const dStage_KeepDoorInfo* info = pass == 0 ? dStage_GetKeepDoorInfo() : dStage_GetRoomKeepDoorInfo();
        if (!info) {
            continue;
        }
        const int count = std::clamp(info->mNum, 0, 0x40);
        h = (h ^ std::uint32_t(count)) * 16777619u;
        for (int i = 0; i < count; ++i) {
            h = (h ^ std::uint32_t(info->mDrTgData[i].base.parameters)) * 16777619u;
        }
    }
    return h;
}
void roomBits(std::uint32_t out[4]) {
    for (int layer = 0; layer < 2; ++layer) {
        for (int r = 0; r < 64; ++r) {
            if (dMpath_c::getRoomPointer(layer, r)) {
                out[layer * 2 + (r >> 5)] |= 1u << (r & 31);
            }
        }
    }
}
bool keyMoved(const RasterKey& a, const RasterKey& b) {
    if (std::memcmp(&a.floor, &b.floor, sizeof(RasterKey) - offsetof(RasterKey, floor)) != 0) {
        return true;
    }
    if (std::fabs(a.cmPerPx - b.cmPerPx) > b.cmPerPx * 1e-4f || std::fabs(a.texelCm - b.texelCm) > b.texelCm * 1e-4f) {
        return true;
    }
    return std::fabs(a.cx - b.cx) >= b.cmPerPx || std::fabs(a.cz - b.cz) >= b.cmPerPx;
}
// A new picture when the view or the map state moved, at most every few
// pictures (spaced by what the last one cost), and every RASTER_REFRESH anyway.
template <class Draw>
void raster(const RasterKey& key, Draw&& draw) {
    ++gM.sinceRaster;
    if (gM.retryWait > 0) {
        --gM.retryWait;
        return;
    }
    const bool structural = !gM.keyValid || key.mode != gM.key.mode || key.floor != gM.key.floor;
    const bool due = structural || gM.sinceRaster >= RASTER_REFRESH ||
                     (gM.sinceRaster >= gM.minGap && keyMoved(key, gM.key));
    if (!due) {
        return;
    }
    if (!gM.xz) {
        gM.xz = static_cast<float*>(std::malloc(sizeof(float) * 2 * XZ_POINTS));
    }
    const u64 t0 = svcGetSystemTick();
    if (!gM.xz || !draw()) {
        gM.retryWait = 30;  // out of heap: try again in a second
        return;
    }
    const float ms = float(svcGetSystemTick() - t0) / float(SYSCLOCK_ARM11 / 1000.0);
    gM.minGap = std::clamp(int(std::ceil(ms / 0.7f)), 2, 12);
    gM.key = key;
    gM.keyValid = true;
    gM.sinceRaster = 0;
}
void dropRaster() {
    mapRasterDrop();
    gM.keyValid = false;
}

// ------------------------------------------------------------ field map
bool fieldReady(const dMap_c* map) {
    return map && dMpath_c::isExistMapPathData() && dMpath_c::mLayerList && validRoom(map->mStayRoomNo) &&
           map->field_0x8d && map->field_0x58 > 0 && map->mTexSizeX > 0 && map->m_res;
}
template <class Fn>
void forEachFieldRoom(const FieldFrame& f, Fn&& fn) {
    for (int layer = 0; layer < 2; ++layer) {
        if (f.rendAll) {
            for (int r = 0; r < 64; ++r) {
                const dDrawPath_c::room_class* room = dMpath_c::getRoomPointer(layer, r);
                if (room && f.map->isDrawRoom(r, f.stay)) {
                    fn(room, r);
                }
            }
        } else if (validRoom(f.single)) {
            if (const dDrawPath_c::room_class* room = dMpath_c::getRoomPointer(layer, f.single)) {
                fn(room, f.single);
            }
        }
    }
}
bool rasterField(const FieldFrame& f, const RasterKey& key) {
    if (!mapRasterBegin(key.cx, key.cz, key.cmPerPx, BACK_INDEX, mapRasterTag(false, 0))) {
        return false;
    }
    const dMap_prm_res_s* res = f.map->m_res;
    // The soft dark outline under the paths (isDrawOutSideTrim): up to four
    // passes along the kind-2 outlines, wide and faint to narrow and dark.
    const bool trimDisp = f.disp == 0 || f.disp == 2 || f.disp == 3 || f.disp == 4 || f.disp == 5;
    const int passes = trimDisp ? std::min<int>(4, s16(res->field_0x1ae)) : 0;
    if (passes > 0) {
        forEachFieldRoom(f, [&](const dDrawPath_c::room_class* room, int r) { fieldPaths(f, room, r, true); });
        const int base[4] = {s16(res->field_0x1b0), s16(res->field_0x1b2), s16(res->field_0x1b4),
                             s16(res->field_0x1b6)};
        float half[4];
        std::uint8_t index[4];
        for (int b = 0; b < passes; ++b) {
            const int w = base[b] > 0 ? std::min(255, base[b] + 6) : 0;
            half[b] = float(w) / 12.0f * f.texelCm;
            index[b] = std::uint8_t(0xBC + 4 * b);
        }
        mapRasterTrimResolve(half, index, passes);
    }
    forEachFieldRoom(f, [&](const dDrawPath_c::room_class* room, int r) { fieldPaths(f, room, r, false); });
    if (f.disp == 1 || f.disp == 2) {
        rasterDoors(f.floor, f.stay, f.rendAll, false);
    }
    mapRasterEnd();
    return true;
}
void addFieldIcons(const FieldFrame& f, MapSnapshot& n, const FieldIcon* list, int count) {
    for (int i = 0; i < count; ++i) {
        const FieldIcon& spec = list[i];
        const int num = dTres_c::getTypeGroupNumber(spec.group);
        const float half = float(ICON_TEXELS[spec.group]) * n.texelUnits * 0.5f;
        dTres_c::typeGroupData_c* data = dTres_c::getFirstData(spec.group);
        for (int j = 0; j < num && data && n.iconCount < MAP_ICONS; ++j, data = dTres_c::getNextData(data)) {
            const BE(Vec)* pos = data->getPos();
            const float x = pos->x, z = pos->z;
            if (std::fabs(x - n.viewX) / n.cmPerUnit > SQ * 0.5f + half ||
                std::fabs(z - n.viewZ) / n.cmPerUnit > SQ * 0.5f + half) {
                continue;
            }
            if (!f.map->isDrawIconSingle(data->getConstDataPointer(), f.stay, f.floor, f.rendAll, true, pos)) {
                continue;
            }
            MapIcon& ic = n.icons[n.iconCount++];
            ic.x = x;
            ic.z = z;
            ic.kind = std::uint8_t(MAP_PATTERN + spec.pattern);
            ic.size = ICON_TEXELS[spec.group];
            ic.color = spec.group == 0 && data->getRoomNo() != f.stay ? 128 : spec.color;
        }
    }
}
void readField(MapSnapshot& n, dMap_c* map, stage_stag_info_class* info, int disp, bool hudUp) {
    n.dungeon = false;
    if (disp < 0 || !info || !fieldReady(map)) {
        if (hudUp) {
            gM.absent = std::min(gM.absent + 1, NO_MAP_GRACE);  // a load does not count
        }
        n.mode = gM.absent < NO_MAP_GRACE ? MapMode::loading : MapMode::none;
        gM.keyValid = false;
        return;
    }
    gM.absent = 0;
    n.mode = MapMode::field;
    FieldView& v = gM.field;
    if (v.glide) {
        v.zoom += (1 - v.zoom) * RATE_FAST;
        v.offX *= DECAY_FAST;
        v.offZ *= DECAY_FAST;
        if (std::fabs(v.offX) < 0.5f && std::fabs(v.offZ) < 0.5f && std::fabs(v.zoom - 1) < 0.01f) {
            v = FieldView{};
        }
    }
    const float texSize = map->mTexSizeX, cmPerTexel = map->field_0x58;
    const float cmPerUnit = texSize * cmPerTexel / v.zoom / SQ;
    const float baseX = map->mCenterX, baseZ = map->mCenterZ;
    v.offX = std::clamp(v.offX, std::min(0.0f, dMpath_c::getMinX() - baseX), std::max(0.0f, dMpath_c::getMaxX() - baseX));
    v.offZ = std::clamp(v.offZ, std::min(0.0f, dMpath_c::getMinZ() - baseZ), std::max(0.0f, dMpath_c::getMaxZ() - baseZ));
    const float cx = baseX + v.offX, cz = baseZ + v.offZ;
    FieldFrame f;
    f.map = map;
    f.disp = disp;
    f.stay = map->mStayRoomNo;
    f.f80 = map->field_0x80;
    f.f84 = map->field_0x84;
    f.f88 = map->field_0x88;
    f.f8e = map->field_0x8e;
    f.f8f = map->field_0x8f;
    f.single = f.f8e == 2 && f.f8f <= 6 ? f.f80 : f.stay;  // dMap_c::getRoomNoSingle, uncached
    f.floor = dMapInfo_c::getNowStayFloorNoDecisionFlg() ? dMapInfo_c::getNowStayFloorNo() : 0;
    f.rendAll = map->isRendAllRoom();
    f.texelCm = cmPerTexel * std::max(1.0f, v.zoom) / v.zoom;  // zoomed in, lines keep their world width
    gM.cmPerUnit = cmPerUnit;
    n.zoom = v.zoom;
    n.cmPerUnit = cmPerUnit;
    n.texelUnits = SQ * std::max(1.0f, v.zoom) / texSize;
    n.cursorScale = std::max(float(map->m_res->cursor_size) / 640.0f * 0.72f * cmPerTexel / cmPerUnit, 9.0f / 400.0f);
    n.viewX = quantize(cx, cmPerUnit * 0.5f);
    n.viewZ = quantize(cz, cmPerUnit * 0.5f);
    // Palette: the live minimap resource, the decoration pulse every fourth picture.
    const dMap_prm_res_s* res = map->m_res;
    for (int g = 0; g < 51; ++g) {
        n.palette[g] = mapRgb5a3(std::uint16_t(res->palette_data[g].field_0x0.color));
    }
    if (mapRasterUsed(0xB4) || mapRasterUsed(0xB8)) {
        if (gM.pictures % 4 == 0 || !gM.pulse[0]) {
            const std::uint8_t a0[4] = {res->field_0x198, res->field_0x199, res->field_0x19a, res->field_0x19b};
            const std::uint8_t b0[4] = {res->field_0x19c, res->field_0x19d, res->field_0x19e, res->field_0x19f};
            const std::uint8_t a1[4] = {res->field_0x1a0, res->field_0x1a1, res->field_0x1a2, res->field_0x1a3};
            const std::uint8_t b1[4] = {res->field_0x1a4, res->field_0x1a5, res->field_0x1a6, res->field_0x1a7};
            gM.pulse[0] = pulseColor(a0, b0, s16(res->field_0x1aa));
            gM.pulse[1] = pulseColor(a1, b1, s16(res->field_0x1ac));
        }
        n.palette[0x2D] = gM.pulse[0];
        n.palette[0x2E] = gM.pulse[1];
    }
    // Cursors (afterDrawPath): restart under the markers, Link between them.
    if (daPy_getPlayerActorClass()) {
        const Vec p = dMapInfo_n::getMapPlayerPos();
        n.link = true;
        n.linkX = quantize(p.x, cmPerUnit * 0.5f);
        n.linkZ = quantize(p.z, cmPerUnit * 0.5f);
        n.linkAngle = quantizeAngle(dMapInfo_n::getMapPlayerAngleY());
    }
    const int restartRoom = dComIfGs_getRestartRoomNo();
    if (validRoom(restartRoom)) {
        const Vec p = dMapInfo_n::getMapRestartPos();
        if (dMapInfo_c::calcFloorNo(p.y, true, restartRoom) == f.floor) {
            n.restart = true;
            n.restartX = p.x;
            n.restartZ = p.z;
            n.restartAngle = quantizeAngle(dMapInfo_n::getMapRestartAngleY());
            n.restartColor = f.stay == restartRoom ? 0x7C : 0x80;
        }
    }
    addFieldIcons(f, n, ICONS_BEFORE, int(sizeof(ICONS_BEFORE) / sizeof(ICONS_BEFORE[0])));
    n.iconsBeforeLink = n.iconCount;
    addFieldIcons(f, n, ICONS_AFTER, int(sizeof(ICONS_AFTER) / sizeof(ICONS_AFTER[0])));
    RasterKey key = {};
    key.cx = cx;
    key.cz = cz;
    key.cmPerPx = cmPerUnit * SQ / float(MAP_RASTER);
    key.texelCm = f.texelCm;
    key.floor = f.floor;
    key.stay = f.stay;
    key.single = f.single;
    key.f80 = f.f80;
    key.f84 = f.f84;
    key.f88 = f.f88;
    key.visitedGen = dSv_visitedRoomGeneration();
    roomBits(key.rooms);
    key.doors = f.disp == 1 || f.disp == 2 ? doorsHash() : 0;
    key.mode = 1;
    key.f8e = std::uint8_t(f.f8e);
    key.f8f = std::uint8_t(f.f8f);
    key.rendAll = f.rendAll;
    key.disp = std::uint8_t(disp);
    raster(key, [&] { return rasterField(f, key); });
    n.viewMoved = std::fabs(v.zoom - 1) > 0.01f || v.offX != 0 || v.offZ != 0;
    n.canZoomIn = v.zoom < FIELD_ZOOM_MAX - 1e-3f;
    n.canZoomOut = v.zoom > FIELD_ZOOM_MIN + 1e-3f;
}

// ------------------------------------------------------------ dungeon map
// Stay-room fit zoom: room span x 1.6 in the dungeon window (0 when unknown).
float roomFitZoom(int stay, float size) {
    f32 x0 = 0, z0 = 0, x1 = 0, z1 = 0;
    dMapInfo_n::getRoomMinMaxXZ(stay, &x0, &z0, &x1, &z1);
    const float span = std::max(std::fabs(x1 - x0), std::fabs(z1 - z0)) * 1.6f;
    return span > 0 ? std::clamp(size / (DMAP_FIT * span), 1.0f, DUNGEON_ZOOM_MAX) : 0.0f;
}
bool dungeonIconShown(const dTres_c::data_s* d, int floor, int stay, bool hasMap, bool compass) {
    const int room = d->mRoomNo;
    const bool here = dMapInfo_c::calcFloorNo(d->mPos.y, true, room) == floor;
    const bool roomShown = hasMap || room == stay || visited(room);
    const bool cp = compass && here;
    const bool closed = d->mNo == 0xFF || !dComIfGs_isTbox(d->mNo);
    const bool switched = d->mSwBit == 0xFF || dComIfGs_isSwitch(d->mSwBit, room);
    // renderingDmap_c::isDrawIconSingle2
    switch (dTres_c::getTypeToTypeGroupNo(d->mType)) {
    case 0: return cp && d->mNo != 0xFF && !dComIfGs_isTbox(d->mNo);
    case 2: return cp && !dComIfGs_isTbox(d->mNo);
    case 1:
    case 8: return here && roomShown;
    case 5: return closed && switched && here;
    case 3: return cp && switched && !dComIfGs_isStageBossEnemy();
    case 9:
    case 12: return cp && closed;
    case 11: return cp;
    case 15: return cp && (d->mNo == 0xFF || dComIfGs_isTbox(d->mNo));
    case 16: return !dComIfGs_isStageBossEnemy() && cp && closed;
    default: return false;
    }
}
bool rasterDungeon(const DungeonFrame& d, const RasterKey& key) {
    if (!mapRasterBegin(key.cx, key.cz, key.cmPerPx, BACK_INDEX, mapRasterTag(true, d.floor))) {
        return false;
    }
    for (int layer = 0; layer < 2; ++layer) {
        for (int r = 0; r < 64; ++r) {
            const dDrawPath_c::room_class* room = dMpath_c::getRoomPointer(layer, r);
            if (room && (d.hasMap || r == d.stay || visited(r))) {
                dungeonPaths(d, room, r);
            }
        }
    }
    rasterDoors(d.floor, d.stay, true, d.hasMap);
    mapRasterEnd();
    return true;
}
void readDungeon(const Snapshot& s, MapSnapshot& n) {
    n.dungeon = true;
    s8 top = 0, bottom = 0;
    dMpath_c::getTopBottomFloorNo(&top, &bottom);
    if (top < bottom) {
        top = bottom;
    }
    const bool known = dMapInfo_c::getNowStayFloorNoDecisionFlg() != 0;
    const int linkFloor = known ? dMapInfo_c::getNowStayFloorNo() : MAP_NO_FLOOR;
    DungeonView& d = gM.dungeon;
    const int floor = std::clamp(d.floorSel != FOLLOW ? d.floorSel : known ? linkFloor : int(bottom), int(bottom), int(top));
    n.topFloor = top;
    n.bottomFloor = bottom;
    n.floor = std::int8_t(floor);
    n.linkFloor = std::int8_t(linkFloor);
    int bossFloor = 0;
    n.bossFloor = dTres_c::getBossIconFloorNo(&bossFloor) ? std::int8_t(bossFloor) : std::int8_t(MAP_NO_FLOOR);
    fetchNames(top, bottom);
    std::memcpy(n.floorName, gM.names, sizeof(n.floorName));
    const int stay = dComIfGp_roomControl_getStayNo();
    const bool hasMap = dMapInfo_n::chkGetMap();
    // Floors with something to show: all with the map, else the visited ones.
    if (hasMap) {
        n.floorAvail = 0x1FFF;
    } else {
        for (int layer = 0; layer < 2; ++layer) {
            for (int r = 0; r < 64; ++r) {
                const dDrawPath_c::room_class* room = dMpath_c::getRoomPointer(layer, r);
                if (!room || (r != stay && !visited(r))) {
                    continue;
                }
                const dDrawPath_c::floor_class* fl = room->mpFloor;
                for (int i = 0; fl && i < room->mFloorNum; ++i, ++fl) {
                    const int bit = fl->mFloorNo + 5;
                    if (bit >= 0 && bit < MAP_FLOORS) {
                        n.floorAvail = std::uint16_t(n.floorAvail | 1u << bit);
                    }
                }
            }
        }
    }
    // Floor change: a quick fade through dark instead of a hard swap.
    if (floor != d.shown) {
        if (d.shown != MAP_NO_FLOOR) {
            d.fade = 1;
        }
        d.shown = floor;
    }
    if (d.fade > 0) {
        d.fade *= DECAY_SOFT;
        if (d.fade < ZERO) {
            d.fade = 0;
        }
    }
    n.fade = d.fade;
    if (s.winStatus == 5) {
        n.mode = MapMode::onMain;  // the game's own dungeon map is up
        return;
    }
    const float sizeX = dMpath_c::getSizeX(), sizeZ = dMpath_c::getSizeZ(), size = std::max(sizeX, sizeZ);
    if (!ensurePalette() || !(size > 0)) {
        n.mode = MapMode::loadingFloor;
        return;
    }
    n.mode = MapMode::dungeon;
    const bool stayValid = validRoom(stay) && dStage_roomControl_c::getFileList2(stay);
    if (d.resetReq) {
        d.resetReq = false;
        d.follow = true;
        if (stayValid) {
            const float fit = roomFitZoom(stay, size);
            if (fit > 0) {
                d.zoom = fit;
            }
        }
    }
    d.zoom = std::clamp(d.zoom, 1.0f, DUNGEON_ZOOM_MAX);
    const float baseX = dMpath_c::getCenterX(), baseZ = dMpath_c::getCenterZ();
    const float unitNow = size / (DMAP_TEX * DMAP_FIT) / d.zoom * DMAP_TEX / SQ;
    // Room follow: glide to the stay room on Link's floor, to the floor overview elsewhere.
    if (d.follow) {
        float tx = baseX, tz = baseZ, tzoom = 1;
        if ((!known || floor == linkFloor) && stayValid) {
            dMapInfo_n::getRoomCenter(stay, &tx, &tz);
            const float fit = roomFitZoom(stay, size);
            tzoom = fit > 0 ? fit : d.zoom;
        }
        const float ox = tx - baseX, oz = tz - baseZ;
        d.zoom += (tzoom - d.zoom) * GLIDE;
        d.offX += (ox - d.offX) * GLIDE;
        d.offZ += (oz - d.offZ) * GLIDE;
        if (std::fabs(tzoom - d.zoom) < 0.002f) {
            d.zoom = tzoom;
        }
        if (std::fabs(ox - d.offX) < unitNow * 0.25f && std::fabs(oz - d.offZ) < unitNow * 0.25f) {
            d.offX = ox;
            d.offZ = oz;
        }
    }
    // Keep the window on the dungeon: at zoom 1 it shows the whole floor.
    const float span = size / (DMAP_FIT * d.zoom);
    const float maxX = sizeX > span ? (sizeX - span) * 0.5f : 0.0f, maxZ = sizeZ > span ? (sizeZ - span) * 0.5f : 0.0f;
    d.offX = std::clamp(d.offX, -maxX, maxX);
    d.offZ = std::clamp(d.offZ, -maxZ, maxZ);
    const float cmPerUnit = size / (DMAP_TEX * DMAP_FIT) / d.zoom * DMAP_TEX / SQ;
    const float cx = baseX + d.offX, cz = baseZ + d.offZ;
    gM.cmPerUnit = cmPerUnit;
    n.zoom = d.zoom;
    n.cmPerUnit = cmPerUnit;
    n.viewX = quantize(cx, cmPerUnit * 0.5f);
    n.viewZ = quantize(cz, cmPerUnit * 0.5f);
    for (int g = 0; g < DMAP_GROUPS; ++g) {
        n.palette[g] = gM.dmapPalette[g];
    }
    // Link on every floor: solid on his own, hollow on the others.
    if (known && validRoom(stay) && daPy_getPlayerActorClass()) {
        const Vec p = dMapInfo_n::getMapPlayerPos();
        n.link = true;
        n.linkHere = linkFloor == floor;
        n.linkX = quantize(p.x, cmPerUnit * 0.5f);
        n.linkZ = quantize(p.z, cmPerUnit * 0.5f);
        n.linkAngle = quantizeAngle(dMapInfo_n::getMapPlayerAngleY());
    }
    const bool compass = dMapInfo_n::chkGetCompass();
    for (const DungeonIcon& spec : DUNGEON_ICONS) {
        const int num = dTres_c::getTypeGroupNumber(spec.group);
        dTres_c::typeGroupData_c* data = dTres_c::getFirstData(spec.group);
        for (int j = 0; j < num && data && n.iconCount < MAP_ICONS - 1; ++j, data = dTres_c::getNextData(data)) {
            if (!dungeonIconShown(data->getConstDataPointer(), floor, stay, hasMap, compass)) {
                continue;
            }
            const BE(Vec)* pos = data->getPos();
            MapIcon& ic = n.icons[n.iconCount++];
            ic.x = pos->x;
            ic.z = pos->z;
            ic.kind = spec.kind;
            if (spec.firstOnly) {
                break;
            }
        }
    }
    const int restartRoom = dComIfGs_getRestartRoomNo();
    if (validRoom(restartRoom)) {
        const Vec p = dMapInfo_n::getMapRestartPos();
        if (dMapInfo_c::calcNowStayFloorNo(p.y, true) == floor) {
            MapIcon& ic = n.icons[n.iconCount++];
            ic.x = p.x;
            ic.z = p.z;
            ic.rot = dMapInfo_n::getMapRestartAngleY();
            ic.kind = MAP_RESTART;
        }
    }
    DungeonFrame df;
    df.stay = stay;
    df.floor = floor;
    df.hasMap = hasMap;
    df.cmPerPx = cmPerUnit * SQ / float(MAP_RASTER);
    RasterKey key = {};
    key.cx = cx;
    key.cz = cz;
    key.cmPerPx = df.cmPerPx;
    key.floor = floor;
    key.stay = stay;
    key.single = stay;
    key.visitedGen = dSv_visitedRoomGeneration();
    roomBits(key.rooms);
    key.doors = doorsHash();
    key.mode = 2;
    key.hasMap = hasMap;
    raster(key, [&] { return rasterDungeon(df, key); });
    n.viewMoved = !d.follow || d.floorSel != FOLLOW;
    n.canZoomIn = d.zoom < DUNGEON_ZOOM_MAX - 1e-3f;
    n.canZoomOut = d.zoom > 1.0f + 1e-3f;
}

// ------------------------------------------------------------ frame
bool stageChanged() {
    const char* stage = dComIfGp_getStartStageName();
    if (!stage || std::strncmp(stage, gM.stage, sizeof(gM.stage) - 1) == 0) {
        return false;
    }
    std::strncpy(gM.stage, stage, sizeof(gM.stage) - 1);
    gM.stage[sizeof(gM.stage) - 1] = 0;
    gM.dungeon = DungeonView{};
    gM.field.offX = gM.field.offZ = 0;
    gM.field.glide = false;
    gM.pickOpen = false;
    gM.pickT = 0;
    gM.pan = Pan{};
    gM.absent = 0;
    std::memset(gM.names, 0, sizeof(gM.names));
    std::memset(gM.nameTries, 0, sizeof(gM.nameTries));
    dropRaster();
    return true;
}
float sqX(const MapSnapshot& m) { return m.dungeon ? SQ_X_DUNGEON : SQ_X_FIELD; }
void zoomStep(const MapSnapshot& m, bool in) {
    const float step = in ? 1.25f : 0.75f;  // a pinch step of 250 milli
    float* zoom = m.dungeon ? &gM.dungeon.zoom : &gM.field.zoom;
    const float lo = m.dungeon ? 1.0f : FIELD_ZOOM_MIN, hi = m.dungeon ? DUNGEON_ZOOM_MAX : FIELD_ZOOM_MAX;
    const float z = std::clamp(*zoom * step, lo, hi);
    if (std::fabs(z - *zoom) < 1e-4f) {
        companionSound(Z2SE_SYS_ERROR);
        return;
    }
    *zoom = z;
    if (m.dungeon) {
        gM.dungeon.follow = false;
    } else {
        gM.field.glide = false;
    }
    companionSound(Z2SE_SY_CURSOR_ITEM);
}
}  // namespace

void readMap(Snapshot& s) {
    ++gM.pictures;
    mapRasterFlush();
    const unsigned tick = &duskNativeLogicTick ? duskNativeLogicTick : gM.pictures;
    const int ticks = gM.tickSeen ? std::clamp(int(tick - gM.lastTick), 0, 30) : 0;
    gM.tickSeen = true;
    gM.lastTick = tick;
    const bool changed = stageChanged();
    ooccooTick(ticks, changed);
    if (gM.mount) {
        drainMount();  // never leave a mount in flight
    }
    const bool visible = s.ui.page == Page::map || (s.ui.prevPage == Page::map && s.ui.pageT < DONE);
    if (!visible) {
        return;
    }
    stage_stag_info_class* info = dComIfGp_getStageStagInfo();
    dMeterMap_c* meter = dMeter2Info_getMeterMapClass();
    dMap_c* map = meter ? meter->getDMap() : nullptr;
    const int disp = dispType(info);
    const bool dungeon = map && disp == 1 && dMpath_c::isExistMapPathData() && dMpath_c::mLayerList;
    if (dungeon != gM.wasDungeon) {
        if (dungeon) {
            gM.field = FieldView{};  // the floor map replaces the field view here
        }
        gM.pickOpen = false;
        gM.pan = Pan{};
        dropRaster();
    }
    gM.wasDungeon = dungeon;
    MapSnapshot n;
    n.warpUnlocked = warpUnlocked();
    n.warpClickable = n.warpUnlocked && (s.winStatus == 4 || (warpAllowed(info) && !s.menuOpen));
    n.portalsShown = s.winStatus == 4 && warpMapMode();
    const int oc = ooccooItem();
    n.ooccoo = ooccooAvailable(s);
    n.ooccooJr = oc == dItemNo_DUNGEON_BACK_e;
    if (n.ooccoo) {
        companionWantIcon(oc);
    }
    loadArt(dungeon, n.warpUnlocked);
    if (dungeon) {
        readDungeon(s, n);
    } else {
        readField(n, map, info, disp, meter && info);
    }
    // Floor picker: open only over a drawn floor map with floors to pick.
    if (!n.dungeon || n.mode != MapMode::dungeon || floorCount(n.topFloor, n.bottomFloor) <= 1) {
        gM.pickOpen = false;
    }
    if (gM.pickOpen) {
        gM.pickT += (1 - gM.pickT) * RATE_FAST;
        if (gM.pickT > DONE) {
            gM.pickT = 1;
        }
    } else if (gM.pickT > 0) {
        gM.pickT *= DECAY_FAST;
        if (gM.pickT < ZERO) {
            gM.pickT = 0;
        }
    }
    n.pickOpen = gM.pickOpen;
    n.pickT = gM.pickT;
    n.raster = mapRasterSerial();
    s.map = n;
}

bool mapModalTouch(Snapshot& s, float x, float y) {
    if (!gM.pickOpen) {
        return gM.pickT > 0;  // closing: let it finish
    }
    const MapSnapshot& m = s.map;
    const int count = floorCount(m.topFloor, m.bottomFloor);
    int sel = 0;
    for (int i = 0; i < count; ++i) {
        if (m.topFloor - i == m.floor) {
            sel = i;
        }
    }
    const float top = listTop(count, sel);
    gM.pickOpen = false;
    for (int i = count - 1; i >= 0; --i) {
        const int floor = m.topFloor - i;
        const float ry = rowY(top, i, gM.pickT);
        const int bit = floor + 5;
        const bool has = bit >= 0 && bit < MAP_FLOORS && (m.floorAvail >> bit & 1) != 0;
        if (!inBox(x, y, ROW_X0, ry, ROW_X1, ry + ROW_H) || (!has && floor != m.floor)) {
            continue;
        }
        gM.dungeon.floorSel = floor;
        companionSound(Z2SE_SY_CURSOR_OK);
        return true;
    }
    companionSound(Z2SE_SY_CURSOR_CANCEL);
    return true;
}

bool mapTouchDown(Snapshot& s, float x, float y) {
    const MapSnapshot& m = s.map;
    if (s.ui.pageT < 1) {
        return false;
    }
    if (m.ooccoo && inBox(x, y, OOCCOO_X0, BTN_Y0, OOCCOO_X1, BTN_Y1, 3)) {
        if (!ooccooRequest(s)) {
            companionSound(Z2SE_SYS_ERROR);
        }
        return true;
    }
    if (m.mode != MapMode::field && m.mode != MapMode::dungeon) {
        return false;
    }
    if (inBox(x, y, ZOOM_OUT_X0, BTN_Y0, ZOOM_OUT_X1, BTN_Y1, 2)) {
        zoomStep(m, false);
        return true;
    }
    if (inBox(x, y, ZOOM_IN_X0, BTN_Y0, ZOOM_IN_X1, BTN_Y1, 2)) {
        zoomStep(m, true);
        return true;
    }
    if (inBox(x, y, RESET_X0, BTN_Y0, RESET_X1, BTN_Y1, 3)) {
        if (m.dungeon) {
            gM.dungeon.resetReq = true;
            gM.dungeon.follow = true;
            gM.dungeon.floorSel = FOLLOW;
        } else {
            gM.field.glide = true;
        }
        companionSound(Z2SE_SY_CURSOR_OK);
        return true;
    }
    if (inBox(x, y, sqX(m), SQ_Y, sqX(m) + SQ, SQ_Y + SQ)) {
        gM.pan = Pan{true, false, x, y, x, y};
        return true;
    }
    return false;
}

// Drags pan the map with the finger once past a small slop.
void mapTouchMove(Snapshot& s, float x, float y) {
    Pan& p = gM.pan;
    if (!p.active) {
        return;
    }
    if (!p.armed) {
        const float dx = x - p.startX, dy = y - p.startY;
        if (dx * dx + dy * dy <= PAN_SLOP * PAN_SLOP) {
            return;
        }
        p.armed = true;
        gM.field.glide = false;
    }
    const float dx = (x - p.lastX) * gM.cmPerUnit, dz = (y - p.lastY) * gM.cmPerUnit;
    p.lastX = x;
    p.lastY = y;
    if (s.map.dungeon) {
        gM.dungeon.follow = false;
        gM.dungeon.offX -= dx;
        gM.dungeon.offZ -= dz;
    } else {
        gM.field.offX -= dx;
        gM.field.offZ -= dz;
    }
}

void mapTouchUp(Snapshot&, float, float) { gM.pan = Pan{}; }

void mapContextTap(Snapshot& s) {
    const MapSnapshot& m = s.map;
    if (m.dungeon) {
        if (m.mode == MapMode::dungeon && floorCount(m.topFloor, m.bottomFloor) > 1) {
            gM.pickOpen = !gM.pickOpen;
            companionSound(Z2SE_SY_CURSOR_OK);
        } else {
            companionSound(Z2SE_SYS_ERROR);
        }
        return;
    }
    if (!warpUnlocked()) {
        companionSound(Z2SE_SYS_ERROR);
        return;
    }
    if (dMeter2Info_getWindowStatus() == 4) {
        detail::warpToggleReq = true;  // the field map is open: its portal view
        companionSound(Z2SE_SY_CURSOR_OK);
    } else if (!menuOpenNow() && warpAllowed(dComIfGp_getStageStagInfo())) {
        detail::warpReq = true;
        companionSound(Z2SE_WARP_MAP_ON);
    } else {
        companionMessage("Can't warp from here", MESSAGE_FRAMES, true);
        companionSound(Z2SE_SYS_ERROR);
    }
}

void mapPageChanged(Snapshot& s) {
    gM.pickOpen = false;
    gM.pickT = 0;
    gM.pan = Pan{};
    s.map.pickOpen = false;
    s.map.pickT = 0;
}

int mapBorrowedSlot() { return gM.oc.frames >= 0 && gM.oc.borrowed ? gM.oc.slot : -1; }
int mapBorrowedSelectIndex() { return mapBorrowedSlot() >= 0 ? gM.oc.savedSel : -1; }

}  // namespace dusk::companion
