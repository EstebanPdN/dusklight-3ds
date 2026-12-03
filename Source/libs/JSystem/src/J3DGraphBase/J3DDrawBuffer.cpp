/**
 * J3DDrawBuffer.cpp
 *
 */

#include "JSystem/JSystem.h" // IWYU pragma: keep

#include "JSystem/J3DGraphBase/J3DDrawBuffer.h"
#include "JSystem/J3DGraphBase/J3DMaterial.h"
#include "JSystem/JKernel/JKRHeap.h"

#if TARGET_PC
#if !defined(DUSK_TARGET_3DS)
#include <tracy/Tracy.hpp>
#endif
#endif

#if defined(DUSK_TARGET_3DS)
#include "../../../../platforms/3ds/runtime/gx_profile.hpp"
// The label of what is drawn next, on this thread and on the second
// painter's front thread (platforms/3ds/runtime/gx_front_wrap.cpp).
extern "C" void duskNativePaintOwner(unsigned owner);
// Measured dump (gx_profile.hpp): each packet of the list starts with no
// owner (a J3D shape sets its model's), and on a profiled picture the game
// thread's time painting it is charged to that owner (kind 2).
static inline void nativeDrawPacket(J3DPacket* packet) {
    using namespace dusk::native;
    duskNativePaintOwner(0);
    if (gxProcessProfiling || gxSparseVertexProfiling) {
        const std::uint64_t start = gxProfileTick();
        packet->draw();
        const unsigned owner = gxPaintOwner < gxProcessProfileCapacity ? gxPaintOwner : 0;
        const std::uint32_t ticks = std::uint32_t(gxProfileTick() - start);
        gxProcessTicks[2][owner] += ticks;
        ++gxProcessCalls[2][owner];
        // The painter pass around this packet charges its own time less this.
        gxPacketTicksSum += ticks;
        return;
    }
    packet->draw();
}
// Packet join (switch `join`, runtime/perf_features.hpp; zelda.lod format 2,
// Tools/3ds/model_lod_join.hpp). Material packets that follow one another
// in a list and belong to one model whose materials the converter put in
// one join class, or to instances of one model data with the same material,
// are painted as one: the followers' shapes are chained
// behind the first packet's for its draw (J3D's own way of painting the
// shapes of packets whose materials share an id, J3DDrawBuffer::entryMatSort)
// and their own material loads are not made. Exact: before each join the
// painter compares what the follower would load with what the first packet
// loads and leaves behind (the material display list byte for byte, the
// textures, the material mode and NBT scale, each shape packet's own list,
// differed texture matrices, view and matrix buffer, the shapes' matrix
// index registers and texture matrix load type); anything different, a
// hidden shape or a shapeless packet paints on its own. The shapes keep their own levels of
// detail, fade and shadow slot (J3DShapePacket::drawFast). Without a format
// 2 zelda.lod no material has a class and every packet paints as before.
#include "../../../../platforms/3ds/runtime/model_lod.hpp"
#include "../../../../platforms/3ds/runtime/perf_features.hpp"
#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphAnimator/J3DModelData.h"
#include "JSystem/J3DGraphBase/J3DPacket.h"
#include "JSystem/J3DGraphBase/J3DShape.h"
#include "JSystem/J3DGraphBase/J3DMatBlock.h"
#include "JSystem/J3DGraphBase/J3DNativeInstances.h"
#include "JSystem/J3DGraphBase/J3DVertex.h"
#include <cstring>
namespace {
namespace model_lod = dusk::native::model_lod;
// This build has no RTTI: a material packet is told by its vtable (no class
// derives from J3DMatPacket).
bool nativeIsMatPacket(const J3DPacket* packet) {
    static const J3DMatPacket probe;
    return *reinterpret_cast<const void* const*>(packet) == *reinterpret_cast<const void* const*>(&probe);
}
bool nativeSameVtable(const void* a, const void* b) {
    return *reinterpret_cast<const void* const*>(a) == *reinterpret_cast<const void* const*>(b);
}
// The texture slots J3DMaterial::load loads for a TEV block (its type's
// loadTexture), or -1 for a type not known here.
int nativeTexSlots(const J3DTevBlock* block) {
    static const J3DTevBlockNull none;
    static const J3DTevBlock1 one;
    static const J3DTevBlock2 two;
    static const J3DTevBlock4 four;
    static const J3DTevBlock16 sixteen;
    static const J3DTevBlockPatched patched;
    if (nativeSameVtable(block, &one)) return 1;
    if (nativeSameVtable(block, &two)) return 2;
    if (nativeSameVtable(block, &four)) return 4;
    if (nativeSameVtable(block, &sixteen) || nativeSameVtable(block, &patched)) return 8;
    if (nativeSameVtable(block, &none)) return 0;
    return -1;
}
bool nativeSameList(const J3DDisplayListObj* a, const J3DDisplayListObj* b) {
    if (a == NULL || b == NULL)
        return a == b;
    if (a->mSize != b->mSize)
        return false;
    if (a->mSize == 0 || a->mpDisplayList[0] == b->mpDisplayList[0])
        return true;
    return a->mpDisplayList[0] != NULL && b->mpDisplayList[0] != NULL &&
           std::memcmp(a->mpDisplayList[0], b->mpDisplayList[0], a->mSize) == 0;
}
bool nativeSameTexMtx(const J3DTexMtxObj* a, const J3DTexMtxObj* b) {
    if (a == NULL || b == NULL)
        return a == b;
    const u16 n = a->mTexMtxNum;
    return n == b->mTexMtxNum && (n == 0 || (std::memcmp(a->mpTexMtx, b->mpTexMtx, sizeof(Mtx) * n) == 0 &&
                                             std::memcmp(a->mpEffectMtx, b->mpEffectMtx, sizeof(Mtx44) * n) == 0));
}
// The join class of a packet's material, from its model's level record.
struct NativeJoinModel {
    J3DModelData* data;
    const model_lod::Model* levels;
};
u16 nativeJoinClass(const J3DMatPacket* packet, J3DModel* model, NativeJoinModel& cache) {
    J3DModelData* data = model->getModelData();
    if (cache.data != data) {
        cache.data = data;
        cache.levels = model_lod::find(data);
    }
    return cache.levels != NULL ? cache.levels->classOf(packet->mpMaterial->getIndex()) : u16(0xFFFF);
}
// A model whose vertex arrays are the model data's own (no CPU skin or
// colour animation), without an instance batch: what a packet sets for its
// first shape (J3DVertexBuffer::setArray) holds for every instance of it.
bool nativeSharedArrays(J3DModel* model) {
    J3DVertexBuffer* buffer = model->getVertexBuffer();
    J3DVertexData* data = buffer != NULL ? buffer->getVertexData() : NULL;
    return data != NULL && !model->checkFlag(J3DMdlFlag_SkinPosCpu | J3DMdlFlag_SkinNrmCpu) &&
           buffer->getCurrentVtxPos() == data->getVtxPosArray() && buffer->getCurrentVtxNrm() == data->getVtxNrmArray() &&
           model->mDeformData == NULL && model->mSkinDeform == NULL && model->mVtxColorCalc == NULL &&
           J3DNativeInstancesOf(model) == NULL;
}
// Why follower `q` cannot be painted with the run that ends with shape
// packet `last` (whose material packet is `p`): 0 it can. One model: the
// materials must share a join class. Another instance of the same model
// data: the same material (J3D's own chain of packets whose materials share
// an id), both drawing from the model data's own vertex arrays.
enum { joinOk, joinOther, joinRecord, joinClass, joinMaterial, joinShape };
int nativeJoinable(J3DMatPacket* p, J3DShapePacket* last, J3DMatPacket* q, NativeJoinModel& cache, bool& instance) {
    J3DShapePacket* first = p->getShapePacket();
    J3DShapePacket* follower = q->getShapePacket();
    if (follower == NULL || follower->getNextPacket() != NULL || follower->getShape() == NULL || follower->getModel() == NULL)
        return joinOther;
    instance = follower->getModel() != first->getModel();
    if (instance) {
        if (p->mpMaterial != q->mpMaterial || follower->getModel()->getModelData() != first->getModel()->getModelData())
            return joinOther;
        if (!nativeSharedArrays(first->getModel()) || !nativeSharedArrays(follower->getModel()))
            return joinShape;
    } else {
        const u16 classP = nativeJoinClass(p, first->getModel(), cache);
        if (cache.levels == NULL)
            return joinRecord;
        if (classP == 0xFFFF || nativeJoinClass(q, first->getModel(), cache) != classP)
            return joinClass;
    }
    J3DMaterial* a = p->mpMaterial;
    J3DMaterial* b = q->mpMaterial;
    if (p->mpTexture != q->mpTexture || a->getMaterialMode() != b->getMaterialMode() ||
        !nativeSameList(p->mpDisplayListObj, q->mpDisplayListObj))
        return joinMaterial;
    J3DTevBlock* ta = a->getTevBlock();
    J3DTevBlock* tb = b->getTevBlock();
    if (ta == NULL || tb == NULL || !nativeSameVtable(ta, tb))
        return joinMaterial;
    const int slots = nativeTexSlots(ta);
    if (slots < 0)
        return joinMaterial;
    for (int i = 0; i < slots; i++)
        if (ta->getTexNo(u32(i)) != tb->getTexNo(u32(i)))
            return joinMaterial;
    const J3DNBTScale* na = a->getNBTScale();
    const J3DNBTScale* nb = b->getNBTScale();
    if ((na == NULL) != (nb == NULL) ||
        (na != NULL && (na->mbHasScale != nb->mbHasScale || std::memcmp(&na->mScale, &nb->mScale, sizeof(na->mScale)) != 0)))
        return joinMaterial;
    // What the follower's own material load would have put back after the
    // run's last shape: equal lists and matrices write the same again.
    J3DShape* sa = last->getShape();
    J3DShape* sb = follower->getShape();
    if (last->checkFlag(J3DShpFlag_Hidden) || follower->checkFlag(J3DShpFlag_Hidden) || sa == NULL ||
        last->getBaseMtxPtr() != follower->getBaseMtxPtr() ||
        !nativeSameList(last->mpDisplayListObj, follower->mpDisplayListObj) ||
        !nativeSameTexMtx(last->mpTexMtxObj, follower->mpTexMtxObj) ||
        sa->getCurrentMtx().getMtxIdxRegA() != sb->getCurrentMtx().getMtxIdxRegA() ||
        sa->getCurrentMtx().getMtxIdxRegB() != sb->getCurrentMtx().getMtxIdxRegB() ||
        sa->getTexMtxLoadType() != sb->getTexMtxLoadType() || sa->checkFlag(J3DShpFlag_NoMtx) != sb->checkFlag(J3DShpFlag_NoMtx))
        return joinShape;
    return joinOk;
}
// Paints `packet` and, when it is a material packet, the followers joined
// to it; returns the packet to paint next.
J3DPacket* nativeDrawJoined(J3DPacket* packet, NativeJoinModel& cache) {
    J3DPacket* next = packet->getNextPacket();
    J3DMatPacket* p = NULL;
    J3DShapePacket* last = NULL;
    if (next != NULL && model_lod::joinAvailable() && dusk::native::features::on(dusk::native::features::Id::packetJoin) &&
        nativeIsMatPacket(packet) && nativeIsMatPacket(next)) {
        p = static_cast<J3DMatPacket*>(packet);
        last = p->getShapePacket();
    }
    // A packet that already paints several shapes (J3D chained packets of
    // one material id to it) is left as it is: its shapes may load other
    // matrix index registers between them.
    if (last == NULL || last->getModel() == NULL || last->getNextPacket() != NULL) {
        // Not joined: exactly the original loop's step.
        nativeDrawPacket(packet);
        return packet->getNextPacket();
    }
    unsigned chain = 1;
    // The run's joints (the shape packets whose next was set, put back after
    // the draw) and its last packet.
    enum { maxJoined = 32 };
    J3DShapePacket* joints[maxJoined];
    unsigned joined = 0;
    J3DPacket* runEnd = packet;
    model_lod::JoinCounters& counted = model_lod::joinCounters();
    while (next != NULL && joined < maxJoined && chain < 1024 && nativeIsMatPacket(next)) {
        J3DMatPacket* q = static_cast<J3DMatPacket*>(next);
        bool instance = false;
        const int why = nativeJoinable(p, last, q, cache, instance);
        if (why != joinOk) {
            counted.sameModelNoRecord += why == joinRecord;
            counted.sameModelOtherClass += why == joinClass;
            counted.refusedMaterial += why == joinMaterial;
            counted.refusedShape += why == joinShape;
            break;
        }
        counted.instances += instance;
        joints[joined++] = last;
        last->setNextPacket(q->getShapePacket());
        last = q->getShapePacket();
        ++chain;
        runEnd = q;
        next = q->getNextPacket();
    }
    counted.joined += joined;
    nativeDrawPacket(packet);
    for (unsigned i = 0; i < joined; i++)
        joints[i]->setNextPacket(NULL);
    return runEnd->getNextPacket();
}
}
#define J3D_DRAW_PACKET(packet) nativeDrawPacket(packet)
// What the painter draws after a list (particles, 2D) is nobody's model.
#define J3D_DRAW_LIST_END() duskNativePaintOwner(0)
#else
#define J3D_DRAW_PACKET(packet) (packet)->draw()
#define J3D_DRAW_LIST_END() ((void)0)
#endif

void J3DDrawBuffer::calcZRatio() {
    mZRatio = (mZFar - mZNear) / (f32)mEntryTableSize;
}

void J3DDrawBuffer::initialize() {
    mDrawMode = J3DDrawBufDrawMode_Head;
    mSortMode = J3DDrawBufSortMode_Mat;
    mZNear = 1.0f;
    mZFar = 10000.0f;
    mpZMtx = NULL;
    mpCallBackPacket = NULL;
    mEntryTableSize = 0x20;
    calcZRatio();
}

int J3DDrawBuffer::allocBuffer(u32 size) {
    mpBuffer = JKR_NEW_ARRAY_ARGS(J3DPacket*, size, 0x20);
    if (mpBuffer == NULL)
        return kJ3DError_Alloc;

    mEntryTableSize = size;

    frameInit();
    calcZRatio();
    return kJ3DError_Success;
}

J3DDrawBuffer::~J3DDrawBuffer() {
    frameInit();

    JKR_DELETE_ARRAY(mpBuffer);
    mpBuffer = NULL;
}

void J3DDrawBuffer::frameInit() {
    u32 bufSize = mEntryTableSize;
    for (u32 i = 0; i < bufSize; i++)
        mpBuffer[i] = NULL;

    mpCallBackPacket = NULL;
}

int J3DDrawBuffer::entryMatSort(J3DMatPacket* pMatPacket) {
    J3D_ASSERT_NULLPTR(122, pMatPacket != NULL);

    pMatPacket->drawClear();
    pMatPacket->getShapePacket()->drawClear();

    if (pMatPacket->isChanged()) {
        pMatPacket->setNextPacket(mpBuffer[0]);
        mpBuffer[0] = pMatPacket;
        return 1;
    }

    J3DTexture* pTexture = j3dSys.getTexture();
    u16 texNo = pMatPacket->getMaterial()->getTexNo(0);
    J3D_ASSERT_NULLPTR(150, pTexture != NULL);

    u32 hash;
    if (texNo == 0xFFFF) {
        hash = 0;
    } else {
        hash = ((uintptr_t)pTexture->getResTIMG(texNo) + pTexture->getResTIMG(texNo)->imageOffset) >> 5;
    }
    u32 slot = hash & (mEntryTableSize - 1);

    if (mpBuffer[slot] == NULL) {
        mpBuffer[slot] = pMatPacket;
        return 1;
    }

    J3DMatPacket* packet;
    for (packet = (J3DMatPacket*)mpBuffer[slot]; packet != NULL; packet = (J3DMatPacket*)packet->getNextPacket())
    {
        if (packet->isSame(pMatPacket)) {
            packet->addShapePacket(pMatPacket->getShapePacket());
            return 0;
        }
    }

    pMatPacket->setNextPacket(mpBuffer[slot]);
    mpBuffer[slot] = pMatPacket;
    return 1;
}

int J3DDrawBuffer::entryMatAnmSort(J3DMatPacket* pMatPacket) {
    J3D_ASSERT_NULLPTR(199, pMatPacket != NULL);

    J3DMaterialAnm* pMaterialAnm = pMatPacket->mpMaterialAnm;
    u32 slot = (uintptr_t)pMaterialAnm & (mEntryTableSize - 1);

    if (pMaterialAnm == NULL) {
        return entryMatSort(pMatPacket);
    }

    pMatPacket->drawClear();
    pMatPacket->getShapePacket()->drawClear();

    if (mpBuffer[slot] == NULL) {
        mpBuffer[slot] = pMatPacket;
        return 1;
    }

    J3DMatPacket* packet;
    for (packet = (J3DMatPacket*)mpBuffer[slot]; packet != NULL; packet = (J3DMatPacket*)packet->getNextPacket())
    {
        if (packet->mpMaterialAnm == pMaterialAnm) {
            packet->addShapePacket(pMatPacket->getShapePacket());
            return 0;
        }
    }

    pMatPacket->setNextPacket(mpBuffer[slot]);
    mpBuffer[slot] = pMatPacket;
    return 1;
}

int J3DDrawBuffer::entryZSort(J3DMatPacket* pMatPacket) {
    J3D_ASSERT_NULLPTR(257, pMatPacket != NULL);

    pMatPacket->drawClear();
    pMatPacket->getShapePacket()->drawClear();

    Vec tmp;
    tmp.x = mpZMtx[0][3];
    tmp.y = mpZMtx[1][3];
    tmp.z = mpZMtx[2][3];

    f32 value = -J3DCalcZValue(j3dSys.getViewMtx(), tmp);

    u32 index;
    if (mZNear + mZRatio < value) {
        if (mZFar - mZRatio > value) {
            index = value / mZRatio;
        } else {
            index = mEntryTableSize - 1;
        }
    } else {
        index = 0;
    }

    index = (mEntryTableSize - 1) - index;
    pMatPacket->setNextPacket(mpBuffer[index]);
    mpBuffer[index] = pMatPacket;
    return 1;
}

int J3DDrawBuffer::entryModelSort(J3DMatPacket* pMatPacket) {
    J3D_ASSERT_NULLPTR(316, pMatPacket != NULL);

    pMatPacket->drawClear();
    pMatPacket->getShapePacket()->drawClear();

    if (mpCallBackPacket != NULL) {
        mpCallBackPacket->addChildPacket(pMatPacket);
        return 1;
    }

    return 0;
}

int J3DDrawBuffer::entryInvalidSort(J3DMatPacket* pMatPacket) {
    J3D_ASSERT_NULLPTR(343, pMatPacket != NULL);

    pMatPacket->drawClear();
    pMatPacket->getShapePacket()->drawClear();

    if (mpCallBackPacket != NULL) {
        mpCallBackPacket->addChildPacket(pMatPacket->getShapePacket());
        return 1;
    }

    return 0;
}

int J3DDrawBuffer::entryNonSort(J3DMatPacket* pMatPacket) {
    J3D_ASSERT_NULLPTR(370, pMatPacket != NULL);

    pMatPacket->drawClear();
    pMatPacket->getShapePacket()->drawClear();

    pMatPacket->setNextPacket(mpBuffer[0]);
    mpBuffer[0] = pMatPacket;
    return 1;
}

int J3DDrawBuffer::entryImm(J3DPacket* pPacket, u16 index) {
    J3D_ASSERT_NULLPTR(394, pPacket != NULL);
    J3D_ASSERT_RANGE(395, index < mEntryTableSize);

    pPacket->setNextPacket(mpBuffer[index]);
    mpBuffer[index] = pPacket;
    return 1;
}

DUSK_GAME_DATA J3DDrawBuffer::sortFunc J3DDrawBuffer::sortFuncTable[6] = {
    &J3DDrawBuffer::entryMatSort,   &J3DDrawBuffer::entryMatAnmSort,  &J3DDrawBuffer::entryZSort,
    &J3DDrawBuffer::entryModelSort, &J3DDrawBuffer::entryInvalidSort, &J3DDrawBuffer::entryNonSort,
};

DUSK_GAME_DATA J3DDrawBuffer::drawFunc J3DDrawBuffer::drawFuncTable[2] = {
    &J3DDrawBuffer::drawHead,
    &J3DDrawBuffer::drawTail,
};

DUSK_GAME_DATA int J3DDrawBuffer::entryNum;

void J3DDrawBuffer::draw() const {
    J3D_ASSERT_RANGE(411, mDrawMode < J3DDrawBufDrawMode_MAX);

    drawFunc func = drawFuncTable[mDrawMode];
    (this->*func)();
}

void J3DDrawBuffer::drawHead() const {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    u32 size = mEntryTableSize;
    J3DPacket** buf = mpBuffer;

#if defined(DUSK_TARGET_3DS)
    NativeJoinModel cache = {NULL, NULL};
    for (u32 i = 0; i < size; i++) {
        for (J3DPacket* packet = buf[i]; packet != NULL;) {
            packet = nativeDrawJoined(packet, cache);
        }
    }
#else
    for (u32 i = 0; i < size; i++) {
        for (J3DPacket* packet = buf[i]; packet != NULL; packet = packet->getNextPacket()) {
            J3D_DRAW_PACKET(packet);
        }
    }
#endif
    J3D_DRAW_LIST_END();
}

void J3DDrawBuffer::drawTail() const {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
#if defined(DUSK_TARGET_3DS)
    NativeJoinModel cache = {NULL, NULL};
    for (int i = mEntryTableSize - 1; i >= 0; i--) {
        for (J3DPacket* packet = mpBuffer[i]; packet != NULL;) {
            packet = nativeDrawJoined(packet, cache);
        }
    }
#else
    for (int i = mEntryTableSize - 1; i >= 0; i--) {
        for (J3DPacket* packet = mpBuffer[i]; packet != NULL; packet = packet->getNextPacket()) {
            J3D_DRAW_PACKET(packet);
        }
    }
#endif
    J3D_DRAW_LIST_END();
}
