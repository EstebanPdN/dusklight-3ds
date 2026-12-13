//
// Translation Unit: msg/scrn/d_msg_scrn_talk
//

#include "d/dolzel.h" // IWYU pragma: keep
#include "helpers/platform_features.h"
#if defined(DUSK_TARGET_3DS)
#include "../../platforms/3ds/runtime/perf_features.hpp"
#endif

#include "d/d_msg_scrn_talk.h"
#include "d/d_msg_scrn_light.h"
#include "d/d_msg_scrn_arrow.h"
#include "d/d_msg_scrn_3select.h"
#include "d/d_msg_object.h"
#include "d/d_msg_class.h"
#include "d/d_meter2.h"
#include "d/d_meter2_draw.h"
#include "d/d_meter2_info.h"
#include "d/d_pane_class.h"
#include "m_Do/m_Do_lib.h"
#include "JSystem/JKernel/JKRExpHeap.h"
#include "JSystem/J2DGraph/J2DGrafContext.h"
#include "JSystem/J2DGraph/J2DScreen.h"
#include <cstring>

#if TARGET_PC
#include "dusk/version.hpp"
#endif
#if TARGET_PC && !defined(DUSK_TARGET_3DS)
#include "dusk/interp/user_interface.h"
#include "dusk/settings.h"
#endif

#if TARGET_PC
#define STR_BUF_LEN 528
#elif VERSION == VERSION_GCN_JPN
#define STR_BUF_LEN 528
#else
#define STR_BUF_LEN 512
#endif

#if defined(DUSK_TARGET_3DS)
#include "dusk/game_clock.h"
// P56 (d_meter2_draw.cpp sHudReplayStep): the spirit's letters (fuki kind 8)
// count their halo delay (field_0x35c) down once per drawn pass with the
// original --. The pass is drawn in the HUD pass while paused, so the periodic
// HUD tape moved it one step in one picture of four; it is now stepped in
// every picture the tape is replayed in (hudReplayStep). A halo whose delay
// ended in a replayed picture is drawn by the next drawn pass with the frames
// of the pictures it was on (sHudHaloFrames), not with the whole P37 catch-up.
static dMsgScrnTalk_c* sHudTalkScreen;
static f32 sHudHaloFrames[150];
bool dMeter2Draw_hudStepOnly();
void dMeter2Draw_setHudStepOnly(bool);
// m_Do_graphic.cpp, for each entry of the replayed pass's list.
void dMsgScrnTalk_hudReplayStep(const void* i_entry) {
    if (sHudTalkScreen != NULL && static_cast<const void*>(sHudTalkScreen) == i_entry) {
        sHudTalkScreen->hudReplayStep();
    }
}
// P60 (d_meter2_draw.cpp dMeter2Draw_hudTickStep): the paint that last drew
// the window; a tick that skips its paint steps the window that paint drew.
// A new window is not stepped before its first paint.
static u32 sHudTalkPaint;
u32 dMeter2Draw_hudPaint();
// m_Do_graphic.cpp, for each entry of the HUD pass, drawn or replayed (drawSelf marks a window of the 2D list).
void dMsgScrnTalk_hudPaintMark(const void* i_entry) {
    if (sHudTalkScreen != NULL && static_cast<const void*>(sHudTalkScreen) == i_entry) {
        sHudTalkPaint = dMeter2Draw_hudPaint();
    }
}
void dMsgScrnTalk_hudTickStep() {
    if (sHudTalkScreen != NULL && sHudTalkPaint == dMeter2Draw_hudPaint()) {
        sHudTalkScreen->hudReplayStep();
    }
}
#endif

dMsgScrnTalk_c::dMsgScrnTalk_c(u8 param_1, u8 param_2, JKRExpHeap* param_3) {
    if (param_3 != NULL) {
        field_0xe4 = param_3;
    } else {
        field_0xe4 = dComIfGp_getSubHeap2D(7);
    }
    init();
    mpScreen = JKR_NEW J2DScreen();
    JUT_ASSERT(70, mpScreen != NULL);
    bool fg = mpScreen->setPriority("zelda_message_window_new.blo", 0x20000,
                                    dComIfGp_getMsgArchive(1));
    JUT_ASSERT(77, fg != false);
    dPaneClass_showNullPane(mpScreen);
    mpTxScreen = JKR_NEW J2DScreen();
    JUT_ASSERT(81, mpTxScreen != NULL);
    if (dMsgObject_getMsgObjectClass()->getFukiKind() == 8) {
        fg = mpTxScreen->setPriority("zelda_message_window_text_seirei.blo", 0x20000,
                                     dComIfGp_getMsgCommonArchive());
    } else {
        fg = mpTxScreen->setPriority("zelda_message_window_text.blo", 0x20000,
                                     dComIfGp_getMsgCommonArchive());
    }
    JUT_ASSERT(90, fg != false);
    dPaneClass_showNullPane(mpTxScreen);
    mpArrow_c = JKR_NEW dMsgScrnArrow_c();
    JUT_ASSERT(95, mpArrow_c != NULL);
    if (dComIfGp_isHeapLockFlag() != 3) {
        mpSelect_c = JKR_NEW dMsgScrn3Select_c();
        JUT_ASSERT(100, mpSelect_c != NULL);
    } else {
        mpSelect_c = NULL;
    }
    u8 uVar22;
    switch(dMsgObject_getMsgObjectClass()->getFukiKind()) {
    case 8:
        uVar22 = 2;
        break;
    case 13:
        uVar22 = 1;
        break;
    case 14:
        uVar22 = 4;
        break;
    default:
        uVar22 = 0;
        break;
    }

    mpLight_c = JKR_NEW dMsgScrnLight_c(uVar22, param_2);
    JUT_ASSERT(123, mpLight_c != NULL);
    void* mpBuf = field_0xe4->alloc(0x106a, 0x20);
    JUT_ASSERT(126, mpBuf != NULL);
    memset(mpBuf, 0, 0x106a);
    mCharInfoPtr = (CharInfo_c*)mpBuf;
    for (int i = 0; i < 150; i++) {
        field_0xf8[i] = 18.0f - g_MsgObject_HIO_c.mPikariScale;
        field_0x35c[i] = g_MsgObject_HIO_c.mPikariHaloDelay_spirit;
    }
#if defined(DUSK_TARGET_3DS)
    sHudTalkScreen = this;
    sHudTalkPaint = 0;
    for (int i = 0; i < 150; i++) {
        sHudHaloFrames[i] = 0.0f;
    }
#endif
    field_0xe8 = mpScreen->search(MULTI_CHAR('n_all'))->getBounds().i.x;
    field_0xec = mpScreen->search(MULTI_CHAR('n_all'))->getBounds().i.y;
    field_0xf0 = 0.0f;
    for (int i = 0; i < 3; i++) {
        field_0x350[i] = g_MsgObject_HIO_c.mBoxPos[i][0];
    }

    mpScreen->search(MULTI_CHAR('mg_null'))->move(
        mpScreen->search(MULTI_CHAR('mg_null'))->getBounds().i.x + g_MsgObject_HIO_c.mTextPosX, 
        mpScreen->search(MULTI_CHAR('mg_null'))->getBounds().i.y + g_MsgObject_HIO_c.mTextPosY);
    mpArw_c = JKR_NEW CPaneMgr(mpScreen, MULTI_CHAR('set_ya_n'), 0, NULL);
    JUT_ASSERT(147, mpArw_c != NULL);
    mpMg_c[0] = JKR_NEW CPaneMgr(mpScreen, MULTI_CHAR('mg_null'), 0, NULL);
    JUT_ASSERT(150, mpMg_c[0] != NULL);
    mpMg_c[1] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_null'), 0, NULL);
    JUT_ASSERT(153, mpMg_c[1] != NULL);
    OSInitFastCast();

#if TARGET_PC
   if (dusk::version::isRegionJpn())
       field_0xf4 = 0.0f;
   else
       field_0xf4 = -10.0f;
#elif VERSION == VERSION_GCN_JPN
    field_0xf4 = 0.0f;
#else
    field_0xf4 = -10.0f;
#endif
    fukiPosCalc(param_1);
    mpPmP_c = JKR_NEW CPaneMgr(mpScreen, MULTI_CHAR('n_all'), 3, NULL);
    JUT_ASSERT(176, mpPmP_c != NULL);
    mpPmP_c->scale(g_MsgObject_HIO_c.mBoxTalkScaleX, g_MsgObject_HIO_c.mBoxTalkScaleY);

#if TARGET_PC
   if (dusk::version::isRegionJpn()) {
       if (dComIfGs_getOptRuby() == 0) {
           mpTm_c[0] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3flin'), 0, NULL);
           mpTm_c[1] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3f_s'), 0, NULL);

           mpTmr_c[0] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3f'), 0, NULL);
           if (dMsgObject_getMsgObjectClass()->getFukiKind() == 8) {
               mpTm_c[2] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3f_s1'), 0, NULL);
               mpTm_c[3] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3f_s2'), 0, NULL);
               mpTm_c[4] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3f_s3'), 0, NULL);
               mpTm_c[5] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3f_s4'), 0, NULL);
               mpTmr_c[1] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3f_s1'), 0, NULL);
               mpTmr_c[2] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3f_s2'), 0, NULL);
           } else {
               mpTmr_c[1] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3f_s'), 0, NULL);
           }

           mpTxScreen->search(MULTI_CHAR('n_3line'))->hide();
           mpTxScreen->search(MULTI_CHAR('n_3fline'))->show();
           mpTxScreen->search(MULTI_CHAR('n_e4line'))->hide();
       } else {
           mpTm_c[0] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3line'), 0, NULL);
           mpTm_c[1] = JKR_NEW CPaneMgr(mpTxScreen, 't3_s', 0, NULL);

           if (dMsgObject_getMsgObjectClass()->getFukiKind() == 8) {
               mpTm_c[2] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3_s1'), 0, NULL);
               JUT_ASSERT(189, mpTm_c[2] != NULL);
               mpTm_c[3] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3_s2'), 0, NULL);
               JUT_ASSERT(191, mpTm_c[3] != NULL);
               mpTm_c[4] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3_s3'), 0, NULL);
               JUT_ASSERT(193, mpTm_c[4] != NULL);
               mpTm_c[5] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3_s4'), 0, NULL);
               JUT_ASSERT(193, mpTm_c[5] != NULL);
           }

           mpTxScreen->search(MULTI_CHAR('n_3line'))->show();
           mpTxScreen->search(MULTI_CHAR('n_3fline'))->hide();
           mpTxScreen->search(MULTI_CHAR('n_e4line'))->hide();
       }
   } else {
       mpTm_c[0] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_e4lin'), 0, NULL);
       JUT_ASSERT(182, mpTm_c[0] != NULL);
       mpTm_c[1] = JKR_NEW CPaneMgr(mpTxScreen, 't4_s', 0, NULL);
       JUT_ASSERT(185, mpTm_c[1] != NULL);

       if (dMsgObject_getMsgObjectClass()->getFukiKind() == 8) {
           mpTm_c[2] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t4_s1'), 0, NULL);
           JUT_ASSERT(189, mpTm_c[2] != NULL);
           mpTm_c[3] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t4_s2'), 0, NULL);
           JUT_ASSERT(191, mpTm_c[3] != NULL);
           mpTm_c[4] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t4_s3'), 0, NULL);
           JUT_ASSERT(193, mpTm_c[4] != NULL);
           mpTm_c[5] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t4_s4'), 0, NULL);
           JUT_ASSERT(193, mpTm_c[5] != NULL);
       }

       mpTxScreen->search(MULTI_CHAR('n_3line'))->hide();
       mpTxScreen->search(MULTI_CHAR('n_3fline'))->hide();
       mpTxScreen->search(MULTI_CHAR('n_e4line'))->show();
   }
#elif VERSION == VERSION_GCN_JPN
    if (dComIfGs_getOptRuby() == 0) {
        mpTm_c[0] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3flin'), 0, NULL);
        mpTm_c[1] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3f_s'), 0, NULL);

        mpTmr_c[0] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3f'), 0, NULL);
        if (dMsgObject_getMsgObjectClass()->getFukiKind() == 8) {
            mpTm_c[2] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3f_s1'), 0, NULL);
            mpTm_c[3] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3f_s2'), 0, NULL);
            mpTm_c[4] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3f_s3'), 0, NULL);
            mpTm_c[5] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3f_s4'), 0, NULL);
            mpTmr_c[1] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3f_s1'), 0, NULL);
            mpTmr_c[2] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3f_s2'), 0, NULL);
        } else {
            mpTmr_c[1] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3f_s'), 0, NULL);
        }

        mpTxScreen->search(MULTI_CHAR('n_3line'))->hide();
        mpTxScreen->search(MULTI_CHAR('n_3fline'))->show();
        mpTxScreen->search(MULTI_CHAR('n_e4line'))->hide();
    } else {
        mpTm_c[0] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_3line'), 0, NULL);
        mpTm_c[1] = JKR_NEW CPaneMgr(mpTxScreen, 't3_s', 0, NULL);

        if (dMsgObject_getMsgObjectClass()->getFukiKind() == 8) {
            mpTm_c[2] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3_s1'), 0, NULL);
            JUT_ASSERT(189, mpTm_c[2] != NULL);
            mpTm_c[3] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3_s2'), 0, NULL);
            JUT_ASSERT(191, mpTm_c[3] != NULL);
            mpTm_c[4] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3_s3'), 0, NULL);
            JUT_ASSERT(193, mpTm_c[4] != NULL);
            mpTm_c[5] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t3_s4'), 0, NULL);
            JUT_ASSERT(193, mpTm_c[5] != NULL);
        }

        mpTxScreen->search(MULTI_CHAR('n_3line'))->show();
        mpTxScreen->search(MULTI_CHAR('n_3fline'))->hide();
        mpTxScreen->search(MULTI_CHAR('n_e4line'))->hide();
    }
#else
    mpTm_c[0] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('mg_e4lin'), 0, NULL);
    JUT_ASSERT(182, mpTm_c[0] != NULL);
    mpTm_c[1] = JKR_NEW CPaneMgr(mpTxScreen, 't4_s', 0, NULL);
    JUT_ASSERT(185, mpTm_c[1] != NULL);

    if (dMsgObject_getMsgObjectClass()->getFukiKind() == 8) {
        mpTm_c[2] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t4_s1'), 0, NULL);
        JUT_ASSERT(189, mpTm_c[2] != NULL);
        mpTm_c[3] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t4_s2'), 0, NULL);
        JUT_ASSERT(191, mpTm_c[3] != NULL);
        mpTm_c[4] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t4_s3'), 0, NULL);
        JUT_ASSERT(193, mpTm_c[4] != NULL);
        mpTm_c[5] = JKR_NEW CPaneMgr(mpTxScreen, MULTI_CHAR('t4_s4'), 0, NULL);
        JUT_ASSERT(193, mpTm_c[5] != NULL);
    }

    mpTxScreen->search(MULTI_CHAR('n_3line'))->hide();
    mpTxScreen->search(MULTI_CHAR('n_3fline'))->hide();
    mpTxScreen->search(MULTI_CHAR('n_e4line'))->show();
#endif
    for (int i = 0; i < 6; i++) {
        if (mpTm_c[i] != NULL) {
            ((J2DTextBox*)mpTm_c[i]->getPanePtr())->setFont(mDoExt_getMesgFont());
            ((J2DTextBox*)mpTm_c[i]->getPanePtr())->setString(STR_BUF_LEN, "");
        }
        if (mpTmr_c[i] != NULL) {
            ((J2DTextBox*)mpTmr_c[i]->getPanePtr())->setFont(mDoExt_getMesgFont());
            ((J2DTextBox*)mpTmr_c[i]->getPanePtr())->setString(STR_BUF_LEN, "");
        }
    }
    if (dMsgObject_getMsgObjectClass()->getFukiKind() != 8) {
        for (int i = 0; i < 2; i++) {
            if (mpTm_c[i] != NULL) {
                mpTm_c[i]->setBlackWhite(g_MsgObject_HIO_c.mBoxStartBlack[i][0],
                                         g_MsgObject_HIO_c.mBoxStartWhite[i][0]);
            }
            if (mpTmr_c[i] != 0) {
                mpTmr_c[i]->setBlackWhite(g_MsgObject_HIO_c.mBoxStartBlack[i][0],
                                          g_MsgObject_HIO_c.mBoxStartWhite[i][0]);
            }
        }
    }
    ((J2DTextBox*)mpTm_c[0]->getPanePtr())->getFontSize(mFontSize);
    mTBoxWidth = mpTm_c[0]->getSizeX();
    mTBoxHeight = mpTm_c[0]->getSizeY();
    mLineSpace = ((J2DTextBox*)mpTm_c[0]->getPanePtr())->getLineSpace();
    mCharSpace = ((J2DTextBox*)mpTm_c[0]->getPanePtr())->getCharSpace();
    for (int i = 0; i < 6; i++) {
        if (mpTm_c[i] != NULL) {
            ((J2DTextBox*)mpTm_c[i]->getPanePtr())->setLineSpace(mLineSpace);
            mpTm_c[i]->resize(1.2f * mpTm_c[i]->getSizeX(), mpTm_c[i]->getSizeY());
        }
    }
    mTextBoxPosX = mpTm_c[0]->getGlobalPosX();
    mTextBoxPosY = mpTm_c[0]->getGlobalPosY();
    for (int i = 0; i < 6; i++) {
        if (mpTmr_c[i] != NULL) {
            ((J2DTextBox*)mpTmr_c[i]->getPanePtr())->setLineSpace(mLineSpace);
            if (i == 0) {
                J2DTextBox::TFontSize fontSize;
                ((J2DTextBox*)mpTmr_c[0]->getPanePtr())->getFontSize(fontSize);
                mRubySize = fontSize.mSizeX;
                mRubyCharSpace = ((J2DTextBox*)mpTmr_c[0]->getPanePtr())->getCharSpace();
            }
            mpTmr_c[i]->resize(1.2f * mpTmr_c[i]->getSizeX(), mpTmr_c[i]->getSizeY());
        }
    }
    if (mpSelect_c != NULL) {
        mSelTBoxWidth = mpSelect_c->getTextBoxWidth();
        mSelFontSize = mpSelect_c->getFontSize();
        mSelRubySize = mpSelect_c->getRubyFontSize();
        mSelCharSpace = mpSelect_c->getCharSpace();
        mSelRubyCharSpace = mpSelect_c->getRubyCharSpace();
        for (int i = 0; i < 3; i++) {
            mSelTextBoxPosX[i] = mpSelect_c->getTextBoxGlobalPosX(i);
            mSelTextBoxPosY[i] = mpSelect_c->getTextBoxGlobalPosY(i);
        }
    } else {
        mSelTBoxWidth = 0.0f;
        mSelFontSize = 0.0f;
        mSelRubySize = 0.0f;
        mSelCharSpace = 0.0f;
        mSelRubyCharSpace = 0.0f;
        for (int i = 0; i < 3; i++) {
            mSelTextBoxPosX[i] = 0.0f;
            mSelTextBoxPosY[i] = 0.0f;
        }
    }
}

dMsgScrnTalk_c::~dMsgScrnTalk_c() {
#if defined(DUSK_TARGET_3DS)
    if (sHudTalkScreen == this) {
        sHudTalkScreen = NULL;
    }
#endif
    JKR_DELETE(mpScreen);
    mpScreen = NULL;
    JKR_DELETE(mpTxScreen);
    mpTxScreen = NULL;
    JKR_DELETE(mpArrow_c);
    mpArrow_c = NULL;
    if (mpSelect_c != NULL) {
        JKR_DELETE(mpSelect_c);
        mpSelect_c = NULL;
    }
    JKR_DELETE(mpLight_c);
    mpLight_c = NULL;
    if (mCharInfoPtr != NULL) {
        field_0xe4->free(mCharInfoPtr);
        mCharInfoPtr = NULL;
    }
    JKR_DELETE(mpArw_c);
    mpArw_c = NULL;
    for (int i = 0; i < 2; i++) {
        JKR_DELETE(mpMg_c[i]);
        mpMg_c[i] = NULL;
    }
    JKR_DELETE(mpPmP_c);
    mpPmP_c = NULL;
    for (int i = 0; i < 6; i++) {
        if (mpTm_c[i] != NULL) {
            JKR_DELETE(mpTm_c[i]);
            mpTm_c[i] = NULL;
        }
        if (mpTmr_c[i] != NULL) {
            JKR_DELETE(mpTmr_c[i]);
            mpTmr_c[i] = NULL;
        }
    }
    dComIfGp_getMsgArchive(0)->removeResourceAll();
    dComIfGp_getMsgArchive(1)->removeResourceAll();
    dComIfGp_getMsgCommonArchive()->removeResourceAll();
}

void dMsgScrnTalk_c::exec() {
    if (isTalkNow()) {
        fukiAlpha(1.0f);
    }

    mpPmP_c->scale(g_MsgObject_HIO_c.mBoxTalkScaleX, g_MsgObject_HIO_c.mBoxTalkScaleY);
    for (int i = 0; i < 2; i++) {
        if (mpTm_c[i] != NULL) {
            mpTm_c[i]->setBlackWhite(g_MsgObject_HIO_c.mBoxStartBlack[i][0],
                                     g_MsgObject_HIO_c.mBoxStartWhite[i][0]);
        }
        if (mpTmr_c[i] != 0) {
            mpTmr_c[i]->setBlackWhite(g_MsgObject_HIO_c.mBoxStartBlack[i][0],
                                      g_MsgObject_HIO_c.mBoxStartWhite[i][0]);
        }
    }
}

#if TARGET_PC && !defined(DUSK_TARGET_3DS)
void dMsgScrnTalk_c::presentAnims() {
    dMsgScrnBase_c::presentAnims();
    if (mpSelect_c != NULL) {
        mpSelect_c->presentAnims();
    }
}
#endif

void dMsgScrnTalk_c::drawSelf() {
#if TARGET_PC && !defined(DUSK_TARGET_3DS)
    if (dusk::getSettings().game.recordingMode) {
        return;
    }
#endif
#if defined(DUSK_TARGET_3DS)
    // P60: this paint drew the window, so its skipped ticks step it (dMsgScrnTalk_hudTickStep).
    if (this == sHudTalkScreen) {
        sHudTalkPaint = dMeter2Draw_hudPaint();
    }
#endif
    J2DGrafContext* grafContext[1];
    grafContext[0] = dComIfGp_getCurrentGrafPort();
    grafContext[0]->setup2D();
    s16* pLen = (s16*)(mCharInfoPtr + 150);
    if (*pLen > 0) {
        f32 dVar10 = mpTm_c[0]->getAlphaRate();
#if defined(DUSK_TARGET_3DS)
        using GlyphPass = dMsgScrnLight_c::GlyphPass;
        const bool groupHalos = mpLight_c->canGroupGlyphs();
#endif
        for (int i = 0; i < *pLen; i++) {
            if (dMsgObject_getMsgObjectClass()->getFukiKind() == 8) {
#if defined(DUSK_TARGET_3DS)
                // P56: stepped in every replayed picture (hudReplayStep): the
                // sparkle advances by this picture only, not the P37 catch-up.
                dusk::game_clock::PresentationFramesScope pictureOnly(dusk::game_clock::picture_frames());
#endif
                spiritLetter(i, dVar10);
            } else {
#if defined(DUSK_TARGET_3DS)
                GlyphPass pass = GlyphPass::standalone;
                if (groupHalos) {
                    // glowLineEnd: the last letter as the original draws it
                    // (setup2D, then the whole screen), whatever came before.
                    pass = i + 1 != *pLen ? GlyphPass::continueRun
                         : dusk::native::features::on(dusk::native::features::Id::glowLineEnd) ? GlyphPass::standalone
                                                                                               : GlyphPass::finishRun;
                }
                mpLight_c->drawGlyph(
                    &mCharInfoPtr[i].field_0x14, mCharInfoPtr[i].field_0x00, mCharInfoPtr[i].field_0x04,
                    mCharInfoPtr[i].field_0x08, mCharInfoPtr[i].field_0x0c,
                    dVar10 * g_MsgObject_HIO_c.mBoxTalkHaloAlpha, mCharInfoPtr[i].mColorNo, pass);
#else
                mpLight_c->draw(
                    &mCharInfoPtr[i].field_0x14, mCharInfoPtr[i].field_0x00, mCharInfoPtr[i].field_0x04,
                    mCharInfoPtr[i].field_0x08, mCharInfoPtr[i].field_0x0c,
                    dVar10 * g_MsgObject_HIO_c.mBoxTalkHaloAlpha, mCharInfoPtr[i].mColorNo);
#endif
            }
        }
    } else {
        if (dMsgObject_getMsgObjectClass()->getFukiKind() == 8) {
            resetSpiritLetters();
        }
    }
    drawOutFont(0.0f, 0.0f, 1.0f);
    mpTxScreen->draw(0.0f, 0.0f, grafContext[0]);
    if (mpSelect_c != NULL) {
        mpSelect_c->draw(0.0f, 0.0f);
    }
    mpArrow_c->draw();
}

// The spirit's letter i (fuki kind 8) in one picture: its sparkle, then its
// halo after its delay. Moved out of drawSelf (P56: hudReplayStep runs it too).
void dMsgScrnTalk_c::spiritLetter(int i, f32 i_alpha) {
    if (field_0xf8[i] >= 0.0f) {
        f32 fVar1;
        if (mCharInfoPtr[i].field_0x19 == 0) {
            fVar1 = 0.8f;
        } else {
            fVar1 = g_MsgObject_HIO_c.mPikariScale;
        }
        dMeter2Info_getMeterClass()->getMeterDrawPtr()->drawPikari(
            mCharInfoPtr[i].field_0x00, mCharInfoPtr[i].field_0x04, &field_0xf8[i], fVar1,
            g_MsgObject_HIO_c.mPikariMoyaR1, g_MsgObject_HIO_c.mPikariMoyaR0,
            g_MsgObject_HIO_c.mPikariMoyabsR1, g_MsgObject_HIO_c.mPikariMoyabsR0,
            g_MsgObject_HIO_c.mPikariAnmSpeed, 4);
        if (field_0xf8[i] == 0.0f) {
            field_0xf8[i] = -1.0f;
        }
    }
    if (field_0x35c[i] > 0) {
        DUSK_DESKTOP_ORIGINAL(dusk::vdt::advance_toward_frame(field_0x35c[i], 0.0f, 1.0f), field_0x35c[i]--);
    } else {
#if defined(DUSK_TARGET_3DS)
        if (dMeter2Draw_hudStepOnly()) {
            sHudHaloFrames[i] += dusk::game_clock::picture_frames();
            return;
        }
        dusk::game_clock::PresentationFramesScope haloFrames(sHudHaloFrames[i] + dusk::game_clock::picture_frames());
        sHudHaloFrames[i] = 0.0f;
#endif
        mpLight_c->draw(
            &mCharInfoPtr[i].field_0x14, mCharInfoPtr[i].field_0x00, mCharInfoPtr[i].field_0x04,
            mCharInfoPtr[i].field_0x08, mCharInfoPtr[i].field_0x0c,
            i_alpha * g_MsgObject_HIO_c.mBoxTalkHaloAlpha, mCharInfoPtr[i].mColorNo);
    }
}

// (The halo frames are not reset: a halo's owed frames stay for its next draw.)
void dMsgScrnTalk_c::resetSpiritLetters() {
    for (int i = 0; i < 150; i++) {
        field_0xf8[i] = 18.0f - g_MsgObject_HIO_c.mPikariScale;
        field_0x35c[i] = g_MsgObject_HIO_c.mPikariHaloDelay_spirit;
    }
}

#if defined(DUSK_TARGET_3DS)
// P56: one picture of drawSelf's spirit letters for a picture whose pass the
// HUD tape replays (d_meter2_draw.cpp sHudReplayStep: nothing drawn).
void dMsgScrnTalk_c::hudReplayStep() {
    if (dMsgObject_getMsgObjectClass()->getFukiKind() != 8) {
        return;
    }
    s16* pLen = (s16*)(mCharInfoPtr + 150);
    if (*pLen > 0) {
        dMeter2Draw_setHudStepOnly(true);
        for (int i = 0; i < *pLen; i++) {
            spiritLetter(i, 0.0f);
        }
        dMeter2Draw_setHudStepOnly(false);
    } else {
        resetSpiritLetters();
    }
}
#endif

void dMsgScrnTalk_c::arwAnimeInit() {
    mpArrow_c->arwAnimeInit();
}

void dMsgScrnTalk_c::arwAnimeMove() {
    mpArrow_c->arwAnimeMove();
}

void dMsgScrnTalk_c::dotAnimeInit() {
    mpArrow_c->dotAnimeInit();
}

void dMsgScrnTalk_c::dotAnimeMove() {
    mpArrow_c->dotAnimeMove();
}

void dMsgScrnTalk_c::setSelectString(char DUSK_CONST* param_0, char DUSK_CONST* param_1, char DUSK_CONST* param_2) {
    if (mpSelect_c != NULL) {
        mpSelect_c->setString(param_0, param_1, param_2);
    }
}

void dMsgScrnTalk_c::setSelectRubyString(char DUSK_CONST* param_0, char DUSK_CONST* param_1, char DUSK_CONST* param_2) {
    if (mpSelect_c != NULL) {
        mpSelect_c->setRubyString(param_0, param_1, param_2);
    }
}

bool dMsgScrnTalk_c::isSelect() {
    if (mpSelect_c != NULL) {
        return mpSelect_c->isSelect();
    }
    return false;
}

void dMsgScrnTalk_c::selectAnimeInit(u8 param_0, u8 param_1, f32 param_2, u8 param_3) {
    if (mpSelect_c != NULL) {
        mpSelect_c->selAnimeInit(param_0, param_1, field_0x488, param_2, param_3);
    }
}

bool dMsgScrnTalk_c::selectAnimeMove(u8 param_0, u8 param_1, bool param_2) {
    if (mpSelect_c != NULL) {
        return mpSelect_c->selAnimeMove(param_0, param_1, param_2);
    }
    return false;
}

bool dMsgScrnTalk_c::selectAnimeEnd() {
    if (mpSelect_c != NULL) {
        return mpSelect_c->selAnimeEnd();
    }
    return false;
}

#if TARGET_PC && !defined(DUSK_TARGET_3DS)
bool dMsgScrnTalk_c::isSelectAnimeActive() {
    return mpSelect_c != NULL && mpSelect_c->isAnimeActive();
}
#endif

void dMsgScrnTalk_c::fukiScale(f32 param_0) {
}

void dMsgScrnTalk_c::fukiTrans(f32 param_0, f32 param_1) {
}

void dMsgScrnTalk_c::fukiAlpha(f32 param_1) {
    mpPmP_c->setAlphaRate(param_1 * g_MsgObject_HIO_c.mBoxTalkAlphaP);
    for (int i = 0; i < 6; i = i + 1) {
        if (mpTm_c[i] != NULL) {
            mpTm_c[i]->setAlphaRate(param_1 * mCharAlphaRate);
        }
        if (mpTmr_c[i] != NULL) {
            mpTmr_c[i]->setAlphaRate(param_1 * mCharAlphaRate);
        }
    }
}

void dMsgScrnTalk_c::fukiPosCalc(u8 param_1) {
    msg_class* msgActor = dMsgObject_c::getActor();
    if (mpPmP_c != 0) {
        mpPmP_c->move(field_0xe8, field_0xec);
    }
    if (param_1 == 3) {
        fopAc_ac_c* player = dComIfGp_getPlayer(0);
        cXyz local_70;
        cXyz cStack_7c;
        f32 f3y;
        mDoLib_project(&player->eyePos, &cStack_7c);
        if (msgActor->pos == cXyz(0.0f, 0.0f, 0.0f)) {
            f3y = cStack_7c.y;
        } else {
            mDoLib_project(&msgActor->pos, &local_70);
            if (local_70.x >= 0.0f && local_70.x <= FB_WIDTH_BASE && local_70.y >= 0.0f &&
                local_70.y <= FB_HEIGHT_BASE)
            {
                f3y = 0.5f * (cStack_7c.y + local_70.y);
            } else {
                f3y = cStack_7c.y;
            }
        }
        if (mpPmP_c != NULL) {
            switch (field_0x488) {
            case 1:
                if (f3y < g_MsgObject_HIO_c.mBoxAppearBound - 50.0f) {
                    param_1 = 0;
                } else {
                    param_1 = 1;
                }
                break;
            case 0:
                if (f3y < g_MsgObject_HIO_c.mBoxAppearBound + 50.0f) {
                    param_1 = 0;
                } else {
                    param_1 = 1;
                }
                break;
            }
        } else {
            if (f3y < g_MsgObject_HIO_c.mBoxAppearBound) {
                param_1 = 0;
            } else {
                param_1 = 1;
            }
        }
    }
    field_0xf0 = 0.0f;
    field_0x488 = param_1;
    f32 dVar15;
    // the magic numbers here are correlated with the framebuffer size, but
    // were likely either chosen by hand or had multiple arithmetic
    // operations applied which cannot easily be reverse engineered
    switch (field_0x488) {
    case 1:
        dVar15 = g_MsgObject_HIO_c.mBoxPos[2][0];
        field_0xf0 = 105.0f - (mpScreen->search(MULTI_CHAR('n_all'))->getBounds().i.y +
                               mpScreen->search(MULTI_CHAR('n_all'))->getBounds().f.y) / 2;
        if (mpSelect_c != NULL) {
            mpSelect_c->translate(486.0f, 230.0f);
        }
        break;
    case 2:
        dVar15 = g_MsgObject_HIO_c.mBoxPos[1][0];
        field_0xf0 = 235.0f - (mpScreen->search(MULTI_CHAR('n_all'))->getBounds().i.y +
                               mpScreen->search(MULTI_CHAR('n_all'))->getBounds().f.y) / 2;
        if (mpSelect_c != NULL) {
            mpSelect_c->translate(486.0f, 355.0f);
        }
        break;
    default:
        dVar15 = g_MsgObject_HIO_c.mBoxPos[0][0];
        field_0xf0 = 0.0f;
        if (mpSelect_c != NULL) {
            mpSelect_c->translate(486.0f, 209.0f);
        }

    }
    if (dComIfGp_isHeapLockFlag() == 2 || dComIfGp_isHeapLockFlag() == 3) {
        setTextBoxPosOffsetY(-190.0f);
        mpScreen->search(MULTI_CHAR('n_all'))->move(field_0xe8, field_0xec - 190.0f);
    } else {
        setTextBoxPosOffsetY(field_0xf0 + dVar15);
        mpScreen->search(MULTI_CHAR('n_all'))->move(field_0xe8, field_0xec + field_0xf0 + dVar15);
    }
    if (mpPmP_c != NULL) {
        mpPmP_c->reinit();
        mpArrow_c->setPos(mpArw_c->getGlobalPosX() + (0.5f * mpArw_c->getSizeX()),
                          mpArw_c->getGlobalPosY() + (0.5f * mpArw_c->getSizeY()));
        mpMg_c[1]->translate(field_0xf4 +
                                 (mpMg_c[0]->getGlobalPosX() + (0.5f * mpMg_c[0]->getSizeX())),
                             (mpMg_c[0]->getGlobalPosY() + (0.5f * mpMg_c[0]->getSizeY())));
        mTextBoxPosX = mpTm_c[0]->getGlobalPosX();
        mTextBoxPosY = mpTm_c[0]->getGlobalPosY();
    } else {
        Vec local_ac = mpArw_c->getGlobalVtxCenter(false, 0);
        mpArrow_c->setPos(local_ac.x, local_ac.y);
        Vec local_b8 = mpMg_c[0]->getGlobalVtxCenter(false, 0);
        mpMg_c[1]->translate(local_b8.x + field_0xf4, local_b8.y);
    }
}
