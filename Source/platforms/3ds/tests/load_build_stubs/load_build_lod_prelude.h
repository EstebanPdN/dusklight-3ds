#pragma once
// Host prelude of runtime/model_lod.cpp (load_build_lod_reader_test.cpp):
// d/d_native_lod.h needs the game's headers; model_lod.cpp only reads
// dNativeLod::drawOwnerName from it.
#define D_NATIVE_LOD_H
namespace dNativeLod { inline short drawOwnerName = -1; }
