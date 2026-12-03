#include "dev_console.hpp"
#include <cassert>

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

int main() {
    checkStreet(2, 0, -6210.8f, -26.8f, -6493, -62);
    checkStreet(4, 5, 7281.1f, -771.7f, 7298, -1000);
}
