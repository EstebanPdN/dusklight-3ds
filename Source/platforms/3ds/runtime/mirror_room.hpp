#pragma once
// The room rule of the mirror (d_a_mirror.cpp, dMirror_packet_c::draw; row 006
// of the protocol). The Ordon houses (R_SP01) keep every house loaded, and the
// mirror of house 7 passed the frustum test from Link's house: the reflected
// Link and the mirror's depth pass were drawn behind the walls every picture.
// A mirror of another room than the one Link stands in is behind that room's
// walls and is not drawn. Room numbers are the game's signed 8-bit ones; a
// negative number (no mirror, an actor outside any room, no room yet) keeps the
// original drawing, which then depends on the frustum test alone.
// Property test: tests/mirror_room_property_test.cpp.
namespace dusk::native {
constexpr bool mirrorInOtherRoom(int mirrorRoom, int stayRoom) {
    return mirrorRoom >= 0 && stayRoom >= 0 && mirrorRoom != stayRoom;
}
}
