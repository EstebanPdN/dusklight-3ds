// Property tests of HUD rows of docs/INVARIANTS.md:
//
// I-HUD-12: the widescreen scale of an 'n_43' pane is applied once. Tools/3ds/test_hud_rows.py
//   copies the two blocks of J2DPane::draw that apply it (a child pane: the first row of its
//   position matrix scaled around the concatenation, then restored; a root pane: mScaleX and
//   mTranslateX changed around makeMatrix, then restored) into j2d_pane_widescreen.inc, and this
//   file runs that text over random panes (rotated, sheared, scaled), parents, ortho widths, user
//   infos and graf types, drawing each pane several times. Checked bit for bit: the position
//   matrix, mScaleX and mTranslateX are what they were before every draw; the global matrix equals
//   the parent's times the position matrix with its first row's linear part scaled once by
//   608 / ortho width (n_43 under an ortho graf) or not at all; every draw gives the same global
//   matrix. Built without DUSK_TARGET_3DS (the desktop restore of the first column, the Alpha 26
//   bug) the same test must find the drift (the runner checks that it does).
//
// I-HUD-13: features::maskText() and features::text() (runtime/perf_features.hpp) never write
//   past their textBytes buffers and never cut a name. Proved for every mask: the longest output
//   of each is the all-on one (the length only grows with the mask), and that one fits (a
//   static_assert here, and the one this batch added beside textBytes; text() also lists the
//   `More` names). Run under ASan over every
//   single-bit mask, the all-on mask and random masks and switch states, against a reference
//   string built with std::string.
#include "../runtime/perf_features.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {
struct Random {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return unsigned(next() % n); }
    float unit() { return float(next() >> 40) / float(1u << 24); }
};
int failures = 0;
void fail(const char* row, const char* what, std::uint64_t seed, unsigned step, double a, double b) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE %s %s seed=%llu step=%u values=%.9g %.9g\n", row, what, static_cast<unsigned long long>(seed), step, a, b);
}
}  // namespace

// ---- I-HUD-12: the J2DPane::draw blocks, on host stand-ins ----
using f32 = float;
using u64 = std::uint64_t;
using Mtx = f32[3][4];
namespace JGeometry {
template <class T> struct TVec2 { T x, y; };
template <class T> struct TBox2 { TVec2<T> i, f; };
}  // namespace JGeometry
inline void MTXConcat(const Mtx a, const Mtx b, Mtx ab) {
    Mtx t;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            t[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c] + (c == 3 ? a[r][3] : 0.0f);
        }
    }
    std::memcpy(ab, t, sizeof(Mtx));
}
inline void MTXCopy(const Mtx a, Mtx b) { std::memcpy(b, a, sizeof(Mtx)); }
struct J2DGrafContext {
    int type;
    int getGrafType() const { return type; }
};
struct J2DOrthoGraph : J2DGrafContext {
    JGeometry::TBox2<f32> bounds, ortho;
    JGeometry::TBox2<f32>* getBounds() { return &bounds; }
    const JGeometry::TBox2<f32>* getOrtho() const { return &ortho; }
};
struct Pane {
    Mtx mPositionMtx, mGlobalMtx;
    f32 mScaleX, mTranslateX, mTranslateY = 0;
    struct Bounds { void addPos(JGeometry::TVec2<f32>) {} } mGlobalBounds, mClipRect;
    unsigned char mAlpha = 255, mColorAlpha = 255;
    u64 info;
    // makeMatrix(x, y) of a root pane: what it was given (the scale and translation in effect).
    f32 madeScaleX = 0, madeTranslateX = 0;
    u64 getUserInfo() const { return info; }
    void makeMatrix(f32, f32) { madeScaleX = mScaleX; madeTranslateX = mTranslateX; }
    void child(const Pane* parent, const J2DGrafContext* p_grafCtx) {
#include "j2d_pane_widescreen_child.inc"
    }
    void root(const J2DGrafContext* p_grafCtx, f32 x = 0, f32 y = 0) {
#include "j2d_pane_widescreen_root.inc"
    }
};

namespace {
unsigned long long childDraws = 0, rootDraws = 0, scaledDraws = 0, drifted = 0;
void paneProperties(std::uint64_t seed) {
    Random r{seed * 0x9e3779b97f4a7c15ull + 3};
    Pane parent{}, pane{};
    for (auto& row : parent.mGlobalMtx) for (auto& v : row) v = (r.unit() - 0.5f) * 4.0f;
    for (auto& row : pane.mPositionMtx) for (auto& v : row) v = (r.unit() - 0.5f) * 4.0f;
    if (r.below(3) == 0) {  // an unrotated pane: only scale and translation
        pane.mPositionMtx[0][1] = pane.mPositionMtx[0][2] = pane.mPositionMtx[1][0] = pane.mPositionMtx[1][2] = 0.0f;
        pane.mPositionMtx[2][0] = pane.mPositionMtx[2][1] = 0.0f;
    }
    pane.info = r.below(2) ? 'n_43' : (r.below(2) ? 'n_al' : 0);
    J2DOrthoGraph graf{};
    graf.type = r.below(5) ? 1 : 0;
    graf.ortho.i.x = (r.unit() - 0.5f) * 100.0f;
    graf.ortho.f.x = graf.ortho.i.x + 300.0f + r.unit() * 600.0f;
    const bool scaled = pane.info == 'n_43' && graf.type == 1;
    Mtx position, expect;
    std::memcpy(position, pane.mPositionMtx, sizeof(Mtx));
    {
        Mtx s;
        std::memcpy(s, position, sizeof(Mtx));
        if (scaled) {
            const f32 f31 = 608.0f / (graf.ortho.f.x - graf.ortho.i.x);
            s[0][0] *= f31; s[0][1] *= f31; s[0][2] *= f31;
        }
        MTXConcat(parent.mGlobalMtx, s, expect);
    }
    for (unsigned draw = 0; draw < 6; ++draw) {
        pane.child(&parent, &graf);
        ++childDraws;
        scaledDraws += scaled;
        if (std::memcmp(pane.mPositionMtx, position, sizeof(Mtx))) {
            ++drifted;
            fail("I-HUD-12", "position matrix changed by a draw", seed, draw, pane.mPositionMtx[0][1], position[0][1]);
            break;
        }
        if (std::memcmp(pane.mGlobalMtx, expect, sizeof(Mtx)))
            fail("I-HUD-12", "global matrix is not the parent's times the once-scaled position", seed, draw, pane.mGlobalMtx[0][0], expect[0][0]);
    }
    // The root branch: mScaleX and mTranslateX are back after every draw.
    pane.mScaleX = (r.unit() - 0.25f) * 3.0f;
    pane.mTranslateX = (r.unit() - 0.5f) * 800.0f;
    const f32 scaleX = pane.mScaleX, translateX = pane.mTranslateX;
    const bool rootScaled = pane.info != 'n_43' && graf.type == 1;
    const f32 f30 = (graf.ortho.f.x - graf.ortho.i.x) / 608.0f;
    const f32 madeScale = rootScaled ? scaleX * f30 : scaleX;
    const f32 madeTranslate = rootScaled ? f30 * (translateX - 304.0f) + 304.0f : translateX;
    for (unsigned draw = 0; draw < 6; ++draw) {
        pane.root(&graf);
        ++rootDraws;
        if (std::memcmp(&pane.mScaleX, &scaleX, sizeof scaleX) || std::memcmp(&pane.mTranslateX, &translateX, sizeof translateX))
            fail("I-HUD-12", "root scale or translation changed by a draw", seed, draw, pane.mScaleX, scaleX);
        if (std::memcmp(&pane.madeScaleX, &madeScale, sizeof madeScale) || std::memcmp(&pane.madeTranslateX, &madeTranslate, sizeof madeTranslate))
            fail("I-HUD-12", "root matrix not made with the once-scaled values", seed, draw, pane.madeScaleX, madeScale);
    }
}

// ---- I-HUD-13 ----
namespace features = dusk::native::features;
constexpr std::size_t count = unsigned(features::Id::count), moreCount = unsigned(features::More::count);
constexpr std::size_t length(const char* s) { std::size_t n = 0; while (s[n]) ++n; return n; }
constexpr std::size_t textAllOn() {  // "name=1" joined by spaces, and the terminator
    std::size_t n = 1;
    for (std::size_t i = 0; i < count; ++i) n += length(features::names[i]) + 2 + (i ? 1 : 0);
    for (std::size_t i = 0; i < moreCount; ++i) n += length(features::moreNames[i]) + 3;  // " name=1"
    return n;
}
constexpr std::size_t maskAllOn() {  // "name" joined by '+', and the terminator
    std::size_t n = 1;
    for (std::size_t i = 0; i < count; ++i) n += length(features::names[i]) + (i ? 1 : 0);
    return n;
}
static_assert(textAllOn() <= features::textBytes, "features::text() of every name does not fit textBytes");
static_assert(maskAllOn() <= features::textBytes, "features::maskText() of every name does not fit textBytes");

unsigned long long maskCases = 0, textCases = 0;
std::string referenceMask(features::Mask mask) {
    std::string out;
    for (std::size_t n = 0; n < count; ++n)
        if (mask >> n & 1u) out += (out.empty() ? "" : "+") + std::string(features::names[n]);
    return out.empty() ? "-" : out;
}
std::string referenceText() {
    std::string out;
    for (std::size_t n = 0; n < count; ++n)
        out += (n ? " " : "") + std::string(features::names[n]) + "=" + (features::on(features::Id(n)) ? "1" : "0");
    for (std::size_t n = 0; n < moreCount; ++n)
        out += " " + std::string(features::moreNames[n]) + "=" + (features::on(features::More(n)) ? "1" : "0");
    return out;
}
void checkMask(features::Mask mask, std::uint64_t seed) {
    ++maskCases;
    const char* got = features::maskText(mask);
    const std::string want = referenceMask(mask);
    if (want != got || std::strlen(got) + 1 > features::textBytes) fail("I-HUD-13", "maskText", seed, 0, double(std::strlen(got)), double(want.size()));
}
void checkText(std::uint64_t seed) {
    ++textCases;
    const char* got = features::text();
    const std::string want = referenceText();
    if (want != got || std::strlen(got) + 1 > features::textBytes) fail("I-HUD-13", "text", seed, 0, double(std::strlen(got)), double(want.size()));
}
}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 20000;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) paneProperties(seed);
#if defined(HUD12_EXPECT_DRIFT)
    // The desktop restore (the Alpha 26 bug): the test must see a pane drift.
    std::printf("I-HUD-12 desktop restore: %llu of %u panes drifted (must be more than 0)\n", drifted, seeds);
    return drifted ? 0 : 1;
#else
    const features::Mask all = count == 64 ? ~features::Mask{0} : (features::Mask{1} << count) - 1;
    checkMask(0, 0);
    checkMask(all, 0);
    for (std::size_t n = 0; n < count; ++n) checkMask(features::Mask{1} << n, n);
    Random r{0x51ed2701u};
    for (std::uint64_t seed = 1; seed <= 200000; ++seed) checkMask(r.next() & all, seed);
    for (std::uint64_t seed = 1; seed <= 20000; ++seed) {
        features::setWithout(r.below(4) ? (r.next() & all) : 0);
        features::setReference(r.below(8) == 0);
        features::setMoreWithout(r.below(2) ? unsigned(r.next()) : 0);
        for (auto& chosen : features::moreChosen) chosen = r.below(2);
        checkText(seed);
    }
    // I-HUD-2 (Tools/3ds/check_hud_glyph_runs.py): the last letter of a glow run is drawn
    // standalone only while glowLineEnd is on; it must ship on.
    if (!features::chosen[unsigned(features::Id::glowLineEnd)]) fail("I-HUD-2", "glowLineEnd ships off", 0, 0, 0, 1);
    features::setWithout(0);
    features::setReference(false);
    features::setMoreWithout(0);
    for (auto& chosen : features::moreChosen) chosen = false;
    std::printf("I-HUD-12 n_43 pane: %llu child draws (%llu scaled) and %llu root draws over %u seeds, position matrix and root scale "
                "back after every draw, global matrix scaled once; I-HUD-13 features text: %llu masks and %llu switch states, "
                "longest text %zu and mask %zu of %zu bytes; %d counterexamples\n",
                childDraws, scaledDraws, rootDraws, seeds, maskCases, textCases, textAllOn(), maskAllOn(),
                std::size_t(features::textBytes), failures);
    return failures ? 1 : 0;
#endif
}
