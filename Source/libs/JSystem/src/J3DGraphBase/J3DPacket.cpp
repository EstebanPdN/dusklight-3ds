#include "JSystem/JSystem.h" // IWYU pragma: keep

#include "JSystem/J3DGraphBase/J3DPacket.h"
#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphBase/J3DDrawBuffer.h"
#include "JSystem/J3DGraphBase/J3DMaterial.h"
#include "JSystem/J3DGraphBase/J3DShapeMtx.h"
#include "JSystem/JKernel/JKRHeap.h"
#include <os.h>
#include <cstring>
#include "global.h"
#if defined(DUSK_TARGET_3DS)
#include "../../../../platforms/3ds/runtime/gx_profile.hpp"
#include "../../../../platforms/3ds/runtime/model_lod.hpp"
#include "../../../../platforms/3ds/runtime/perf_features.hpp"
#include "../../../../include/d/d_native_lod.h"
#include "../../../../include/f_pc/f_pc_name.h"
#include "../../../../platforms/3ds/runtime/link_native.hpp"
#include "../../../../platforms/3ds/runtime/mirror_draw_probe.hpp"
#include "JSystem/J3DGraphBase/J3DNativeInstances.h"
#include "JSystem/J3DGraphBase/J3DTexture.h"
#if defined(DUSK_TARGET_3DS)
// The label of what is drawn next, on this thread and on the second
// painter's front thread (platforms/3ds/runtime/gx_front_wrap.cpp).
extern "C" void duskNativePaintOwner(unsigned owner);
#endif
#define NATIVE_J3D_PROFILE(name) static const auto nativeProfileIndex_##__LINE__=dusk::native::registerGxNamedProfile(name);\
    dusk::native::GxNamedProfileScope nativeProfileScope(nativeProfileIndex_##__LINE__)
// Native model shadows: PICA draws of a tagged model are remembered so the
// caster pass can replay them (platforms/3ds/runtime/shadow_casters.hpp).
extern "C" void duskNativeShadowCaster(unsigned slot);
// Native packets (platforms/3ds/runtime/native_packets.hpp): the register
// work of a material packet is captured instead of run here; the original
// code below runs unchanged in between.
extern "C" bool duskNativePacketBegin(int kind);
extern "C" bool duskNativePacketsOn(void);
extern "C" void duskNativePacketEnd(void);
extern "C" bool duskNativeDirectEnabled(void);
extern "C" bool duskNativeDirectVerifying(void);
extern "C" bool duskNativeDirectBegin(int kind);
extern "C" bool duskNativeDirectOpen(void);
extern "C" bool duskNativeDirectList(const void* list, u32 size);
extern "C" void duskNativeDirectEnd(u32 stateHash);
extern "C" void duskNativeDirectAbort(const char* why);
extern "C" void duskNativeDirectFallback(const char* why);
extern "C" void duskNativeDirectRealState(u32 stateHash);
// Packet tapes (platforms/3ds/runtime/packet_tape.hpp): the GX calls of a
// material packet are noted while the original code below runs, and where
// they repeat the ones kept from an earlier picture the packet is painted
// from what was kept.
extern "C" int duskNativeTapeBegin(const void* packet, u32* slot, u32 picture);
extern "C" bool duskNativeTapeEnd(const void* packet, u32* slot, u32 stateHash);
extern "C" void duskNativeTapeVerified(u32 stateHash);
extern "C" void duskNativeTapeDifferential(int on);
extern "C" void duskNativeDrawFade(unsigned fade);
// The native Link (platforms/3ds/runtime/link_native.hpp): the notes of a
// packet of the player actor's models are written from J3D's data instead of
// captured from its GX calls (J3DMatPacket::drawNativeLink below).
extern "C" int duskNativeLinkMode(void);
extern "C" dusk::native::linknative::Notes* duskNativeLinkBegin(const void* packet, u32* slot, u32 picture, int* wantsState);
extern "C" int duskNativeLinkEnd(const void* packet, u32* slot, u32 stateHash);
extern "C" void duskNativeLinkFallback(unsigned why);
extern "C" int duskNativeLinkTapeBegin(const void* packet, u32* slot, u32 picture);
extern "C" void duskNativeDirectOwner(int player);
extern "C" int duskNativeDirectResting(const void* packet, u32* slot, u32 picture);
// `bgresident` (perf_features.hpp More::bgResident, packet_tape.hpp "resident
// room packets"): the packet about to go the direct way is a room model's;
// and, in profiled pictures, the game thread's time for such a packet.
extern "C" void duskNativeDirectResident(int room);
extern "C" void duskNativeResidentTicks(unsigned long long ticks, int shipped);
extern "C" bool duskNativeLinkTexture(dusk::native::linknative::Notes* notes, void* object, unsigned unit);
// J3DModel::entry labels a model with the profile name of the actor that
// entered it, plus one (gx_profile.hpp gxEntryOwner). Link, the wolf and what
// they hold are entered by the player actor, profile ALINK.
static const unsigned nativeLinkOwner = unsigned(fpcNm_ALINK_e) + 1;
// `nativeall` (perf_features.hpp More::nativeAll, off by default): the same
// direct path for the packets of every actor's models, not only the player's.
// The packet's owner is the one its first shape's model was entered with; a
// chain that mixes owners is refused as for Link (Fallback::packetData).
static unsigned sNativeDirectOwner = 0;
static bool nativeDirectOwner(unsigned owner) {
    if (owner == nativeLinkOwner)
        return true;
    static_assert(dusk::native::features::shadowBeastOwner == unsigned(fpcNm_E_S1_e) + 1);
    if (dusk::native::features::preparedShadowBeast(owner))
        return true;
    return owner != 0 && dusk::native::features::on(dusk::native::features::More::nativeAll);
}
// Rule "fade" (include/d/d_native_lod.h): the opacity the packet's model was
// entered with in the latest draw phase, given to the draws of its shape
// (255, the original draw, asks nothing of the native layer).
struct NativeFadeScope {
    unsigned fade;
    explicit NativeFadeScope(const J3DShapePacket& packet) : fade(255) {
        const J3DModel* model = packet.mpModel;
        if (model != NULL && model->mNativeFade != 255 && model->mNativeFadePhase == dNativeLod::drawPhase) {
            fade = model->mNativeFade;
        }
        if (packet.mRoomDetail != J3DShapePacket::distantBackdrop)
            fade = std::min(fade, unsigned(packet.mRoomOpacity));
        if (fade != 255)
            duskNativeDrawFade(fade);
    }
    ~NativeFadeScope() {
        if (fade != 255) {
            duskNativeDrawFade(255);
        }
    }
};

static bool hasFarSheenLod(const J3DShapePacket& packet) {
    return packet.mpModel && packet.mpModel->mNativeFarSheen &&
           packet.mpModel->mNativeFadePhase == dNativeLod::drawPhase &&
           packet.getBaseMtxPtr() == (Mtx*)j3dSys.getViewMtx();
}

// zrA_body_m and zrA_face_m share one indirect stage. At small screen
// sizes keep their original textures and lighting but sample the sheen
// directly. Restore the original GX state before the next shape packet,
// including when several instances share one material packet.
struct NativeFarSheenScope {
    bool direct = false;
    explicit NativeFarSheenScope(const J3DShapePacket& packet) {
        if (!hasFarSheenLod(packet)) return;
        auto* material = packet.getShape()->getMaterial();
        auto* tev = material->getTevBlock();
        if (material->getIndBlock()->getIndTexStageNum() != 1 || tev->getTevStageNum() < 2) return;
        for (unsigned i = 0; i < tev->getTevStageNum(); ++i) {
            const auto* stage = tev->getIndTevStage(i);
            if (!stage || stage->mInfo != (i == 1 ? 0x270u : 0u)) return;
        }
        GXSetTevDirect(GX_TEVSTAGE1);
        GXSetNumIndStages(0);
        direct = true;
    }
    ~NativeFarSheenScope() {
        if (!direct) return;
        GXSetNumIndStages(1);
        GXSetTevIndirect(GX_TEVSTAGE1, GX_INDTEXSTAGE0, GX_ITF_8, GX_ITB_STU, GX_ITM_0,
                         GX_ITW_OFF, GX_ITW_OFF, GX_FALSE, GX_FALSE, GX_ITBA_OFF);
    }
};
#else
#define NATIVE_J3D_PROFILE(name)
#endif

#if defined(DUSK_PICA_GAME_DRAW)
#include "../../../../platforms/3ds/native/game_draw_api.hpp"
// Both sync the second-core GX worker first (gx_command_draw.cpp): the
// worker draws with the PICA state caches the end call resets.
extern "C" bool duskNativeGameDrawBegin(void** target);
extern "C" void duskNativeGameDrawEnd(void);
namespace {
void drawNativeGameShape(const J3DShapePacket& packet){
    if(packet.checkFlag(J3DShpFlag_Hidden)||!packet.getShape())return;
    void* framebuffer=nullptr;
    if(!duskNativeGameDrawBegin(&framebuffer))OSPanic(__FILE__,__LINE__,"Unsafe native game draw boundary");
    j3dSys.setModel(packet.getModel()); // Preserve game-side current-model identity.
    const bool target=dusk::pica::game::target(framebuffer);
    const bool drawn=target&&packet.getModel()&&packet.getModel()->drawNativeShape(packet.getShape()->getIndex());
    // Transitional UI/effects still share the SDK context. Their cached PICA
    // state must not survive a native draw (or a failed native state change).
    duskNativeGameDrawEnd();
    if(!drawn)OSPanic(__FILE__,__LINE__,"%s (submitted parts=%u)",dusk::pica::game::failure(),dusk::pica::game::submittedParts());
}
}
#endif

#if TARGET_PC
#if !defined(DUSK_TARGET_3DS)
#include <tracy/Tracy.hpp>
#endif
#endif

#if defined(DUSK_TARGET_3DS) && !defined(DUSK_PICA_GAME_DRAW)
// Native packets: 1 a room model's packet, 2 another rigid packet, 0 one the
// capture would end at once (runtime/native_packets.hpp begin): a model whose
// vertex arrays the CPU rewrites (J3DShape::loadVtxArray then binds arrays
// through an Aurora command), or a shape without matrices (its display list
// draws directly).
static int nativePacketKind(const J3DMatPacket& packet) {
    // A shape with levels of detail this picture (nativeLodOf) draws them on
    // the original path: neither a capture nor a direct record carries the
    // levels (Alpha 26: native-packets.txt `a` drew such shapes at full detail).
    for (const J3DShapePacket* lod = packet.getShapePacket(); lod != NULL;
         lod = static_cast<const J3DShapePacket*>(lod->getNextPacket())) {
        if (hasFarSheenLod(*lod) || lod->mRoomOpacity != 255 || (lod->mNativeLodShape != NULL && lod->mNativeLodPhase == dNativeLod::drawPhase))
            return 0;
    }
    if (packet.mNativeFlags & J3DDrawPacket::NATIVE_ROOM_MODEL)
        return 1;
    const J3DShapePacket* shapePacket = packet.getShapePacket();
    J3DModel* model = shapePacket != NULL ? shapePacket->getModel() : NULL;
    if (model == NULL || model->checkFlag(J3DMdlFlag_SkinPosCpu | J3DMdlFlag_SkinNrmCpu))
        return 0;
    // A shape that carries an instance batch draws it on the original path
    // (J3DShapePacket::drawFast); a capture or direct record would draw only
    // the carrier.
    for (const J3DShapePacket* carrier = shapePacket; carrier != NULL && carrier->getModel() != NULL;
         carrier = static_cast<const J3DShapePacket*>(carrier->getNextPacket())) {
        if (J3DNativeInstancesOf(carrier->getModel()) != NULL)
            return 0;
    }
    J3DVertexBuffer* buffer = model->getVertexBuffer();
    J3DVertexData* data = buffer->getVertexData();
    if (data == NULL || buffer->getCurrentVtxPos() != data->getVtxPosArray() ||
        buffer->getCurrentVtxNrm() != data->getVtxNrmArray())
        return 0;
    for (unsigned n = 0; shapePacket != NULL && n < 1024; ++n) {
        const J3DShape* shape = shapePacket->getShape();
        if (shape != NULL && shape->checkFlag(J3DShpFlag_NoMtx))
            return 0;
        shapePacket = static_cast<const J3DShapePacket*>(shapePacket->getNextPacket());
    }
    return 2;
}
#endif

#if defined(DUSK_TARGET_3DS) && !defined(DUSK_PICA_GAME_DRAW)
// The J3D state a material packet's draw leaves for what follows: j3dSys and
// the static draw state of J3DShape, J3DShapeMtx and J3DDifferedTexMtx. A
// direct record must leave the same (verify mode compares the hashes).
namespace {
struct NativeJ3DState {
    alignas(8) unsigned char sys[sizeof(J3DSys)];
    void* oldVcdVat;
    bool envelope, nbt, lod;
    u32 pipeline, texMtxLoadType;
    u8* scaleFlag;
    u16 mtxCache[10];
    J3DTexGenBlock* texGenBlock;
    J3DTexMtxObj* texMtxObj;
    MtxP concatTable[2];
    NativeJ3DState& save() {
        memset(static_cast<void*>(this), 0, sizeof(*this)); // padding too: the hash reads every byte
        memcpy(sys, static_cast<const void*>(&j3dSys), sizeof(J3DSys));
        oldVcdVat = J3DShape::sOldVcdVatCmd;
        envelope = J3DShape::sEnvelopeFlag;
        nbt = J3DShapeMtx::sNBTFlag;
        lod = J3DShapeMtx::sLODFlag;
        pipeline = J3DShapeMtx::sCurrentPipeline;
        texMtxLoadType = J3DShapeMtx::sTexMtxLoadType;
        scaleFlag = J3DShapeMtx::sCurrentScaleFlag;
        memcpy(mtxCache, J3DShapeMtx::sMtxLoadCache, sizeof(mtxCache));
        texGenBlock = J3DDifferedTexMtx::sTexGenBlock;
        texMtxObj = J3DDifferedTexMtx::sTexMtxObj;
        concatTable[0] = J3DShapeMtxConcatView::sMtxPtrTbl[0];
        concatTable[1] = J3DShapeMtxConcatView::sMtxPtrTbl[1];
        return *this;
    }
    void restore() const {
        memcpy(static_cast<void*>(&j3dSys), sys, sizeof(J3DSys));
        J3DShape::sOldVcdVatCmd = oldVcdVat;
        J3DShape::sEnvelopeFlag = envelope;
        J3DShapeMtx::sNBTFlag = nbt;
        J3DShapeMtx::sLODFlag = lod;
        J3DShapeMtx::sCurrentPipeline = pipeline;
        J3DShapeMtx::sTexMtxLoadType = texMtxLoadType;
        J3DShapeMtx::sCurrentScaleFlag = scaleFlag;
        memcpy(J3DShapeMtx::sMtxLoadCache, mtxCache, sizeof(mtxCache));
        J3DDifferedTexMtx::sTexGenBlock = texGenBlock;
        J3DDifferedTexMtx::sTexMtxObj = texMtxObj;
        J3DShapeMtxConcatView::sMtxPtrTbl[0] = concatTable[0];
        J3DShapeMtxConcatView::sMtxPtrTbl[1] = concatTable[1];
    }
    u32 hash() const {
        const unsigned char* bytes = reinterpret_cast<const unsigned char*>(this);
        u32 h = 2166136261u;
        for (size_t i = 0; i < sizeof(*this); i++)
            h = (h ^ bytes[i]) * 16777619u;
        return h;
    }
};
}
#endif

J3DError J3DDisplayListObj::newDisplayList(u32 maxSize) {
#if defined(DUSK_TARGET_3DS)
    mNativeOwnsList = true;
    mNativeMaterialRevision = 0;
#endif
    mMaxSize = ALIGN_NEXT(maxSize, 0x20);
    mpDisplayList[0] = JKR_NEW_ARRAY_ARGS(char, mMaxSize, 0x20);
    mpDisplayList[1] = JKR_NEW_ARRAY_ARGS(char, mMaxSize, 0x20);
    mSize = 0;

    if (mpDisplayList[0] == NULL || mpDisplayList[1] == NULL)
        return kJ3DError_Alloc;

    return kJ3DError_Success;
}

J3DError J3DDisplayListObj::newSingleDisplayList(u32 maxSize) {
#if defined(DUSK_TARGET_3DS)
    mNativeOwnsList = true;
    mNativeMaterialRevision = 0;
#endif
    mMaxSize = ALIGN_NEXT(maxSize, 0x20);
    mpDisplayList[0] = JKR_NEW_ARRAY_ARGS(char, mMaxSize, 0x20);
    mpDisplayList[1] = mpDisplayList[0];
    mSize = 0;

    if (mpDisplayList[0] == NULL)
        return kJ3DError_Alloc;

    return kJ3DError_Success;
}

int J3DDisplayListObj::single_To_Double() {
    if (mpDisplayList[0] == mpDisplayList[1]) {
        mpDisplayList[1] = JKR_NEW_ARRAY_ARGS(char, mMaxSize, 0x20);

        if (mpDisplayList[1] == NULL)
            return kJ3DError_Alloc;

        memcpy(mpDisplayList[1], mpDisplayList[0], mMaxSize);
        DCStoreRange(mpDisplayList[1], mMaxSize);
    }

    return kJ3DError_Success;
}

void J3DDisplayListObj::setSingleDisplayList(void* pDLData, u32 size) {
    J3D_ASSERT_NULLPTR(148, pDLData != NULL);

#if defined(DUSK_TARGET_3DS)
    mNativeOwnsList = false;
    mNativeMaterialRevision = 0;
#endif
    mMaxSize = ALIGN_NEXT(size, 0x20);
    mpDisplayList[0] = pDLData;
    mpDisplayList[1] = mpDisplayList[0];
    mSize = size;
}

void J3DDisplayListObj::swapBuffer() {
#if defined(DUSK_TARGET_3DS)
    // beginDL/beginPatch go through here. Writers that open the GD buffer
    // directly must also invalidate the material proof before editing.
    mNativeMaterialRevision = 0;
#endif
    void* pTmp = mpDisplayList[0];
    mpDisplayList[0] = mpDisplayList[1];
    mpDisplayList[1] = pTmp;
}

void J3DDisplayListObj::callDL() const {
#if defined(DUSK_PICA_GAME_DRAW)
    OSPanic(__FILE__,__LINE__,"J3D display-list execution is forbidden in the native model renderer");
#else
    GXCallDisplayList(mpDisplayList[0], mSize);

#endif
}

#if defined(DUSK_TARGET_3DS)
thread_local GDLObj J3DDisplayListObj::sGDLObj;

u32 J3DDisplayListObj::nativeMaterialRevision() {
    if (!mNativeOwnsList || !mpDisplayList[0] || !mSize)
        return 0;
    // Only the game-side packet compiler assigns proofs. Zero leaves the
    // normal byte comparison in place for borrowed lists and after overflow.
    static u32 nextRevision = 1;
    if (!mNativeMaterialRevision && nextRevision)
        mNativeMaterialRevision = nextRevision++;
    return mNativeMaterialRevision;
}
#else
DUSK_GAME_DATA GDLObj J3DDisplayListObj::sGDLObj;

DUSK_GAME_DATA s32 J3DDisplayListObj::sInterruptFlag;
#endif

void J3DDisplayListObj::beginDL() {
    swapBuffer();
#if !defined(DUSK_TARGET_3DS)
    sInterruptFlag = OSDisableInterrupts();
#endif
    GDInitGDLObj(&sGDLObj, (u8*)mpDisplayList[0], mMaxSize);
    GDSetCurrent(&sGDLObj);
}

u32 J3DDisplayListObj::endDL() {
    GDPadCurr32();
#if !defined(DUSK_TARGET_3DS)
    OSRestoreInterrupts(sInterruptFlag);
#endif
    mSize = GDGetGDLObjOffset(&sGDLObj);
    GDFlushCurrToMem();
    GDSetCurrent(NULL);
    return mSize;
}

void J3DDisplayListObj::beginPatch() {
    beginDL();
}

u32 J3DDisplayListObj::endPatch() {
#if !defined(DUSK_TARGET_3DS)
    OSRestoreInterrupts(sInterruptFlag);
#endif
    GDSetCurrent(NULL);
    return mSize;
}

int J3DPacket::entry(J3DDrawBuffer* pBuffer) {
    J3D_ASSERT_NULLPTR(290, pBuffer != NULL);
    return 1;
}

void J3DPacket::addChildPacket(J3DPacket* pPacket) {
    J3D_ASSERT_NULLPTR(304, pPacket != NULL);

    if (mpFirstChild == NULL) {
        mpFirstChild = pPacket;
    } else {
        pPacket->setNextPacket(mpFirstChild);
        mpFirstChild = pPacket;
    }
}

static u32 sDifferedRegister[8] = {
    J3DDiffFlag_AmbColor,
    J3DDiffFlag_MatColor,
    J3DDiffFlag_ColorChan,
    J3DDiffFlag_TevReg,
    J3DDiffFlag_Fog,
    J3DDiffFlag_Blend,
    J3DDiffFlag_KonstColor,
    J3DDiffFlag_TevStageIndirect,
};

static s32 sSizeOfDiffered[8] = {
    13,
    13,
    21,
    120,
    55,
    15,
    19,
    45,
};

J3DDrawPacket::J3DDrawPacket() {
    mFlags = 0;
#if defined(DUSK_TARGET_3DS)
    mNativeFlags = 0;
    mNativeTape = 0;
    mNativeDiff = 0;
#endif
    mpDisplayListObj = NULL;
    mpTexMtxObj = NULL;
}

J3DDrawPacket::~J3DDrawPacket() {}

J3DError J3DDrawPacket::newDisplayList(u32 size) {
    mpDisplayListObj = JKR_NEW J3DDisplayListObj();

    if (mpDisplayListObj == NULL)
        return kJ3DError_Alloc;

    J3DError ret = mpDisplayListObj->newDisplayList(size);
    if (ret != kJ3DError_Success)
        return ret;

    return kJ3DError_Success;
}

J3DError J3DDrawPacket::newSingleDisplayList(u32 size) {
    mpDisplayListObj = JKR_NEW J3DDisplayListObj();

    if (mpDisplayListObj == NULL)
        return kJ3DError_Alloc;

    J3DError ret = mpDisplayListObj->newSingleDisplayList(size);
    if (ret != kJ3DError_Success)
        return ret;

    return kJ3DError_Success;
}

void J3DDrawPacket::draw() {
#if defined(DUSK_PICA_GAME_DRAW)
    OSPanic(__FILE__,__LINE__,"Native custom J3D draw packet is not implemented");
#else
    callDL();

#endif
}

J3DMatPacket::J3DMatPacket() {
    mpInitShapePacket = NULL;
    mpShapePacket = NULL;
    mpMaterial = NULL;
    mMaterialID = 0xFFFFFFFF;
    mpTexture = NULL;
    mpMaterialAnm = NULL;
}

J3DMatPacket::~J3DMatPacket() {}

void J3DMatPacket::addShapePacket(J3DShapePacket* pShape) {
    if (mpShapePacket == NULL) {
        mpShapePacket = pShape;
    } else {
        pShape->setNextPacket(mpShapePacket);
        mpShapePacket = pShape;
    }
}

#if defined(DUSK_TARGET_3DS) && !defined(DUSK_PICA_GAME_DRAW)
// J3DMaterial.cpp: the native Link's kept diff (J3DNativeLinkDiff.h).
void J3DNativeLinkDiffForget(J3DMatPacket* packet);
#endif

void J3DMatPacket::beginDiff() {
#if defined(DUSK_TARGET_3DS) && !defined(DUSK_PICA_GAME_DRAW)
    // The original diff writes these lists: the record of what the kept
    // diff wrote in them no longer holds.
    if (mNativeDiff != 0)
        J3DNativeLinkDiffForget(this);
#endif
    mpInitShapePacket->beginDL();
}

void J3DMatPacket::endDiff() {
    mpInitShapePacket->endDL();
}

bool J3DMatPacket::isSame(J3DMatPacket* pOther) const {
    J3D_ASSERT_NULLPTR(521, pOther != NULL);
    return mMaterialID == pOther->mMaterialID && (mMaterialID & 0x80000000) == 0;
}

void J3DMatPacket::draw() {
#if defined(DUSK_TARGET_3DS) && defined(DUSK_GAME_DIAGNOSTICS)
    auto& probe = dusk::native::mirrorDrawProbe;
    if (probe.owner != 0) {
        unsigned matching = 0, shapes = 0;
        for (const auto* packet = getShapePacket(); packet != NULL && shapes < 1024;
             packet = static_cast<const J3DShapePacket*>(packet->getNextPacket())) {
            ++shapes;
            const auto* model = packet->getModel();
            matching += model != NULL && model->mNativeOwner == probe.owner;
        }
        if (matching != 0) {
            ++probe.packets;
            probe.shapes += matching;
            // A joined packet can carry another actor's shape. Leave that
            // packet intact so the probe removes only the chosen geometry.
            if (matching != shapes || shapes == 1024) {
                ++probe.mixed;
            } else if (probe.omit) {
                ++probe.omitted;
                return;
            }
        }
    }
#endif
#if defined(DUSK_PICA_GAME_DRAW)
    j3dSys.setTexture(mpTexture); // High-level game identity only, no GPU load.
    unsigned packets=0;
    for(auto* packet=getShapePacket();packet;packet=static_cast<J3DShapePacket*>(packet->getNextPacket())){
        if(++packets>1024)OSPanic(__FILE__,__LINE__,"Native model packet chain exceeds its bound");
        drawNativeGameShape(*packet);
    }
#else
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
#if defined(DUSK_TARGET_3DS)
    // profile-owner.txt (gx_profile.hpp): the named timers of this packet
    // run only for the chosen owner's models.
    struct NativeProfileOwnerFilter {
        bool masked;
        explicit NativeProfileOwnerFilter(const J3DMatPacket& packet) : masked(false) {
            if (dusk::native::gxNamedProfileOwner == 0 || !dusk::native::gxSparseVertexProfiling)
                return;
            const J3DShapePacket* shape = packet.getShapePacket();
            const unsigned owner = shape != NULL && shape->mpModel != NULL ? shape->mpModel->mNativeOwner : 0;
            if (owner != dusk::native::gxNamedProfileOwner) {
                masked = true;
                dusk::native::gxSparseVertexProfiling = false;
            }
        }
        ~NativeProfileOwnerFilter() {
            if (masked)
                dusk::native::gxSparseVertexProfiling = true;
        }
    } nativeProfileOwnerFilter(*this);
#endif
    NATIVE_J3D_PROFILE("j3d.matPacket");
#if defined(DUSK_TARGET_3DS)
    {
        // Calibration: what one named section adds to the section around it
        // (its own reading of the clock); the paint attribution subtracts it.
        NATIVE_J3D_PROFILE("timer.empty");
    }
    static const auto kindIndex = dusk::native::registerGxNamedProfile("j3d.packetKind");
    dusk::native::GxNamedProfileSpan kindSpan(kindIndex);
    // paintCalls: the kind matters only to native packets; while they are
    // off (the default: native-packets.txt) begin and the direct records
    // refuse every packet before they look at it, so it is not worked out.
    const bool nativePackets = !dusk::native::features::on(dusk::native::features::Id::paintCalls) || duskNativePacketsOn();
    const int nativeKind = nativePackets ? nativePacketKind(*this) : 0;
    if (nativeKind != 0 && duskNativeDirectEnabled() && drawNativeDirect(nativeKind))
        return;
    const bool nativePacket = nativePackets && duskNativePacketBegin(nativeKind);
    kindSpan.stop();
    // The native Link: a packet of the player actor's models. With a tape it
    // is not walked at all (drawNativeLink); else, or where its notes cannot
    // stand for the walk, the walk below is noted for a full tape, whatever
    // the tapes' own mode.
    int linkMode = 0;
    // `bgresident`: a room model's packet (d_a_bg.cpp) goes the direct way
    // too, and its tape keeps its last record (packet_tape.hpp).
    bool roomResident = false;
    if (!nativePacket && (linkMode = duskNativeLinkMode()) != 0) {
        const J3DShapePacket* first = getShapePacket();
        const unsigned owner = first != NULL && first->mpModel != NULL ? first->mpModel->mNativeOwner : 0;
        roomResident = dusk::native::features::preparedMirrorPacket(owner) ||
                       (owner != 0 && (mNativeFlags & J3DDrawPacket::NATIVE_ROOM_MODEL) != 0 &&
                        dusk::native::features::on(dusk::native::features::More::bgResident));
        if (first == NULL || first->mpModel == NULL || !(nativeDirectOwner(owner) || roomResident))
            linkMode = 0;
        else
            sNativeDirectOwner = owner;
    }
    // Profiled pictures: a room packet's whole draw on the game thread.
    struct ResidentClock {
        unsigned long long start;
        int shipped;
        explicit ResidentClock(bool room)
            : start(room && dusk::native::gxSparseVertexProfiling ? dusk::native::gxProfileTick() : 0), shipped(0) {}
        ~ResidentClock() {
            if (start != 0)
                duskNativeResidentTicks(dusk::native::gxProfileTick() - start, shipped);
        }
    } residentClock(linkMode != 0 && roomResident);
    int linkEnd = int(dusk::native::linknative::End::walk);
    // `nativeall`: another actor's packet rests 300 pictures after three
    // give-ups (packet_tape.cpp directGaveUp) and, while it rests, its walk
    // takes the ordinary tape: a full one would be made again every picture.
    bool linkRestWalk = false;
    if (linkMode != 0) {
        const bool player = sNativeDirectOwner == nativeLinkOwner;
        duskNativeDirectOwner(player ? 1 : 0);
        duskNativeDirectResident(roomResident ? 1 : 0);
        linkEnd = drawNativeLink();
        linkRestWalk = !player && linkEnd == int(dusk::native::linknative::End::walk) &&
                       duskNativeDirectResting(this, &mNativeTape, dNativeLod::drawPhase) != 0;
        if (linkEnd == int(dusk::native::linknative::End::shipped)) {
            residentClock.shipped = 1;
            return;
        }
    }
    const bool linkTapeVerify = linkEnd == int(dusk::native::linknative::End::tapeVerify);
    // 1: the packet's GX calls are noted; 2: the same in the tapes' verify
    // mode, which runs the packet a second time on the original path.
    const int tape = nativePacket || linkTapeVerify ? 0 :
                     linkMode != 0 && !linkRestWalk ? duskNativeLinkTapeBegin(this, &mNativeTape, dNativeLod::drawPhase) :
                                     duskNativeTapeBegin(this, &mNativeTape, dNativeLod::drawPhase);
    // The J3D state hash goes with the end of a noted walk in the tapes'
    // verify mode and where direct notes wait to be compared with it.
    const bool tapeState = tape == 2 || linkEnd == int(dusk::native::linknative::End::kept);
    NativeJ3DState tapeBefore;
    if (tape == 2)
        tapeBefore.save();
#endif
#if TARGET_PC 
    j3dSys.setTexture(mpTexture);
#endif
    {
        NATIVE_J3D_PROFILE("j3d.materialLoad");
        mpMaterial->load();
    }
    drawAfterLoad();
#if defined(DUSK_TARGET_3DS)
    if (nativePacket) {
        if (duskNativeDirectVerifying())
            duskNativeDirectRealState(NativeJ3DState().save().hash());
        duskNativePacketEnd();
    }
    if (linkTapeVerify) {
        // The tapes' verify mode: the direct record ran on the scratch bank
        // and J3D's state is the one the packet began with. The original
        // code above ran on the real bank; the two are compared.
        duskNativeTapeVerified(NativeJ3DState().save().hash());
    }
    if (tape != 0) {
        NATIVE_J3D_PROFILE("j3d.tapeEnd");
        if (duskNativeTapeEnd(this, &mNativeTape, tapeState ? NativeJ3DState().save().hash() : 0)) {
            // Verify mode: the packet was applied from its tape to a scratch
            // bank. The original code now runs on the real one, from the J3D
            // state the packet began with, and the two are compared.
            tapeBefore.restore();
            j3dSys.setTexture(mpTexture);
            mpMaterial->load();
            drawAfterLoad();
            duskNativeTapeVerified(NativeJ3DState().save().hash());
        }
    }
#endif
#endif
}

#if !defined(DUSK_PICA_GAME_DRAW)
// The original code of J3DMatPacket::draw after the material load.
void J3DMatPacket::drawAfterLoad() {
#if DEBUG && TARGET_PC
    if (mpMaterial->mMaterialName != nullptr) {
        char buf[64];
        snprintf(buf, sizeof(buf), "Mat: %s", mpMaterial->mMaterialName);
        GXPushDebugGroup(buf);
    }
#endif

    {
        NATIVE_J3D_PROFILE("j3d.materialDL");
        callDL();
    }

    J3DShapePacket* packet = getShapePacket();
#if TARGET_PC
    packet->mpModel->getVertexBuffer()->setArray();
#endif
    {
        NATIVE_J3D_PROFILE("j3d.preDraw");
        packet->getShape()->loadPreDrawSetting();
    }

    while (packet != NULL) {
        if (packet->getDisplayListObj() != NULL) {
            NATIVE_J3D_PROFILE("j3d.shapeDL");
#if defined(DUSK_TARGET_3DS)
            // A packet tape keeps this list's shape, not its values: J3D
            // writes them again every picture.
            duskNativeTapeDifferential(1);
            packet->getDisplayListObj()->callDL();
            duskNativeTapeDifferential(0);
#else
            packet->getDisplayListObj()->callDL();
#endif
        }

        {
            NATIVE_J3D_PROFILE("j3d.shapeDraw");
            packet->drawFast();
        }
        packet = (J3DShapePacket*)packet->getNextPacket();
    }

    J3DShape::resetVcdVatCache();

#if DEBUG && TARGET_PC
    if (mpMaterial->mMaterialName != nullptr) {
        GXPopDebugGroup();
    }
#endif
}
#endif

#if defined(DUSK_TARGET_3DS) && !defined(DUSK_PICA_GAME_DRAW)
// Direct record (runtime/native_packets.hpp): the record operations this
// packet's original code makes, entered from the J3D data without GX calls
// (the material's texture loads still go through GX, captured). True: the
// packet is done. False: the caller runs the original code (an operation
// could not be entered: nothing of it ran; or verify mode: the record is
// kept, the J3D state put back, and the original code is captured and
// compared with it).
bool J3DMatPacket::drawNativeDirect(int kind) {
    if (mpDisplayListObj == NULL || getShapePacket() == NULL || getShapePacket()->getShape() == NULL) {
        duskNativeDirectFallback("direct: no list or shape");
        return false;
    }
    unsigned count = 0;
    for (const J3DShapePacket* packet = getShapePacket(); packet != NULL;
         packet = static_cast<const J3DShapePacket*>(packet->getNextPacket())) {
        if (++count > 1024) {
            duskNativeDirectFallback("direct: over 1024 shapes");
            return false;
        }
        if (packet->getShape() != NULL) {
            if (const char* why = packet->getShape()->nativeDirectEligible()) {
                duskNativeDirectFallback(why);
                return false;
            }
        }
    }
    NativeJ3DState before;
    before.save();
    if (!duskNativeDirectBegin(kind))
        return false;
    j3dSys.setTexture(mpTexture);
    mpMaterial->load();
    if (!duskNativeDirectOpen()) {
        // The material load ended the capture (a palette load) and ran on
        // the original path: the rest of the packet follows it there.
        duskNativeDirectFallback("direct: material load");
        drawAfterLoad();
        return true;
    }
    bool okay = duskNativeDirectList(mpDisplayListObj->mpDisplayList[0], mpDisplayListObj->mSize);
    J3DShapePacket* packet = getShapePacket();
    if (okay) {
        packet->mpModel->getVertexBuffer()->setArray();
        okay = packet->getShape()->nativeDirectPreDraw();
    }
    for (; okay && packet != NULL; packet = static_cast<J3DShapePacket*>(packet->getNextPacket())) {
        if (packet->getDisplayListObj() != NULL)
            okay = duskNativeDirectList(packet->getDisplayListObj()->mpDisplayList[0], packet->getDisplayListObj()->mSize);
        if (!okay)
            break;
        const int result = packet->drawNativeDirect();
        if (result == J3DShape::nativeRefused) {
            okay = false;
        } else if (result == J3DShape::nativeEnded) {
            // The capture ended inside this shape (what it held ran on the
            // original path, the shape was finished there): the rest of the
            // packet follows on the original path, as drawAfterLoad's loop.
            for (packet = static_cast<J3DShapePacket*>(packet->getNextPacket()); packet != NULL;
                 packet = static_cast<J3DShapePacket*>(packet->getNextPacket())) {
                if (packet->getDisplayListObj() != NULL)
                    packet->getDisplayListObj()->callDL();
                packet->drawFast();
            }
            J3DShape::resetVcdVatCache();
            duskNativeDirectFallback("direct: shape ended the record");
            duskNativePacketEnd();
            return true;
        }
    }
    J3DShape::resetVcdVatCache();
    if (!okay) {
        duskNativeDirectAbort("direct: operation refused");
        before.restore();
        return false;
    }
    if (!duskNativeDirectVerifying()) {
        duskNativeDirectEnd(0);
        return true;
    }
    duskNativeDirectEnd(NativeJ3DState().save().hash());
    before.restore();
    return false;
}

// drawFast as a direct record (J3DShape::nativeDirectDrawFast).
int J3DShapePacket::drawNativeDirect() {
    if (checkFlag(J3DShpFlag_Hidden) || mpShape == NULL)
        return J3DShape::nativeDirect;
    prepareDraw();
    if (mpTexMtxObj != NULL) {
        J3DDifferedTexMtx::sTexGenBlock = mpShape->getMaterial()->getTexGenBlock();
        J3DDifferedTexMtx::sTexMtxObj = getTexMtxObj();
    } else {
        J3DDifferedTexMtx::sTexGenBlock = NULL;
    }
    const unsigned casterSlot =
        mpModel != NULL && mpBaseMtxPtr == (Mtx*)j3dSys.getViewMtx() ? mpModel->mNativeShadowSlot : 0;
    if (casterSlot != 0)
        duskNativeShadowCaster(casterSlot);
    const NativeFadeScope fadeScope(*this);
    const J3DShape::NativeDirect result = mpShape->nativeDirectDrawFast();
    if (casterSlot != 0)
        duskNativeShadowCaster(0);
    return result;
}
#endif

#if defined(DUSK_TARGET_3DS) && !defined(DUSK_PICA_GAME_DRAW)
static J3DShape::NativeLod nativeLodOf(const J3DShapePacket& packet, unsigned casterSlot);

// ---- the native Link (platforms/3ds/runtime/link_native.hpp) ----
// J3DMatPacket::draw for a packet of the player actor's models that has a
// tape: its notes are written from J3D's data, in the order and with the
// values the tape's capture of the walk would note them, and the tape ships
// its record from them. No GX call is made and the stream is not touched.
// J3D's own state moves exactly as the walk moves it (the same assignments in
// the same order), so after a shipped packet it is the walk's. Anything else
// (no tape, a case the notes do not cover, a miss, a refusal, verify mode)
// puts that state and the diagnostic counts back: the caller's walk then
// starts where the packet started.
int J3DMatPacket::drawNativeLink() {
    NATIVE_J3D_PROFILE("linknative.build");
    using dusk::native::linknative::End;
    int wantsState = 0;
    dusk::native::linknative::Notes* notes = duskNativeLinkBegin(this, &mNativeTape, dNativeLod::drawPhase, &wantsState);
    if (notes == NULL)
        return int(End::walk);
    NativeJ3DState before;
    {
        NATIVE_J3D_PROFILE("linknative.state");
        before.save();
    }
    const J3DShape::NativeLinkCounts shapeCounts = J3DShape::nativeLinkCounts();
    dusk::native::model_lod::Counters& lodCounts = dusk::native::model_lod::counters();
    const u32 shadowShapes = lodCounts.shadowShapes, shadowReduced = lodCounts.shadowReduced;
    const u16 paintOwner = dusk::native::gxPaintOwner;
    int end = int(End::walk);
    if (const unsigned why = nativeLinkNotes(notes)) {
        duskNativeLinkFallback(why);
    } else {
        NATIVE_J3D_PROFILE("linknative.end");
        end = duskNativeLinkEnd(this, &mNativeTape, wantsState ? NativeJ3DState().save().hash() : 0);
    }
    if (end != int(End::shipped)) {
        NATIVE_J3D_PROFILE("linknative.restore");
        before.restore();
        J3DShape::setNativeLinkCounts(shapeCounts);
        lodCounts.shadowShapes = shadowShapes;
        lodCounts.shadowReduced = shadowReduced;
        // The label of what is drawn next: the walk's shapes set it again,
        // and what it issues before its first shape keeps the label it had.
        dusk::native::gxPaintOwner = paintOwner;
    }
    return end;
}

// draw's `mpMaterial->load()` and drawAfterLoad as notes. 0, or the
// linknative::Fallback that stopped them.
unsigned J3DMatPacket::nativeLinkNotes(dusk::native::linknative::Notes* notes) {
    using dusk::native::linknative::Fallback;
    J3DShapePacket* packet = getShapePacket();
    if (mpMaterial == NULL || mpDisplayListObj == NULL || packet == NULL || packet->getShape() == NULL ||
        packet->mpModel == NULL)
        return unsigned(Fallback::packetData);
    j3dSys.setTexture(mpTexture);
    // The material's own load: J3D's code, with its texture loads written
    // into the notes (J3DTexture::loadGX).
    j3dNativeLinkTextures.notes = notes;
    j3dNativeLinkTextures.load = duskNativeLinkTexture;
    j3dNativeLinkTextures.refused = false;
    {
        NATIVE_J3D_PROFILE("linknative.material");
        mpMaterial->load();
    }
    j3dNativeLinkTextures.notes = NULL;
    if (j3dNativeLinkTextures.refused)
        return unsigned(Fallback::texture);

    // drawAfterLoad: the material list, the first shape's vertex setup and
    // current matrix, then every shape packet: its differential list (this
    // picture's bytes are read when the notes are compared and shipped) and
    // its shape.
    if (dusk::native::features::preparedMirrorPacket(sNativeDirectOwner)) {
        notes->materialAt = notes->used;
        notes->materialRevision = mpDisplayListObj->nativeMaterialRevision();
    }
    notes->list(mpDisplayListObj->mpDisplayList[0], mpDisplayListObj->mSize, false);
    NATIVE_J3D_PROFILE("linknative.shapes");
    packet->mpModel->getVertexBuffer()->setArray();
    if (const unsigned why = packet->getShape()->nativeLinkPreDraw(notes))
        return why;
    for (unsigned count = 0; packet != NULL; packet = static_cast<J3DShapePacket*>(packet->getNextPacket())) {
        if (++count > 1024)
            return unsigned(Fallback::packetData);
        if (J3DDisplayListObj* list = packet->getDisplayListObj())
            notes->list(list->mpDisplayList[0], list->mSize, true);
        if (const unsigned why = packet->drawNativeLink(notes))
            return why;
    }
    J3DShape::resetVcdVatCache();
    return 0;
}

// J3DShapePacket::drawFast as notes.
unsigned J3DShapePacket::drawNativeLink(dusk::native::linknative::Notes* notes) {
    using dusk::native::linknative::Fallback;
    if (checkFlag(J3DShpFlag_Hidden) || mpShape == NULL)
        return 0;
    // Another actor's model in the chain (packets of one material may be
    // joined when they are entered) is not admitted.
    if (mpModel == NULL || mpMtxBuffer == NULL || mpBaseMtxPtr == NULL || mpModel->mNativeOwner != sNativeDirectOwner)
        return unsigned(Fallback::packetData);
    prepareDraw();

    if (mpTexMtxObj != NULL) {
        J3DDifferedTexMtx::sTexGenBlock = mpShape->getMaterial()->getTexGenBlock();
        J3DDifferedTexMtx::sTexMtxObj = getTexMtxObj();
    } else {
        J3DDifferedTexMtx::sTexGenBlock = NULL;
    }

    const NativeFadeScope fadeScope(*this);
    if (J3DNativeInstancesOf(mpModel) != NULL)
        return unsigned(Fallback::instances);
    const unsigned casterSlot =
        mpModel != NULL && mpBaseMtxPtr == (Mtx*)j3dSys.getViewMtx() ? mpModel->mNativeShadowSlot : 0;
    if (casterSlot != 0) {
        duskNativeShadowCaster(casterSlot);
    }
    J3DShape::sNativeLod = nativeLodOf(*this, casterSlot);
    // The far sheen level of detail changes the material with GX calls of
    // its own around the shape (NativeFarSheenScope).
    const unsigned why = hasFarSheenLod(*this) ? unsigned(Fallback::farSheen) : mpShape->nativeLinkDrawFast(notes);
    J3DShape::sNativeLod = J3DShape::NativeLod();
    if (casterSlot != 0) {
        duskNativeShadowCaster(0);
    }
    return why;
}
#endif

J3DShapePacket::J3DShapePacket() {
    mpShape = NULL;
    mpMtxBuffer = NULL;
    mpBaseMtxPtr = NULL;
    mDiffFlag = 0;
    mpModel = NULL;
#if defined(DUSK_TARGET_3DS)
    mNativeLodShape = NULL;
    mNativeLodPhase = 0;
    mNativeLod = 0;
    mRoomDetail = originalRoomDetail;
    mRoomOpacity = 255;
    mRoomProxyLevel = 0;
#endif
}

J3DShapePacket::~J3DShapePacket() {}

u32 J3DShapePacket::calcDifferedBufferSize(u32 diffFlags) {
    u32 bufferSize = 0;

    for (u32 i = 0; i < 8; i++) {
        if ((diffFlags & sDifferedRegister[i]) != 0) {
            bufferSize += sSizeOfDiffered[i];
        }
    }

    u32 lightObjNum = getDiffFlag_LightObjNum(diffFlags);
    bufferSize += lightObjNum * 0x48;

    u32 texGenNum = getDiffFlag_TexGenNum(diffFlags);
    if (texGenNum != 0) {
        u32 mat_texGenNum = mpShape->getMaterial()->getTexGenNum();
        u32 sp30 = texGenNum > mat_texGenNum ? texGenNum : mat_texGenNum;

        if (diffFlags & J3DDiffFlag_TexGen) {
            bufferSize += calcDifferedBufferSize_TexGenSize(sp30);
        } else {
            bufferSize += calcDifferedBufferSize_TexMtxSize(sp30);
        }
    }

    u32 texNoNum = getDiffFlag_TexNoNum(diffFlags);
    if (texNoNum != 0) {
        u8 sp9;
        if (mpShape->getMaterial()->getTevStageNum() > 8) {
            sp9 = 8;
        } else {
            sp9 = mpShape->getMaterial()->getTevStageNum();
        }

        u32 mat_texNoNum = sp9;
        u32 sp24 = texNoNum > mat_texNoNum ? texNoNum : mat_texNoNum;

        if (diffFlags & J3DDiffFlag_TexCoordScale) {
            bufferSize += calcDifferedBufferSize_TexNoAndTexCoordScaleSize(sp24);
        } else {
            bufferSize += calcDifferedBufferSize_TexNoSize(sp24);
        }
    }

    u32 tevStageNum = getDiffFlag_TevStageNum(diffFlags);
    if (tevStageNum != 0) {
        u8 sp8;
        if (mpShape->getMaterial()->getTevStageNum() > 8) {
            sp8 = 8;
        } else {
            sp8 = mpShape->getMaterial()->getTevStageNum();
        }

        u32 mat_tevStageNum = sp8;
        u32 sp18 = tevStageNum > mat_tevStageNum ? tevStageNum : mat_tevStageNum;

        bufferSize += calcDifferedBufferSize_TevStageSize(sp18);
        if (diffFlags & J3DDiffFlag_TevStageIndirect) {
            bufferSize += calcDifferedBufferSize_TevStageDirectSize(sp18);
        }
    }

    return OSRoundUp32B(bufferSize);
}

int J3DShapePacket::newDifferedDisplayList(u32 diffFlags) {
    mDiffFlag = diffFlags;

    u32 bufSize = calcDifferedBufferSize(diffFlags);
    int ret = newDisplayList(bufSize);
    if (ret != kJ3DError_Success) {
        return ret;
    }

    J3DDisplayListObj* dlobj = getDisplayListObj();
    setDisplayListObj(dlobj);
    return kJ3DError_Success;
}

void J3DShapePacket::prepareDraw() const {
#if defined(DUSK_TARGET_3DS)
    // Measured dump: what this shape issues belongs to its model's owner.
    duskNativePaintOwner(mpModel->mNativeOwner);
#endif
    mpModel->getVertexBuffer()->setArray();
    j3dSys.setModel(mpModel);
#if TARGET_PC
    if (mpModel->getMtxCalcMode() == 2) {
        mpModel->prepare_presentation_view();
    }
#endif
    j3dSys.setShapePacket((J3DShapePacket*)this);

    J3DShapeMtx::setLODFlag(mpModel->checkFlag(J3DMdlFlag_EnableLOD) != 0);

    if (mpModel->checkFlag(J3DMdlFlag_SkinPosCpu)) {
        mpShape->onFlag(J3DShpFlag_SkinPosCpu);
    } else {
        mpShape->offFlag(J3DShpFlag_SkinPosCpu);
    }

    if (mpModel->checkFlag(J3DMdlFlag_SkinNrmCpu) &&
        mpShape->checkFlag(J3DShpFlag_EnableLod) == false)
    {
        mpShape->onFlag(J3DShpFlag_SkinNrmCpu);
    } else {
        mpShape->offFlag(J3DShpFlag_SkinNrmCpu);
    }

    mpShape->setCurrentViewNoPtr(mpMtxBuffer->getCurrentViewNoPtr());
    mpShape->setScaleFlagArray(mpMtxBuffer->getScaleFlagArray());
    mpShape->setDrawMtx(mpMtxBuffer->getDrawMtxPtrPtr());

    if (!mpShape->getNBTFlag()) {
        mpShape->setNrmMtx(mpMtxBuffer->getNrmMtxPtrPtr());
    } else {
        mpShape->setNrmMtx(mpMtxBuffer->mpBumpMtxArr[1][mpShape->getBumpMtxOffset()]);
    }

    mpModel->getModelData()->syncJ3DSysFlags();
}

#if defined(DUSK_TARGET_3DS) && !defined(DUSK_PICA_GAME_DRAW)
// Levels of detail of this draw (include/d/d_native_lod.h rules "levels" and
// "shadowlevels"): the scene level chosen at entry, and for a shadow caster
// the coarsest level whose error stays under the limit in the caster's tile
// of the shadow image. Only the scene's own view, only the packets entered
// in the latest draw phase.
static J3DShape::NativeLod nativeLodOf(const J3DShapePacket& packet, unsigned casterSlot) {
    namespace features = dusk::native::features;
    J3DShape::NativeLod lod = {NULL, 0, 0};
    if (packet.mNativeLodShape == NULL || packet.mNativeLodPhase != dNativeLod::drawPhase || packet.mpModel == NULL ||
        packet.getBaseMtxPtr() != (Mtx*)j3dSys.getViewMtx())
    {
        return lod;
    }
    const auto& shape = *static_cast<const dusk::native::model_lod::Shape*>(packet.mNativeLodShape);
    lod.shape = &shape;
    if (shape.foliage) {
        if (features::on(features::Id::modelLod) && features::on(features::Id::roomFoliage) &&
            dNativeLod::config().levelPixels > 0.f)
            lod.scene = dusk::native::model_lod::foliageSelection;
        return lod;
    }
    unsigned baselineScene = 0;
    bool linkBodyLower = false;
    if (features::on(features::Id::modelLod)) {
        unsigned scene = packet.mNativeLod;
        if (scene & dusk::native::model_lod::mirrorSceneOnly)
            scene = casterSlot != 0 ? (scene >> 4) & 7u : scene & 15u;
        else if (scene & dusk::native::model_lod::linkBodySelection) {
            baselineScene = (scene >> 4) & 3u;
            scene &= 15u;
            linkBodyLower = true;
        }
        lod.scene = shape.protectedRim ? std::max(scene, unsigned(std::min(shape.levels, packet.mRoomProxyLevel))) : scene;
    }
    if (casterSlot != 0 && features::on(features::Id::shadowLod)) {
        const Vec& scale = *packet.mpModel->getBaseScale();
        f32 s = std::fabs(scale.x);
        s = std::fabs(scale.y) > s ? std::fabs(scale.y) : s;
        s = std::fabs(scale.z) > s ? std::fabs(scale.z) : s;
        // The tile does not move with the camera: no hysteresis needed.
        lod.shadow = u8(dNativeLod::chooseLevel(shape.error.data(), shape.levels, packet.mpModel->mNativeShadowUnitPixels * s,
                                                dNativeLod::config().shadowLevelPixels, shape.levels));
        dusk::native::model_lod::Counters& counted = dusk::native::model_lod::counters();
        counted.shadowShapes++;
        counted.shadowReduced += lod.shadow > (linkBodyLower ? baselineScene : lod.scene);
    }
    // A body draw can be submitted to the screen and also remembered for
    // the shadow atlas. The latter keeps the decision of the original path.
    if (linkBodyLower) {
        // Keep the original scene level too, for the interpreter which does
        // not have a separate screen and caster submission.
        lod.shadow = u8(std::max(baselineScene, unsigned(lod.shadow)) | (baselineScene << 4) |
                        dusk::native::model_lod::separateLinkCaster);
    }
    return lod;
}

#endif

void J3DShapePacket::draw() {
#if defined(DUSK_PICA_GAME_DRAW)
    drawNativeGameShape(*this);
#else
    if (!checkFlag(J3DShpFlag_Hidden) && mpShape != NULL) {
        prepareDraw();

        if (mpTexMtxObj != NULL) {
            J3DDifferedTexMtx::sTexGenBlock = mpShape->getMaterial()->getTexGenBlock();
            J3DDifferedTexMtx::sTexMtxObj = getTexMtxObj();
        } else {
            J3DDifferedTexMtx::sTexGenBlock = NULL;
        }

        if (mpDisplayListObj != NULL) {
            mpDisplayListObj->callDL();
        }

#if defined(DUSK_TARGET_3DS)
        const NativeFadeScope fadeScope(*this);
        if (const J3DNativeInstances* instances = J3DNativeInstancesOf(mpModel)) {
            // J3DShape::draw for every model of the batch (J3DNativeInstances.h).
            J3DShape::resetVcdVatCache();
            mpShape->loadPreDrawSetting();
            J3DNativeInstancesDraw(mpShape, *this, *instances);
            return;
        }
        // Only the scene's own view counts: a mirror draws the same model
        // again through a reflected matrix, which is not the caster.
        const unsigned casterSlot =
            mpModel != NULL && mpBaseMtxPtr == (Mtx*)j3dSys.getViewMtx() ?
                mpModel->mNativeShadowSlot : 0;
        if (casterSlot != 0) {
            duskNativeShadowCaster(casterSlot);
        }
        J3DShape::sNativeLod = nativeLodOf(*this, casterSlot);
        const NativeFarSheenScope sheen(*this);
        mpShape->draw();
        J3DShape::sNativeLod = J3DShape::NativeLod();
        if (casterSlot != 0) {
            duskNativeShadowCaster(0);
        }
#else
        mpShape->draw();
#endif
    }

#endif
}

void J3DShapePacket::drawFast() {
#if defined(DUSK_PICA_GAME_DRAW)
    drawNativeGameShape(*this);
#else
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    if (!checkFlag(J3DShpFlag_Hidden) && mpShape != NULL) {
#if defined(DUSK_TARGET_3DS)
        static const auto prepareIndex = dusk::native::registerGxNamedProfile("j3d.prepareDraw");
        dusk::native::GxNamedProfileSpan prepareSpan(prepareIndex);
#endif
        prepareDraw();

        if (mpTexMtxObj != NULL) {
            J3DDifferedTexMtx::sTexGenBlock = mpShape->getMaterial()->getTexGenBlock();
            J3DDifferedTexMtx::sTexMtxObj = getTexMtxObj();
        } else {
            J3DDifferedTexMtx::sTexGenBlock = NULL;
        }

#if defined(DUSK_TARGET_3DS)
        const NativeFadeScope fadeScope(*this);
        if (const J3DNativeInstances* instances = J3DNativeInstancesOf(mpModel)) {
            prepareSpan.stop();
            // drawFast for every model of the batch (J3DNativeInstances.h).
            J3DNativeInstancesDraw(mpShape, *this, *instances);
            return;
        }
        // Only the scene's own view counts: a mirror draws the same model
        // again through a reflected matrix, which is not the caster.
        const unsigned casterSlot =
            mpModel != NULL && mpBaseMtxPtr == (Mtx*)j3dSys.getViewMtx() ?
                mpModel->mNativeShadowSlot : 0;
        prepareSpan.stop();
        if (casterSlot != 0) {
            duskNativeShadowCaster(casterSlot);
        }
        J3DShape::sNativeLod = nativeLodOf(*this, casterSlot);
        const NativeFarSheenScope sheen(*this);
        mpShape->drawFast();
        J3DShape::sNativeLod = J3DShape::NativeLod();
        if (casterSlot != 0) {
            duskNativeShadowCaster(0);
        }
#else
        mpShape->drawFast();
#endif
    }

#endif
}

void J3DPacket::draw() {}

int J3DMatPacket::entry(J3DDrawBuffer* pBuffer) {
    J3DDrawBuffer::sortFunc func = J3DDrawBuffer::sortFuncTable[pBuffer->getSortMode()];
    return (pBuffer->*func)(this);
}
