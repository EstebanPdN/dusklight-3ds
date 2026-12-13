#ifndef J3DMODEL_H
#define J3DMODEL_H

#include "JSystem/J3DGraphAnimator/J3DSkinDeform.h"
#include "JSystem/J3DGraphBase/J3DPacket.h"
#include <types.h>
#if defined(DUSK_PICA_GAME_DRAW)
#include "../../../../../platforms/3ds/native/game_draw_api.hpp"
#endif

enum J3DMdlFlag {
    J3DMdlFlag_None                           = 0x0,
    /* 0x00001 */ J3DMdlFlag_Unk1             = 0x1,
    /* 0x00002 */ J3DMdlFlag_UseDefaultJ3D    = 0x2,
    /* 0x00004 */ J3DMdlFlag_SkinPosCpu       = 0x4,
    /* 0x00008 */ J3DMdlFlag_SkinNrmCpu       = 0x8,
    /* 0x00010 */ J3DMdlFlag_EnableLOD        = 0x10, 
    /* 0x20000 */ J3DMdlFlag_UseSharedDL      = 0x20000,
    /* 0x40000 */ J3DMdlFlag_UseSingleDL      = 0x40000,
    /* 0x80000 */ J3DMdlFlag_DifferedDLBuffer = 0x80000,
};

/**
 * @ingroup jsystem-j3d
 * 
 */
struct J3DUnkCalc1 {
    virtual void calc(J3DModel* model);
};

/**
 * @ingroup jsystem-j3d
 * 
 */
struct J3DUnkCalc2 {
    virtual void unk();
    virtual void calc(J3DModelData* mpModelData);
};

typedef void (*J3DCalcCallBack)(J3DModel*, u32 timing);

/**
 * @ingroup jsystem-j3d
 * 
 */
class J3DModel {
public:
    J3DModel() {
        initialize();
    }

    J3DModel(J3DModelData* pModelData, u32 mdlFlags, u32 mtxBufferFlag) {
        initialize();
        entryModelData(pModelData, mdlFlags, mtxBufferFlag);
    }

    void initialize();
    s32 entryModelData(J3DModelData*, u32, u32);
#if defined(DUSK_PICA_GAME_DRAW)
    bool drawNativeShape(unsigned shape);
    bool copyNativePalette(const dusk::pica::UniformBinding&, dusk::pica::Palette&);
#endif
    s32 createShapePacket(J3DModelData*);
    s32 createMatPacket(J3DModelData*, u32);
    s32 newDifferedDisplayList(u32);
    void lock();
    void unlock();
    void diff();
    s32 setDeformData(J3DDeformData*, u32);
    s32 setSkinDeform(J3DSkinDeform*, u32);
    void calcAnmMtx();
    void calcWeightEnvelopeMtx();
    void calcNrmMtx();
    void calcBumpMtx();
    void calcBBoardMtx();
    void prepareShapePackets();
    void ptrToIndex();
    void makeDL();

    virtual void update();
    virtual void entry();
    virtual void calc();
    virtual void calcMaterial();
    virtual void calcDiffTexMtx();
    virtual void viewCalc();
    virtual ~J3DModel() {
#if defined(DUSK_PICA_GAME_DRAW)
        dusk::pica::game::forget(this);
#endif
    }

#if TARGET_PC
    void calc_presentation_base_mtx();
    void prepare_presentation_view();
#endif

    J3DModelData* getModelData() { return mModelData; }

    void onFlag(u32 flag) { mFlags |= flag; }
    void offFlag(u32 flag) { mFlags &= ~flag; }
    bool checkFlag(u32 flag) const { return (mFlags & flag) ? true : false; }

    bool isCpuSkinningOn() const { return (mFlags & J3DMdlFlag_SkinPosCpu) && (mFlags & J3DMdlFlag_SkinNrmCpu); }

    Mtx& getBaseTRMtx() { return mBaseTransformMtx; }
    void setBaseTRMtx(Mtx m) { MTXCopy(m, mBaseTransformMtx); }
    u32 getMtxCalcMode() { return mFlags & (J3DMdlFlag_Unk1 | J3DMdlFlag_UseDefaultJ3D); }
    J3DVertexBuffer* getVertexBuffer() { return (J3DVertexBuffer*)&mVertexBuffer; }
    J3DMatPacket* getMatPacket(u16 idx) const { return &mMatPacket[idx]; }
    J3DShapePacket* getShapePacket(u16 idx) const { return &mShapePacket[idx]; }
    J3DMtxBuffer* getMtxBuffer() { return mMtxBuffer; }
    void setScaleFlag(int idx, u8 flag) { mMtxBuffer->setScaleFlag(idx, flag); }
    Mtx33* getBumpMtxPtr(int idx) { return mMtxBuffer->getBumpMtxPtr(idx); }
    Mtx33* getNrmMtxPtr() { return mMtxBuffer->getNrmMtxPtr(); }
    Mtx* getDrawMtxPtr() { return mMtxBuffer->getDrawMtxPtr(); }
    void setBaseScale(const Vec& scale) { mBaseScale = scale; }
    void setUserArea(uintptr_t area) { mUserArea = area; }
    uintptr_t getUserArea() const { return mUserArea; }
    Vec* getBaseScale() { return &mBaseScale; }
#if TARGET_PC
    void setAnmMtx(int jointNo, Mtx m);
    void forgetMtx();
#else
    void setAnmMtx(int jointNo, Mtx m) {
        mMtxBuffer->setAnmMtx(jointNo, m);
    }
#endif
#if defined(DUSK_TARGET_3DS)
    // logic.txt jointmask (m_Do_ext.cpp): a read of a joint is watched while
    // the rule learns or verifies the model, and makes the whole calc first
    // when a partial calc left the joint out.
    MtxP getAnmMtx(int jointNo);
#else
    MtxP getAnmMtx(int jointNo) { return mMtxBuffer->getAnmMtx(jointNo); }
#endif
    MtxP getWeightAnmMtx(int i) { return mMtxBuffer->getWeightAnmMtx(i); }
    J3DSkinDeform* getSkinDeform() { return mSkinDeform; }

    /* 0x04 */ J3DModelData* mModelData;
    /* 0x08 */ u32 mFlags;
    /* 0x0C */ u32 mDiffFlag;
    /* 0x10 */ J3DCalcCallBack mCalcCallBack;
    /* 0x14 */ uintptr_t mUserArea;
    /* 0x18 */ Vec mBaseScale;
    /* 0x24 */ Mtx mBaseTransformMtx;
    /* 0x54 */ Mtx mInternalView;
    /* 0x84 */ J3DMtxBuffer* mMtxBuffer;
    /* 0x88 */ J3DVertexBuffer mVertexBuffer;
    /* 0xC0 */ J3DMatPacket* mMatPacket;
    /* 0xC4 */ J3DShapePacket* mShapePacket;
    /* 0xC8 */ J3DDeformData* mDeformData;
    /* 0xCC */ J3DSkinDeform* mSkinDeform;
    /* 0xD0 */ J3DVtxColorCalc* mVtxColorCalc;
    /* 0xD4 */ J3DUnkCalc1* mUnkCalc1;
    /* 0xD8 */ J3DUnkCalc2* mUnkCalc2;
#if defined(DUSK_TARGET_3DS)
    // Native model shadows: caster slot of this frame (0 = casts no shadow).
    u8 mNativeShadowSlot;
    // Native level of detail, rule "skin" (include/d/d_native_lod.h): calc()
    // left the skin (envelope) matrices to viewCalc(), the only reader.
    u8 mNativeEnvelopePending;
    // Measured dump: the process whose draw method entered the model this
    // picture (profile name + 1, 0 none; platforms/3ds/runtime/gx_profile.hpp).
    u16 mNativeOwner;
    // Native model shadows: pixels of the caster's tile of the shadow image
    // per world unit (d_drawlist.cpp imageDraw), for the shadow's level of
    // detail; 0 when the model casts no shadow this frame.
    f32 mNativeShadowUnitPixels;
    // Rule "fade" (include/d/d_native_lod.h): the opacity the model was
    // entered with in draw phase mNativeFadePhase (255: drawn as the
    // original), and the state of the rule's hysteresis.
    u32 mNativeFadePhase;
    u8 mNativeFade;
    bool mNativeFarSheen;  // Material LOD chosen at entry for this view.
    // logic.txt jointmask (m_Do_ext.cpp; in the padding before
    // mNativeCalcSerial): 0 nothing, 1 the reads of the joints are watched
    // (learning or verify calc), 2 a partial calc is pending, 3 watched after a
    // culljoints calc until the draw phase; with the rule's slot (1, 3) or
    // record (2) index + 1.
    u8 mNativeJointState;
    u8 mNativeJointIndex;
    // logic.txt calcwait (include/d/d_native_logic.h): sNativePaintSerial when
    // calc() last ran; the painter of every picture advances the serial.
    u32 mNativeCalcSerial;
    // The native Link's kept diff (J3DMaterial.cpp, J3DNativeLinkDiff.h
    // ownersDistinct): 0 not looked at since createMatPacket made the material
    // packets, 1 each has a first shape packet of its own, 2 two share one
    // (the model is left to J3D's own diff).
    u8 mNativeDiffOwners;
    static u32 sNativePaintSerial;
    // logic.txt rdjoints (d_a_e_rd.cpp): calc() for the joints of `visit`
    // (bit = joint number, closed under parents) of a model without CPU-written
    // arrays or a calc callback; false (nothing done) for any other model.
    bool nativeCalcPartial(unsigned long long visit);
    // Set by the game loop while a logic tick whose picture is not drawn runs.
    static bool sNativeDeferEnvelope;
    // Set by the game loop while a logic tick whose picture is not drawn runs
    // (measurement: j3d.calc.nodraw).
    static bool sNativeTickNoDraw;
    // Skin matrix sets made, left by calc(), made late by viewCalc().
    static u32 sNativeEnvelopeCount[3];
#endif
#if TARGET_PC
    Mtx mPresentationBase;
#endif
};

#endif /* J3DMODEL_H */
