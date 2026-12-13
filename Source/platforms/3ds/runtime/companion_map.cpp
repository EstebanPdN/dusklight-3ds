#include "companion_pages.hpp"
#include "companion_widgets.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#if defined(__3DS__)
#include <3ds.h>
#endif

// MAP page: the map raster store (filled on the game thread by
// companion_map_game.cpp, swapped in under its own lock) and all of the page's
// drawing (painter thread, Mac preview). Port of companion_pages.cpp:194-310
// (floor markers, hollow arrow, Reset and Ooccoo plates), :400-562 (dungeon
// view), :855-1150 (warp and floor tabs, floor picker, placeholders) and
// :1154-1257 (field view), drawn from a CPU raster instead of the game's GPU
// map textures. No game headers: everything comes from the Snapshot or the store.
namespace dusk::companion {
using namespace dusk::native::lower;
using namespace layout;
using namespace maplayout;

namespace {
constexpr float TAU = 6.28318531f;
constexpr int RS = MAP_RASTER, HS = MAP_RASTER / 2;  // raster side, half-resolution trim side
constexpr int SCREEN_W = 320, SCREEN_H = 240;

// ------------------------------------------------------------ raster store
struct Picture {
    std::uint8_t* pix = nullptr;  // RS x RS palette indices
    float cx = 0, cz = 0, cmPerPx = 1;
    std::uint64_t used = 0;  // colour groups present
    std::uint32_t serial = 0;
    std::uint16_t tag = 0;
    bool valid = false;
};
struct Store {
    Picture shown;                 // sampled by the painter, under `lock`
    Picture work;                  // filled by the game thread
    std::uint8_t* trim = nullptr;  // HS x HS chamfer distances, 3 units per half-resolution pixel
    std::uint64_t lastUsed = 0;
    std::uint32_t serial = 0;
    std::uint8_t back = 0;
    bool active = false, trimArmed = false, pending = false, dropPending = false;
    float inv = 1;  // raster pixels per cm of the picture being filled
#if defined(__3DS__)
    LightLock lock;
    Store() { LightLock_Init(&lock); }
#endif
};
Store gStore;
// Pattern levels (MAP_PATTERNS x 16 x 16), from the heap on first use.
std::uint8_t* gPatterns = nullptr;
std::uint8_t gPatternW[MAP_PATTERNS] = {}, gPatternH[MAP_PATTERNS] = {};

void lockStore() {
#if defined(__3DS__)
    LightLock_Lock(&gStore.lock);
#endif
}
void unlockStore() {
#if defined(__3DS__)
    LightLock_Unlock(&gStore.lock);
#endif
}
bool tryLockStore() {
#if defined(__3DS__)
    return LightLock_TryLock(&gStore.lock) == 0;
#else
    return true;
#endif
}
// Both pictures and the trim plane in one block (about 330 KB), allocated once.
bool ensureStore() {
    if (gStore.work.pix) {
        return true;
    }
    auto* block = static_cast<std::uint8_t*>(std::malloc(std::size_t(2 * RS * RS + HS * HS)));
    if (!block) {
        return false;
    }
    gStore.work.pix = block;
    gStore.shown.pix = block + RS * RS;
    gStore.trim = block + 2 * RS * RS;
    return true;
}
inline void markUsed(int index) { gStore.work.used |= std::uint64_t(1) << ((index & 255) >> 2); }
// World cm to raster pixels, clamped so far-away vertices stay finite integers.
inline float rasterX(float x) {
    return std::clamp((x - gStore.work.cx) * gStore.inv + RS * 0.5f, -100000.0f, 100000.0f);
}
inline float rasterY(float z) {
    return std::clamp((z - gStore.work.cz) * gStore.inv + RS * 0.5f, -100000.0f, 100000.0f);
}
inline void fillSpan(int j, float xa, float xb, std::uint8_t c) {
    if (xa > xb) {
        std::swap(xa, xb);
    }
    const int i0 = std::max(0, int(std::ceil(std::max(xa, -2.0f) - 0.5f)));
    const int i1 = std::min(RS - 1, int(std::ceil(std::min(xb, float(RS + 2)) - 0.5f)) - 1);
    if (i0 <= i1) {
        std::memset(gStore.work.pix + j * RS + i0, c, std::size_t(i1 - i0 + 1));
    }
}
// Pixel-centre rule, so the triangles of one strip neither overlap nor leave gaps.
void fillTriangle(float x0, float y0, float x1, float y1, float x2, float y2, std::uint8_t c) {
    if (std::max({x0, x1, x2}) < 0 || std::min({x0, x1, x2}) > RS || std::max({y0, y1, y2}) < 0 ||
        std::min({y0, y1, y2}) > RS) {
        return;
    }
    if (y1 < y0) {
        std::swap(x0, x1);
        std::swap(y0, y1);
    }
    if (y2 < y0) {
        std::swap(x0, x2);
        std::swap(y0, y2);
    }
    if (y2 < y1) {
        std::swap(x1, x2);
        std::swap(y1, y2);
    }
    if (!(y2 - y0 > 1e-5f)) {
        return;
    }
    const float d02 = (x2 - x0) / (y2 - y0);
    const float d01 = y1 - y0 > 1e-5f ? (x1 - x0) / (y1 - y0) : 0.0f;
    const float d12 = y2 - y1 > 1e-5f ? (x2 - x1) / (y2 - y1) : 0.0f;
    const int j0 = std::max(0, int(std::ceil(y0 - 0.5f)));
    const int j1 = std::min(RS - 1, int(std::ceil(y2 - 0.5f)) - 1);
    for (int j = j0; j <= j1; ++j) {
        const float yc = float(j) + 0.5f;
        const float xa = x0 + d02 * (yc - y0);
        const float xb = yc < y1 ? x0 + d01 * (yc - y0) : x1 + d12 * (yc - y1);
        fillSpan(j, xa, xb, c);
    }
}
void fillRasterDisc(float cx, float cy, float r, std::uint8_t c) {
    if (cx + r < 0 || cx - r > RS || cy + r < 0 || cy - r > RS) {
        return;
    }
    const int j0 = std::max(0, int(std::ceil(cy - r - 0.5f)));
    const int j1 = std::min(RS - 1, int(std::ceil(cy + r - 0.5f)) - 1);
    for (int j = j0; j <= j1; ++j) {
        const float dy = float(j) + 0.5f - cy, w2 = r * r - dy * dy;
        if (w2 > 0) {
            const float w = std::sqrt(w2);
            fillSpan(j, cx - w, cx + w, c);
        }
    }
}
void fillSegment(float ax, float ay, float bx, float by, float hw, std::uint8_t c) {
    const float dx = bx - ax, dy = by - ay, len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-4f) {
        return;
    }
    const float nx = -dy / len * hw, ny = dx / len * hw;
    fillTriangle(ax + nx, ay + ny, bx + nx, by + ny, bx - nx, by - ny, c);
    fillTriangle(ax + nx, ay + ny, bx - nx, by - ny, ax - nx, ay - ny, c);
}
// Clips a segment to the box [lo, hi]^2 (Liang-Barsky); false when it misses.
bool clipSegment(float& ax, float& ay, float& bx, float& by, float lo, float hi) {
    float t0 = 0, t1 = 1;
    const float dx = bx - ax, dy = by - ay;
    const float p[4] = {-dx, dx, -dy, dy}, q[4] = {ax - lo, hi - ax, ay - lo, hi - ay};
    for (int i = 0; i < 4; ++i) {
        if (std::fabs(p[i]) < 1e-9f) {
            if (q[i] < 0) {
                return false;
            }
            continue;
        }
        const float t = q[i] / p[i];
        if (p[i] < 0) {
            t0 = std::max(t0, t);
        } else {
            t1 = std::min(t1, t);
        }
        if (t0 > t1) {
            return false;
        }
    }
    const float x0 = ax, y0 = ay;
    ax = x0 + dx * t0;
    ay = y0 + dy * t0;
    bx = x0 + dx * t1;
    by = y0 + dy * t1;
    return true;
}
// Two-pass 3-4 chamfer distance over the trim plane (saturating at 255).
void chamferPasses(std::uint8_t* d) {
    for (int y = 0; y < HS; ++y) {
        std::uint8_t* row = d + y * HS;
        const std::uint8_t* up = y > 0 ? row - HS : nullptr;
        for (int x = 0; x < HS; ++x) {
            int v = row[x];
            if (up) {
                v = std::min(v, up[x] + 3);
                if (x > 0) v = std::min(v, up[x - 1] + 4);
                if (x < HS - 1) v = std::min(v, up[x + 1] + 4);
            }
            if (x > 0) v = std::min(v, row[x - 1] + 3);
            row[x] = std::uint8_t(std::min(v, 255));
        }
    }
    for (int y = HS - 1; y >= 0; --y) {
        std::uint8_t* row = d + y * HS;
        const std::uint8_t* down = y < HS - 1 ? row + HS : nullptr;
        for (int x = HS - 1; x >= 0; --x) {
            int v = row[x];
            if (down) {
                v = std::min(v, down[x] + 3);
                if (x > 0) v = std::min(v, down[x - 1] + 4);
                if (x < HS - 1) v = std::min(v, down[x + 1] + 4);
            }
            if (x < HS - 1) v = std::min(v, row[x + 1] + 3);
            row[x] = std::uint8_t(std::min(v, 255));
        }
    }
}

// ------------------------------------------------------------ painter helpers
struct PxRect {
    int x0, y0, x1, y1;
};
// A logical rect inside the current clip, in whole pixels (the canvas' own rounding).
PxRect clipPx(float x0, float y0, float x1, float y1) {
    const float k = scale();
    int c[4];
    effectiveClip(c);  // the page's clip within the tile being repainted
    auto px = [k](float v) { return int(std::floor(v * k + 0.5f)); };
    return {std::max(px(x0), c[0]), std::max(px(y0), c[1]), std::min(px(x1), c[2]), std::min(px(y1), c[3])};
}
// Tiled repaints (lower_canvas.hpp): everything the map's own pixel writers
// read, summed once per page draw.
std::uint64_t gMapHash = 0;
std::uint64_t mixHash(std::uint64_t h, const void* data, std::size_t size) {
    const auto* b = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        h = (h ^ b[i]) * 1099511628211ull;
    }
    return h;
}
std::uint64_t mixHash(std::uint64_t h, std::initializer_list<float> values) {
    for (float v : values) {
        h = mixHash(h, &v, sizeof(v));
    }
    return h;
}
// The pixel box of a logical rectangle, for noteDirect.
bool noteMap(float x0, float y0, float x1, float y1, std::uint64_t hash) {
    const float k = scale();
    return noteDirect(int(std::floor(x0 * k)) - 1, int(std::floor(y0 * k)) - 1, int(std::ceil(x1 * k)) + 1,
                      int(std::ceil(y1 * k)) + 1, hash);
}
// Four premultiplied samples (alpha 0..256 each) over a canvas pixel.
inline void blendSum(std::uint32_t& dst, int sr, int sg, int sb, int sa) {
    if (sa <= 0) {
        return;
    }
    if (sa >= 1024) {
        dst = std::uint32_t((std::min(255, sr >> 10)) << 16 | (std::min(255, sg >> 10)) << 8 | std::min(255, sb >> 10));
        return;
    }
    const int ia = 1024 - sa;
    const int r = (int((dst >> 16) & 255) * ia + sr) >> 10;
    const int g = (int((dst >> 8) & 255) * ia + sg) >> 10;
    const int b = (int(dst & 255) * ia + sb) >> 10;
    dst = std::uint32_t(std::min(r, 255) << 16 | std::min(g, 255) << 8 | std::min(b, 255));
}
// The snapshot palette as premultiplied colours per index (group = index >> 2).
struct Lut {
    std::uint16_t c[256][4];
};
void buildLut(const MapSnapshot& m, Lut& lut) {
    const float op = alpha() * 256.0f / 255.0f;
    for (int i = 0; i < 256; ++i) {
        const int g = i >> 2;
        const std::uint32_t v = g < MAP_PALETTE ? m.palette[g] : 0;
        const int a = std::clamp(int(float(v & 255) * op + 0.5f), 0, 256);
        lut.c[i][0] = std::uint16_t((v >> 24) * a);
        lut.c[i][1] = std::uint16_t(((v >> 16) & 255) * a);
        lut.c[i][2] = std::uint16_t(((v >> 8) & 255) * a);
        lut.c[i][3] = std::uint16_t(a);
    }
}
Rgba paletteColor(const MapSnapshot& m, int index) {
    const int g = (index & 255) >> 2;
    return g < MAP_PALETTE ? hex(m.palette[g]) : TRANSPARENT;
}
const Image* mapImage(int kind) {
    const auto fn = assets().icon;
    return fn ? fn(ICON_EXTRA_BASE + MAP_ICON_KEY0 + kind) : nullptr;
}
inline float toU(const MapSnapshot& m, float sqX, float x) { return sqX + SQ * 0.5f + (x - m.viewX) / m.cmPerUnit; }
inline float toV(const MapSnapshot& m, float z) { return SQ_Y + SQ * 0.5f + (z - m.viewZ) / m.cmPerUnit; }
inline bool onSquare(float sqX, float u, float v) { return u >= sqX && u <= sqX + SQ && v >= SQ_Y && v <= SQ_Y + SQ; }
inline float angleRad(int s16) { return float(s16) * TAU / 65536.0f; }

// The shown raster, mapped through the snapshot's view (2x2 samples per pixel).
void blitRaster(const MapSnapshot& m, float sqX, const Lut& lut) {
    if (noteMap(sqX, SQ_Y, sqX + SQ, SQ_Y + SQ, mixHash(gMapHash, {1.0f, sqX}))) {
        return;
    }
    lockStore();
    const Picture& p = gStore.shown;
    if (p.valid && p.pix && p.tag == mapRasterTag(m.dungeon, m.floor) && p.cmPerPx > 0 && m.cmPerUnit > 0) {
        const float k = scale();
        const PxRect r = clipPx(sqX, SQ_Y, sqX + SQ, SQ_Y + SQ);
        if (r.x1 > r.x0 && r.y1 > r.y0) {
            std::int16_t col[2 * SCREEN_W], row[2 * SCREEN_H];
            const float s = m.cmPerUnit / p.cmPerPx;  // raster pixels per canvas unit
            const float ox = (m.viewX - p.cx) / p.cmPerPx + RS * 0.5f, cu = sqX + SQ * 0.5f;
            const float oy = (m.viewZ - p.cz) / p.cmPerPx + RS * 0.5f, cv = SQ_Y + SQ * 0.5f;
            for (int x = r.x0; x < r.x1; ++x) {
                for (int t = 0; t < 2; ++t) {
                    const float u = (float(x) + 0.25f + 0.5f * float(t)) / k;
                    const float f = ox + (u - cu) * s;
                    col[2 * (x - r.x0) + t] = u >= sqX && u < sqX + SQ && f >= 0 && f < RS ? std::int16_t(f) : -1;
                }
            }
            for (int y = r.y0; y < r.y1; ++y) {
                for (int t = 0; t < 2; ++t) {
                    const float v = (float(y) + 0.25f + 0.5f * float(t)) / k;
                    const float f = oy + (v - cv) * s;
                    row[2 * (y - r.y0) + t] = v >= SQ_Y && v < SQ_Y + SQ && f >= 0 && f < RS ? std::int16_t(f) : -1;
                }
            }
            std::uint32_t* out = pixels();
            for (int y = r.y0; y < r.y1; ++y) {
                const int ra = row[2 * (y - r.y0)], rb = row[2 * (y - r.y0) + 1];
                const std::uint8_t* la = ra >= 0 ? p.pix + ra * RS : nullptr;
                const std::uint8_t* lb = rb >= 0 ? p.pix + rb * RS : nullptr;
                if (!la && !lb) {
                    continue;
                }
                for (int x = r.x0; x < r.x1; ++x) {
                    const int ca = col[2 * (x - r.x0)], cb = col[2 * (x - r.x0) + 1];
                    int sr = 0, sg = 0, sb = 0, sa = 0;
                    auto add = [&](const std::uint8_t* line, int c) {
                        if (line && c >= 0) {
                            const std::uint16_t* e = lut.c[line[c]];
                            sr += e[0];
                            sg += e[1];
                            sb += e[2];
                            sa += e[3];
                        }
                    };
                    add(la, ca);
                    add(la, cb);
                    add(lb, ca);
                    add(lb, cb);
                    blendSum(out[y * SCREEN_W + x], sr, sg, sb, sa);
                }
            }
        }
    }
    unlockStore();
}

// One of the game's 4-level field markers (drawTreasure's CI rule: level 1 is
// index 0, level L >= 2 is color + 4L), upright, side in canvas units.
void patternIcon(float cu, float cv, float side, int pattern, int color, const Lut& lut) {
    if (pattern < 0 || pattern >= MAP_PATTERNS || !gPatterns || !gPatternW[pattern] || side <= 0) {
        return;
    }
    const int pw = gPatternW[pattern], ph = gPatternH[pattern];
    const std::uint8_t* lv = gPatterns + pattern * 256;
    const float k = scale(), x0 = cu - side * 0.5f, y0 = cv - side * 0.5f;
    if (noteMap(x0, y0, x0 + side, y0 + side,
                mixHash(gMapHash, {2.0f, cu, cv, side, float(pattern), float(color)}))) {
        return;
    }
    const PxRect r = clipPx(x0, y0, x0 + side, y0 + side);
    std::uint32_t* out = pixels();
    for (int y = r.y0; y < r.y1; ++y) {
        for (int x = r.x0; x < r.x1; ++x) {
            int sr = 0, sg = 0, sb = 0, sa = 0;
            for (int t = 0; t < 4; ++t) {
                const float u = ((float(x) + 0.25f + 0.5f * float(t & 1)) / k - x0) / side;
                const float v = ((float(y) + 0.25f + 0.5f * float(t >> 1)) / k - y0) / side;
                if (u < 0 || v < 0 || u >= 1 || v >= 1) {
                    continue;
                }
                const int level = lv[int(v * float(ph)) * pw + int(u * float(pw))];
                if (!level) {
                    continue;
                }
                const std::uint16_t* e = lut.c[level == 1 ? 0 : (color + 4 * level) & 255];
                sr += e[0];
                sg += e[1];
                sb += e[2];
                sa += e[3];
            }
            blendSum(out[y * SCREEN_W + x], sr, sg, sb, sa);
        }
    }
}

// Premultiplied bilinear tap, clamped to the edge (texel centres at +0.5).
void sampleImage(const Image& im, float u, float v, float acc[4]) {
    u -= 0.5f;
    v -= 0.5f;
    const int x0 = int(std::floor(u)), y0 = int(std::floor(v));
    const float fx = u - float(x0), fy = v - float(y0);
    const float w[4] = {(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
    for (int i = 0; i < 4; ++i) {
        const int x = std::clamp(x0 + (i & 1), 0, im.width - 1), y = std::clamp(y0 + (i >> 1), 0, im.height - 1);
        const std::uint8_t* p = im.pixels + (y * im.width + x) * 4;
        const float a = float(p[3]) * w[i];
        acc[0] += float(p[0]) * a;
        acc[1] += float(p[1]) * a;
        acc[2] += float(p[2]) * a;
        acc[3] += a;
    }
}
// `im` stretched to a size x size square centred on (cu, cv), turned the way
// J2D turns the game's map icons: offset (x, y) lands at (x c + y s, -x s + y c).
void rotatedImage(const Image& im, float cu, float cv, float size, float angle, float opacity) {
    if (!im.valid() || size <= 0) {
        return;
    }
    const float k = scale(), c = std::cos(angle), s = std::sin(angle), half = size * 0.5f;
    const float ext = half * (std::fabs(c) + std::fabs(s));
    {
        const void* pixelsAt = im.pixels;
        if (noteMap(cu - ext, cv - ext, cu + ext, cv + ext,
                    mixHash(mixHash(0, &pixelsAt, sizeof(pixelsAt)), {3.0f, cu, cv, size, angle, opacity}))) {
            return;
        }
    }
    const PxRect r = clipPx(cu - ext, cv - ext, cu + ext, cv + ext);
    const float tx = float(im.width) / size, ty = float(im.height) / size, op = opacity * alpha();
    std::uint32_t* out = pixels();
    for (int y = r.y0; y < r.y1; ++y) {
        for (int x = r.x0; x < r.x1; ++x) {
            float acc[4] = {0, 0, 0, 0};
            for (int t = 0; t < 4; ++t) {
                const float dx = (float(x) + 0.25f + 0.5f * float(t & 1)) / k - cu;
                const float dy = (float(y) + 0.25f + 0.5f * float(t >> 1)) / k - cv;
                const float lx = dx * c - dy * s, ly = dx * s + dy * c;
                if (std::fabs(lx) >= half || std::fabs(ly) >= half) {
                    continue;
                }
                sampleImage(im, (lx + half) * tx, (ly + half) * ty, acc);
            }
            if (acc[3] <= 0.5f) {
                continue;
            }
            const int a = int(acc[3] * 0.25f * op * 256.0f / 255.0f + 0.5f);
            const float inv = 1.0f / acc[3];
            const int sr = int(acc[0] * inv) * a, sg = int(acc[1] * inv) * a, sb = int(acc[2] * inv) * a;
            blendSum(out[y * SCREEN_W + x], sr * 4, sg * 4, sb * 4, std::min(a, 256) * 4);
        }
    }
}
// Hollow player arrow for a floor Link is not on (companion_pages.cpp:219-259).
void hollowArrow(float cu, float cv, float size, float angle, float thickness, Rgba color) {
    const float h = size * 0.5f, c = std::cos(angle), s = std::sin(angle);
    const float local[3][2] = {{0.0f, h}, {-h * 0.62f, -h * 0.72f}, {h * 0.62f, -h * 0.72f}};
    float pts[3][2];
    for (int i = 0; i < 3; ++i) {
        pts[i][0] = cu + local[i][0] * c + local[i][1] * s;
        pts[i][1] = cv - local[i][0] * s + local[i][1] * c;
    }
    for (int i = 0; i < 3; ++i) {
        const float ax = pts[i][0], ay = pts[i][1], bx = pts[(i + 1) % 3][0], by = pts[(i + 1) % 3][1];
        const float dx = bx - ax, dy = by - ay, len = std::sqrt(dx * dx + dy * dy);
        if (len < 0.001f) {
            continue;
        }
        const float nx = -dy / len * thickness * 0.5f, ny = dx / len * thickness * 0.5f;
        const float quad[8] = {ax + nx, ay + ny, bx + nx, by + ny, bx - nx, by - ny, ax - nx, ay - ny};
        fillPolygon(quad, 4, color, color, 0, 1);
    }
}
// The field's player/restart cursor (renderingPlusDoorAndCursor_c::drawCursor):
// a palette-coloured triangle, outlined dark so it reads on any room colour.
void fieldCursor(const MapSnapshot& m, float cu, float cv, int angle, int index) {
    const float a = angleRad(angle), c = std::cos(a), s = std::sin(a), sc = m.cursorScale;
    const float off[3][2] = {{0, 400}, {-200, -240}, {200, -240}};
    float p[6];
    for (int i = 0; i < 3; ++i) {
        const float lx = off[i][0] * sc, ly = off[i][1] * sc;
        p[2 * i] = cu + lx * c + ly * s;
        p[2 * i + 1] = cv - lx * s + ly * c;
    }
    // Grow about the incentre by about one pixel for the outline.
    const float la = std::hypot(p[4] - p[2], p[5] - p[3]), lb = std::hypot(p[0] - p[4], p[1] - p[5]);
    const float lc = std::hypot(p[2] - p[0], p[3] - p[1]), per = la + lb + lc;
    if (per > 0.01f) {
        const float ix = (la * p[0] + lb * p[2] + lc * p[4]) / per, iy = (la * p[1] + lb * p[3] + lc * p[5]) / per;
        const float area = std::fabs((p[2] - p[0]) * (p[5] - p[1]) - (p[4] - p[0]) * (p[3] - p[1])) * 0.5f;
        const float rin = 2 * area / per;
        if (rin > 0.01f) {
            const float g = (rin + 1.1f / scale()) / rin;
            float q[6];
            for (int i = 0; i < 3; ++i) {
                q[2 * i] = ix + (p[2 * i] - ix) * g;
                q[2 * i + 1] = iy + (p[2 * i + 1] - iy) * g;
            }
            fillPolygon(q, 3, rgba(0, 0, 0, 170), rgba(0, 0, 0, 170), 0, 1);
        }
    }
    const Rgba col = paletteColor(m, index);
    fillPolygon(p, 3, col, col, 0, 1);
}

// The tab-plate button (drawTabPlate, companion_gfx.cpp:1110): the plate art
// stretched over the rect, cream when selected.
void tabPlate(float x0, float y0, float x1, float y1, bool selected) {
    const Image& plate = assets().plate;
    if (!plate.valid()) {
        fillRect(x0, y0, x1, y1, selected ? rgba(200, 192, 172) : rgba(52, 49, 43, 230));
        return;
    }
    drawImage(plate, x0, y0, x1, y1, selected ? hex(0x726C60FF) : hex(0x1A1814FF),
              selected ? hex(0xF4EEDEFF) : hex(0x5A5448FF), selected ? 1.0f : 230.0f / 255.0f);
}
void zoomPlate(float x0, float x1, bool plus, bool enabled) {
    tabPlate(x0, BTN_Y0, x1, BTN_Y1, false);
    const Rgba c = enabled ? TEXT_MAIN : withAlpha(TEXT_DIM, 80);
    const float cx = (x0 + x1) * 0.5f, cy = (BTN_Y0 + BTN_Y1) * 0.5f, arm = 6.5f, bar = 1.6f;
    fillRect(cx - arm, cy - bar, cx + arm, cy + bar, c);
    if (plus) {
        fillRect(cx - bar, cy - arm, cx + bar, cy - bar, c);
        fillRect(cx - bar, cy + bar, cx + bar, cy + arm, c);
    }
}
constexpr float BTN_BASELINE = BTN_Y1 - 8;
void ooccooButton(const Snapshot& s) {
    const MapSnapshot& m = s.map;
    if (!m.ooccoo) {
        return;
    }
    tabPlate(OOCCOO_X0, BTN_Y0, OOCCOO_X1, BTN_Y1, false);
    // The inventory icon, which tells Sr. (0x25) from Jr. (0x27); the dmap one cannot.
    icon(m.ooccooJr ? 0x27 : 0x25, OOCCOO_X0 + 3, BTN_Y0 + 3, 20);
    const char* label = m.ooccooJr ? "Ooccoo Jr." : "Ooccoo";
    const float lx0 = OOCCOO_X0 + 26, lx1 = OOCCOO_X1 - 4;
    drawText(label, (lx0 + lx1) * 0.5f, BTN_BASELINE, TEXT_S, TEXT_DIM, alignCenter);
}
void mapButtons(const Snapshot& s) {
    const MapSnapshot& m = s.map;
    ooccooButton(s);
    zoomPlate(ZOOM_OUT_X0, ZOOM_OUT_X1, false, m.canZoomOut);
    zoomPlate(ZOOM_IN_X0, ZOOM_IN_X1, true, m.canZoomIn);
    tabPlate(RESET_X0, BTN_Y0, RESET_X1, BTN_Y1, m.viewMoved);
    drawText("Reset", (RESET_X0 + RESET_X1) * 0.5f, BTN_BASELINE, TEXT_S, m.viewMoved ? TEXT_TAB_ACTIVE : TEXT_DIM,
             alignCenter);
}
// Equip/warp refusals (companion_pages.cpp:1429), above the button row here.
void mapCaption(const Snapshot& s) {
    if (s.ui.messageFrames <= 0 || !s.ui.message[0]) {
        return;
    }
    const float w = textWidth(s.ui.message, TEXT_S);
    fillRect(CAPTION_X - 4, CAPTION_Y - 12, CAPTION_X + w + 4, CAPTION_Y + 4, CHIP);
    drawText(s.ui.message, CAPTION_X, CAPTION_Y, TEXT_S, s.ui.messageWarn ? TEXT_WARN : TEXT_MAIN);
}
void placeholder(const char* text) {
    drawText(text, (WX0 + WX1) * 0.5f, (WY0 + WY1) * 0.5f + 6, TEXT_M, TEXT_DIM, alignCenter);
}

void fieldOverlays(const MapSnapshot& m, float sqX, const Lut& lut) {
    auto icons = [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            const MapIcon& ic = m.icons[i];
            if (ic.kind >= MAP_PATTERN) {
                patternIcon(toU(m, sqX, ic.x), toV(m, ic.z), float(ic.size) * m.texelUnits, ic.kind - MAP_PATTERN,
                            ic.color, lut);
            }
        }
    };
    const int count = std::min<int>(m.iconCount, MAP_ICONS), before = std::min<int>(m.iconsBeforeLink, count);
    if (m.restart) {
        fieldCursor(m, toU(m, sqX, m.restartX), toV(m, m.restartZ), m.restartAngle, m.restartColor);
    }
    icons(0, before);
    if (m.link) {
        fieldCursor(m, toU(m, sqX, m.linkX), toV(m, m.linkZ), m.linkAngle, 0x78);
    }
    icons(before, count);
}

void dungeonOverlays(const MapSnapshot& m, float sqX) {
    if (m.fade > 0) {
        fillRect(sqX, SQ_Y, sqX + SQ, SQ_Y + SQ, rgba(0, 0, 0, int(230.0f * std::min(1.0f, m.fade))));
    }
    constexpr float ICON = 24;
    const int count = std::min<int>(m.iconCount, MAP_ICONS);
    for (int i = 0; i < count; ++i) {
        const MapIcon& ic = m.icons[i];
        const float u = toU(m, sqX, ic.x), v = toV(m, ic.z);
        if (ic.kind >= MAP_IMAGE_KINDS || !onSquare(sqX, u, v)) {
            continue;  // markers whose spot is off the shown floor are not drawn (never pinned to the edge)
        }
        const Image* im = mapImage(ic.kind);
        if (!im || !im->valid()) {
            continue;
        }
        if (ic.kind == MAP_LIGHT_DROP) {
            drawImage(*im, u - ICON * 0.5f, v - ICON * 0.5f, u + ICON * 0.5f, v + ICON * 0.5f, hex(0x00F0AA00),
                      hex(0xFFFFE6FF));
        } else if (ic.rot != 0) {
            rotatedImage(*im, u, v, ICON, angleRad(ic.rot), 1.0f);
        } else {
            drawImage(*im, u - ICON * 0.5f, v - ICON * 0.5f, u + ICON * 0.5f, v + ICON * 0.5f);
        }
    }
    if (!m.link) {
        return;
    }
    const float u = toU(m, sqX, m.linkX), v = toV(m, m.linkZ);
    if (!onSquare(sqX, u, v)) {
        return;  // panned off Link: no arrow pretending he is on the border
    }
    const float a = angleRad(m.linkAngle);
    const Image* arrow = mapImage(MAP_LINK);
    if (m.linkHere && arrow && arrow->valid()) {
        rotatedImage(*arrow, u, v, 30, a, 1.0f);
    } else {
        hollowArrow(u, v, 30, a, 2.0f, rgba(236, 214, 96, 235));
    }
}

// ------------------------------------------------------------ floors and warp
const char* floorName(const MapSnapshot& m, int floor, char* fallback, int cap) {
    const int i = floor + 5;
    if (i >= 0 && i < MAP_FLOORS && m.floorName[i][0]) {
        return m.floorName[i];
    }
    if (floor < 0) {
        std::snprintf(fallback, std::size_t(cap), "B%d", -floor);
    } else {
        std::snprintf(fallback, std::size_t(cap), "%dF", floor + 1);
    }
    return fallback;
}
// Link's face on his floor, the boss mark on the boss floor (companion_pages.cpp:194).
void floorMarks(const Snapshot& s, float tx, float ty, float tw, float th, int floor, float size) {
    const MapSnapshot& m = s.map;
    if (m.linkFloor != MAP_NO_FLOOR && floor == m.linkFloor) {
        const Image& face = s.wolf && assets().faceWolf.valid() ? assets().faceWolf : assets().faceLink;
        if (face.valid()) {
            drawImage(face, tx + 2, ty + th * 0.5f - size * 0.5f, tx + 2 + size, ty + th * 0.5f + size * 0.5f);
        }
    }
    if (m.bossFloor != MAP_NO_FLOOR && floor == m.bossFloor) {
        const Image* boss = mapImage(MAP_BOSS_MARK);
        if (!boss || !boss->valid()) {
            boss = mapImage(MAP_BOSS);
        }
        if (boss && boss->valid()) {
            const float bs = size * 0.875f;
            drawImage(*boss, tx + tw - bs - 2, ty + th * 0.5f - bs * 0.5f, tx + tw - 2, ty + th * 0.5f + bs * 0.5f);
        }
    }
}
void floorRow(const Snapshot& s, float x0, float y0, float x1, float y1, int floor) {
    const MapSnapshot& m = s.map;
    const bool viewed = floor == m.floor;
    const int bit = floor + 5;
    const bool has = bit >= 0 && bit < MAP_FLOORS && (m.floorAvail >> bit & 1) != 0;
    const bool here = m.linkFloor != MAP_NO_FLOOR && floor == m.linkFloor;
    chamferPlate(x0, y0, x1, y1, 12, viewed, 1 | 8);
    if (!viewed) {
        drawChamferFrame(x0, y0, x1, y1, 12, 1.5f, here ? rgba(233, 206, 142) : COL_FRAME, 1 | 8);
    }
    char buf[8];
    drawText(floorName(m, floor, buf, sizeof(buf)), (x0 + x1) * 0.5f, (y0 + y1) * 0.5f + 6, TEXT_S,
             viewed ? TEXT_TAB_ACTIVE : has ? TEXT_DIM : hex(0x6E685AFF), alignCenter);
    floorMarks(s, x0, y0, x1 - x0, y1 - y0, floor, 26);
    if (!has && !viewed) {
        fillRect(x0, y0, x1, y1, rgba(18, 17, 14, 122));  // unmapped floors: shown, not selectable
    }
}
// The context tab grows into the floor list (drawFloorColumn, companion_pages.cpp:978).
void floorPicker(const Snapshot& s) {
    const MapSnapshot& m = s.map;
    const int count = floorCount(m.topFloor, m.bottomFloor);
    if (count <= 1 || m.pickT <= 0) {
        return;
    }
    const float t = std::min(1.0f, m.pickT), a0 = alpha();
    int sel = 0;
    for (int i = 0; i < count; ++i) {
        if (m.topFloor - i == m.floor) {
            sel = i;
        }
    }
    const float top = listTop(count, sel);
    const float listH = float(count) * ROW_H + float(count - 1) * ROW_GAP;
    // The whole left column goes inert under one slab while picking.
    setAlpha(a0 * t);
    fillChamferVGrad(0, TOPBAR_H, ROW_X1, H, 0, rgba(52, 50, 46), rgba(31, 30, 27), 0);
    setAlpha(a0);
    const float bedY0 = (ROW_Y0 - ROW_PAD) + ((top - ROW_PAD) - (ROW_Y0 - ROW_PAD)) * t;
    const float bedY1 = (ROW_Y0 + ROW_H + ROW_PAD) + ((top + listH + ROW_PAD) - (ROW_Y0 + ROW_H + ROW_PAD)) * t;
    fillChamfer(ROW_X0, bedY0, ROW_X1, bedY1, 10, COL_WINDOW, 1 | 8);
    drawChamferFrame(ROW_X0, bedY0, ROW_X1, bedY1, 10, 1.5f, COL_FRAME, 1 | 8);
    for (int i = 0; i < count; ++i) {
        const int floor = m.topFloor - i;
        const float ry = rowY(top, i, t);
        setAlpha(a0 * (floor == m.floor ? 1.0f : t));  // the viewed row IS the tab: solid from the start
        floorRow(s, ROW_X0, ry, ROW_X1, ry + ROW_H, floor);
    }
    setAlpha(a0);
}
void floorTab(const Snapshot& s) {
    const MapSnapshot& m = s.map;
    char buf[8];
    drawText(floorName(m, m.floor, buf, sizeof(buf)), (CTX_X0 + CTX_X1) * 0.5f, (CTX_Y0 + CTX_Y1) * 0.5f + 6, TEXT_S,
             TEXT_TAB_ACTIVE, alignCenter);
    floorMarks(s, CTX_X0, CTX_Y0, CTX_X1 - CTX_X0, CTX_Y1 - CTX_Y0, m.floor, 26);
}
// Portal glyph + "Warp" (drawWarpTab, companion_pages.cpp:855); nothing before M_021.
void warpTab(const Snapshot& s) {
    const MapSnapshot& m = s.map;
    if (!m.warpUnlocked) {
        return;
    }
    constexpr float ICON = 28, GAP = 5;
    const char* label = "Warp";
    const float tw = CTX_X1 - CTX_X0, th = CTX_Y1 - CTX_Y0;
    const float groupW = ICON + GAP + textWidth(label, TEXT_S);
    const float gx = CTX_X0 + (tw - groupW) * 0.5f, cy = CTX_Y0 + th * 0.5f;
    if (const Image* portal = mapImage(MAP_PORTAL)) {
        drawImage(*portal, gx, cy - ICON * 0.5f, gx + ICON, cy + ICON * 0.5f,
                  m.warpClickable && !m.portalsShown ? 1.0f : 130.0f / 255.0f);
    }
    drawText(label, gx + ICON + GAP, cy + 5, TEXT_S, m.warpClickable ? TEXT_TAB_ACTIVE : TEXT_DIM);
}
}  // namespace

// ------------------------------------------------------------ raster API (game thread)
bool mapRasterBegin(float centerX, float centerZ, float cmPerPixel, std::uint8_t back, std::uint16_t tag) {
    gStore.active = false;
    if (!(cmPerPixel > 0) || !std::isfinite(centerX) || !std::isfinite(centerZ) || !ensureStore()) {
        return false;
    }
    Picture& w = gStore.work;
    gStore.pending = false;  // an unsent picture is superseded by this one
    w.cx = centerX;
    w.cz = centerZ;
    w.cmPerPx = cmPerPixel;
    w.tag = tag;
    w.valid = false;
    w.used = 0;
    gStore.back = back;
    gStore.inv = 1.0f / cmPerPixel;
    gStore.trimArmed = false;
    gStore.active = true;
    std::memset(w.pix, back, std::size_t(RS * RS));
    markUsed(back);
    return true;
}
void mapRasterStrip(const float* xz, int n, std::uint8_t index) {
    if (!gStore.active || n < 3) {
        return;
    }
    markUsed(index);
    for (int i = 0; i + 2 < n; ++i) {
        fillTriangle(rasterX(xz[2 * i]), rasterY(xz[2 * i + 1]), rasterX(xz[2 * i + 2]), rasterY(xz[2 * i + 3]),
                     rasterX(xz[2 * i + 4]), rasterY(xz[2 * i + 5]), index);
    }
}
void mapRasterLine(const float* xz, int n, float widthCm, std::uint8_t index, bool round) {
    if (!gStore.active || n < 2 || !(widthCm > 0)) {
        return;
    }
    markUsed(index);
    const float hw = std::max(widthCm * gStore.inv, 1.42f) * 0.5f;
    const bool joints = round || hw * 2 > 2.5f;  // GX lines have no joins; wide ones get discs so corners stay closed
    float px = rasterX(xz[0]), py = rasterY(xz[1]);
    if (round) {
        fillRasterDisc(px, py, hw, index);
    }
    for (int i = 1; i < n; ++i) {
        const float qx = rasterX(xz[2 * i]), qy = rasterY(xz[2 * i + 1]);
        fillSegment(px, py, qx, qy, hw, index);
        if (round || (joints && i < n - 1)) {
            fillRasterDisc(qx, qy, hw, index);
        }
        px = qx;
        py = qy;
    }
}
void mapRasterPattern(float x, float z, float halfCm, float angle, int pattern, std::uint8_t index) {
    if (!gStore.active || pattern < 0 || pattern >= MAP_PATTERNS || !gPatterns || !gPatternW[pattern]) {
        return;
    }
    const float cx = rasterX(x), cy = rasterY(z), h = halfCm * gStore.inv;
    if (!(h > 0.25f)) {
        return;
    }
    const float c = std::cos(angle), s = std::sin(angle), ext = h * (std::fabs(c) + std::fabs(s));
    const int i0 = std::max(0, int(std::floor(cx - ext))), i1 = std::min(RS - 1, int(std::ceil(cx + ext)));
    const int j0 = std::max(0, int(std::floor(cy - ext))), j1 = std::min(RS - 1, int(std::ceil(cy + ext)));
    const int pw = gPatternW[pattern], ph = gPatternH[pattern];
    const std::uint8_t* lv = gPatterns + pattern * 256;
    for (int j = j0; j <= j1; ++j) {
        for (int i = i0; i <= i1; ++i) {
            const float dx = float(i) + 0.5f - cx, dy = float(j) + 0.5f - cy;
            // Inverse of the door's ZrotM: local (x, z) lands at (x c - z s, x s + z c).
            const float u = ((dx * c + dy * s) / (2 * h) + 0.5f) * float(pw);
            const float v = ((-dx * s + dy * c) / (2 * h) + 0.5f) * float(ph);
            if (u < 0 || v < 0 || u >= float(pw) || v >= float(ph)) {
                continue;
            }
            const int level = lv[int(v) * pw + int(u)];
            if (level) {
                const std::uint8_t out = std::uint8_t(index + 4 * level);
                gStore.work.pix[j * RS + i] = out;
                markUsed(out);
            }
        }
    }
}
void mapRasterTrimSeed(const float* xz, int n) {
    if (!gStore.active || n < 2) {
        return;
    }
    if (!gStore.trimArmed) {
        std::memset(gStore.trim, 255, std::size_t(HS * HS));
        gStore.trimArmed = true;
    }
    for (int i = 1; i < n; ++i) {
        float ax = rasterX(xz[2 * i - 2]) * 0.5f, ay = rasterY(xz[2 * i - 1]) * 0.5f;
        float bx = rasterX(xz[2 * i]) * 0.5f, by = rasterY(xz[2 * i + 1]) * 0.5f;
        if (!clipSegment(ax, ay, bx, by, 0.0f, float(HS) - 0.001f)) {
            continue;
        }
        const int steps = int(std::max(std::fabs(bx - ax), std::fabs(by - ay)) * 2.0f) + 1;
        for (int k = 0; k <= steps; ++k) {
            const float t = float(k) / float(steps);
            const int cx = int(ax + (bx - ax) * t), cy = int(ay + (by - ay) * t);
            if (cx >= 0 && cx < HS && cy >= 0 && cy < HS) {
                gStore.trim[cy * HS + cx] = 0;
            }
        }
    }
}
void mapRasterTrimResolve(const float* halfCm, const std::uint8_t* index, int bands) {
    if (!gStore.active || !gStore.trimArmed || bands <= 0) {
        return;
    }
    gStore.trimArmed = false;
    chamferPasses(gStore.trim);
    // Distance units (a third of a half-resolution pixel) to the narrowest band
    // that reaches them: the narrower passes are drawn over the wider ones.
    const float unitCm = 2.0f * gStore.work.cmPerPx / 3.0f;
    std::int16_t lut[256];
    for (int d = 0; d < 256; ++d) {
        lut[d] = -1;
        for (int b = 0; b < bands && d < 255; ++b) {
            if (halfCm[b] > 0 && float(d) <= halfCm[b] / unitCm) {
                lut[d] = index[b];
            }
        }
    }
    for (int b = 0; b < bands; ++b) {
        markUsed(index[b]);
    }
    const std::uint8_t back = gStore.back;
    std::uint8_t* pix = gStore.work.pix;
    for (int j = 0; j < RS; ++j) {
        const std::uint8_t* t = gStore.trim + (j >> 1) * HS;
        std::uint8_t* row = pix + j * RS;
        for (int i = 0; i < RS; ++i) {
            const int v = lut[t[i >> 1]];
            if (v >= 0 && row[i] == back) {
                row[i] = std::uint8_t(v);
            }
        }
    }
}
bool mapRasterEnd() {
    if (!gStore.active) {
        return false;
    }
    gStore.active = false;
    Picture& w = gStore.work;
    w.valid = true;
    w.serial = ++gStore.serial;
    if (w.serial == 0) {
        w.serial = ++gStore.serial;
    }
    gStore.lastUsed = w.used;
    gStore.pending = true;
    return mapRasterFlush();
}
bool mapRasterFlush() {
    if (!gStore.pending && !gStore.dropPending) {
        return false;
    }
    if (!tryLockStore()) {
        return false;  // the painter is sampling: next frame
    }
    bool swapped = false;
    if (gStore.pending) {
        std::swap(gStore.shown, gStore.work);
        gStore.work.valid = false;
        gStore.pending = false;
        swapped = true;
    } else {
        gStore.shown.valid = false;
    }
    gStore.dropPending = false;
    unlockStore();
    return swapped;
}
void mapRasterDrop() {
    gStore.active = false;
    gStore.pending = false;
    gStore.work.valid = false;
    gStore.lastUsed = 0;
    gStore.dropPending = true;
    mapRasterFlush();
}
bool mapRasterUsed(std::uint8_t index) { return (gStore.lastUsed >> (index >> 2) & 1) != 0; }
std::uint32_t mapRasterSerial() { return gStore.shown.valid && !gStore.dropPending ? gStore.shown.serial : 0; }
void mapSetPattern(int pattern, const Image& image) {
    if (pattern < 0 || pattern >= MAP_PATTERNS || !image.valid() || image.width > 16 || image.height > 16 ||
        gPatternW[pattern]) {
        return;
    }
    if (!gPatterns) {
        gPatterns = static_cast<std::uint8_t*>(std::calloc(MAP_PATTERNS, 256));
        if (!gPatterns) {
            return;
        }
    }
    std::uint8_t* out = gPatterns + pattern * 256;
    for (int i = 0; i < image.width * image.height; ++i) {
        out[i] = std::uint8_t((image.pixels[i * 4] + 8) / 17);  // I4 intensity, decoded as level * 17
    }
    gPatternH[pattern] = std::uint8_t(image.height);
    gPatternW[pattern] = std::uint8_t(image.width);  // last: the painter tests it
}

// ------------------------------------------------------------ page (painter thread)
void drawMapPage(const Snapshot& s) {
    const MapSnapshot& m = s.map;
    {
        std::uint64_t h = mixHash(1469598103934665603ull, &m, sizeof(m));
        lockStore();
        const Picture& p = gStore.shown;
        const std::uint32_t shown[3] = {p.serial, p.tag, std::uint32_t(p.valid) | (gStore.dropPending ? 2u : 0u)};
        const void* pix = p.pix;
        unlockStore();
        h = mixHash(h, shown, sizeof(shown));
        gMapHash = mixHash(h, &pix, sizeof(pix));
    }
    switch (m.mode) {
    case MapMode::field:
    case MapMode::dungeon: {
        const float sqX = m.dungeon ? SQ_X_DUNGEON : SQ_X_FIELD;
        Lut lut;
        buildLut(m, lut);
        float clip[4];
        getClip(clip);
        setClip(std::max(clip[0], sqX), std::max(clip[1], SQ_Y), std::min(clip[2], sqX + SQ),
                std::min(clip[3], SQ_Y + SQ));
        blitRaster(m, sqX, lut);
        if (m.dungeon) {
            dungeonOverlays(m, sqX);
        } else {
            fieldOverlays(m, sqX, lut);
        }
        setClip(clip[0], clip[1], clip[2], clip[3]);
        mapButtons(s);
        break;
    }
    case MapMode::loading:
        placeholder("Loading map...");
        ooccooButton(s);  // Jr. lives out here
        break;
    case MapMode::none:
        placeholder("No map for this area");
        ooccooButton(s);
        break;
    case MapMode::onMain: placeholder("View Map on Main Screen"); break;
    case MapMode::loadingFloor:
        placeholder("Loading floor map...");
        ooccooButton(s);
        break;
    }
    mapCaption(s);
}
void drawMapOverlay(const Snapshot& s) {
    if (s.map.dungeon) {
        floorTab(s);
        floorPicker(s);
    } else {
        warpTab(s);
    }
}
Context mapContext(const Snapshot& s, bool& clickable) {
    if (s.map.dungeon) {
        clickable = true;
        return Context::floor;
    }
    clickable = s.map.warpUnlocked && s.map.warpClickable;
    return Context::warp;  // an empty plate until M_021 (the overlay draws nothing then)
}
const char* mapContextLabel(const Snapshot&) { return ""; }  // the overlay draws the tab's content

}  // namespace dusk::companion
