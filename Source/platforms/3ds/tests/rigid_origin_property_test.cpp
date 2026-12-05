// Property test of the compact records' origin (I-PICA-6, protocol.md P23):
// rigid record positions are stored relative to RigidVertexPlan::origin
// (runtime/gx_compact_origin.hpp, the code the decoders run) and
// finishCompactRigidUniforms (gx_rigid_decode.cpp) folds the origin into the
// translations, so the PICA's 24-bit floats see origin-relative numbers and
// a world coordinate near 100,000 no longer costs half a unit per product.
//
// Model of the vertex program's position step (gx_rigid.v.pica and
// gx_rigid_mt.v.pica: r14 = (v0.xyz, 1); r0 = dp4 of three uniform rows):
// the record's float32 position and the uniform rows are converted to
// float24 (1 sign, 7 exponent, 16 fraction bits) by truncation as Citro3D's
// f32tof24 does; every product and every sum of DP4 is rounded to float24,
// both to nearest and toward zero (the console's rounding is not public; the
// worse of the two is taken). The emulator computes in float32, so only a
// console shows the real float24 picture: this is a model, not the PICA.
//
// Checks, from fixed seeds (xorshift32):
// 1. compactOrigin: the origin is on the 256 grid, zero below 512, and the
//    first vertex lies within 128 units of it (exhaustive over every float32
//    of [-2^17, 2^17] on a 1/64 grid, plus the random first vertices).
// 2. finishCompactRigidUniforms folds the origin once: a second finish of
//    the same plan changes no bit (foldedOrigin).
// 3. Precision ("steady"): for vertices within 1,024 units of their record's
//    first vertex, anywhere in a +-131,072-unit world, seen from 100 to
//    40,000 units, the float24 view-space error stays under a quarter of a
//    pixel at that vertex's distance (240 lines, 45-degree vertical field:
//    the smallest pixel of the game's views).
// 4. Negative control: the same vertices with the origin forced to zero
//    (positions in world coordinates, the code before e8d797f) must break 3.
// 5. KNOWN (not a failure): the origin is one per record. A vertex far from
//    its record's first vertex keeps the error of its distance to it; the
//    line reports the largest error found for 4,096 and 16,384 units.
#include "../runtime/gx_compact_origin.hpp"
#include "../runtime/gx_rigid_vertex.hpp"
#include "../runtime/gx_vertex_decode.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
namespace gx = dusk::native::gx;
using u32 = std::uint32_t;

u32 state = 1;
u32 next() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}
double uniform(double lo, double hi) { return lo + (hi - lo) * (next() / 4294967296.0); }

// Float24: 16 fraction bits. `nearest`: round half to even; else toward zero.
double f24(double x, bool nearest) {
    if (x == 0 || !std::isfinite(x)) return x;
    int e;
    std::frexp(x, &e);  // |x| in [2^(e-1), 2^e)
    const double quantum = std::ldexp(1.0, e - 1 - 16);
    const double q = x / quantum;
    const double r = nearest ? std::nearbyint(q) : std::trunc(q);
    return r * quantum;
}
// The shader's position step: DP4 of a uniform row with (v, 1), in float24.
double dp4(const std::array<float, 4>& row, const double v[3], bool nearest) {
    double sum = 0;
    for (unsigned c = 0; c < 4; ++c) {
        const double a = f24(row[c], false);  // f32tof24 truncates
        const double b = c < 3 ? v[c] : 1.0;
        const double product = f24(a * b, nearest);
        sum = c == 0 ? product : f24(sum + product, nearest);
    }
    return sum;
}

struct Camera {
    double rotation[3][3];
    double position[3];
};
Camera randomCamera(const double target[3], double distance) {
    Camera c{};
    // A random rotation from a random unit quaternion.
    double q[4], n = 0;
    for (double& v : q) { v = uniform(-1, 1); n += v * v; }
    n = std::sqrt(n);
    for (double& v : q) v /= n;
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    const double m[3][3]{{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
                         {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
                         {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}};
    std::memcpy(c.rotation, m, sizeof(m));
    double d[3], dn = 0;
    for (double& v : d) { v = uniform(-1, 1); dn += v * v; }
    dn = std::sqrt(dn);
    for (unsigned k = 0; k < 3; ++k) c.position[k] = target[k] + distance * d[k] / dn;
    return c;
}

// Pixel size at distance d: 240 lines over a 45-degree vertical field.
const double pixelAngle = 2 * std::tan(22.5 * 3.14159265358979323846 / 180) / 240;

struct Outcome {
    double worstPixels = 0;
    long long cases = 0, over = 0;
};

// One record: a first vertex, vertices within `span` of it, a camera at a
// random distance in [near, far] from one of them. Returns the worst error
// in pixels over the vertices (`useOrigin` false: the control).
double record(bool useOrigin, double span, double world, double near, double far, bool& foldOnce, bool print, u32 seed,
              long long index) {
    float first[3];
    for (float& v : first) v = float(uniform(-world, world));
    std::array<float, 3> origin = useOrigin ? gx::compactOrigin(first) : std::array<float, 3>{};
    float vertices[8][3];
    for (unsigned n = 0; n < 8; ++n)
        for (unsigned c = 0; c < 3; ++c)
            vertices[n][c] = n == 0 ? first[c] : float(double(first[c]) + uniform(-span, span));
    const unsigned seen = next() % 8;
    double target[3]{vertices[seen][0], vertices[seen][1], vertices[seen][2]};
    const double distance = std::exp(uniform(std::log(near), std::log(far)));
    const Camera camera = randomCamera(target, distance);
    // GX position matrix of room geometry: the view matrix (model identity),
    // as the game's float32 matrix.
    gx::RigidVertexPlan plan;
    plan.matrixOffsets.fill(-1);
    plan.normalOffsets.fill(-1);
    plan.matrixOffsets[0] = 0;
    plan.normalOffsets[0] = 3;
    plan.matrices = 1;
    plan.color.material = {1, 1, 1, 1};
    plan.decodedNormalScale = 1;
    for (unsigned r = 0; r < 3; ++r) {
        double t = 0;
        for (unsigned c = 0; c < 3; ++c) {
            plan.uniforms[r][c] = float(camera.rotation[r][c]);
            t -= double(plan.uniforms[r][c]) * camera.position[c];
        }
        plan.uniforms[r][3] = float(t);
    }
    const auto matrix = plan.uniforms;  // the registers' rows, before the fold
    plan.origin = origin;
    if (!gx::finishCompactRigidUniforms(plan, {1.f, 1.f})) {
        std::printf("COUNTEREXAMPLE seed=%u case=%lld: finishCompactRigidUniforms refused a finite fold\n", seed, index);
        foldOnce = false;
        return 1e9;
    }
    // 2. A second finish changes nothing.
    {
        auto again = plan;
        if (!gx::finishCompactRigidUniforms(again, {1.f, 1.f}) || std::memcmp(&again.uniforms, &plan.uniforms, sizeof(plan.uniforms))) {
            if (print) std::printf("COUNTEREXAMPLE seed=%u case=%lld: a second finish folded the origin again\n", seed, index);
            foldOnce = false;
        }
    }
    double worst = 0;
    for (unsigned n = 0; n < 8; ++n) {
        // The record holds the float32 difference (the decoders' p - o).
        float stored[3];
        for (unsigned c = 0; c < 3; ++c) stored[c] = vertices[n][c] - origin[c];
        double exact[3], error2 = 0, distance2 = 0;
        for (unsigned r = 0; r < 3; ++r) {
            exact[r] = double(matrix[r][3]);
            for (unsigned c = 0; c < 3; ++c) exact[r] += double(matrix[r][c]) * double(vertices[n][c]);
            distance2 += exact[r] * exact[r];
        }
        for (const bool nearest : {true, false}) {
            double v[3];
            for (unsigned c = 0; c < 3; ++c) v[c] = f24(stored[c], false);
            double e2 = 0;
            for (unsigned r = 0; r < 3; ++r) {
                const double d = dp4(plan.uniforms[r], v, nearest) - exact[r];
                e2 += d * d;
            }
            error2 = std::max(error2, e2);
        }
        const double d = std::sqrt(distance2);
        if (d < near * 0.5) continue;  // a vertex nearer than the camera range: outside the domain
        worst = std::max(worst, std::sqrt(error2) / (d * pixelAngle));
    }
    return worst;
}

Outcome sweep(bool useOrigin, double span, double near, double far, long long cases, u32 seed, double limit, bool print,
              bool& foldOnce) {
    Outcome o;
    state = seed;
    long long printed = 0;
    for (long long i = 0; i < cases; ++i) {
        const double worst = record(useOrigin, span, 131072, near, far, foldOnce, print, seed, i);
        ++o.cases;
        o.worstPixels = std::max(o.worstPixels, worst);
        if (worst > limit) {
            ++o.over;
            if (print && ++printed <= 10)
                std::printf("COUNTEREXAMPLE seed=%u case=%lld span=%g: float24 error %.4f px over %.2f px\n", seed, i, span,
                            worst, limit);
        }
    }
    return o;
}

// 1. compactOrigin over every float32 of [-2^17, 2^17] on a 1/64 grid.
long long originGrid(long long& failures) {
    long long tried = 0;
    for (long long k = -(131072LL * 64); k <= 131072LL * 64; ++k) {
        const float v = float(double(k) / 64);
        const float first[3]{v, -v, v * 0.5f};
        const auto o = gx::compactOrigin(first);
        for (unsigned c = 0; c < 3; ++c) {
            const double p = first[c], q = o[c];
            const bool grid = std::fmod(q, 256.0) == 0;
            const bool ok = std::abs(p) < 512 ? q == 0 : (grid && std::abs(p - q) <= 128);
            if (!ok && ++failures <= 10)
                std::printf("COUNTEREXAMPLE origin grid: first=%a origin=%a (not on the 256 grid within 128)\n", p, q);
        }
        ++tried;
    }
    return tried;
}

}  // namespace

int main(int argc, char** argv) {
    const long long cases = argc > 1 ? std::atoll(argv[1]) : 200000;
    long long failures = 0;
    bool foldOnce = true;
    const long long grid = originGrid(failures);
    // 3. Origin-relative records: a quarter pixel.
    const Outcome local = sweep(true, 1024, 100, 40000, cases, 0x6e0d1e01u, 0.25, true, foldOnce);
    failures += local.over;
    // 4. Control: world coordinates (no origin) must exceed a quarter pixel.
    bool controlFold = true;
    const Outcome control = sweep(false, 1024, 100, 40000, cases / 4, 0x6e0d1e01u, 0.25, false, controlFold);
    const bool controlOk = control.over > 0;
    if (!controlOk) {
        std::printf("COUNTEREXAMPLE negative control: world-coordinate records stayed under a quarter pixel\n");
        ++failures;
    }
    // 5. Known: vertices far from their record's first vertex.
    bool knownFold = true;
    const Outcome far4 = sweep(true, 4096, 100, 40000, cases / 4, 0x6e0d1e02u, 1e9, false, knownFold);
    const Outcome far16 = sweep(true, 16384, 100, 40000, cases / 4, 0x6e0d1e03u, 1e9, false, knownFold);
    if (!foldOnce || !knownFold) ++failures;
    std::printf("KNOWN I-PICA-6 span: one origin per record; worst float24 error %.3f px within 4096 units of the first vertex, "
                "%.3f px within 16384 (records of %lld cases each)\n",
                far4.worstPixels, far16.worstPixels, far4.cases);
    std::printf("rigid origin property: origin grid=%lld first vertices, records=%lld (8 vertices each), worst=%.4f px "
                "(limit 0.25), control without origin worst=%.3f px over in %lld of %lld, failures=%lld\n",
                grid, local.cases, local.worstPixels, control.worstPixels, control.over, control.cases, failures);
    return failures ? 1 : 0;
}
