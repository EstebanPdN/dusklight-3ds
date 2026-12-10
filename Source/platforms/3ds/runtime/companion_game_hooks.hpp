#pragma once

// Game-side helpers for the lower-screen companion that the bridge
// (companion_bridge.hpp) does not cover. Game thread only.
namespace dusk::companion {

// One short real sleep (1 ms) while Link pumps a gear-swap model reload to
// completion inside the game frame. OSYieldThread maps to svcSleepThread(0),
// which never lets a lower-priority loader thread run; a real sleep does.
void gearReloadWait();

}  // namespace dusk::companion
