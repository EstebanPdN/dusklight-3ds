#include "lower_canvas.hpp"
#if defined(__3DS__)
#include <3ds.h>
#endif
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace dusk::native::lower {
namespace {
constexpr int W = 320, H = 240;
// From the libc heap on first use, not .bss: the 3DS application region is tight.
std::uint32_t* canvas = nullptr;
float k = 1.0f;
float globalAlpha = 1.0f;
int clipX0 = 0, clipY0 = 0, clipX1 = W, clipY1 = H;
float clipLogical[4] = {0, 0, W, H};
Font font;

// ---- tiled repaints (see lower_canvas.hpp beginDryPass)
// The user's clip (setClip) intersected with the tile being drawn.
int userX0 = 0, userY0 = 0, userX1 = W, userY1 = H;
int tileX0 = 0, tileY0 = 0, tileX1 = W, tileY1 = H;
void applyClip() {
    clipX0 = std::max(userX0, tileX0);
    clipY0 = std::max(userY0, tileY0);
    clipX1 = std::max(clipX0, std::min(userX1, tileX1));
    clipY1 = std::max(clipY0, std::min(userY1, tileY1));
}
constexpr int TILE_W = 32, TILE_H = 30, TILES_X = W / TILE_W, TILES_Y = H / TILE_H, TILES = TILES_X * TILES_Y;
bool dry = false, allDirty = true;
bool warming = false, sampledOne = false, moreSamples = false;
std::uint64_t tileSum[TILES], tilePrev[TILES];
bool tileDirty[TILES], tileUnpresented[TILES];
PixelRect dirty[TILES];
int dirtyCount = 0;

struct Mix {
    std::uint64_t h = 1469598103934665603ull;
    Mix& u(std::uint32_t v) {
        h = (h ^ v) * 1099511628211ull;
        return *this;
    }
    Mix& f(float v) {
        std::uint32_t b;
        std::memcpy(&b, &v, 4);
        return u(b);
    }
    Mix& p(const void* q) {
        const auto v = std::uint64_t(reinterpret_cast<std::uintptr_t>(q));
        return u(std::uint32_t(v)).u(std::uint32_t(v >> 32));
    }
    Mix& c(Rgba x) { return u(std::uint32_t(x.r | x.g << 8 | x.b << 16 | x.a << 24)); }
    Mix& str(const char* t) {
        while (t && *t) {
            u(std::uint8_t(*t++));
        }
        return u(0);
    }
};
// In the dry pass: mixes one draw (its pixel box, unclipped, and everything
// it reads) into every tile it can touch, and returns true (nothing drawn).
bool noteDraw(int x0, int y0, int x1, int y1, Mix m) {
    if (warming) return true;
    if (!dry) {
        return false;
    }
    x0 = std::max(x0, clipX0);
    y0 = std::max(y0, clipY0);
    x1 = std::min(x1, clipX1);
    y1 = std::min(y1, clipY1);
    if (x1 <= x0 || y1 <= y0) {
        return true;
    }
    m.u(std::uint32_t(clipX0)).u(std::uint32_t(clipY0)).u(std::uint32_t(clipX1)).u(std::uint32_t(clipY1));
    m.f(globalAlpha).f(k);
    for (int ty = y0 / TILE_H; ty <= (y1 - 1) / TILE_H; ++ty) {
        for (int tx = x0 / TILE_W; tx <= (x1 - 1) / TILE_W; ++tx) {
            std::uint64_t& t = tileSum[ty * TILES_X + tx];
            t = (t ^ m.h) * 0x100000001b3ull + 0x9e3779b97f4a7c15ull;
        }
    }
    return true;
}
int floorPx(float v) { return int(std::floor(v)); }

// Draws that come out the same in every repaint (plates, frames, icons at a
// fixed place) keep what they sampled: per pixel the texel (4 bytes) and the
// coverage (1 byte), or the coverage alone for flat polygons, over their box.
// A repaint then only tints and blends. Painter thread only; dropped whole
// when any image is freed (an address may come back with other pixels).
struct Sampled {
    std::uint64_t key = 0;
    unsigned used = 0;
    int x0 = 0, y0 = 0, w = 0, h = 0;
    std::uint8_t* px = nullptr;
    std::size_t bytes = 0;
};
constexpr int SAMPLED_SLOTS = 256;
constexpr std::size_t SAMPLED_BUDGET = 640 * 1024, SAMPLED_LARGEST = 96 * 1024;
Sampled sampled[SAMPLED_SLOTS];
std::size_t sampledBytes = 0;
unsigned sampledClock = 0;
volatile unsigned imageFrees = 0;
unsigned imageFreesSeen = 0;
void dropSampled() {
    for (auto& e : sampled) {
        std::free(e.px);
        e = Sampled{};
    }
    sampledBytes = 0;
}
Sampled* findSampled(std::uint64_t key) {
    for (auto& e : sampled) {
        if (e.px && e.key == key) {
            e.used = ++sampledClock;
            return &e;
        }
    }
    return nullptr;
}
// A new entry for a box, or null (too large, or the heap is out).
Sampled* newSampled(std::uint64_t key, int x0, int y0, int w, int h, int perPixel) {
    const std::size_t bytes = std::size_t(w) * std::size_t(h) * std::size_t(perPixel);
    if (w <= 0 || h <= 0 || bytes > SAMPLED_LARGEST) {
        return nullptr;
    }
    for (;;) {
        Sampled* freeSlot = nullptr;
        Sampled* oldest = nullptr;
        for (auto& e : sampled) {
            if (!e.px) {
                freeSlot = freeSlot ? freeSlot : &e;
            } else if (!oldest || e.used < oldest->used) {
                oldest = &e;
            }
        }
        if (freeSlot && sampledBytes + bytes <= SAMPLED_BUDGET) {
            freeSlot->px = static_cast<std::uint8_t*>(std::malloc(bytes));
            if (!freeSlot->px) {
                return nullptr;
            }
            freeSlot->key = key;
            freeSlot->used = ++sampledClock;
            freeSlot->x0 = x0;
            freeSlot->y0 = y0;
            freeSlot->w = w;
            freeSlot->h = h;
            freeSlot->bytes = bytes;
            sampledBytes += bytes;
            return freeSlot;
        }
        if (!oldest) {
            return nullptr;
        }
        sampledBytes -= oldest->bytes;
        std::free(oldest->px);
        *oldest = Sampled{};
    }
}
inline int lerp255(int a, int b, int t) { return a + (b - a) * t / 255; }
int ceilPx(float v) { return int(std::ceil(v)); }

inline std::uint16_t be16(const std::uint8_t* p) { return std::uint16_t(p[0] << 8 | p[1]); }
inline void put(std::uint8_t* out, int r, int g, int b, int a) {
    out[0] = std::uint8_t(r);
    out[1] = std::uint8_t(g);
    out[2] = std::uint8_t(b);
    out[3] = std::uint8_t(a);
}
void colorRgb5a3(std::uint16_t v, std::uint8_t* out) {
    if (v & 0x8000) {
        put(out, ((v >> 10) & 31) * 255 / 31, ((v >> 5) & 31) * 255 / 31, (v & 31) * 255 / 31, 255);
    } else {
        put(out, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, ((v >> 12) & 7) * 255 / 7);
    }
}
void colorRgb565(std::uint16_t v, std::uint8_t* out) {
    put(out, ((v >> 11) & 31) * 255 / 31, ((v >> 5) & 63) * 255 / 63, (v & 31) * 255 / 31, 255);
}
void colorPalette(const std::uint8_t* palette, int format, int count, int index, std::uint8_t* out) {
    if (!palette || index >= count) {
        put(out, 0, 0, 0, 0);
        return;
    }
    const std::uint16_t v = be16(palette + index * 2);
    if (format == 0) {
        put(out, v & 255, v & 255, v & 255, v >> 8);
    } else if (format == 1) {
        colorRgb565(v, out);
    } else {
        colorRgb5a3(v, out);
    }
}

inline void blend(std::uint32_t& dst, int r, int g, int b, int a) {  // a 0..256
    if (a <= 0) {
        return;
    }
    if (a >= 256) {
        dst = std::uint32_t(r << 16 | g << 8 | b);
        return;
    }
    const int dr = (dst >> 16) & 255, dg = (dst >> 8) & 255, db = dst & 255;
    dst = std::uint32_t((dr + (((r - dr) * a) >> 8)) << 16 | (dg + (((g - dg) * a) >> 8)) << 8 |
                        (db + (((b - db) * a) >> 8)));
}
inline int alpha256(float a) {
    const int v = int(a * 256.0f + 0.5f);
    return v < 0 ? 0 : v > 256 ? 256 : v;
}

// Coverage rows for polygon fills: four sub-scanlines per pixel row.
float coverage[W + 2];

void spanCoverage(float xl, float xr, float weight, int& minX, int& maxX) {
    xl = std::max(xl, float(clipX0));
    xr = std::min(xr, float(clipX1));
    if (xr <= xl) {
        return;
    }
    const int a = int(std::floor(xl)), b = int(std::ceil(xr)) - 1;
    minX = std::min(minX, a);
    maxX = std::max(maxX, b);
    if (a == b) {
        coverage[a] += (xr - xl) * weight;
        return;
    }
    coverage[a] += (float(a + 1) - xl) * weight;
    for (int x = a + 1; x < b; ++x) {
        coverage[x] += weight;
    }
    coverage[b] += (xr - float(b)) * weight;
}
}  // namespace

// ---------------------------------------------------------------- textures
Image decodeGx(int format, int width, int height, const void* source, const void* palette,
               int paletteFormat, int paletteCount) {
    Image image;
    if (width <= 0 || height <= 0 || !source) {
        return image;
    }
    auto* out = static_cast<std::uint8_t*>(std::malloc(std::size_t(width) * height * 4));
    if (!out) {
        return image;
    }
    const auto* data = static_cast<const std::uint8_t*>(source);
    const auto* tlut = static_cast<const std::uint8_t*>(palette);
    int bw = 8, bh = 8;  // block size in texels
    switch (format) {
    case 0x0: case 0x8: case 0xE: bw = 8; bh = 8; break;  // I4 C4 CMPR
    case 0x1: case 0x2: case 0x9: bw = 8; bh = 4; break;  // I8 IA4 C8
    default: bw = 4; bh = 4; break;                       // IA8 RGB565 RGB5A3 RGBA8 C14X2
    }
    const int blocksX = (width + bw - 1) / bw, blocksY = (height + bh - 1) / bh;
    auto texel = [&](int x, int y) -> std::uint8_t* {
        return x < width && y < height ? out + (std::size_t(y) * width + x) * 4 : nullptr;
    };
    std::uint8_t scratch[4];
    for (int by = 0; by < blocksY; ++by) {
        for (int bx = 0; bx < blocksX; ++bx) {
            const int x0 = bx * bw, y0 = by * bh;
            if (format == 0xE) {  // CMPR: four 4x4 DXT1 sub-blocks
                for (int sub = 0; sub < 4; ++sub) {
                    const std::uint8_t* b = data;
                    data += 8;
                    const std::uint16_t c0 = be16(b), c1 = be16(b + 2);
                    std::uint8_t pal[4][4];
                    colorRgb565(c0, pal[0]);
                    colorRgb565(c1, pal[1]);
                    if (c0 > c1) {
                        for (int c = 0; c < 3; ++c) {
                            pal[2][c] = std::uint8_t((2 * pal[0][c] + pal[1][c]) / 3);
                            pal[3][c] = std::uint8_t((pal[0][c] + 2 * pal[1][c]) / 3);
                        }
                        pal[2][3] = pal[3][3] = 255;
                    } else {
                        for (int c = 0; c < 3; ++c) {
                            pal[2][c] = std::uint8_t((pal[0][c] + pal[1][c]) / 2);
                            pal[3][c] = 0;
                        }
                        pal[2][3] = 255;
                        pal[3][3] = 0;
                    }
                    const int sx = x0 + (sub & 1) * 4, sy = y0 + (sub >> 1) * 4;
                    for (int y = 0; y < 4; ++y) {
                        const std::uint8_t bits = b[4 + y];
                        for (int x = 0; x < 4; ++x) {
                            if (auto* t = texel(sx + x, sy + y)) {
                                std::memcpy(t, pal[(bits >> (6 - x * 2)) & 3], 4);
                            }
                        }
                    }
                }
                continue;
            }
            if (format == 0x6) {  // RGBA8: AR plane then GB plane
                for (int i = 0; i < 16; ++i) {
                    if (auto* t = texel(x0 + (i & 3), y0 + (i >> 2))) {
                        put(t, data[i * 2 + 1], data[32 + i * 2], data[32 + i * 2 + 1], data[i * 2]);
                    }
                }
                data += 64;
                continue;
            }
            for (int y = 0; y < bh; ++y) {
                for (int x = 0; x < bw; ++x) {
                    std::uint8_t* t = texel(x0 + x, y0 + y);
                    if (!t) {
                        t = scratch;
                    }
                    switch (format) {
                    case 0x0: {  // I4
                        const int i = (y * bw + x);
                        const int v = (data[i / 2] >> ((i & 1) ? 0 : 4)) & 15;
                        put(t, v * 17, v * 17, v * 17, v * 17);
                        break;
                    }
                    case 0x1: {  // I8
                        const int v = data[y * bw + x];
                        put(t, v, v, v, v);
                        break;
                    }
                    case 0x2: {  // IA4
                        const int v = data[y * bw + x];
                        put(t, (v & 15) * 17, (v & 15) * 17, (v & 15) * 17, (v >> 4) * 17);
                        break;
                    }
                    case 0x3: {  // IA8
                        const std::uint8_t* p = data + (y * bw + x) * 2;
                        put(t, p[1], p[1], p[1], p[0]);
                        break;
                    }
                    case 0x4: colorRgb565(be16(data + (y * bw + x) * 2), t); break;
                    case 0x5: colorRgb5a3(be16(data + (y * bw + x) * 2), t); break;
                    case 0x8: {  // C4
                        const int i = (y * bw + x);
                        colorPalette(tlut, paletteFormat, paletteCount, (data[i / 2] >> ((i & 1) ? 0 : 4)) & 15, t);
                        break;
                    }
                    case 0x9: colorPalette(tlut, paletteFormat, paletteCount, data[y * bw + x], t); break;
                    case 0xA:
                        colorPalette(tlut, paletteFormat, paletteCount, be16(data + (y * bw + x) * 2) & 0x3FFF, t);
                        break;
                    default: put(t, 255, 0, 255, 255); break;
                    }
                }
            }
            const int bits = format == 0x0 || format == 0x8 ? 4 : format == 0x1 || format == 0x2 || format == 0x9 ? 8 : 16;
            data += bw * bh * bits / 8;
        }
    }
    image.width = width;
    image.height = height;
    image.pixels = out;
    return image;
}

Image decodeTimg(const void* timg) {
    if (!timg) {
        return {};
    }
    const auto* h = static_cast<const std::uint8_t*>(timg);
    const int format = h[0], width = be16(h + 2), height = be16(h + 4);
    const int paletteFormat = h[9], paletteCount = be16(h + 10);
    const std::int32_t paletteOffset = std::int32_t(h[12] << 24 | h[13] << 16 | h[14] << 8 | h[15]);
    std::int32_t imageOffset = std::int32_t(h[28] << 24 | h[29] << 16 | h[30] << 8 | h[31]);
    if (imageOffset == 0) {
        imageOffset = 0x20;
    }
    return decodeGx(format, width, height, h + imageOffset, h[8] ? h + paletteOffset : nullptr, paletteFormat,
                    paletteCount);
}

void freeScratchImage(Image& image) {
    std::free(image.pixels);
    image = {};
}
void freeImage(Image& image) {
    if (!image.valid()) return;
    freeScratchImage(image);
    // A later image may get the same address: the tiles' sums and the sampled
    // draws name images by it.
    invalidateTiles();
    imageFrees = imageFrees + 1;
}

// ---------------------------------------------------------------- state
void setScale(float pixelsPerUnit) { k = pixelsPerUnit; }
float scale() { return k; }
void setAlpha(float a) { globalAlpha = std::clamp(a, 0.0f, 1.0f); }
float alpha() { return globalAlpha; }
void setClip(float x0, float y0, float x1, float y1) {
    clipLogical[0] = x0;
    clipLogical[1] = y0;
    clipLogical[2] = x1;
    clipLogical[3] = y1;
    userX0 = std::clamp(int(std::floor(x0 * k + 0.5f)), 0, W);
    userY0 = std::clamp(int(std::floor(y0 * k + 0.5f)), 0, H);
    userX1 = std::clamp(int(std::floor(x1 * k + 0.5f)), userX0, W);
    userY1 = std::clamp(int(std::floor(y1 * k + 0.5f)), userY0, H);
    applyClip();
}
void clearClip() {
    userX0 = userY0 = 0;
    userX1 = W;
    userY1 = H;
    applyClip();
    clipLogical[0] = clipLogical[1] = 0;
    clipLogical[2] = W / k;
    clipLogical[3] = H / k;
}
void getClip(float out[4]) { std::memcpy(out, clipLogical, sizeof(clipLogical)); }
std::uint32_t* pixels() { return canvas; }
void effectiveClip(int out[4]) {
    out[0] = clipX0;
    out[1] = clipY0;
    out[2] = clipX1;
    out[3] = clipY1;
}
bool dryPass() { return dry; }
bool noteDirect(int x0, int y0, int x1, int y1, std::uint64_t hash) {
    Mix m;
    m.u(std::uint32_t(hash)).u(std::uint32_t(hash >> 32));
    return noteDraw(x0, y0, x1, y1, m);
}
void beginImageWarm() {
    clearTileClip();
    dry = warming = true;
    sampledOne = moreSamples = false;
}
bool endImageWarm() {
    dry = warming = false;
    return moreSamples;
}
void beginDryPass() {
    if (imageFreesSeen != imageFrees) {
        imageFreesSeen = imageFrees;
        dropSampled();
    }
    dry = true;
    for (auto& t : tileSum) {
        t = 0xcbf29ce484222325ull;
    }
    clearTileClip();
}
int endDryPass(bool everything) {
    dry = false;
    everything = everything || allDirty;
    allDirty = false;
    for (int i = 0; i < TILES; ++i) {
        tileDirty[i] = everything || tileSum[i] != tilePrev[i];
        tilePrev[i] = tileSum[i];
        tileUnpresented[i] = tileUnpresented[i] || tileDirty[i];
    }
    // Rows of tiles: runs of dirty tiles joined, then runs that span the same
    // columns in consecutive rows joined.
    dirtyCount = 0;
    for (int ty = 0; ty < TILES_Y; ++ty) {
        for (int tx = 0; tx < TILES_X;) {
            if (!tileDirty[ty * TILES_X + tx]) {
                ++tx;
                continue;
            }
            int end = tx;
            while (end < TILES_X && tileDirty[ty * TILES_X + end]) {
                ++end;
            }
            const PixelRect r{tx * TILE_W, ty * TILE_H, end * TILE_W, (ty + 1) * TILE_H};
            bool joined = false;
            for (int i = 0; i < dirtyCount; ++i) {
                if (dirty[i].x0 == r.x0 && dirty[i].x1 == r.x1 && dirty[i].y1 == r.y0) {
                    dirty[i].y1 = r.y1;
                    joined = true;
                    break;
                }
            }
            if (!joined) {
                dirty[dirtyCount++] = r;
            }
            tx = end;
        }
    }
    return dirtyCount;
}
const PixelRect* dirtyRects() { return dirty; }
void setTileClip(const PixelRect& r) {
    tileX0 = std::clamp(r.x0, 0, W);
    tileY0 = std::clamp(r.y0, 0, H);
    tileX1 = std::clamp(r.x1, tileX0, W);
    tileY1 = std::clamp(r.y1, tileY0, H);
    applyClip();
}
void clearTileClip() {
    tileX0 = tileY0 = 0;
    tileX1 = W;
    tileY1 = H;
    applyClip();
}
void invalidateTiles() { allDirty = true; }
void copyLayer(const std::uint32_t* layer, std::uint64_t version) {
    Mix m;
    m.p(layer).u(std::uint32_t(version)).u(std::uint32_t(version >> 32));
    if (noteDraw(0, 0, W, H, m) || !layer) {
        return;
    }
    for (int y = clipY0; y < clipY1; ++y) {
        std::memcpy(canvas + y * W + clipX0, layer + y * W + clipX0, std::size_t(clipX1 - clipX0) * 4);
    }
}
bool canvasReady() {
    if (!canvas) {
        canvas = static_cast<std::uint32_t*>(std::calloc(W * H, sizeof(std::uint32_t)));
    }
    return canvas != nullptr;
}

void clear(Rgba c) {
    if (noteDraw(0, 0, W, H, Mix().u(1).c(c))) {
        return;
    }
    const std::uint32_t v = std::uint32_t(c.r << 16 | c.g << 8 | c.b);
    for (int y = clipY0; y < clipY1; ++y) {
        for (int x = clipX0; x < clipX1; ++x) {
            canvas[y * W + x] = v;
        }
    }
}

// ---------------------------------------------------------------- shapes
namespace {
// The cached coverage (0..255 a pixel) of a polygon in pixels, over its box
// within the canvas; null when it cannot be cached. `kind` keeps the keys of
// flat and image polygons apart.
Sampled* polygonCoverage(const float* pts, int n, float minY, float maxY, std::uint32_t kind) {
    float minX = 1e9f, maxX = -1e9f;
    Mix m;
    m.u(kind).u(std::uint32_t(n));
    for (int i = 0; i < n; ++i) {
        minX = std::min(minX, pts[i * 2]);
        maxX = std::max(maxX, pts[i * 2]);
        m.f(pts[i * 2]).f(pts[i * 2 + 1]);
    }
    if (Sampled* e = findSampled(m.h)) {
        return e;
    }
    const int bx0 = std::max(0, int(std::floor(minX))), bx1 = std::min(W, int(std::ceil(maxX)) + 1);
    const int by0 = std::max(0, int(std::floor(minY))), by1 = std::min(H, int(std::ceil(maxY)));
    Sampled* e = newSampled(m.h, bx0, by0, bx1 - bx0, by1 - by0, 1);
    if (!e) {
        return nullptr;
    }
    std::memset(e->px, 0, e->bytes);
    // Coverage of the whole polygon: spanCoverage clips to the clip, so widen it.
    const int saved[4] = {clipX0, clipY0, clipX1, clipY1};
    clipX0 = 0;
    clipX1 = W;
    for (int py = by0; py < by1; ++py) {
        int lo = W, hi = -1;
        for (int sub = 0; sub < 4; ++sub) {
            const float sy = float(py) + (float(sub) + 0.5f) * 0.25f;
            float xl = 1e9f, xr = -1e9f;
            for (int i = 0; i < n; ++i) {
                const float ax = pts[i * 2], ay = pts[i * 2 + 1];
                const float bx = pts[((i + 1) % n) * 2], by = pts[((i + 1) % n) * 2 + 1];
                if ((ay <= sy && by > sy) || (by <= sy && ay > sy)) {
                    const float x = ax + (sy - ay) * (bx - ax) / (by - ay);
                    xl = std::min(xl, x);
                    xr = std::max(xr, x);
                }
            }
            if (xr > xl) {
                spanCoverage(xl, xr, 0.25f, lo, hi);
            }
        }
        std::uint8_t* out = e->px + (py - by0) * e->w;
        for (int x = lo; x <= hi; ++x) {
            if (x >= bx0 && x < bx1) {
                out[x - bx0] = std::uint8_t(std::clamp(int(std::min(coverage[x], 1.0f) * 255.0f + 0.5f), 0, 255));
            }
            coverage[x] = 0;
        }
    }
    clipX0 = saved[0];
    clipX1 = saved[2];
    return e;
}
}  // namespace
void fillPolygon(const float* xy, int n, Rgba top, Rgba bottom, float gy0, float gy1) {
    if (n < 3) {
        return;
    }
    float pts[64];
    n = std::min(n, 32);
    float minY = 1e9f, maxY = -1e9f;
    for (int i = 0; i < n; ++i) {
        pts[i * 2] = xy[i * 2] * k;
        pts[i * 2 + 1] = xy[i * 2 + 1] * k;
        minY = std::min(minY, pts[i * 2 + 1]);
        maxY = std::max(maxY, pts[i * 2 + 1]);
    }
    if (dry) {
        float minX = 1e9f, maxX = -1e9f;
        Mix m;
        m.u(2).c(top).c(bottom).f(gy0).f(gy1).u(std::uint32_t(n));
        for (int i = 0; i < n; ++i) {
            minX = std::min(minX, pts[i * 2]);
            maxX = std::max(maxX, pts[i * 2]);
            m.f(pts[i * 2]).f(pts[i * 2 + 1]);
        }
        noteDraw(floorPx(minX) - 1, floorPx(minY) - 1, ceilPx(maxX) + 1, ceilPx(maxY) + 1, m);
        return;
    }
    const int py0 = std::max(clipY0, int(std::floor(minY))), py1 = std::min(clipY1, int(std::ceil(maxY)));
    const float g0 = gy0 * k, g1 = gy1 * k;
    if (Sampled* e = polygonCoverage(pts, n, minY, maxY, 2)) {
        for (int py = std::max(py0, e->y0); py < std::min(py1, e->y0 + e->h); ++py) {
            float t = g1 > g0 ? (float(py) + 0.5f - g0) / (g1 - g0) : 0.0f;
            t = std::clamp(t, 0.0f, 1.0f);
            const int r = int(top.r + (bottom.r - top.r) * t), g = int(top.g + (bottom.g - top.g) * t);
            const int b = int(top.b + (bottom.b - top.b) * t);
            const float a = (top.a + (bottom.a - top.a) * t) / 255.0f * globalAlpha / 255.0f;
            const std::uint8_t* cov = e->px + (py - e->y0) * e->w - e->x0;
            std::uint32_t* row = canvas + py * W;
            for (int x = std::max(clipX0, e->x0); x < std::min(clipX1, e->x0 + e->w); ++x) {
                if (cov[x]) {
                    blend(row[x], r, g, b, alpha256(a * float(cov[x])));
                }
            }
        }
        return;
    }
    for (int py = py0; py < py1; ++py) {
        int minX = W, maxX = -1;
        for (int s = 0; s < 4; ++s) {
            const float sy = float(py) + (float(s) + 0.5f) * 0.25f;
            float xl = 1e9f, xr = -1e9f;
            for (int i = 0; i < n; ++i) {
                const float ax = pts[i * 2], ay = pts[i * 2 + 1];
                const float bx = pts[((i + 1) % n) * 2], by = pts[((i + 1) % n) * 2 + 1];
                if ((ay <= sy && by > sy) || (by <= sy && ay > sy)) {
                    const float x = ax + (sy - ay) * (bx - ax) / (by - ay);
                    xl = std::min(xl, x);
                    xr = std::max(xr, x);
                }
            }
            if (xr > xl) {
                spanCoverage(xl, xr, 0.25f, minX, maxX);
            }
        }
        if (maxX < minX) {
            continue;
        }
        float t = g1 > g0 ? (float(py) + 0.5f - g0) / (g1 - g0) : 0.0f;
        t = std::clamp(t, 0.0f, 1.0f);
        const int r = int(top.r + (bottom.r - top.r) * t), g = int(top.g + (bottom.g - top.g) * t);
        const int b = int(top.b + (bottom.b - top.b) * t);
        const float a = (top.a + (bottom.a - top.a) * t) / 255.0f * globalAlpha;
        std::uint32_t* row = canvas + py * W;
        for (int x = std::max(minX, clipX0); x <= maxX && x < clipX1; ++x) {
            const float c = std::min(coverage[x], 1.0f);
            coverage[x] = 0;
            blend(row[x], r, g, b, alpha256(a * c));
        }
        for (int x = minX; x <= maxX; ++x) {
            coverage[x] = 0;
        }
    }
}
void fillRect(float x0, float y0, float x1, float y1, Rgba c) {
    const float p[8] = {x0, y0, x1, y0, x1, y1, x0, y1};
    fillPolygon(p, 4, c, c, y0, y1);
}
void fillRectVGrad(float x0, float y0, float x1, float y1, Rgba top, Rgba bottom) {
    const float p[8] = {x0, y0, x1, y0, x1, y1, x0, y1};
    fillPolygon(p, 4, top, bottom, y0, y1);
}
int chamferOutline(float x0, float y0, float x1, float y1, float ch, unsigned m, float* o) {
    int n = 0;
    auto add = [&](float x, float y) {
        o[n * 2] = x;
        o[n * 2 + 1] = y;
        ++n;
    };
    ch = std::max(0.0f, std::min(ch, std::min(x1 - x0, y1 - y0) * 0.5f));
    if (m & 1) { add(x0, y0 + ch); add(x0 + ch, y0); } else { add(x0, y0); }
    if (m & 2) { add(x1 - ch, y0); add(x1, y0 + ch); } else { add(x1, y0); }
    if (m & 4) { add(x1, y1 - ch); add(x1 - ch, y1); } else { add(x1, y1); }
    if (m & 8) { add(x0 + ch, y1); add(x0, y1 - ch); } else { add(x0, y1); }
    return n;
}
void fillChamfer(float x0, float y0, float x1, float y1, float ch, Rgba c, unsigned m) {
    float p[16];
    const int n = chamferOutline(x0, y0, x1, y1, ch, m, p);
    fillPolygon(p, n, c, c, y0, y1);
}
void fillChamferVGrad(float x0, float y0, float x1, float y1, float ch, Rgba top, Rgba bottom, unsigned m) {
    float p[16];
    const int n = chamferOutline(x0, y0, x1, y1, ch, m, p);
    fillPolygon(p, n, top, bottom, y0, y1);
}
void drawChamferFrame(float x0, float y0, float x1, float y1, float ch, float t, Rgba c, unsigned m) {
    float outer[16], inner[16];
    const int n = chamferOutline(x0, y0, x1, y1, ch, m, outer);
    chamferOutline(x0 + t, y0 + t, x1 - t, y1 - t, std::max(0.0f, ch - t * 0.414f), m, inner);
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        const float q[8] = {outer[i * 2], outer[i * 2 + 1], outer[j * 2], outer[j * 2 + 1],
                            inner[j * 2], inner[j * 2 + 1], inner[i * 2], inner[i * 2 + 1]};
        fillPolygon(q, 4, c, c, y0, y1);
    }
}
namespace {
template <class Cover>
void discLike(float cx, float cy, float outer, Rgba top, Rgba bottom, std::uint32_t kind, float inner, Cover cover) {
    cx *= k;
    cy *= k;
    const float r = outer * k;
    if (noteDraw(floorPx(cx - r - 1), floorPx(cy - r - 1), ceilPx(cx + r + 1), ceilPx(cy + r + 1),
                 Mix().u(3).f(cx).f(cy).f(r).c(top).c(bottom).u(kind).f(inner))) {
        return;
    }
    const int x0 = std::max(clipX0, int(std::floor(cx - r - 1))), x1 = std::min(clipX1, int(std::ceil(cx + r + 1)));
    const int y0 = std::max(clipY0, int(std::floor(cy - r - 1))), y1 = std::min(clipY1, int(std::ceil(cy + r + 1)));
    for (int y = y0; y < y1; ++y) {
        float t = r > 0 ? (float(y) + 0.5f - (cy - r)) / (2 * r) : 0;
        t = std::clamp(t, 0.0f, 1.0f);
        const int cr = int(top.r + (bottom.r - top.r) * t), cg = int(top.g + (bottom.g - top.g) * t);
        const int cb = int(top.b + (bottom.b - top.b) * t);
        const float ca = (top.a + (bottom.a - top.a) * t) / 255.0f * globalAlpha;
        for (int x = x0; x < x1; ++x) {
            const float dx = float(x) + 0.5f - cx, dy = float(y) + 0.5f - cy;
            const float c = cover(std::sqrt(dx * dx + dy * dy));
            if (c > 0) {
                blend(canvas[y * W + x], cr, cg, cb, alpha256(ca * c));
            }
        }
    }
}
}  // namespace
void fillDisc(float cx, float cy, float radius, Rgba c) { fillDiscVGrad(cx, cy, radius, c, c); }
void fillDiscVGrad(float cx, float cy, float radius, Rgba top, Rgba bottom) {
    const float r = radius * k;
    discLike(cx, cy, radius, top, bottom, 0, 0, [r](float d) { return std::clamp(r - d + 0.5f, 0.0f, 1.0f); });
}
void drawRing(float cx, float cy, float radius, float thickness, Rgba c) {
    const float r = radius * k, ri = (radius - thickness) * k;
    discLike(cx, cy, radius, c, c, 1, thickness, [r, ri](float d) {
        return std::clamp(r - d + 0.5f, 0.0f, 1.0f) * std::clamp(d - ri + 0.5f, 0.0f, 1.0f);
    });
}

// ---------------------------------------------------------------- images
namespace {
inline void sampleBilinear(const Image& im, float u, float v, bool wrap, float out[4]) {
    // u, v in texels; texel centres at +0.5
    u -= 0.5f;
    v -= 0.5f;
    int x0 = int(std::floor(u)), y0 = int(std::floor(v));
    const float fx = u - float(x0), fy = v - float(y0);
    int x1 = x0 + 1, y1 = y0 + 1;
    auto fixX = [&](int x) { return wrap ? ((x % im.width) + im.width) % im.width : std::clamp(x, 0, im.width - 1); };
    auto fixY = [&](int y) { return wrap ? ((y % im.height) + im.height) % im.height : std::clamp(y, 0, im.height - 1); };
    x0 = fixX(x0);
    x1 = fixX(x1);
    y0 = fixY(y0);
    y1 = fixY(y1);
    const std::uint8_t* a = im.pixels + (y0 * im.width + x0) * 4;
    const std::uint8_t* b = im.pixels + (y0 * im.width + x1) * 4;
    const std::uint8_t* c = im.pixels + (y1 * im.width + x0) * 4;
    const std::uint8_t* d = im.pixels + (y1 * im.width + x1) * 4;
    // Premultiplied filtering keeps transparent texels from darkening edges.
    const float wa = (1 - fx) * (1 - fy), wb = fx * (1 - fy), wc = (1 - fx) * fy, wd = fx * fy;
    const float A = a[3] * wa + b[3] * wb + c[3] * wc + d[3] * wd;
    for (int ch = 0; ch < 3; ++ch) {
        const float pm = a[ch] * a[3] * wa + b[ch] * b[3] * wb + c[ch] * c[3] * wc + d[ch] * d[3] * wd;
        out[ch] = A > 0.01f ? pm / A : (a[ch] * wa + b[ch] * wb + c[ch] * wc + d[ch] * wd);
    }
    out[3] = A;
}
inline void sampleArea(const Image& im, float u, float v, float du, float dv, bool wrap, bool point, float out[4]) {
    if (point) {
        int x = int(std::floor(u)), y = int(std::floor(v));
        x = wrap ? ((x % im.width) + im.width) % im.width : std::clamp(x, 0, im.width - 1);
        y = wrap ? ((y % im.height) + im.height) % im.height : std::clamp(y, 0, im.height - 1);
        const std::uint8_t* p = im.pixels + (y * im.width + x) * 4;
        for (int c = 0; c < 4; ++c) {
            out[c] = p[c];
        }
        return;
    }
    const int nx = std::clamp(int(std::ceil(std::fabs(du) - 0.01f)), 1, 4);
    const int ny = std::clamp(int(std::ceil(std::fabs(dv) - 0.01f)), 1, 4);
    if (nx == 1 && ny == 1) {
        sampleBilinear(im, u, v, wrap, out);
        return;
    }
    float sum[4] = {0, 0, 0, 0}, alphaSum = 0;
    for (int j = 0; j < ny; ++j) {
        for (int i = 0; i < nx; ++i) {
            float s[4];
            sampleBilinear(im, u + du * ((float(i) + 0.5f) / float(nx) - 0.5f), v + dv * ((float(j) + 0.5f) / float(ny) - 0.5f),
                           wrap, s);
            for (int c = 0; c < 3; ++c) {
                sum[c] += s[c] * s[3];
            }
            alphaSum += s[3];
        }
    }
    const float n = float(nx * ny);
    for (int c = 0; c < 3; ++c) {
        out[c] = alphaSum > 0.01f ? sum[c] / alphaSum : 0;
    }
    out[3] = alphaSum / n;
}
}  // namespace

void drawImage(const Image& im, float x0, float y0, float x1, float y1, Rgba black, Rgba white, float opacity,
               unsigned flags, float u0, float v0, float u1, float v1) {
    if (!im.valid() || x1 <= x0 || y1 <= y0) {
        return;
    }
    const float px0 = x0 * k, py0 = y0 * k, px1 = x1 * k, py1 = y1 * k;
    if (flags & mirrorX) {
        std::swap(u0, u1);
    }
    if (flags & mirrorY) {
        std::swap(v0, v1);
    }
    if (!warming && noteDraw(floorPx(px0), floorPx(py0), ceilPx(px1), ceilPx(py1),
                 Mix().u(4).p(im.pixels).u(std::uint32_t(im.width)).u(std::uint32_t(im.height)).f(px0).f(py0).f(px1).f(py1)
                     .c(black).c(white).f(opacity).u(flags).f(u0).f(v0).f(u1).f(v1))) {
        return;
    }
    const float du = (u1 - u0) * im.width / (px1 - px0), dv = (v1 - v0) * im.height / (py1 - py0);
    const int ix0 = std::max(clipX0, int(std::floor(px0))), ix1 = std::min(clipX1, int(std::ceil(px1)));
    const int iy0 = std::max(clipY0, int(std::floor(py0))), iy1 = std::min(clipY1, int(std::ceil(py1)));
    const float op = opacity * globalAlpha / 255.0f;
    if (ix1 <= ix0 || iy1 <= iy0) {
        return;
    }
    {
        // A Collection counter stretches the centre tenth of a plate across
        // its box. Only sample that slice, not the huge off-clip rectangle.
        // Use the logical clip, independent of which dirty tile repaints it.
        const int bx0 = std::max(userX0, floorPx(px0)), bx1 = std::min(userX1, ceilPx(px1));
        const int by0 = std::max(userY0, floorPx(py0)), by1 = std::min(userY1, ceilPx(py1));
        const std::uint64_t key = Mix().u(4).p(im.pixels).u(std::uint32_t(im.width)).u(std::uint32_t(im.height))
                                      .f(px0).f(py0).f(px1).f(py1).u(flags).f(u0).f(v0).f(u1).f(v1)
                                      .u(bx0).u(bx1).u(by0).u(by1).h;
        Sampled* e = findSampled(key);
        if (warming) {
            if (e) return;
            if (sampledOne) {
                moreSamples = true;
                return;
            }
        }
        if (!e) {
            if ((e = newSampled(key, bx0, by0, bx1 - bx0, by1 - by0, 5)) != nullptr) {
                for (int y = by0; y < by1; ++y) {
                    const float cy = std::min(float(y + 1), py1) - std::max(float(y), py0);
                    const float v = v0 * im.height + (float(y) + 0.5f - py0) * dv;
                    std::uint8_t* out = e->px + std::size_t(y - by0) * e->w * 5;
                    for (int x = bx0; x < bx1; ++x, out += 5) {
                        const float cx = std::min(float(x + 1), px1) - std::max(float(x), px0);
                        const float u = u0 * im.width + (float(x) + 0.5f - px0) * du;
                        float t[4];
                        sampleArea(im, u, v, du, dv, false, flags & nearest, t);
                        for (int c = 0; c < 4; ++c) {
                            out[c] = std::uint8_t(std::clamp(int(t[c] + 0.5f), 0, 255));
                        }
                        out[4] = std::uint8_t(std::clamp(int(std::clamp(cx * cy, 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255));
                    }
                }
            }
        }
        if (warming) {
            sampledOne = e != nullptr;
            return;
        }
        if (e) {
            const float scaleA = op / 255.0f;  // A is alpha times 255
            for (int y = std::max(iy0, e->y0); y < std::min(iy1, e->y0 + e->h); ++y) {
                const std::uint8_t* in = e->px + (std::size_t(y - e->y0) * e->w) * 5;
                std::uint32_t* row = canvas + y * W;
                for (int x = std::max(ix0, e->x0); x < std::min(ix1, e->x0 + e->w); ++x) {
                    const std::uint8_t* t = in + (x - e->x0) * 5;
                    const int A = black.a * 255 + (white.a - black.a) * t[3];
                    const float a = float(A) * scaleA * float(t[4]) / 255.0f;
                    if (a <= 0.002f) {
                        continue;
                    }
                    blend(row[x], lerp255(black.r, white.r, t[0]), lerp255(black.g, white.g, t[1]),
                          lerp255(black.b, white.b, t[2]), alpha256(a));
                }
            }
            return;
        }
    }
    for (int y = iy0; y < iy1; ++y) {
        const float cy = std::min(float(y + 1), py1) - std::max(float(y), py0);
        const float v = v0 * im.height + (float(y) + 0.5f - py0) * dv;
        for (int x = ix0; x < ix1; ++x) {
            const float cx = std::min(float(x + 1), px1) - std::max(float(x), px0);
            const float u = u0 * im.width + (float(x) + 0.5f - px0) * du;
            float t[4];
            sampleArea(im, u, v, du, dv, false, flags & nearest, t);
            const float a = (black.a + (white.a - black.a) * t[3] / 255.0f) * op * std::clamp(cx * cy, 0.0f, 1.0f);
            if (a <= 0.002f) {
                continue;
            }
            blend(canvas[y * W + x], int(black.r + (white.r - black.r) * t[0] / 255.0f),
                  int(black.g + (white.g - black.g) * t[1] / 255.0f), int(black.b + (white.b - black.b) * t[2] / 255.0f),
                  alpha256(a));
        }
    }
}
void fillPolygonImage(const float* xy, int n, const Image& im, float ix0, float iy0, float ix1, float iy1, Rgba black,
                      Rgba white, float opacity) {
    if (!im.valid() || n < 3 || ix1 <= ix0 || iy1 <= iy0) {
        return;
    }
    float pts[64];
    n = std::min(n, 32);
    float minY = 1e9f, maxY = -1e9f;
    for (int i = 0; i < n; ++i) {
        pts[i * 2] = xy[i * 2] * k;
        pts[i * 2 + 1] = xy[i * 2 + 1] * k;
        minY = std::min(minY, pts[i * 2 + 1]);
        maxY = std::max(maxY, pts[i * 2 + 1]);
    }
    if (dry) {
        float minX = 1e9f, maxX = -1e9f;
        Mix m;
        m.u(5).p(im.pixels).f(ix0).f(iy0).f(ix1).f(iy1).c(black).c(white).f(opacity).u(std::uint32_t(n));
        for (int i = 0; i < n; ++i) {
            minX = std::min(minX, pts[i * 2]);
            maxX = std::max(maxX, pts[i * 2]);
            m.f(pts[i * 2]).f(pts[i * 2 + 1]);
        }
        noteDraw(floorPx(minX) - 1, floorPx(minY) - 1, ceilPx(maxX) + 1, ceilPx(maxY) + 1, m);
        return;
    }
    const float px0 = ix0 * k, py0 = iy0 * k;
    const float du = im.width / ((ix1 - ix0) * k), dv = im.height / ((iy1 - iy0) * k);
    const float op = opacity * globalAlpha / 255.0f;
    const int ry0 = std::max(clipY0, int(std::floor(minY))), ry1 = std::min(clipY1, int(std::ceil(maxY)));
    if (Sampled* cov = polygonCoverage(pts, n, minY, maxY, 5)) {
        // The texels under the polygon's box, cached apart from its coverage.
        const std::uint64_t key = Mix().u(6).p(im.pixels).f(px0).f(py0).f(du).f(dv).u(std::uint32_t(cov->x0))
                                      .u(std::uint32_t(cov->y0)).u(std::uint32_t(cov->w)).u(std::uint32_t(cov->h)).h;
        Sampled* tex = findSampled(key);
        if (!tex && (tex = newSampled(key, cov->x0, cov->y0, cov->w, cov->h, 4)) != nullptr) {
            for (int y = 0; y < tex->h; ++y) {
                const float v = (float(tex->y0 + y) + 0.5f - py0) * dv;
                std::uint8_t* out = tex->px + std::size_t(y) * tex->w * 4;
                for (int x = 0; x < tex->w; ++x, out += 4) {
                    const float u = (float(tex->x0 + x) + 0.5f - px0) * du;
                    float t[4];
                    sampleArea(im, u, v, du, dv, false, false, t);
                    for (int c = 0; c < 4; ++c) {
                        out[c] = std::uint8_t(std::clamp(int(t[c] + 0.5f), 0, 255));
                    }
                }
            }
        }
        // `cov` may have been evicted by `tex`'s allocation: look it up again.
        cov = polygonCoverage(pts, n, minY, maxY, 5);
        if (tex && cov && cov->x0 == tex->x0 && cov->y0 == tex->y0 && cov->w == tex->w && cov->h == tex->h) {
            const float scaleA = op / 255.0f;  // A is alpha times 255
            for (int y = std::max(ry0, cov->y0); y < std::min(ry1, cov->y0 + cov->h); ++y) {
                const std::uint8_t* c = cov->px + std::size_t(y - cov->y0) * cov->w;
                const std::uint8_t* tx = tex->px + std::size_t(y - tex->y0) * tex->w * 4;
                std::uint32_t* row = canvas + y * W;
                for (int x = std::max(clipX0, cov->x0); x < std::min(clipX1, cov->x0 + cov->w); ++x) {
                    const int i = x - cov->x0;
                    if (!c[i]) {
                        continue;
                    }
                    const std::uint8_t* t = tx + i * 4;
                    const int A = black.a * 255 + (white.a - black.a) * t[3];
                    const float a = float(A) * scaleA * float(c[i]) / 255.0f;
                    if (a > 0.002f) {
                        blend(row[x], lerp255(black.r, white.r, t[0]), lerp255(black.g, white.g, t[1]),
                              lerp255(black.b, white.b, t[2]), alpha256(a));
                    }
                }
            }
            return;
        }
    }
    for (int py = ry0; py < ry1; ++py) {
        int minX = W, maxX = -1;
        for (int s = 0; s < 4; ++s) {
            const float sy = float(py) + (float(s) + 0.5f) * 0.25f;
            float xl = 1e9f, xr = -1e9f;
            for (int i = 0; i < n; ++i) {
                const float ax = pts[i * 2], ay = pts[i * 2 + 1];
                const float bx = pts[((i + 1) % n) * 2], by = pts[((i + 1) % n) * 2 + 1];
                if ((ay <= sy && by > sy) || (by <= sy && ay > sy)) {
                    const float x = ax + (sy - ay) * (bx - ax) / (by - ay);
                    xl = std::min(xl, x);
                    xr = std::max(xr, x);
                }
            }
            if (xr > xl) {
                spanCoverage(xl, xr, 0.25f, minX, maxX);
            }
        }
        if (maxX < minX) {
            continue;
        }
        const float v = (float(py) + 0.5f - py0) * dv;
        std::uint32_t* row = canvas + py * W;
        for (int x = std::max(minX, clipX0); x <= maxX && x < clipX1; ++x) {
            const float c = std::min(coverage[x], 1.0f);
            const float u = (float(x) + 0.5f - px0) * du;
            float t[4];
            sampleArea(im, u, v, du, dv, false, false, t);
            const float a = (black.a + (white.a - black.a) * t[3] / 255.0f) * op * c;
            if (a > 0.002f) {
                blend(row[x], int(black.r + (white.r - black.r) * t[0] / 255.0f),
                      int(black.g + (white.g - black.g) * t[1] / 255.0f),
                      int(black.b + (white.b - black.b) * t[2] / 255.0f), alpha256(a));
            }
        }
        for (int x = minX; x <= maxX; ++x) {
            coverage[x] = 0;
        }
    }
}
void drawImage(const Image& im, float x0, float y0, float x1, float y1, float opacity, unsigned flags) {
    drawImage(im, x0, y0, x1, y1, rgba(0, 0, 0, 0), rgba(255, 255, 255, 255), opacity, flags);
}
void tileImage(const Image& im, float x0, float y0, float x1, float y1, float ox, float oy, float tileW, float tileH,
               Rgba black, Rgba white, float opacity) {
    if (!im.valid() || tileW <= 0 || tileH <= 0) {
        return;
    }
    if (noteDraw(floorPx(x0 * k), floorPx(y0 * k), ceilPx(x1 * k), ceilPx(y1 * k),
                 Mix().u(6).p(im.pixels).f(x0).f(y0).f(x1).f(y1).f(ox).f(oy).f(tileW).f(tileH).c(black).c(white).f(opacity))) {
        return;
    }
    const float du = im.width / (tileW * k), dv = im.height / (tileH * k);
    const int ix0 = std::max(clipX0, int(std::floor(x0 * k))), ix1 = std::min(clipX1, int(std::ceil(x1 * k)));
    const int iy0 = std::max(clipY0, int(std::floor(y0 * k))), iy1 = std::min(clipY1, int(std::ceil(y1 * k)));
    const float op = opacity * globalAlpha / 255.0f;
    for (int y = iy0; y < iy1; ++y) {
        const float v = (float(y) + 0.5f - oy * k) * dv;
        for (int x = ix0; x < ix1; ++x) {
            const float u = (float(x) + 0.5f - ox * k) * du;
            float t[4];
            sampleArea(im, u, v, du, dv, true, false, t);
            const float a = (black.a + (white.a - black.a) * t[3] / 255.0f) * op;
            blend(canvas[y * W + x], int(black.r + (white.r - black.r) * t[0] / 255.0f),
                  int(black.g + (white.g - black.g) * t[1] / 255.0f), int(black.b + (white.b - black.b) * t[2] / 255.0f),
                  alpha256(a));
        }
    }
}

// ---------------------------------------------------------------- text
Font& gameFont() { return font; }
float textWidth(const char* text, float size) {
    if (!font.ready || !text) {
        return 0;
    }
    const float s = size * k / float(font.cellH);
    float w = 0;
    for (const char* c = text; *c; ++c) {
        w += font.glyphs[std::uint8_t(*c)].advance * s;
    }
    return w / k;
}
float fittedTextSize(float size, float minSize, float maxWidth, const char* text) {
    while (size > minSize && textWidth(text, size) > maxWidth) {
        size -= 0.5f;
    }
    return std::max(size, minSize);
}
namespace {
// Glyph coverage at one pixel scale, built on first use: every glyph is
// snapped to whole pixels, so its coverage depends only on the character and
// the scale, and a repaint reads one byte a pixel instead of area-sampling the
// 24-pixel cell again (text with an outline is drawn nine times).
struct GlyphScale {
    float s = 0;
    int w = 0, h = 0;
    unsigned used = 0;
    std::uint8_t* coverage[256] = {};
    bool built[256] = {};
};
constexpr int GLYPH_SCALES = 12;
GlyphScale glyphScales[GLYPH_SCALES];
unsigned glyphClock = 0;

GlyphScale& glyphScale(float s) {
    GlyphScale* oldest = &glyphScales[0];
    for (auto& g : glyphScales) {
        if (g.s == s) {
            g.used = ++glyphClock;
            return g;
        }
        if (g.used < oldest->used) {
            oldest = &g;
        }
    }
    for (auto*& c : oldest->coverage) {
        std::free(c);
        c = nullptr;
    }
    std::memset(oldest->built, 0, sizeof(oldest->built));
    oldest->s = s;
    oldest->w = int(std::ceil(font.cellW * s));
    oldest->h = int(std::ceil(font.cellH * s));
    oldest->used = ++glyphClock;
    return *oldest;
}

const std::uint8_t* glyphCoverage(GlyphScale& scale, const FontGlyph& g, int code) {
    if (scale.built[code]) {
        return scale.coverage[code];
    }
    scale.built[code] = true;
    auto* out = static_cast<std::uint8_t*>(std::malloc(std::size_t(scale.w) * scale.h));
    if (!out) {
        return nullptr;
    }
    const float footprint = 1.0f / scale.s;
    for (int y = 0; y < scale.h; ++y) {
        for (int xx = 0; xx < scale.w; ++xx) {
            // Area-average the source cell texels under this pixel.
            const float sx0 = xx * footprint, sy0 = y * footprint;
            const float sx1 = sx0 + footprint, sy1 = sy0 + footprint;
            float sum = 0;
            for (int ty = int(sy0); ty < int(std::ceil(sy1)) && ty < font.cellH; ++ty) {
                const float wy = std::min(sy1, float(ty + 1)) - std::max(sy0, float(ty));
                for (int tx = int(sx0); tx < int(std::ceil(sx1)) && tx < font.cellW; ++tx) {
                    const float wx = std::min(sx1, float(tx + 1)) - std::max(sx0, float(tx));
                    sum += g.mask[ty * font.cellW + tx] * wx * wy;
                }
            }
            const float cov = sum / (footprint * footprint);
            out[y * scale.w + xx] = std::uint8_t(std::clamp(int(cov + 0.5f), 0, 255));
        }
    }
    scale.coverage[code] = out;
    return out;
}

void drawGlyphs(const char* text, float x, float baseline, float size, Rgba color, float dx, float dy, TextAlign align) {
    if (!font.ready || !text) {
        return;
    }
    const float s = size * k / float(font.cellH);
    float pen = x * k + dx;
    if (align != alignLeft) {
        const float w = textWidth(text, size) * k;
        pen -= align == alignCenter ? w * 0.5f : w;
    }
    const float top = std::round(baseline * k - float(font.ascent) * s + dy);
    if (dry) {
        const float width = textWidth(text, size) * k;
        const int h = int(std::ceil(font.cellH * s)), cw = int(std::ceil(font.cellW * s));
        noteDraw(floorPx(pen) - cw, int(top) - 1, ceilPx(pen + width) + cw, int(top) + h + 1,
                 Mix().u(7).str(text).f(pen).f(top).f(s).c(color));
        return;
    }
    const int a256 = alpha256(color.a / 255.0f * globalAlpha);
    GlyphScale& scale = glyphScale(s);
    for (const char* c = text; *c; ++c) {
        const int code = std::uint8_t(*c);
        const FontGlyph& g = font.glyphs[code];
        if (g.mask) {
            // The pen keeps its fraction; each glyph snaps to a whole pixel, so the
            // rounding error spreads evenly instead of piling up per letter.
            const int gx = int(std::round(pen + float(g.left) * s));
            const std::uint8_t* cov = glyphCoverage(scale, g, code);
            if (cov) {
                const int y0 = std::max(0, clipY0 - int(top)), y1 = std::min(scale.h, clipY1 - int(top));
                const int x0 = std::max(0, clipX0 - gx), x1 = std::min(scale.w, clipX1 - gx);
                for (int y = y0; y < y1; ++y) {
                    const std::uint8_t* row = cov + y * scale.w;
                    std::uint32_t* out = canvas + (int(top) + y) * W + gx;
                    for (int xx = x0; xx < x1; ++xx) {
                        if (row[xx]) {
                            blend(out[xx], color.r, color.g, color.b, (a256 * (row[xx] + (row[xx] >> 7))) >> 8);
                        }
                    }
                }
            }
        }
        pen += g.advance * s;
    }
}
}  // namespace
void drawText(const char* text, float x, float baseline, float size, Rgba color, TextAlign align) {
    drawGlyphs(text, x, baseline, size, color, 0, 0, align);
}
void drawTextOutlined(const char* text, float x, float baseline, float size, Rgba color, Rgba outline, float ow,
                      TextAlign align) {
    const float o = std::max(1.0f, std::round(ow * k));
    const float ring[8][2] = {{-o, 0}, {o, 0}, {0, -o}, {0, o}, {-o, -o}, {o, -o}, {-o, o}, {o, o}};
    for (const auto& r : ring) {
        drawGlyphs(text, x, baseline, size, outline, r[0], r[1], align);
    }
    drawGlyphs(text, x, baseline, size, color, 0, 0, align);
}

// ---------------------------------------------------------------- output
void present(int level, bool full) {
#if defined(__3DS__)
    auto* fb = reinterpret_cast<std::uint16_t*>(gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, nullptr, nullptr));
    if (!fb || !canvas) {
        return;
    }
    level = std::clamp(level, 0, 256);
    static int shownLevel = -1;
    full = full || level != shownLevel;
    shownLevel = level;
    for (int t = 0; t < TILES; ++t) {
        if (!full && !tileUnpresented[t]) {
            continue;
        }
        tileUnpresented[t] = false;
        const int x0 = (t % TILES_X) * TILE_W, y0 = (t / TILES_X) * TILE_H;
        for (int x = x0; x < x0 + TILE_W; ++x) {
            std::uint16_t* column = fb + x * H;
            for (int y = y0; y < y0 + TILE_H; ++y) {
                const std::uint32_t p = canvas[y * W + x];
                const int r = (((p >> 16) & 255) * level) >> 8, g = (((p >> 8) & 255) * level) >> 8,
                          b = ((p & 255) * level) >> 8;
                column[H - 1 - y] = std::uint16_t((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
            }
        }
    }
    GSPGPU_FlushDataCache(fb, W * H * 2);
#else
    (void)level;
    (void)full;
#endif
}

}  // namespace dusk::native::lower
