// Depth clamp of clip-disabled draws (I-PICA-8, protocol.md P23), the
// program choice: a plan with the clamp switch on (u[10].w = 1,
// setMultiDepthClamp in runtime/gx_rigid_vertex.hpp) has the depthClamp bit
// in its key (runtime/gx_vertex_variant.hpp vertexPlanKey), and no variant
// program accepts such a key, so it always runs the general program, the one
// that clamps (Tools/3ds/test_depth_clamp.py runs that program).
// 1. Exhaustive over all 2^26 keys: a key with depthClamp chooses program 0.
// 2. Random rows (fixed seed, xorshift32): the key has depthClamp exactly
//    when u[10].w > 0; setMultiDepthClamp sets it, the planner's 0 clears it.
// 3. Negative control: the variant table with depthClamp taken out of the
//    masks must choose a variant for some clamped key.
#include "../runtime/gx_rigid_vertex.hpp"
#include "../runtime/gx_vertex_variant.hpp"

#include <cstdint>
#include <cstdio>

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
float pick() {
    static const float values[]{0.f, -0.f, 1.f, -1.f, 0.5f, 2.f, 3.f, 1e-30f, -2.f, 1.f / 255};
    return next() % 3 ? values[next() % 10] : float(int(next() % 2001) - 1000) / 250.f;
}
unsigned mutantVariantFor(u32 key) {
    for (unsigned n = 1; n < gx::vertexVariantCount; ++n) {
        const u32 mask = gx::vertexVariants[n].mask & ~gx::vertexKey::depthClamp;
        if ((key & mask) == (gx::vertexVariants[n].value & mask)) return n;
    }
    return 0;
}
}  // namespace

int main() {
    long long failures = 0, keys = 0, clamped = 0, mutantChosen = 0;
    for (u32 key = 0; key < (1u << 26); ++key) {
        ++keys;
        if (!(key & gx::vertexKey::depthClamp)) continue;
        ++clamped;
        if (const unsigned v = gx::vertexVariantFor(key)) {
            if (++failures <= 10) std::printf("COUNTEREXAMPLE key=0x%07x: depth-clamped plan runs variant %u (%s)\n", key, v, gx::vertexVariants[v].name);
        }
        mutantChosen += mutantVariantFor(key) != 0;
    }
    // 2. The key follows u[10].w.
    const u32 seed = 0xd3e9c1a3u;
    state = seed;
    long long plans = 0;
    for (int n = 0; n < 200000; ++n) {
        gx::RigidVertexPlan p;
        for (auto& row : p.uniforms)
            for (float& v : row) v = pick();
        const unsigned lights = 1 + next() % 8;
        const bool fogOnly = next() & 1;
        p.uniforms[10][3] = 0;  // planRigidMultiVertex
        const u32 off = gx::vertexPlanKey(p.uniforms, lights, fogOnly);
        gx::setMultiDepthClamp(p);
        const u32 on = gx::vertexPlanKey(p.uniforms, lights, fogOnly);
        p.uniforms[10][3] = pick();
        const u32 any = gx::vertexPlanKey(p.uniforms, lights, fogOnly);
        ++plans;
        const bool ok = !(off & gx::vertexKey::depthClamp) && (on & gx::vertexKey::depthClamp) &&
                        (on & ~gx::vertexKey::depthClamp) == off &&
                        bool(any & gx::vertexKey::depthClamp) == (p.uniforms[10][3] > 0) && gx::vertexVariantFor(on) == 0;
        if (!ok && ++failures <= 20)
            std::printf("COUNTEREXAMPLE seed=0x%x plan=%d: key off=0x%x on=0x%x u[10].w=%g key=0x%x\n", seed, n, off, on,
                        double(p.uniforms[10][3]), any);
    }
    if (!mutantChosen) {
        std::printf("COUNTEREXAMPLE negative control: a variant table without depthClamp chose no variant for a clamped key\n");
        ++failures;
    }
    std::printf("depth clamp program: %lld keys (exhaustive), %lld clamped all on the general program, %lld random plans, "
                "mutant table chose a variant for %lld clamped keys (control), failures=%lld\n",
                keys, clamped, plans, mutantChosen, failures);
    return failures ? 1 : 0;
}
