// Property tests of the kept shadow floor searches (d_drawlist.cpp realPolygonCheck; the input
// rule in runtime/shadow_reuse.hpp and the collision rule in runtime/collision_reuse.hpp, both
// called by the game).
//
// The change (perf-changes.log 2026-12-01, row 007): a model shadow's receiving triangles are taken
// from one of four kept searches instead of walking every collision polygon under the caster.
// Properties (Docs/3ds/INVARIANTS.md, item P07):
// - I-SHD-1 a kept search is accepted only while, against the inputs of that search, the caster
//   moved less than 1/8 of the box's reach across and less than 3 units up or down, the reach
//   changed by at most 1 %, the height by less than 1 unit and the light turned less than 1 degree
//   (exact arithmetic on the float inputs; across and the reach within float rounding, 2^-20);
// - I-SHD-2 and every input strictly inside those limits (with a small margin) is accepted;
// - I-SHD-3 an input with a NaN is never accepted;
// - I-SHD-4 a reuse only when no collision object that touched the kept search's column then, or
//   touches the current column now, has changed since that search (world snapshots);
// - I-SHD-5 no drift: over random walks of several casters through the four kept searches, the
//   served triangles are exactly those of one earlier search whose inputs satisfy I-SHD-1 against
//   the current inputs, however many pictures reused it.
// Known counterexample I-SHD-INF (reported, not failing): an infinite input can be accepted. A
// current reach of +inf passes both the across and the 1 % tests (inf <= 0.01 x inf), and an
// infinite light component makes the dot +inf when the other light's component has its sign. The
// game cannot produce either: the light comes out of PSVECNormalize (an infinite vector gives NaN,
// which is refused, I-SHD-3) and the reach is 0.4 x the caster's finite shadow size.
// Light directions are normalised as the game does (cXyz::normalize -> PSVECNormalize with the
// Gekko frsqrte table and one Newton step; the 3DS fmaf is (float)((double)a * b + c)).
// The kept-search loop (match, collision check, LRU store) is the game's transliterated around the
// production rules.
#include "../runtime/collision_reuse.hpp"
#include "../runtime/shadow_reuse.hpp"
#include "collision_world_model.hpp"

#include <dolphin/ppc_math.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace cr = dusk::native::collision_reuse;
using dusk::native::ShadowSearchInputs;
using dusk::native::shadowSearchInputsClose;
using model::Box;
using model::Random;
using model::World;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRounding = 1.0 / (1 << 20);

int failures = 0;
unsigned long long predicateCases = 0, accepted = 0, nonFiniteAccepted = 0, infiniteCases = 0;
unsigned long long walkPictures = 0, walkReuses = 0, walkSearches = 0, walkRefusedByCollision = 0;
double worstAcross = 0, worstReach = 0, worstAngle = 0, worstLength = 0;

void fail(const char* what, std::uint64_t seed, unsigned step, double a, double b) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE %s seed=%llu step=%u values=%.9g %.9g\n", what,
                    static_cast<unsigned long long>(seed), step, a, b);
}

// PSVECNormalize on the 3DS (aurora vec.c with ppc_rsqrte, original math path).
void normalize(float& x, float& y, float& z) {
    const float sq = (z * z + x * x) + y * y;
    const double r = frsqrte(double(sq));
    float n0 = float(r * r);
    const float n1 = float(r * 0.5);
    n0 = dusk_fmaf_device(-n0, sq, 3.0f);
    const float rs = n0 * n1;
    x *= rs;
    y *= rs;
    z *= rs;
}

void randomLight(Random& r, float& x, float& y, float& z) {
    do {
        x = r.uniform(-1, 1);
        y = r.uniform(-1, 1);
        z = r.uniform(-1, 1);
    } while (x * x + y * y + z * z < 0.01f);
    const float scale = r.below(2) ? 1.0f : r.uniform(0.05f, 400.0f);
    x *= scale;
    y *= scale;
    z *= scale;
    normalize(x, y, z);
}

// The light turned by about `degrees` around a random axis, then normalised by the game's rule.
void turnLight(Random& r, const ShadowSearchInputs& from, double degrees, float& x, float& y, float& z) {
    double ax, ay, az, n;
    do {
        ax = r.uniform(-1, 1);
        ay = r.uniform(-1, 1);
        az = r.uniform(-1, 1);
        // Perpendicular to the light.
        const double d = ax * from.lx + ay * from.ly + az * from.lz;
        ax -= d * from.lx;
        ay -= d * from.ly;
        az -= d * from.lz;
        n = std::sqrt(ax * ax + ay * ay + az * az);
    } while (n < 1e-3);
    ax /= n;
    ay /= n;
    az /= n;
    const double t = degrees * kPi / 180.0, c = std::cos(t), s = std::sin(t);
    x = float(from.lx * c + ax * s);
    y = float(from.ly * c + ay * s);
    z = float(from.lz * c + az * s);
    normalize(x, y, z);
}

double angleDegrees(const ShadowSearchInputs& a, const ShadowSearchInputs& b) {
    const double la = std::sqrt(double(a.lx) * a.lx + double(a.ly) * a.ly + double(a.lz) * a.lz);
    const double lb = std::sqrt(double(b.lx) * b.lx + double(b.ly) * b.ly + double(b.lz) * b.lz);
    double c = (double(a.lx) * b.lx + double(a.ly) * b.ly + double(a.lz) * b.lz) / (la * lb);
    c = c > 1 ? 1 : c < -1 ? -1 : c;
    return std::acos(c) * 180.0 / kPi;
}

// I-SHD-1 in exact arithmetic on the float inputs: the distance across as a part of 1/8 of the
// reach, the reach change as a part of 1 % and the light's turn in degrees.
struct Ratios {
    double across, reach, angle;
};
Ratios ratios(const ShadowSearchInputs& kept, const ShadowSearchInputs& now) {
    const double dx = double(kept.x) - now.x, dz = double(kept.z) - now.z;
    return {std::sqrt(dx * dx + dz * dz) / (double(now.size) / 8.0),
            std::fabs(double(kept.size) - now.size) / (0.01 * now.size), angleDegrees(kept, now)};
}
const char* notExactlyClose(const ShadowSearchInputs& kept, const ShadowSearchInputs& now) {
    const Ratios q = ratios(kept, now);
    return !(q.across < 1.0 + kRounding)                           ? "I-SHD-1 moved 1/8 of the reach or more"
           : !(std::fabs(double(kept.y) - now.y) < 3.0)             ? "I-SHD-1 moved 3 units vertically or more"
           : !(q.reach <= 1.0 + kRounding)                          ? "I-SHD-1 reach changed more than 1 %"
           : !(std::fabs(double(kept.height) - now.height) < 1.0)   ? "I-SHD-1 height changed 1 unit or more"
           : !(q.angle < 1.0)                                       ? "I-SHD-1 light turned 1 degree or more"
                                                                    : nullptr;
}

// I-SHD-2: inside the limits by a margin.
bool clearlyInside(const ShadowSearchInputs& kept, const ShadowSearchInputs& now) {
    const double dx = double(kept.x) - now.x, dz = double(kept.z) - now.z;
    return std::sqrt(dx * dx + dz * dz) <= 0.999 * now.size / 8.0 && std::fabs(double(kept.y) - now.y) <= 2.999 &&
           std::fabs(double(kept.size) - now.size) <= 0.0099 * now.size &&
           std::fabs(double(kept.height) - now.height) <= 0.999 && angleDegrees(kept, now) <= 0.98;
}

ShadowSearchInputs randomInputs(Random& r) {
    ShadowSearchInputs in{};
    const float extent = r.below(4) == 0 ? 60000.0f : 3000.0f;
    in.x = r.uniform(-extent, extent);
    in.y = r.uniform(-extent * 0.2f, extent * 0.2f);
    in.z = r.uniform(-extent, extent);
    in.size = r.below(8) == 0 ? r.uniform(0.5f, 40.0f) : r.uniform(40.0f, 900.0f);
    in.height = r.uniform(0.0f, 400.0f);
    randomLight(r, in.lx, in.ly, in.lz);
    return in;
}

// A second input near the first: each limit at, inside or just past its threshold.
ShadowSearchInputs nearInputs(Random& r, const ShadowSearchInputs& a) {
    ShadowSearchInputs b = a;
    const auto scale = [&r]() -> double {
        switch (r.below(6)) {
        case 0: return r.uniform(0.0f, 1.0f);
        case 1: return 1.0 - 1e-6 * r.below(40);
        case 2: return 1.0 + 1e-6 * r.below(40);
        case 3: return 1.0;
        case 4: return r.uniform(0.9f, 1.1f);
        default: return 0.0;
        }
    };
    const double angle = r.uniform(0.0f, 6.2831853f);
    const double across = double(a.size) / 8.0 * scale();
    b.x = float(a.x + across * std::cos(angle));
    b.z = float(a.z + across * std::sin(angle));
    b.y = float(a.y + (r.below(2) ? 3.0 : -3.0) * scale());
    b.size = float(a.size * (1.0 + (r.below(2) ? 0.01 : -0.01) * scale()));
    b.height = float(a.height + (r.below(2) ? 1.0 : -1.0) * scale());
    if (r.below(3)) {
        turnLight(r, a, scale() * (r.below(2) ? 1.0 : 0.9924), b.lx, b.ly, b.lz);
    }
    return b;
}

void checkPair(const ShadowSearchInputs& kept, const ShadowSearchInputs& now, std::uint64_t seed, unsigned step) {
    ++predicateCases;
    const bool ok = shadowSearchInputsClose(kept, now);
    accepted += ok;
    if (ok) {
        const Ratios q = ratios(kept, now);
        if (q.across > worstAcross) worstAcross = q.across;
        if (q.reach > worstReach) worstReach = q.reach;
        if (q.angle > worstAngle) worstAngle = q.angle;
        if (const char* why = notExactlyClose(kept, now)) fail(why, seed, step, now.size, q.angle);
    }
    if (!ok && clearlyInside(kept, now)) fail("I-SHD-2 inside the limits but refused", seed, step, now.size, angleDegrees(kept, now));
    for (const ShadowSearchInputs* v : {&kept, &now}) {
        const double len = std::sqrt(double(v->lx) * v->lx + double(v->ly) * v->ly + double(v->lz) * v->lz);
        if (std::fabs(len - 1.0) > worstLength) worstLength = std::fabs(len - 1.0);
    }
}

void predicateCasesFor(std::uint64_t seed) {
    Random r{seed * 0x2545F4914F6CDD1Dull + 3};
    for (unsigned step = 0; step < 4000; ++step) {
        const ShadowSearchInputs a = randomInputs(r);
        checkPair(a, r.below(8) == 0 ? randomInputs(r) : nearInputs(r, a), seed, step);
    }
    // I-SHD-3: a NaN in any field is refused.
    for (unsigned step = 0; step < 200; ++step) {
        ShadowSearchInputs a = randomInputs(r);
        ShadowSearchInputs b = a;
        float* fields = r.below(2) ? &a.x : &b.x;
        fields[r.below(8)] = std::numeric_limits<float>::quiet_NaN();
        ++predicateCases;
        if (shadowSearchInputsClose(a, b)) fail("I-SHD-3 NaN accepted", seed, step, 0, 0);
        // Infinite values: counted (the game's reach and light are finite).
        ShadowSearchInputs c = randomInputs(r), d = c;
        float* inf = r.below(2) ? &c.x : &d.x;
        inf[r.below(8)] = r.below(2) ? std::numeric_limits<float>::infinity() : -std::numeric_limits<float>::infinity();
        ++infiniteCases;
        nonFiniteAccepted += shadowSearchInputsClose(c, d);
    }
}

// realPolygonCheck's search box, as an XZ column.
Box searchColumn(const ShadowSearchInputs& in) {
    float f31 = in.size * in.size * 0.002f;
    f31 = f31 > 120.0f ? 120.0f : f31;
    f31 = in.size + in.height - f31;
    Box c{};
    float maxX = in.x + in.lx * f31, minX;
    if (maxX < in.x) {
        minX = maxX;
        maxX = in.x;
    } else {
        minX = in.x;
    }
    float maxZ = in.z + in.lz * f31, minZ;
    if (maxZ < in.z) {
        minZ = maxZ;
        maxZ = in.z;
    } else {
        minZ = in.z;
    }
    c.minX = minX - in.size;
    c.maxX = maxX + in.size;
    c.minZ = minZ - in.size;
    c.maxZ = maxZ + in.size;
    return c;
}

// The model search: the triangles of every object in the box, a function of the box and of them.
std::uint64_t search(const ShadowSearchInputs& in, const World& w) {
    std::uint64_t h = 1469598103934665603ull;
    const Box c = searchColumn(in);
    const auto* bytes = reinterpret_cast<const unsigned char*>(&c);
    for (unsigned k = 0; k < sizeof(c); ++k) h = (h ^ bytes[k]) * 1099511628211ull;
    return w.read(c, h);
}

struct Kept {
    ShadowSearchInputs in;
    std::uint32_t clock, lastUse;
    std::uint32_t mask[8];
    int end;
    std::uint64_t tris;
    bool valid;
};
constexpr int kKept = 4;  // kRealPolyKept

struct Caster {
    ShadowSearchInputs in;
    unsigned mode;  // 0 idle, 1 slow walk, 2 run, 3 jumps around
    float heading;
};

void walkCase(std::uint64_t seed) {
    Random r{seed * 0xD1B54A32D192ED03ull + 11};
    World world;
    const float extent = 2000.0f;
    world.populate(r, 20 + int(r.below(150)), extent);
    Kept kept[kKept]{};
    std::vector<model::Object> snapshot(kKept * 256);
    std::uint32_t use = 0;
    std::vector<Caster> casters(1 + r.below(6));
    for (Caster& c : casters) {
        c.in = randomInputs(r);
        c.in.x = r.uniform(-extent, extent);
        c.in.z = r.uniform(-extent, extent);
        c.mode = r.below(4);
        c.heading = r.uniform(0.0f, 6.2831853f);
    }
    const unsigned changePerMille = r.below(3) == 0 ? 0 : r.below(200);
    for (unsigned step = 0; step < 1500; ++step) {
        ++walkPictures;
        if (r.below(1000) < changePerMille) world.mutate(r, extent);
        for (Caster& c : casters) {
            // Move the caster: breathing, walking, running, jumping; the light flickers or turns.
            const float speed = c.mode == 0 ? 0.3f : c.mode == 1 ? 4.0f : c.mode == 2 ? 15.0f : 0.0f;
            if (c.mode == 3 && r.below(20) == 0) {
                c.in.x += r.uniform(-300, 300);
                c.in.z += r.uniform(-300, 300);
            }
            c.heading += r.uniform(-0.2f, 0.2f);
            c.in.x += speed * r.uniform(0.5f, 1.0f) * std::cos(c.heading);
            c.in.z += speed * r.uniform(0.5f, 1.0f) * std::sin(c.heading);
            c.in.y += r.uniform(-0.6f, 0.6f);
            c.in.height += r.uniform(-0.2f, 0.2f);
            if (r.below(30) == 0) c.in.size *= r.uniform(0.996f, 1.004f);
            if (r.below(4) == 0) {
                float x, y, z;
                turnLight(r, c.in, r.uniform(0.0f, 0.35f), x, y, z);
                c.in.lx = x;
                c.in.ly = y;
                c.in.lz = z;
            }
            const ShadowSearchInputs now = c.in;
            const Box column = searchColumn(now);
            // The game's loop: the first kept search with close inputs, if its column is unchanged.
            bool served = false;
            for (int k = 0; k < kKept; k++) {
                Kept& e = kept[k];
                if (!(e.valid && shadowSearchInputsClose(e.in, now))) continue;
                int blocker = -1;
                if (!cr::columnUnchanged(world.clock, e.clock, e.mask, e.end, world.chkEnd, world.versions,
                                         [&](int i) { return world.touches(i, column); }, &blocker)) {
                    e.valid = false;
                    ++walkRefusedByCollision;
                    break;
                }
                // I-SHD-5: the triangles are those of the kept search (computed again on the world it
                // saw), whose inputs are close to the current ones by I-SHD-1, after any number of reuses.
                if (const char* why = notExactlyClose(e.in, now)) fail(why, seed, step, e.in.x - now.x, e.in.z - now.z);
                World then;
                std::memcpy(then.obj, &snapshot[std::size_t(k) * 256], sizeof(then.obj));
                if (e.tris != search(e.in, then)) fail("I-SHD-5 served triangles are not the kept search's", seed, step, k, 0);
                // I-SHD-4: nothing that touched the kept column then or touches the current one changed.
                for (int i = 0; i < 256; ++i) {
                    const bool touchedThen = (e.mask[i >> 5] >> (i & 31)) & 1u;
                    if ((touchedThen || world.touches(i, column)) && !(world.obj[i] == then.obj[i])) {
                        fail("I-SHD-4 reuse while an object of the column changed", seed, step, i, touchedThen);
                        break;
                    }
                }
                e.lastUse = ++use;
                served = true;
                ++walkReuses;
                break;
            }
            if (served) continue;
            ++walkSearches;
            const std::uint32_t clockBefore = world.clock;
            const std::uint64_t tris = search(now, world);
            if (world.clock != clockBefore) continue;
            int slot = 0;
            for (int k = 0; k < kKept; k++) {
                if (!kept[k].valid) {
                    slot = k;
                    break;
                }
                if (kept[k].lastUse < kept[slot].lastUse) slot = k;
            }
            Kept& e = kept[slot];
            e.in = now;
            e.clock = clockBefore;
            e.tris = tris;
            e.lastUse = ++use;
            cr::columnMask(world.chkEnd, [&](int i) { return world.touches(i, column); }, e.mask);
            e.end = world.chkEnd;
            e.valid = true;
            std::memcpy(&snapshot[std::size_t(slot) * 256], world.obj, sizeof(world.obj));
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 200;
    // I-SHD-INF cannot come from the light: the game's normalisation of an infinite vector is NaN.
    {
        float x = std::numeric_limits<float>::infinity(), y = 1.0f, z = 0.0f;
        normalize(x, y, z);
        if (!(std::isnan(x) && std::isnan(y) && std::isnan(z))) fail("I-SHD-INF infinite light normalised", 0, 0, x, y);
    }
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        predicateCasesFor(seed);
        walkCase(seed);
    }
    std::printf("shadow reuse properties: %llu input pairs (%llu accepted), %llu walk pictures over %u seeds "
                "(%llu reuses, %llu searches, %llu refused by collision), %d counterexamples; "
                "worst accepted: across %.9f of 1/8 reach, reach change %.9f of 1 %%, light %.4f deg, |light|-1 %.2g; "
                "known I-SHD-INF: infinite inputs accepted %llu of %llu\n",
                predicateCases, accepted, walkPictures, seeds, walkReuses, walkSearches, walkRefusedByCollision,
                failures, worstAcross, worstReach, worstAngle, worstLength, nonFiniteAccepted, infiniteCases);
    return failures ? 1 : 0;
}
