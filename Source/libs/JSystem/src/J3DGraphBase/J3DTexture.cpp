#include "JSystem/JSystem.h" // IWYU pragma: keep

#include "JSystem/J3DAssert.h"
#include "JSystem/J3DGraphBase/J3DTexture.h"
#include "JSystem/JKernel/JKRHeap.h"
#if defined(DUSK_TARGET_3DS)
#include "JSystem/JKernel/JKRExpHeap.h"
#include "JSystem/JKernel/JKRSolidHeap.h"
#include "../../../../platforms/3ds/runtime/texture_resources.hpp"
#include "../../../../platforms/3ds/runtime/gx_transform_commands.hpp"
#include "../../../../platforms/3ds/runtime/gx_state.hpp"
#endif

#if defined(DUSK_TARGET_3DS)
thread_local J3DNativeLinkTextures j3dNativeLinkTextures;
#endif

J3DTexture::~J3DTexture() {
#if defined(DUSK_TARGET_3DS)
    releaseNativeTextures();
    for(u16 i=0;i<mNum;++i) dusk::native::gx::destroyTlutObject(&mpTlutObj[i]);
    delete[] mpNativeSources;
    if (mNativeResOwned) JKR_DELETE_ARRAY(mpRes);
#endif
#if TARGET_PC
    delete[] mpTexObj;
    delete[] mpTlutObj;
    delete[] mpImgDataPtr;
    delete[] mpTlutDataPtr;
#endif
}

#if defined(DUSK_TARGET_3DS)
// Hooks of the GX texture object table (gx_state.cpp). Storage inside an
// expandable heap is live only while it lies in a used block; solid heaps
// never free single blocks, and storage outside the game heaps is unknown,
// so both count as live.
static bool duskNativeTexObjStorageLive(const void* address) {
    JKRHeap* heap = JKRHeap::findFromRoot(const_cast<void*>(address));
    if (!heap || heap->getHeapType() != 'EXPH') return true;
    return static_cast<JKRExpHeap*>(heap)->getRemainingAllocationSize(address) >= s32(sizeof(GXTexObj));
}
static void duskNativeTexObjReclaimed(const void* address) {
    dusk::native::releaseTextureResources(address);
}
static struct NativeTexObjHooks {
    NativeTexObjHooks() {
        dusk::native::gx::textureObjectStorageLive = duskNativeTexObjStorageLive;
        dusk::native::gx::textureObjectReclaimed = duskNativeTexObjReclaimed;
    }
} sNativeTexObjHooks;
void J3DTexture::releaseNativeTexture(u16 index) {
    dusk::native::releaseTextureResources(&mpTexObj[index]);
}
void J3DTexture::releaseNativeTextures() {
    for (u16 i=0; i<mNum; ++i) releaseNativeTexture(i);
}
void J3DTexture::retainNativeTexture(u16 index, const ResTIMG& source) {
    using namespace dusk::native;
    gx::Texture metadata;
    const bool collected = collectTextureResources();
    if (!collected || !gx::queryTextureObject(&mpTexObj[index], metadata)) {
        if (gx::commandSkipUnavailableTextures) {
            // Game policy: the texture stays unavailable and its draws are left out.
            static unsigned reported;
            if (reported < 8 && ++reported) {
                unsigned used = 0, capacity = 0;
                gx::textureObjectUsage(used, capacity);
                const char* problem = gx::textureObjectProblem(&mpTexObj[index]);
                // The resource reason is only current when the collection failed.
                OSReport("Native J3D texture object unavailable (index=%u of %u): %s; image format=%u size=%ux%u wrap=%u,%u mipmap=%u "
                    "offset=%ld; GX texture objects %u/%u\n", unsigned(index), unsigned(mNum),
                    collected ? (problem ? problem : "query failed") : textureResourceFailure(),
                    unsigned(source.format), unsigned(source.width), unsigned(source.height), unsigned(source.wrapS),
                    unsigned(source.wrapT), unsigned(source.mipmapEnabled), long(source.imageOffset), used, capacity);
            }
            return;
        }
        OSPanic(__FILE__,__LINE__,"Native J3D texture object/retirement: %s",textureResourceFailure());
    }
    if (retainArchiveTexture(&mpTexObj[index], &source, metadata.handle)) return;
    // ARAM archives can decompress a complete BMD into an independent EXP
    // allocation, and Link's item models (slingshot, boomerang, bow...) are
    // read from ARAM into the solid heap of daPy_anmHeap_c. Use the live
    // extent of that allocation, never the heap's capacity.
    JKRHeap* heap=JKRHeap::findFromRoot(const_cast<ResTIMG*>(&source));
    const u32 heapType=heap ? heap->getHeapType() : 0;
    s32 remaining=-1;
    if (heapType=='EXPH') remaining=static_cast<JKRExpHeap*>(heap)->getRemainingAllocationSize(&source);
    else if (heapType=='SLID') remaining=static_cast<JKRSolidHeap*>(heap)->getRemainingUsedSize(&source);
    if (remaining>=32 && retainTextureResource(&mpTexObj[index],
        {reinterpret_cast<const u8*>(&source),static_cast<std::size_t>(remaining)},mpImgDataPtr[index])) return;
    if (gx::commandSkipUnavailableTextures) {
        // Game policy: the image has no live bounded storage this port can
        // copy from, so it is never read; the draws that sample it are left
        // out and counted (J3DTevs) instead of ending the game.
        static unsigned reported;
        if (reported < 8 && ++reported) {
            const char type[5]{char(heapType>>24),char(heapType>>16),char(heapType>>8),char(heapType),0};
            OSReport("Native J3D texture left out: %s (index=%u format=%u size=%ux%u heap=%s allocation=%ld)\n",
                textureResourceFailure(),unsigned(index),unsigned(source.format),unsigned(source.width),unsigned(source.height),
                heap ? type : "none",long(remaining));
        }
        return;
    }
    OSPanic(__FILE__,__LINE__,"Native J3D texture bounds: %s (index=%u format=%u size=%ux%u allocation=%ld)",
        textureResourceFailure(),unsigned(index),unsigned(source.format),unsigned(source.width),unsigned(source.height),long(remaining));
}
#endif

void J3DTexture::loadGX(u16 idx, GXTexMapID texMapID) const {
    J3D_ASSERT_RANGE(29, idx < mNum);

    ResTIMG* timg = getResTIMG(idx);

#if defined(DUSK_TARGET_3DS)
    // Named external TEX1 entries are resolved by the original resource loader
    // through setResTIMG. They have no image until that assignment occurs.
    if (timg->imageOffset == 0)
        OSPanic(__FILE__,__LINE__,"Native J3D named external texture was not resolved");
#endif

#if TARGET_PC
    if (timg->width == 0 || timg->height == 0)
        return;
    if (idx >= mNum) {
        OSReport("J3DTexture::loadGX: idx %d out of bounds (mNum=%d)!\n", idx, mNum);
        return;
    }
#if defined(DUSK_TARGET_3DS)
    if (J3DNativeLinkTextures& direct = j3dNativeLinkTextures; direct.notes != NULL) {
        // A palette texture loads its palette and three more registers:
        // left to the walk.
        if (timg->indexTexture ||
            !direct.load(direct.notes, static_cast<GXTexObj*>(&mpTexObj[idx]), unsigned(texMapID)))
            direct.refused = true;
        return;
    }
#endif
    if (timg->indexTexture) {
        GXLoadTlut(&mpTlutObj[idx], (GXTlut)texMapID);
        GXInitTexObjTlut(&mpTexObj[idx], (GXTlut)texMapID);
    }
    GXLoadTexObj(&mpTexObj[idx], texMapID);
#else
    TGXTexObj texObj;
    GXTlutObj tlutObj;

    if (!timg->indexTexture) {
        GXInitTexObj(&texObj, ((u8*)timg) + timg->imageOffset, timg->width, timg->height,
                     (GXTexFmt)timg->format, (GXTexWrapMode)timg->wrapS, (GXTexWrapMode)timg->wrapT,
                     timg->mipmapEnabled);
    } else {
        GXInitTexObjCI(&texObj, ((u8*)timg) + timg->imageOffset, timg->width, timg->height,
                       (GXCITexFmt)timg->format, (GXTexWrapMode)timg->wrapS,
                       (GXTexWrapMode)timg->wrapT, timg->mipmapEnabled, (u32)texMapID);
        GXInitTlutObj(&tlutObj, ((u8*)timg) + timg->paletteOffset, (GXTlutFmt)timg->colorFormat,
                      timg->numColors);
        GXLoadTlut(&tlutObj, texMapID);
    }

    const f32 kLODClampScale = 1.0f / 8.0f;
    const f32 kLODBiasScale = 1.0f / 100.0f;
    GXInitTexObjLOD(&texObj, (GXTexFilter)timg->minFilter, (GXTexFilter)timg->magFilter,
                    timg->minLOD * kLODClampScale, timg->maxLOD * kLODClampScale,
                    timg->LODBias * kLODBiasScale, timg->biasClamp, timg->doEdgeLOD,
                    (GXAnisotropy)timg->maxAnisotropy);
    GXLoadTexObj(&texObj, texMapID);
#endif
}

#if TARGET_PC
void J3DTexture::loadGXTexObj(u16 idx) {
    J3D_ASSERT_RANGE(29, idx < mNum);
    ResTIMG* timg = getResTIMG(idx);
#if defined(DUSK_TARGET_3DS)
    dusk::native::gx::destroyTlutObject(&mpTlutObj[idx]);
#endif

#if defined(DUSK_TARGET_3DS)
    if (timg->imageOffset == 0) {
        mpTexObj[idx].reset();
        return;
    }
#endif

    GXTlutObj& tlutObj = mpTlutObj[idx];
    TGXTexObj& texObj = mpTexObj[idx];

    if (!timg->indexTexture) {
        GXInitTexObj(&texObj, mpImgDataPtr[idx], timg->width, timg->height,
                     (GXTexFmt)timg->format, (GXTexWrapMode)timg->wrapS, (GXTexWrapMode)timg->wrapT,
                     timg->mipmapEnabled);
    } else {
        GXInitTexObjCI(&texObj, mpImgDataPtr[idx], timg->width, timg->height,
                       (GXCITexFmt)timg->format, (GXTexWrapMode)timg->wrapS,
                       (GXTexWrapMode)timg->wrapT, timg->mipmapEnabled, GX_TLUT0);
        GXInitTlutObj(&tlutObj, mpTlutDataPtr[idx], (GXTlutFmt)timg->colorFormat,
                      timg->numColors);
    }

    const f32 kLODClampScale = 1.0f / 8.0f;
    const f32 kLODBiasScale = 1.0f / 100.0f;
    GXInitTexObjLOD(&texObj, (GXTexFilter)timg->minFilter, (GXTexFilter)timg->magFilter,
                    timg->minLOD * kLODClampScale, timg->maxLOD * kLODClampScale,
                    timg->LODBias * kLODBiasScale, timg->biasClamp, timg->doEdgeLOD,
                    (GXAnisotropy)timg->maxAnisotropy);
}
#endif

void J3DTexture::entryNum(u16 num) {
    J3D_ASSERT_NONZEROARG(79, num != 0);

#if defined(DUSK_TARGET_3DS)
    releaseNativeTextures();
    for(u16 i=0;i<mNum;++i) dusk::native::gx::destroyTlutObject(&mpTlutObj[i]);
    delete[] mpNativeSources;
    if (mNativeResOwned) JKR_DELETE_ARRAY(mpRes);
    mNativeResOwned=true;
#endif

    mNum = num;
    mpRes = JKR_NEW_ARRAY(ResTIMG, num);
    J3D_ASSERT_ALLOCMEM(83, mpRes != NULL);
    
    delete[] mpTexObj;
    delete[] mpTlutObj;
    delete[] mpImgDataPtr;
    delete[] mpTlutDataPtr;
    mpTexObj = new TGXTexObj[num]();
    mpTlutObj = new GXTlutObj[num]();
    mpImgDataPtr = new u8*[num]();
    mpTlutDataPtr = new u8*[num]();
#if defined(DUSK_TARGET_3DS)
    mpNativeSources = new const ResTIMG*[num]();
#endif

    for (int i = 0; i < mNum; i++) {
        mpRes[i].paletteOffset = 0;
        mpRes[i].imageOffset = 0;
    }
}

void J3DTexture::addResTIMG(u16 newNum, const ResTIMG* newRes) {
    if (newNum == 0)
        return;

    J3D_ASSERT_NULLPTR(105, newRes != NULL);

    u16 oldNum = mNum;
#if defined(DUSK_TARGET_3DS)
    if (unsigned(mNum)+newNum>65535)
        OSPanic(__FILE__,__LINE__,"Native J3D texture count overflow");
    // Preserve the actual original source headers across repeated growth.
    // Copied ResTIMG offsets are relative to their source, not the new table.
    auto** oldSources=new const ResTIMG*[oldNum];
    for (u16 i=0;i<oldNum;++i) oldSources[i]=mpNativeSources[i];
    entryNum(mNum+newNum);
    for (u16 i=0;i<oldNum;++i) {
        if (!oldSources[i]) OSPanic(__FILE__,__LINE__,"Native J3D texture source absent");
        setResTIMG(i,*oldSources[i]);
    }
    delete[] oldSources;
    for (u16 i=oldNum;i<mNum;++i) setResTIMG(i,newRes[i]);
#else
    ResTIMG* oldRes = mpRes;

    entryNum(mNum + newNum);

    for (u16 i = 0; i < oldNum; i++) {
        setResTIMG(i, oldRes[i]);
    }

    for (u16 i = oldNum; i < mNum; i++) {
        setResTIMG(i, newRes[i]);
    }
#endif
}
