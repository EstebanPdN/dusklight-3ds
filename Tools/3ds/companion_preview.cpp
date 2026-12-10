// Pictures of the lower-screen companion on the Mac, drawn by the same code
// the 3DS runs (runtime/lower_canvas.cpp, runtime/companion_view.cpp), with
// the game's own textures and font taken from the user's disc.
//
//   python3 Tools/3ds/companion_preview_assets.py <iso> <assets-dir>
//   R=Source/platforms/3ds/runtime; T=Tools/3ds
//   c++ -std=c++20 -O2 -I $R -I $T $T/companion_preview.cpp $T/companion_preview_map.cpp \
//       $T/companion_preview_collect.cpp $R/lower_canvas.cpp $R/companion_view.cpp $R/companion_map.cpp \
//       $R/companion_collect.cpp -o preview
//   ./preview <assets-dir> <out-dir>     (writes one .ppm per scene)
#include "companion_view.hpp"
#include "companion_preview.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace dusk::companion;
namespace lower = dusk::native::lower;

static std::string dir;
static std::vector<unsigned char> readFile(const std::string& path) {
    std::vector<unsigned char> data;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        data.resize(std::ftell(f));
        std::fseek(f, 0, SEEK_SET);
        if (std::fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
        std::fclose(f);
    }
    return data;
}
lower::Image bti(const char* name) {
    auto data = readFile(dir + "/" + name + ".bti");
    if (data.empty()) {
        std::fprintf(stderr, "missing %s\n", name);
        return {};
    }
    return lower::decodeTimg(data.data());
}
static std::map<int, lower::Image> icons;
void setIcon(int key, lower::Image image) { icons[key] = image; }
static const lower::Image* iconFor(int item) {
    auto it = icons.find(item);
    return it == icons.end() ? nullptr : &it->second;
}
static void loadFont() {
    auto data = readFile(dir + "/font.raw");
    if (data.size() < 8) return;
    auto& f = lower::gameFont();
    const unsigned short* h = reinterpret_cast<const unsigned short*>(data.data());
    f.ascent = h[0];
    f.descent = h[1];
    f.cellW = h[2];
    f.cellH = h[3];
    const unsigned char* w = data.data() + 8;
    const unsigned char* m = w + 512;
    for (int c = 0; c < 256; ++c) {
        auto& g = f.glyphs[c];
        g.left = std::int8_t(-std::int8_t(w[c * 2]));
        g.advance = w[c * 2 + 1];
        g.mask = static_cast<std::uint8_t*>(std::malloc(f.cellW * f.cellH));
        std::memcpy(g.mask, m + c * f.cellW * f.cellH, f.cellW * f.cellH);
    }
    f.ready = true;
}
void save(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "wb");
    std::fprintf(f, "P6\n320 240\n255\n");
    const std::uint32_t* p = lower::pixels();
    for (int i = 0; i < 320 * 240; ++i) {
        const unsigned char rgb[3] = {(unsigned char)(p[i] >> 16), (unsigned char)(p[i] >> 8), (unsigned char)p[i]};
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    dir = argv[1];
    const std::string out = argv[2];
    loadFont();
    Assets& a = assets();
    a.block = bti("tt_block128_00");
    a.plate = bti("im_dungeon_map_floor_parts_10");
    a.line = bti("tt_line2");
    a.mottle = bti("tt_yakushima");
    a.flourish = bti("tt_kazari_2nd_okan_64");
    a.cell = bti("tt_spot_square3");
    a.buttonBase = bti("tt_zelda_button_ab_maru");
    a.faceLink = bti("im_dungeon_map_icon_rink_ci8_44x45_04");
    a.faceWolf = bti("im_dungeon_map_icon_wolf_ci8_48x45_ind_06");
    a.heartBase = bti("zelda_heart_parts_iwasawa_ver2_base_00");
    const char* digits[10] = {"0_02", "1_02", "2_02", "3_02", "4_03", "5_02", "6_02", "7_02", "8_02", "9_02"};
    for (int i = 0; i < 10; ++i) a.digits[i] = bti((std::string("im_font_number_32_32_ganshinkyo_") + digits[i]).c_str());
    const std::pair<int, const char*> iconFiles[] = {
        {0x48, "tt_kantera_48"}, {0x43, "tt_bow_06"}, {0x40, "tt_boomerang_05"}, {0x45, "im_magne_boots_06"},
        {0x47, "im_sppiner_48"}, {0x44, "tt_hook_shot_01"}, {0x60, "im_bottle"}, {0x70, "im_bom_normal_48"},
        {0x01, "im_zelda_item_icon_rupy_13"}, {0x4B, "st_pachinko"}, {0x46, "im_copy_rod_48"}, {0x42, "im_ironball_48"},
        {0x4A, "im_fishing_48"}, {0x23, "tt_map_48"}, {0x24, "tt_kmps_48"}, {0x26, "tt_key_boss_48"},
        {0x20, "tt_key_normal_48"}, {0x3E, "st_hawkeye"}, {0x41, "im_w_hookshot_48"}};
    for (auto& [item, name] : iconFiles) icons[item] = bti(name);
    a.icon = iconFor;

    Snapshot s;
    s.fps = 30;
    std::snprintf(s.release, sizeof(s.release), "Public Beta 02");
    s.clusterVisible = true;
    s.button[0] = {0x48, -1, true, true, false};
    s.button[1] = {0x43, 30, true, true, false};
    s.button[2] = {0x45, -1, true, true, false};
    s.button[3] = {NO_ITEM, -1, false, false, false};
    s.transformUnlocked = true;
    s.transformOk = true;
    s.midnaAvailable = true;
    s.midnaLit = true;
    s.ui.rupeeShown = s.rupees = 245;
    s.hour = 14;
    s.minute = 35;
    std::snprintf(s.area, sizeof(s.area), "Ordon Village");
    s.live = true;
    const int inv[INV_SLOTS] = {0x40, 0x48, 0x47, 0x45, 0x43, 0x3E, 0x42, NO_ITEM, 0x46, 0x44, 0x41, 0x60, 0x60,
                                NO_ITEM, NO_ITEM, 0x70, NO_ITEM, NO_ITEM, NO_ITEM, NO_ITEM, 0x4A, NO_ITEM, NO_ITEM, 0x4B};
    for (int i = 0; i < INV_SLOTS; ++i) s.inventory[i] = inv[i];
    s.inventoryAmmo[4] = 30;
    s.inventoryAmmo[15] = 12;
    s.inventoryAmmo[23] = 50;

    s.ui.page = Page::items;
    s.ui.tabRaise[1] = 0;
    s.ui.tabRaise[2] = 8;
    drawDashboard(s);
    save(out + "/items.ppm");

    s.ui.selSlot = 3;
    std::snprintf(s.itemName, sizeof(s.itemName), "Iron Boots");
    drawDashboard(s);
    save(out + "/items-selected.ppm");

    s.ui.selSlot = -1;
    s.itemName[0] = 0;
    s.ui.page = Page::map;
    s.ui.tabRaise[1] = 8;
    s.ui.tabRaise[2] = 0;
    s.ui.leftPage = LeftPage::progress;
    s.poes = 12;
    s.bugs = 3;
    s.maxHearts = 6;
    s.meter = Meter::oil;
    s.meterFrac = 0.6f;
    drawDashboard(s);
    save(out + "/map.ppm");

    previewMapScenes(s, out);      // companion_preview_map.cpp
    previewCollectScenes(s, out);  // companion_preview_collect.cpp
    return 0;
}
