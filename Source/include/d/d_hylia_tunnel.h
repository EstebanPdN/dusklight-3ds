#pragma once

#include <cstring>
#include <dolphin/mtx.h>

namespace dHyliaTunnel {
// Cross sections of the closed tube in F_SP115/R00's aa_MA16_TuchiKabe_v_x.
// test_hylia_tunnel.py checks the walls and their material against the disc.
constexpr float frontZ = 34500.f, backZ = 36400.f;
constexpr float left = -93615.f, right = -93110.f, bottom = -31830.f, top = -31270.f;

bool rockClosed();
void drawRockBacking();

template <typename CameraView>
inline bool enclosed(const CameraView& camera, int room, const char* stage) {
    const Vec& eye = camera.lookat.eye;
    if (!(room == 0 && eye.z > frontZ + 40.f && eye.z < backZ - 40.f &&
          eye.x > -93520.f && eye.x < -93210.f && eye.y > -31750.f && eye.y < -31450.f &&
          camera.near_ > 0.f && camera.near_ <= 15.f && camera.fovy > 0.f && camera.fovy <= 75.f &&
          camera.aspect > 0.f && camera.aspect <= 2.f && stage && std::strcmp(stage, "F_SP115") == 0))
        return false;
    // The inner box clears every wall by 32 units. At these projection limits
    // even the farthest corner of the camera's near plane is within 30 units.
    const auto& center = camera.lookat.center;
    const float dx = center.x - eye.x, dy = center.y - eye.y, dz = center.z - eye.z;
    const float maxDot = dx * ((dx > 0 ? right : left) - eye.x) +
                         dy * ((dy > 0 ? top : bottom) - eye.y) + dz * (frontZ - eye.z);
    // Only the rock end can be seen when the entire other opening is behind the eye.
    return maxDot < 0.f && rockClosed();
}
}
