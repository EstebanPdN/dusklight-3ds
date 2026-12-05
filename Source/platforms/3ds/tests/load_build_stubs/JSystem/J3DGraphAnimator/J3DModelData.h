#pragma once
// Host stand-in (load_build_lod_reader_test.cpp): what runtime/model_lod.cpp
// reads of a model data. A model has shapes, a shape matrix groups, a group
// one display list; the vertex data carries the generation the levels are
// found by (J3DVertexData::mNativeGeneration, never 0, never reused).
#include "JSystem/J3DGraphBase/J3DShape.h"
#include "JSystem/J3DGraphBase/J3DVertex.h"
#include <vector>

class J3DModelData {
public:
    std::vector<J3DShape*> shapes;
    unsigned materialCount = 0;
    J3DVertexData vertexData;
    u16 getShapeNum() const { return u16(shapes.size()); }
    J3DShape* getShapeNodePointer(u16 n) const { return n < shapes.size() ? shapes[n] : nullptr; }
    u16 getMaterialNum() const { return u16(materialCount); }
    J3DVertexData& getVertexData() { return vertexData; }
};
