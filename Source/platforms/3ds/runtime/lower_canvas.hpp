#pragma once
#include <cstdint>

// Software canvas for the 320x240 lower screen. The companion draws in its own
// logical units (a 4:3 canvas); `setScale` maps them to pixels once. Shapes are
// anti-aliased by coverage, images are sampled bilinearly through the same
// black/white tint as the game's J2D intensity art, text uses the game's own
// message font. Nothing here touches the GPU.
namespace dusk::native::lower {

struct Rgba {
    std::uint8_t r = 0, g = 0, b = 0, a = 0;
};
constexpr Rgba rgba(int r, int g, int b, int a = 255) {
    return Rgba{std::uint8_t(r), std::uint8_t(g), std::uint8_t(b), std::uint8_t(a)};
}
constexpr Rgba hex(std::uint32_t v) {  // 0xRRGGBBAA, as the companion writes colours
    return rgba(int(v >> 24), int((v >> 16) & 255), int((v >> 8) & 255), int(v & 255));
}

// A decoded image: RGBA, 4 bytes per pixel, row-major.
struct Image {
    int width = 0, height = 0;
    std::uint8_t* pixels = nullptr;
    bool valid() const { return pixels != nullptr; }
};
// Decodes one GameCube texture (I4 I8 IA4 IA8 RGB565 RGB5A3 RGBA8 CMPR C4 C8 C14X2).
// `palette` is the big-endian TLUT for C formats, `paletteFormat` 0 IA8, 1 RGB565, 2 RGB5A3.
Image decodeGx(int format, int width, int height, const void* data, const void* palette = nullptr,
               int paletteFormat = 0, int paletteCount = 0);
// Decodes a ResTIMG header plus the data that follows it.
Image decodeTimg(const void* timg);
void freeImage(Image& image);
// For intermediate decode buffers only. No painter or tile has seen them.
void freeScratchImage(Image& image);

// Shared state of every draw.
void setScale(float pixelsPerUnit);
float scale();
void setAlpha(float alpha);  // multiplies into every draw (the companion's s_drawAlpha)
float alpha();
void setClip(float x0, float y0, float x1, float y1);  // logical units
void clearClip();
void getClip(float out[4]);

void clear(Rgba color);
void fillRect(float x0, float y0, float x1, float y1, Rgba color);
void fillRectVGrad(float x0, float y0, float x1, float y1, Rgba top, Rgba bottom);
// Convex polygon, `n` points as x,y pairs. Vertical gradient between gy0 and gy1.
void fillPolygon(const float* xy, int n, Rgba top, Rgba bottom, float gy0, float gy1);
// Chamfered rectangle: corner bits 1 TL, 2 TR, 4 BR, 8 BL.
int chamferOutline(float x0, float y0, float x1, float y1, float ch, unsigned corners, float* out);
void fillChamfer(float x0, float y0, float x1, float y1, float ch, Rgba color, unsigned corners = 15);
void fillChamferVGrad(float x0, float y0, float x1, float y1, float ch, Rgba top, Rgba bottom,
                      unsigned corners = 15);
void drawChamferFrame(float x0, float y0, float x1, float y1, float ch, float thickness, Rgba color,
                      unsigned corners = 15);
void fillDisc(float cx, float cy, float radius, Rgba color);
void fillDiscVGrad(float cx, float cy, float radius, Rgba top, Rgba bottom);
void drawRing(float cx, float cy, float radius, float thickness, Rgba color);

enum ImageFlags : unsigned { mirrorX = 1, mirrorY = 2, nearest = 4 };
// Draws `image` (or its sub-rectangle u0..u1, v0..v1 in 0..1) into the logical rect.
// Each channel: black + (white - black) * texel; alpha times `opacity`.
void drawImage(const Image& image, float x0, float y0, float x1, float y1, Rgba black, Rgba white,
               float opacity = 1.0f, unsigned flags = 0, float u0 = 0, float v0 = 0, float u1 = 1,
               float v1 = 1);
// Plain colour image, untinted.
void drawImage(const Image& image, float x0, float y0, float x1, float y1, float opacity = 1.0f,
               unsigned flags = 0);
// Fills a convex polygon with `image` mapped onto the logical rect ix0..ix1 x iy0..iy1
// (the companion's over-scaled plate art inside a chamfered silhouette).
void fillPolygonImage(const float* xy, int n, const Image& image, float ix0, float iy0, float ix1, float iy1,
                      Rgba black, Rgba white, float opacity = 1.0f);
// Tiles `image` at `tileW` x `tileH` logical units from (ox, oy) over the rect.
void tileImage(const Image& image, float x0, float y0, float x1, float y1, float ox, float oy,
               float tileW, float tileH, Rgba black, Rgba white, float opacity = 1.0f);

// Text in the game's message font. `size` is the cell height in logical units;
// `y` is the BASELINE (as in the companion). Glyphs are area-sampled from the
// font's 24-pixel cells, so sizes near 12 and 24 pixels stay crisp.
struct FontGlyph {
    std::uint8_t* mask = nullptr;  // cell coverage, cellW x cellH
    std::int8_t left = 0;
    std::uint8_t advance = 0, glyphWidth = 0;
};
struct Font {
    int cellW = 0, cellH = 0, ascent = 0, descent = 0;
    FontGlyph glyphs[256];
    bool ready = false;
};
Font& gameFont();
float textWidth(const char* text, float size);
// Shrinks from `size` down to `minSize` until `text` fits `maxWidth`.
float fittedTextSize(float size, float minSize, float maxWidth, const char* text);
enum TextAlign { alignLeft, alignCenter, alignRight };
void drawText(const char* text, float x, float baseline, float size, Rgba color, TextAlign align = alignLeft);
// The same with an 8-way outline (as the companion's action text).
void drawTextOutlined(const char* text, float x, float baseline, float size, Rgba color, Rgba outline,
                      float outlineWidth = 1.0f, TextAlign align = alignLeft);

// The finished picture: 320x240, 0x00RRGGBB per pixel.
std::uint32_t* pixels();
// Allocates the 300 KB canvas on first use; false when the heap is out.
bool canvasReady();
// Writes the canvas into the lower framebuffer, `level` 0..256 brightness:
// the tiles drawn since the last present, or all of them (`full`, or a new level).
void present(int level, bool full = true);

// Tiled repaints. A repaint runs its draws twice: first a dry pass
// (beginDryPass .. endDryPass) in which no pixel is written and every draw
// mixes its box and everything it reads into the 32x30 tiles it can touch;
// then, for each rectangle of tiles whose sum changed, the same draws again
// clipped to that rectangle (setTileClip). Draws must depend only on their
// arguments and on images whose pixels never change under the same pointer;
// a writer outside this file reports its work through noteDirect.
struct PixelRect {
    int x0, y0, x1, y1;
};
// Painter only, outside a tile pass. Sample at most one missing image per
// pass without changing the canvas or its tile hashes. True if more remain.
void beginImageWarm();
bool endImageWarm();
void beginDryPass();
// Returns how many dirty rectangles there are (dirtyRects); `everything`
// marks every tile dirty.
int endDryPass(bool everything);
const PixelRect* dirtyRects();
bool dryPass();
// The dry pass's note for a draw made outside this file (pixel box,
// unclipped); true in the dry pass, where the caller draws nothing.
bool noteDirect(int x0, int y0, int x1, int y1, std::uint64_t hash);
void setTileClip(const PixelRect& r);
void clearTileClip();
// Every tile dirty at the next endDryPass (the canvas was drawn outside a repaint).
void invalidateTiles();
// The clip in pixels as draws see it (setClip within the tile being drawn).
void effectiveClip(int out[4]);
// Copies a whole-canvas layer within the clip; `version` names its content.
void copyLayer(const std::uint32_t* layer, std::uint64_t version);

}  // namespace dusk::native::lower
