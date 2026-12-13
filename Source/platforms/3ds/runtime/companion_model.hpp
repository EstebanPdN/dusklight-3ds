#pragma once
#include "lower_canvas.hpp"
#include "companion_collect_model.hpp"
#include "companion_map_model.hpp"
#include <cstdint>

// Plain data shared by the game side of the companion (companion_game.cpp,
// game thread) and its drawing (companion_view.cpp, painter thread). No game
// headers here, so the view also builds on the Mac for pictures of every page.
namespace dusk::companion {
namespace lower = dusk::native::lower;

constexpr float CANVAS_W = 597.333f, CANVAS_H = 448.0f;  // k = 15/28 on both axes
constexpr int NO_ITEM = 0xFF;
// dItemNo values the companion draws directly (include/d/d_item_data.h)
constexpr int ITEM_GREEN_RUPEE = 0x01, ITEM_SMALL_KEY = 0x20, ITEM_MAP = 0x23, ITEM_COMPASS = 0x24;
constexpr int ITEM_BOSS_KEY = 0x26, ITEM_KANTERA = 0x48, ITEM_M_BEETLE = 0xC0, ITEM_POU_SPIRIT = 0xE0;
// Icon keys above the item range
constexpr int ICON_MIDNA = 0x100;
constexpr int INV_SLOTS = 24;

enum class Page : std::uint8_t { collection, map, items };
enum class Meter : std::uint8_t { none, oxygen, oil };
enum class Context : std::uint8_t { none, info, back, home, warp, floor };
enum class LeftPage : std::uint8_t { context, place, progress };

// One decoded icon: up to three tinted layers composited at source size.
struct Icon {
    lower::Image image;
    std::uint16_t key = 0xFFFF;
};

struct ButtonState {
    int item = NO_ITEM;  // dItemNo
    int ammo = -1;
    bool usable = false;
    bool bound = false;     // I/II: a slot is bound
    bool borrowed = false;  // I/II: Ooccoo borrowed it
};

// Interaction and animation state, advanced once per game frame (30 Hz).
struct Ui {
    Page page = Page::map, prevPage = Page::map;
    float pageT = 1;          // page grow: 0 -> 1
    float tabRaise[3] = {0, 8, 0};
    int selSlot = -1;         // ITEMS: selected inventory slot
    int dragSlot = -1;        // ITEMS: slot under a drag
    bool dragging = false;
    float dragX = 0, dragY = 0;  // logical
    int hotTarget = -1;       // drop target under the finger (0 X, 1 Y, 2 I, 3 II)
    float press[6] = {};      // X Y I II transform Z
    float pop[4] = {};
    int deny[4] = {};
    char message[64] = "";
    int messageFrames = 0;
    bool messageWarn = false;
    LeftPage leftPage = LeftPage::place;
    float leftDrag = 0;
    int rupeeShown = 0;
    int infoSlot = -1;        // ITEMS: item reader open for this slot
    float readerT = 0;
    int bodyScroll = 0;
};

struct Snapshot {
    // Header
    float fps = 0;
    char release[32] = "";
    Meter meter = Meter::none;
    float meterFrac = 0;
    bool meterLow = false;
    // Buttons: 0 X, 1 Y, 2 I, 3 II
    ButtonState button[4];
    bool clusterVisible = false;  // X/Y drawn at all
    bool xyHidden = false;        // menus: icons hidden
    bool wolf = false;
    float wolfBlend = 0;
    char actionText[2][24] = {"", ""};  // wolf Sense / Dig on X / Y
    // Corners
    bool transformUnlocked = false, transformOk = false;
    bool midnaAvailable = false, midnaLit = false;
    int scentItem = NO_ITEM;
    char scentName[32] = "";
    int poeCount = 0;
    // Left column
    int rupees = 0;
    bool dungeonItems = false;  // context page available
    bool hasMap = false, hasCompass = false, hasBossKey = false, keyVisible = false;
    int keys = 0;
    bool vessel = false;
    int vesselHave = 0, vesselNeed = 0;
    int hour = 12, minute = 0;
    char area[48] = "";
    int poes = 0, bugs = 0, maxHearts = 3, heartPieces = 0;
    // Items page
    int inventory[INV_SLOTS];
    int inventoryAmmo[INV_SLOTS];
    // State
    bool live = false;        // the HUD exists: gameplay
    bool menuOpen = false;    // pause or a window
    bool eventRunning = false;
    int winStatus = 0;
    bool warpUnlocked = false, warpAllowed = false;
    bool inDungeon = false;
    Ui ui;
    char itemName[48] = "";        // selected or dragged item
    char readerName[48] = "";
    char readerBody[1024] = "";
    MapSnapshot map;
    bool overviewReady = false;  // the painter can now sample the overview icons
    CollectSnapshot collect;
    Snapshot() {
        for (int& i : inventory) i = NO_ITEM;
        for (int& a : inventoryAmmo) a = -1;
    }
};

inline bool hasContextPage(const Snapshot& s) {
    return s.dungeonItems || s.vessel || s.keyVisible;
}

// A tap advances one page. Keep both swipe directions and ignore sideways drags.
constexpr LeftPage leftPageAfterTouch(LeftPage page, bool context, float dx, float dy) {
    const bool tap = dx * dx + dy * dy <= 100;
    if (!tap && (dy * dy <= 400 || dy * dy <= dx * dx)) return page;
    const int first = context ? 0 : 1;
    const int next = int(page) + (tap || dy < 0 ? 1 : -1);
    return LeftPage(next > 2 ? first : next < first ? 2 : next);
}

}  // namespace dusk::companion
