#pragma once
#include <cstdint>

// MAP page state carried in the Snapshot (plain data, memcmp-compared each frame:
// no pointers that change every frame, no padding garbage). The map picture
// itself (a palette-index raster) lives in companion_map.cpp behind its own lock;
// the snapshot only names its serial.
namespace dusk::companion {

enum class MapMode : std::uint8_t {
    loading,       // field map not there yet ("Loading map...")
    none,          // the stage has no map ("No map for this area")
    field,         // overworld / town map
    dungeon,       // dungeon floor map
    onMain,        // the game's dungeon map is open on the top screen
    loadingFloor,  // dungeon palette still loading
};

// Map icons. Image kinds use the extra icon key ICON_EXTRA_BASE + MAP_ICON_KEY0 + kind
// (decoded once by the game side); pattern kinds are the game's own 4-level
// field markers (MAP_PATTERN + texture 0..6), coloured from the palette.
enum MapIconKind : std::uint8_t {
    MAP_ENTRANCE,
    MAP_LV8_WARP,
    MAP_BOSS,
    MAP_CHEST,
    MAP_DESTINATION,
    MAP_LIGHT_DROP,
    MAP_LIGHT_BALL,
    MAP_CANNON_BALL,
    MAP_KEY,
    MAP_MONKEY,
    MAP_COPY_STATUE,
    MAP_OOCCOO,
    MAP_RESTART,    // dungeon restart point
    MAP_LINK,       // dungeon Link arrow
    MAP_PORTAL,     // Warp tab glyph
    MAP_BOSS_MARK,  // floor list boss marker
    MAP_IMAGE_KINDS,
    MAP_PATTERN = 32,
};
constexpr int MAP_ICON_KEY0 = 0;   // keys ICON_EXTRA_BASE + 0 .. + 15 belong to the MAP page (COLLECTION has + 64 .. + 95)
constexpr int MAP_PATTERNS = 7;    // square, treasure box, entrance, double ring, circle, try force, circle16

constexpr int MAP_ICONS = 48;
constexpr int MAP_FLOORS = 13;  // B5..8F, bit floor + 5
constexpr int MAP_PALETTE = 52; // colour groups (palette index >> 2)
constexpr int MAP_NO_FLOOR = -128;

struct MapIcon {
    float x = 0, z = 0;          // world cm
    std::int16_t rot = 0;        // image kinds: s16 angle, 0 = upright
    std::uint8_t kind = 0;       // MapIconKind
    std::uint8_t color = 0;      // pattern kinds: first palette index (level L draws color + 4L, level 1 black)
    std::uint8_t size = 0;       // pattern kinds: side in game map texels
    std::uint8_t pad[3] = {};
};
static_assert(sizeof(MapIcon) == 16, "MapIcon must stay free of padding");

struct MapSnapshot {
    float viewX = 0, viewZ = 0;  // world cm at the centre of the map square
    float cmPerUnit = 1;         // world cm per canvas unit
    float texelUnits = 1;        // field: canvas units per game map texel (marker size)
    float cursorScale = 0;       // field: Link/restart cursor scale (offsets 400/240/200 times this)
    float zoom = 1;
    float fade = 0;              // dungeon floor-change veil
    float pickT = 0;             // floor picker 0..1
    float linkX = 0, linkZ = 0, restartX = 0, restartZ = 0;
    std::uint32_t raster = 0;    // serial of the raster this frame shows
    std::uint32_t palette[MAP_PALETTE] = {};  // 0xRRGGBBAA per colour group
    std::int16_t linkAngle = 0, restartAngle = 0;
    std::uint16_t floorAvail = 0;
    MapMode mode = MapMode::loading;
    std::uint8_t iconCount = 0;
    bool dungeon = false;        // the context tab is the floor tab
    bool link = false, linkHere = false, restart = false;
    bool viewMoved = false, canZoomIn = false, canZoomOut = false, pickOpen = false;
    bool warpUnlocked = false, warpClickable = false, portalsShown = false;
    bool ooccoo = false, ooccooJr = false;
    std::int8_t floor = 0, linkFloor = MAP_NO_FLOOR, topFloor = 0, bottomFloor = 0, bossFloor = MAP_NO_FLOOR;
    std::uint8_t restartColor = 0x7C;
    std::uint8_t iconsBeforeLink = 0;  // field: icons drawn under Link's cursor (the rest go over it)
    MapIcon icons[MAP_ICONS];
    char floorName[MAP_FLOORS][16] = {};
};
static_assert(sizeof(MapSnapshot) == 1264, "MapSnapshot must stay free of padding");

// GameCube RGB5A3 (the map palettes) to 0xRRGGBBAA.
inline std::uint32_t mapRgb5a3(std::uint16_t v) {
    if (v & 0x8000) {
        const std::uint32_t r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31;
        return (r << 3 | r >> 2) << 24 | (g << 3 | g >> 2) << 16 | (b << 3 | b >> 2) << 8 | 0xFF;
    }
    const std::uint32_t a = (v >> 12) & 7, r = (v >> 8) & 15, g = (v >> 4) & 15, b = v & 15;
    return r * 17 << 24 | g * 17 << 16 | b * 17 << 8 | (a << 5 | a << 2 | a >> 1);
}
// What a map raster shows: the field, or one dungeon floor. The painter only
// uses a raster whose tag matches the snapshot, so a floor never shows another's.
inline std::uint16_t mapRasterTag(bool dungeon, int floor) {
    return dungeon ? std::uint16_t(0x100 | (floor & 0xFF)) : std::uint16_t(0x200);
}

// Fixed geometry of the MAP page (canvas units), shared by drawing and touches.
namespace maplayout {
constexpr float SQ_Y = 36, SQ = 360;                      // the map square
constexpr float SQ_X_FIELD = 118.5f, SQ_X_DUNGEON = 119.5f;
constexpr float BTN_Y0 = 366, BTN_Y1 = 392;               // bottom button row
constexpr float OOCCOO_X0 = 104, OOCCOO_X1 = 216;
constexpr float ZOOM_OUT_X0 = 365, ZOOM_OUT_X1 = 391, ZOOM_IN_X0 = 395, ZOOM_IN_X1 = 421;
constexpr float RESET_X0 = 427, RESET_X1 = 493;
constexpr float CAPTION_X = 114, CAPTION_Y = 360;
// Floor picker: the context tab (6,186)-(96,230) grows into a column of rows.
constexpr float ROW_X0 = 6, ROW_X1 = 96, ROW_Y0 = 186, ROW_H = 44, ROW_GAP = 2, ROW_PAD = 4;
constexpr float LIST_Y0 = 32, LIST_Y1 = 442;
inline int floorCount(int top, int bottom) {
    const int n = top - bottom + 1;
    return n < 1 ? 1 : n > MAP_FLOORS ? MAP_FLOORS : n;
}
// Top of the fully open list, the viewed floor (row `sel`) anchored on the tab.
inline float listTop(int count, int sel) {
    const float listH = float(count) * ROW_H + float(count - 1) * ROW_GAP;
    float y = ROW_Y0 - float(sel) * (ROW_H + ROW_GAP);
    if (y + listH + ROW_PAD > LIST_Y1) y = LIST_Y1 - listH - ROW_PAD;
    if (y - ROW_PAD < LIST_Y0) y = LIST_Y0 + ROW_PAD;
    return y;
}
// Row i (floor top - i) slides out of the tab as the picker opens (t 0..1).
inline float rowY(float top, int i, float t) {
    const float full = top + float(i) * (ROW_H + ROW_GAP);
    return ROW_Y0 + (full - ROW_Y0) * t;
}
}  // namespace maplayout

}  // namespace dusk::companion
