#include "JSystem/JSystem.h" // IWYU pragma: keep

#include "JSystem/J3DGraphBase/J3DGD.h"
#include "JSystem/J3DGraphBase/J3DMaterial.h"
#include "JSystem/JKernel/JKRHeap.h"

#if TARGET_PC
#include "JSystem/J3DGraphAnimator/J3DMaterialAnm.h"
#endif
#if defined(DUSK_TARGET_3DS)
#include "d/d_tick_profile.h"
#define J3D_MAT_PROFILE(var, name) DUSK_TICK_PROFILE(var, name)
#else
#define J3D_MAT_PROFILE(var, name)
#endif
#if defined(DUSK_TARGET_3DS) && !defined(DUSK_PICA_GAME_DRAW)
#define J3D_NATIVE_LINK_DIFF 1
#include <new>
#include "J3DNativeLinkDiff.h"
#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "../../../../include/f_pc/f_pc_name.h"
#include "../../../../platforms/3ds/runtime/gx_profile.hpp"
#include "../../../../platforms/3ds/runtime/perf_features.hpp"
#else
#define J3D_NATIVE_LINK_DIFF 0
#endif

J3DColorBlock* J3DMaterial::createColorBlock(u32 flags) {
    J3DColorBlock* rv = NULL;
    switch (flags) {
    case 0:
        rv = JKR_NEW J3DColorBlockLightOff();
        break;
    case 0x40000000:
        rv = JKR_NEW J3DColorBlockLightOn();
        break;
    case 0x80000000:
        rv = JKR_NEW J3DColorBlockAmbientOn();
        break;
    }

    J3D_ASSERT_ALLOCMEM(55, rv != NULL);
    return rv;
}

J3DTexGenBlock* J3DMaterial::createTexGenBlock(u32 flags) {
    J3DTexGenBlock* rv = NULL;
    switch (flags) {
    case 0x8000000:
        rv = JKR_NEW J3DTexGenBlock4();
        break;
    case 0:
    default:
        rv = JKR_NEW J3DTexGenBlockBasic();
    }

    J3D_ASSERT_ALLOCMEM(83, rv != NULL);
    return rv;
}

J3DTevBlock* J3DMaterial::createTevBlock(int tevStageNum) {
    J3DTevBlock* rv = NULL;
    if (tevStageNum <= 1) {
        rv = JKR_NEW J3DTevBlock1();
    } else if (tevStageNum == 2) {
        rv = JKR_NEW J3DTevBlock2();
    } else if (tevStageNum <= 4) {
        rv = JKR_NEW J3DTevBlock4();
    } else if (tevStageNum <= 16) {
        rv = JKR_NEW J3DTevBlock16();
    }

    J3D_ASSERT_ALLOCMEM(116, rv != NULL);
    return rv;
}

J3DIndBlock* J3DMaterial::createIndBlock(int flags) {
    J3DIndBlock* rv = NULL;
    if (flags != 0) {
        rv = JKR_NEW J3DIndBlockFull();
    } else {
        rv = JKR_NEW J3DIndBlockNull();
    }

    J3D_ASSERT_ALLOCMEM(139, rv != NULL);
    return rv;
}

J3DPEBlock* J3DMaterial::createPEBlock(u32 flags, u32 materialMode) {
    J3DPEBlock* rv = NULL;
    if (flags == 0) {
        if (materialMode & 1) {
            rv = JKR_NEW J3DPEBlockOpa();
            J3D_ASSERT_ALLOCMEM(166, rv != NULL);
            return rv;
        } else if (materialMode & 2) {
            rv = JKR_NEW J3DPEBlockTexEdge();
            J3D_ASSERT_ALLOCMEM(172, rv != NULL);
            return rv;
        } else if (materialMode & 4) {
            rv = JKR_NEW J3DPEBlockXlu();
            J3D_ASSERT_ALLOCMEM(178, rv != NULL);
            return rv;
        }
    }

    if (flags == 0x10000000) {
        rv = JKR_NEW J3DPEBlockFull();
    } else if (flags == 0x20000000) {
        rv = JKR_NEW J3DPEBlockFogOff();
    }

    J3D_ASSERT_ALLOCMEM(188, rv != NULL);
    return rv;
}

u32 J3DMaterial::calcSizeColorBlock(u32 flags) {
    u32 rv = 0;
    switch (flags) {
    case 0:
        rv += sizeof(J3DColorBlockLightOff);
        break;
    case 0x40000000:
        rv += sizeof(J3DColorBlockLightOn);
        break;
    case 0x80000000:
        rv += sizeof(J3DColorBlockAmbientOn);
        break;
    }

    return rv;
}

u32 J3DMaterial::calcSizeTexGenBlock(u32 flags) {
    u32 rv = 0;
    switch (flags) {
    case 0x8000000:
        rv += sizeof(J3DTexGenBlock4);
        break;
    case 0:
    default:
        rv += sizeof(J3DTexGenBlockBasic);
    }

    return rv;
}

u32 J3DMaterial::calcSizeTevBlock(int tevStageNum) {
    u32 rv = 0;
    if (tevStageNum <= 1) {
        rv += sizeof(J3DTevBlock1);
    } else if (tevStageNum == 2) {
        rv += sizeof(J3DTevBlock2);
    } else if (tevStageNum <= 4) {
        rv += sizeof(J3DTevBlock4);
    } else if (tevStageNum <= 16) {
        rv += sizeof(J3DTevBlock16);
    }

    return rv;
}

u32 J3DMaterial::calcSizeIndBlock(int flags) {
    u32 rv = 0;
    if (flags != 0) {
        rv += sizeof(J3DIndBlockFull);
    } else {
        rv += sizeof(J3DIndBlockNull);
    }

    return rv;
}

u32 J3DMaterial::calcSizePEBlock(u32 flags, u32 materialMode) {
    u32 rv = 0;
    if (flags == 0) {
        if (materialMode & 1) {
            rv += sizeof(J3DPEBlockOpa);
        } else if (materialMode & 2) {
            rv += sizeof(J3DPEBlockTexEdge);
        } else if (materialMode & 4) {
            rv += sizeof(J3DPEBlockXlu);
        }
    } else if (flags == 0x10000000) {
        rv += sizeof(J3DPEBlockFull);
    } else if (flags == 0x20000000) {
        rv += sizeof(J3DPEBlockFogOff);
    }

    return rv;
}

void J3DMaterial::initialize() {
    mShape = NULL;
    mNext = NULL;
    mJoint = NULL;
    mMaterialMode = 1;
    mIndex = -1;
    mInvalid = 0;
    mMaterialID = 0;
    mColorBlock = NULL;
    mTexGenBlock = NULL;
    mTevBlock = NULL;
    mIndBlock = NULL;
    mPEBlock = NULL;
    mpOrigMaterial = NULL;
    mMaterialAnm = NULL;
    mSharedDLObj = NULL;
}

u32 J3DMaterial::countDLSize() {
    return (mColorBlock->countDLSize() + mTexGenBlock->countDLSize() + mTevBlock->countDLSize() +
        mIndBlock->countDLSize() + mPEBlock->countDLSize() + 31) & ~0x1f;
}

void J3DMaterial::makeDisplayList_private(J3DDisplayListObj* pDLObj) {
    pDLObj->beginDL();
    mTevBlock->load();
    mIndBlock->load();
    mPEBlock->load();
    J3DGDSetGenMode(mTexGenBlock->getTexGenNum(), mColorBlock->getColorChanNum(), mTevBlock->getTevStageNum(), mIndBlock->getIndTexStageNum(), (GXCullMode)(u8)mColorBlock->getCullMode());
    mTexGenBlock->load();
    mColorBlock->load();
    J3DGDSetNumChans(mColorBlock->getColorChanNum());
    J3DGDSetNumTexGens(mTexGenBlock->getTexGenNum());
    pDLObj->endDL();
}

void J3DMaterial::makeDisplayList() {
    if (!j3dSys.getMatPacket()->isLocked()) {
        j3dSys.getMatPacket()->setMaterialID(mMaterialID);
        makeDisplayList_private(j3dSys.getMatPacket()->getDisplayListObj());
    }
}

void J3DMaterial::makeSharedDisplayList() {
    makeDisplayList_private(mSharedDLObj);
}

void J3DMaterial::load() {
    j3dSys.setMaterialMode(mMaterialMode);
#if TARGET_PC
    mTevBlock->loadTexture();
#endif
    if (!j3dSys.checkFlag(2)) {
        loadNBTScale(*mTexGenBlock->getNBTScale());
    }
}

void J3DMaterial::loadSharedDL() {
    j3dSys.setMaterialMode(mMaterialMode);
#if TARGET_PC
    mTevBlock->loadTexture();
#endif
    if (!j3dSys.checkFlag(2)) {
        mSharedDLObj->callDL();
        loadNBTScale(*mTexGenBlock->getNBTScale());
    }
}

void J3DMaterial::patch() {
    j3dSys.getMatPacket()->setMaterialID(mMaterialID);
    j3dSys.getMatPacket()->beginPatch();
    mTevBlock->patch();
    mColorBlock->patch();
    mTexGenBlock->patch();
    j3dSys.getMatPacket()->endPatch();
}

// The list J3DMaterial::diff writes between beginDiff and endDiff.
static void writeDiffList(J3DMaterial* material, u32 diffFlags) {
    {
        J3D_MAT_PROFILE(tev_profile, "j3d.diff.tev");
        material->mTevBlock->diff(diffFlags);
        material->mIndBlock->diff(diffFlags);
        material->mPEBlock->diff(diffFlags);
    }
    if (diffFlags & J3DDiffFlag_KonstColor) {
        J3DGDSetGenMode_3Param(material->mTexGenBlock->getTexGenNum(), material->mTevBlock->getTevStageNum(), material->mIndBlock->getIndTexStageNum());
        J3DGDSetNumTexGens(material->mTexGenBlock->getTexGenNum());
    }
    {
        J3D_MAT_PROFILE(texgen_profile, "j3d.diff.texGen");
        material->mTexGenBlock->diff(diffFlags);
    }
    {
        J3D_MAT_PROFILE(color_profile, "j3d.diff.color");
        material->mColorBlock->diff(diffFlags);
    }
}

#if J3D_NATIVE_LINK_DIFF
// The native Link's kept diff (J3DNativeLinkDiff.h, Build/pica/NATIVE-LINK-M1.md
// section 10). Game thread only: J3DModel::diff runs in the actors' draw.
namespace {
namespace linkdiff = dusk::native::linkdiff;

// J3DModel::entry labels the player actor's models with this owner
// (J3DPacket.cpp nativeLinkOwner); diff runs in the same draw scope.
const unsigned linkDiffOwner = unsigned(fpcNm_ALINK_e) + 1;
constexpr unsigned linkDiffRecords = 48;
constexpr unsigned linkDiffReportPictures = 300;
constexpr unsigned linkDiffLights = 8;

struct LinkDiffStorage {
    linkdiff::Record records[linkDiffRecords];
    linkdiff::LightSets<linkDiffLights, sizeof(J3DLightInfo), 4> lightSets;
};

// Verify mode: the first differences each get a line at once.
constexpr unsigned linkDiffDifferencesSaid = 4;

struct LinkDiff {
    linkdiff::Mode mode = linkdiff::Mode::off;
    // True inside J3DModel::diff of an admitted model.
    bool admitted = false;
    bool mirror = false;
    unsigned mirrorLists = 0, mirrorListsKept = 0;
    LinkDiffStorage* storage = nullptr;
    u32 use = 0;
    linkdiff::Counters counters;
    // The lights of the latest colour part of this J3DModel::diff. Nothing
    // writes a light during one model's diff: equal pointers, equal contents.
    J3DLightObj* lights[linkDiffLights];
    u32 lightCount = 0;
    std::uint64_t lightSerial = 0;
    // Verify mode: the original list of the latest material, and the totals.
    u8* scratch = nullptr;
    u32 scratchSize = 0;
    linkdiff::Verify verify;
    unsigned differencesSaid = 0;
    // Pictures since the last report (J3DNativeLinkDiffReport counts them).
    unsigned pictures = 0;
    bool sharedSaid = false;
};
LinkDiff linkDiff;

// The record of `packet`'s lists, made when it has none (the least recently
// used one is taken when all are in use).
linkdiff::Record* linkDiffRecord(J3DMatPacket* packet, J3DDisplayListObj* list) {
    LinkDiff& d = linkDiff;
    linkdiff::Record* records = d.storage->records;
    const u32 place = packet->mNativeDiff;
    if (place != 0 && place <= linkDiffRecords && records[place - 1].packet == packet) {
        linkdiff::Record& record = records[place - 1];
        if (record.list != list) {
            record.forget();
            record.list = list;
        }
        record.lastUse = ++d.use;
        return &record;
    }
    unsigned pick = 0;
    for (unsigned i = 0; i < linkDiffRecords; ++i) {
        if (records[i].packet == nullptr) {
            pick = i;
            break;
        }
        if (d.use - records[i].lastUse > d.use - records[pick].lastUse)
            pick = i;
    }
    linkdiff::Record& record = records[pick];
    if (record.packet != nullptr)
        ++d.counters.evicted;
    record.forget();
    record.packet = packet;
    record.list = list;
    record.lastUse = ++d.use;
    packet->mNativeDiff = pick + 1;
    return &record;
}

// The serial number of the contents of the `count` lights a colour block
// writes (0: more than a light set holds).
std::uint64_t linkDiffLightSerial(J3DLightObj* const* lights, u32 count) {
    LinkDiff& d = linkDiff;
    if (count > linkDiffLights)
        return 0;
    if (d.lightSerial != 0 && d.lightCount == count && std::memcmp(d.lights, lights, count * sizeof(lights[0])) == 0)
        return d.lightSerial;
    const void* info[linkDiffLights];
    for (u32 i = 0; i < count; ++i)
        info[i] = lights[i] != NULL ? &lights[i]->mInfo : nullptr;
    d.lightSerial = d.storage->lightSets.serialOf(info, count);
    d.lightCount = count;
    std::memcpy(d.lights, lights, count * sizeof(lights[0]));
    return d.lightSerial;
}

bool tevWritesColors(u32 type) { return type == 'TVPT' || type == 'TVB2' || type == 'TVB4' || type == 'TV16'; }

// What each part of `material`'s list is written from: for each block type
// below, the members its diff code reads under `flags`. Another block type,
// or a flag whose code reads more (texture numbers, TEV stages, texture
// matrices), and the part is always written.
void linkDiffInputs(J3DMaterial* material, u32 flags, linkdiff::Inputs (&inputs)[linkdiff::parts]) {
    using namespace linkdiff;
    for (unsigned p = 0; p < parts; ++p) {
        inputs[p].clear(Part(p));
        inputs[p].add(flags);
    }
    // The head: J3DTevBlock::diff, J3DIndBlock*::diff, J3DPEBlock*::diff and
    // the gen mode.
    Inputs& head = inputs[linkdiff::head];
    J3DTevBlock* tev = material->mTevBlock;
    J3DIndBlock* ind = material->mIndBlock;
    J3DPEBlock* pe = material->mPEBlock;
    const u32 tevType = tev->getType(), indType = ind->getType(), peType = pe->getType();
    head.add(tevType);
    head.add(indType);
    head.add(peType);
    if (flags & (J3D_DIFF_TEXNONUM(0xF) | J3DDiffFlag_TexCoordScale | J3D_DIFF_TEVSTAGENUM(0xF) | J3DDiffFlag_TevStageIndirect))
        head.refuse();
    if (!tevWritesColors(tevType) && tevType != 'TVB1' && tevType != 'TVNL')
        head.refuse();
    if (indType != 'IBLF' && indType != 'IBLN')
        head.refuse();
    if ((flags & J3DDiffFlag_TevReg) && tevWritesColors(tevType)) {
        for (u32 i = 0; i < 3; ++i)
            head.add(*static_cast<const GXColorS10*>(tev->getTevColor(i)));
        for (u32 i = 0; i < 4; ++i)
            head.add(*static_cast<const GXColor*>(tev->getTevKColor(i)));
    }
    if (peType == 'PEFL' && (flags & J3DDiffFlag_Fog))
        head.add(*static_cast<const J3DFogInfo*>(pe->getFog()));
    if ((peType == 'PEFL' || peType == 'PEFG') && (flags & J3DDiffFlag_Blend)) {
        head.add(*static_cast<const J3DBlendInfo*>(pe->getBlend()));
        head.add(pe->getDither());
        head.add(pe->getZMode()->mZModeID);
    } else if (peType != 'PEFL' && peType != 'PEFG' && peType != 'PEOP' && peType != 'PEED' && peType != 'PEXL' &&
               peType != 'PENL') {
        head.refuse();
    }
    if (flags & J3DDiffFlag_KonstColor) {
        head.add(material->mTexGenBlock->getTexGenNum());
        head.add(tev->getTevStageNum());
        head.add(ind->getIndTexStageNum());
    }
    // The texgen block: J3DTexGenBlockPatched::diff loads texture matrices
    // when the flags name any.
    Inputs& texgen = inputs[linkdiff::texgen];
    const u32 texgenType = material->mTexGenBlock->getType();
    texgen.add(texgenType);
    if (texgenType == 'TGPT' || texgenType == 'TGB4' || texgenType == 'TGBC') {
        if (getDiffFlag_TexGenNum(flags) != 0)
            texgen.refuse();
    } else if (texgenType != 'TGNL') {
        texgen.refuse();
    }
    // The colour block. J3DColorBlockAmbientOn has J3DColorBlockLightOff's
    // diff (no ambient colours).
    Inputs& colour = inputs[linkdiff::colour];
    const u32 colourType = material->mColorBlock->getType();
    colour.add(colourType);
    if (colourType == 'CLON') {
        J3DColorBlockLightOn* block = static_cast<J3DColorBlockLightOn*>(material->mColorBlock);
        if (flags & J3DDiffFlag_AmbColor)
            colour.add(block->mAmbColor);
        if (flags & J3DDiffFlag_MatColor)
            colour.add(block->mMatColor);
        if (flags & J3DDiffFlag_ColorChan)
            colour.add(block->mColorChan);
        if (const u32 count = getDiffFlag_LightObjNum(flags)) {
            const std::uint64_t serial = linkDiffLightSerial(block->mLight, count);
            if (serial == 0)
                colour.refuse();
            colour.add(serial);
        }
    } else if (colourType == 'CLOF' || colourType == 'CLAB') {
        J3DColorBlockLightOff* block = static_cast<J3DColorBlockLightOff*>(material->mColorBlock);
        if (flags & J3DDiffFlag_MatColor)
            colour.add(block->mMatColor);
        if (flags & J3DDiffFlag_ColorChan)
            colour.add(block->mColorChan);
    } else if (colourType != 'CLNL') {
        colour.refuse();
    }
}

// J3DMaterial::diff's calls, one part at a time (J3DNativeLinkDiff.h write).
struct LinkDiffList {
    J3DDisplayListObj* list;
    J3DMaterial* material;
    u32 flags;
    const void* begin() {
        list->beginDL();
        return list->mpDisplayList[0];
    }
    u32 offset() const { return GDGetCurrOffset(); }
    void setOffset(u32 offset) { GDSetCurrOffset(offset); }
    void write(linkdiff::Part part) {
        J3DMaterial* m = material;
        if (part == linkdiff::head) {
            m->mTevBlock->diff(flags);
            m->mIndBlock->diff(flags);
            m->mPEBlock->diff(flags);
            if (flags & J3DDiffFlag_KonstColor) {
                J3DGDSetGenMode_3Param(m->mTexGenBlock->getTexGenNum(), m->mTevBlock->getTevStageNum(), m->mIndBlock->getIndTexStageNum());
                J3DGDSetNumTexGens(m->mTexGenBlock->getTexGenNum());
            }
        } else if (part == linkdiff::texgen) {
            m->mTexGenBlock->diff(flags);
        } else {
            m->mColorBlock->diff(flags);
        }
    }
    void end() { list->endDL(); }
};

// Verify mode: the original list into a scratch buffer of the same size,
// compared with the one just written (`record`'s current slot lays it out,
// `keptParts` is what write() kept). The first differences get a line at
// once, with what differed.
void linkDiffVerify(J3DMaterial* material, u32 flags, J3DMatPacket* packet, J3DDisplayListObj* list,
                    const linkdiff::Record& record, unsigned keptParts) {
    LinkDiff& d = linkDiff;
    linkdiff::Verify& v = d.verify;
    const u32 capacity = list->mMaxSize;
    if (capacity > d.scratchSize) {
        if (d.scratch != NULL)
            ::operator delete(d.scratch, std::align_val_t(32));
        d.scratch = static_cast<u8*>(::operator new(capacity, std::align_val_t(32), std::nothrow));
        d.scratchSize = d.scratch != NULL ? capacity : 0;
    }
    if (d.scratch == NULL || capacity == 0 || capacity % 32 != 0) {
        ++v.skipped;
        return;
    }
    GDLObj original;
    GDInitGDLObj(&original, d.scratch, capacity);
    GDSetCurrent(&original);
    writeDiffList(material, flags);
    GDPadCurr32();
    const u32 size = GDGetGDLObjOffset(&original);
    GDSetCurrent(NULL);
    ++v.checked;
    const u8* kept = static_cast<const u8*>(list->mpDisplayList[0]);
    char text[sizeof(v.first)];
    if (!linkdiff::describe(text, sizeof(text), packet, record.slot[record.current], keptParts, list->mSize, size, kept,
                            d.scratch)) {
        ++v.equal;
        return;
    }
    ++v.different;
    if (v.first[0] == 0)
        std::memcpy(v.first, text, sizeof(v.first));
    if (d.differencesSaid < linkDiffDifferencesSaid) {
        ++d.differencesSaid;
        OSReport("Native Link diff verify: list %llu differs from the original's (material %u, flags %08lx): %s\n",
                 (unsigned long long)v.checked, unsigned(material->getIndex()), (unsigned long)flags, text);
    }
}

// The lines of a report over the last `pictures` pictures: the counts per
// picture (none when nothing came through), then verify mode's totals.
void linkDiffSay(unsigned pictures, bool counts) {
    LinkDiff& d = linkDiff;
    const linkdiff::Counters& c = d.counters;
    const float n = pictures != 0 ? float(pictures) : 1.0f;
    if (counts)
        OSReport("Native Link diff %s, last %u pictures, per picture: lists %.1f, all kept %.1f; kept head/texgen/colour "
                 "%.1f/%.1f/%.1f, written %.1f/%.1f/%.1f; original %.2f, evicted %.2f; left to J3D: reference %.2f, "
                 "shared shape %.2f\n",
                 d.mode == linkdiff::Mode::verify ? "verify" : "on", pictures, c.lists / n, c.whole / n, c.kept[0] / n,
                 c.kept[1] / n, c.kept[2] / n, c.written[0] / n, c.written[1] / n, c.written[2] / n, c.original / n,
                 c.evicted / n, c.reference / n, c.shared / n);
    const linkdiff::Verify& v = d.verify;
    if (d.mode == linkdiff::Mode::verify)
        OSReport("Native Link diff verify (all so far): checked %llu, equal %llu, different %llu, skipped %llu%s%s\n",
                 (unsigned long long)v.checked, (unsigned long long)v.equal, (unsigned long long)v.different,
                 (unsigned long long)v.skipped, v.first[0] != 0 ? "; first: " : "", v.first);
}

// J3DModel::mNativeDiffOwners for `model` (J3DNativeLinkDiff.h
// ownersDistinct): 1 each material packet has a first shape packet of its
// own, 2 two share one (said once).
u8 linkDiffOwners(J3DModel* model) {
    J3DMatPacket* const packets = model->mMatPacket;
    const unsigned count = model->getModelData()->getMaterialNum();
    unsigned first = 0, second = 0;
    if (linkdiff::ownersDistinct(
            count, [packets](unsigned i) -> const void* { return packets[i].mpInitShapePacket; }, first, second))
        return 1;
    LinkDiff& d = linkDiff;
    if (!d.sharedSaid) {
        d.sharedSaid = true;
        OSReport("Native Link diff: a model of the player's (%p, %u materials) has material packets %u and %u on one "
                 "shape packet; J3D's own diff writes it\n",
                 static_cast<void*>(model), count, first, second);
    }
    return 2;
}
}  // namespace

// game_startup.cpp: link-native.txt `diff` (1) or `diffv` (2); 0 off.
extern "C" void J3DNativeLinkDiffConfigure(int mode) {
    LinkDiff& d = linkDiff;
    d.mode = mode == 2 ? linkdiff::Mode::verify : mode == 1 ? linkdiff::Mode::on : linkdiff::Mode::off;
    if (d.mode != linkdiff::Mode::off && d.storage == nullptr)
        d.storage = new (std::nothrow) LinkDiffStorage();
    if (d.mode != linkdiff::Mode::off && d.storage == nullptr) {
        d.mode = linkdiff::Mode::off;
        OSReport("Native Link diff: off, its %u bytes of records could not be allocated\n", unsigned(sizeof(LinkDiffStorage)));
        return;
    }
    OSReport("Native Link diff: %s%s\n", d.mode == linkdiff::Mode::off ? "off" : d.mode == linkdiff::Mode::verify ? "verify" : "on",
             d.mode == linkdiff::Mode::off ? " (link-native.txt: diff, diffv)" :
             d.mode == linkdiff::Mode::verify ? " (link-native.txt diffv: every kept list compared with the original's)" :
             " (link-native.txt diff: J3DModel::diff of the player's models keeps unchanged parts)");
}

// game_startup.cpp: every picture's end on the game thread (`always` 0), the
// end of a tour and shutdown (1). A line every 300 pictures when the
// player's models came through here, at the end whatever is left; verify
// mode's totals beside it, so that nothing it found stays unsaid when the
// player is no longer drawn.
extern "C" void J3DNativeLinkDiffReport(int always) {
    LinkDiff& d = linkDiff;
    if (d.mode == linkdiff::Mode::off && !d.mirrorLists)
        return;
    if (always == 0 && ++d.pictures < linkDiffReportPictures)
        return;
    const linkdiff::Counters& c = d.counters;
    const bool counts = c.lists != 0 || c.original != 0 || c.reference != 0 || c.shared != 0 || c.evicted != 0;
    if (counts || (always != 0 && d.verify.checked + d.verify.skipped != 0))
        linkDiffSay(d.pictures, counts);
    if (d.mirrorLists != 0)
        OSReport("Native Mirror material deltas: %u lists, %u wholly reused\n", d.mirrorLists, d.mirrorListsKept);
    d.counters = linkdiff::Counters{};
    d.mirrorLists = d.mirrorListsKept = 0;
    d.pictures = 0;
}

// J3DModel::diff: true when the model's materials go through the kept diff
// (J3DNativeLinkDiffLeave follows). Not in a reference picture (the
// automatic test's, the STATS page's improvements button), whatever
// linknative says, and not for a model two of whose material packets share
// a shape packet.
bool J3DNativeLinkDiffEnter(J3DModel* model) {
    LinkDiff& d = linkDiff;
    const auto owner = dusk::native::gxEntryOwner;
    const bool mirror = dusk::native::features::preparedMirrorPacket(owner);
    if (!mirror && (d.mode == linkdiff::Mode::off || owner != linkDiffOwner))
        return false;
    if (dusk::native::features::reference || dusk::native::features::manualReference) {
        ++d.counters.reference;
        return false;
    }
    if (model->mNativeDiffOwners == 0)
        model->mNativeDiffOwners = linkDiffOwners(model);
    if (model->mNativeDiffOwners != 1) {
        ++d.counters.shared;
        return false;
    }
    if (d.storage == nullptr)
        d.storage = new (std::nothrow) LinkDiffStorage();
    if (d.storage == nullptr)
        return false;
    d.admitted = true;
    d.mirror = mirror;
    d.lightSerial = 0;
    return true;
}

void J3DNativeLinkDiffLeave() {
    linkDiff.admitted = false;
    linkDiff.mirror = false;
}

// J3DMatPacket::beginDiff: the original diff writes `packet`'s lists.
void J3DNativeLinkDiffForget(J3DMatPacket* packet) {
    LinkDiff& d = linkDiff;
    const u32 place = packet->mNativeDiff;
    if (d.storage == nullptr || place == 0 || place > linkDiffRecords)
        return;
    linkdiff::Record& record = d.storage->records[place - 1];
    if (record.packet != packet)
        return;
    record.forget();
    ++d.counters.original;
}
#endif

void J3DMaterial::diff(u32 diffFlags) {
    if (j3dSys.getMatPacket()->isEnabled_Diff()) {
#if J3D_NATIVE_LINK_DIFF
        if (linkDiff.admitted) {
            J3DMatPacket* packet = j3dSys.getMatPacket();
            J3DDisplayListObj* list = packet->mpInitShapePacket->getDisplayListObj();
            linkdiff::Inputs inputs[linkdiff::parts];
            linkDiffInputs(this, diffFlags, inputs);
            LinkDiffList writer{list, this, diffFlags};
            linkdiff::Record& record = *linkDiffRecord(packet, list);
            const unsigned keptParts = linkdiff::write(record, inputs, writer, linkDiff.counters);
            if (linkDiff.mirror) {
                ++linkDiff.mirrorLists;
                linkDiff.mirrorListsKept += keptParts == (1u << linkdiff::parts) - 1u;
            }
            if (linkDiff.mode == linkdiff::Mode::verify)
                linkDiffVerify(this, diffFlags, packet, list, record, keptParts);
            return;
        }
#endif
        j3dSys.getMatPacket()->beginDiff();
        writeDiffList(this, diffFlags);
        j3dSys.getMatPacket()->endDiff();
    }
}

void J3DMaterial::calc(f32 const (*param_0)[4]) {
    if (j3dSys.checkFlag(J3DSysFlag_PostTexMtx)) {
        mTexGenBlock->calcPostTexMtx(param_0);
    } else {
        mTexGenBlock->calc(param_0);
    }

    calcCurrentMtx();
    setCurrentMtx();
}

void J3DMaterial::calcDiffTexMtx(f32 const (*param_0)[4]) {
    if (j3dSys.checkFlag(J3DSysFlag_PostTexMtx)) {
        mTexGenBlock->calcPostTexMtxWithoutViewMtx(param_0);
    } else {
        mTexGenBlock->calcWithoutViewMtx(param_0);
    }
}

void J3DMaterial::setCurrentMtx() {
    mShape->setCurrentMtx(mCurrentMtx);
}

void J3DMaterial::calcCurrentMtx() {
    if (!j3dSys.checkFlag(J3DSysFlag_PostTexMtx)) {
        mCurrentMtx.setCurrentTexMtx(
            getTexCoord(0)->getTexGenMtx(),
            getTexCoord(1)->getTexGenMtx(),
            getTexCoord(2)->getTexGenMtx(),
            getTexCoord(3)->getTexGenMtx(),
            getTexCoord(4)->getTexGenMtx(),
            getTexCoord(5)->getTexGenMtx(),
            getTexCoord(6)->getTexGenMtx(),
            getTexCoord(7)->getTexGenMtx()
        );
    } else {
        mCurrentMtx.setCurrentTexMtx(
            getTexCoord(0)->getTexMtxReg(),
            getTexCoord(1)->getTexMtxReg(),
            getTexCoord(2)->getTexMtxReg(),
            getTexCoord(3)->getTexMtxReg(),
            getTexCoord(4)->getTexMtxReg(),
            getTexCoord(5)->getTexMtxReg(),
            getTexCoord(6)->getTexMtxReg(),
            getTexCoord(7)->getTexMtxReg()
        );
    }
}

void J3DMaterial::copy(J3DMaterial* pOther) {
    J3D_ASSERT_NULLPTR(620, pOther != NULL);
    mColorBlock->reset(pOther->mColorBlock);
    mTexGenBlock->reset(pOther->mTexGenBlock);
    mTevBlock->reset(pOther->mTevBlock);
    mIndBlock->reset(pOther->mIndBlock);
    mPEBlock->reset(pOther->mPEBlock);
}

void J3DMaterial::reset() {
    if ((~mMaterialID & 0x80000000) == 0) {
        mMaterialID &= ~0x80000000;
        mMaterialMode = mpOrigMaterial->mMaterialMode;
        mInvalid = mpOrigMaterial->mInvalid;
        mMaterialAnm = NULL;
        copy(mpOrigMaterial);
    }
}

void J3DMaterial::change() {
    if ((mMaterialID & 0xC0000000) == 0) {
        mMaterialID |= 0x80000000;
        mMaterialAnm = NULL;
    }
}

s32 J3DMaterial::newSharedDisplayList(u32 dlSize) {
    if (mSharedDLObj == NULL) {
        mSharedDLObj = JKR_NEW J3DDisplayListObj();
        if (mSharedDLObj == NULL) {
            return kJ3DError_Alloc;
        }

        s32 ret = mSharedDLObj->newDisplayList(dlSize);
        if (ret != kJ3DError_Success) {
            return ret;
        }
    }

    return kJ3DError_Success;
}

s32 J3DMaterial::newSingleSharedDisplayList(u32 dlSize) {
    if (mSharedDLObj == NULL) {
        mSharedDLObj = JKR_NEW J3DDisplayListObj();
        if (mSharedDLObj == NULL) {
            return kJ3DError_Alloc;
        }

        s32 ret = mSharedDLObj->newSingleDisplayList(dlSize);
        if (ret != kJ3DError_Success) {
            return ret;
        }
    }

    return kJ3DError_Success;
}

#if TARGET_PC
bool J3DMaterial::needsInterpCallBack() const {
    if (mMaterialAnm != nullptr && mMaterialAnm->hasMaterialAnimation()) {
        return true;
    }
    for (int i = 0, n = getTexGenNum(); i < n; i++) {
        J3DTexMtx* pTexMtx = mTexGenBlock->getTexMtx(i);
        if (pTexMtx != NULL) {
            u32 texMtxMode = pTexMtx->getTexMtxInfo().mInfo & 0x3f;

            // uses j3dSys.getViewMtx()
            switch (texMtxMode) {
            case J3DTexMtxMode_EnvmapBasic:
            case J3DTexMtxMode_EnvmapOld:
            case J3DTexMtxMode_Envmap:
            case J3DTexMtxMode_ProjmapBasic:
            case J3DTexMtxMode_Projmap:
            case J3DTexMtxMode_ViewProjmap:
            case J3DTexMtxMode_ViewProjmapBasic:
                return true;
            }
        }
    }
    return false;
}
#endif

void J3DPatchedMaterial::initialize() {
    J3DMaterial::initialize();
}

void J3DPatchedMaterial::makeDisplayList() {}

void J3DPatchedMaterial::makeSharedDisplayList() {}

void J3DPatchedMaterial::load() {
    j3dSys.setMaterialMode(mMaterialMode);
#if TARGET_PC
    mTevBlock->loadTexture();
#endif
    if (j3dSys.checkFlag(2)) {
        return;
    }
}

void J3DPatchedMaterial::loadSharedDL() {
    j3dSys.setMaterialMode(mMaterialMode);
#if TARGET_PC
    mTevBlock->loadTexture();
#endif
    if (!j3dSys.checkFlag(0x02))
        mSharedDLObj->callDL();
}

void J3DPatchedMaterial::reset() {}

void J3DPatchedMaterial::change() {}

void J3DLockedMaterial::initialize() {
    J3DMaterial::initialize();
}

void J3DLockedMaterial::makeDisplayList() {}

void J3DLockedMaterial::makeSharedDisplayList() {}

void J3DLockedMaterial::load() {
    j3dSys.setMaterialMode(mMaterialMode);
#if TARGET_PC
    mTevBlock->loadTexture();
#endif
    if (j3dSys.checkFlag(2)) {
        return;
    }
}

void J3DLockedMaterial::loadSharedDL() {
    j3dSys.setMaterialMode(mMaterialMode);
#if TARGET_PC
    mTevBlock->loadTexture();
#endif
    if (!j3dSys.checkFlag(0x02))
        mSharedDLObj->callDL();
}

void J3DLockedMaterial::patch() {}

void J3DLockedMaterial::diff(u32 diffFlags) {}

void J3DLockedMaterial::calc(const Mtx param_0) {}

void J3DLockedMaterial::reset() {}

void J3DLockedMaterial::change() {}
