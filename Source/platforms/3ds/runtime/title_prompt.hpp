#pragma once
#include <algorithm>
#include <cstdint>

// Downsample the title actor's trimmed font mask once. Integrate the area of
// each source texel so thin strokes stay readable on the 320-pixel LCD.
namespace dusk::native::title_prompt {
constexpr int pad = 2;
constexpr int widthFor(int width) { return std::min(120, width); }
constexpr int heightFor(int width, int height) {
    return std::max(1, (height * widthFor(width) + width / 2) / width);
}
inline void render(const std::uint8_t* source, int sw, int sh, std::uint8_t* ink, std::uint8_t* shadow) {
    const int w = widthFor(sw), h = heightFor(sw, sh), pitch = w + 2 * pad;
    const int area = sw * sh;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int sum = 0;
            for (int j = y * sh / h; j * h < (y + 1) * sh; ++j) {
                const int dy = std::min((j + 1) * h, (y + 1) * sh) - std::max(j * h, y * sh);
                for (int i = x * sw / w; i * w < (x + 1) * sw; ++i) {
                    const int dx = std::min((i + 1) * w, (x + 1) * sw) - std::max(i * w, x * sw);
                    sum += source[j * sw + i] * dx * dy;
                }
            }
            ink[(y + pad) * pitch + x + pad] = std::uint8_t((sum + area / 2) / area);
        }
    }
    // A soft, centred shadow one pixel below the lettering.
    for (int y = pad; y <= h + pad + 1; ++y) {
        for (int x = pad - 1; x <= w + pad; ++x) {
            int sum = 0;
            for (int j = -1; j <= 1; ++j) {
                const auto* row = ink + (y - 1 + j) * pitch + x;
                sum += (j == 0 ? 2 : 1) * (row[-1] + 2 * row[0] + row[1]);
            }
            shadow[y * pitch + x] = std::uint8_t((sum + 16) / 32);
        }
    }
}
}  // namespace dusk::native::title_prompt
