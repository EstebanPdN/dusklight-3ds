/**
 * @file d_a_bg.cpp
 * 
*/

#include "d/dolzel_rel.h" // IWYU pragma: keep
#include "d/d_native_lod.h"
#if defined(DUSK_TARGET_3DS)
#include "d/d_hylia_tunnel.h"
#include "d/d_native_room_seams.h"
#include "f_op/f_op_camera_mng.h"
#endif

#include "d/actor/d_a_bg.h"
#include "d/d_com_inf_game.h"
#include "d/d_com_static.h"
#include "d/actor/d_a_grass.h"
#include "d/d_bg_w.h"
#include "d/d_bg_parts.h"
#include "m_Do/m_Do_lib.h"
#include "d/d_demo.h"
#include "JSystem/JKernel/JKRExpHeap.h"
#include "JSystem/JKernel/JKRSolidHeap.h"
#include "JSystem/J3DGraphAnimator/J3DMaterialAnm.h"
#include <cstring>

const char* daBg_c::setArcName() {
    static char arcName[32];

    strncpy(arcName, dComIfG_getRoomArcName(fopAcM_GetParam(this)), sizeof(arcName));
    return arcName;
}

static int createMatAnm(J3DModelData* i_modelData, u16 i_materialID) {
    if (i_materialID != 0xFFFF) {
        J3DMaterial* material = i_modelData->getMaterialNodePointer(i_materialID);
        
        if (material->getMaterialAnm() == NULL) {
            J3DMaterialAnm* anm = JKR_NEW J3DMaterialAnm();
            if (anm == NULL) {
                return 0;
            }

            material->setMaterialAnm(anm);
        }
    }

    return 1;
}

#if PLATFORM_GCN
static u8 const lit_3756[12] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
#endif

int daBg_btkAnm_c::create(J3DModelData* i_modelData, J3DAnmTextureSRTKey* i_btk, int i_anmPlay) {
    mpBtk = JKR_NEW mDoExt_btkAnm();
    if (mpBtk == NULL) {
        return 0;
    }

    if (!mpBtk->init(i_modelData, i_btk, i_anmPlay, J3DFrameCtrl::EMode_NULL, 1.0f, 0, -1)) {
        return 0;
    }

    J3DAnmTextureSRTKey* btk = mpBtk->getBtkAnm();
    for (u16 i = 0; i < btk->getUpdateMaterialNum(); i++) {
        if (!createMatAnm(i_modelData, btk->getUpdateMaterialID(i))) {
            return 0;
        }
    }

    return 1;
}

void daBg_btkAnm_c::entry(J3DModelData* i_modelData) {
    mpBtk->entry(i_modelData, 0.0f);
    field_0x4 = 0;
}

void daBg_btkAnm_c::play() {
    mpBtk->play();
}

int daBg_brkAnm_c::create(J3DModelData* i_modelData, J3DAnmTevRegKey* i_brk, int i_anmPlay) {
    mpBrk = JKR_NEW mDoExt_brkAnm();

    if (mpBrk == NULL) {
        return 0;
    }

    if (!mpBrk->init(i_modelData, i_brk, i_anmPlay, J3DFrameCtrl::EMode_NULL, 1.0f, 0, -1)) {
        return 0;
    }

    J3DAnmTevRegKey* brk = mpBrk->getBrkAnm();
    for (u16 i = 0; i < brk->getCRegUpdateMaterialNum(); i++) {
        if (!createMatAnm(i_modelData, brk->getCRegUpdateMaterialID(i))) {
            return 0;
        }
    }

    for (u16 i = 0; i < brk->getKRegUpdateMaterialNum(); i++) {
        if (!createMatAnm(i_modelData, brk->getKRegUpdateMaterialID(i))) {
            return 0;
        }
    }

    return 1;
}

void daBg_brkAnm_c::entry(J3DModelData* i_modelData) {
    mpBrk->entry(i_modelData, 0.0f);
    field_0x4 = 0;
}

void daBg_brkAnm_c::play() {
    mpBrk->play();
}

static char l_modelName[6][11] = {"model.bmd", "model1.bmd", "model2.bmd", "model3.bmd", "model4.bmd", "model5.bmd"};
static char l_modelName2[6][11] = {"model.bdl", "model1.bdl", "model2.bdl", "model3.bdl", "model4.bdl", "model5.bdl"};

// Stage model data outlives this actor's solid heap. Detach only references
// owned by that heap before its allocations are reclaimed.
static void clearBgMaterialAnm(const char* arcName, JKRHeap* heap) {
    for (int i = 0; i < 6; i++) {
        J3DModelData* modelData = (J3DModelData*)dComIfG_getStageRes(arcName, l_modelName[i]);
        if (modelData == NULL) {
            modelData = (J3DModelData*)dComIfG_getStageRes(arcName, l_modelName2[i]);
        }
        if (modelData != NULL) {
            for (u16 j = 0; j < modelData->getMaterialNum(); j++) {
                J3DMaterial* material = modelData->getMaterialNodePointer(j);
                J3DMaterialAnm* anm = material->getMaterialAnm();
                if (anm != NULL && JKRHeap::findFromRoot(anm) == heap) {
                    material->setMaterialAnm(NULL);
                }
            }
        }
    }
}


static int checkCreateHeap(fopAc_ac_c* i_this) {
    daBg_c* a_this = (daBg_c*)i_this;
    int rt = a_this->createHeap();
    if (rt == 0) {
        clearBgMaterialAnm(a_this->setArcName(), mDoExt_getCurrentHeap());
    }
    return rt;
}

#if defined(DUSK_TARGET_3DS)
extern "C" void duskNativeSceneryTexture(const void* image, bool add);
extern "C" void duskNativePacketsConfigure(void);
static void dusk_bg_scenery_textures(J3DModelData* data, bool add) {
    J3DTexture* textures = data != NULL ? data->getTexture() : NULL;
    if (textures == NULL) return;
    for (u16 i = 0; i < textures->getNum(); i++) {
        ResTIMG* timg = textures->getResTIMG(i);
        if (timg != NULL) {
            duskNativeSceneryTexture((const u8*)timg + (s32)timg->imageOffset, add);
        }
    }
}
#endif
#if defined(DUSK_TARGET_3DS) && !defined(DUSK_PICA_GAME_DRAW)
static void simplifySnowpeakTerrain(J3DModelData* model, int roomNo) {
    for (u16 i = 0; i < model->getMaterialNum(); ++i) {
        const char* name = model->getMaterialName()->getName(i);
        J3DMaterial* material = model->getMaterialNodePointer(i);
        J3DTevBlock* tev = material->getTevBlock();
        if (strcmp(name, "aa_MA00_Iwakabe_v_x") == 0 &&
            material->getTevStageNum() == 5 && material->getTexGenNum() == 3) {
            // Skip the projected cloud modulation and keep the final vertex lighting.
            tev->setTevOrder(1, tev->getTevOrder(2));
            tev->setTevStage(1, tev->getTevStage(2));
            tev->setTevOrder(2, tev->getTevOrder(4));
            tev->setTevStage(2, tev->getTevStage(4));
            tev->setTevStageNum(3);
            if (roomNo == 1) {
                // The second diffuse sample is the snow crust on the cliff.
                // Use its mean colour; vertex alpha still defines the snow line.
                tev->setTevOrder(1, tev->getTevOrder(2));
                tev->setTevKColor(2, J3DGXColor(GXColor{176, 181, 188, 255}));
                tev->setTevKColorSel(1, GX_TEV_KCSEL_K2);
                tev->getTevStage(1)->setTevColorAB(GX_CC_KONST, GX_CC_ZERO);
                material->getTexGenBlock()->setTexGenNum(1);
            }
        } else if (roomNo == 1 && strcmp(name, "aa_MA00_snow01_v") == 0 &&
                   material->getTevStageNum() == 3 && material->getTexGenNum() == 2) {
            // The walkable slope retains its snow texture, vertex colour and fog.
            // Use uniform sky illumination in the final tint instead of projecting clouds.
            tev->setTevOrder(1, tev->getTevOrder(2));
            tev->setTevStage(1, tev->getTevStage(2));
            tev->setTevKColorSel(1, tev->getTevKColorSel(2));
            tev->setTevKAlphaSel(1, tev->getTevKAlphaSel(2));
            tev->getTevStage(1)->setTevColorAB(GX_CC_KONST, GX_CC_ONE);
            tev->setTevStageNum(2);
            material->getTexGenBlock()->setTexGenNum(1);
        } else {
            continue;
        }

        // BMDR builds its shared commands in the resource loader. Room packets
        // subsequently update only the per-frame registers and reuse that list.
        if (material->getSharedDisplayListObj() != NULL) {
            J3DTexture* previous = j3dSys.getTexture();
            j3dSys.setTexture(model->getTexture());
            material->makeSharedDisplayList();
            j3dSys.setTexture(previous);
        }
    }
}
#endif

int daBg_c::createHeap() {
    static char l_btkName[6][11] = {"model.btk", "model1.btk", "model2.btk", "model3.btk", "model4.btk", "model5.btk"};
    static char l_brkName[6][11] = {"model.brk", "model1.brk", "model2.brk", "model3.brk", "model4.brk", "model5.brk"};

    const char* arcName = setArcName();
    int roomNo = fopAcM_GetParam(this);
    daBg_Part* bgPart = mBgParts;

    for (int i = 0; i < 6; i++) {
        J3DModelData* modelData = (J3DModelData*)dComIfG_getStageRes(arcName, l_modelName[i]);
        if (modelData == NULL) {
            modelData = (J3DModelData*)dComIfG_getStageRes(arcName, l_modelName2[i]);
        }

        if (modelData != NULL) {
#if defined(DUSK_TARGET_3DS)
            // Fix the main static visual mesh before any display list draws it.
            // Collision data and animated room models remain independent.
            auto& vertices = modelData->getVertexData();
            if (i == 0 && modelData->getJointNum() == 1 &&
                vertices.getVtxPosType() == GX_F32 && vertices.getVtxArrStride(GX_VA_POS) == 12 &&
                vertices.getVtxNum() <= vertices.getVtxArrNum(GX_VA_POS)) {
                const unsigned joined = dNativeRoom::closeSeams(vertices.getVtxPosArray(), vertices.getVtxNum());
#if defined(DUSK_GAME_DIAGNOSTICS)
                OSReport("Room seams: %u of %u positions aligned in %s\n", joined, vertices.getVtxNum(), arcName);
#else
                (void)joined;
#endif
            }
#endif
            mDoExt_setupStageTexture(modelData);
            u32 modelFlags = 0x11000084;

            for (u16 j = 0; j < modelData->getMaterialNum(); j++) {
                J3DMaterial* material = modelData->getMaterialNodePointer(j);
                material->setMaterialAnm(NULL);
            }

            J3DAnmTextureSRTKey* btk =
                (J3DAnmTextureSRTKey*)dComIfG_getStageRes(arcName, l_btkName[i]);
            if (btk != NULL) {
                bgPart->btk = JKR_NEW daBg_btkAnm_c();
                if (bgPart->btk == NULL) {
                    return 0;
                }

                if (!bgPart->btk->create(modelData, btk, TRUE)) {
                    return 0;
                }

                modelFlags |= 0x1200;
            } else {
                bgPart->btk = NULL;
            }
            bgPart->btk_speed = -1.0f;

            J3DAnmTevRegKey* brk = (J3DAnmTevRegKey*)dComIfG_getStageRes(arcName, l_brkName[i]);
            if (brk != NULL) {
                bgPart->brk = JKR_NEW daBg_brkAnm_c();
                if (bgPart->brk == NULL) {
                    return 0;
                }

                if (!bgPart->brk->create(modelData, brk, TRUE)) {
                    return 0;
                }
            } else {
                bgPart->brk = NULL;
            }

            for (u16 j = 0; j < modelData->getMaterialNum(); j++) {
                const char* name;
                JUTNameTab* nametab = modelData->getMaterialName();
                J3DMaterial* material = modelData->getMaterialNodePointer(j);

                name = nametab->getName(j);

                if (name[3] == 'M' && name[4] == 'A') {
                    if (!memcmp(&name[5], "00", 2)) {
                        modelFlags |= 0x1200;
                    } else if (!memcmp(&name[5], "01", 2)) {
                        modelFlags |= 0x20000000;
                    } else if (!memcmp(&name[5], "12", 2) || !memcmp(&name[5], "18", 2)) {
                        field_0x5f0 = 1;
                    }
                }
            }

#if defined(DUSK_TARGET_3DS) && !defined(DUSK_PICA_GAME_DRAW)
            if (i == 0 && (roomNo == 0 || roomNo == 1) && strcmp(dComIfGp_getStartStageName(), "F_SP114") == 0)
                simplifySnowpeakTerrain(modelData, roomNo);
#endif
            bgPart->model = mDoExt_J3DModel__create(modelData, 0, modelFlags);
#if defined(DUSK_TARGET_3DS)
            // Native texture policy: room scenery samples its mip 1 (50% per axis).
            if (bgPart->model != NULL) dusk_bg_scenery_textures(modelData, true);
            // Native packets: the material packets of a room model may leave
            // their register work to the second core (runtime/native_packets.hpp).
            if (bgPart->model != NULL) {
                duskNativePacketsConfigure();
                for (u16 m = 0; m < modelData->getMaterialNum(); m++) {
                    bgPart->model->getMatPacket(m)->mNativeFlags |= J3DDrawPacket::NATIVE_ROOM_MODEL;
                }
            }
#endif
            if (bgPart->model == NULL) {
                return 0;
            }

            bgPart->tevstr = JKR_NEW dKy_tevstr_c();
            if (bgPart->tevstr == NULL) {
                return 0;
            }

            dKy_tevstr_init(bgPart->tevstr, roomNo, 0xFF);
        }

        bgPart++;
    }

    cBgD_t* dzb = (cBgD_t*)dComIfG_getStageRes(arcName, "room.dzb");
    if (dzb != NULL) {
        mpKCol = NULL;
        mpBgW = JKR_NEW dBgW();
        if (mpBgW == NULL) {
            return 0;
        }

        if (mpBgW->Set(dzb, cBgW::GLOBAL_e, NULL)) {
            return 0;
        }

        dStage_roomControl_c::setBgW(roomNo, (dBgW_Base*)mpBgW);
        mpBgW->SetPriority(dBgW_Base::PRIORITY_0);
    } else {
        void* kcl = dComIfG_getStageRes(arcName, "room.kcl");
        void* plc = dComIfG_getStageRes(arcName, "room.plc");


        if (kcl != NULL && plc != NULL) {
            mpBgW = NULL;
            mpKCol = JKR_NEW dBgWKCol();
            if (mpKCol == NULL) {
                return 0;
            }

            mpKCol->create(kcl, plc);
            mpKCol->SetPriority(dBgW_Base::PRIORITY_0);
        } else {
            mpBgW = NULL;
            mpKCol = NULL;
        }
    }

    return 1;
}

#if DEBUG
static void dummy() {
    GXColor color = {0xC0, 0x00, 0x00, 0x00};
}
#endif

daBg_c::~daBg_c() {
    int roomNo = fopAcM_GetParam(this);
#if defined(DUSK_TARGET_3DS)
    for (int i = 0; i < 6; i++) {
        if (mBgParts[i].model != NULL) dusk_bg_scenery_textures(mBgParts[i].model->getModelData(), false);
    }
#endif

    dBgp_c* bgp = dStage_roomControl_c::getBgp(roomNo);
    if (bgp != NULL) {
        bgp->releaseBg();
    }

    if (heap != NULL) {
        clearBgMaterialAnm(setArcName(), heap);
    }

    if (heap != NULL && mpBgW != NULL) {
        dComIfG_Bgsp().Release(mpBgW);
        dStage_roomControl_c::setBgW(roomNo, NULL);
    }

    if (heap != NULL && mpKCol != NULL) {
        dComIfG_Bgsp().Release(mpKCol);
        dStage_roomControl_c::setBgW(roomNo, NULL);
    }

    daGrass_c::deleteRoomGrass(roomNo);
    daGrass_c::deleteRoomFlower(roomNo);
    daSus_c::reset(roomNo);
    dComIfGp_roomControl_offStatusFlag(roomNo, 0x10);
}

static int daBg_Draw(daBg_c* i_this) {
    return i_this->draw();
}

int daBg_c::draw() {
    dScnKy_env_light_c* kankyo = dKy_getEnvlight();

    int roomNo = fopAcM_GetParam(this);
    daBg_Part* bgPart = mBgParts;
    J3DModel* bg_model;

    u8 spA;
    u8 sp9;
    u8 sp8 = 0;
    int sp38 = 0;

    dDlst_window_c* sp34 = dComIfGp_getWindow(0);
    camera_process_class* sp30 = dComIfGp_getCamera(sp34->getCameraID());

    dComIfGd_setListBG();
#if defined(DUSK_TARGET_3DS)
    const bool tunnel = dHyliaTunnel::enclosed(sp30->view, roomNo, dComIfGp_getStartStageName());
    if (tunnel) dHyliaTunnel::drawRockBacking();
#endif
    mDoLib_clipper::changeFar(1000000.0f);

    J3DModelData* modelData;
    for (int i = 0; i < 6; i++) {
        sp8 = 0;
        spA = 0;
        sp9 = 0;

        bg_model = bgPart->model;
        
        if (bg_model != NULL) {
            modelData = bg_model->getModelData();

            if (bgPart->btk != NULL) {
                bgPart->btk->entryFrame();
            }

            if (bgPart->brk != NULL) {
                if (field_0x5f0 == 9) {
                    bgPart->brk->entryFrame(bgPart->brk->getEndFrame());
                } else {
                    bgPart->brk->entryFrame();
                }
            }

            bg_model->calc();
#if defined(DUSK_TARGET_3DS)
            // Only this material has triangles inside the tube. Other models and
            // unexpected versions retain their normal draw path.
            const auto* wall = tunnel && i == 0 && modelData->getShapeNum() == 40 &&
                modelData->getMaterialNum() > 12 &&
                !strcmp(modelData->getMaterialName()->getName(12), "aa_MA16_TuchiKabe_v_x")
                ? modelData->getMaterialNodePointer(12)->getShape() : NULL;
#endif

            for (u16 j = 0; j < modelData->getShapeNum(); j++) {
                J3DShape* shape = modelData->getShapeNodePointer(j);

#if defined(DUSK_TARGET_3DS)
                bool small = false;
                auto* packet = bg_model->getShapePacket(j);
                if (packet->mRoomDetail != J3DShapePacket::originalRoomDetail) {
                    const auto& eye = sp30->view.lookat.eye;
                    const auto& lo = *shape->getMin();
                    const auto& hi = *shape->getMax();
                    const float distance = dNativeLod::roomDetailDistance(eye, lo, hi);
                    if (packet->mRoomDetail == J3DShapePacket::distantDecoration) {
                        const float band = dNativeLod::config().actorFade;
                        const bool enabled = band > 0 && dusk::native::features::on(dusk::native::features::Id::fade);
                        packet->mRoomOpacity = enabled ? u8(255.f * dNativeLod::fadeRamp(distance, 5000.f, band) + .5f) : 255;
                    } else {
                        // The store marks levels which keep the upper faces and open boundary.
                        // Admit progressively more foothill simplification towards the far end.
                        float detail = 3.f * (1.f - dNativeLod::fadeRamp(distance, 8500.f, .4f));
                        if (dNativeLod::config().levelPixels <= 0.f) packet->mRoomProxyLevel = 0;
                        else if (std::fabs(detail - packet->mRoomProxyLevel) > .6f) packet->mRoomProxyLevel = u8(detail + .5f);
                    }
                }
#endif
                if (mDoLib_clipper::clip(j3dSys.getViewMtx(), (Vec*)shape->getMin(),
                                         (Vec*)shape->getMax())
#if defined(DUSK_TARGET_3DS)
                    || (wall && shape != wall)
                    || packet->mRoomOpacity == 0
                    || (small = dNativeLod::roomShapeTooSmall(j3dSys.getViewMtx(), *(Vec*)shape->getMin(),
                                                              *(Vec*)shape->getMax(),
                                                              dNativeLod::config().bgPixels,
                                                              shape->checkFlag(dNativeLod::roomShapeSmallFlag)))
#endif
                ) {
                    shape->hide();
                } else {
                    shape->show();
                }
#if defined(DUSK_TARGET_3DS)
                if (small) {
                    shape->onFlag(dNativeLod::roomShapeSmallFlag);
                } else {
                    shape->offFlag(dNativeLod::roomShapeSmallFlag);
                }
#endif
            }

            static int l_tevStrType[6] = {32, 33, 34, 35, 35, 32};
            g_env_light.settingTevStruct(l_tevStrType[i], NULL, bgPart->tevstr);
            g_env_light.setLightTevColorType_MAJI(bg_model, bgPart->tevstr);
            dKy_bg_MAxx_proc(bg_model);

            if (bg_model != NULL) {
                modelData = bg_model->getModelData();

                for (u16 j = 0; j < modelData->getMaterialNum(); j++) {
                    const char* name;
                    J3DMaterial* mat;
                    JUTNameTab* nametab;

                    mat = modelData->getMaterialNodePointer(j);
                    nametab = modelData->getMaterialName();
                    name = nametab->getName(j);

                    if (!memcmp(&name[3], "MA12", 4)) {
                        if (g_env_light.wether_pat1 == 6) {
                            field_0x5f0 = 0;
                        }
                    } else if (!memcmp(&name[3], "MA18", 4)) {
                        if (dDemo_c::getFrame() >= 1118) {
                            field_0x5f0 = 0;
                        }

                        /* Main Event - Get shadow crystal (can now transform) */
                        if (dComIfGs_isEventBit(dSv_event_flag_c::M_077)) {
                            field_0x5f0 = 9;
                        }
                    } else if (!memcmp(&name[3], "MA15", 4)) {
                        if (dComIfGs_BossLife_public_Get() != -1) {
                            field_0x5f1 = dComIfGs_BossLife_public_Get() + 1;
                        } else {
                            field_0x5f1 = 0;
                        }
                    } else if (!memcmp(&name[3], "MA09", 4)) {
                        bgPart->btk_speed =
                            1.0f - (1.0f - g_env_light.mWaterSurfaceShineRate) * 0.9f;
                    } else if (!memcmp(&name[3], "MA05", 4)) {
                        bgPart->tevstr->Material_id |= (u8)j;
                    }

                    if (!strcmp(dComIfGp_getStartStageName(), "F_SP127") ||
                        !strcmp(dComIfGp_getStartStageName(), "R_SP127"))
                    {
                        if (!memcmp(&name[3], "MA00_Enkei_Tree_Color", 21) ||
                            !memcmp(&name[3], "MA00_Gake", 9) || !memcmp(&name[3], "MA00_Kusa", 9))
                        {
                            J3DGXColorS10 colorS10;
                            J3DGXColor color;

                            GXColorS10 sp50;
                            switch (g_env_light.fishing_hole_season) {
                            case 2:
                                sp50.r = -3;
                                sp50.g = 0;
                                sp50.b = -4;
                                break;
                            case 3:
                                sp50.r = 0;
                                sp50.g = -10;
                                sp50.b = -13;
                                break;
                            case 4:
                                sp50.r = 18;
                                sp50.g = 17;
                                sp50.b = 25;
                                break;
                            default:
                                sp50.r = 0;
                                sp50.g = 0;
                                sp50.b = 0;
                                break;
                            }

#if DEBUG
                            sp50.a = 0xFF;
                            if (g_kankyoHIO.navy.fish_pond_colreg_adjust_ON) {
                                sp50 = g_kankyoHIO.navy.fish_pond_colreg_c0;
                            }
#endif

                            f32 var_f31 = bgPart->tevstr->AmbCol.r / 10.0f;
                            var_f31 *= var_f31;
                            if (var_f31 > 1.0f) {
                                var_f31 = 1.0f;
                            }
                            colorS10.r = sp50.r * var_f31;

                            var_f31 = bgPart->tevstr->AmbCol.g / 10.0f;
                            var_f31 *= var_f31;
                            if (var_f31 > 1.0f) {
                                var_f31 = 1.0f;
                            }
                            colorS10.g = sp50.g * var_f31;

                            var_f31 = bgPart->tevstr->AmbCol.b / 10.0f;
                            var_f31 *= var_f31;
                            if (var_f31 > 1.0f) {
                                var_f31 = 1.0f;
                            }
                            colorS10.b = sp50.b * var_f31;
                            colorS10.a = 255;
                            mat->setTevColor(0, &colorS10);

                            color.r = 0;
                            color.g = 0;
                            color.b = 0;
                            color.a = 255;
                            mat->setTevKColor(0, &color);
                        }
                    }
                }
            }

            mDoExt_modelEntryDL(bg_model);
            dComIfGd_setListBG();
        }

        bgPart++;
    }

    dComIfGd_setList();
    g_env_light.settingTevStruct(0x10, NULL, dComIfGp_roomControl_getTevStr(roomNo));

    dBgp_c* bgp = dStage_roomControl_c::getBgp(roomNo);
    if (bgp != NULL) {
        bgp->draw(this);
    }

    return 1;
}

#if defined(DUSK_TARGET_3DS)
// P63 (logic.txt nodrawtick): what daBg_c::draw leaves in the clipper for
// the actors drawn after a room (fopAc_LogicOnlyNotDrawn, f_op_actor.cpp):
// its far plane moved to 1000000 and not put back, unless the room's
// background parts draw (dBgp_c::draw: changeFar(100000), then resetFar).
// Only the clipper copy of the not-drawn pass is written; nothing is drawn.
void daBg_LogicOnlyClipper(fopAc_ac_c* i_this, mDoLib_logicClipper& i_clipper) {
    int roomNo = fopAcM_GetParam(i_this);
    i_clipper.changeFar(1000000.0f);
    dBgp_c* bgp = dStage_roomControl_c::getBgp(roomNo);
    if (bgp != NULL) {
        if (bgp->mPointer == NULL || bgp->field_0x130 != ((dBgp_c::stage_map_unit_class*)bgp->mPointer)->num) {
            return;
        }
        i_clipper.changeFar(100000.0f);
        i_clipper.resetFar();
    }
}
#endif

int daBg_c::execute() {
    daBg_Part* bgPart = mBgParts;

    for (int i = 0; i < 6; i++) {
        if (bgPart->btk != NULL) {
            if (field_0x5f1 != 0) {
                f32 speed = (field_0x5f1 - 1) / 100.0f;
                bgPart->btk->playspeed(speed);
            }

            if (bgPart->btk_speed >= 0.0f) {
                bgPart->btk->playspeed(bgPart->btk_speed);
            }
            bgPart->btk->play();
        }

        if (bgPart->brk != NULL && field_0x5f0 == 0) {
            bgPart->brk->play();
        }

        bgPart++;
    }

    return 1;
}

static int daBg_Execute(daBg_c* i_this) {
    return i_this->execute();
}

int daBg_c::isDelete() {
    return 1;
}

static int daBg_IsDelete(daBg_c* i_this) {
    return i_this->isDelete();
}

static int daBg_Delete(daBg_c* i_this) {
    i_this->~daBg_c();
    return 1;
}

static int daBg_Create(fopAc_ac_c* i_this) {
    daBg_c* a_this = (daBg_c*)i_this;
    int rt = a_this->create();
    return rt;
}

int daBg_c::create() {
    int roomNo = fopAcM_GetParam(this);
    field_0x5f0 = 0;
    field_0x5f1 = 0;
    dBgp_c* bgp = dStage_roomControl_c::getBgp(roomNo);

    if (this->heap == NULL) {
        fopAcM_ct(this, daBg_c);

        home.roomNo = roomNo;
        current.roomNo = roomNo;

        JKRExpHeap* room_heap = dStage_roomControl_c::getMemoryBlock(roomNo);
        if (room_heap != NULL) {
            JKRHeap* old = mDoExt_getCurrentHeap();
            this->heap = JKRCreateSolidHeap(-1, room_heap, false);
            JUT_ASSERT(471, heap != NULL);
#if defined(DUSK_TARGET_3DS)
            if (heap == NULL) {
                // The block is already full (its room archive and a neighbour
                // took all of it): same fallback as a background that does not
                // fit. Without a background the player never finds ground and
                // the stage never starts.
                OSReport("Native room %d background has no room left in its memory block; using the game heap\n", roomNo);
                u32 size = 0x20040;
                size |= 0x80000000;
                if (!fopAcM_entrySolidHeap(this, checkCreateHeap, size)) {
                    OSReport("Native room %d background does not fit the game heap either\n", roomNo);
                    return cPhs_ERROR_e;
                }
            } else {
#else
            if (heap == NULL) {
                return cPhs_ERROR_e;
            }
#endif
            JKRHEAP_NAME(heap, "d_a_bg Anms");

            mDoExt_setCurrentHeap(this->heap);
            int rt = createHeap();

            if (rt == 0) {
                clearBgMaterialAnm(setArcName(), heap);
            }
            JUT_ASSERT(476, rt == 1);

            mDoExt_setCurrentHeap(old);
#if defined(DUSK_TARGET_3DS)
            if (rt != 1) {
                // A room memory block has the original console's size, while
                // actor heap estimates are doubled on this target. When what
                // is left of the block cannot hold this room's models, build
                // them in an actor heap from the game heap, exactly as a room
                // without a memory block does.
                static int reported;
                if (reported < 4) {
                    ++reported;
                    OSReport("Native room %d background does not fit its memory block (%lu bytes); using the game heap\n",
                             roomNo, static_cast<unsigned long>(this->heap->getHeapSize()));
                }
                mDoExt_destroySolidHeap(this->heap);
                this->heap = NULL;
                u32 size = 0x20040;
                size |= 0x80000000;
                if (!fopAcM_entrySolidHeap(this, checkCreateHeap, size)) {
                    OSReport("Native room %d background does not fit the game heap either\n", roomNo);
                    return cPhs_ERROR_e;
                }
            } else {
                this->heap->adjustSize();
            }
            }
#else
            if (rt != 1) {
                return cPhs_ERROR_e;
            }
            this->heap->adjustSize();
#endif
        } else {
            u32 size = 0x20040;
            size |= 0x80000000;
            if (!fopAcM_entrySolidHeap(this, checkCreateHeap, size)) {
                return cPhs_ERROR_e;
            }
        }

        daBg_Part* bgPart = mBgParts;
        for (int i = 0; i < 6; i++) {
            if (bgPart->model != NULL) {
                J3DModelData* modelData = bgPart->model->getModelData();

#if defined(DUSK_TARGET_3DS)
                // A room may use the same material on several shapes. Classify at load.
                if (i == 0 && roomNo == 1 && !strcmp(dComIfGp_getStartStageName(), "F_SP104")) {
                    for (u16 j = 0; j < modelData->getShapeNum(); ++j) {
                        auto* shape = modelData->getShapeNodePointer(j);
                        const char* name = modelData->getMaterialName()->getName(shape->getMaterial()->getIndex());
                        auto* packet = bgPart->model->getShapePacket(j);
                        if (!strcmp(name, "bb_Gate_v")) packet->mRoomDetail = J3DShapePacket::distantDecoration;
                        if (!strcmp(name, "aa_Zeppeki_v_x")) packet->mRoomDetail = J3DShapePacket::distantBackdrop;
                    }
                }
#endif
                if (bgPart->btk != NULL) {
                    bgPart->btk->entry(modelData);
                }

                if (bgPart->brk != NULL) {
                    bgPart->brk->entry(modelData);
                }
            }
            bgPart++;
        }

        J3DModelData* modelData;
        f32 transX;
        f32 transY;
        s16 angle;
        if (dComIfGp_getMapTrans(roomNo, &transX, &transY, &angle)) {
            daBg_Part* bgPart = mBgParts;
            J3DModel* model;
            for (int i = 0; i < 6; i++) {
                model = bgPart->model;

                if (model != NULL) {
                    mDoMtx_stack_c::transS(transX, 0.0f, transY);
                    mDoMtx_stack_c::YrotM(angle);
                    model->setBaseTRMtx(mDoMtx_stack_c::get());

                    modelData = model->getModelData();
                    for (u16 j = 0; j < modelData->getMaterialNum(); j++) {
                        JUTNameTab* nametab = modelData->getMaterialName();
                        const char* name = nametab->getName(j);

                        if (name[3] == 'M' && name[4] == 'A' && name[5] == '0' && name[6] == '8') {
                            J3DMaterial* material = modelData->getMaterialNodePointer(j);
                            J3DShape* shape = material->getShape();
                            shape->setTexMtxLoadType(0x2000);
                        }
                    }
                }
                bgPart++;
            }
        }

        if (mpBgW != NULL) {
            if (dComIfG_Bgsp().Regist(mpBgW, this)) {
                return cPhs_ERROR_e;
            }
        }

        if (mpKCol != NULL) {
            if (dComIfG_Bgsp().Regist(mpKCol, this)) {
                return cPhs_ERROR_e;
            }
        }

        dKy_tevstr_c* tevstr = dComIfGp_roomControl_getTevStr(roomNo);
        dKy_tevstr_init(tevstr, roomNo, 0xFF);

        if (bgp != NULL) {
            bgp->registBg(this);
        }
    }

    if (bgp != NULL) {
        if (!bgp->execute(false)) {
            return cPhs_INIT_e;
        }
    }

    dComIfGp_roomControl_onStatusFlag(roomNo, 0x10);
    OS_REPORT("<BG> room%d\n", roomNo);

    IF_DUSK(draw_interp_frame = true);

    return cPhs_COMPLEATE_e;
}

static DUSK_CONST actor_method_class l_daBg_Method = {
    (process_method_func)daBg_Create,
    (process_method_func)daBg_Delete,
    (process_method_func)daBg_Execute,
    (process_method_func)daBg_IsDelete,
    (process_method_func)daBg_Draw,
};

DUSK_PROFILE actor_process_profile_definition2 DUSK_CONST g_profile_BG = {
    /* Layer ID     */ fpcLy_CURRENT_e,
    /* List ID      */ 7,
    /* List Prio    */ fpcPi_CURRENT_e,
    /* Proc Name    */ fpcNm_BG_e,
    /* Proc SubMtd  */ &g_fpcLf_Method.base,
    /* Size         */ sizeof(daBg_c),
    /* Size Other   */ 0,
    /* Parameters   */ 0,
    /* Leaf SubMtd  */ &g_fopAc_Method.base,
    /* Draw Prio    */ fpcDwPi_BG_e,
    /* Actor SubMtd */ &l_daBg_Method,
    /* Status       */ fopAcStts_UNK_0x40000_e | fopAcStts_NOPAUSE_e,
    /* Group        */ fopAc_ACTOR_e,
    /* Cull Type    */ fopAc_CULLBOX_0_e,
    /* Unknown      */ 0,
};
