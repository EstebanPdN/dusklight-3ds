#pragma once
// Host stand-in (load_build_lod_reader_test.cpp): one display list.
#include <3ds.h>
#include <vector>

class J3DShapeDraw {
public:
    std::vector<u8> list;
    u8* getDisplayList() const { return const_cast<u8*>(list.data()); }
    u32 getDisplayListSize() const { return u32(list.size()); }
};
