#pragma once

// The lower-screen companion on the game thread (companion_game.cpp).
namespace dusk::companion {

// Starts the low-priority painter thread once (after the game heaps exist).
void startCompanion();
// Once per game frame: reads touches and game state, hands a snapshot to the
// painter. Returns true while the companion owns the lower screen.
bool companionFrame(bool sceneChanging, bool cameraBlocked);
bool companionOwnsLowerScreen();
// Game thread: holds the companion off (the in-run A/B switch "companion").
void setCompanionHeldOff(bool off);

}  // namespace dusk::companion
