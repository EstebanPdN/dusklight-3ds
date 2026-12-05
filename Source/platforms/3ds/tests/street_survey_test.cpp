#include "dev_console.hpp"
#include <cassert>
#include <cmath>
#include <cstdlib>

using namespace dusk::native;

static void checkStreet(int room, int point, float startX, float startZ, float exitX, float exitZ) {
    DevGameStatus status;
    status.stage = "F_SP116";
    status.playScene = true;
    status.room = room;
    status.point = point;
    status.position[0] = startX;
    status.position[2] = startZ;
    // Convert the pad back into world space under each cardinal camera.
    for (auto forward : {story::RoutePoint{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
        status.cameraForwardX = forward.x;
        status.cameraForwardZ = forward.z;
        for (unsigned phase : {2u, 3u}) {
            for (unsigned percent : {0u, 25u, 50u, 80u}) {
                std::int16_t x = 0, y = 150;
                steerCastleStreetSurvey(status, phase, percent, x, y);
                const auto dx = forward.x * y - forward.z * x;
                const auto dz = forward.z * y + forward.x * x;
                assert(dx * (exitX - startX) + dz * (exitZ - startZ) < 0);
            }
        }
    }
    std::int16_t x = 0, y = 0;
    steerCastleStreetSurvey(status, 3, 90, x, y);
    assert(!x && !y);
    x = 33; y = -58;
    steerCastleStreetSurvey(status, 4, 80, x, y);
    assert(x == 33 && y == -58);
    status.point++;
    steerCastleStreetSurvey(status, 2, 0, x, y);
    assert(x == 33 && y == -58);
}

// P49: the room route steers from the latest tick sample. Under the same
// place and camera it gives the picture-status steering, and two ticks of one
// picture that stand in different places get their own input.
static void checkTick(int room, int point, float startX, float startZ, float nearX, float nearZ) {
    TourTick tick;
    tick.valid = true;
    tick.stage = "F_SP116";
    tick.room = room;
    tick.point = point;
    tick.position[0] = startX;
    tick.position[2] = startZ;
    DevGameStatus status;
    status.stage = "F_SP116";
    status.playScene = true;
    status.room = room;
    status.point = point;
    status.position[0] = startX;
    status.position[2] = startZ;
    for (int yaw = -32768; yaw < 32768; yaw += 1024) {
        tick.cameraYaw = std::int16_t(yaw);
        status.cameraForwardX = std::sin(float(yaw) * 6.28318530718f / 65536.0f);
        status.cameraForwardZ = std::cos(float(yaw) * 6.28318530718f / 65536.0f);
        for (unsigned phase : {2u, 3u}) {
            for (unsigned percent : {0u, 25u, 50u, 80u}) {
                std::int16_t tx = 0, ty = 150, sx = 0, sy = 150;
                steerCastleStreetSurvey(tick, phase, percent, tx, ty);
                steerCastleStreetSurvey(status, phase, percent, sx, sy);
                assert(std::abs(tx - sx) <= 1 && std::abs(ty - sy) <= 1);
                assert(tx || ty);
            }
        }
    }
    // A second tick of the same picture that reached the near target stops pushing.
    std::int16_t x = 0, y = 150;
    tick.cameraYaw = 0;
    TourTick later = tick;
    later.position[0] = nearX;
    later.position[2] = nearZ;
    steerCastleStreetSurvey(tick, 2, 0, x, y);
    assert(x || y);
    x = 0; y = 150;
    steerCastleStreetSurvey(later, 2, 0, x, y);
    assert(!x && !y);
    // No steering without Link, while a stage change is asked for, or in another room or start.
    for (int variant = 0; variant < 4; ++variant) {
        TourTick other = tick;
        if (variant == 0) other.valid = false;
        if (variant == 1) other.nextStage = true;
        if (variant == 2) other.room = room + 1;
        if (variant == 3) other.point = point + 1;
        x = 33; y = -58;
        steerCastleStreetSurvey(other, 2, 0, x, y);
        assert(x == 33 && y == -58);
    }
}

int main() {
    checkStreet(2, 0, -6210.8f, -26.8f, -6493, -62);
    checkStreet(4, 5, 7281.1f, -771.7f, 7298, -1000);
    checkTick(2, 0, -6210.8f, -26.8f, -6030, 107);
    checkTick(4, 5, 7281.1f, -771.7f, 7240, -720);
}
