#ifndef D_NATIVE_CROWD_H
#define D_NATIVE_CROWD_H

// Native New 3DS, features::crowdJoints (perf_features.hpp, features.txt
// crowd=0|1): the joints of Castle Town's crowd (NPC_PASSER, NPC_PASSER2) are
// made only for a picture that draws the walker.
//
// The original makes every walker's joint matrices on every logic tick
// (setBaseMtx: modelCalc, then setAttention reads joint 3 or 6 for eyePos).
// Console, Alpha 24 tour: 74 walkers in the square cost 10.7 ms per tick, 60 %
// of it in j3d.calc, two thirds of that on ticks no picture shows, and about 15
// of the 74 are drawn at all. With the rule a walker's calc waits: it is made
// in its draw method, which runs only on a drawing tick and only for a walker
// that is not culled, from the same base matrix and animation frame the
// execute left, so a drawn walker is the same as before.
//
// Never while a blend runs (mCurMorf < 1: each calc of a blend lerps from the
// pose the previous one kept). A blend that starts after resting starts from
// the pose the missed calc would have kept: the animation's transforms at the
// frame of the last tick, made at setAnm (mDoExt_McaMorfSO::nativeStorePose)
// before the new animation replaces the old one. The walkers' morphs have no
// joint callbacks and call setAnm before play in their execute, which is what
// that needs. Not while an event runs (a cutscene may read any actor).
//
// What differs, and only while a walker rests:
// - eyePos follows the walker's base matrix (position and facing) with the
//   head's offset from its last calc instead of the head's animated place
//   (a few units of walk-cycle bobbing). Readers: the walker's voice position
//   (Z2CreatureCitizen) and the twilight spirit flame, which is drawn after
//   the draw method made the calc. attention_info.position and the collider
//   come from current.pos, as before.
// - Its joint matrices stay those of its last calc; nothing else reads them.

#include "JSystem/JMath/JMath.h"
#include "d/d_native_logic.h"
#include "f_op/f_op_actor.h"
#include "m_Do/m_Do_ext.h"

namespace dNativeCrowd {

enum : u8 {
    kNever = 0,     // no calc made yet: the eye offset is unknown
    kMade = 1,      // matrices and kept pose are those of this tick
    kResting = 2,   // the calc of this tick (and maybe earlier ones) waits
    kPoseKept = 3,  // resting, but setAnm kept the pose the missed calc would have
};

// The switch, asked at each decision so it can change between two pictures;
// the verify mode (logic.txt crowd=2); whether an event runs; and the checks
// of the verify mode (d_a_npc_cd2.cpp).
bool on();
bool verify();
bool eventRunning();
void checkPose(mDoExt_McaMorfSO* morf);
void checkDrawCalc(mDoExt_McaMorfSO* morf);

// The head's offset in the base matrix's frame (rigid: rotation about Y and a
// translation), kept at each calc, and eyePos from it for a resting tick.
inline void keepEye(MtxP base, const cXyz& eye, cXyz& local) {
    const f32 dx = eye.x - base[0][3], dy = eye.y - base[1][3], dz = eye.z - base[2][3];
    local.x = base[0][0] * dx + base[1][0] * dy + base[2][0] * dz;
    local.y = base[0][1] * dx + base[1][1] * dy + base[2][1] * dz;
    local.z = base[0][2] * dx + base[1][2] * dy + base[2][2] * dz;
}
inline void estimateEye(MtxP base, const cXyz& local, cXyz& eye) {
    eye.x = base[0][0] * local.x + base[0][1] * local.y + base[0][2] * local.z + base[0][3];
    eye.y = base[1][0] * local.x + base[1][1] * local.y + base[1][2] * local.z + base[1][3];
    eye.z = base[2][0] * local.x + base[2][1] * local.y + base[2][2] * local.z + base[2][3];
}

// Where the walker's setBaseMtx makes the joints (modelCalc, setAttention),
// after its base matrix is set: true when this tick's calc waits (eyePos and
// the attention point are then set from the base matrix). In verify mode the
// rule's state follows the same steps but the walker makes the calc anyway.
template <class Walker>
bool rest(Walker* w, int type) {
    mDoExt_McaMorfSO* morf = w->mpMorf;
    if (w->mNativeJoints == kNever || morf->getMorfRatio() < 1.0f || morf->nativeHasCallbacks() || !on() ||
        eventRunning())
    {
        return false;
    }
    w->mNativeJoints = kResting;
    if (verify()) {
        w->mNativeVerifyTick = 1;
        return false;
    }
    w->setAttention(type);
    estimateEye(morf->getModel()->getBaseTRMtx(), w->mNativeEyeLocal, w->eyePos);
    dNativeLogic::census.crowdRested++;
    return true;
}
// After the walker made the joints and eyePos in its execute.
template <class Walker>
void made(Walker* w) {
    MtxP base = w->mpMorf->getModel()->getBaseTRMtx();
    if (w->mNativeVerifyTick) {
        // Verify: a calc the rule leaves out. The estimate it would give
        // against the true eyePos; the offset stays the one of its last calc.
        w->mNativeVerifyTick = 0;
        cXyz guess;
        estimateEye(base, w->mNativeEyeLocal, guess);
        const f32 dx = guess.x - w->eyePos.x, dy = guess.y - w->eyePos.y, dz = guess.z - w->eyePos.z;
        const f32 error = JMAFastSqrt(dx * dx + dy * dy + dz * dz);
        dNativeLogic::census.crowdEyeChecks++;
        dNativeLogic::census.crowdEyeErrorSum += error;
        if (error > dNativeLogic::census.crowdEyeErrorMax) {
            dNativeLogic::census.crowdEyeErrorMax = error;
        }
        dNativeLogic::census.crowdRested++;
        return;
    }
    keepEye(base, w->eyePos, w->mNativeEyeLocal);
    w->mNativeJoints = kMade;
    dNativeLogic::census.crowdMade++;
}
// First thing of the walker's draw method: the calc that waited.
template <class Walker>
void forDraw(Walker* w, int type) {
    if (w->mNativeJoints != kResting && w->mNativeJoints != kPoseKept) {
        return;
    }
    if (verify()) {
        checkDrawCalc(w->mpMorf);
    } else {
        w->mpMorf->modelCalc();
    }
    w->setAttention(type);
    keepEye(w->mpMorf->getModel()->getBaseTRMtx(), w->eyePos, w->mNativeEyeLocal);
    w->mNativeJoints = kMade;
    dNativeLogic::census.crowdMade++;
    dNativeLogic::census.crowdMadeInDraw++;
}
// Verify, first thing of the walker's execute: on every tick the rule would
// still be resting from, the pose its catch-up would keep against the one the
// original's calc of the last tick kept (the frame has not moved yet).
template <class Walker>
void beforeExecute(Walker* w) {
    if (w->mNativeJoints == kResting && verify()) {
        checkPose(w->mpMorf);
    }
}
// In the walker's setAnm, before the morph takes another animation: a blend
// starts from the pose the last calc kept, which a resting tick did not make.
template <class Walker>
void beforeSetAnm(Walker* w) {
    if (w->mNativeJoints != kResting) {
        return;
    }
    if (verify()) {
        checkPose(w->mpMorf);
    } else if (!w->mpMorf->nativeStorePose()) {
        return;
    }
    w->mNativeJoints = kPoseKept;
    dNativeLogic::census.crowdPosesKept++;
}

}  // namespace dNativeCrowd

#endif /* D_NATIVE_CROWD_H */
