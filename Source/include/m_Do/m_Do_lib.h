#ifndef M_DO_M_DO_LIB_H
#define M_DO_M_DO_LIB_H

#include "JSystem/J3DU/J3DUClipper.h"

#if TARGET_PC
#include "helpers/gx_helper.h"
#endif

typedef struct Vec Vec;
struct ResTIMG;

struct mDoLib_clipper {
    static void setup(f32, f32, f32, f32);

    static void changeFar(f32 far_) {
        mClipper.setFar(far_);
        mClipper.calcViewFrustum();
    }

    static int clip(const Mtx m, const Vec* param_1, const Vec* param_2) {
        return mClipper.clip(m, (Vec*)param_1, (Vec*)param_2);
    }

    static s32 clip(const Mtx m, Vec param_1, f32 param_2) {
        return mClipper.clip(m, param_1, param_2);
    }

    static f32 getFar() { return mSystemFar; }
#if defined(DUSK_TARGET_3DS)
    // For models that previously drew out to the projection's far plane.
    static J3DUClipper withFar(f32 projectionFar) {
        J3DUClipper view = mClipper;
        view.setFar(projectionFar);
        return view;
    }
#endif
    static f32 getFovyRate() { return mFovyRate; }
    
    static void resetFar() {
        mClipper.setFar(mSystemFar);
        mClipper.calcViewFrustum();
    }

    static DUSK_GAME_DATA J3DUClipper mClipper;
    static DUSK_GAME_DATA f32 mSystemFar;
    static DUSK_GAME_DATA f32 mFovyRate;
};

#if defined(DUSK_TARGET_3DS)
// P63 (logic.txt nodrawtick): mDoLib_clipper's calls on a private copy of the
// clipper, for the actors' not-drawn test on a logic tick that enters no draw
// lists (fopAc_LogicOnlyNotDrawn, f_op_actor.cpp). The draw phase's changes
// of the far plane are followed in the copy, so the global clipper is never
// written. changeFar and resetFar leave out calcViewFrustum: the four side
// planes it makes read only the fovy, the aspect and the near distance, which
// the copy keeps, so they come out the same.
struct mDoLib_logicClipper {
    J3DUClipper clipper;
    void changeFar(f32 far_) { clipper.setFar(far_); }
    void resetFar() { clipper.setFar(mDoLib_clipper::getFar()); }
    int clip(const Mtx m, const Vec* param_1, const Vec* param_2) {
        return clipper.clip(m, (Vec*)param_1, (Vec*)param_2);
    }
    s32 clip(const Mtx m, Vec param_1, f32 param_2) { return clipper.clip(m, param_1, param_2); }
};
#endif

void mDoLib_project(Vec* src, Vec* dst);
u32 mDoLib_setResTimgObj(ResTIMG const* res, TGXTexObj* o_texObj, u32 tlut_name,
                         TGXTlutObj* o_tlutObj);
#if defined(DUSK_TARGET_3DS)
// A GX texture object initialized directly over an archive BTI: keep the
// native copy of that image for the archive's lifetime (render owner only).
void mDoLib_retainNativeTexture(const ResTIMG* i_img, const void* i_texObj);
#endif
void mDoLib_pos2camera(Vec* src, Vec* dst);

#if PLATFORM_WII
void mDoLib_2Dto3D(f32, f32, f32, Vec*);
#endif

#endif /* M_DO_M_DO_LIB_H */
