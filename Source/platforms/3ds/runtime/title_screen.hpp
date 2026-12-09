#pragma once
#include <cstdint>
namespace dusk::native {
// Bridge between the game and the lower screen (runtime/beta_screen.cpp).
// Everything here is written and read on the game thread.

// The title actor (d_a_title.cpp) owns the title screen; the lower screen shows
// the title art while it is active and reports taps back to it.
void setTitleScreenActive(bool active);
bool titleScreenActive();
void titleScreenTapped();
bool takeTitleScreenTap();

// "Press any button", drawn by the title actor with the game's own font:
// an 8-bit coverage mask, centred on the lower screen.
struct TitlePrompt {
    const std::uint8_t* mask;
    int width, height;
    unsigned version;
};
void setTitlePrompt(const std::uint8_t* mask, int width, int height);
TitlePrompt titlePrompt();

// How dark the upper screen is faded, 0 (clear) .. 255 (black); the lower
// screen fades with it.
void setLowerScreenFade(int darkness);
int lowerScreenFade();
}
