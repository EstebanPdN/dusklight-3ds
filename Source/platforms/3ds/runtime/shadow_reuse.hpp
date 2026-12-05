#pragma once
// The input rule of the kept shadow floor searches (d_drawlist.cpp
// realPolygonCheck): when a model shadow's receivers may be taken from a kept
// search instead of walking the collision under the caster. No game types, so
// tests/shadow_reuse_property_test.cpp checks the code the game runs.
#include <cmath>

namespace dusk::native {

struct ShadowSearchInputs {
    float x, y, z;     // the caster's centre
    float size;        // the search box's reach past the caster (0.4 x the shadow size)
    float height;
    float lx, ly, lz;  // the light direction (normalised by the caller)
};

// The receivers of a caster that moved under 1/8 of the box's reach across
// (40 units for Link) and 3 up or down, whose box grew or shrank under 1 % and
// whose light turned under 1 degree (cos 1 degree = 0.999848). The collision
// in the column is checked apart (collision_reuse.hpp columnUnchanged).
inline bool shadowSearchInputsClose(const ShadowSearchInputs& kept, const ShadowSearchInputs& now) {
    const float dx = kept.x - now.x, dy = kept.y - now.y, dz = kept.z - now.z;
    const float dot = kept.lx * now.lx + kept.ly * now.ly + kept.lz * now.lz;
    const float across = 0.125f * now.size;  // 40 units for Link's 320
    return dx * dx + dz * dz < across * across && std::fabs(dy) < 3.0f &&
           std::fabs(kept.size - now.size) <= 0.01f * now.size && std::fabs(kept.height - now.height) < 1.0f &&
           dot > 0.99985f;
}

}  // namespace dusk::native
