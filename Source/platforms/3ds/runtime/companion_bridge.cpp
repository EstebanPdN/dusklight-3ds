#include "companion_bridge.hpp"

// Game-thread state shared between the game hooks and the lower-screen
// companion. The companion (companion_*.cpp) fills the requests; the game hooks
// consume them. Kept free of game headers so every build links it.
namespace dusk::companion {
namespace detail {
bool lowerHud = false;
std::uint32_t padHold = 0;
std::uint8_t slotHold = 0, slotHoldPrev = 0, slotTrig = 0;
bool zPress = false, transformReq = false, warpReq = false;
bool warpToggleReq = false, warpToggleLive = false;
bool leftGameplay = true;
void (*frameHook)() = nullptr;
void (*soundHook)() = nullptr;
}  // namespace detail
using namespace detail;

bool hudOnLowerScreen() { return lowerHud; }
std::uint32_t padHoldMask() { return padHold; }
bool consumeZPress() {
    const bool z = zPress;
    zPress = false;
    return z;
}
std::uint8_t slotTriggerBits() { return slotTrig; }
std::uint8_t slotHoldBits() { return slotHold; }
static bool playerControl = false;
void notePlayerControl() { playerControl = true; }
bool playerHasControl() { return playerControl; }
void beginFrame() {
    playerControl = false;
    warpToggleLive = warpToggleReq;
    warpToggleReq = false;
    if (frameHook) {
        frameHook();
    }
    slotTrig = slotHold & ~slotHoldPrev;
    slotHoldPrev = slotHold;
}
bool consumeTransformRequest() {
    const bool r = transformReq;
    transformReq = false;
    return r;
}
bool consumeWarpRequest() {
    const bool r = warpReq;
    warpReq = false;
    return r;
}
bool warpTogglePressed() { return warpToggleLive; }
void flushQueuedSounds() {
    if (soundHook) {
        soundHook();
    }
}
void onSceneChangeReq(int, bool isPlayScene) { leftGameplay = !isPlayScene; }

}  // namespace dusk::companion
