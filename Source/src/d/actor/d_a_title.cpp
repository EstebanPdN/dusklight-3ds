#include "d/dolzel_rel.h" // IWYU pragma: keep
#include "helpers/platform_features.h"

#include "JSystem/J2DGraph/J2DScreen.h"
#include "JSystem/J2DGraph/J2DTextBox.h"
#include "JSystem/JKernel/JKRExpHeap.h"
#include "JSystem/JKernel/JKRMemArchive.h"
#include "d/actor/d_a_title.h"
#include "d/d_com_inf_game.h"
#include "d/d_demo.h"
#include "d/d_menu_collect.h"
#include "d/d_pane_class_alpha.h"
#include "d/d_s_logo.h"
#include "d/d_s_play.h"
#include "f_op/f_op_msg_mng.h"
#include "f_op/f_op_overlap_mng.h"
#include "f_op/f_op_scene_mng.h"
#include "m_Do/m_Do_Reset.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_graphic.h"

#if TARGET_PC
#include "dusk/game_clock.h"
#if !defined(DUSK_TARGET_3DS)
#include "dusk/interp/frame_interpolation.h"
#include "dusk/interp/user_interface.h"
#endif
#include "dusk/version.hpp"
#endif

#if defined(DUSK_TARGET_3DS)
#include "JSystem/JUtility/JUTResFont.h"
#include <cstdlib>
#include <cstring>
namespace dusk::native {
void setTitleScreenActive(bool active);
bool takeTitleScreenTap();
void setTitlePrompt(const u8* mask, int width, int height);
}
namespace {
// 3DS dual-screen title. Upper screen: the logo, its copyright and the port
// credit as one centred block; the credit uses the game's message font like
// the copyright. Lower screen (runtime/beta_screen.cpp): the crest with
// "Press Any Button" in the same font; any button or a tap starts the game.
// Measured in the emulator: the logo sits a little below the centre, the
// copyright and the credit under it. The logo model's own copyright (joint
// "_07_nintendo") is hidden; both lines are drawn with the same font instead.
const f32 l_logoOffsetY = -101.0f; // about 0.5 screen pixels per unit
const f32 l_logoScale = 0.97f;
const f32 l_creditPosX = 390.0f;  // n_all's origin is left of its centre
const f32 l_creditPosY = 406.0f;
const f32 l_creditLine = 23.0f;   // the copyright sits one line above the credit
const f32 l_creditSize = 19.0f;
const f32 l_creditOutline = 1.75f; // one-pixel black outline
const char l_copyright[] = "\xA9" "2006 Nintendo"; // 0xA9 is the font's copyright sign
const char l_credit[] = "Ported by EstebanPdN";
const char l_prompt[] = "Press Any Button";

// One glyph cell of a resident font's I4 sheets.
struct FontCell {
    const ResFONT::GLY1* block;
    const u8* sheet;
    int x, y;
};

bool findCell(const JUTResFont* font, int code, FontCell& cell) {
    for (int i = 0; i < font->mGly1BlockNum; i++) {
        const ResFONT::GLY1* block = font->mpGlyphBlocks[i];
        const int start = (u16)block->startCode;
        if (code < start || code > (u16)block->endCode) {
            continue;
        }
        if ((u16)block->textureFormat != GX_TF_I4) {
            return false;
        }
        // Same cell walk as JUTResFont::loadImage (numRows counts cells per sheet row).
        const int rows = (u16)block->numRows;
        const int perSheet = rows * (u16)block->numColumns;
        const int index = code - start;
        const int sheet = index / perSheet;
        const int inSheet = index - sheet * perSheet;
        const int row = inSheet / rows;
        cell.block = block;
        cell.sheet = &block->data[sheet * (u32)block->textureSize];
        cell.x = (inSheet - row * rows) * (u16)block->cellWidth;
        cell.y = row * (u16)block->cellHeight;
        return true;
    }
    return false;
}

int cellTexel(const FontCell& cell, int x, int y) {
    const int width = (u16)cell.block->textureWidth;
    x += cell.x;
    y += cell.y;
    const u8 pair = cell.sheet[((y / 8) * (width / 8) + x / 8) * 32 + (y % 8) * 4 + (x % 8) / 2];
    return ((x & 1) ? (pair & 15) : (pair >> 4)) * 17;
}

// Draws a string with the game's message font into an 8-bit coverage mask on
// the CPU at the font's own size: every glyph texel lands on one screen pixel.
void sendPrompt(JUTFont* anyFont, const char* text) {
    if (anyFont == NULL || anyFont->getResFont() == NULL) {
        OSReport("Title screen: no resident message font for the lower-screen prompt\n");
        return;
    }
    const JUTResFont* font = static_cast<const JUTResFont*>(anyFont);
    const int cellW = font->getCellWidth(), cellH = font->getCellHeight();
    int width = 0;
    for (const char* c = text; *c; ++c) {
        JUTFont::TWidth w;
        font->getWidthEntry((u8)*c, &w);
        width += w.field_0x1;
    }
    width += cellW;
    u8* mask = (u8*)std::calloc(width * cellH, 1);
    if (mask == NULL) {
        return;
    }
    int pen = 0;
    for (const char* c = text; *c; ++c) {
        JUTFont::TWidth w;
        font->getWidthEntry((u8)*c, &w);
        FontCell cell;
        if (*c != ' ' && findCell(font, font->getFontCode((u8)*c), cell)) {
            const int x0 = pen - w.field_0x0;
            for (int v = 0; v < cellH; ++v) {
                for (int u = 0; u < cellW; ++u) {
                    const int x = x0 + u;
                    if (x < 0 || x >= width) {
                        continue;
                    }
                    u8& out = mask[v * width + x];
                    const int texel = cellTexel(cell, u, v);
                    if (texel > out) {
                        out = (u8)texel;
                    }
                }
            }
        }
        pen += w.field_0x1;
    }
    // Trim the empty columns so the prompt centres on its ink.
    int left = width, right = 0;
    for (int y = 0; y < cellH; ++y) {
        for (int x = 0; x < width; ++x) {
            if (mask[y * width + x]) {
                left = x < left ? x : left;
                right = x > right ? x : right;
            }
        }
    }
    if (right >= left) {
        const int inked = right - left + 1;
        for (int y = 0; y < cellH; ++y) {
            memmove(&mask[y * inked], &mask[y * width + left], inked);
        }
        dusk::native::setTitlePrompt(mask, inked, cellH);
    }
    std::free(mask);
}

// One layer of a credit line; the outline is the same string in black around it.
J2DTextBox* creditLayer(JUTFont* font, const char* text, f32 dx, f32 dy, u32 color) {
    J2DTextBox* box = JKR_NEW J2DTextBox(MULTI_CHAR('t_port'),
        JGeometry::TBox2<f32>(-300.0f + dx, -20.0f + dy, 300.0f + dx, 20.0f + dy), NULL, text, -1,
        HBIND_CENTER, VBIND_CENTER);
    box->setFont(font);
    box->setFontSize(l_creditSize, l_creditSize);
    box->setCharSpace(0.0f);
    box->setCharColor(JUtility::TColor(color));
    box->setGradColor(JUtility::TColor(color));
    return box;
}

bool titleAnyButton() {
    const bool tapped = dusk::native::takeTitleScreenTap();
    const u32 buttons = PAD_BUTTON_A | PAD_BUTTON_B | PAD_BUTTON_X | PAD_BUTTON_Y |
                        PAD_BUTTON_START | PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_TRIGGER_Z |
                        PAD_BUTTON_UP | PAD_BUTTON_DOWN | PAD_BUTTON_LEFT | PAD_BUTTON_RIGHT;
    const u32 pressed = mDoCPd_c::getTrig(PAD_1) & buttons;
    if (tapped || pressed != 0) {
        OSReport("Title screen: start by %s (buttons 0x%x)\n", tapped ? "tap" : "button", pressed);
        return true;
    }
    return false;
}
}  // namespace
#define TITLE_START_PRESSED() titleAnyButton()
#else
#define TITLE_START_PRESSED() (mDoCPd_c::getTrigA(PAD_1) || mDoCPd_c::getTrigStart(PAD_1))
#endif

class daTit_HIO_c : public JORReflexible {
public:
    daTit_HIO_c();

    virtual ~daTit_HIO_c() {}
    void genMessage(JORMContext*);

    /* 0x04 */ s8 id;
    /* 0x08 */ f32 mPSScaleX;
    /* 0x0C */ f32 mPSScaleY;
    /* 0x10 */ f32 mPSPosX;
    /* 0x14 */ f32 mPSPosY;
    #if DEBUG
    /* 0x18 */ u8 unk_0x18[0x48 - 0x18];
    #endif
    /* 0x18 */ u8 mAppear;
    /* 0x19 */ u8 mArrow;
    /* 0x1A */ u8 field_0x1a;
};

static daTit_HIO_c g_daTitHIO;

static u8 const lit_3772[12] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

#if TARGET_PC
using namespace dusk::version;
#define l_arcName regionSelect<const char*>("Title", "TitlePal", "Title")
#elif VERSION == VERSION_GCN_PAL
static char const l_arcName[] = "TitlePal";
#else
static char const l_arcName[] = "Title";
#endif

daTit_HIO_c::daTit_HIO_c() {
    mPSScaleX = 1.0f;
    mPSScaleY = 1.0f;

    #if TARGET_PC || VERSION == VERSION_GCN_PAL
    switch (OSGetLanguage()) {
    case OS_LANGUAGE_ENGLISH:
    case OS_LANGUAGE_GERMAN:
    case OS_LANGUAGE_SPANISH:
    case OS_LANGUAGE_ITALIAN:
    case OS_LANGUAGE_DUTCH:
        mPSPosX = 303.0f;
        break;
    case OS_LANGUAGE_FRENCH:
        mPSPosX = FB_WIDTH / 2;
        break;
    }
    #else
    mPSPosX = 303.0f;
    #endif

    mPSPosY = 347.0f;
    mAppear = 15;
    mArrow = 60;
    field_0x1a = 15;
}

#if DEBUG
void daTit_HIO_c::genMessage(JORMContext* mctx) {
    mctx->genLabel("\n======= PRESS START ========", 0);
    mctx->genSlider("Scale Ｘ", &mPSScaleX, 0.1f, 100.0f);
    mctx->genSlider("Scale Ｙ", &mPSScaleY, 0.1f, 100.0f);
    mctx->genSlider("Pos Ｘ", &mPSPosX, 0.0f, 1000.0f);
    mctx->genSlider("Pos Ｙ", &mPSPosY, 0.0f, 1000.0f);

    mctx->genLabel("\n======= ", 0);
    mctx->genSlider("出現", &mAppear, 0, 255);
    mctx->genSlider("矢印", &mArrow, 0, 255);
}
#endif

int daTitle_c::CreateHeap() {
    J3DModelData* modelData = (J3DModelData*)dComIfG_getObjectRes(l_arcName, 10);
    JUT_ASSERT(258, modelData);
    mpModel = mDoExt_J3DModel__create(modelData, 0x80000, 0x11000285);

    if (mpModel == NULL) {
        return 0;
    }
#if defined(DUSK_TARGET_3DS)
    // The copyright is drawn as text under the logo, in the credit's font.
    const int copyright = modelData->getJointName()->getIndex("_07_nintendo");
    if (copyright >= 0) {
        for (J3DMaterial* mesh = modelData->getJointNodePointer(copyright)->getMesh(); mesh != NULL;
             mesh = mesh->getNext()) {
            mesh->getShape()->hide();
        }
    } else {
        OSReport("Title screen: logo joint _07_nintendo not found\n");
    }
#endif

    int res = mBck.init((J3DAnmTransform*)dComIfG_getObjectRes(l_arcName, 7), 1, 0, 2.0f, 0, -1, false);
    JUT_ASSERT(276, res == 1);

    res = mBpk.init(modelData, (J3DAnmColor*)dComIfG_getObjectRes(l_arcName, 13), 1, 0, 2.0f, 0, -1);
    JUT_ASSERT(283, res == 1);

    res = mBrk.init(modelData, (J3DAnmTevRegKey*)dComIfG_getObjectRes(l_arcName, 16), 1, 0, 2.0f, 0, -1);
    JUT_ASSERT(290, res == 1);

    res = mBtk.init(modelData, (J3DAnmTextureSRTKey*)dComIfG_getObjectRes(l_arcName, 19), 1, 0, 2.0f, 0, -1);
    JUT_ASSERT(297, res == 1);

    return 1;
}

static procFunc daTitleProc[6] = {
    &daTitle_c::loadWait_proc, &daTitle_c::logoDispWait, &daTitle_c::logoDispAnm,
    &daTitle_c::keyWait, &daTitle_c::nextScene_proc, &daTitle_c::fastLogoDisp,
};

int daTitle_c::create() {
    fopAcM_ct(this, daTitle_c);

    int phase_state = dComIfG_resLoad(&mPhaseReq, l_arcName);
    if (phase_state != cPhs_COMPLEATE_e) {
        return phase_state;
    }

    if (!fopAcM_entrySolidHeap(this, createHeapCallBack, 0x4000)) {
        return cPhs_ERROR_e;
    }

    mpMount = mDoDvdThd_mountArchive_c::create("/res/Layout/Title2D.arc", 0, NULL);
    mIsDispLogo = 0;
    field_0x5f9 = 0;

    m2DHeap = JKRCreateExpHeap(0x8000, mDoExt_getGameHeap(), false);
    JUT_ASSERT(345, m2DHeap != NULL);
    JKRHEAP_NAME(m2DHeap, "daTitle_c::m2DHeap");
    loadWait_init();

    g_daTitHIO.id = mDoHIO_CREATE_CHILD("タイトルロゴ", &g_daTitHIO);

    DUSK_DESKTOP_ONLY(draw_interp_frame = true);

#if defined(DUSK_TARGET_3DS)
    dusk::native::setTitleScreenActive(true);
#endif

    return phase_state;
}

int daTitle_c::createHeapCallBack(fopAc_ac_c* actor) {
    daTitle_c* i_this = (daTitle_c*)actor;
    return i_this->CreateHeap();
}

int daTitle_c::Execute() {
#if PLATFORM_WII || PLATFORM_SHIELD
    mDoGph_gInf_c::resetDimming();
#endif

    if (fopOvlpM_IsPeek()) {
        return 1;
    }

    DUSK_ORIGINAL_ONLY(dMenu_Collect3D_c::setViewPortOffsetY(0.0f));

    if (mDoRst::isReset()) {
        return 1;
    }

    (this->*daTitleProc[mProcID])();
    DUSK_ORIGINAL_ONLY(KeyWaitAnm());

#if VERSION == VERSION_SHIELD_DEBUG
    KeyWaitPosMove();
#endif

    return 1;
}

void daTitle_c::KeyWaitAnm() {
#if TARGET_PC && !defined(DUSK_TARGET_3DS)
    if (field_0x5f9 == 0) {
        return;
    }

    const f32 duration = g_daTitHIO.mArrow;
    if (duration <= 0.0f) {
        field_0x600->alphaAnimeStart(0.0f);
        field_0x600->setAlpha(255);
        return;
    }

    f32 remaining = dusk::game_clock::original_frames();
    f32 frame = field_0x600->getAlphaTimer();
    if (field_0x5fa != 0) {
        const f32 step = std::min(remaining, std::max(0.0f, duration - frame));
        frame += step;
        remaining -= step;
        if (frame < duration) {
            field_0x600->alphaAnimeStart(frame);
            field_0x600->setAlpha(255.0f * frame / duration);
            return;
        }
        field_0x5fa = 0;
        frame = 0.0f;
        field_0x604 = std::max(1.0f, 2.0f * g_daTitHIO.field_0x1a - 1.0f);
    }

    const f32 holdStep = std::min(remaining, field_0x604);
    field_0x604 -= holdStep;
    remaining -= holdStep;
    const f32 period = duration + std::max(0.0f, g_daTitHIO.field_0x1a - 1.0f);
    frame = std::fmod(frame + remaining, period);
    field_0x600->alphaAnimeStart(frame);
    const f32 pulse = std::min(frame, duration);
    const f32 half = std::max(1.0f, std::floor(duration / 2.0f));
    const f32 rate = std::min(1.0f, std::min(pulse, duration - pulse) / half);
    field_0x600->setAlpha(255.0f - 127.0f * rate);
#elif defined(DUSK_TARGET_3DS)
    if (field_0x5f9 != 0 && field_0x5fa != 0) {
        field_0x600->alphaAnime(g_daTitHIO.mArrow, 0, 255, 0);
        if (field_0x600->getAlpha() == 255) {
            field_0x5fa = 0;
        }
    }
#else
    if (field_0x5f9 != 0) {
        if (field_0x604 == 0) {
            if (field_0x5fa != 0) {
                field_0x600->alphaAnime(g_daTitHIO.mArrow, 0, 255, 0);
            } else {
                field_0x600->alphaAnimeLoop(g_daTitHIO.mArrow, 255, 128, 0);
            }

            if (field_0x600->getAlpha() == 255) {
                if (field_0x5fa != 0) {
                    field_0x5fa = 0;
                }
                field_0x604 = g_daTitHIO.field_0x1a;
            }
        }

        if (field_0x604 != 0) {
            field_0x604--;
        }
    }
#endif
}

#if VERSION == VERSION_SHIELD_DEBUG
void daTitle_c::KeyWaitPosMove() {
    J2DPane* pane = mTitle.Scr->search(MULTI_CHAR('n_all'));
    pane->translate(g_daTitHIO.mPSPosX, g_daTitHIO.mPSPosY);
    pane->scale(g_daTitHIO.mPSScaleX, g_daTitHIO.mPSScaleY);
}
#endif

void daTitle_c::loadWait_init() {
    mProcID = 0;
}

void daTitle_c::loadWait_proc() {
    if (mpMount->sync()) {
        mpHeap = mDoExt_setCurrentHeap(m2DHeap);

        mpFont = mDoExt_getMesgFont();

        mTitle.Scr = JKR_NEW J2DScreen();
        JUT_ASSERT(529, mTitle.Scr != NULL);

        mTitle.Scr->setPriority("zelda_press_start.blo", 0x100000, mpMount->getArchive());

        J2DTextBox* text[7];
        text[0] = (J2DTextBox*)mTitle.Scr->search(MULTI_CHAR('t_s_00'));
        text[1] = (J2DTextBox*)mTitle.Scr->search(MULTI_CHAR('t_s_01'));
        text[2] = (J2DTextBox*)mTitle.Scr->search(MULTI_CHAR('t_s_02'));
        text[3] = (J2DTextBox*)mTitle.Scr->search(MULTI_CHAR('t_s_03'));
        text[4] = (J2DTextBox*)mTitle.Scr->search(MULTI_CHAR('t_s_04'));
        text[5] = (J2DTextBox*)mTitle.Scr->search(MULTI_CHAR('t_s_05'));
        text[6] = (J2DTextBox*)mTitle.Scr->search('t_o');

        for (int i = 0; i < 7; i++) {
            text[i]->setFont(mpFont);
            text[i]->setString(0x80, "");

#if defined(DUSK_TARGET_3DS)
            // "PRESS START" moves to the lower screen.
            text[i]->hide();
#else
            TEXT_SPAN msg = text[i]->getStringPtr();
            fopMsgM_messageGet(msg, 100);
#endif
        }
#if defined(DUSK_TARGET_3DS)
        {
            // The copyright and the credit ride on the PRESS START group, so they
            // fade in with it: white letters over a black outline.
            J2DPane* group = mTitle.Scr->search(MULTI_CHAR('n_all'));
            const f32 o = l_creditOutline, d = l_creditOutline * 0.7f;
            const f32 ring[8][2] = {{-o, 0}, {o, 0}, {0, -o}, {0, o}, {-d, -d}, {d, -d}, {-d, d}, {d, d}};
            const char* lines[2] = {l_copyright, l_credit};
            const f32 lineY[2] = {-l_creditLine, 0.0f};
            for (int l = 0; l < 2; l++) {
                for (int i = 0; i < 8; i++) {
                    group->appendChild(
                        creditLayer(mpFont, lines[l], ring[i][0], lineY[l] + ring[i][1], 0x000000FF));
                }
            }
            for (int l = 0; l < 2; l++) {
                group->appendChild(creditLayer(mpFont, lines[l], 0.0f, lineY[l], 0xFFFFFFFF));
            }
            sendPrompt(mpFont, l_prompt);
        }
#endif

        field_0x600 = JKR_NEW CPaneMgrAlpha(mTitle.Scr, MULTI_CHAR('n_all'), 2, NULL);
        field_0x600->setAlpha(0);
        J2DPane* pane = mTitle.Scr->search(MULTI_CHAR('n_all'));
#if defined(DUSK_TARGET_3DS)
        pane->translate(l_creditPosX, l_creditPosY);
#else
        pane->translate(g_daTitHIO.mPSPosX, g_daTitHIO.mPSPosY);
        pane->scale(g_daTitHIO.mPSScaleX, g_daTitHIO.mPSScaleY);
#endif
        JKRSetCurrentHeap(mpHeap);
        logoDispWaitInit();
    }
}

void daTitle_c::logoDispWaitInit() {
    mProcID = 1;
}

void daTitle_c::logoDispWait() {
    if (TITLE_START_PRESSED()) {
#if defined(DUSK_TARGET_3DS)
        // The lower prompt is already available during the ride. One
        // press starts the black scene transition even before the logo.
        nextScene_init();
#else
        fastLogoDispInit();
#endif
    } else if (getDemoPrm() == 1) {
        logoDispAnmInit();
    }
}

void daTitle_c::logoDispAnmInit() {
    mBck.setPlaySpeed(1.0f);
    mBpk.setPlaySpeed(1.0f);
    mBrk.setPlaySpeed(1.0f);
    mBtk.setPlaySpeed(1.0f);
    mIsDispLogo = 1;
    mProcID = 2;
}

void daTitle_c::logoDispAnm() {
#if defined(DUSK_TARGET_3DS)
    if (TITLE_START_PRESSED()) {
        nextScene_init();
        return;
    }
#endif
    mBck.play();
    mBpk.play();
    mBrk.play();
    mBtk.play();

    if (mBrk.isStop() && mBtk.isStop() && mBck.isStop() && mBpk.isStop()) {
        field_0x600->alphaAnimeStart(0);
        field_0x604 = 0;
        field_0x5f9 = 1;
        field_0x5fa = 1;
        keyWaitInit();
    }
}

void daTitle_c::keyWaitInit() {
    mProcID = 3;
}

void daTitle_c::keyWait() {
    if (TITLE_START_PRESSED()) {
        nextScene_init();
    }
}

void daTitle_c::nextScene_init() {
    mDoAud_seStart(Z2SE_TITLE_ENTER, NULL, 0, 0);
    mProcID = 4;
}

void daTitle_c::nextScene_proc() {
    scene_class* playScene;

    if (!fopOvlpM_IsPeek() && !mDoRst::isReset()) {
        playScene = fopScnM_SearchByID(dStage_roomControl_c::getProcID());
        JUT_ASSERT(706, playScene != NULL);

        #if DEBUG
        if (!dScnLogo_c::isOpeningCut())
        #endif
        {
            fopScnM_ChangeReq(playScene, fpcNm_NAME_SCENE_e, 0, 5);
        }
        #if DEBUG
        else {
            fopScnM_ChangeReq(playScene, fpcNm_MENU_SCENE_e, 0, 5);
            dComIfGs_init();
            dComIfG_playerStatusD();
        }
        #endif

        #if VERSION != VERSION_SHIELD_DEBUG
        mDoGph_gInf_c::setFadeColor(*(JUtility::TColor*)&g_blackColor);
        #endif
    }
}

void daTitle_c::fastLogoDispInit() {
    mBck.setFrame(mBck.getEndFrame() - 1.0f);
    mBpk.setFrame(mBpk.getEndFrame() - 1.0f);
    mBrk.setFrame(mBrk.getEndFrame() - 1.0f);
    mBtk.setFrame(mBtk.getEndFrame() - 1.0f);

    field_0x600->alphaAnimeStart(0);
    field_0x604 = 0;
    mWaitTimer = 30;
    mProcID = 5;

    DUSK_DESKTOP_ONLY(dusk::interp::request_presentation_sync());
}

void daTitle_c::fastLogoDisp() {
    if (mWaitTimer != 0) {
        mWaitTimer--;
        return;
    }

    field_0x5f9 = 1;
    field_0x5fa = 1;
    mIsDispLogo = 1;
    keyWaitInit();
}

int daTitle_c::getDemoPrm() {
    dDemo_actor_c* demoActor = dDemo_c::getActor(demoActorID);
    dDemo_prm_c* prm;
    if (demoActor != NULL && demoActor->checkEnable(1) && (prm = demoActor->getPrm())) {
        JStudio::stb::TParseData_fixed<49> parser(prm->getData());
        TValueIterator_raw<u8> iter = parser.begin();
        return *iter;
    }

    return -1;
}

int daTitle_c::Draw() {
#if TARGET_PC && !defined(DUSK_TARGET_3DS)
    if (field_0x600 != NULL && dusk::game_clock::is_presentation_frame()) {
        if (!fopOvlpM_IsPeek() && !mDoRst::isReset()) {
            KeyWaitAnm();
        }
        field_0x600->presentAlphaAnime();
    }
#endif

    J3DModelData* modelData = mpModel->getModelData();
#if defined(DUSK_TARGET_3DS)
    cMtx_trans(mpModel->getBaseTRMtx(), IREG_F(7), IREG_F(8) + l_logoOffsetY, IREG_F(9) + -430.0f);
    mpModel->getBaseScale()->x = -l_logoScale;
    mpModel->getBaseScale()->y = l_logoScale;
    mpModel->getBaseScale()->z = l_logoScale;
#else
    cMtx_trans(mpModel->getBaseTRMtx(), IREG_F(7), IREG_F(8), IREG_F(9) + -430.0f);
    mpModel->getBaseScale()->x = -1.0f;
#endif

    mBck.entry(modelData);
    mBpk.entry(modelData);
    mBrk.entry(modelData);
    mBtk.entry(modelData);

    DUSK_DESKTOP_ONLY(dMenu_Collect3D_c::setViewPortOffsetY(0.0f));
    dComIfGd_setListItem3D();
    mDoExt_modelUpdateDL(mpModel);
    dComIfGd_setList();

    if (mIsDispLogo) {
        dComIfGd_set2DOpaTop(&mTitle);
    }

    return 1;
}

int daTitle_c::Delete() {
    mDoHIO_DELETE_CHILD(g_daTitHIO.id);
#if defined(DUSK_TARGET_3DS)
    dusk::native::setTitleScreenActive(false);
#endif

    dComIfG_resDelete(&mPhaseReq, l_arcName);
    JKR_DELETE(mTitle.Scr);
    JKR_DELETE(field_0x600);

    mpMount->getArchive()->removeResourceAll();
    JKRUnmountArchive(mpMount->getArchive());
    mpMount->destroy();

    if (m2DHeap != NULL) {
        m2DHeap->destroy();
    }

    return 1;
}

static int daTitle_Draw(daTitle_c* i_this) {
    return i_this->Draw();
}

static int daTitle_Execute(daTitle_c* i_this) {
    return i_this->Execute();
}

static int daTitle_Delete(daTitle_c* i_this) {
    fpc_ProcID id = fopAcM_GetID(i_this);
    return i_this->Delete();
}

static int daTitle_Create(fopAc_ac_c* i_this) {
    daTitle_c* a_this = (daTitle_c*)i_this;
    fpc_ProcID id = fopAcM_GetID(i_this);
    return a_this->create();
}

void dDlst_daTitle_c::draw() {
    J2DGrafContext* ctx = dComIfGp_getCurrentGrafPort();
    Scr->draw(0.0f, 0.0f, ctx);
}

static DUSK_CONST actor_method_class l_daTitle_Method = {
    (process_method_func)daTitle_Create,
    (process_method_func)daTitle_Delete,
    (process_method_func)daTitle_Execute,
    (process_method_func)NULL,
    (process_method_func)daTitle_Draw,
};

DUSK_PROFILE actor_process_profile_definition DUSK_CONST g_profile_TITLE = {
    /* Layer ID     */ fpcLy_CURRENT_e,
    /* List ID      */ 7,
    /* List Prio    */ fpcPi_CURRENT_e,
    /* Proc Name    */ fpcNm_TITLE_e,
    /* Proc SubMtd  */ &g_fpcLf_Method.base,
    /* Size         */ sizeof(daTitle_c),
    /* Size Other   */ 0,
    /* Parameters   */ 0,
    /* Leaf SubMtd  */ &g_fopAc_Method.base,
    /* Draw Prio    */ fpcDwPi_TITLE_e,
    /* Actor SubMtd */ &l_daTitle_Method,
    /* Status       */ fopAcStts_UNK_0x40000_e | fopAcStts_UNK_0x4000_e,
    /* Group        */ fopAc_ACTOR_e,
    /* Cull Type    */ fopAc_CULLBOX_CUSTOM_e,
};
