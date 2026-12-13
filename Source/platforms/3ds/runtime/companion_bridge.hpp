#pragma once
#include <cstdint>

// The lower-screen companion (Functional layout of the dual-screen companion,
// adapted to the 3DS) talks to the game only through these calls. Every one of
// them runs on the game thread. The game side calls in from:
//   mDoCPd_c::read                 padHoldMask, consumeZPress
//   daAlink_c::setStickData        slotTriggerBits, slotHoldBits
//   fapGm_Execute (before fpcM_Management)  beginFrame, then the consume* requests
//   dMenu_Fmap_c (Z-trigger sites) warpTogglePressed
//   fopScnM_ChangeReq              onSceneChangeReq
//   dMeter2Draw_c                  hudOnLowerScreen (the HUD partition)
namespace dusk::companion {

// True while the companion owns the lower screen during play: the top HUD then
// hides what the lower screen shows (rupees and keys, X/Y and their items, the
// d-pad cross, Midna's Z button, the lantern-oil gauge, the wolf X/Y words).
bool hudOnLowerScreen();

// Pad injection, after the 3DS-to-GameCube button mapping in mDoCPd_c::read.
std::uint32_t padHoldMask();  // PAD_BUTTON_X or PAD_BUTTON_Y while the X/Y circle is held
bool consumeZPress();         // one frame of PAD_TRIGGER_Z (Midna)

// Extra item buttons I and II (bits 0 and 1; Link shifts them to BTN_S1/BTN_S2).
std::uint8_t slotTriggerBits();
std::uint8_t slotHoldBits();

// Once per game frame, first thing in fapGm_Execute's 3DS block.
void beginFrame();
// Report the player's ordinary pad path, even with the stick centred.
void notePlayerControl();
bool playerHasControl();
bool consumeTransformRequest();  // then daAlink_c::tryQuickTransform()
bool consumeWarpRequest();       // then dMeter2Info_setMapStatus(3)
bool warpTogglePressed();        // OR'd with dMw_Z_TRIGGER() on the open field map
void flushQueuedSounds();        // UI sounds queued by the companion

// fopScnM_ChangeReq: procName != fpcNm_PLAY_SCENE_e means the player left gameplay.
void onSceneChangeReq(int procName, bool isPlayScene);

}  // namespace dusk::companion

// The pause menus' own A/B guide (zelda_collect_soubi_do_icon_parts.blo, drawn
// over the collection screen and its save, options, letter, fishing, skill and
// insect pages): left out while the companion owns the lower screen.
#if defined(DUSK_TARGET_3DS)
#define DUSK_PAUSE_GUIDE(draw)                       \
    do {                                             \
        if (!dusk::companion::hudOnLowerScreen()) {  \
            draw;                                    \
        }                                            \
    } while (0)
#else
#define DUSK_PAUSE_GUIDE(draw) draw
#endif
