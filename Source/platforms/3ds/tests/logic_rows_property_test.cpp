// Property tests of the game-logic invariants I-LOGIC-15, 17, 19, 20, 22, 23 and 24 (docs/INVARIANTS.md,
// protocol item P24).
//
// The code under test is the game's own: Tools/3ds/test_logic_rows.py cuts each function (or loop)
// out of its source file verbatim, with its #if blocks, into Build/3ds-host-contracts/logic-rows/
// logic_rows_extract/*.inc. Each cut is included here next to host stubs of what it calls, once
// with DUSK_TARGET_3DS defined (the port) and, where the original terminates on the input, once
// without it (the original path). Nothing is copied by hand, so an edit of the game code is tested
// as it is.
//
// Every property runs over random inputs from fixed seeds (xorshift) or over a whole finite domain;
// a failure prints "COUNTEREXAMPLE <what> seed=<seed> ..." and the program exits 1. A known
// counterexample that needs a decision (documented in docs/INVARIANTS.md) is printed as
// "KNOWN COUNTEREXAMPLE" and counted, not failed.
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using u8 = std::uint8_t;
using s8 = std::int8_t;
using u16 = std::uint16_t;
using s16 = std::int16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;
using f32 = float;
using BOOL = int;
#ifndef NULL
#define NULL nullptr
#endif
#define JUT_ASSERT(...) ((void)0)
#define JKRHEAP_NAME(...) ((void)0)

namespace {

struct Random {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return n ? unsigned(next() % n) : 0; }
    float unit() { return float(next() >> 40) / float(1ull << 24); }
    float range(float a, float b) { return a + (b - a) * unit(); }
};

int failures = 0;
unsigned long long known = 0, knownPeek = 0, knownTimer = 0;

void fail(const char* row, const char* what, std::uint64_t seed, long long a, long long b) {
    if (++failures <= 30)
        std::printf("COUNTEREXAMPLE %s %s seed=%llu values=%lld %lld\n", row, what, (unsigned long long)seed, a, b);
}
void knownCounterexample(const char* row, const char* what, std::uint64_t seed, long long a, long long b) {
    ++known;
    unsigned long long& mine = std::strcmp(row, "I-LOGIC-19") == 0 ? knownPeek : knownTimer;
    if (++mine <= 2)
        std::printf("KNOWN COUNTEREXAMPLE %s %s seed=%llu values=%lld %lld\n", row, what, (unsigned long long)seed, a, b);
}

// OSReport lines of the code under test, counted by what they say.
unsigned zantGaveUp, zantAbove, particleReports, bgNoRoom, bgNoFit, bgNoGame, otherReports;

}  // namespace

void OSReport(const char* format, ...) {
    if (std::strstr(format, "zant ground loop: stopped after")) ++zantGaveUp;
    else if (std::strstr(format, "at or above the start")) ++zantAbove;
    else if (std::strstr(format, "particle texture out of range")) ++particleReports;
    else if (std::strstr(format, "has no room left in its memory block")) ++bgNoRoom;
    else if (std::strstr(format, "does not fit its memory block")) ++bgNoFit;
    else if (std::strstr(format, "does not fit the game heap either")) ++bgNoGame;
    else ++otherReports;
}

// ---------------------------------------------------------------------------------------------
// I-LOGIC-15: Zant's ground search (d_a_b_zant_mobile.cpp, daB_ZANTZ_c::getGroundPos).
#define G_CM3D_F_INF (1000000000.0f)
namespace zant {
struct cXyz {
    f32 x, y, z;
};
struct dBgS_ObjGndChk {
    cXyz pos{};
    void SetPos(const cXyz* p) { pos = *p; }
};
struct Floor {
    f32 y;
    bool own;
};
// A collision world under the actor: floors sorted from the top. honest: GroundCross answers the
// highest floor at or below the point (what dBgS does); stuck: it answers at or above the point on
// the actor's own collision forever (the suspected freeze).
struct World {
    std::vector<Floor> floors;
    bool honest = true;
    f32 stuckLift = 0;
    unsigned calls = 0, limit = 0;
    bool lastOwn = false, limited = false;
    int other = 0;
    const void* self = nullptr;
    f32 GroundCross(dBgS_ObjGndChk* chk) {
        ++calls;
        if (limit && calls > limit) {  // the original would loop for ever: stop it here
            limited = true;
            return -G_CM3D_F_INF;
        }
        if (!honest) {
            lastOwn = true;
            return chk->pos.y + stuckLift;
        }
        for (const Floor& f : floors)
            if (f.y <= chk->pos.y) {
                lastOwn = f.own;
                return f.y;
            }
        return -G_CM3D_F_INF;
    }
    const void* GetActorPointer(const dBgS_ObjGndChk&) const { return lastOwn ? self : &other; }
};
World world;
World& dComIfG_Bgsp() { return world; }
}  // namespace zant

namespace zant_port {
using namespace zant;
struct daB_ZANTZ_c {
    struct {
        cXyz pos;
    } current;
    f32 getGroundPos();
};
#define DUSK_TARGET_3DS 1
#include "zant_ground.inc"
#undef DUSK_TARGET_3DS
}  // namespace zant_port
namespace zant_original {
using namespace zant;
struct daB_ZANTZ_c {
    struct {
        cXyz pos;
    } current;
    f32 getGroundPos();
};
#include "zant_ground.inc"
}  // namespace zant_original

namespace {
unsigned long long zantCases, zantGiveUps, zantLongLegal;

void zantProperties(std::uint64_t seed) {
    Random random{seed * 0x9E3779B97F4A7C15ull + 15};
    zant_port::daB_ZANTZ_c port{};
    zant_original::daB_ZANTZ_c original{};
    const f32 start = random.range(-5000, 5000);
    port.current.pos = original.current.pos = {random.range(-100, 100), start, random.range(-100, 100)};
    zant::World w{};
    w.honest = random.below(5) != 0;
    w.stuckLift = random.below(3) == 0 ? 0.0f : random.range(0, 50);
    // Floors below the search start (pos.y + 4000): scattered ones, and sometimes a tall stack of
    // the actor's own collision 10 to 11 units apart (to pass the 2000-turn bound legally).
    const unsigned scattered = random.below(40);
    for (unsigned i = 0; i < scattered; ++i)
        w.floors.push_back({start + 4000 - random.range(0, 30000), random.below(3) == 0});
    f32 ownSpan = 0;
    if (random.below(4) == 0) {
        const unsigned stack = random.below(2600);
        f32 y = start + 4000 - random.range(0, 50);
        const f32 top = y;
        for (unsigned i = 0; i < stack; ++i) {
            w.floors.push_back({y, true});
            y -= random.range(10.0f, 11.0f);
        }
        ownSpan = top - y;
    }
    std::sort(w.floors.begin(), w.floors.end(), [](const zant::Floor& a, const zant::Floor& b) { return a.y > b.y; });
    for (const auto& f : w.floors)
        if (f.own) ownSpan = std::max(ownSpan, start + 4000 - f.y);

    zant::world = w;
    zant::world.self = &port;
    const unsigned gaveUpBefore = zantGaveUp;
    const f32 got = port.getGroundPos();
    const unsigned portCalls = zant::world.calls;
    ++zantCases;
    if (portCalls > 2000) fail("I-LOGIC-15", "more than 2000 ground checks", seed, portCalls, 2000);
    const bool gaveUp = portCalls == 2000 && (zant::world.lastOwn && got != -G_CM3D_F_INF);
    zantGiveUps += gaveUp;
    if (zantGaveUp > 1) fail("I-LOGIC-15", "the give-up was logged more than once", seed, zantGaveUp, 1);
    if (gaveUp && zantGaveUp == 0) fail("I-LOGIC-15", "gave up without the log line", seed, portCalls, gaveUpBefore);

    // The original on the same world (stopped by the stub if it would loop for ever).
    zant::world = w;
    zant::world.self = &original;
    zant::world.limit = 100000;
    const f32 want = original.getGroundPos();
    const unsigned originalCalls = zant::world.calls;
    const bool originalEnds = !zant::world.limited;
    if (w.honest && !originalEnds) fail("I-LOGIC-15", "an honest world did not end", seed, originalCalls, 0);
    // An honest world whose own collision spans less than 19,990 units ends within 2000 turns:
    // every own hit moves the search 10 units below the answer.
    if (w.honest && ownSpan < 19990.0f && originalCalls > 2000)
        fail("I-LOGIC-15", "honest short own collision needed more than 2000 turns", seed, originalCalls, (long long)ownSpan);
    if (originalEnds && originalCalls <= 2000) {
        if (std::memcmp(&got, &want, sizeof got) != 0 || originalCalls != portCalls)
            fail("I-LOGIC-15", "differs from the original that ends within 2000 turns", seed, portCalls, originalCalls);
    } else if (originalEnds) {
        ++zantLongLegal;  // the original needs more than 2000 turns: the port gives up (documented bound)
        if (!gaveUp) fail("I-LOGIC-15", "long legal search not cut at 2000", seed, portCalls, originalCalls);
    }
}
}  // namespace

// ---------------------------------------------------------------------------------------------
// I-LOGIC-17: fishing hut weeds (d_a_mg_fshop.cpp): the once-per-tick fish list against the
// original 60 process searches.
#define AREG_F(i) 0.0f
#define SQUARE(x) ((x) * (x))
namespace fish {
struct cXyz {
    f32 x, y, z;
};
struct fs_weed_s {
    cXyz field_0x00[15];
    f32 field_0xb4;
    f32 field_0xb8;
    s16 field_0xbc;
};
enum : s16 { fpcNm_MG_FISH_e = 0x1d7, fpcNm_OTHER_e = 0x10 };
struct mg_fish_class {
    struct {
        f32 speedF;
        struct {
            cXyz pos;
        } current;
    } actor;
    f32 mJointScale;
    bool isActor;
    s16 name;
};
struct fshop_class {
    fs_weed_s mWeed[60];
    struct {
        cXyz pos[60][15];
        cXyz* getPos(int i) { return pos[i]; }
    } field_0x3f88;
};
std::vector<mg_fish_class>* processes;
unsigned long long searches, subCalls;
bool fopAcM_IsActor(void* p) { return static_cast<mg_fish_class*>(p)->isActor; }
s16 fopAcM_GetName(void* p) { return static_cast<mg_fish_class*>(p)->name; }
using Judge = void* (*)(void*, void*);
void* fpcM_Search(Judge judge, void* data) {
    ++searches;
    for (auto& process : *processes)
        if (void* found = judge(&process, data)) return found;
    return NULL;
}
f32 JMAFastSqrt(f32 v) { return std::sqrt(v); }
void cLib_addCalc2(f32* pvalue, f32 target, f32 scale, f32 maxStep) {  // c_lib.cpp
    if (*pvalue != target) {
        f32 step = scale * (target - *pvalue);
        if (step > maxStep) step = maxStep;
        else if (step < -maxStep) step = -maxStep;
        *pvalue += step;
    }
}
void cLib_addCalc0(f32* pvalue, f32 scale, f32 maxStep) {  // c_lib.cpp
    f32 step = *pvalue * scale;
    if (step > maxStep) step = maxStep;
    else if (step < -maxStep) step = -maxStep;
    *pvalue -= step;
}
// weed_control's effect on what the search reads: field_0xb8 decays, the blades above the root
// move; the root (field_0x00[0]) stays. It touches no process.
void weed_control(fshop_class*, fs_weed_s* w) {
    cLib_addCalc0(&w->field_0xb8, 0.05f, 0.02f);
    w->field_0xbc = s16(w->field_0xbc + s16(w->field_0xb8 * 600.0f + 200.0f));
    for (int i = 1; i < 15; ++i) {
        w->field_0x00[i].x = w->field_0x00[i - 1].x + 0.3f * std::sin(w->field_0xbc * 0.0001f + i);
        w->field_0x00[i].y = w->field_0x00[i - 1].y + 5.0f * w->field_0xb4;
        w->field_0x00[i].z = w->field_0x00[i - 1].z;
    }
}
}  // namespace fish

namespace fish_port {
using namespace fish;
#define DUSK_TARGET_3DS 1
#include "fshop_fish_sub.inc"
void weedTick(fshop_class* i_this) {
#include "fshop_weed_loop.inc"
}
#undef DUSK_TARGET_3DS
}  // namespace fish_port
namespace fish_original {
using namespace fish;
#include "fshop_fish_sub.inc"
void weedTick(fshop_class* i_this) {
#include "fshop_weed_loop.inc"
}
}  // namespace fish_original

namespace {
unsigned long long fishTicks, fishFullLists, fishWeedHits;

void fishProperties(std::uint64_t seed) {
    Random random{seed * 0xD1B54A32D192ED03ull + 17};
    auto port = std::make_unique<fish::fshop_class>();
    std::memset(port.get(), 0, sizeof *port);
    for (auto& w : port->mWeed) {
        w.field_0x00[0] = {random.range(-300, 300), random.range(0, 40), random.range(-300, 300)};
        w.field_0xb4 = random.range(0.5f, 2.0f);
        w.field_0xb8 = random.range(0.0f, 0.7f);
        w.field_0xbc = s16(random.next());
    }
    auto original = std::make_unique<fish::fshop_class>(*port);
    const bool crowd = random.below(4) == 0;  // more than 64 fish: the port falls back to the searches
    std::vector<fish::mg_fish_class> processes(crowd ? 70 + random.below(60) : random.below(40));
    for (auto& p : processes) {
        p.isActor = random.below(10) != 0;
        p.name = random.below(10) < (crowd ? 9u : 6u) ? fish::fpcNm_MG_FISH_e : fish::fpcNm_OTHER_e;
        p.actor.speedF = random.range(0.0f, 1.0f);
        const auto& w = port->mWeed[random.below(60)].field_0x00[0];
        p.actor.current.pos = {w.x + random.range(-30, 30), w.y + random.range(-80, 80), w.z + random.range(-30, 30)};
        p.mJointScale = random.range(0.3f, 1.2f);
    }
    unsigned fishCount = 0;
    for (const auto& p : processes) fishCount += p.isActor && p.name == fish::fpcNm_MG_FISH_e;
    fishFullLists += fishCount > 64;
    for (unsigned tick = 0; tick < 6; ++tick) {
        const auto before = processes;
        fish::processes = &processes;
        fish_port::weedTick(port.get());
        fish_original::weedTick(original.get());
        ++fishTicks;
        if (std::memcmp(port->mWeed, original->mWeed, sizeof port->mWeed) != 0 ||
            std::memcmp(&port->field_0x3f88, &original->field_0x3f88, sizeof port->field_0x3f88) != 0)
            fail("I-LOGIC-17", "weeds differ from the 60 searches", seed, tick, fishCount);
        for (size_t i = 0; i < processes.size(); ++i)
            if (std::memcmp(&processes[i], &before[i], sizeof processes[i]) != 0)
                fail("I-LOGIC-17", "the weed loop changed a process", seed, tick, long(i));
        for (const auto& w : port->mWeed) fishWeedHits += w.field_0xb8 > 0.05f;
        // the fish swim between ticks
        for (auto& p : processes) {
            p.actor.current.pos.x += random.range(-10, 10);
            p.actor.current.pos.z += random.range(-10, 10);
            if (random.below(4) == 0) p.actor.speedF = random.range(0.0f, 1.0f);
        }
    }
}
}  // namespace

// ---------------------------------------------------------------------------------------------
// I-LOGIC-19: exhibit insects (d_insect.h needsParticleDepth): the skipped depth peeks and the
// 64-slot peek queue (d_drawlist.cpp dDlst_peekZ_c::newData).
namespace peek {
struct dDlst_peekZ_c {
    struct dDlst_peekZ_entry {
        s16 x;
        s16 y;
        u32* dst;
    };
    dDlst_peekZ_c() { mCount = 0; }
    int newData(s16, s16, u32*);
    u8 mCount;
    dDlst_peekZ_entry mEntries[0x40];
};
#include "peekz_newdata.inc"
}  // namespace peek

namespace {
unsigned long long peekFrames, peekFullFrames, peekPlaceholders, peekOldFrames, peekOldChangedAnswers;

// One picture's depth peeks in draw order. Kind 0: an exhibit insect in Agitha's house outside a
// capture (the original never reads the answer; the port peeks with no destination,
// d_insect.h particleDepthDst, so the slot is still taken); kind 1: an insect elsewhere or in a
// capture; kind 2: any other peek (the lantern, the sun). Every peek must be taken or refused
// exactly as in the original, and the two queues must hold the same slots. Negative control
// (P40): the port before the fix skipped kind 0 altogether; it must be caught answering a later
// peek the original refuses.
void peekProperties(std::uint64_t seed) {
    Random random{seed * 0x2545F4914F6CDD1Dull + 19};
    peek::dDlst_peekZ_c original, port, oldPort;
    const unsigned requests = random.below(4) == 0 ? 60 + random.below(80) : random.below(70);
    u32 sink[256];
    bool fullBefore = false, oldChanged = false;
    for (unsigned i = 0; i < requests; ++i) {
        const unsigned kind = random.below(10) < 6 ? 0 : random.below(2) + 1;
        const s16 x = s16(random.below(640)) - 16, y = s16(random.below(480)) - 16;
        const bool fullNow = original.mCount >= 64;
        fullBefore |= fullNow;
        const int a = original.newData(x, y, &sink[i & 255]);
        const int b = port.newData(x, y, kind == 0 ? nullptr : &sink[i & 255]);
        if (a != b) fail("I-LOGIC-19", "a peek is taken or refused unlike the original", seed, i, a);
        if (kind == 0) {
            peekPlaceholders += b;
            continue;  // the old port skipped this peek
        }
        const int c = oldPort.newData(x, y, &sink[i & 255]);
        if (c != a) {
            oldChanged = true;
            ++peekOldChangedAnswers;
        }
    }
    if (port.mCount != original.mCount) fail("I-LOGIC-19", "queue length differs at the drain", seed, port.mCount, original.mCount);
    for (unsigned i = 0; i < port.mCount && i < original.mCount; ++i) {
        const auto& p = port.mEntries[i];
        const auto& o = original.mEntries[i];
        if (p.x != o.x || p.y != o.y || (p.dst != nullptr && p.dst != o.dst))
            fail("I-LOGIC-19", "a queue slot differs from the original's", seed, i, p.x);
    }
    ++peekFrames;
    peekFullFrames += fullBefore;
    peekOldFrames += oldChanged;
}
}  // namespace

// ---------------------------------------------------------------------------------------------
// I-LOGIC-20: the full-body animation blend (m_Do_ext.cpp mDoExt_MtxCalcAnmBlendTblOld::calc).
namespace blend {
typedef f32 Mtx[3][4];
struct Vec {
    f32 x, y, z;
};
struct S16Vec {
    s16 x, y, z;
};
struct J3DTransformInfo {
    Vec mScale;
    S16Vec mRotation;
    s16 pad;
    Vec mTranslate;
};
struct Quaternion {
    f32 x, y, z, w;
};
void JMAEulerToQuat(s16 x, s16 y, s16 z, Quaternion* q) {
    const f32 a = x * 0.0000958738f, b = y * 0.0000958738f, c = z * 0.0000958738f;
    q->x = std::sin(a) * std::cos(b);
    q->y = std::cos(a) * std::sin(b);
    q->z = std::sin(c);
    q->w = std::cos(a) * std::cos(c);
}
void JMAQuatLerp(const Quaternion* a, const Quaternion* b, f32 t, Quaternion* out) {
    Quaternion r{a->x + (b->x - a->x) * t, a->y + (b->y - a->y) * t, a->z + (b->z - a->z) * t, a->w + (b->w - a->w) * t};
    *out = r;
}
void mDoMtx_quat(Mtx m, const Quaternion* q) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) m[r][c] = q->x * (r + 1) + q->y * (c + 1) + q->z * r * c + q->w;
}
struct Output {
    Mtx m;
    J3DTransformInfo info;
};
std::vector<Output>* outputs;
void mDoExt_setJ3DData(Mtx m, const J3DTransformInfo* info, u16 jnt) {
    Output& o = (*outputs).at(jnt);
    std::memcpy(o.m, m, sizeof o.m);
    o.info = *info;
}
struct J3DModelData {
    u16 joints;
    u16 getJointNum() const { return joints; }
};
struct J3DModel {
    J3DModelData* data;
    J3DModelData* getModelData() { return data; }
};
struct J3DSys {
    J3DModel* model;
    const void* calc;
    void setCurrentMtxCalc(const void* c) { calc = c; }
    J3DModel* getModel() { return model; }
} j3dSys;
struct J3DJoint {
    u16 no;
    J3DTransformInfo rest;
    u16 getJntNo() const { return no; }
    J3DTransformInfo& getTransformInfo() { return rest; }
};
unsigned long long outOfRangeReads;
// A clip: field_0x1e tracks (J3D_ASSERT_RANGE in J3DAnimation.cpp: jointNo < field_0x1e). A read
// past them is what the console met; it is counted (the real table would be read past its end).
// restOf: the "rest clip" standing for a short clip in the original-path reference.
struct J3DAnmTransform {
    u16 field_0x1e;
    std::vector<J3DTransformInfo> table;
    std::vector<J3DJoint>* restOf = nullptr;
    void getTransform(u16 jnt, J3DTransformInfo* out) {
        if (restOf) {
            *out = restOf->at(jnt).rest;
            return;
        }
        if (jnt >= field_0x1e) {
            ++outOfRangeReads;
            std::memset(out, 0x7f, sizeof *out);
            return;
        }
        *out = table[jnt];
    }
};
struct J3DAnmRatio {
    J3DAnmTransform* anm;
    f32 ratio;
    J3DAnmTransform* getAnmTransform() { return anm; }
    f32 getRatio() { return ratio; }
};
struct OldFrame {
    std::vector<J3DTransformInfo> info;
    std::vector<Quaternion> quat;
    bool flag;
    f32 rate;
    u16 start, end;
    unsigned decrements = 0, flagsOn = 0;
    J3DTransformInfo* getOldFrameTransInfo(u16 j) { return &info.at(j); }
    Quaternion* getOldFrameQuaternion(u16 j) { return &quat.at(j); }
    bool getOldFrameFlg() { return flag; }
    f32 getOldFrameRate() { return rate; }
    u16 getOldFrameStartJoint() { return start; }
    u16 getOldFrameEndJoint() { return end; }
    void onOldFrameFlg() {
        flag = true;
        ++flagsOn;
    }
    void decOldFrameMorfCounter() { ++decrements; }
};
}  // namespace blend

namespace blend_port {
using namespace blend;
struct mDoExt_MtxCalcAnmBlendTblOld {
    int mNum;
    J3DAnmRatio* mAnmRatio;
    OldFrame* mOldFrame;
    J3DJoint* joint;
    J3DJoint* getJoint() { return joint; }
    void calc();
};
#define DUSK_TARGET_3DS 1
#include "blend_old_calc.inc"
#undef DUSK_TARGET_3DS
}  // namespace blend_port
namespace blend_original {
using namespace blend;
struct mDoExt_MtxCalcAnmBlendTblOld {
    int mNum;
    J3DAnmRatio* mAnmRatio;
    OldFrame* mOldFrame;
    J3DJoint* joint;
    J3DJoint* getJoint() { return joint; }
    void calc();
};
#include "blend_old_calc.inc"
}  // namespace blend_original

namespace {
unsigned long long blendCases, blendShortCases;

blend::J3DTransformInfo randomPose(Random& random) {
    blend::J3DTransformInfo t{};
    t.mScale = {random.range(0.5f, 2), random.range(0.5f, 2), random.range(0.5f, 2)};
    t.mRotation = {s16(random.next()), s16(random.next()), s16(random.next())};
    t.mTranslate = {random.range(-100, 100), random.range(-100, 100), random.range(-100, 100)};
    return t;
}

void blendProperties(std::uint64_t seed) {
    using namespace blend;
    Random random{seed * 0xBF58476D1CE4E5B9ull + 20};
    const u16 joints = u16(1 + random.below(90));
    std::vector<J3DJoint> rig(joints);
    for (u16 j = 0; j < joints; ++j) rig[j] = {j, randomPose(random)};
    J3DModelData data{joints};
    J3DModel model{&data};
    j3dSys.model = &model;
    const int clips = 1 + int(random.below(3));
    std::vector<J3DAnmTransform> anm(clips), reference(clips);
    std::vector<J3DAnmRatio> ratios(clips), referenceRatios(clips);
    bool anyShort = false;
    for (int i = 0; i < clips; ++i) {
        const unsigned shape = random.below(4);
        anm[i].field_0x1e = u16(shape == 0 ? random.below(joints) : joints + (shape == 1 ? random.below(8) : 0));
        anm[i].table.resize(anm[i].field_0x1e);
        for (auto& t : anm[i].table) t = randomPose(random);
        const bool shortClip = anm[i].field_0x1e < joints;
        reference[i] = anm[i];
        if (shortClip) reference[i].restOf = &rig;
        const bool null = i > 0 && random.below(5) == 0;
        anyShort |= shortClip && !null;
        const f32 r = random.unit();
        ratios[i] = {null ? nullptr : &anm[i], r};
        referenceRatios[i] = {null ? nullptr : &reference[i], r};
    }
    OldFrame frame{};
    frame.info.resize(joints);
    frame.quat.resize(joints);
    for (u16 j = 0; j < joints; ++j) {
        frame.info[j] = randomPose(random);
        frame.quat[j] = {random.unit(), random.unit(), random.unit(), random.unit()};
    }
    frame.flag = random.below(2);
    frame.rate = random.below(3) ? random.unit() : 0.0f;
    frame.start = u16(random.below(joints));
    frame.end = u16(random.below(joints + 1u));
    OldFrame referenceFrame = frame;
    std::vector<Output> got(joints), want(joints);
    const unsigned long long readsBefore = outOfRangeReads;
    for (u16 j = 0; j < joints; ++j) {
        blend_port::mDoExt_MtxCalcAnmBlendTblOld port{clips, ratios.data(), &frame, &rig[j]};
        outputs = &got;
        port.calc();
        blend_original::mDoExt_MtxCalcAnmBlendTblOld original{clips, referenceRatios.data(), &referenceFrame, &rig[j]};
        outputs = &want;
        original.calc();
    }
    ++blendCases;
    blendShortCases += anyShort;
    if (outOfRangeReads != readsBefore) fail("I-LOGIC-20", "a clip was read past its tracks", seed, (long long)(outOfRangeReads - readsBefore), joints);
    for (u16 j = 0; j < joints; ++j)
        if (std::memcmp(&got[j], &want[j], sizeof got[j]) != 0 ||
            std::memcmp(&frame.info[j], &referenceFrame.info[j], sizeof frame.info[j]) != 0 ||
            std::memcmp(&frame.quat[j], &referenceFrame.quat[j], sizeof frame.quat[j]) != 0) {
            fail("I-LOGIC-20", "blend differs from the original with short clips at rest", seed, j, joints);
            break;
        }
    if (frame.flag != referenceFrame.flag || frame.decrements != referenceFrame.decrements)
        fail("I-LOGIC-20", "old-frame bookkeeping differs", seed, frame.decrements, referenceFrame.decrements);
}
}  // namespace

// ---------------------------------------------------------------------------------------------
// I-LOGIC-22: JPABaseEmitter::loadTexture with a texture number past the emitter's list.
namespace jpa {
enum GXTexMapID { GX_TEXMAP0, GX_TEXMAP1, GX_TEXMAP2, GX_TEXMAP3 };
unsigned long long loads;
int loadedId;
struct JPATexture {
    int id;
    void load(GXTexMapID) {
        ++loads;
        loadedId = id;  // a null texture faults here (UBSan: member call on null)
    }
};
struct JPAResourceManager {
    u16 texRegNum;
    JPATexture** pTexAry;
    void load(u16 idx, GXTexMapID texMapID) { pTexAry[idx]->load(texMapID); }  // JPAResourceManager.h
};
struct JPAResource {
    u8 texNum;
    const u16* mpTDB1;  // exactly texNum entries: ASan reports any read past them
    u16 getTexIdx(u8 idx) { return mpTDB1[idx]; }
    u16 getUsrIdx() { return 7; }
};
struct JPAEmitterWork {
    JPAResourceManager* mpResMgr;
};
struct JPAEmitterManager {
    JPAEmitterWork* pWd;
};
}  // namespace jpa
namespace jpa_port {
using namespace jpa;
struct JPABaseEmitter {
    JPAResource* pRes;
    JPAEmitterManager* mpEmtrMgr;
    bool loadTexture(u8 no, GXTexMapID texMapID);
};
#define DUSK_TARGET_3DS 1
#include "jpa_load_texture.inc"
#undef DUSK_TARGET_3DS
}  // namespace jpa_port
namespace jpa_original {
using namespace jpa;
struct JPABaseEmitter {
    JPAResource* pRes;
    JPAEmitterManager* mpEmtrMgr;
    bool loadTexture(u8 no, GXTexMapID texMapID);
};
#include "jpa_load_texture.inc"
}  // namespace jpa_original

namespace {
unsigned long long jpaCases, jpaRefused;

void jpaProperties(std::uint64_t seed) {
    using namespace jpa;
    Random random{seed * 0x94D049BB133111EBull + 22};
    // Every texNum and texRegNum from 0 to 8, every texture number 0-255; tables and null
    // entries random per seed.
    for (unsigned texNum = 0; texNum <= 8; ++texNum)
        for (unsigned texRegNum = 0; texRegNum <= 8; ++texRegNum) {
            std::unique_ptr<u16[]> table(new u16[texNum]);
            for (unsigned i = 0; i < texNum; ++i) table[i] = u16(random.below(texRegNum + 3));
            std::vector<JPATexture> textures(texRegNum);
            std::unique_ptr<JPATexture*[]> ary(new JPATexture*[texRegNum]);
            for (unsigned i = 0; i < texRegNum; ++i) {
                textures[i].id = int(i) + 100;
                ary[i] = random.below(4) == 0 ? nullptr : &textures[i];
            }
            JPAResourceManager manager{u16(texRegNum), ary.get()};
            JPAEmitterWork work{&manager};
            JPAEmitterManager emitters{&work};
            JPAResource res{u8(texNum), table.get()};
            jpa_port::JPABaseEmitter port{&res, &emitters};
            jpa_original::JPABaseEmitter original{&res, &emitters};
            for (unsigned no = 0; no < 256; ++no) {
                const bool valid = no < texNum && table[no] < texRegNum && ary[table[no]] != nullptr;
                const unsigned long long before = loads;
                loadedId = -1;
                const bool ok = port.loadTexture(u8(no), GX_TEXMAP0);
                ++jpaCases;
                if (ok != valid || (loads - before) != (valid ? 1u : 0u))
                    fail("I-LOGIC-22", "load done outside a valid entry or refused on one", seed, no, texNum * 16 + texRegNum);
                if (valid && loadedId != ary[table[no]]->id) fail("I-LOGIC-22", "loaded the wrong texture", seed, no, loadedId);
                jpaRefused += !valid;
                if (valid) {  // the original path on the inputs where it is defined: same texture
                    const int portId = loadedId;
                    original.loadTexture(u8(no), GX_TEXMAP0);
                    if (loadedId != portId) fail("I-LOGIC-22", "differs from the original on a valid number", seed, no, loadedId);
                }
            }
        }
    if (particleReports > 8) fail("I-LOGIC-22", "more than 8 report lines", seed, particleReports, 8);
}
}  // namespace

// ---------------------------------------------------------------------------------------------
// I-LOGIC-23: a room background whose memory block is full (d_a_bg.cpp daBg_c::create).
namespace bg {
enum { cPhs_INIT_e = 0, cPhs_COMPLEATE_e = 4, cPhs_ERROR_e = 5 };
struct JKRHeap {
    bool live = true, game = false, block = false, adjusted = false;
    u32 getHeapSize() { return 0x1234; }
    void adjustSize() { adjusted = true; }
};
struct JKRExpHeap : JKRHeap {};
struct Case {
    bool roomBlock, solidOk, blockCreateOk, gameEntryOk, gameCreateOk;
    unsigned partial;  // parts a failing createHeap builds before it fails
};
Case scenario;
std::vector<std::unique_ptr<JKRHeap>> heaps;
JKRHeap* current;
JKRExpHeap roomBlock;
unsigned gameTries, createCalls, clears;
JKRHeap* mDoExt_getCurrentHeap() { return current; }
void mDoExt_setCurrentHeap(JKRHeap* h) { current = h; }
JKRHeap* JKRCreateSolidHeap(int, JKRHeap*, bool) {
    if (!scenario.solidOk) return NULL;
    heaps.push_back(std::make_unique<JKRHeap>());
    heaps.back()->block = true;
    return heaps.back().get();
}
void mDoExt_destroySolidHeap(JKRHeap* h) { h->live = false; }
struct dStage_roomControl_c {
    static JKRExpHeap* getMemoryBlock(int) { return scenario.roomBlock ? &roomBlock : NULL; }
};
struct fopAc_ac_c {
    JKRHeap* heap = NULL;
};
void clearBgMaterialAnm(const char*, JKRHeap*) { ++clears; }
using heapCallbackFunc = int (*)(fopAc_ac_c*);
// fopAcM_entrySolidHeap (f_op_actor_mng.cpp): a heap from the game heap, the callback with it as
// the current heap, the heap kept on success and destroyed on failure.
bool fopAcM_entrySolidHeap(fopAc_ac_c* actor, heapCallbackFunc callback, u32) {
    ++gameTries;
    if (!scenario.gameEntryOk) return false;
    heaps.push_back(std::make_unique<JKRHeap>());
    JKRHeap* heap = heaps.back().get();
    heap->game = true;
    JKRHeap* old = current;
    current = heap;
    const int ok = callback(actor);
    current = old;
    if (!ok) {
        heap->live = false;
        return false;
    }
    actor->heap = heap;
    return true;
}
}  // namespace bg

#define BG_CLASS                                                                               \
    struct daBg_c : fopAc_ac_c {                                                               \
        JKRHeap* parts[6];                                                                     \
        int createHeap() {                                                                     \
            ++createCalls;                                                                     \
            const bool ok = current->game ? scenario.gameCreateOk : scenario.blockCreateOk;    \
            const unsigned built = ok ? 6 : scenario.partial;                                  \
            for (unsigned i = 0; i < built; ++i) parts[i] = current;                           \
            return ok ? 1 : 0;                                                                 \
        }                                                                                      \
        const char* setArcName() { return "R00_00"; }                                          \
        int createPart(int roomNo);                                                            \
    };
namespace bg_port {
using namespace bg;
BG_CLASS
#define DUSK_TARGET_3DS 1
#include "bg_check_create_heap.inc"
int daBg_c::createPart(int roomNo) {
#include "bg_create_heap.inc"
    return cPhs_COMPLEATE_e;
}
#undef DUSK_TARGET_3DS
}  // namespace bg_port
namespace bg_original {
using namespace bg;
BG_CLASS
#include "bg_check_create_heap.inc"
int daBg_c::createPart(int roomNo) {
#include "bg_create_heap.inc"
    return cPhs_COMPLEATE_e;
}
}  // namespace bg_original

namespace {
unsigned long long bgCases;

template <class Actor>
int runBg(Actor& actor, unsigned& tries) {
    using namespace bg;
    static JKRHeap start;
    current = &start;
    gameTries = 0;
    for (auto& p : actor.parts) p = NULL;
    const int result = actor.createPart(3);
    if (current != &start) fail("I-LOGIC-23", "current heap not restored", 0, result, 0);
    tries = gameTries;
    return result;
}

void bgDomain() {
    using namespace bg;
    // The whole domain: block present, block heap made, models fit the block, a game heap given,
    // models fit it, and how many parts a failing attempt built first.
    for (unsigned bits = 0; bits < 32; ++bits)
        for (unsigned partial = 0; partial < 6; ++partial) {
            scenario = {bool(bits & 1), bool(bits & 2), bool(bits & 4), bool(bits & 8), bool(bits & 16), partial};
            heaps.clear();
            const bool blockBuilt = scenario.roomBlock && scenario.solidOk && scenario.blockCreateOk;
            const bool gameBuilt = scenario.gameEntryOk && scenario.gameCreateOk;
            bg_port::daBg_c port{};
            unsigned portTries = 0, originalTries = 0;
            const int a = runBg(port, portTries);
            ++bgCases;
            const bool portOk = a == cPhs_COMPLEATE_e;
            if (portOk != (blockBuilt || gameBuilt)) fail("I-LOGIC-23", "background missing although a heap could hold it", bits, a, partial);
            if (portTries != (blockBuilt ? 0u : 1u)) fail("I-LOGIC-23", "game heap not tried exactly once after the block failed", bits, portTries, partial);
            if (port.heap != NULL && !port.heap->live) fail("I-LOGIC-23", "actor left on a destroyed heap", bits, a, partial);
            if (portOk)
                for (JKRHeap* p : port.parts)
                    if (p != port.heap) fail("I-LOGIC-23", "a part lives outside the actor's heap", bits, a, partial);
            if (portOk && port.heap->block && !port.heap->adjusted) fail("I-LOGIC-23", "block heap not adjusted", bits, a, partial);
            bg_original::daBg_c original{};
            const int b = runBg(original, originalTries);
            const bool originalOk = b == cPhs_COMPLEATE_e;
            // Where the original builds the background, the port builds the same one the same way.
            if (originalOk && (!portOk || port.heap->game != original.heap->game || portTries != originalTries))
                fail("I-LOGIC-23", "differs from the original where the original succeeds", bits, a, b);
        }
}
}  // namespace

// ---------------------------------------------------------------------------------------------
// I-LOGIC-24: the ranch timer digits (d_timer.cpp changeNumberTexture).
namespace timer {
struct ResTIMG {
    u8 numColors;
    u8 indexTexture;
    int archive, digit;
};
struct JKRFileLoader;
template <class T>
struct JSULink {
    int slot;
};
template <class T>
struct JSUList {
    std::vector<JSULink<T>*> links;
    JSULink<T>* getFirst() { return links.empty() ? NULL : links.front(); }
    u32 getNumLinks() { return u32(links.size()); }
};
// Mounted archives: a fixed pool of archive objects (an unmounted one may be mounted again at
// the same address: the A-B-A case). Volumes are prepended as JKRMemArchive/JKRDvdArchive do.
struct Archive {
    JSULink<JKRFileLoader> link;
    bool mounted = false, used = false;
    ResTIMG images[10];
    bool has[10];
};
constexpr int kArchives = 48;
Archive pool[kArchives];
JSUList<JKRFileLoader> volumes;
unsigned long long lookups, archiveReads, stores;
struct JKRFileLoader {
    static JSUList<JKRFileLoader>& getVolumeList() { return volumes; }
    static u32 sVolumeListChanges;  // JKR_NOTE_VOLUME_LIST_CHANGE after every prepend and remove
};
u32 JKRFileLoader::sVolumeListChanges = 0;
// I-THR-23: the list lock of the game; this model runs one thread, so the guard does nothing here.
#define JKR_VOLUME_LIST_GUARD() ((void)0)
// Negative control (P41): with the counter never moving, the cache is keyed by the list's head and
// length only, which is the port before the fix.
bool frozenChanges = false;
void noteVolumeListChange() {
    if (!frozenChanges) ++JKRFileLoader::sVolumeListChanges;
}
const char* names[10] = {"n0", "n1", "n2", "n3", "n4", "n5", "n6", "n7", "n8", "n9"};
struct J2DScreen {
    static void* getNameResource(const char* name) {  // JKRGetNameResource: volumes in list order
        ++lookups;
        const int digit = name[1] - '0';
        for (auto* link : volumes.links) {
            Archive& a = pool[link->slot];
            if (a.has[digit]) return &a.images[digit];
        }
        return NULL;
    }
};
struct Main2D {
    void* getResource(u32, const char*) {
        ++archiveReads;
        return NULL;
    }
} main2D;
Main2D* dComIfGp_getMain2DArchive() { return &main2D; }
struct JUTTexture {
    const ResTIMG* info;
    const ResTIMG* getTexInfo() { return info; }
    void storeTIMG(const ResTIMG* img, u8) {
        info = img;
        ++stores;
    }
};
struct J2DPane {
    virtual ~J2DPane() = default;
};
struct J2DPicture : J2DPane {
    u8 mTextureNum = 1;
    JUTTexture texture{};
    u8 getTextureCount() { return mTextureNum; }
    JUTTexture* getTexture(u8) { return &texture; }
    const ResTIMG* changeTexture(const ResTIMG* img, u8 texIndex) {  // J2DPicture.cpp
        if (texIndex > mTextureNum || 2 <= texIndex || img == NULL) return NULL;
        const ResTIMG* result = getTexture(texIndex)->getTexInfo();
        getTexture(texIndex)->storeTIMG(img, 0);
        return result;
    }
    const ResTIMG* changeTexture(const char* name, u8 texIndex) {
        return changeTexture((ResTIMG*)J2DScreen::getNameResource(name), texIndex);
    }
};
}  // namespace timer
#define TIMER_CLASS                                                     \
    struct dDlst_TimerScrnDraw_c {                                      \
        void changeNumberTexture(J2DPane* i_pane, int i_num);           \
        static const char* getNumber(int i) { return timer::names[i]; } \
    };
namespace timer_port {
using namespace timer;
TIMER_CLASS
#define DUSK_TARGET_3DS 1
#include "timer_number.inc"
#undef DUSK_TARGET_3DS
void resetCache() {
    std::memset(sNumberImages, 0, sizeof sNumberImages);
    sNumberVolumesHead = NULL;
    sNumberVolumesCount = 0;
    sNumberVolumesChanges = 0;
}
}  // namespace timer_port
namespace timer_original {
using namespace timer;
TIMER_CLASS
#include "timer_number.inc"
}  // namespace timer_original

namespace {
unsigned long long timerCalls, timerSkips, timerReuseCalls, timerOldCalls, timerOldDiffs;

void timerProperties(std::uint64_t seed, bool reuseAddresses, bool oldKey = false) {
    using namespace timer;
    frozenChanges = oldKey;
    Random random{seed * 0x7FB5D329728EA185ull + 24};
    for (int a = 0; a < kArchives; ++a) {
        pool[a].link.slot = a;
        pool[a].mounted = a == 0;
        pool[a].used = a == 0;
        for (int d = 0; d < 10; ++d) {
            pool[a].has[d] = a == 0 || random.below(10) < 3;
            pool[a].images[d] = {u8(a % 4 == 3 ? 16 : 0), u8(a % 4 == 3), a, d};  // some indexed images
        }
    }
    volumes.links = {&pool[0].link};  // the main 2D archive: mounted first, never unmounted
    timer_port::resetCache();
    timer_port::dDlst_TimerScrnDraw_c portTimer;
    timer_original::dDlst_TimerScrnDraw_c originalTimer;
    J2DPicture port[12], original[12];
    int lastFreed = -1;
    int digits[12] = {};
    for (unsigned tick = 0; tick < 400; ++tick) {
        // archives come and go between two timer updates (rooms, actors' object archives)
        for (unsigned op = random.below(8) == 0 ? 1 + random.below(3) : 0; op; --op) {
            if (random.below(2) && volumes.links.size() > 1) {
                const size_t at = random.below(unsigned(volumes.links.size() - 1));  // any but the main archive
                lastFreed = volumes.links[at]->slot;
                pool[lastFreed].mounted = false;
                volumes.links.erase(volumes.links.begin() + long(at));
                noteVolumeListChange();
            } else {
                // A-B-A: a new archive object built where the last unmounted one was
                int slot = reuseAddresses && lastFreed >= 0 && !pool[lastFreed].mounted ? lastFreed : -1;
                for (int a = 1; a < kArchives && slot < 0; ++a)
                    if (!pool[a].used) slot = a;
                if (slot < 0) continue;
                pool[slot].mounted = pool[slot].used = true;
                for (int d = 0; d < 10; ++d) {
                    pool[slot].has[d] = random.below(10) < 3;
                    pool[slot].images[d].digit = d + 10 * int(tick + 1);  // new contents
                }
                volumes.links.insert(volumes.links.begin(), &pool[slot].link);
                noteVolumeListChange();
            }
        }
        // the remaining time counts down; a few digits change per tick
        for (int p = 0; p < 12; ++p)
            if (random.below(p < 4 ? 40 : 3) == 0) digits[p] = int(random.below(10));
        for (int p = 0; p < 12; ++p) {
            const unsigned long long storesBefore = stores, readsBefore = archiveReads;
            portTimer.changeNumberTexture(&port[p], digits[p]);
            const unsigned long long portStores = stores - storesBefore, portReads = archiveReads - readsBefore;
            originalTimer.changeNumberTexture(&original[p], digits[p]);
            const ResTIMG* shown = port[p].texture.info;
            const ResTIMG* want = original[p].texture.info;
            const bool differs = shown != want || (shown && std::memcmp(shown, want, sizeof *shown) != 0);
            if (oldKey) {
                ++timerOldCalls;
                timerOldDiffs += differs;
                continue;
            }
            ++timerCalls;
            timerSkips += !portStores;
            timerReuseCalls += reuseAddresses;
            if (differs)
                fail("I-LOGIC-24", reuseAddresses ? "cached digit image kept after an archive was unmounted and another mounted at "
                                                    "its address" : "timer digit differs from the original", seed, tick, p);
            if (portStores && !portReads) fail("I-LOGIC-24", "a store without the original's archive read", seed, tick, p);
            if (!portStores && shown && shown->numColors != 0) fail("I-LOGIC-24", "an indexed digit was not stored again", seed, tick, p);
        }
    }
}

// Lookups of the port alone: at most one per digit image while the volume list is unchanged.
void timerLookupBound(std::uint64_t seed) {
    using namespace timer;
    Random random{seed + 2424};
    for (int a = 0; a < kArchives; ++a) {
        pool[a].link.slot = a;
        pool[a].mounted = a == 0;
        for (int d = 0; d < 10; ++d) {
            pool[a].has[d] = true;
            pool[a].images[d] = {0, 0, a, d};
        }
    }
    volumes.links = {&pool[0].link};
    timer_port::resetCache();
    timer_port::dDlst_TimerScrnDraw_c portTimer;
    J2DPicture pictures[12];
    const unsigned long long before = lookups, storesBefore = stores;
    unsigned changes = 0;
    int digits[12] = {};
    for (unsigned tick = 0; tick < 300; ++tick)
        for (int p = 0; p < 12; ++p) {
            if (random.below(5) == 0) {
                const int d = int(random.below(10));
                changes += d != digits[p] || tick == 0;
                digits[p] = d;
            } else
                changes += tick == 0;
            portTimer.changeNumberTexture(&pictures[p], digits[p]);
        }
    if (lookups - before > 10) fail("I-LOGIC-24", "more than one lookup per digit image", seed, (long long)(lookups - before), 10);
    if (stores - storesBefore > changes) fail("I-LOGIC-24", "an unchanged digit was stored again", seed, (long long)(stores - storesBefore), changes);
}
}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 400;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        for (int i = 0; i < 10; ++i) zantProperties(seed * 16 + i);
        fishProperties(seed);
        for (int i = 0; i < 20; ++i) peekProperties(seed * 32 + i);
        for (int i = 0; i < 5; ++i) blendProperties(seed * 8 + i);
        if (seed <= 40) jpaProperties(seed);
        timerProperties(seed, false);
        timerProperties(seed, true);
        timerProperties(seed, true, true);
        timerLookupBound(seed);
    }
    bgDomain();
    if (zantGiveUps && zantGaveUp != 1) fail("I-LOGIC-15", "give-up log count", 0, zantGaveUp, 1);
    std::printf("I-LOGIC-15 zant ground: %llu worlds (%llu give-ups, %llu legal searches past 2000), %u give-up log line\n",
                zantCases, zantGiveUps, zantLongLegal, zantGaveUp);
    std::printf("I-LOGIC-17 fishing weeds: %llu ticks x 60 weeds equal to the 60 searches (%llu with more than 64 fish), %llu weed hits\n",
                fishTicks, fishFullLists, fishWeedHits);
    if (peekOldChangedAnswers == 0) fail("I-LOGIC-19", "negative control: the old port (skipped peeks take no slot) was not caught", 0, 0, 0);
    std::printf("I-LOGIC-19 peek queue: %llu pictures (%llu with a full original queue, %llu placeholder slots), every peek taken or "
                "refused as in the original; negative control (old port, no placeholder): %llu later peeks answered only by it in "
                "%llu pictures\n", peekFrames, peekFullFrames, peekPlaceholders, peekOldChangedAnswers, peekOldFrames);
    std::printf("I-LOGIC-20 blend: %llu rigs (%llu with a short clip), %llu reads past a clip\n", blendCases, blendShortCases, blend::outOfRangeReads);
    std::printf("I-LOGIC-22 particle textures: %llu loads (%llu refused), %u report lines\n", jpaCases, jpaRefused, particleReports);
    std::printf("I-LOGIC-23 room background: %llu cases of the whole 32 x 6 domain\n", bgCases);
    if (timerOldDiffs == 0) fail("I-LOGIC-24", "negative control: the old key (list head and length) was not caught", 0, 0, 0);
    std::printf("I-LOGIC-24 timer digits: %llu calls (%llu without a store); %llu with fresh archive addresses and %llu with reused "
                "addresses, all equal to the original; negative control (old key, list head and length): %llu of %llu calls differ\n",
                timerCalls, timerSkips, timerCalls - timerReuseCalls, timerReuseCalls, timerOldDiffs, timerOldCalls);
    std::printf("logic rows properties: %d counterexamples, %llu known counterexamples (I-LOGIC-19 peek queue %llu pictures, "
                "I-LOGIC-24 archive address reuse %llu calls)\n", failures, known, knownPeek, knownTimer);
    return failures ? 1 : 0;
}
