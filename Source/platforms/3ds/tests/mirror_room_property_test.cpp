// Property test of the mirror's room rule (runtime/mirror_room.hpp, used by
// dMirror_packet_c::draw in src/d/actor/d_a_mirror.cpp; protocol row 006, P08).
//
// Bug it covers: the Ordon houses (R_SP01) keep every house loaded, and the
// mirror of house 7 was drawn from Link's house whenever its box entered the
// view (128 -> 190 Link draws, 18 FPS at those headings on the console).
//
// Properties, proved by exhaustion over every pair of signed 8-bit room numbers
// (the type of fopAcM_GetRoomNo and dStage_roomControl_c::mStayNo) and both
// frustum outcomes, plus random wider ints:
// - P08-a a mirror in a valid room other than Link's valid room is never drawn,
//   whatever the frustum test says;
// - P08-b a mirror in Link's room is drawn exactly when the frustum test passes
//   (row 008: the mirror still reflects in its own room);
// - P08-c a negative room on either side keeps the original rule (frustum only);
// - P08-d the rule is symmetric and depends on nothing but the two rooms.
// A walk test moves Link through random rooms with the mirror in a random room
// and checks that every drawn picture has Link in the mirror's room.
//
// What it does not cover: the frustum test itself (mDoLib_clipper::clip) and
// where the two room numbers come from (daMirror_c::m_myObj, the stay room);
// those stay the game's code.
#include "../runtime/mirror_room.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

using dusk::native::mirrorInOtherRoom;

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
};

int failures = 0;

void fail(const char* what, std::uint64_t seed, long long a, long long b, long long c) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE %s seed=%llu mirrorRoom=%lld stayRoom=%lld visible=%lld\n", what,
                    static_cast<unsigned long long>(seed), a, b, c);
}

// dMirror_packet_c::draw on 3DS: `!otherRoom && !clip(...)` (clip true = outside).
bool drawn(int mirrorRoom, int stayRoom, bool insideFrustum) {
    const bool otherRoom = mirrorInOtherRoom(mirrorRoom, stayRoom);
    return !otherRoom && insideFrustum;
}

void checkPair(int mirror, int stay, std::uint64_t seed) {
    for (int visible = 0; visible < 2; ++visible) {
        const bool d = drawn(mirror, stay, visible != 0);
        if (mirror >= 0 && stay >= 0 && mirror != stay && d) fail("P08-a mirror of another room drawn", seed, mirror, stay, visible);
        if (mirror >= 0 && mirror == stay && d != (visible != 0)) fail("P08-b own-room mirror not frustum-only", seed, mirror, stay, visible);
        if ((mirror < 0 || stay < 0) && d != (visible != 0)) fail("P08-c negative room changed the original rule", seed, mirror, stay, visible);
    }
    if (mirrorInOtherRoom(mirror, stay) != mirrorInOtherRoom(stay, mirror)) fail("P08-d not symmetric", seed, mirror, stay, -1);
}

}  // namespace

int main(int argc, char** argv) {
    const unsigned walks = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 200;
    unsigned long long pairs = 0;
    // Exhaustive: every signed 8-bit pair.
    for (int mirror = -128; mirror < 128; ++mirror)
        for (int stay = -128; stay < 128; ++stay, ++pairs) checkPair(mirror, stay, 0);
    // Random wider ints (the call takes int; the game passes promoted s8).
    for (std::uint64_t seed = 1; seed <= 20000; ++seed, ++pairs) {
        Random random{seed * 2654435761u + 7};
        checkPair(int(std::int32_t(random.next())), int(std::int32_t(random.next())), seed);
    }
    // Walks: Link moves through rooms 0..63 (and sometimes no room, -1); the
    // mirror stays in one room. A drawn picture needs Link in that room or no room.
    unsigned long long pictures = 0, drawnPictures = 0;
    for (std::uint64_t seed = 1; seed <= walks; ++seed) {
        Random random{seed * 0x9e3779b97f4a7c15ull + 3};
        const int mirror = int(random.below(64));
        int stay = int(random.below(64));
        for (unsigned step = 0; step < 500; ++step, ++pictures) {
            if (random.below(8) == 0) stay = random.below(16) == 0 ? -1 : int(random.below(64));
            const bool visible = random.below(2) != 0;
            if (drawn(mirror, stay, visible)) {
                ++drawnPictures;
                if (stay >= 0 && stay != mirror) fail("P08-a walk drew a mirror of another room", seed, mirror, stay, step);
            }
        }
    }
    std::printf("mirror room properties: %llu room pairs (65536 exhaustive s8 pairs), %u walks with %llu pictures (%llu drawn), %d counterexamples\n",
                pairs, walks, pictures, drawnPictures, failures);
    return failures ? 1 : 0;
}
