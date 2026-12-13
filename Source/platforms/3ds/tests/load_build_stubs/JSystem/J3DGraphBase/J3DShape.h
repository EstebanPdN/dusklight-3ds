#pragma once
// Host stand-in (load_build_lod_reader_test.cpp): a shape's matrix groups.
#include "JSystem/J3DGraphBase/J3DShapeDraw.h"
#include <vector>

class J3DShape {
public:
    std::vector<J3DShapeDraw*> draws;
    u32 getMtxGroupNum() const { return u32(draws.size()); }
    J3DShapeDraw* getShapeDraw(u16 n) const { return n < draws.size() ? draws[n] : nullptr; }
};
