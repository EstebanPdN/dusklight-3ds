#ifndef J3DSHAPEMTX_H
#define J3DSHAPEMTX_H

#include "JSystem/J3DGraphBase/J3DShape.h"
#include "JSystem/J3DAssert.h"
#include <mtx.h>
#include "helpers/endian.h"

class J3DTexMtx;
class J3DTexGenBlock;

/**
 * @ingroup jsystem-j3d
 * 
 */
class J3DDifferedTexMtx {
public:
    static void loadExecute(f32 const (*)[4]);

    static inline void load(const Mtx m) {
        if (sTexGenBlock != NULL)
            loadExecute(m);
    }

    static DUSK_GAME_DATA J3DTexGenBlock* sTexGenBlock;
    static DUSK_GAME_DATA J3DTexMtxObj* sTexMtxObj;
};

class J3DShapeMtxConcatView;
typedef void (J3DShapeMtxConcatView::*J3DShapeMtxConcatView_LoadFunc)(int, u16) const;

/**
 * @ingroup jsystem-j3d
 *
 */
class J3DShapeMtxMulti : public J3DShapeMtx {
public:
    J3DShapeMtxMulti(u16 useMtxIndex, u16 useMtxNum, BE(u16)* useMtxIndexTable)
        : J3DShapeMtx(useMtxIndex)
        , mUseMtxNum(useMtxNum)
        , mUseMtxIndexTable(useMtxIndexTable)
    {}

    virtual ~J3DShapeMtxMulti() {}
    virtual u32 getType() const { return 'SMML'; }
    virtual u16 getUseMtxNum() const { return mUseMtxNum; }
    virtual u16 getUseMtxIndex(u16 no) const { return mUseMtxIndexTable[no]; }
    virtual void load() const;
    virtual void calcNBTScale(Vec const&, f32 (*)[3][3], f32 (*)[3][3]);

private:
    /* 0x8 */ u16 mUseMtxNum;
    /* 0xC */ BE(u16)* mUseMtxIndexTable;
};

/**
 * @ingroup jsystem-j3d
 *
 */
class J3DShapeMtxConcatView : public J3DShapeMtx {
public:
    J3DShapeMtxConcatView(u16 useMtxIndex)
        : J3DShapeMtx(useMtxIndex)
    {}

    virtual ~J3DShapeMtxConcatView() {}
    virtual u32 getType() const { return 'SMCV'; }
    virtual void load() const;
    virtual void loadNrmMtx(int, u16) const {}
    virtual void loadNrmMtx(int, u16, f32 (*)[4]) const;

    void loadMtxConcatView_PNGP(int, u16) const;
    void loadMtxConcatView_PCPU(int, u16) const;
    void loadMtxConcatView_NCPU(int, u16) const;
    void loadMtxConcatView_PNCPU(int, u16) const;
    void loadMtxConcatView_PNGP_LOD(int, u16) const;

    static DUSK_GAME_DATA J3DShapeMtxConcatView_LoadFunc sMtxLoadPipeline[4];
    static DUSK_GAME_DATA J3DShapeMtxConcatView_LoadFunc sMtxLoadLODPipeline[4];
    static DUSK_GAME_DATA MtxP sMtxPtrTbl[2];
};

/**
 * @ingroup jsystem-j3d
 * 
 */
class J3DShapeMtxMultiConcatView : public J3DShapeMtxConcatView {
public:
    J3DShapeMtxMultiConcatView(u16 useMtxIndex, u16 useMtxNum, BE(u16)* useMtxIndexTable)
        : J3DShapeMtxConcatView(useMtxIndex)
        , mUseMtxNum(useMtxNum)
        , mUseMtxIndexTable(useMtxIndexTable)
    {}

    virtual ~J3DShapeMtxMultiConcatView() {}
    virtual u32 getType() const { return 'SMMC'; }
    virtual u16 getUseMtxNum() const { return mUseMtxNum; }
    virtual u16 getUseMtxIndex(u16 no) const { return mUseMtxIndexTable[no]; }
    virtual void load() const;
    virtual void loadNrmMtx(int, u16) const {}
    virtual void loadNrmMtx(int, u16, f32 (*)[4]) const;
#if defined(DUSK_TARGET_3DS)
    // The native Link (J3DNativeLinkMtxLoad): the table load() walks.
    const BE(u16)* nativeIndexTable() const { return mUseMtxIndexTable; }
#endif

private:
    /* 0x8 */ u16 mUseMtxNum;
    /* 0xC */ BE(u16)* mUseMtxIndexTable;
};

/**
 * @ingroup jsystem-j3d
 *
 */
class J3DShapeMtxBBoardConcatView : public J3DShapeMtxConcatView {
public:
    J3DShapeMtxBBoardConcatView(u16 useMtxIndex)
        : J3DShapeMtxConcatView(useMtxIndex)
    {}

    virtual ~J3DShapeMtxBBoardConcatView() {}
    virtual u32 getType() const { return 'SMBB'; }
    virtual void load() const;
};

/**
 * @ingroup jsystem-j3d
 *
 */
class J3DShapeMtxYBBoardConcatView : public J3DShapeMtxConcatView {
public:
    J3DShapeMtxYBBoardConcatView(u16 useMtxIndex)
        : J3DShapeMtxConcatView(useMtxIndex)
    {}

    virtual ~J3DShapeMtxYBBoardConcatView() {}
    virtual u32 getType() const { return 'SMYB'; }
    virtual void load() const;
};

#if defined(DUSK_TARGET_3DS)
// The native Link (platforms/3ds/runtime/link_native.hpp; J3DShapeMtx.cpp):
// what `mtx`->load() gives GX, written into a packet's notes instead: the
// same array bindings and XF words in the same order, and the same J3D state
// behind them. Covered: J3DShapeMtxConcatView and J3DShapeMtxMultiConcatView
// on pipeline 0 without NBT, the LOD flag or differed texture matrices.
// False: another type or state; nothing was written or changed.
namespace dusk::native::linknative { struct Notes; }
bool J3DNativeLinkMtxLoad(const J3DShapeMtx* mtx, dusk::native::linknative::Notes* notes);
#endif

#endif /* J3DSHAPEMTX_H */
