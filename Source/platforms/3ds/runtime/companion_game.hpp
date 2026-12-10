#pragma once

// The lower-screen companion on the game thread (companion_game.cpp).
namespace dusk::companion {

// Starts the low-priority painter thread once (after the game heaps exist).
void startCompanion();
// Once per game frame: reads touches and game state, hands a snapshot to the
// painter. Returns true while the companion owns the lower screen.
bool companionFrame();
bool companionOwnsLowerScreen();

}  // namespace dusk::companion
