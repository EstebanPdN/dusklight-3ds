#pragma once
#include <algorithm>

namespace dusk::companion {
// The event, the scene overlap and the new player can hand off on different
// pictures. Keep a single dim level across the whole handoff, including the
// gaps when neither scene owns the camera. Never require stick movement.
struct CompanionBrightness {
    static constexpr int dim = 39, bright = 256;
    static constexpr unsigned confirmFrames = 8;
    int level = dim;
    unsigned playable = 0;
    bool menuFade = false;

    int update(bool transition, bool cinematic, int cover, bool acceptsPad, bool paused) {
        // dMw clears its pause/window flags before its 13-tick fade-in.
        // Keep the panel steady through that whole fade, unless a real scene
        // change or cutscene takes over. Never wake a previously dim panel.
        if (transition || cinematic) menuFade = false;
        else if (paused) menuFade = true;
        else if (cover == 0) menuFade = false;
        if (menuFade) {
            playable = 0;
            return level;
        }
        if (transition || cinematic || cover > 0) {
            playable = 0;
            // Follow a faster screen fade immediately. A camera-only event
            // still darkens the panel, even without a full-screen fade.
            const int ceiling = bright - (bright - dim) * std::clamp(cover, 0, 255) / 255;
            level = std::min(ceiling, std::max(dim, level - 28));
        } else if (!acceptsPad) {
            playable = 0;
        } else {
            if (playable < confirmFrames) ++playable;
            if (playable == confirmFrames) level = std::min(bright, level + 24);
        }
        return level;
    }
};
}  // namespace dusk::companion
