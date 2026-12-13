// The HUD draw-time counter model shared by the property tests of protocol
// items P56 (hud_counter_property_test.cpp, the HUD tape) and P60
// (hud_tick_property_test.cpp, several logic ticks per picture): the stubs of
// the game around the real code that Tools/3ds/test_hud_counters.py copies
// into hud_counter_extracted.inc, a HUD (meter, talk window, their screens and
// the file statics of the extracted code), its visible state and the draws of
// dMeter2Draw_c::draw and dMsgScrnTalk_c::drawSelf (the runner checks that
// text against the source). Included by one translation unit each.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "dusk/game_clock.h"
#include "helpers/platform_features.h"

using u8 = std::uint8_t;
using s8 = std::int8_t;
using u16 = std::uint16_t;
using s16 = std::int16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;
using u64 = std::uint64_t;
using f32 = float;

#define IF_DUSK(statement) statement
#define IF_DUSK_ARG(expr) , expr
#define DUSK_IF_ELSE(dusk, orig) dusk
#define MULTI_CHAR(x) 0ull
#define GX_AND_TRACY_SCOPED(name)

// ---- events ---------------------------------------------------------------
static bool sLogOn = true;
static std::vector<std::string>* sEvents;
static void logEvent(const std::string& e) {
    if (sLogOn && sEvents) sEvents->push_back(e);
}

// ---- J2D, audio and game stubs --------------------------------------------
struct Vec {
    f32 x, y, z;
};
namespace JUtility {
struct TColor {
    u8 r = 0, g = 0, b = 0, a = 0;
    TColor() = default;
    TColor(u8 r_, u8 g_, u8 b_, u8 a_) : r(r_), g(g_), b(b_), a(a_) {}
};
}  // namespace JUtility
struct J2DAnmColor {
    s16 mFrameMax = 30;
    f32 frame = -1.0f;
    s16 getFrameMax() const { return mFrameMax; }
    void setFrame(f32 f) { frame = f; }
};
struct J2DAnmTransformKey {};
struct J2DGrafContext {};
struct J2DPane {
    bool visible = true;
    J2DAnmColor* anim = nullptr;
    bool isVisible() const { return visible; }
    void hide() { visible = false; }
    void show() { visible = true; }
    void setAnimation(J2DAnmColor* a) { anim = a; }
    void setAnimation(J2DAnmTransformKey*) {}
    void translate(f32, f32) {}
    void animationTransform() {}
};
struct J2DPicture : J2DPane {
    void setBlackWhite(JUtility::TColor, JUtility::TColor) {}
};
struct J2DScreen {
    J2DPicture pane;
    f32 appliedFrame = -1.0f;  // the oxygen frame the last animation() applied
    unsigned draws = 0;
    J2DPane* search(u64) { return &pane; }
    void draw(f32, f32, J2DGrafContext*) { ++draws; }
    void animation() { appliedFrame = pane.anim ? pane.anim->frame : -2.0f; }
};
struct CPaneMgr {
    f32 rate = 1.0f;
    u8 alpha = 255;
    f32 sx = 1.0f, sy = 1.0f;
    J2DPane pane;
    f32 getAlphaRate() { return rate; }
    void setAlphaRate(f32 r) {
        rate = r;
        const f32 a = 255.0f * r;
        alpha = u8(a < 0.0f ? 0.0f : a > 255.0f ? 255.0f : a);
    }
    u8 getAlpha() { return alpha; }
    JUtility::TColor getInitBlack() { return {}; }
    JUtility::TColor getInitWhite() { return {}; }
    void setBlackWhite(JUtility::TColor, JUtility::TColor) {}
    void resize(f32, f32) {}
    void move(f32, f32) {}
    void scale(f32 x, f32 y) { sx = x, sy = y; }
    void paneTrans(f32, f32) {}
    J2DPane* getPanePtr() { return &pane; }
    f32 getScaleX() { return 1.0f; }
    f32 getScaleY() { return 1.0f; }
    Vec getGlobalVtxCenter(bool, int) { return {1.0f, 2.0f, 0.0f}; }
};
struct JAISoundID {
    u32 id;
    JAISoundID(u32 i) : id(i) {}
};
struct Z2AudioMgr {
    void seStartLevel(JAISoundID id, const void*, u32, s8, f32, f32, f32, f32, u8) {
        logEvent("level " + std::to_string(id.id));
    }
};
static Z2AudioMgr sAudio;
static Z2AudioMgr* Z2GetAudioMgr() { return &sAudio; }
static void mDoAud_seStart(u32 id, const void*, u32, s8) { logEvent("se " + std::to_string(id)); }
static void dMeter2Info_set2DVibration() { logEvent("vibration"); }
enum : u32 {
    Z2SE_SWIM_TIMER_BLINK_1 = 101,
    Z2SE_SWIM_TIMER_BLINK_2 = 102,
    Z2SE_NAVI_BLINK = 103,
    Z2SE_SY_ITEM_COMBINE_ICON = 104,
    Z2SE_SY_HINT_BUTTON_BLINK = 105,
};

// What the logic leaves for the pass (the same for the four HUDs).
struct World {
    s32 oxygen = 100, maxOxygen = 100;
    bool talkNow = false;
    u8 needDrops = 16, haveDrops = 16;
    int fukiKind = 8;
} W;
static J2DGrafContext sGraf;
static J2DGrafContext* dComIfGp_getCurrentGrafPort() { return &sGraf; }
static s32 dComIfGp_getOxygen() { return W.oxygen; }
static s32 dComIfGp_getMaxOxygen() { return W.maxOxygen; }
static bool dMsgObject_isTalkNowCheck() { return W.talkNow; }
static u8 dComIfGp_getNeedLightDropNum() { return W.needDrops; }
static u8 dComIfGs_getLightDropNum(u8) { return W.haveDrops; }
static u8 dComIfGp_getStartStageDarkArea() { return 0; }

struct LightDropHIO {
    f32 mPikariScaleNormal = 1.3f, mPikariScaleComplete = 0.3f;
    f32 mDropPikariAnimSpeed = 0.1f, mDropPikariAnimSpeed_Completed = 0.6f;
    f32 mPikariLoopAnimSpeed = 0.2f, mPikariLoopBackStopFrame = 19.0f;
    f32 mPikariLoopBackScale = 1.0f, mPikariLoopScale = 1.0f;
    s16 mPikariInterval = 1, field_0x54 = -15;
    JUtility::TColor mPikariLoopFrontOuter[2], mPikariLoopFrontInner[2], mPikariLoopBackOuter[2],
        mPikariLoopBackInner[2];
    JUtility::TColor mDropPikariFrontOuter, mDropPikariFrontInner, mDropPikariBackOuter,
        mDropPikariBackInner;
    bool mAnimDebug = false;
};
struct DrawHIO {
    LightDropHIO mLightDrop;
    f32 mLanternMeterAlpha = 1.0f, mLanternMeterFrameAlpha = 1.0f;
    f32 mOxygenMeterAlpha = 1.0f, mOxygenMeterFrameAlpha = 1.0f;
} g_drawHIO;
struct MsgHIO {
    f32 mPikariScale = 1.5f, mPikariAnmSpeed = 1.0f, mBoxTalkHaloAlpha = 1.0f;
    s16 mPikariHaloDelay_spirit = 0;
    JUtility::TColor mPikariMoyaR1, mPikariMoyaR0, mPikariMoyabsR1, mPikariMoyabsR0, mPikariPikaR1,
        mPikariPikaR0;
} g_MsgObject_HIO_c;

struct dDlst_base_c {
    virtual ~dDlst_base_c() = default;
};

struct dMeter2Draw_c : dDlst_base_c {
    J2DScreen* mpKanteraScreen;
    J2DScreen* mpPikariScreen;
    CPaneMgr* mpMagicParent;
    CPaneMgr* mpMagicBase;
    CPaneMgr* mpMagicFrameL;
    CPaneMgr* mpMagicMeter;
    CPaneMgr* mpMagicFrameR;
    CPaneMgr* mpLightDropParent;
    CPaneMgr* mpSIParts[16][3];
    CPaneMgr* mpPikariParent;
    J2DAnmColor* mpOxygenBpk[3];
    JUtility::TColor mPikariBlack;
    f32 field_0x558;
    f32 field_0x584[3], field_0x590[3], field_0x59c[3], field_0x5a8[3], field_0x5b4[3], field_0x5c0[3],
        field_0x5cc[3], field_0x5d8[3], field_0x5e4[3], field_0x5f0[3];
    f32 mMeterAlphaRate[3];
    f32 field_0x62c[16];
    f32 field_0x66c[16];
    f32 field_0x738;
    f32 field_0x756;
    u8 field_0x75f;
    f32 field_0x7b0, mLanternMeterAlpha, mLanternMeterFrameAlpha;
    f32 field_0x7bc, mOxygenMeterAlpha, mOxygenMeterFrameAlpha;

    void playPikariBckAnimation(f32) {}
    void playPikariBpkAnimation(f32) {}
    void setAlphaMagicChange(bool) {}
    void playOxygenBpkAnimation(J2DAnmColor*);
    void drawPikari(f32, f32, f32*, f32, JUtility::TColor, JUtility::TColor, JUtility::TColor,
                    JUtility::TColor, f32, u8, f32 elapsedFrames = -1.0f);
    void drawPikari(CPaneMgr*, f32*, f32, JUtility::TColor, JUtility::TColor, JUtility::TColor,
                    JUtility::TColor, f32, u8);
    void drawKanteraScreen(u8);
    void setAlphaKanteraChange(bool);
    void setAlphaOxygenChange(bool);
    void drawLightDropPikari();
    void hudReplayStep();
};
struct dMeter2_c {
    dMeter2Draw_c* mpMeterDraw = nullptr;
    dMeter2Draw_c* getMeterDrawPtr() { return mpMeterDraw; }
};
static dMeter2_c sMeterClass;
static dMeter2_c* dMeter2Info_getMeterClass() { return &sMeterClass; }

struct CharInfo_c {
    f32 field_0x00, field_0x04, field_0x08, field_0x0c, field_0x10, field_0x14;
    u8 mColorNo, field_0x19;
};
// d_msg_scrn_light.cpp draw (fuki kind 8): the halo frame advances by
// original_frames() and goes back to 0 at the animation's end (mPlayAnim
// stays on: the alpha is constant here).
struct dMsgScrnLight_c {
    f32 frameMax = 40.0f;
    void draw(f32* i_anmFrame, f32, f32, f32, f32, f32, u8) {
        *i_anmFrame += 1.0f * dusk::game_clock::original_frames();
        if (*i_anmFrame >= frameMax) {
            *i_anmFrame = 0.0f;
        }
    }
};
struct dMsgScrnTalk_c : dDlst_base_c {
    dMsgScrnLight_c* mpLight_c;
    CharInfo_c* mCharInfoPtr;
    f32 field_0xf8[150];
    f32 field_0x35c[150];
    void spiritLetter(int, f32);
    void resetSpiritLetters();
    void hudReplayStep();
};
struct MsgObject {
    int getFukiKind() { return W.fukiKind; }
};
static MsgObject sMsgObject;
static MsgObject* dMsgObject_getMsgObjectClass() { return &sMsgObject; }

struct dDlst_list_c {
    dDlst_base_c* mp2DOpaTopDrawLists[4];
    dDlst_base_c** mp2DOpaTopStart;
};
struct {
    dDlst_list_c drawlist;
} g_dComIfG_gameInfo;

// Exercise the top-screen gauge draw as well as its animation counters.
namespace dusk::companion {
inline bool hudOnLowerScreen() { return false; }
}
namespace dusk::game_clock {
static float s_presentationFrames = 1.0f;
static float s_pictureFrames = 1.0f;
// game_clock.cpp ui_dt() inside a simulation tick: kSimPeriod * presentation.
float original_frames() { return s_presentationFrames; }
}  // namespace dusk::game_clock

#include "hud_counter_extracted.inc"

// ---- the four HUDs -----------------------------------------------------------
namespace {
constexpr int kLetters = 40;

struct Statics {
    u32 level = 0;
    f32 halo[150] = {};
    dMsgScrnTalk_c* talk = nullptr;
    u32 paint = 0, meterPaint = 0, talkPaint = 0;  // P60
};

struct Hud {
    dMeter2Draw_c meter{};
    dMsgScrnTalk_c talk{};
    J2DScreen kantera, pikari;
    CPaneMgr panes[8 + 48];
    J2DAnmColor bpk[3];
    dMsgScrnLight_c light;
    CharInfo_c chars[151]{};
    Statics statics;
    std::vector<std::string> events;
    float skipped = 0.0f;
    std::vector<float> skippedFrames;

    s16& letters() { return *reinterpret_cast<s16*>(&chars[150]); }
    void wire() {
        meter.mpKanteraScreen = &kantera;
        meter.mpPikariScreen = &pikari;
        meter.mpMagicParent = &panes[0];
        meter.mpMagicBase = &panes[1];
        meter.mpMagicFrameL = &panes[2];
        meter.mpMagicMeter = &panes[3];
        meter.mpMagicFrameR = &panes[4];
        meter.mpLightDropParent = &panes[5];
        meter.mpPikariParent = &panes[6];
        for (int i = 0; i < 16; i++)
            for (int j = 0; j < 3; j++) meter.mpSIParts[i][j] = &panes[8 + i * 3 + j];
        for (int i = 0; i < 3; i++) meter.mpOxygenBpk[i] = &bpk[i];
        talk.mpLight_c = &light;
        talk.mCharInfoPtr = chars;
        statics.talk = &talk;
    }
    template <class Random>
    void init(Random& r) {
        wire();
        meter.field_0x558 = 0.0f;
        meter.field_0x756 = -1.0f;
        meter.field_0x75f = 0;
        meter.field_0x738 = 0.0f;
        for (int i = 0; i < 16; i++) meter.field_0x62c[i] = meter.field_0x66c[i] = 0.0f;
        for (int i = 0; i < 3; i++) meter.mMeterAlphaRate[i] = 1.0f;
        bpk[0].mFrameMax = s16(20 + r() % 20);
        bpk[1].mFrameMax = s16(30 + r() % 30);
        for (int i = 0; i < 150; i++) {
            talk.field_0xf8[i] = 18.0f - g_MsgObject_HIO_c.mPikariScale;
            talk.field_0x35c[i] = g_MsgObject_HIO_c.mPikariHaloDelay_spirit;
        }
        letters() = 0;
    }
    void load() {
        sHudLevelSound = statics.level;
        std::memcpy(sHudHaloFrames, statics.halo, sizeof(sHudHaloFrames));
        sHudTalkScreen = statics.talk;
        sHudReplayStep = false;
        sHudPaint = statics.paint;
        sHudMeterPaint = statics.meterPaint;
        sHudTalkPaint = statics.talkPaint;
        sEvents = &events;
    }
    void store() {
        statics.level = sHudLevelSound;
        std::memcpy(statics.halo, sHudHaloFrames, sizeof(sHudHaloFrames));
        statics.paint = sHudPaint;
        statics.meterPaint = sHudMeterPaint;
        statics.talkPaint = sHudTalkPaint;
    }
};

// The game's state the comparison reads (the visible part).
struct Visible {
    f32 c756, c558, bpkFrame[2], applied;
    u8 magicAlpha;
    f32 drops[16], loops[16];
    f32 sparkle[kLetters], delay[kLetters], halo[kLetters];
    bool operator==(const Visible&) const = default;
};
Visible visible(Hud& h) {
    Visible v{};
    v.c756 = h.meter.field_0x756;
    v.c558 = h.meter.field_0x558;
    v.bpkFrame[0] = h.bpk[0].frame;
    v.bpkFrame[1] = h.bpk[1].frame;
    v.applied = h.kantera.appliedFrame;
    v.magicAlpha = h.meter.mpMagicMeter->getAlpha();
    std::memcpy(v.drops, h.meter.field_0x62c, sizeof(v.drops));
    std::memcpy(v.loops, h.meter.field_0x66c, sizeof(v.loops));
    for (int i = 0; i < kLetters; i++) {
        v.sparkle[i] = h.talk.field_0xf8[i];
        v.delay[i] = h.talk.field_0x35c[i];
        // The frame the halo's next draw starts from: its frame plus the
        // frames owed to it by replayed pictures (sHudHaloFrames).
        v.halo[i] = h.chars[i].field_0x14 + h.statics.halo[i];
    }
    return v;
}
void printDifference(const Visible& a, const Visible& b) {
    if (a.c756 != b.c756) std::printf("  field_0x756 %g, reference %g\n", a.c756, b.c756);
    if (a.c558 != b.c558) std::printf("  field_0x558 %g, reference %g\n", a.c558, b.c558);
    for (int i = 0; i < 2; i++)
        if (a.bpkFrame[i] != b.bpkFrame[i]) std::printf("  oxygen bpk %d frame %g, reference %g\n", i, a.bpkFrame[i], b.bpkFrame[i]);
    if (a.applied != b.applied) std::printf("  applied frame %g, reference %g\n", a.applied, b.applied);
    if (a.magicAlpha != b.magicAlpha) std::printf("  meter alpha %d, reference %d\n", a.magicAlpha, b.magicAlpha);
    for (int i = 0; i < 16; i++) {
        if (a.drops[i] != b.drops[i]) std::printf("  drop sparkle %d %g, reference %g\n", i, a.drops[i], b.drops[i]);
        if (a.loops[i] != b.loops[i]) std::printf("  loop sparkle %d %g, reference %g\n", i, a.loops[i], b.loops[i]);
    }
    for (int i = 0; i < kLetters; i++) {
        if (a.sparkle[i] != b.sparkle[i]) std::printf("  letter %d sparkle %g, reference %g\n", i, a.sparkle[i], b.sparkle[i]);
        if (a.delay[i] != b.delay[i]) std::printf("  letter %d delay %g, reference %g\n", i, a.delay[i], b.delay[i]);
        if (a.halo[i] != b.halo[i]) std::printf("  letter %d halo %g, reference %g\n", i, a.halo[i], b.halo[i]);
    }
}
// The counters' events: changes the pass made in a picture.
void counterEvents(const Visible& a, const Visible& b, std::vector<std::string>& out) {
    if (a.c756 != b.c756) out.push_back("756 " + std::to_string(a.c756) + ">" + std::to_string(b.c756));
    for (int i = 0; i < 16; i++)
        if (a.drops[i] == 0.0f && b.drops[i] != 0.0f) out.push_back("drop " + std::to_string(i));
    if (b.c558 < a.c558) out.push_back("558 wrap");
    for (int i = 0; i < kLetters; i++)
        if (a.delay[i] > 0.0f && b.delay[i] <= 0.0f) out.push_back("delay end " + std::to_string(i));
}

struct Picture {
    float frames;
    bool meterInPass, talkInPass;
};

// The pass's entries in its list, in draw order.
void setList(const Picture& p, Hud& h) {
    auto& list = g_dComIfG_gameInfo.drawlist;
    dDlst_base_c** at = list.mp2DOpaTopDrawLists;
    if (p.meterInPass) *at++ = &h.meter;
    if (p.talkInPass) *at++ = &h.talk;
    list.mp2DOpaTopStart = at;
    sMeterClass.mpMeterDraw = &h.meter;
}
// The meter's and the talk window's draws (dMeter2Draw_c::draw's order,
// dMsgScrnTalk_c::drawSelf's spirit branch; the runner checks that text).
void drawMeter(Hud& h) {
    sHudMeterPaint = sHudPaint;
    h.meter.drawKanteraScreen(1);
    h.meter.drawKanteraScreen(2);
    dusk::game_clock::PresentationFramesScope pictureOnly(dusk::game_clock::picture_frames());
    h.meter.drawLightDropPikari();
}
void drawTalk(Hud& h) {
    if (&h.talk == sHudTalkScreen) {
        sHudTalkPaint = dMeter2Draw_hudPaint();
    }
    if (h.letters() > 0) {
        const f32 alpha = 1.0f;
        for (int i = 0; i < h.letters(); i++) {
            if (W.fukiKind == 8) {
                dusk::game_clock::PresentationFramesScope pictureOnly(dusk::game_clock::picture_frames());
                h.talk.spiritLetter(i, alpha);
            }
        }
    } else if (W.fukiKind == 8) {
        h.talk.resetSpiritLetters();
    }
}
// The entries not in the pass are drawn in the 2D list of every picture.
void drawOutsidePass(const Picture& p, Hud& h) {
    dusk::game_clock::set_presentation_frames(p.frames);
    if (!p.meterInPass) drawMeter(h);
    if (!p.talkInPass) drawTalk(h);
}
// m_Do_graphic.cpp: the pass drawn (presentation = catch-up, picture = this).
void drawPass(const Picture& p, Hud& h, float presentation, float picture) {
    dusk::game_clock::set_presentation_frames(presentation);
    dusk::game_clock::set_picture_frames(picture);
    dMeter2Draw_hudLevelSoundBegin();
    if (p.meterInPass) drawMeter(h);
    if (p.talkInPass) drawTalk(h);
    dusk::game_clock::set_presentation_frames(p.frames);
}
}  // namespace
