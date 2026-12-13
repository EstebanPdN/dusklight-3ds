// Property tests of the grass and flower fade runs (perf-changes.log 2026-12-01, rows 010, 012-014:
// "grass and flowers: fade in 8 steps, one batch per step"; d_native_lod.h kFoliageRunLevels,
// foliageRunLevelIndex, foliageRunLevelMask, used by d_grass.inc and d_flower.inc).
//
// Properties (Docs/3ds/INVARIANTS.md, item P18):
// - I-FOL-1 (exhaustive over the 256 opacities a tuft can have) the step of a visible tuft is one
//   of the nine passes and its mask has exactly that bit; opacity 0 has no pass; the step's level
//   is at most 16 from the tuft's opacity, 255 exactly from 248 up, never 0, never decreasing with
//   the opacity; the levels fall strictly from 255 and each level is its own step;
// - I-FOL-2 (random tuft lists and fade levels through the game's three batch loops, grass with
//   its regrowing path, flowers hana00 and hana01) the batches draw exactly the tufts per-tuft
//   fading draws, each once, in its own bucket, at its step's level; every run is drawn at one
//   fade (none set while a run is open: the worker captures it at GXEnd); the fade is 255 again
//   when a bucket ends; inside a step the list order is kept and the steps come from the most
//   opaque down; a bucket makes one run per step present (plus vertex-limit splits).
// The loops are the game's transliterated (the runner pins their key lines in d_grass.inc and
// d_flower.inc) around the production rules of d_native_lod.h. Fade levels come uniformly from
// 0-255 and from the game's own grassOpacity / tuftVisualOpacity over random distances and configs.
#include "d/d_native_lod.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace dNativeLod;

namespace {

int failures = 0;
unsigned long long listCases = 0, tuftsDrawn = 0, runsMade = 0, splits = 0;

void fail(const char* what, std::uint64_t seed, unsigned step, long long a, long long b) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE %s seed=%llu step=%u values=%lld %lld\n", what,
                    static_cast<unsigned long long>(seed), step, a, b);
}

struct Random {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return unsigned(next() % n); }
    float uniform(float lo, float hi) { return lo + (hi - lo) * float(next() % 1000001u) / 1000000.0f; }
};

unsigned levelOf(unsigned opacity) { return kFoliageRunLevels[foliageRunLevelIndex(opacity)]; }

void exhaustiveSteps() {
    for (unsigned k = 0; k + 1 < kFoliageRunLevelCount; ++k)
        if (!(kFoliageRunLevels[k] > kFoliageRunLevels[k + 1])) fail("I-FOL-1 levels not falling", 0, k, kFoliageRunLevels[k], kFoliageRunLevels[k + 1]);
    if (kFoliageRunLevels[0] != 255) fail("I-FOL-1 first level is not opaque", 0, 0, kFoliageRunLevels[0], 255);
    for (unsigned k = 0; k < kFoliageRunLevelCount; ++k)
        if (foliageRunLevelIndex(kFoliageRunLevels[k]) != k) fail("I-FOL-1 a level is not its own step", 0, k, foliageRunLevelIndex(kFoliageRunLevels[k]), k);
    if (foliageRunLevelMask(0) != 0) fail("I-FOL-1 opacity 0 has a pass", 0, 0, foliageRunLevelMask(0), 0);
    unsigned reached = 0, previous = 0;
    for (unsigned opacity = 1; opacity <= 255; ++opacity) {
        const unsigned index = foliageRunLevelIndex(opacity), mask = foliageRunLevelMask(opacity);
        if (index >= kFoliageRunLevelCount) {
            fail("I-FOL-1 step outside the passes", 0, opacity, index, kFoliageRunLevelCount);
            continue;
        }
        if (mask != (1u << index)) fail("I-FOL-1 mask is not the step's bit", 0, opacity, mask, 1u << index);
        reached |= mask;
        const unsigned level = kFoliageRunLevels[index];
        const int gap = int(level) - int(opacity);
        if (gap > 16 || gap < -16) fail("I-FOL-1 level more than 16 from the opacity", 0, opacity, level, opacity);
        if ((level == 255) != (opacity >= 248)) fail("I-FOL-1 opaque step", 0, opacity, level, opacity);
        if (level == 0) fail("I-FOL-1 a visible tuft at level 0", 0, opacity, level, 0);
        if (level < previous) fail("I-FOL-1 level decreases with the opacity", 0, opacity, level, previous);
        previous = level;
    }
    if (reached != (1u << kFoliageRunLevelCount) - 1) fail("I-FOL-1 a pass no opacity reaches", 0, 0, reached, 0);
}

// The worker's view of the GX calls the loops make.
struct Gx {
    struct Run {
        unsigned fadeAtBegin, fadeAtEnd;
        std::vector<int> ids;
    };
    unsigned fade = 255;
    bool open = false;
    bool fadeWhileOpen = false, beginWhileOpen = false, endWhileClosed = false, emitWhileClosed = false;
    Run current;
    std::vector<Run> runs;
    void begin() {
        if (open) beginWhileOpen = true;
        open = true;
        current = Run{fade, 0, {}};
    }
    void end() {
        if (!open) endWhileClosed = true;
        current.fadeAtEnd = fade;
        runs.push_back(current);
        open = false;
    }
    void drawFade(unsigned opacity) {
        if (open) fadeWhileOpen = true;
        fade = opacity;
    }
    void emit(int id) {
        if (!open) emitWhileClosed = true;
        current.ids.push_back(id);
    }
    // split_batch (d_grass.inc, d_flower.inc): a run stays under 0x10000 vertices.
    void split(std::uint32_t& emitted, std::uint32_t vtxCount) {
        if (emitted + vtxCount > 0xFFFF) {
            end();
            begin();
            emitted = 0;
            ++splits;
        }
        emitted += vtxCount;
    }
};

struct Blade {  // dGrass_data_c
    int id;
    std::uint8_t opacity;  // mDrawOpacity
    bool clipped;          // field_0x01 bit 2
    std::int8_t f02;       // field_0x02: -1 cut, below -1 regrowing
    std::uint8_t f05;      // field_0x05: kusa05 texture when <= 3 or >= 10
};

struct Flower {  // dFlower_data_c
    int id;
    std::uint8_t opacity;
    std::uint8_t state;  // m_state: 4 hidden, 8 cut, 0x10 cut (hana01 bucket 1), 0x40 hana01
};

// What a bucket drew: (id, fade) per tuft, in order.
struct Drawn {
    int id;
    unsigned fade;
};

// Checks one bucket's GX record against the per-tuft reference (ids in list order with their own opacity).
void checkBucket(const char* loop, const Gx& gx, std::size_t firstRun, const std::vector<Drawn>& reference,
                 const std::vector<std::uint8_t>& opacityOf, std::uint64_t seed, unsigned step) {
    std::vector<Drawn> drawn;
    std::vector<unsigned> runLevels;
    for (std::size_t r = firstRun; r < gx.runs.size(); ++r) {
        const Gx::Run& run = gx.runs[r];
        if (run.fadeAtBegin != run.fadeAtEnd) fail("I-FOL-2 run drawn at two fades", seed, step, run.fadeAtBegin, run.fadeAtEnd);
        if (runLevels.empty() || runLevels.back() != run.fadeAtEnd) runLevels.push_back(run.fadeAtEnd);
        for (int id : run.ids) drawn.push_back({id, run.fadeAtEnd});
        ++runsMade;
    }
    tuftsDrawn += drawn.size();
    // The same tufts, each once: the reference in level order (stable) equals what was drawn.
    std::vector<Drawn> expected;
    for (unsigned pass = 0; pass < kFoliageRunLevelCount; ++pass)
        for (const Drawn& d : reference)
            if (foliageRunLevelIndex(d.fade) == pass) expected.push_back({d.id, kFoliageRunLevels[pass]});
    if (drawn.size() != expected.size()) {
        fail(loop, seed, step, static_cast<long long>(drawn.size()), static_cast<long long>(expected.size()));
        return;
    }
    for (std::size_t k = 0; k < drawn.size(); ++k) {
        if (drawn[k].id != expected[k].id) {
            fail("I-FOL-2 another tuft or order", seed, step, drawn[k].id, expected[k].id);
            return;
        }
        if (drawn[k].fade != expected[k].fade || drawn[k].fade != levelOf(opacityOf[std::size_t(drawn[k].id)])) {
            fail("I-FOL-2 tuft drawn at another level", seed, step, drawn[k].fade, expected[k].fade);
            return;
        }
    }
    // One run per step present, unless split by the vertex limit.
    for (std::size_t k = 1; k < runLevels.size(); ++k)
        if (!(runLevels[k] < runLevels[k - 1])) fail("I-FOL-2 steps not from the most opaque down", seed, step, runLevels[k], runLevels[k - 1]);
    if (gx.fade != 255) fail("I-FOL-2 fade left set after a bucket", seed, step, gx.fade, 255);
    if (gx.open) fail("I-FOL-2 run left open", seed, step, 1, 0);
}

void checkGx(const Gx& gx, std::uint64_t seed, unsigned step) {
    if (gx.fadeWhileOpen) fail("I-FOL-2 fade set while a run is open", seed, step, 1, 0);
    if (gx.beginWhileOpen) fail("I-FOL-2 GXBegin inside a run", seed, step, 1, 0);
    if (gx.endWhileClosed) fail("I-FOL-2 GXEnd without a run", seed, step, 1, 0);
    if (gx.emitWhileClosed) fail("I-FOL-2 tuft outside a run", seed, step, 1, 0);
}

// d_grass.inc dGrass_packet_c::draw, one room's list (3DS branch).
void grassLoop(const std::vector<Blade>& list, const std::uint32_t vtx[3], std::vector<std::uint8_t>& opacityOf,
               std::uint64_t seed, unsigned step) {
    Gx gx;
    bool hasRegrowing = false;
    for (int bucket = 0; bucket < 4; bucket++) {
        const bool kusaTex = bucket < 2;
        const bool cut = (bucket & 1) != 0;
        const std::uint32_t vtxCount = cut ? vtx[0] : (kusaTex ? vtx[1] : vtx[2]);
        const std::size_t firstRun = gx.runs.size();
        bool open = false;
        unsigned runOpacity = 255;
        std::uint32_t emitted = 0;
        unsigned levels = 0;
        for (const Blade& blade : list) levels |= foliageRunLevelMask(blade.opacity);
        for (unsigned pass = 0; pass < kFoliageRunLevelCount; pass++) {
            if (!(levels & (1u << pass))) continue;
            const unsigned level = kFoliageRunLevels[pass];
            for (const Blade& blade : list) {
                if (blade.opacity == 0) continue;
                if (blade.clipped) continue;
                if (blade.f02 < -1) {
                    hasRegrowing = true;
                    continue;
                }
                const bool bladeKusaTex = blade.f05 <= 3 || blade.f05 >= 10;
                if (bladeKusaTex != kusaTex || (blade.f02 < 0) != cut) continue;
                if (foliageRunLevelIndex(blade.opacity) != pass) continue;
                if (!open) {
                    runOpacity = level;
                    if (runOpacity != 255) gx.drawFade(runOpacity);
                    gx.begin();
                    open = true;
                } else if (runOpacity != level) {
                    gx.end();
                    runOpacity = level;
                    gx.drawFade(runOpacity);
                    gx.begin();
                    emitted = 0;
                }
                gx.split(emitted, vtxCount);
                gx.emit(blade.id);
            }
        }
        if (open) {
            gx.end();
            if (runOpacity != 255) gx.drawFade(255);
        }
        // Per-tuft reference: every visible, unclipped, grown tuft of this bucket at its own opacity.
        std::vector<Drawn> reference;
        for (const Blade& blade : list) {
            const bool bladeKusaTex = blade.f05 <= 3 || blade.f05 >= 10;
            if (blade.opacity != 0 && !blade.clipped && blade.f02 >= -1 && bladeKusaTex == kusaTex &&
                (blade.f02 < 0) == cut)
                reference.push_back({blade.id, blade.opacity});
        }
        checkBucket("I-FOL-2 grass draws another set of tufts", gx, firstRun, reference, opacityOf, seed, step);
    }
    // Regrowing tufts: one draw each at its own opacity (unchanged by the batches).
    bool anyRegrowing = false;
    for (const Blade& blade : list)
        anyRegrowing |= blade.opacity != 0 && !blade.clipped && blade.f02 < -1;
    if (hasRegrowing != anyRegrowing) fail("I-FOL-2 grass regrowing path", seed, step, hasRegrowing, anyRegrowing);
    if (hasRegrowing) {
        for (const Blade& blade : list) {
            if (blade.opacity == 0) continue;
            if (blade.f02 >= -1 || blade.clipped) continue;
            if (blade.opacity != 255) gx.drawFade(blade.opacity);
            gx.begin();
            gx.emit(blade.id);
            gx.end();
            if (blade.opacity != 255) gx.drawFade(255);
            const Gx::Run& run = gx.runs.back();
            if (run.fadeAtEnd != blade.opacity) fail("I-FOL-2 regrowing tuft at another opacity", seed, step, run.fadeAtEnd, blade.opacity);
            ++tuftsDrawn;
        }
        if (gx.fade != 255) fail("I-FOL-2 fade left set after the regrowing tufts", seed, step, gx.fade, 255);
    }
    checkGx(gx, seed, step);
}

// d_flower.inc dFlower_packet_c::draw, hana00 (two buckets) or hana01 (three), one room's list.
void flowerLoop(bool hana01, const std::vector<Flower>& list, const std::uint32_t vtx[3],
                std::vector<std::uint8_t>& opacityOf, std::uint64_t seed, unsigned step) {
    Gx gx;
    const int buckets = hana01 ? 3 : 2;
    const auto bucketOf = [hana01](const Flower& f) {
        if (!hana01) return (f.state & 8) != 0 ? 1 : 0;
        return (f.state & 8) ? 2 : (f.state & 0x10) ? 1 : 0;
    };
    const auto skipped = [hana01](const Flower& f) {
        return hana01 ? ((f.state & 4) != 0 || (f.state & 0x40) == 0) : ((f.state & 4) != 0 || (f.state & 0x40) != 0);
    };
    for (int bucket = 0; bucket < buckets; bucket++) {
        const std::uint32_t vtxCount = vtx[bucket];
        const std::size_t firstRun = gx.runs.size();
        bool open = false;
        unsigned runOpacity = 255;
        std::uint32_t emitted = 0;
        unsigned levels = 0;
        for (const Flower& f : list) levels |= foliageRunLevelMask(f.opacity);
        for (unsigned pass = 0; pass < kFoliageRunLevelCount; pass++) {
            if (!(levels & (1u << pass))) continue;
            const unsigned level = kFoliageRunLevels[pass];
            for (const Flower& flower : list) {
                if (skipped(flower)) continue;
                if (bucketOf(flower) != bucket) continue;
                if (flower.opacity == 0) continue;
                if (foliageRunLevelIndex(flower.opacity) != pass) continue;
                if (level != runOpacity) {
                    if (open) gx.end();
                    open = false;
                    emitted = 0;
                    runOpacity = level;
                    gx.drawFade(runOpacity);
                }
                if (!open) {
                    gx.begin();
                    open = true;
                }
                gx.split(emitted, vtxCount);
                gx.emit(flower.id);
            }
        }
        if (open) {
            gx.end();
            if (runOpacity != 255) gx.drawFade(255);
        }
        std::vector<Drawn> reference;
        for (const Flower& f : list)
            if (!skipped(f) && bucketOf(f) == bucket && f.opacity != 0) reference.push_back({f.id, f.opacity});
        checkBucket(hana01 ? "I-FOL-2 hana01 draws another set of flowers" : "I-FOL-2 hana00 draws another set of flowers",
                    gx, firstRun, reference, opacityOf, seed, step);
    }
    checkGx(gx, seed, step);
}

// A fade level: uniform, mostly opaque, or the game's own opacity of a tuft at a random distance.
std::uint8_t randomOpacity(Random& r, const Config& c, unsigned style, int index) {
    switch (style) {
    case 0: return std::uint8_t(r.below(256));
    case 1: return r.below(8) == 0 ? std::uint8_t(r.below(256)) : 255;
    case 2: return std::uint8_t(r.below(3) == 0 ? 0 : 240 + r.below(16));
    default: {
        const float distance = r.uniform(0.0f, c.grass[2] * 1.2f + 1.0f);
        const unsigned tuft = grassOpacity(c, distance, index);
        const float clipEnd = r.below(2) ? 1.e9f : r.uniform(500.0f, 4000.0f);
        const unsigned visual = tuftVisualOpacity(c, distance, tuft, clipEnd);
        if (visual > 255) return 255;
        return std::uint8_t(visual);
    }
    }
}

void randomLists(std::uint64_t seed) {
    Random r{seed * 0x9E3779B97F4A7C15ull + 5};
    Config c;
    if (r.below(2)) {
        c.grass[0] = r.uniform(100.0f, 900.0f);
        c.grass[1] = c.grass[0] + r.uniform(0.0f, 1200.0f);
        c.grass[2] = c.grass[1] + r.uniform(0.0f, 2000.0f);
        c.actorFade = r.below(4) == 0 ? 0.0f : r.uniform(0.0f, 0.9f);
    }
    for (unsigned step = 0; step < 60; ++step) {
        ++listCases;
        const unsigned style = r.below(4);
        const unsigned count = r.below(5) == 0 ? r.below(4) : r.below(400);
        // Vertex counts per bucket: small, or large enough to split runs at 0x10000.
        std::uint32_t vtx[3];
        for (std::uint32_t& v : vtx) v = r.below(6) == 0 ? 9000 + r.below(25000) : 18 + r.below(40);
        std::vector<std::uint8_t> opacityOf(count);
        std::vector<Blade> blades(count);
        for (unsigned k = 0; k < count; ++k) {
            Blade& b = blades[k];
            b.id = int(k);
            b.opacity = randomOpacity(r, c, style, int(k));
            b.clipped = r.below(8) == 0;
            const unsigned f = r.below(10);
            b.f02 = std::int8_t(f < 6 ? int(r.below(40)) : f < 8 ? -1 : -2 - int(r.below(38)));
            b.f05 = std::uint8_t(r.below(14));
            opacityOf[k] = b.opacity;
        }
        grassLoop(blades, vtx, opacityOf, seed, step);
        for (int which = 0; which < 2; ++which) {
            std::vector<Flower> flowers(count);
            for (unsigned k = 0; k < count; ++k) {
                Flower& f = flowers[k];
                f.id = int(k);
                f.opacity = randomOpacity(r, c, style, int(k));
                f.state = std::uint8_t(r.below(256));
                opacityOf[k] = f.opacity;
            }
            flowerLoop(which == 1, flowers, vtx, opacityOf, seed, step);
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 300;
    exhaustiveSteps();
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) randomLists(seed);
    std::printf("foliage run properties: 256 opacities exhaustively, %llu random lists x 3 loops "
                "(%llu tufts drawn in %llu runs, %llu vertex-limit splits), %d counterexamples\n",
                listCases, tuftsDrawn, runsMade, splits, failures);
    return failures ? 1 : 0;
}
