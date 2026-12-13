#pragma once
#include "companion_model.hpp"

// The MAP and COLLECTION pages, each in its own module:
//   companion_map.cpp / companion_collect.cpp: drawing (painter thread, Mac preview)
//   companion_map_game.cpp / companion_collect_game.cpp: game reads and touches (game thread)
// Their state lives in Snapshot::map and Snapshot::collect (companion_map_model.hpp,
// companion_collect_model.hpp). Coordinates are canvas units (597.333 x 448).
namespace dusk::companion {

// ---- MAP
void drawMapPage(const Snapshot& s);               // inside the content window clip
void drawMapOverlay(const Snapshot& s);            // above everything (floor picker), may be empty
Context mapContext(const Snapshot& s, bool& clickable);
const char* mapContextLabel(const Snapshot& s);    // nullptr: draw the default label
void readMap(Snapshot& s);                         // every live frame
bool mapModalTouch(Snapshot& s, float x, float y); // before every other touch; true = swallowed
bool mapTouchDown(Snapshot& s, float x, float y);  // page area; true = consumed
void mapTouchMove(Snapshot& s, float x, float y);
void mapTouchUp(Snapshot& s, float x, float y);
void mapContextTap(Snapshot& s);
void mapPageChanged(Snapshot& s);                  // the page tab changed (close pickers)
// Ooccoo quick use borrows slot I or II for about a second (companion_map_game.cpp):
// while it does, the HUD should show the binding the player had and equips/taps
// on that slot should be refused. -1 when nothing is borrowed.
int mapBorrowedSlot();                             // 0 = I, 1 = II
int mapBorrowedSelectIndex();                      // the player's own select index for that slot
// Map raster (companion_map.cpp): a palette-index picture of the map paths, filled
// on the game thread into a private buffer and swapped in under its own lock; the
// painter samples it. World coordinates are cm (x right, z down the screen).
// `tag` is mapRasterTag(): the painter only shows a raster made for its snapshot.
constexpr int MAP_RASTER = 386;                    // 2x the 193-pixel map square
bool mapRasterBegin(float centerX, float centerZ, float cmPerPixel, std::uint8_t back, std::uint16_t tag);
void mapRasterStrip(const float* xz, int n, std::uint8_t index);  // triangle strip
void mapRasterLine(const float* xz, int n, float widthCm, std::uint8_t index, bool round);
// The game's 4-level pattern quads (doors): level L >= 1 draws index + 4L.
void mapRasterPattern(float x, float z, float halfCm, float angle, int pattern, std::uint8_t index);
// The field's soft outer trim: seed every outline, then resolve the bands (half
// widths in cm, widest first) into the background before the paths are drawn.
void mapRasterTrimSeed(const float* xz, int n);
void mapRasterTrimResolve(const float* halfCm, const std::uint8_t* index, int bands);
bool mapRasterEnd();                               // true when a new picture was handed over
bool mapRasterFlush();                             // retries a hand-over the painter blocked
void mapRasterDrop();                              // stage change: show nothing until the next picture
bool mapRasterUsed(std::uint8_t index);            // the last finished picture uses this index
std::uint32_t mapRasterSerial();
// The game's 4-level map patterns (Always.arc 76..82, I4), registered once.
void mapSetPattern(int pattern, const lower::Image& image);

// ---- COLLECTION
void drawCollectionPage(const Snapshot& s);
Context collectContext(const Snapshot& s, bool& clickable);
const char* collectContextLabel(const Snapshot& s);
void readCollection(Snapshot& s);
bool collectModalTouch(Snapshot& s, float x, float y);
bool collectTouchDown(Snapshot& s, float x, float y);
void collectTouchMove(Snapshot& s, float x, float y);
void collectTouchUp(Snapshot& s, float x, float y);
void collectContextTap(Snapshot& s);
void collectPageChanged(Snapshot& s);
// Game thread: the companion gave the lower screen up (quit to title, file
// select, game over). Closes sections and readers and drops cached text, which
// may belong to another save file next time (companion.cpp:1167-1200).
void collectLeaveGameplay(Snapshot& s);
// Shared by both sides (companion_collect.cpp, no game code): word-wraps a
// getStringFull body into s.collect.body for the reader (playerName: the name
// getStringFull wrote into it, or null), and tilts the upright skills scroll
// art the way the pause menu shows it (COLLECT_TILT_PAD square).
void collectWrapBody(const char* text, CollectSnapshot& c, const char* playerName = nullptr);
lower::Image collectTiltScroll(const lower::Image& scroll);

// Game-thread services the modules may use (companion_game.cpp).
void companionSound(unsigned id);
void companionMessage(const char* text, int frames, bool warn);
// Decodes an item's icon now (wantIcon) so a snapshot may name it (COLLECTION).
void companionWantIcon(int item);
// Icon keys for archive art that is not an item: decoded once by the game side,
// drawn with icon(). Modules pick keys >= ICON_EXTRA_BASE and register them.
constexpr int ICON_EXTRA_BASE = 0x101, ICON_EXTRA_COUNT = 96;
// Game thread: hand over a decoded image (ownership moves) for an extra key.
// Set it once, before any snapshot names the key; it lives for the whole run.
void setExtraIcon(int key, lower::Image image);

}  // namespace dusk::companion
