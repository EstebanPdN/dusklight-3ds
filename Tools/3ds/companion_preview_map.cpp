#include "companion_preview.hpp"
#include "companion_pages.hpp"
#include "companion_view.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

// MAP page scenes for the Mac preview, drawn from fake rooms through the same
// raster calls the game side makes (companion_map_game.cpp): a field map, the
// same field zoomed and panned, a dungeon floor with Link on it, another floor
// (hollow arrow, veil), the floor picker open and opening, and the placeholders.
using namespace dusk::companion;
namespace lower = dusk::native::lower;

namespace {
constexpr float TAU = 6.28318531f;
// First colour of each palette group: the area map resource of Always.arc
// (dMap_prm_res_s, group 1 cleared as dMap_c::copyPalette does outdoors) and
// the dungeon map's res-d.arc dat/data.dat.
constexpr std::uint16_t FIELD_PALETTE[51] = {
    0x8000, 0x0000, 0x4000, 0x4000, 0x4000, 0x4000, 0x4000, 0x4484, 0x4000, 0x4000, 0x4040, 0x4484, 0x4000,
    0x4333, 0x4048, 0x4484, 0x4406, 0x4300, 0x4080, 0x48F8, 0x4000, 0x4444, 0x408F, 0x48F8, 0x4609, 0x4600,
    0x4444, 0x4CCC, 0x4333, 0x4888, 0xFFE0, 0x83FF, 0x83FF, 0xFFE0, 0xC200, 0xFFFF, 0xE01F, 0xFC00, 0xFC00,
    0xC11F, 0xA010, 0xFFF0, 0xC110, 0x83FF, 0x0000, 0xE80C, 0xFC10, 0x1000, 0x2000, 0x3000, 0x4000};
constexpr std::uint16_t DMAP_PALETTE[30] = {
    0x8000, 0x0000, 0x8000, 0x8000, 0x8000, 0x8000, 0x8000, 0xA208, 0x8000, 0x8000,
    0x8100, 0xA208, 0x8000, 0x98C6, 0x8110, 0xA208, 0xA00C, 0x9800, 0x8200, 0xC3F0,
    0x8000, 0xA108, 0x821F, 0xC3F0, 0xB012, 0xB000, 0xA108, 0xE318, 0x98C6, 0xC210};
// The seven 4-level map patterns (Always.arc 79, 80, 77, 78, 76, 81, 82), one digit per texel.
const std::vector<const char*> PATTERNS[MAP_PATTERNS] = {
    {"11111111", "12222221", "12222221", "12222221", "12222221", "12222221", "12222221", "11111111"},
    {"11111111", "12222221", "12222221", "12222221", "11111111", "12222221", "12222221", "11111111"},
    {"000002200000", "000022220000", "002223322200", "002333333200", "022333333220", "223333333322",
     "223333333322", "022333333220", "002333333200", "002223322200", "000022220000", "000002200000"},
    {"000022220000", "002222222200", "022211112220", "022111111220", "221122221122", "221121121122",
     "221121121122", "221122221122", "022111111220", "022211112220", "002222222200", "000022220000"},
    {"00111100", "01222210", "12222221", "12222221", "12222221", "12222221", "01222210", "00111100"},
    {"000022220000", "002233332200", "023332233320", "023332233320", "233322223332", "233222222332",
     "232222222232", "222222222222", "023333333320", "023333333320", "002233332200", "000022220000"},
    {"0000011111100000", "0001111111111000", "0011111111111100", "0111111111111110", "0111111111111110",
     "1111111111111111", "1111111111111111", "1111111111111111", "1111111111111111", "1111111111111111",
     "1111111111111111", "0111111111111110", "0111111111111110", "0011111111111100", "0001111111111000",
     "0000011111100000"}};
// The area map resource's outline trim (0x1AE passes, widths 0x1B0..0x1B6) and cursor size.
constexpr int TRIM_BASE[4] = {108, 72, 42, 30};
constexpr float CURSOR_SIZE = 16;

void loadArt() {
    for (int p = 0; p < MAP_PATTERNS; ++p) {
        const auto& rows = PATTERNS[p];
        lower::Image im;
        im.width = int(std::strlen(rows[0]));
        im.height = int(rows.size());
        im.pixels = static_cast<std::uint8_t*>(std::calloc(std::size_t(im.width * im.height), 4));
        for (int y = 0; y < im.height; ++y) {
            for (int x = 0; x < im.width; ++x) {
                std::uint8_t* px = im.pixels + (y * im.width + x) * 4;
                px[0] = px[1] = px[2] = px[3] = std::uint8_t((rows[std::size_t(y)][x] - '0') * 17);  // I4 decode
            }
        }
        mapSetPattern(p, im);
        lower::freeImage(im);
    }
    const std::pair<int, const char*> art[] = {
        {MAP_ENTRANCE, "im_map_icon_enter_ci8_02"},
        {MAP_LV8_WARP, "im_map_icon_warp_32_ci8_00"},
        {MAP_BOSS, "tt_map_icon_boss_ci8_32_00"},
        {MAP_CHEST, "tt_map_icon_box_ci8_32_00"},
        {MAP_DESTINATION, "im_nijumaru_40x40_ind_01"},
        {MAP_LIGHT_BALL, "im_zelda_map_icon_hikari_ball_03"},
        {MAP_CANNON_BALL, "im_map_icon_iron_ball_ci8_32_00"},
        {MAP_KEY, "tt_map_icon_key_ci8_32_00"},
        {MAP_MONKEY, "tt_map_icon_monkey_ci8_32_00"},
        {MAP_COPY_STATUE, "im_zelda_map_icon_copy_stone_statue_snup_try_00_04"},
        {MAP_OOCCOO, "ni_obacyan"},
        {MAP_RESTART, "tt_map_icon_enter_ci8_32_00"},
        {MAP_LINK, "tt_map_icon_link_ci8_32_00"},
        {MAP_PORTAL, "im_map_icon_portal_4ia_40_05"},
        {MAP_BOSS_MARK, "im_dungeon_map_icon_boss_40x41_ind_01"}};
    for (auto& [kind, name] : art) setIcon(ICON_EXTRA_BASE + MAP_ICON_KEY0 + kind, bti(name));
    setIcon(0x25, bti("im_obachan_48"));  // Ooccoo
    setIcon(0x27, bti("im_musuko_48"));   // Ooccoo Jr.
}

// ------------------------------------------------------------ fake geometry
using Pts = std::vector<float>;
Pts pts(std::initializer_list<float> xz) { return Pts(xz); }
// A convex polygon (points in order) as the zig-zag triangle strip the map data uses.
void polygon(const Pts& p, std::uint8_t index) {
    const int n = int(p.size() / 2);
    Pts strip;
    for (int lo = 0, hi = n - 1; lo <= hi;) {
        strip.push_back(p[2 * lo]);
        strip.push_back(p[2 * lo + 1]);
        if (lo != hi) {
            strip.push_back(p[2 * hi]);
            strip.push_back(p[2 * hi + 1]);
        }
        ++lo;
        --hi;
    }
    mapRasterStrip(strip.data(), int(strip.size() / 2), index);
}
Pts closed(const Pts& p) {
    Pts c = p;
    c.push_back(p[0]);
    c.push_back(p[1]);
    return c;
}
void line(const Pts& p, float widthCm, std::uint8_t index, bool round = false) {
    mapRasterLine(p.data(), int(p.size() / 2), widthCm, index, round);
}

// Colour tables and widths of dMap_c::getColor / getLineWidthSub (stay, visited, unvisited).
constexpr std::uint8_t STAY[9] = {0x48, 0x4C, 0x50, 0x04, 0x54, 0x58, 0x5C, 0x60, 0x64};
constexpr std::uint8_t ON[9] = {0x28, 0x2C, 0x30, 0x04, 0x34, 0x38, 0x3C, 0x40, 0x44};
constexpr std::uint8_t OFF[9] = {0x08, 0x0C, 0x10, 0x04, 0x14, 0x18, 0x1C, 0x20, 0x24};

struct Room {
    Pts ground, water;
    std::vector<Pts> paths;
    const std::uint8_t* colors;
    int outlineWidth, pathWidth;  // 1/6 texel
};
// The field: the stay room, a visited one and an unvisited one, as the area map draws them.
std::vector<Room> fieldRooms() {
    std::vector<Room> r(3);
    r[0].ground = pts({-3000, -1500, -1500, -2600, 1200, -2400, 1800, -300, 900, 2000, -2400, 1800});
    r[0].water = pts({-2300, 300, -1500, -200, -900, 400, -1300, 1200, -2100, 1100});
    r[0].paths = {pts({-2700, -300, -1400, -700, -300, -100, 900, -900, 1700, -1200}), pts({-300, -100, 200, 1900})};
    r[0].colors = STAY;
    r[0].outlineWidth = 12;
    r[0].pathWidth = 6;
    r[1].ground = pts({1800, -300, 1200, -2400, 4300, -3100, 5300, -500, 3400, 1500});
    r[1].water = pts({3600, -2300, 4500, -2500, 4800, -1500, 3900, -1200});
    r[1].paths = {pts({1700, -1200, 3000, -1600, 4700, -800})};
    r[1].colors = ON;
    r[1].outlineWidth = 6;
    r[1].pathWidth = 6;
    r[2].ground = pts({-2400, 1800, 900, 2000, 2200, 4300, -1200, 5000, -3600, 3600});
    r[2].paths = {pts({200, 1900, -600, 3400, -2000, 4200})};
    r[2].colors = OFF;
    r[2].outlineWidth = 6;
    r[2].pathWidth = 0;
    return r;
}
void rasterField(float cx, float cz, float cmPerUnit, float texelCm) {
    const float cmPerPx = cmPerUnit * 360.0f / float(MAP_RASTER);
    mapRasterBegin(cx, cz, cmPerPx, 4, mapRasterTag(false, 0));
    const auto rooms = fieldRooms();
    for (const Room& r : rooms) {
        const Pts o = closed(r.ground);
        mapRasterTrimSeed(o.data(), int(o.size() / 2));
    }
    float half[4];
    std::uint8_t index[4];
    for (int b = 0; b < 4; ++b) {
        half[b] = float(TRIM_BASE[b] + 6) / 12.0f * texelCm;
        index[b] = std::uint8_t(0xBC + 4 * b);
    }
    mapRasterTrimResolve(half, index, 4);
    for (const Room& r : rooms) {
        polygon(r.ground, r.colors[0]);
        if (!r.water.empty()) polygon(r.water, r.colors[5]);
        line(closed(r.ground), float(r.outlineWidth) / 6.0f * texelCm, r.colors[1]);
        for (const Pts& p : r.paths) {
            if (r.pathWidth > 0) line(p, float(r.pathWidth) / 6.0f * texelCm, r.colors[1]);
        }
    }
    // A decoration line (kind 4): the two round passes in the pulse colours.
    const Pts deco = pts({4600, -2900, 3900, -400, 2900, 1300});
    line(deco, 12.0f / 6.0f * texelCm, 0xB4, true);
    line(deco, 6.0f / 6.0f * texelCm, 0xB8, true);
    // Doors (towns): the square pattern, stay-room doors brighter.
    mapRasterPattern(1500, -1350, 300, 0.35f, 0, 100);
    mapRasterPattern(-800, 1900, 300, 0.05f, 0, 108);
    mapRasterEnd();
}
void fieldIcon(MapSnapshot& m, float x, float z, int pattern, int color, int size) {
    MapIcon& ic = m.icons[m.iconCount++];
    ic.x = x;
    ic.z = z;
    ic.kind = std::uint8_t(MAP_PATTERN + pattern);
    ic.color = std::uint8_t(color);
    ic.size = std::uint8_t(size);
}
// What readField publishes for this view (zoom 1 shows the 192-texel minimap texture).
MapSnapshot field(float zoom, float offX, float offZ) {
    constexpr float TEX = 192, CM_PER_TEXEL = 60;
    MapSnapshot m;
    m.mode = MapMode::field;
    m.zoom = zoom;
    m.cmPerUnit = TEX * CM_PER_TEXEL / zoom / 360.0f;
    m.texelUnits = 360.0f * std::max(1.0f, zoom) / TEX;
    m.cursorScale = std::max(CURSOR_SIZE / 640.0f * 0.72f * CM_PER_TEXEL / m.cmPerUnit, 9.0f / 400.0f);
    m.viewX = offX;
    m.viewZ = offZ;
    for (int g = 0; g < 51; ++g) m.palette[g] = mapRgb5a3(FIELD_PALETTE[g]);
    rasterField(offX, offZ, m.cmPerUnit, CM_PER_TEXEL * std::max(1.0f, zoom) / zoom);
    m.raster = mapRasterSerial();
    m.restart = true;
    m.restartX = -2500;
    m.restartZ = -500;
    m.restartAngle = 0x4000;
    m.restartColor = 0x7C;
    fieldIcon(m, -2650, -150, 2, 148, 12);  // entrance
    fieldIcon(m, -450, -1250, 1, 124, 12);  // chest in the stay room
    fieldIcon(m, 3700, -1700, 1, 128, 12);  // chest elsewhere
    fieldIcon(m, 2900, 500, 3, 144, 16);    // destination
    m.iconsBeforeLink = m.iconCount;
    m.link = true;
    m.linkX = -300;
    m.linkZ = -100;
    m.linkAngle = std::int16_t(0x6000);
    fieldIcon(m, 450, 950, 4, 132, 8);     // small key
    fieldIcon(m, -650, 650, 4, 140, 8);    // villager
    fieldIcon(m, -1700, 3300, 4, 164, 8);  // Ooccoo's pot
    m.warpUnlocked = true;
    m.warpClickable = true;
    m.ooccoo = true;
    m.ooccooJr = true;
    m.viewMoved = std::fabs(zoom - 1) > 0.01f || offX != 0 || offZ != 0;
    m.canZoomIn = zoom < 3 - 1e-3f;
    m.canZoomOut = zoom > 0.34f + 1e-3f;
    return m;
}

// The dungeon: three floors, the middle one with Link, the top one with the boss.
struct DRoom {
    int floor;
    Pts ground;
    std::uint8_t visit;  // 0 stay, 1 visited, 2 only on the map
};
std::vector<DRoom> dungeonRooms() {
    return {
        {0, pts({-1200, -900, 1200, -900, 1200, 1500, -1200, 1500}), 0},
        {0, pts({1600, -2600, 4000, -2600, 4000, 200, 1600, 200}), 1},
        {0, pts({-4200, -2400, -1600, -2400, -1600, 600, -4200, 600}), 2},
        {0, pts({-400, -3600, 400, -3600, 400, -900, -400, -900}), 1},
        {1, pts({-2000, -3000, 2000, -3000, 2000, 400, -2000, 400}), 2},
        {1, pts({2400, -1200, 4200, -1200, 4200, 2600, 2400, 2600}), 1},
        {-1, pts({-3000, 400, 3000, 400, 3000, 3600, -3000, 3600}), 1},
    };
}
constexpr float DSIZE = 9000;
float dungeonUnit(float zoom) { return DSIZE / (448.0f * 0.92f) / zoom * 448.0f / 360.0f; }
void rasterDungeon(int floor, float cx, float cz, float cmPerUnit) {
    const float cmPerPx = cmPerUnit * 360.0f / float(MAP_RASTER);
    mapRasterBegin(cx, cz, cmPerPx, 4, mapRasterTag(true, floor));
    for (const DRoom& r : dungeonRooms()) {
        if (r.floor != floor) continue;
        const std::uint8_t* colors = r.visit == 0 ? STAY : r.visit == 1 ? ON : OFF;
        polygon(r.ground, colors[0]);
        // getLineWidthZoomBig: 12 (stay, visited) or 6, a GX pixel per 6 = two raster pixels.
        const float px = std::max(2.0f, float(r.visit < 2 ? 12 : 6) / 3.0f);
        line(closed(r.ground), px * cmPerPx, colors[1]);
    }
    if (floor == 0) {
        mapRasterPattern(1400, -500, 300, 0, 0, 100);
        mapRasterPattern(0, -900, 300, TAU / 4, 0, 100);
        mapRasterPattern(-1400, 0, 300, 0, 0, 108);
    }
    mapRasterEnd();
}
void dungeonIcon(MapSnapshot& m, float x, float z, int kind, int rot = 0) {
    MapIcon& ic = m.icons[m.iconCount++];
    ic.x = x;
    ic.z = z;
    ic.kind = std::uint8_t(kind);
    ic.rot = std::int16_t(rot);
}
MapSnapshot dungeon(int floor, float zoom, float cx, float cz) {
    MapSnapshot m;
    m.mode = MapMode::dungeon;
    m.dungeon = true;
    m.topFloor = 1;
    m.bottomFloor = -1;
    m.floor = std::int8_t(floor);
    m.linkFloor = 0;
    m.bossFloor = 1;
    m.floorAvail = 0x7 << 4;  // floors -1, 0 and 1
    m.zoom = zoom;
    m.cmPerUnit = dungeonUnit(zoom);
    m.viewX = cx;
    m.viewZ = cz;
    for (int g = 0; g < 30; ++g) m.palette[g] = mapRgb5a3(DMAP_PALETTE[g]);
    rasterDungeon(floor, cx, cz, m.cmPerUnit);
    m.raster = mapRasterSerial();
    if (floor == 0) {
        dungeonIcon(m, 0, 1250, MAP_ENTRANCE);
        dungeonIcon(m, 2800, -1700, MAP_CHEST);
        dungeonIcon(m, 700, -300, MAP_KEY);
        dungeonIcon(m, -2900, -900, MAP_MONKEY);
        dungeonIcon(m, -600, 1000, MAP_RESTART, 0x8000);
    } else if (floor == 1) {
        dungeonIcon(m, 0, -1800, MAP_BOSS);
        dungeonIcon(m, 3300, 1800, MAP_LV8_WARP);
    }
    m.link = true;
    m.linkHere = floor == m.linkFloor;
    m.linkX = 350;
    m.linkZ = 450;
    m.linkAngle = std::int16_t(0xA000);
    m.viewMoved = false;
    m.canZoomIn = zoom < 4 - 1e-3f;
    m.canZoomOut = zoom > 1 + 1e-3f;
    m.ooccoo = true;
    return m;
}

void shot(Snapshot s, const MapSnapshot& m, const std::string& path) {
    s.map = m;
    drawDashboard(s);
    save(path);
}
}  // namespace

void previewMapScenes(Snapshot base, const std::string& out) {
    loadArt();
    base.ui.page = Page::map;
    shot(base, field(1, 0, 0), out + "/map-field.ppm");

    Snapshot zoomed = base;
    std::snprintf(zoomed.ui.message, sizeof(zoomed.ui.message), "Can't warp from here");
    zoomed.ui.messageFrames = 40;
    zoomed.ui.messageWarn = true;
    MapSnapshot z = field(2.0f, -900, -600);
    z.warpClickable = false;
    shot(zoomed, z, out + "/map-field-zoomed.ppm");

    std::snprintf(base.area, sizeof(base.area), "Forest Temple");
    shot(base, dungeon(0, 1.6f, 0, 300), out + "/map-dungeon.ppm");

    MapSnapshot upper = dungeon(1, 1.0f, 0, 0);
    upper.fade = 0.35f;
    upper.viewMoved = true;
    shot(base, upper, out + "/map-dungeon-floor.ppm");

    MapSnapshot pick = dungeon(0, 1.6f, 0, 300);
    pick.floorAvail = 0x3 << 5;  // B1 not reached yet
    pick.pickOpen = true;
    pick.pickT = 1;
    shot(base, pick, out + "/map-picker.ppm");
    pick.pickT = 0.5f;
    shot(base, pick, out + "/map-picker-half.ppm");

    Snapshot outside = base;
    std::snprintf(outside.area, sizeof(outside.area), "Hyrule Field");
    MapSnapshot none;
    none.mode = MapMode::none;
    none.ooccoo = true;
    none.ooccooJr = true;
    none.warpUnlocked = true;
    shot(outside, none, out + "/map-none.ppm");

    MapSnapshot onMain = dungeon(0, 1.6f, 0, 300);
    onMain.mode = MapMode::onMain;
    onMain.ooccoo = false;
    shot(base, onMain, out + "/map-on-main.ppm");
}
