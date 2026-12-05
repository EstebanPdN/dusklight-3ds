#pragma once
// Origin of the positions of one compact record set (RigidVertexPlan::origin,
// I-PICA-6): the first vertex on a 256-unit grid, zero near the world origin
// so models, 2D and effects keep their coordinates. The same source data
// always gives the same origin, so cached and GPU-resident records stay
// valid. The subtraction is exact or rounds far below the PICA's own 24-bit
// precision. The decoders (gx_rigid_decode.cpp) call this; the property test
// tests/rigid_origin_property_test.cpp (Tools/3ds/test_rigid_origin.py)
// checks the float24 arithmetic that follows.
#include <array>
#include <cmath>

namespace dusk::native::gx {
inline std::array<float,3> compactOrigin(const float* first){
    std::array<float,3> origin{};
    for(unsigned c=0;c<3;++c)if(std::abs(first[c])>=512.f)origin[c]=256.f*std::round(first[c]/256.f);
    return origin;
}
}
