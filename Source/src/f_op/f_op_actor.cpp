/**
 * f_op_actor.cpp
 * Actor base process class
*/

#include "d/dolzel.h" // IWYU pragma: keep

#include "d/actor/d_a_alink.h"
#include "d/actor/d_a_suspend.h"
#include "d/d_com_inf_actor.h"
#include "d/d_demo.h"
#include "d/d_s_play.h"
#include "f_ap/f_ap_game.h"
#include "f_op/f_op_actor.h"
#include "f_op/f_op_actor_tag.h"
#include "f_op/f_op_draw_tag.h"
#include "f_pc/f_pc_manager.h"
#include "f_pc/f_pc_debug_sv.h"
#include "c/c_dylink.h"
#include "m_Do/m_Do_printf.h"
#if defined(DUSK_TARGET_3DS)
#include "d/d_native_lod.h"
#include "d/d_native_logic.h"
#include "d/d_tick_profile.h"
#include "dusk/game_clock.h"
#include "f_op/f_op_draw_iter.h"
#include "f_pc/f_pc_leaf.h"
#include "f_pc/f_pc_pause.h"
#include "m_Do/m_Do_lib.h"
#include "../../platforms/3ds/runtime/perf_features.hpp"
#endif

#if TARGET_PC && !defined(DUSK_TARGET_3DS)
#include "dusk/interp/samples.h"
#endif

#if DEBUG
class print_error_check_c {
public:
    struct param_s {
        const char* name;
        s32 timeMs;
    };

    print_error_check_c(fopAc_ac_c*, const param_s&);
    ~print_error_check_c();
    void start();
    void check();

    static u8 mPriorityMaximum;
    static u8 mPrintDisable;
    static u8 mThresholdEnable;

    static param_s sEXECUTE;
    static param_s sCREATE;
    static param_s sDELETE;
    static param_s sIS_DELETE;
    static param_s sDRAW;

    /* 0x00 */ fopAc_ac_c* mpActor;
    /* 0x04 */ const char* mName;
    /* 0x08 */ int mTimeMs;
    /* 0x0C */ int mPrintErrors;
    /* 0x10 */ u32 mTick;
    /* 0x14 */ int mThreadPrio;
    /* 0x18 */ int mPrintInit;
};

u8 print_error_check_c::mPriorityMaximum;
u8 print_error_check_c::mPrintDisable;
u8 print_error_check_c::mThresholdEnable;

print_error_check_c::print_error_check_c(fopAc_ac_c* i_actor, const param_s& i_param) {
    mpActor = i_actor;
    mName = i_param.name;
    mTimeMs = i_param.timeMs;
    start();
}

print_error_check_c::~print_error_check_c() {
    check();
}

void print_error_check_c::start() {
    if (!cCc_Check()) {
        OS_REPORT("\x1b[36mPRE  %s_SUBMETHOD %08x %08x %s %s\n\x1b[m",
            mName, mpActor, mpActor->base.base.name, fpcDbSv_getNameString(mpActor->base.base.name), fopAcM_getProcNameString(mpActor));
    }

    mPrintErrors = print_errors;

    if (mPrintDisable) {
        mPrintInit = __OSReport_disable;
        OSReportDisable();
    } else {
        mPrintInit = -1;
    }

    if (mPriorityMaximum) {
        OSThread* thread = OSGetCurrentThread();
        mThreadPrio = OSGetThreadPriority(thread);
        OSSetThreadPriority(thread, 0);
    } else {
        mThreadPrio = -1;
    }

    mTick = OSGetTick();
}

void print_error_check_c::check() {
    if (!cCc_Check()) {
        OS_REPORT("\x1b[36mPOST %s_SUBMETHOD %08x %08x %s %s\n\x1b[m",
            mName, mpActor, mpActor->base.base.name, fpcDbSv_getNameString(mpActor->base.base.name), fopAcM_getProcNameString(mpActor));
    }

    OSTick tick = OSGetTick();

    if (mThreadPrio != -1) {
        OSThread* thread = OSGetCurrentThread();
        OSSetThreadPriority(thread, mThreadPrio);
    }

    if (mPrintInit != -1) {
        __OSReport_disable = mPrintInit;
    }

    if (mPrintErrors != print_errors) {
        static char l_name[dStage_NAME_LENGTH];
        fopAcM_getNameString(mpActor, l_name);
        OS_REPORT("\x1b[36m↑%s_SUBMETHOD %08x %08x %s %s\n\x1b[m",
            mName, mpActor, mpActor->base.base.name, fpcDbSv_getNameString(mpActor->base.base.name), l_name);
    }

    if (mThresholdEnable) {
        OSTick tick_diff = tick - mTick;
        if (mTimeMs != 0 && tick_diff > OSMicrosecondsToTicks(mTimeMs)) {
            static char l_name[dStage_NAME_LENGTH];
            fopAcM_getNameString(mpActor, l_name);
            OSReport_Warning("%s_SUBMETHOD 処理時間ながすぎ %4d us [%s] %s\n",
                mName, OSTicksToMicroseconds(tick_diff), fpcDbSv_getNameString(mpActor->base.base.name), l_name);
        }
    }
}

print_error_check_c::param_s print_error_check_c::sEXECUTE = {
    "EXECUTE",
    3000,
};

print_error_check_c::param_s print_error_check_c::sCREATE = {
    "CREATE",
    3000,
};

print_error_check_c::param_s print_error_check_c::sDELETE = {
    "DELETE",
    3000,
};

print_error_check_c::param_s print_error_check_c::sIS_DELETE = {
    "IS_DELETE",
    30,
};

print_error_check_c::param_s print_error_check_c::sDRAW = {
    "DRAW",
    3000,
};

class fopac_HIO_c : public JORReflexible {
public:
    fopac_HIO_c();
    virtual ~fopac_HIO_c();

    void genMessage(JORMContext*);

    /* 0x04 */ s8 mId;
    /* 0x05 */ u8 mStopExecute;
    /* 0x06 */ u8 mStopDraw;
    /* 0x07 */ u8 field_0x7;
    /* 0x08 */ u8 field_0x8;
    /* 0x0A */ s16 mActorNum;
    /* 0x0C */ u8 mBBtnInfoDisp;
};


fopac_HIO_c::fopac_HIO_c() {
    mId = -1;
    mStopExecute = false;
    mStopDraw = false;
    mActorNum = 0;
    mBBtnInfoDisp = false;
}

fopac_HIO_c::~fopac_HIO_c() {}

static fopac_HIO_c l_HIO;

void fopac_HIO_c::genMessage(JORMContext* mctx) {
    mctx->genLabel("処理速度調査用", 0x80000001);
    mctx->genSlider("アクター番号", &mActorNum, 0, 4000);
    mctx->genCheckBox("動作静止", &mStopExecute, 0x1);
    mctx->genCheckBox("描画停止", &mStopDraw, 0x1);
    mctx->genCheckBox("Bボタンでアクター番号を表示", &mBBtnInfoDisp, 0x1);
    mctx->genCheckBox("メソッド速度調査", &print_error_check_c::mThresholdEnable, 0x1);
    mctx->genCheckBox("最高優先度", &print_error_check_c::mPriorityMaximum, 0x1);
    mctx->genCheckBox("PRINT抑制", &print_error_check_c::mPrintDisable, 0x1);

    mctx->genLabel("メソッド閾値", 0);
    mctx->genSlider("EXECUTE", &print_error_check_c::sEXECUTE.timeMs, 0, 10000);
    mctx->genSlider("CREATE", &print_error_check_c::sCREATE.timeMs, 0, 10000);
    mctx->genSlider("DELETE", &print_error_check_c::sDELETE.timeMs, 0, 10000);
    mctx->genSlider("IS_DELETE", &print_error_check_c::sIS_DELETE.timeMs, 0, 10000);
    mctx->genSlider("DRAW", &print_error_check_c::sDRAW.timeMs, 0, 10000);
}
#endif

fopAc_ac_c::fopAc_ac_c() {}

fopAc_ac_c::~fopAc_ac_c() {}

DUSK_GAME_DATA int g_fopAc_type;

BOOL fopAc_IsActor(void* i_actor) {
    return fpcM_IsJustType(g_fopAc_type, ((fopAc_ac_c*)i_actor)->actor_type);
}

DUSK_GAME_DATA u32 fopAc_ac_c::stopStatus;

static int fopAc_Draw(void* i_this) {
    fopAc_ac_c* actor = (fopAc_ac_c*)i_this;
    int ret = 1;

    #if DEBUG
    fapGm_HIO_c::startCpuTimer();

    if (mDoCPd_c::getTrigB(PAD_1) && l_HIO.mBBtnInfoDisp) {
        static char l_name[dStage_NAME_LENGTH];
        fopAcM_getNameString(actor, l_name);

        OSReport("%7s %3d %5d x %10.2f y %10.2f z %10.2f\n",
            l_name, fopAcM_GetName(actor), actor->setID, actor->current.pos.x, actor->current.pos.y, actor->current.pos.z);
    }

    if (l_HIO.mActorNum == fopAcM_GetName(actor) && l_HIO.mStopDraw) {
        if (l_HIO.field_0x8 != l_HIO.mStopDraw) {
            static char l_name[dStage_NAME_LENGTH];
            fopAcM_getNameString(actor, l_name);
            OSReport("<%s> の描画を停止します\n", l_name);
        }

        l_HIO.field_0x8 = l_HIO.mStopDraw;
        return 1;
    }

    l_HIO.field_0x8 = l_HIO.mStopDraw;
    #endif

    if (!dComIfGp_isPauseFlag()) {
        int var_r28 = dComIfGp_event_moveApproval(actor);
        if ((var_r28 == 2 || (!fopAcM_CheckStatus(actor, fopAc_ac_c::getStopStatus()) &&
            (!fopAcM_CheckStatus(actor, fopAcStts_CULL_e) || !fopAcM_cullingCheck(actor)))) &&
            !fopAcM_CheckStatus(actor, fopAcStts_UNK_0x20000000_e | fopAcStts_NODRAW_e))
        {
            fopAcM_OffCondition(actor, fopAcCnd_NODRAW_e);

            #if DEBUG
            {
            print_error_check_c error_check(actor, print_error_check_c::sDRAW);
            #endif

#if defined(DUSK_TARGET_3DS)
            // Level of detail "actor": a tiny actor runs its draw method (and
            // keeps the condition above) as in the original game; only the
            // entry of its models is left out (m_Do_ext.cpp).
            const bool save_tiny = dNativeLod::drawOwnerTiny;
            const u8 save_fade = dNativeLod::drawOwnerFade;
            if (dusk::native::features::on(dusk::native::features::Id::fade)) {
                // Rule "fade": the same actors, an opacity instead of the step, and that opacity
                // changes over a few pictures when the rules switch at once (an event, a lock-on).
                dNativeLod::drawOwnerFade = fopAcM_CheckStatus(actor, fopAcStts_CULL_e) ?
                    u8(dNativeLod::timedOpacity(unsigned(fopAcM_GetID(actor)), fopAcM_nativeLodOpacity(actor),
                                                dNativeLod::drawPhase)) : 255;
                dNativeLod::drawOwnerTiny = dNativeLod::drawOwnerFade == 0;
                dNativeLod::census.fadingActors += dNativeLod::drawOwnerFade != 0 && dNativeLod::drawOwnerFade != 255;
            } else {
                dNativeLod::drawOwnerTiny = var_r28 != 2 &&
                                            fopAcM_CheckStatus(actor, fopAcStts_CULL_e) &&
                                            fopAcM_nativeLodTiny(actor);
            }
            dNativeLod::census.actors += dNativeLod::drawOwnerTiny;
#endif
            ret = fpcLf_DrawMethod((leafdraw_method_class DUSK_CONST*)actor->sub_method, actor);
#if defined(DUSK_TARGET_3DS)
            dNativeLod::drawOwnerTiny = save_tiny;
            dNativeLod::drawOwnerFade = save_fade;
#endif

            #if DEBUG
            }

            if (g_envHIO.mOther.mDisplayCullBox) {
                GXColor color = {0xFF, 0x00, 0xFF, 0x80};
                fopAcM_DrawCullingBox(actor, color);
            }
            #endif
        } else {
            fopAcM_OnCondition(actor, fopAcCnd_NODRAW_e);
        }

        fopAcM_OffStatus(actor, fopAcStts_NODRAW_e);
    }

    #if DEBUG
    char message[40];
    char name[dStage_NAME_LENGTH];
    fopAcM_getNameString(actor, name);
    SAFE_SPRINTF(message, "%s（描画処理）", name);
    fapGm_HIO_c::stopCpuTimer(message);
    #endif

    return ret;
}

#if defined(DUSK_TARGET_3DS)
// P63 (logic.txt nodrawtick, off by default): the actors' "not drawn"
// condition on a logic tick that enters no draw lists.
//
// fopAc_Draw sets or clears fopAcCnd_NODRAW_e and clears the one-tick status
// fopAcStts_NODRAW_e. The GameCube draws every tick, so the next tick's logic
// reads the condition of the tick before: fopAc_Execute rests the NOEXEC
// actors that were not drawn (flags, laundry, chandeliers, ice blocks, the
// raft, bridges, four NPCs), E_TT attacks and chases only when drawn, the
// Zora swimmers delete themselves when not drawn, room unload deletes the
// objects that were not drawn (d_s_room.cpp). The 3DS game clock runs one to
// LogicPace::maxTicks ticks a picture and enters the draw lists only on the
// last one (f_pc_manager.cpp drawTick), so on the other ticks the logic read
// the condition of the previous picture, and a one-tick status set by an
// execute stayed until the picture's draw.
//
// Here, after the camera matrices of the logic-only pass
// (dScnPly_LogicOnlyDraw, d_s_play.cpp), the draw tags are walked in the
// order of dScnPly_Draw's walk and each actor gets fopAc_Draw's test without
// its draw method: the gates of fpcDw_Execute (draw pause), fpcLf_Draw
// (TARGET_PC sim frame, unk_0xBC) and fopAc_Draw (pause flag), then the same
// condition, with the view matrix the cameras before it would have put in
// j3dSys (dCamera_LogicOnlyCullView) and a private copy of the clipper that
// follows the one draw method that leaves its far plane changed (daBg_c::draw,
// daBg_LogicOnlyClipper). The level-of-detail rules of fopAc_Draw (tiny,
// fade, farfade) choose models only and stay out. Nothing is drawn, no GPU
// work, j3dSys and mDoLib_clipper are not written.
// Mode 2 (verify) makes the test and counts where it differs from the
// condition the logic reads, and writes nothing.
// I-LOGIC-14 judges this function as the one port site that sets the flag
// (Tools/3ds/check_logic_rows.py); Tools/3ds/test_not_drawn_ticks.py checks
// it against fopAc_Draw.
MtxP dCamera_LogicOnlyCullView(void* i_proc);
void daBg_LogicOnlyClipper(fopAc_ac_c* i_this, mDoLib_logicClipper& i_clipper);
s32 fopAcM_cullingCheckView(fopAc_ac_c const* i_actor, MtxP i_view, mDoLib_logicClipper& i_clipper);

static void fopAc_LogicOnlyNotDrawnActor(void* i_proc, MtxP i_view, mDoLib_logicClipper& i_clipper, bool i_write) {
    base_process_class* proc = (base_process_class*)i_proc;
    if (fpcPause_IsEnable(proc, 2) || !fpcBs_Is_JustOfType(g_fpcLf_type, proc->subtype)) {
        return;
    }
    leafdraw_class* leaf = (leafdraw_class*)i_proc;
    if (((leafdraw_method_class DUSK_CONST*)proc->methods)->draw_method != (process_method_func)fpcLf_Draw ||
        leaf->leaf_methods->draw_method != (process_method_func)fopAc_Draw) {
        return;
    }
    if ((!leaf->draw_interp_frame && !dusk::game_clock::is_sim_frame()) || leaf->unk_0xBC != 0) {
        return;
    }
    fopAc_ac_c* actor = (fopAc_ac_c*)i_proc;
    if (!dComIfGp_isPauseFlag()) {
        int var_r28 = dComIfGp_event_moveApproval(actor);
        const bool drawn = (var_r28 == 2 || (!fopAcM_CheckStatus(actor, fopAc_ac_c::getStopStatus()) &&
            (!fopAcM_CheckStatus(actor, fopAcStts_CULL_e) || !fopAcM_cullingCheckView(actor, i_view, i_clipper)))) &&
            !fopAcM_CheckStatus(actor, fopAcStts_UNK_0x20000000_e | fopAcStts_NODRAW_e);
        const bool was = fopAcM_CheckCondition(actor, fopAcCnd_NODRAW_e) != 0;
        dNativeLogic::census.noDrawActors++;
        dNativeLogic::census.noDrawSet += !drawn && !was;
        dNativeLogic::census.noDrawCleared += drawn && was;
        dNativeLogic::census.noDrawStatus += fopAcM_CheckStatus(actor, fopAcStts_NODRAW_e) != 0;
        if (drawn && fopAcM_GetName(actor) == fpcNm_BG_e) {
            daBg_LogicOnlyClipper(actor, i_clipper);
        }
        if (!i_write) {
            return;
        }
        if (drawn) {
            fopAcM_OffCondition(actor, fopAcCnd_NODRAW_e);
        } else {
            fopAcM_OnCondition(actor, fopAcCnd_NODRAW_e);
        }
        fopAcM_OffStatus(actor, fopAcStts_NODRAW_e);
    }
}

void fopAc_LogicOnlyNotDrawn(int i_mode) {
    DUSK_TICK_PROFILE(not_drawn_profile, "tick.notDrawn");
    dNativeLogic::census.noDrawPasses++;
    mDoLib_logicClipper clipper = {mDoLib_clipper::mClipper};
    MtxP view = j3dSys.getViewMtx();
    for (create_tag_class* i = fopDwIt_Begin(); i != NULL; i = fopDwIt_Next(i)) {
        if (MtxP camera_view = dCamera_LogicOnlyCullView(i->mpTagData)) {
            view = camera_view;
            continue;
        }
        fopAc_LogicOnlyNotDrawnActor(i->mpTagData, view, clipper, i_mode == dNativeLogic::On);
    }
}

// features::farLogic (perf_features.hpp, features.txt logic=1): the original
// lets an actor with the NOEXEC status rest while it was not drawn (culled);
// a reviewed profile rests the same way when its own rule (in its actor
// file) says the player can neither see, reach nor hear it. Asked at each
// execute, so the switch can change between two pictures. The profiles
// reviewed later sit under logic.txt farrest (off by default, not exact,
// include/d/d_native_logic.h).
bool daMg_Fish_FarRest(fopAc_ac_c* i_actor);
bool daE_SG_FarRest(fopAc_ac_c* i_actor);
static bool fopAc_farLogicRests(fopAc_ac_c* actor) {
    const s16 name = fopAcM_GetName(actor);
    if (name == fpcNm_E_SG_e) {
        const unsigned mode = dNativeLogic::config().farRest;
        if (mode == dNativeLogic::Off) {
            return false;
        }
        const bool would = daE_SG_FarRest(actor);
        dNativeLogic::census.farRestAsked++;
        dNativeLogic::census.farRestWould += would;
        const bool rest = would && mode == dNativeLogic::On;
        dNativeLogic::census.farRestRested += rest;
        return rest;
    }
    if (!dusk::native::features::on(dusk::native::features::Id::farLogic)) {
        return false;
    }
    bool rests = false;
    switch (name) {
    case fpcNm_MG_FISH_e:
        rests = daMg_Fish_FarRest(actor);
        break;
    default:
        return false;
    }
    dNativeLogic::census.farCandidates++;
    dNativeLogic::census.farRested += rests;
    return rests;
}
#endif

static int fopAc_Execute(void* i_this) {
    fopAc_ac_c* actor = (fopAc_ac_c*)i_this;
    int ret = 1;

    #if DEBUG
    fapGm_HIO_c::startCpuTimer();

    if (l_HIO.mActorNum == fopAcM_GetName(actor) && l_HIO.mStopExecute) {
        if (l_HIO.field_0x7 != l_HIO.mStopExecute) {
            static char l_name[dStage_NAME_LENGTH];
            fopAcM_getNameString(actor, l_name);
            OSReport("<%s> の処理を停止します\n", l_name);
        }

        l_HIO.field_0x7 = l_HIO.mStopExecute;
        return 1;
    }

    l_HIO.field_0x7 = l_HIO.mStopExecute;

    JUT_ASSERT(662, !isnan(actor->current.pos.x));
    JUT_ASSERT(663, !isnan(actor->current.pos.y));
    JUT_ASSERT(664, !isnan(actor->current.pos.z));

    if (!(-1.0e32f < actor->current.pos.x && actor->current.pos.x < 1.0e32f && -1.0e32f < actor->current.pos.y && actor->current.pos.y < 1.0e32f && -1.0e32f < actor->current.pos.z && actor->current.pos.z < 1.0e32f))
    {
        static char l_name[dStage_NAME_LENGTH];
        fopAcM_getNameString(actor, l_name);
        OSReport("！！！<%s> が範囲外にいます！！！\n", l_name);
    }

    JUT_ASSERT(685, -1.0e32f < actor->current.pos.x && actor->current.pos.x < 1.0e32f && -1.0e32f < actor->current.pos.y && actor->current.pos.y < 1.0e32f && -1.0e32f < actor->current.pos.z && actor->current.pos.z < 1.0e32f);
    #endif

    if (!dComIfGp_isPauseFlag() && !dScnPly_c::isPause() && !dComIfA_PauseCheck()) {
        daSus_c::check(actor);
        actor->eventInfo.beforeProc();
        s32 move = dComIfGp_event_moveApproval(actor);
        fopAcM_OffStatus(actor, fopAcStts_UNK_0x40000000_e);

        if (!fopAcM_CheckStatus(actor, fopAcStts_UNK_0x20000000_e) &&
            (move == 2 ||
                (move != 0 && !fopAcM_CheckStatus(actor, fopAc_ac_c::getStopStatus()) &&
#if defined(DUSK_TARGET_3DS)
                (!fopAcM_CheckCondition(actor, fopAcCnd_NODRAW_e) ||
                 !(fopAcM_CheckStatus(actor, fopAcStts_NOEXEC_e) || fopAc_farLogicRests(actor))))))
#else
                (!fopAcM_CheckStatus(actor, fopAcStts_NOEXEC_e) || !fopAcM_CheckCondition(actor, fopAcCnd_NODRAW_e)))))
#endif
        {
            fopAcM_OffCondition(actor, fopAcCnd_NOEXEC_e);
            actor->old = actor->current;

            #if DEBUG
            {
            print_error_check_c error_check(actor, print_error_check_c::sEXECUTE);
            #endif

#if defined(DUSK_TARGET_3DS)
            // Census: execute time of actors that were not drawn (culled), what
            // a far-logic tier could save.
            if (dNativeLogic::g_timing && fopAcM_CheckCondition(actor, fopAcCnd_NODRAW_e)) {
                const unsigned long long start = dNativeLogic::hotClock();
                ret = fpcMtd_Execute((process_method_class DUSK_CONST*)actor->sub_method, actor);
                dNativeLogic::noteCulledExecute(fopAcM_GetProfName(actor), dNativeLogic::hotClock() - start);
            } else
#endif
            ret = fpcMtd_Execute((process_method_class DUSK_CONST*)actor->sub_method, actor);

            #if DEBUG
            }
            #endif
        } else {
            actor->eventInfo.suspendProc(actor);
            fopAcM_OnCondition(actor, fopAcCnd_NOEXEC_e);
        }

        if (fopAcM_CheckStatus(actor, fopAcStts_UNK_0x20_e) &&
            actor->home.pos.y - actor->current.pos.y > 5000.0f)
        {
            fopAcM_delete(actor);
        }

        JUT_ASSERT(750, !isnan(actor->current.pos.x));
        JUT_ASSERT(751, !isnan(actor->current.pos.y));
        JUT_ASSERT(752, !isnan(actor->current.pos.z));

        if (actor->current.pos.y < -1e31f) {
            actor->current.pos.y = -1e31f;
        }

        JUT_ASSERT(762, -1.0e32f < actor->current.pos.x && actor->current.pos.x < 1.0e32f && -1.0e32f < actor->current.pos.y && actor->current.pos.y < 1.0e32f && -1.0e32f < actor->current.pos.z && actor->current.pos.z < 1.0e32f);

        dKy_depth_dist_set(actor);
    }

    #if DEBUG
    char message[40];
    char name[dStage_NAME_LENGTH];
    fopAcM_getNameString(actor, name);
    SAFE_SPRINTF(message, "%s（計算処理）", name);
    fapGm_HIO_c::stopCpuTimer(message);
    #endif

    return ret;
}

static int fopAc_IsDelete(void* i_this) {
    fopAc_ac_c* actor = (fopAc_ac_c*)i_this;
    int ret;

    #if DEBUG
    {
    print_error_check_c error_check(actor, print_error_check_c::sIS_DELETE);
    #endif

#if defined(DUSK_TARGET_3DS)
    // A profile without actor methods never got created (fopAc_Create).
    ret = actor->sub_method != NULL ? fpcMtd_IsDelete((process_method_class*)actor->sub_method, actor) : TRUE;
#else
    ret = fpcMtd_IsDelete((process_method_class*)actor->sub_method, actor);
#endif

    #if DEBUG
    }
    #endif

    if (ret == TRUE) {
        fopDwTg_DrawQTo(&actor->draw_tag);
    }

    return ret;
}

#if defined(DUSK_TARGET_3DS)
// Colliders removed from the collision sets because their actor was deleted
// before the pass that would have consumed them (game_startup.cpp reports it).
extern "C" unsigned duskNativeStaleCollidersRemoved __attribute__((weak));
extern "C" unsigned duskNativeLogicTick __attribute__((weak));
// The collision sets hold plain pointers to the colliders the actors
// registered since the last pass (cCcS::Set). The GameCube consumes them in
// the draw phase of the same frame, before any actor can be deleted. Here an
// actor can be deleted between its last registration and the next pass: with
// several logic ticks per picture (until the scene logic ran on every tick),
// and while a scene is created or changed, when actors execute but the scene
// does not draw. The pass then called a virtual function through freed
// memory (console Alpha 7, zone 57: the memory held another object, whose
// deleting destructor handed a game-heap pointer to the C library's free).
// Removing an actor's colliders when it is deleted rules that out whatever
// the order of ticks, draws and deletions.
static void nativeRemoveColliders(fopAc_ac_c* actor) {
    const process_profile_definition* profile = (const process_profile_definition*)fpcM_GetProfile(actor);
    const u8* object = (const u8*)actor;
    const u8* objectEnd = object + (profile != NULL ? profile->process_size + profile->unk_size : sizeof(fopAc_ac_c));
    const u8* heap = NULL;
    const u8* heapEnd = NULL;
    if (actor->heap != NULL) {
        heap = (const u8*)actor->heap->getStartAddr();
        heapEnd = (const u8*)actor->heap->getEndAddr();
    }
    const unsigned removed = dComIfG_Ccsp()->RemoveActor(actor, object, objectEnd, heap, heapEnd);
    if (removed != 0 && &duskNativeStaleCollidersRemoved) {
        static unsigned events = 0;
        if (events++ < 24) {
            OSReport("Native collision sets: %u colliders of deleted actor %d (proc %d) removed at logic tick %u\n", removed,
                     int(fpcM_GetID(actor)), int(fpcM_GetName(actor)), &duskNativeLogicTick ? duskNativeLogicTick : 0u);
        }
        duskNativeStaleCollidersRemoved += removed;
    }
}
#endif

static int fopAc_Delete(void* i_this) {
    fopAc_ac_c* actor = (fopAc_ac_c*)i_this;
    int ret = FALSE;
#if defined(DUSK_TARGET_3DS)
    nativeRemoveColliders(actor);
#endif

    #if DEBUG
    {
    print_error_check_c error_check(actor, print_error_check_c::sDELETE);
    #endif

#if defined(DUSK_TARGET_3DS)
    ret = actor->sub_method != NULL ? fpcMtd_Delete((process_method_class*)actor->sub_method, actor) : TRUE;
#else
    ret = fpcMtd_Delete((process_method_class*)actor->sub_method, actor);
#endif

    #if DEBUG
    }
    #endif

    if (ret == TRUE) {
#if TARGET_PC && !defined(DUSK_TARGET_3DS)
        dusk::interp::erase_owned_samples(actor);
#endif
        fopAcTg_ActorQTo(&actor->actor_tag);
        fopDwTg_DrawQTo(&actor->draw_tag);
        fopAcM_DeleteHeap((fopAc_ac_c*) i_this);

        dDemo_actor_c* demoAc = dDemo_c::getActor(actor->demoActorID);
        if (demoAc != NULL) {
            demoAc->setActor(NULL);
        }

        mDoAud_seDeleteObject(&actor->eyePos);
        mDoAud_seDeleteObject(&actor->current.pos);

        #if DEBUG
        dComIfG_Bgsp().ChkDeleteActorRegist(actor);
        dComIfG_Ccsp()->ChkActor(actor);
        #endif
    }

    return ret;
}

// Wii: NONMATCHING, minor temp regalloc
static int fopAc_Create(void* i_this) {
    fopAc_ac_c* actor = (fopAc_ac_c*)i_this;
    int ret;

    if (fpcM_IsFirstCreating(i_this)) {
        actor_process_profile_definition* profile =
            (actor_process_profile_definition*)fpcM_GetProfile(i_this);
        actor->actor_type = fpcM_MakeOfType(&g_fopAc_type);
        actor->sub_method = (profile_method_class DUSK_CONST*)profile->sub_method;

        fopAcTg_Init(&actor->actor_tag, actor);
        fopAcTg_ToActorQ(&actor->actor_tag);
        fopDwTg_Init(&actor->draw_tag, actor);

        actor->actor_status = profile->status;
        actor->group = profile->group;
        actor->cullType = profile->cullType;

        fopAcM_prm_class* append = fopAcM_GetAppend(actor);
#if TARGET_PC
        actor->mItemGiveTag = append != NULL ? append->mItemGiveTag : 0;
        actor->mItemGiveOriginalNo = append != NULL ? append->mItemGiveOriginalNo : 0xFF;
#endif
        if (append != NULL) {
            fopAcM_SetParam(actor, append->base.parameters);
            actor->home.pos = append->base.position;
            actor->home.angle = append->base.angle;
            actor->shape_angle = append->base.angle;
            actor->parentActorID = append->parent_id;
            actor->argument = append->argument;
            actor->scale.set(append->scale.x * 0.1f, append->scale.y * 0.1f,
                              append->scale.z * 0.1f);
            actor->setID = append->base.setID;
            actor->home.roomNo = append->room_no;
        }

        actor->old = actor->home;
        actor->current = actor->home;
        actor->eyePos = actor->home.pos;
        actor->maxFallSpeed = -100.0f;
        actor->attention_info.distances[fopAc_attn_LOCK_e] = 1;
        actor->attention_info.distances[fopAc_attn_TALK_e] = 2;
        actor->attention_info.distances[fopAc_attn_BATTLE_e] = 3;
        actor->attention_info.distances[fopAc_attn_SPEAK_e] = 5;
        actor->attention_info.distances[fopAc_attn_CARRY_e] = 6;
        actor->attention_info.distances[fopAc_attn_ETC_e] = 14;
        actor->attention_info.distances[fopAc_attn_DOOR_e] = 15;
        actor->attention_info.distances[fopAc_attn_JUEL_e] = 15;
        actor->attention_info.distances[fopAc_attn_CHECK_e] = 51;

        #if !PLATFORM_GCN
        actor->attention_info.distances[fopAc_attn_UNK_3] = 79;
        actor->attention_info.distances[fopAc_attn_UNK_4] = 2;
        actor->attention_info.distances[fopAc_attn_UNK_5] = 3;
        actor->attention_info.distances[fopAc_attn_UNK_10] = 2;
        #endif

        actor->attention_info.position = actor->home.pos;
        actor->attention_info.field_0xa = 30;
        dKy_tevstr_init(&actor->tevStr, actor->home.roomNo, -1);

        dStage_FileList_dt_c* sp14 = NULL;
        camera_process_class* sp10 = dComIfGp_getCamera(0);

        if (dComIfGp_roomControl_getStayNo() >= 0) {
            sp14 = dComIfGp_roomControl_getStatusRoomDt(dComIfGp_roomControl_getStayNo())->getFileListInfo();
        }

        dStage_FileList_dt_c* filelist = NULL;
        if (actor->home.roomNo >= 0) {
            filelist =
                dComIfGp_roomControl_getStatusRoomDt(actor->home.roomNo)->getFileListInfo();
        }

        if (filelist != NULL) {
            u8 sw;
            if (!dStage_FileList_dt_GetEnemyAppear1Flag(filelist)) {
                sw = dStage_FileList_dt_GetBitSw(filelist);
                if (sw != 0xFF && dComIfGs_isSwitch(sw, actor->home.roomNo) &&
                    profile->group == fopAc_ENEMY_e)
                {
                    OS_WARNING("f_op_actor.cpp マップツール設定により敵グループは削除されました！\n");
                    return cPhs_ERROR_e;
                }
            } else {
                sw = dStage_FileList_dt_GetBitSw(filelist);
                if (sw != 0xFF && !dComIfGs_isSwitch(sw, actor->home.roomNo) &&
                    profile->group == fopAc_ENEMY_e)
                {
                    OS_WARNING("f_op_actor.cpp マップツール設定により敵グループは削除されました！\n");
                    return cPhs_ERROR_e;
                }
            }
        }
    }

#if defined(DUSK_TARGET_3DS)
    // Stub profiles of the release game (NPC_KDK, NPC_HENNA0, PATH_LINE, and
    // Obj_DamCps outside debug builds) carry no actor methods. A room that
    // places one made fpcMtd_Create read the table at address 0 (console
    // Alpha 10, entering R_SP107 room 3). The actor is not created, as when
    // the map tool removes an enemy group above.
    if (actor->sub_method == NULL) {
        static unsigned reported = 0;
        if (reported++ < 16) {
            OSReport("Native actor without methods not created: proc %d room %d\n", int(fpcM_GetName(actor)),
                     int(actor->home.roomNo));
        }
        return cPhs_ERROR_e;
    }
#endif

    #if DEBUG
    {
    print_error_check_c error_check(actor, print_error_check_c::sCREATE);
    #endif

    ret = fpcMtd_Create((process_method_class*)actor->sub_method, actor);

    #if DEBUG
    }

    fopAcM_assert(1113, actor, fopAcM_CheckCondition(actor, fopAcCnd_INIT_e), "fopAcM_ct No Call !!");
    #endif

    if (ret == cPhs_COMPLEATE_e) {
        fopDwTg_ToDrawQ(&actor->draw_tag, fpcM_DrawPriority(actor));
    } else if (ret == cPhs_ERROR_e) {
        fopAcM_OnCondition(actor, 0x10);
    }

    #if DEBUG
    if (l_HIO.mId < 0) {
        l_HIO.mId = mDoHIO_CREATE_CHILD("処理速度チェック用", &l_HIO);
    }
    #endif

    return ret;
}

BOOL fopEn_enemy_c::initBallModel() {
    mBallModel = mDoExt_J3DModel__create((J3DModelData*)dComIfG_getObjectRes("Alink", daAlink_c::getBallModelIdx()), 0x80000, 0x11000284);

    if (!mBallModel) {
        return false;
    } else {
        mBallModel->setBaseScale(cXyz::Zero);

        mBtk = (J3DAnmTextureSRTKey*)dComIfG_getObjectRes("Alink", daAlink_c::getBallBtkIdx());
        mBtk->searchUpdateMaterialID(mBallModel->getModelData());

        mBrk = (J3DAnmTevRegKey*)dComIfG_getObjectRes("Alink", daAlink_c::getBallBrkIdx());
        mBrk->searchUpdateMaterialID(mBallModel->getModelData());
    }

    return true;
}

bool fopEn_enemy_c::checkBallModelDraw() {
    return (mFlags & fopEn_flag_Down) && !(mFlags & (fopEn_flag_WolfDownPullEnd | fopEn_flag_WolfDownPull | fopEn_flag_CutDownHit));
}

void fopEn_enemy_c::setBallModelEffect(dKy_tevstr_c* i_tevstr) {
    if (mBallModel) {
        mAnmFrame += 1.0f;

        if (mAnmFrame >= mBtk->getFrameMax()) {
            mAnmFrame -= mBtk->getFrameMax();
        }

        if (checkBallModelDraw()) {
            Vec* base_scale = mBallModel->getBaseScale();
            cLib_chaseF(&base_scale->x, 1.0f, 0.1f);
            base_scale->y = base_scale->z = base_scale->x;

            mEffectID1 = dComIfGp_particle_set(mEffectID1, dPa_RM(ID_ZI_S_ID_SETA_A), &mDownPos, i_tevstr);
            mEffectID2 = dComIfGp_particle_set(mEffectID2, dPa_RM(ID_ZI_S_ID_SETA_B), &mDownPos, i_tevstr);
        }
    }
}

void fopEn_enemy_c::drawBallModel(dKy_tevstr_c* i_tevstr) {
    f32 scale_target;

    if (mBallModel) {
        Vec* base_scale = mBallModel->getBaseScale();

        if (checkBallModelDraw()) {
            scale_target = 1.0f;
        } else {
            scale_target = 0.0f;
        }

        cLib_chaseF(&base_scale->x, scale_target, 0.05f);

        base_scale->y = base_scale->x;
        base_scale->z = base_scale->x;

        mBallModel->setBaseScale(*base_scale);

        if (base_scale->x > 0.01f) {
            mDoMtx_trans(mBallModel->getBaseTRMtx(), mDownPos.x, mDownPos.y, mDownPos.z);
            g_env_light.setLightTevColorType_MAJI(mBallModel, i_tevstr);

            mBtk->setFrame(mAnmFrame);
            mBallModel->getModelData()->entryTexMtxAnimator(mBtk);

            mBrk->setFrame(mAnmFrame);
            mBallModel->getModelData()->entryTevRegAnimator(mBrk);

            mDoExt_modelUpdateDL(mBallModel);
        }
    }
}

#if PLATFORM_WII || VERSION == VERSION_SHIELD
u8 fopAcM::HeapAdjustEntry;
u8 fopAcM::HeapAdjustUnk;
#endif

DUSK_GAME_DATA actor_method_class g_fopAc_Method = {
    (process_method_func)fopAc_Create,  (process_method_func)fopAc_Delete,
    (process_method_func)fopAc_Execute, (process_method_func)fopAc_IsDelete,
    (process_method_func)fopAc_Draw,
};

class JAUSectionHeap;
template<>
JAUSectionHeap* JASGlobalInstance<JAUSectionHeap>::sInstance;
