#include "helpers/platform_features.h"
#include "JSystem/JSystem.h" // IWYU pragma: keep

#include "JSystem/JParticle/JPABaseShape.h"
#include "JSystem/JKernel/JKRHeap.h"
#include "JSystem/JParticle/JPAParticle.h"
#include "JSystem/JParticle/JPAEmitter.h"
#include "JSystem/JParticle/JPAResourceManager.h"
#include "JSystem/JMath/JMATrigonometric.h"
#include <mtx.h>
#include <gx.h>

#if TARGET_PC
#include "dusk/interp/particle.h"

#if !defined(DUSK_TARGET_3DS)
#include <tracy/Tracy.hpp>
#else
#include <cmath>
#include <cstring>
#include "../../../../platforms/3ds/runtime/gx_stream.hpp"
#endif
#endif

#if TARGET_PC
#define JPA_DRAW_CTX_PARAM , ParticleDrawCtx* ctx

namespace {
GXColor emitter_prm_color(JPAEmitterWorkData* work) {
    JPABaseEmitter* emtr = work->mpEmtr;
    GXColor prm = emtr->mPrmClr;
    prm.r = COLOR_MULTI(prm.r, emtr->mGlobalPrmClr.r);
    prm.g = COLOR_MULTI(prm.g, emtr->mGlobalPrmClr.g);
    prm.b = COLOR_MULTI(prm.b, emtr->mGlobalPrmClr.b);
    prm.a = COLOR_MULTI(prm.a, emtr->mGlobalPrmClr.a);
    return prm;
}

GXColor emitter_env_color(JPAEmitterWorkData* work) {
    JPABaseEmitter* emtr = work->mpEmtr;
    GXColor env = emtr->mEnvClr;
    env.r = COLOR_MULTI(env.r, emtr->mGlobalEnvClr.r);
    env.g = COLOR_MULTI(env.g, emtr->mGlobalEnvClr.g);
    env.b = COLOR_MULTI(env.b, emtr->mGlobalEnvClr.b);
    return env;
}
}  // namespace
#else
#define JPA_DRAW_CTX_PARAM
#endif

void JPASetPointSize(JPAEmitterWorkData* work) {
    GXSetPointSize((u8)(25.0f * work->mGlobalPtclScl.x), GX_TO_ONE);
}

void JPASetLineWidth(JPAEmitterWorkData* work) {
    GXSetLineWidth((u8)(25.0f * work->mGlobalPtclScl.x), GX_TO_ONE);
}

void JPASetPointSize(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
    GXSetPointSize((u8)(ptcl->mParticleScaleX * (25.0f * work->mGlobalPtclScl.x)), GX_TO_ONE);
}

void JPASetLineWidth(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
    GXSetLineWidth((u8)(ptcl->mParticleScaleX * (25.0f * work->mGlobalPtclScl.x)), GX_TO_ONE);
}

void JPARegistPrm(JPAEmitterWorkData* work) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JPABaseEmitter* emtr = work->mpEmtr;
    GXColor prm = emtr->mPrmClr;
    prm.r = COLOR_MULTI(prm.r, emtr->mGlobalPrmClr.r);
    prm.g = COLOR_MULTI(prm.g, emtr->mGlobalPrmClr.g);
    prm.b = COLOR_MULTI(prm.b, emtr->mGlobalPrmClr.b);
    prm.a = COLOR_MULTI(prm.a, emtr->mGlobalPrmClr.a);
    GXSetTevColor(GX_TEVREG0, prm);
}

void JPARegistEnv(JPAEmitterWorkData* work) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JPABaseEmitter* emtr = work->mpEmtr;
    GXColor env = emtr->mEnvClr;
    env.r = COLOR_MULTI(env.r, emtr->mGlobalEnvClr.r);
    env.g = COLOR_MULTI(env.g, emtr->mGlobalEnvClr.g);
    env.b = COLOR_MULTI(env.b, emtr->mGlobalEnvClr.b);
    GXSetTevColor(GX_TEVREG1, env);
}

void JPARegistPrmEnv(JPAEmitterWorkData* work) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JPABaseEmitter* emtr = work->mpEmtr;
    GXColor prm = emtr->mPrmClr;
    GXColor env = emtr->mEnvClr;
    prm.r = COLOR_MULTI(prm.r, emtr->mGlobalPrmClr.r);
    prm.g = COLOR_MULTI(prm.g, emtr->mGlobalPrmClr.g);
    prm.b = COLOR_MULTI(prm.b, emtr->mGlobalPrmClr.b);
    prm.a = COLOR_MULTI(prm.a, emtr->mGlobalPrmClr.a);
    env.r = COLOR_MULTI(env.r, emtr->mGlobalEnvClr.r);
    env.g = COLOR_MULTI(env.g, emtr->mGlobalEnvClr.g);
    env.b = COLOR_MULTI(env.b, emtr->mGlobalEnvClr.b);
    GXSetTevColor(GX_TEVREG0, prm);
    GXSetTevColor(GX_TEVREG1, env);
}

void JPARegistAlpha(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JPABaseEmitter* emtr = work->mpEmtr;
    GXColor prm = emtr->mPrmClr;
    prm.r = COLOR_MULTI(prm.r, emtr->mGlobalPrmClr.r);
    prm.g = COLOR_MULTI(prm.g, emtr->mGlobalPrmClr.g);
    prm.b = COLOR_MULTI(prm.b, emtr->mGlobalPrmClr.b);
    prm.a = COLOR_MULTI(prm.a, emtr->mGlobalPrmClr.a);
    prm.a = COLOR_MULTI(prm.a, ptcl->mPrmColorAlphaAnm);
#if TARGET_PC
    if (ctx->batch) {
        ctx->clr0 = prm;
        if (ctx->useClr1) {
            ctx->clr1 = emitter_env_color(work);
        }
        return;
    }
#endif
    GXSetTevColor(GX_TEVREG0, prm);
}

void JPARegistPrmAlpha(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JPABaseEmitter* emtr = work->mpEmtr;
    GXColor prm = ptcl->mPrmClr;
    prm.r = COLOR_MULTI(prm.r, emtr->mGlobalPrmClr.r);
    prm.g = COLOR_MULTI(prm.g, emtr->mGlobalPrmClr.g);
    prm.b = COLOR_MULTI(prm.b, emtr->mGlobalPrmClr.b);
    prm.a = COLOR_MULTI(prm.a, emtr->mGlobalPrmClr.a);
    prm.a = COLOR_MULTI(prm.a, ptcl->mPrmColorAlphaAnm);
#if TARGET_PC
    if (ctx->batch) {
        ctx->clr0 = prm;
        if (ctx->useClr1) {
            ctx->clr1 = emitter_env_color(work);
        }
        return;
    }
#endif
    GXSetTevColor(GX_TEVREG0, prm);
}

void JPARegistPrmAlphaEnv(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JPABaseEmitter* emtr = work->mpEmtr;
    GXColor prm = ptcl->mPrmClr;
    GXColor env = ptcl->mEnvClr;
    prm.r = COLOR_MULTI(prm.r, emtr->mGlobalPrmClr.r);
    prm.g = COLOR_MULTI(prm.g, emtr->mGlobalPrmClr.g);
    prm.b = COLOR_MULTI(prm.b, emtr->mGlobalPrmClr.b);
    prm.a = COLOR_MULTI(prm.a, emtr->mGlobalPrmClr.a);
    prm.a = COLOR_MULTI(prm.a, ptcl->mPrmColorAlphaAnm);
    env.r = COLOR_MULTI(env.r, emtr->mGlobalEnvClr.r);
    env.g = COLOR_MULTI(env.g, emtr->mGlobalEnvClr.g);
    env.b = COLOR_MULTI(env.b, emtr->mGlobalEnvClr.b);
#if TARGET_PC
    if (ctx->batch) {
        ctx->clr0 = prm;
        ctx->clr1 = env;
        return;
    }
#endif
    GXSetTevColor(GX_TEVREG0, prm);
    GXSetTevColor(GX_TEVREG1, env);
}

void JPARegistAlphaEnv(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JPABaseEmitter* emtr = work->mpEmtr;
    GXColor prm = emtr->mPrmClr;
    GXColor env = ptcl->mEnvClr;
    prm.r = COLOR_MULTI(prm.r, emtr->mGlobalPrmClr.r);
    prm.g = COLOR_MULTI(prm.g, emtr->mGlobalPrmClr.g);
    prm.b = COLOR_MULTI(prm.b, emtr->mGlobalPrmClr.b);
    prm.a = COLOR_MULTI(prm.a, emtr->mGlobalPrmClr.a);
    prm.a = COLOR_MULTI(prm.a, ptcl->mPrmColorAlphaAnm);
    env.r = COLOR_MULTI(env.r, emtr->mGlobalEnvClr.r);
    env.g = COLOR_MULTI(env.g, emtr->mGlobalEnvClr.g);
    env.b = COLOR_MULTI(env.b, emtr->mGlobalEnvClr.b);
#if TARGET_PC
    if (ctx->batch) {
        ctx->clr0 = prm;
        ctx->clr1 = env;
        return;
    }
#endif
    GXSetTevColor(GX_TEVREG0, prm);
    GXSetTevColor(GX_TEVREG1, env);
}

void JPARegistEnv(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JPABaseEmitter* emtr = work->mpEmtr;
    GXColor env = ptcl->mEnvClr;
    env.r = COLOR_MULTI(env.r, emtr->mGlobalEnvClr.r);
    env.g = COLOR_MULTI(env.g, emtr->mGlobalEnvClr.g);
    env.b = COLOR_MULTI(env.b, emtr->mGlobalEnvClr.b);
#if TARGET_PC
    if (ctx->batch) {
        ctx->clr0 = emitter_prm_color(work);
        ctx->clr1 = env;
        return;
    }
#endif
    GXSetTevColor(GX_TEVREG1, env);
}

void JPACalcClrIdxNormal(JPAEmitterWorkData* work) {
    JPABaseShape* bsp = work->mpRes->getBsp();
    s16 keyFrame;
    if (work->mpEmtr->mTick < bsp->getClrAnmMaxFrm()) {
        keyFrame = work->mpEmtr->mTick;
    } else {
        keyFrame = bsp->getClrAnmMaxFrm();
    }
    work->mClrKeyFrame = keyFrame;
}

void JPACalcClrIdxNormal(JPAEmitterWorkData* work, JPABaseParticle* param_1) {
    JPABaseShape* shape = work->mpRes->getBsp();
    work->mClrKeyFrame = param_1->mAge < shape->getClrAnmMaxFrm() ? param_1->mAge : shape->getClrAnmMaxFrm();
}

void JPACalcClrIdxRepeat(JPAEmitterWorkData* work) {
    JPABaseShape* shape = work->mpRes->getBsp();
    work->mClrKeyFrame = work->mpEmtr->mTick % (shape->getClrAnmMaxFrm() + 1);
}

void JPACalcClrIdxRepeat(JPAEmitterWorkData* work, JPABaseParticle* param_1) {
    JPABaseShape* shape = work->mpRes->getBsp();
    s32 r28 = shape->getClrAnmMaxFrm() + 1;
    work->mClrKeyFrame = (param_1->mAge + shape->getClrLoopOfst(param_1->mAnmRandom)) % r28;
}

void JPACalcClrIdxReverse(JPAEmitterWorkData* work) {
    JPABaseShape* shape = work->mpRes->getBsp();
    int maxFrm = shape->getClrAnmMaxFrm();
    u32 div = (work->mpEmtr->mTick / maxFrm) & 1;
    u32 rem = work->mpEmtr->mTick % maxFrm;
    work->mClrKeyFrame = rem + (div) * (maxFrm - rem * 2);
}

void JPACalcClrIdxReverse(JPAEmitterWorkData* work, JPABaseParticle* param_1) {
    JPABaseShape* shape = work->mpRes->getBsp();
    s32 r29 = param_1->mAge + shape->getClrLoopOfst(param_1->mAnmRandom);
    s32 maxFrm = shape->getClrAnmMaxFrm();
    s32 div = (r29 / maxFrm) & 1;
    s32 rem = r29 % maxFrm;
    work->mClrKeyFrame = rem + (div) * (maxFrm - rem * 2);
}

void JPACalcClrIdxMerge(JPAEmitterWorkData* work) {
    work->mClrKeyFrame = 0;
}

void JPACalcClrIdxMerge(JPAEmitterWorkData* work, JPABaseParticle* param_1) {
    JPABaseShape* shape = work->mpRes->getBsp();
    s32 maxFrm = shape->getClrAnmMaxFrm() + 1;
    work->mClrKeyFrame = (s32(param_1->mTime * maxFrm) + shape->getClrLoopOfst(param_1->mAnmRandom)) % maxFrm;
}

void JPACalcClrIdxRandom(JPAEmitterWorkData* work) {
    work->mClrKeyFrame = 0;
}

void JPACalcClrIdxRandom(JPAEmitterWorkData* work, JPABaseParticle* param_1) {
    JPABaseShape* shape = work->mpRes->getBsp();
    work->mClrKeyFrame = shape->getClrLoopOfst(param_1->mAnmRandom) % (shape->getClrAnmMaxFrm() + 1);
}

void JPACalcPrm(JPAEmitterWorkData* work) {
    work->mpRes->getBsp()->getPrmClr(work->mClrKeyFrame, &work->mpEmtr->mPrmClr);
}

void JPACalcPrm(JPAEmitterWorkData* work, JPABaseParticle* ptcl) {
    work->mpRes->getBsp()->getPrmClr(work->mClrKeyFrame, &ptcl->mPrmClr);
}

void JPACalcEnv(JPAEmitterWorkData* work) {
    work->mpRes->getBsp()->getEnvClr(work->mClrKeyFrame, &work->mpEmtr->mEnvClr);
}

void JPACalcEnv(JPAEmitterWorkData* work, JPABaseParticle* ptcl) {
    work->mpRes->getBsp()->getEnvClr(work->mClrKeyFrame, &ptcl->mEnvClr);
}

void JPACalcColorCopy(JPAEmitterWorkData* work, JPABaseParticle* ptcl) {
    JPABaseEmitter* emtr = work->mpEmtr;
    ptcl->mPrmClr = emtr->mPrmClr;
    ptcl->mEnvClr = emtr->mEnvClr;
}

void JPAGenTexCrdMtxIdt(JPAEmitterWorkData* param_0) {
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
}

void JPAGenTexCrdMtxAnm(JPAEmitterWorkData* param_0) {
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX0);
}

void JPAGenTexCrdMtxPrj(JPAEmitterWorkData* param_0) {
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX3x4, GX_TG_POS, GX_TEXMTX0);
}

void JPAGenCalcTexCrdMtxAnm(JPAEmitterWorkData* work) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JPABaseShape* shape = work->mpRes->getBsp();
    f32 dVar16 = DUSK_DESKTOP_ORIGINAL(dusk::interp::particle::emitter_age(work->mpEmtr), work->mpEmtr->mTick);
    f32 dVar15 = 0.5f * (1.0f + shape->getTilingS());
    f32 dVar14 = 0.5f * (1.0f + shape->getTilingT());
    f32 dVar11 = (dVar16 * shape->getIncTransX()) + shape->getInitTransX();
    f32 dVar10 = (dVar16 * shape->getIncTransY()) + shape->getInitTransY();
    f32 dVar13 = (dVar16 * shape->getIncScaleX()) + shape->getInitScaleX();
    f32 dVar12 = (dVar16 * shape->getIncScaleY()) + shape->getInitScaleY();
    s32 local_c0 = (dVar16 * shape->getIncRot()) + shape->getInitRot();
    f32 dVar8 = JMASSin(local_c0);
    f32 dVar9 = JMASCos(local_c0);
    Mtx local_108;
    local_108[0][0] = dVar13 * dVar9;
    local_108[0][1] = -dVar13 * dVar8;
    local_108[0][2] = 0.0f;
    local_108[0][3] =
        (dVar15 + (dVar13 * ((dVar8 * (dVar14 + dVar10)) - (dVar9 * (dVar15 + dVar11)))));
    local_108[1][0] = dVar12 * dVar8;
    local_108[1][1] = dVar12 * dVar9;
    local_108[1][2] = 0.0f;
    local_108[1][3] =
        (dVar14 + (-dVar12 * ((dVar8 * (dVar15 + dVar11)) + (dVar9 * (dVar14 + dVar10)))));
    local_108[2][0] = 0.0f;
    local_108[2][1] = 0.0f;
    local_108[2][2] = 1.0f;
    local_108[2][3] = 0.0f;
    GXLoadTexMtxImm(local_108, 0x1e, GX_MTX2x4);
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX0);
}

void JPALoadCalcTexCrdMtxAnm(JPAEmitterWorkData* work, JPABaseParticle* param_1 JPA_DRAW_CTX_PARAM) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JPABaseShape* shape = work->mpRes->getBsp();
    f32 dVar16 = DUSK_DESKTOP_ORIGINAL(ctx->age, param_1->mAge);
    f32 dVar15 = 0.5f * (1.0f + shape->getTilingS());
    f32 dVar14 = 0.5f * (1.0f + shape->getTilingT());
    f32 dVar11 = (dVar16 * shape->getIncTransX()) + shape->getInitTransX();
    f32 dVar10 = (dVar16 * shape->getIncTransY()) + shape->getInitTransY();
    f32 dVar13 = (dVar16 * shape->getIncScaleX()) + shape->getInitScaleX();
    f32 dVar12 = (dVar16 * shape->getIncScaleY()) + shape->getInitScaleY();
    s32 local_c0 = (dVar16 * shape->getIncRot()) + shape->getInitRot();
    f32 dVar8 = JMASSin(local_c0);
    f32 dVar9 = JMASCos(local_c0);
    Mtx local_108;
    local_108[0][0] = dVar13 * dVar9;
    local_108[0][1] = -dVar13 * dVar8;
    local_108[0][2] = 0.0f;
    local_108[0][3] =
        (dVar15 + (dVar13 * ((dVar8 * (dVar14 + dVar10)) - (dVar9 * (dVar15 + dVar11)))));
    local_108[1][0] = dVar12 * dVar8;
    local_108[1][1] = dVar12 * dVar9;
    local_108[1][2] = 0.0f;
    local_108[1][3] =
        (dVar14 + (-dVar12 * ((dVar8 * (dVar15 + dVar11)) + (dVar9 * (dVar14 + dVar10)))));
    local_108[2][0] = 0.0f;
    local_108[2][1] = 0.0f;
    local_108[2][2] = 1.0f;
    local_108[2][3] = 0.0f;
#if TARGET_PC
    if (ctx->batch) {
        MTXCopy(local_108, ctx->texMtx);
        return;
    }
#endif
    GXLoadTexMtxImm(local_108, 0x1e, GX_MTX2x4);
}

void JPALoadTex(JPAEmitterWorkData* work) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    work->mpResMgr->load(work->mpRes->getTexIdx(work->mpRes->getBsp()->getTexIdx()), GX_TEXMAP0);
}

void JPALoadTexAnm(JPAEmitterWorkData* work) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    work->mpResMgr->load(work->mpRes->getTexIdx(work->mpEmtr->mTexAnmIdx), GX_TEXMAP0);
}

void JPALoadTexAnm(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#else
    if (ctx->batch) {
        // The batch loop loads the texture when it changes.
        ctx->texIdx = ptcl->mTexAnmIdx;
        return;
    }
#endif
    work->mpResMgr->load(work->mpRes->getTexIdx(ptcl->mTexAnmIdx), GX_TEXMAP0);
}

void JPACalcTexIdxNormal(JPAEmitterWorkData* work) {
    JPABaseShape* shape = work->mpRes->getBsp();
    work->mpEmtr->mTexAnmIdx = shape->getTexIdx(shape->getTexAnmKeyNum() - 1 < work->mpEmtr->mTick ? shape->getTexAnmKeyNum() - 1 : work->mpEmtr->mTick);
}

void JPACalcTexIdxNormal(JPAEmitterWorkData* work, JPABaseParticle* param_1) {
    JPABaseShape* shape = work->mpRes->getBsp();
    param_1->mTexAnmIdx = shape->getTexIdx(shape->getTexAnmKeyNum() - 1 < param_1->mAge ? shape->getTexAnmKeyNum() - 1 : param_1->mAge);
}

void JPACalcTexIdxRepeat(JPAEmitterWorkData* work) {
    JPABaseShape* shape = work->mpRes->getBsp();
    work->mpEmtr->mTexAnmIdx = shape->getTexIdx(work->mpEmtr->mTick % shape->getTexAnmKeyNum());
}

void JPACalcTexIdxRepeat(JPAEmitterWorkData* work, JPABaseParticle* param_1) {
    JPABaseShape* shape = work->mpRes->getBsp();
    param_1->mTexAnmIdx = shape->getTexIdx(
        ((int)shape->getTexLoopOfst(param_1->mAnmRandom) + param_1->mAge)
            % shape->getTexAnmKeyNum());
}

void JPACalcTexIdxReverse(JPAEmitterWorkData* work) {
    JPABaseShape* shape = work->mpRes->getBsp();
    int tick = work->mpEmtr->mTick;
    int keyNum = (int)shape->getTexAnmKeyNum() - 1;
    int div = tick / keyNum & 1;
    int rem = tick % keyNum;
    work->mpEmtr->mTexAnmIdx = shape->getTexIdx(rem + div * (keyNum - rem * 2));
}

void JPACalcTexIdxReverse(JPAEmitterWorkData* work, JPABaseParticle* param_1) {
    JPABaseShape* shape = work->mpRes->getBsp();
    s32 tick = shape->getTexLoopOfst(param_1->mAnmRandom) + param_1->mAge;
    int keyNum = (int)shape->getTexAnmKeyNum() - 1;
    int div = tick / keyNum & 1;
    int rem = tick % keyNum;
    param_1->mTexAnmIdx = shape->getTexIdx(rem + div * (keyNum - rem * 2));
}

void JPACalcTexIdxMerge(JPAEmitterWorkData* work) {
    work->mpEmtr->mTexAnmIdx = work->mpRes->getBsp()->getTexIdx();
}

void JPACalcTexIdxMerge(JPAEmitterWorkData* work, JPABaseParticle* param_1) {
    JPABaseShape* shape = work->mpRes->getBsp();
    s32 maxFrm = shape->getTexAnmKeyNum();
    param_1->mTexAnmIdx = shape->getTexIdx((s32(maxFrm * param_1->mTime) + shape->getTexLoopOfst(param_1->mAnmRandom)) % maxFrm);
}

void JPACalcTexIdxRandom(JPAEmitterWorkData* work) {
    work->mpEmtr->mTexAnmIdx = work->mpRes->getBsp()->getTexIdx();
}

void JPACalcTexIdxRandom(JPAEmitterWorkData* work, JPABaseParticle* param_1) {
    JPABaseShape* shape = work->mpRes->getBsp();
    param_1->mTexAnmIdx = shape->getTexIdx(((int)shape->getTexLoopOfst(param_1->mAnmRandom))
        % shape->getTexAnmKeyNum());
}

void JPALoadPosMtxCam(JPAEmitterWorkData* work) {
    GXLoadPosMtxImm(work->mPosCamMtx, GX_PNMTX0);
}

static void noLoadPrj(JPAEmitterWorkData const* work, const Mtx srt) {
    /* empty function */
}

void loadPrj(JPAEmitterWorkData const* work, const Mtx srt) {
    Mtx mtx;
    MTXConcat(work->mPrjMtx, srt, mtx);
    GXLoadTexMtxImm(mtx, GX_TEXMTX0, GX_MTX3x4);
}

static void loadPrjAnm(JPAEmitterWorkData const* work, const Mtx srt) {
    JPABaseShape* shape = work->mpRes->getBsp();
    f32 dVar16 = DUSK_DESKTOP_ORIGINAL(dusk::interp::particle::emitter_age(work->mpEmtr), work->mpEmtr->getAge());
    f32 dVar15 = 0.5f * (1.0f + shape->getTilingS());
    f32 dVar14 = 0.5f * (1.0f + shape->getTilingT());
    f32 dVar11 = (dVar16 * shape->getIncTransX()) + shape->getInitTransX();
    f32 dVar10 = (dVar16 * shape->getIncTransY()) + shape->getInitTransY();
    f32 dVar13 = (dVar16 * shape->getIncScaleX()) + shape->getInitScaleX();
    f32 dVar12 = (dVar16 * shape->getIncScaleY()) + shape->getInitScaleY();
    s32 local_c0 = (dVar16 * shape->getIncRot()) + shape->getInitRot();
    f32 dVar8 = JMASSin(local_c0);
    f32 dVar9 = JMASCos(local_c0);
    Mtx local_108;
    local_108[0][0] = dVar13 * dVar9;
    local_108[0][1] = -dVar13 * dVar8;
    local_108[0][2] =
        (dVar15 + (dVar13 * ((dVar8 * (dVar14 + dVar10)) - (dVar9 * (dVar15 + dVar11)))));
    local_108[0][3] = 0.0f;
    local_108[1][0] = dVar12 * dVar8;
    local_108[1][1] = dVar12 * dVar9;
    local_108[1][2] =
        (dVar14 + (-dVar12 * ((dVar8 * (dVar15 + dVar11)) + (dVar9 * (dVar14 + dVar10)))));
    local_108[1][3] = 0.0f;
    local_108[2][0] = 0.0f;
    local_108[2][1] = 0.0f;
    local_108[2][2] = 1.0f;
    local_108[2][3] = 0.0f;
    MTXConcat(local_108, work->mPrjMtx, local_108);
    MTXConcat(local_108, srt, local_108);
    GXLoadTexMtxImm(local_108, 0x1e, GX_MTX3x4);
}

#if defined(DUSK_TARGET_3DS)
// Native particle batch: the projection of loadPrj/loadPrjAnm without the
// particle's own matrix (view space -> s, t, q). The batch applies it to the
// transformed corners.
void JPANativePrjTexMtx(JPAEmitterWorkData const* work, Mtx out) {
    if (work->mPrjType != 2) {
        MTXCopy(work->mPrjMtx, out);
        return;
    }
    // The animation part of loadPrjAnm.
    JPABaseShape* shape = work->mpRes->getBsp();
    f32 age = work->mpEmtr->getAge();
    f32 halfS = 0.5f * (1.0f + shape->getTilingS());
    f32 halfT = 0.5f * (1.0f + shape->getTilingT());
    f32 transX = (age * shape->getIncTransX()) + shape->getInitTransX();
    f32 transY = (age * shape->getIncTransY()) + shape->getInitTransY();
    f32 scaleX = (age * shape->getIncScaleX()) + shape->getInitScaleX();
    f32 scaleY = (age * shape->getIncScaleY()) + shape->getInitScaleY();
    s32 rot = (age * shape->getIncRot()) + shape->getInitRot();
    f32 sinRot = JMASSin(rot);
    f32 cosRot = JMASCos(rot);
    Mtx anm;
    anm[0][0] = scaleX * cosRot;
    anm[0][1] = -scaleX * sinRot;
    anm[0][2] = halfS + (scaleX * ((sinRot * (halfT + transY)) - (cosRot * (halfS + transX))));
    anm[0][3] = 0.0f;
    anm[1][0] = scaleY * sinRot;
    anm[1][1] = scaleY * cosRot;
    anm[1][2] = halfT + (-scaleY * ((sinRot * (halfS + transX)) + (cosRot * (halfT + transY))));
    anm[1][3] = 0.0f;
    anm[2][0] = 0.0f;
    anm[2][1] = 0.0f;
    anm[2][2] = 1.0f;
    anm[2][3] = 0.0f;
    MTXConcat(anm, work->mPrjMtx, out);
}
#endif

// const (3DS port, Alpha 15): constant data, inside the range the second-core
// worker's queue takes particle runs from (CommandProcessor::setImmutableMemory);
// as writable statics every particle quad was drawn on the game thread after
// a sync that handed it the whole queued picture.
static const u8 jpa_dl[32] = {
    0x80, 0x00, 0x04, 0x00, 0x00, 0x01, 0x01, 0x02, 0x02, 0x03, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const u8 jpa_dl_x[32] = {
    0x80, 0x00, 0x08, 0x00, 0x00, 0x01, 0x01, 0x02, 0x02, 0x03, 0x03, 0x48, 0x00, 0x49, 0x01, 0x4A,
    0x02, 0x4B, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

typedef void (*projectionFunc)(JPAEmitterWorkData const*, const Mtx);

static projectionFunc p_prj[3] = {
    noLoadPrj,
    loadPrj,
    loadPrjAnm,
};

#if TARGET_PC
#if defined(DUSK_TARGET_3DS)
// Native batch extras, set by the batch loop around its particles
// (JPAResource.cpp, native_draw_particle_batch).
// rawUv: TEX1 carries the particle's own coordinates for the secondary (mask)
//   stage. TEX0 carries the projected or matrix-transformed ones computed
//   here; the original reads both stages from the one TEX0 index, through
//   two texture matrices, so without TEX1 the mask would follow the
//   projection or the scroll of the main texture.
// sway: a frame-copy refraction particle. The PICA has no indirect stage;
//   the quad is drawn as four triangles around its centre, whose frame-copy
//   coordinates sway while the border stays put (the heat haze grid of
//   gx_pica.cpp, one cell per particle).
static struct {
    bool rawUv;
    bool sway;
    f32 swayS, swayT; // largest shift, as a fraction of the frame copy
} sNativeBatchExtra;

void JPANativeBatchExtra(bool rawUv, bool sway, f32 swayS, f32 swayT) {
    sNativeBatchExtra.rawUv = rawUv;
    sNativeBatchExtra.sway = sway;
    sNativeBatchExtra.swayS = swayS;
    sNativeBatchExtra.swayT = swayT;
}

// TEX0 of one batch vertex: projected from its view-space position,
// transformed by the particle's texture matrix, or its own coordinates.
static void native_batch_uv(const ParticleDrawCtx* ctx, const Vec& p, f32 rawS, f32 rawT,
                            f32& texS, f32& texT) {
    texS = rawS;
    texT = rawT;
    if (ctx->prj) {
        // Projected texture: the divide is done per corner here; across
        // one small quad the difference from a per-pixel divide is nil.
        const f32 q = ctx->texMtx[2][0] * p.x + ctx->texMtx[2][1] * p.y +
                      ctx->texMtx[2][2] * p.z + ctx->texMtx[2][3];
        if (q > 1.0e-6f || q < -1.0e-6f) {
            texS = (ctx->texMtx[0][0] * p.x + ctx->texMtx[0][1] * p.y +
                    ctx->texMtx[0][2] * p.z + ctx->texMtx[0][3]) / q;
            texT = (ctx->texMtx[1][0] * p.x + ctx->texMtx[1][1] * p.y +
                    ctx->texMtx[1][2] * p.z + ctx->texMtx[1][3]) / q;
        } else {
            texS = texT = 0.0f;
        }
    } else if (ctx->useTexMtx) {
        texS = ctx->texMtx[0][0] * rawS + ctx->texMtx[0][1] * rawT + ctx->texMtx[0][3];
        texT = ctx->texMtx[1][0] * rawS + ctx->texMtx[1][1] * rawT + ctx->texMtx[1][3];
    }
}

// The vertices of one particle go to the GX stream in one block, the bytes
// the vertex calls write (XYZ F32, RGBA8 with a vertex colour, ST F32 and
// with rawUv a second ST F32): a call chain per value cost about 16
// microseconds a particle, 8 to 16 calls for its four corners.
static u8 sNativeBatchBytes[32 * 24];
static unsigned sNativeBatchUsed;

// The second painter (platforms/3ds/runtime/gx_front_wrap.cpp): raw
// command bytes, written for its front thread or into the stream at once.
extern "C" void duskNativeStreamWrite(const void* data, unsigned size);
static void native_batch_flush() {
    if (sNativeBatchUsed == 0) {
        return;
    }
    duskNativeStreamWrite(sNativeBatchBytes, sNativeBatchUsed);
    sNativeBatchUsed = 0;
}

static inline void native_batch_put(f32 value) {
    u32 bits;
    std::memcpy(&bits, &value, 4);
    bits = __builtin_bswap32(bits);
    std::memcpy(sNativeBatchBytes + sNativeBatchUsed, &bits, 4);
    sNativeBatchUsed += 4;
}

static void native_batch_vertex(const ParticleDrawCtx* ctx, const Vec& p, f32 texS, f32 texT,
                                f32 rawS, f32 rawT) {
    if (sNativeBatchUsed + 32 > sizeof(sNativeBatchBytes)) {
        native_batch_flush();
    }
    native_batch_put(p.x);
    native_batch_put(p.y);
    native_batch_put(p.z);
    if (ctx->useClr0) {
        u8* out = sNativeBatchBytes + sNativeBatchUsed;
        out[0] = ctx->clr0.r;
        out[1] = ctx->clr0.g;
        out[2] = ctx->clr0.b;
        out[3] = ctx->clr0.a;
        sNativeBatchUsed += 4;
    }
    // The environment colour stays in TEV register 1.
    native_batch_put(texS);
    native_batch_put(texT);
    if (sNativeBatchExtra.rawUv) {
        native_batch_put(rawS);
        native_batch_put(rawT);
    }
}

static f32 native_clamp(f32 value, f32 low, f32 high) {
    return value < low ? low : value > high ? high : value;
}

static void emit_batch_quad(JPAEmitterWorkData* work, ParticleDrawCtx* ctx,
                            const Mtx posMtx) {
    const JPAResource::BatchInfo& info =
        ctx->child ? work->mpRes->mChildBatchInfo : work->mpRes->mBatchInfo;

    // Native batch: a quad with every corner outside one side of the view is
    // not sent at all. mPrjMtx maps view space to (s*q, t*q, q) with the
    // screen at 0..1, for perspective and orthographic groups alike.
    Vec corners[8];
    unsigned outside = 0x1f;
    for (int i = 0; i < info.vtxCount; i++) {
        Vec localPos = {info.vtxPos[i][0], info.vtxPos[i][1], info.vtxPos[i][2]};
        MTXMultVec(posMtx, &localPos, &corners[i]);
        const Vec& p = corners[i];
        const f32 (*m)[4] = work->mPrjMtx;
        const f32 q = m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3];
        const f32 sq = m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3];
        const f32 tq = m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3];
        outside &= (q <= 0.0f ? 1u : 0u) | (sq < 0.0f ? 2u : 0u) | (sq > q ? 4u : 0u) |
                   (tq < 0.0f ? 8u : 0u) | (tq > q ? 16u : 0u);
    }
    if (outside != 0) {
        ctx->culled++;
        return;
    }
    if (!ctx->open) {
        GXBegin(sNativeBatchExtra.sway ? GX_TRIANGLES : GX_QUADS, GX_VTXFMT1, GX_AUTO);
        ctx->open = true;
    }

    if (!sNativeBatchExtra.sway) {
        for (int i = 0; i < info.vtxCount; i++) {
            f32 texS, texT;
            native_batch_uv(ctx, corners[i], info.vtxUv[i][0], info.vtxUv[i][1], texS, texT);
            native_batch_vertex(ctx, corners[i], texS, texT, info.vtxUv[i][0], info.vtxUv[i][1]);
        }
        native_batch_flush();
        return;
    }

    // Refraction: the sway follows the particle's age at the heat haze's
    // speed (0.19 radian a tick) from a random start, so neighbouring
    // particles do not move together.
    const JPABaseParticle* ptcl = work->mpCurNode->getObject();
    const f32 phase = 0.19f * f32(ptcl->mAge) + 0.0246f * f32(ptcl->mAnmRandom);
    const f32 waveS = std::sin(phase);
    const f32 waveT = std::cos(1.31f * phase + 0.7f);
    for (int first = 0; first < info.vtxCount; first += 4) {
        f32 texS[4], texT[4];
        Vec centre = {0.0f, 0.0f, 0.0f};
        f32 rawS = 0.0f, rawT = 0.0f;
        bool inFront = true;
        for (int k = 0; k < 4; k++) {
            const int i = first + k;
            const Vec& p = corners[i];
            native_batch_uv(ctx, p, info.vtxUv[i][0], info.vtxUv[i][1], texS[k], texT[k]);
            inFront = inFront && ctx->texMtx[2][0] * p.x + ctx->texMtx[2][1] * p.y +
                                 ctx->texMtx[2][2] * p.z + ctx->texMtx[2][3] > 1.0e-6f;
            centre.x += 0.25f * p.x;
            centre.y += 0.25f * p.y;
            centre.z += 0.25f * p.z;
            rawS += 0.25f * info.vtxUv[i][0];
            rawT += 0.25f * info.vtxUv[i][1];
        }
        f32 centreS, centreT;
        native_batch_uv(ctx, centre, rawS, rawT, centreS, centreT);
        // The shift stays within 0.35 of the distance from the centre to the
        // nearest edge of the quad on the copy, so the four triangles never
        // fold over (thin streaks included); it never leaves the frame copy
        // (its padding beyond the picture is not part of the frame); and a
        // quad reaching behind the eye keeps its plain projection.
        if (inFront && centreS >= 0.0f && centreS <= 1.0f && centreT >= 0.0f && centreT <= 1.0f) {
            f32 nearest = 1.0e30f;
            for (int k = 0; k < 4; k++) {
                const int j = (k + 1) & 3;
                const f32 edgeS = texS[j] - texS[k], edgeT = texT[j] - texT[k];
                const f32 length = std::sqrt(edgeS * edgeS + edgeT * edgeT);
                if (length > 1.0e-9f) {
                    const f32 distance =
                        std::fabs(edgeS * (centreT - texT[k]) - edgeT * (centreS - texS[k])) / length;
                    nearest = distance < nearest ? distance : nearest;
                }
            }
            f32 shiftS = sNativeBatchExtra.swayS * waveS;
            f32 shiftT = sNativeBatchExtra.swayT * waveT;
            const f32 limit = nearest < 1.0e29f ? 0.35f * nearest : 0.0f;
            const f32 shift = std::sqrt(shiftS * shiftS + shiftT * shiftT);
            if (shift > limit) {
                const f32 scale = limit / shift;
                shiftS *= scale;
                shiftT *= scale;
            }
            centreS = native_clamp(centreS + shiftS, 0.0f, 1.0f);
            centreT = native_clamp(centreT + shiftT, 0.0f, 1.0f);
        }
        for (int k = 0; k < 4; k++) {
            const int a = first + k, b = first + ((k + 1) & 3);
            native_batch_vertex(ctx, centre, centreS, centreT, rawS, rawT);
            native_batch_vertex(ctx, corners[a], texS[k], texT[k], info.vtxUv[a][0], info.vtxUv[a][1]);
            native_batch_vertex(ctx, corners[b], texS[(k + 1) & 3], texT[(k + 1) & 3], info.vtxUv[b][0], info.vtxUv[b][1]);
        }
    }
    native_batch_flush();
}
#else
static void emit_batch_quad(JPAEmitterWorkData* work, ParticleDrawCtx* ctx,
                            const Mtx posMtx) {
    const JPAResource::BatchInfo& info =
        ctx->child ? work->mpRes->mChildBatchInfo : work->mpRes->mBatchInfo;

    for (int i = 0; i < info.vtxCount; i++) {
        Vec localPos = {info.vtxPos[i][0], info.vtxPos[i][1], info.vtxPos[i][2]};
        Vec drawPos;
        MTXMultVec(posMtx, &localPos, &drawPos);

        f32 texS = info.vtxUv[i][0];
        f32 texT = info.vtxUv[i][1];
        if (ctx->useTexMtx) {
            f32 srcS = texS;
            f32 srcT = texT;
            texS = ctx->texMtx[0][0] * srcS + ctx->texMtx[0][1] * srcT + ctx->texMtx[0][3];
            texT = ctx->texMtx[1][0] * srcS + ctx->texMtx[1][1] * srcT + ctx->texMtx[1][3];
        }

        GXPosition3f32(drawPos.x, drawPos.y, drawPos.z);
        if (ctx->useClr0) {
            GXColor4u8(ctx->clr0.r, ctx->clr0.g, ctx->clr0.b, ctx->clr0.a);
        }
        if (ctx->useClr1) {
            GXColor4u8(ctx->clr1.r, ctx->clr1.g, ctx->clr1.b, ctx->clr1.a);
        }
        GXTexCoord2f32(texS, texT);
    }
}
#endif

static void submit_particle_quad(
    JPAEmitterWorkData* work, ParticleDrawCtx* ctx, const Mtx posMtx, const u8* dl, u32 dlSize) {
    if (ctx->batch) {
        emit_batch_quad(work, ctx, posMtx);
        return;
    }

    GXLoadPosMtxImm(posMtx, GX_PNMTX0);
    p_prj[work->mPrjType](work, posMtx);
    GXCallDisplayList(dl, dlSize);
}
#endif

void JPADrawBillboard(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
    if (ptcl->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JGeometry::TVec3<f32> pos;
    {
        MTXMultVec(work->mPosCamMtx, &ptcl->mPosition, &pos);
    }
    Mtx posMtx;
    posMtx[0][0] = work->mGlobalPtclScl.x * ptcl->mParticleScaleX;
    posMtx[0][3] = pos.x;
    posMtx[1][1] = work->mGlobalPtclScl.y * ptcl->mParticleScaleY;
    posMtx[1][3] = pos.y;
    posMtx[2][2] = 1.0f;
    posMtx[2][3] = pos.z;
    posMtx[0][1] = posMtx[0][2] = posMtx[1][0] = posMtx[1][2] = posMtx[2][0] = posMtx[2][1] = 0.0f;
#if TARGET_PC
    submit_particle_quad(work, ctx, posMtx, jpa_dl, sizeof(jpa_dl));
#else
    GXLoadPosMtxImm(posMtx, GX_PNMTX0);
    p_prj[work->mPrjType](work, posMtx);
    GXCallDisplayList(jpa_dl, sizeof(jpa_dl));
#endif
}

void JPADrawRotBillboard(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
    if (ptcl->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    if (work->mpRes->getUsrIdx() == 0x89d7) {
        int a = 0;
    }

    JGeometry::TVec3<f32> pos;
    f32 sinRot, cosRot;
    {
        MTXMultVec(work->mPosCamMtx, &ptcl->mPosition, &pos);
        sinRot = JMASSin(ptcl->mRotateAngle);
        cosRot = JMASCos(ptcl->mRotateAngle);
    }
    f32 particleX = work->mGlobalPtclScl.x * ptcl->mParticleScaleX;
    f32 particleY = work->mGlobalPtclScl.y * ptcl->mParticleScaleY;
    Mtx posMtx;
    posMtx[0][0] = cosRot * particleX;
    posMtx[0][1] = -sinRot * particleY;
    posMtx[0][3] = pos.x;
    posMtx[1][0] = sinRot * particleX;
    posMtx[1][1] = cosRot * particleY;
    posMtx[1][3] = pos.y;
    posMtx[2][2] = 1.0f;
    posMtx[2][3] = pos.z;
    posMtx[0][2] = posMtx[1][2] = posMtx[2][0] = posMtx[2][1] = 0.0f;
#if TARGET_PC
    submit_particle_quad(work, ctx, posMtx, jpa_dl, sizeof(jpa_dl));
#else
    GXLoadPosMtxImm(posMtx, GX_PNMTX0);
    p_prj[work->mPrjType](work, posMtx);
    GXCallDisplayList(jpa_dl, sizeof(jpa_dl));
#endif
}

void JPADrawYBillboard(JPAEmitterWorkData* work, JPABaseParticle* param_1 JPA_DRAW_CTX_PARAM) {
    if (param_1->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JGeometry::TVec3<f32> local_48;
    MTXMultVec(work->mPosCamMtx, &param_1->mPosition, &local_48);
    Mtx local_38;
    f32 particleX = work->mGlobalPtclScl.x * param_1->mParticleScaleX;
    f32 particleY = work->mGlobalPtclScl.y * param_1->mParticleScaleY;
    local_38[0][0] = particleX;
    local_38[0][3] = local_48.x;
    local_38[1][1] = work->mYBBCamMtx[1][1] * particleY;
    local_38[1][2] = work->mYBBCamMtx[1][2];
    local_38[1][3] = local_48.y;
    local_38[2][1] = work->mYBBCamMtx[2][1] * particleY;
    local_38[2][2] = work->mYBBCamMtx[2][2];
    local_38[2][3] = local_48.z;
    local_38[0][1] = local_38[0][2] = local_38[1][0] = local_38[2][0] = 0.0f;
#if TARGET_PC
    submit_particle_quad(work, ctx, local_38, jpa_dl, sizeof(jpa_dl));
#else
    GXLoadPosMtxImm(local_38, GX_PNMTX0);
    p_prj[work->mPrjType](work, local_38);
    GXCallDisplayList(jpa_dl, sizeof(jpa_dl));
#endif
}

void JPADrawRotYBillboard(JPAEmitterWorkData* work, JPABaseParticle* param_1 JPA_DRAW_CTX_PARAM) {
    if (param_1->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    JGeometry::TVec3<f32> local_48;
    MTXMultVec(work->mPosCamMtx, &param_1->mPosition, &local_48);
    f32 sinRot = JMASSin(param_1->mRotateAngle);
    f32 cosRot = JMASCos(param_1->mRotateAngle);
    Mtx local_38;
    f32 particleX = work->mGlobalPtclScl.x * param_1->mParticleScaleX;
    f32 particleY = work->mGlobalPtclScl.y * param_1->mParticleScaleY;
    f32 local_98 = (float)(sinRot * particleX);
    f32 local_94 = (float)(cosRot * particleY);
    f32 local_90 = work->mYBBCamMtx[1][1];
    f32 fVar1 = work->mYBBCamMtx[2][1];
    local_38[0][0] = (float)(cosRot * particleX);
    local_38[0][1] = (float)(-sinRot * particleY);
    local_38[0][2] = 0.0f;
    local_38[0][3] = local_48.x;
    local_38[1][0] = local_98 * local_90;
    local_38[1][1] = local_94 * local_90;
    local_38[1][2] = -fVar1;
    local_38[1][3] = local_48.y;
    local_38[2][0] = local_98 * fVar1;
    local_38[2][1] = local_94 * fVar1;
    local_38[2][2] = local_90;
    local_38[2][3] = local_48.z;
#if TARGET_PC
    submit_particle_quad(work, ctx, local_38, jpa_dl, sizeof(jpa_dl));
#else
    GXLoadPosMtxImm(local_38, GX_PNMTX0);
    p_prj[work->mPrjType](work, local_38);
    GXCallDisplayList(jpa_dl, sizeof(jpa_dl));
#endif
}

void dirTypeVel(JPAEmitterWorkData const* work, JPABaseParticle const* param_1,
                    JGeometry::TVec3<f32>* param_2) {
    param_1->getVelVec(param_2);
}

void dirTypePos(JPAEmitterWorkData const* work, JPABaseParticle const* param_1,
                    JGeometry::TVec3<f32>* param_2) {
    param_1->getLocalPosition(param_2);
}

void dirTypePosInv(JPAEmitterWorkData const* work, JPABaseParticle const* param_1,
                    JGeometry::TVec3<f32>* param_2) {
    param_1->getLocalPosition(param_2);
    param_2->negate();
}

void dirTypeEmtrDir(JPAEmitterWorkData const* work, JPABaseParticle const* param_1,
                    JGeometry::TVec3<f32>* param_2) {
    param_2->set(DUSK_DESKTOP_ORIGINAL(dusk::interp::particle::emitter_direction(work->mpEmtr, work->mGlobalEmtrDir), work->mGlobalEmtrDir));
}

void dirTypePrevPtcl(JPAEmitterWorkData const* work, JPABaseParticle const* param_1,
                    JGeometry::TVec3<f32>* param_2) {
    JGeometry::TVec3<f32> aTStack_24;
    param_1->getGlobalPosition(&aTStack_24);

    if (work->mpCurNode->getPrev() != work->mpAlivePtcl->getEnd()) {
#if TARGET_PC && !defined(DUSK_TARGET_3DS)
        param_2->set(dusk::interp::particle::position(work->mpCurNode->getPrev()->getObject()));
#else
        work->mpCurNode->getPrev()->getObject()->getGlobalPosition(param_2);
#endif
    } else {
        work->mpEmtr->calcEmitterGlobalPosition(param_2);
        DUSK_DESKTOP_ONLY(param_2->set(dusk::interp::particle::emitter_position(work->mpEmtr, *param_2)));
    }
    param_2->sub(aTStack_24);
}

static void rotTypeY(f32 param_0, f32 param_1, Mtx& param_2) {
    param_2[0][0] = param_1;
    param_2[0][1] = 0.0f;
    param_2[0][2] = -param_0;
    param_2[0][3] = 0.0f;
    param_2[1][0] = 0.0f;
    param_2[1][1] = 1.0f;
    param_2[1][2] = 0.0f;
    param_2[1][3] = 0.0f;
    param_2[2][0] = param_0;
    param_2[2][1] = 0.0f;
    param_2[2][2] = param_1;
    param_2[2][3] = 0.0f;
}

static void rotTypeX(f32 param_0, f32 param_1, Mtx& param_2) {
    param_2[0][0] = 1.0f;
    param_2[0][1] = 0.0f;
    param_2[0][2] = 0.0f;
    param_2[0][3] = 0.0f;
    param_2[1][0] = 0.0f;
    param_2[1][1] = param_1;
    param_2[1][2] = -param_0;
    param_2[1][3] = 0.0f;
    param_2[2][0] = 0.0f;
    param_2[2][1] = param_0;
    param_2[2][2] = param_1;
    param_2[2][3] = 0.0f;
}

static void rotTypeZ(f32 param_0, f32 param_1, Mtx& param_2) {
    param_2[0][0] = param_1;
    param_2[0][1] = -param_0;
    param_2[0][2] = 0.0f;
    param_2[0][3] = 0.0f;
    param_2[1][0] = param_0;
    param_2[1][1] = param_1;
    param_2[1][2] = 0.0f;
    param_2[1][3] = 0.0f;
    param_2[2][0] = 0.0f;
    param_2[2][1] = 0.0f;
    param_2[2][2] = 1.0f;
    param_2[2][3] = 0.0f;
}

static void rotTypeXYZ(f32 param_0, f32 param_1, Mtx& param_2) {
    f32 f31 = 0.33333298563957214f * (1.0f - param_1);
    f32 f30 = 0.57735f * param_0;
    f32 f29 = f31 + f30;
    f30 = f31 - f30;
    f31 += param_1;
    param_2[0][0] = f31;
    param_2[0][1] = f30;
    param_2[0][2] = f29;
    param_2[0][3] = 0.0f;
    param_2[1][0] = f29;
    param_2[1][1] = f31;
    param_2[1][2] = f30;
    param_2[1][3] = 0.0f;
    param_2[2][0] = f30;
    param_2[2][1] = f29;
    param_2[2][2] = f31;
    param_2[2][3] = 0.0f;
}

static void basePlaneTypeXY(MtxP param_0, f32 param_1, f32 param_2) {
    param_0[0][0] *= param_1;
    param_0[1][0] *= param_1;
    param_0[2][0] *= param_1;
    param_0[0][1] *= param_2;
    param_0[1][1] *= param_2;
    param_0[2][1] *= param_2;
}

static void basePlaneTypeXZ(MtxP param_0, f32 param_1, f32 param_2) {
    param_0[0][0] *= param_1;
    param_0[1][0] *= param_1;
    param_0[2][0] *= param_1;
    param_0[0][2] *= param_2;
    param_0[1][2] *= param_2;
    param_0[2][2] *= param_2;
}

static void basePlaneTypeX(MtxP param_0, f32 param_1, f32 param_2) {
    param_0[0][0] *= param_1;
    param_0[1][0] *= param_1;
    param_0[2][0] *= param_1;
    param_0[0][1] *= param_2;
    param_0[1][1] *= param_2;
    param_0[2][1] *= param_2;
    param_0[0][2] *= param_1;
    param_0[1][2] *= param_1;
    param_0[2][2] *= param_1;
}

typedef void (*dirTypeFunc)(JPAEmitterWorkData const*, JPABaseParticle const*,
                            JGeometry::TVec3<f32>*);
static dirTypeFunc p_direction[5] = {
    dirTypeVel, dirTypePos, dirTypePosInv,
    dirTypeEmtrDir, dirTypePrevPtcl,
};

typedef void (*rotTypeFunc)(f32, f32, Mtx&);
#pragma push
#pragma force_active on
static rotTypeFunc p_rot[5] = {
    rotTypeY,   rotTypeX, rotTypeZ,
    rotTypeXYZ, rotTypeY,
};
#pragma pop


typedef void (*planeFunc)(MtxP, f32, f32);

static planeFunc p_plane[3] = {
    basePlaneTypeXY,
    basePlaneTypeXZ,
    basePlaneTypeX,
};

static const u8* const p_dl[2] = {
    jpa_dl,
    jpa_dl_x,
};

void JPADrawDirection(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
    if (ptcl->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif

    Mtx posMtx;
    {
        JGeometry::TVec3<f32> axisY;
        JGeometry::TVec3<f32> axisZ;
        p_direction[work->mDirType](work, ptcl, &axisY);

        if (axisY.isZero()) {
            return;
        }

        axisY.normalize();
        axisZ.cross(ptcl->mBaseAxis, axisY);

        if (axisZ.isZero()) {
            return;
        }

        axisZ.normalize();
        ptcl->mBaseAxis.cross(axisY, axisZ);
        ptcl->mBaseAxis.normalize();
        f32 scaleX = work->mGlobalPtclScl.x * ptcl->mParticleScaleX;
        f32 scaleY = work->mGlobalPtclScl.y * ptcl->mParticleScaleY;
        posMtx[0][0] = ptcl->mBaseAxis.x;
        posMtx[0][1] = axisY.x;
        posMtx[0][2] = axisZ.x;
        posMtx[0][3] = ptcl->mPosition.x;
        posMtx[1][0] = ptcl->mBaseAxis.y;
        posMtx[1][1] = axisY.y;
        posMtx[1][2] = axisZ.y;
        posMtx[1][3] = ptcl->mPosition.y;
        posMtx[2][0] = ptcl->mBaseAxis.z;
        posMtx[2][1] = axisY.z;
        posMtx[2][2] = axisZ.z;
        posMtx[2][3] = ptcl->mPosition.z;
        p_plane[work->mPlaneType](posMtx, scaleX, scaleY);
    }

    MTXConcat(work->mPosCamMtx, posMtx, posMtx);
#if TARGET_PC
    submit_particle_quad(work, ctx, posMtx, p_dl[work->mDLType], sizeof(jpa_dl));
#else
    GXLoadPosMtxImm(posMtx, GX_PNMTX0);
    p_prj[work->mPrjType](work, posMtx);
    GXCallDisplayList(p_dl[work->mDLType], sizeof(jpa_dl));
#endif
}

void JPADrawRotDirection(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
    if (ptcl->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif

    Mtx mtx1;
    Mtx mtx2;
    {
        f32 sinRot = JMASSin(ptcl->mRotateAngle);
        f32 cosRot = JMASCos(ptcl->mRotateAngle);
        JGeometry::TVec3<f32> axisY;
        JGeometry::TVec3<f32> axisZ;
        p_direction[work->mDirType](work, ptcl, &axisY);

        if (axisY.isZero()) {
            return;
        }

        axisY.normalize();
        axisZ.cross(ptcl->mBaseAxis, axisY);

        if (axisZ.isZero()) {
            return;
        }

        axisZ.normalize();
        ptcl->mBaseAxis.cross(axisY, axisZ);
        ptcl->mBaseAxis.normalize();
        f32 scaleX = work->mGlobalPtclScl.x * ptcl->mParticleScaleX;
        f32 scaleY = work->mGlobalPtclScl.y * ptcl->mParticleScaleY;
        p_rot[work->mRotType](sinRot, cosRot, mtx1);
        p_plane[work->mPlaneType](mtx1, scaleX, scaleY);
        mtx2[0][0] = ptcl->mBaseAxis.x;
        mtx2[0][1] = axisY.x;
        mtx2[0][2] = axisZ.x;
        mtx2[0][3] = ptcl->mPosition.x;
        mtx2[1][0] = ptcl->mBaseAxis.y;
        mtx2[1][1] = axisY.y;
        mtx2[1][2] = axisZ.y;
        mtx2[1][3] = ptcl->mPosition.y;
        mtx2[2][0] = ptcl->mBaseAxis.z;
        mtx2[2][1] = axisY.z;
        mtx2[2][2] = axisZ.z;
        mtx2[2][3] = ptcl->mPosition.z;
        MTXConcat(mtx2, mtx1, mtx1);
    }
    MTXConcat(work->mPosCamMtx, mtx1, mtx2);
#if TARGET_PC
    submit_particle_quad(work, ctx, mtx2, p_dl[work->mDLType], sizeof(jpa_dl));
#else
    GXLoadPosMtxImm(mtx2, GX_PNMTX0);
    p_prj[work->mPrjType](work, mtx2);
    GXCallDisplayList(p_dl[work->mDLType], sizeof(jpa_dl));
#endif
}

void JPADrawDBillboard(JPAEmitterWorkData* param_0, JPABaseParticle* param_1 JPA_DRAW_CTX_PARAM) {
    if (param_1->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif

    JGeometry::TVec3<f32> local_70;
    p_direction[param_0->mDirType](param_0, param_1, &local_70);
    JGeometry::TVec3<f32> aTStack_7c(param_0->mPosCamMtx[2][0], param_0->mPosCamMtx[2][1], param_0->mPosCamMtx[2][2]);
    local_70.cross(local_70, aTStack_7c);

    if (local_70.isZero()) {
        return;
    }

    local_70.normalize();
    MTXMultVecSR(param_0->mPosCamMtx, &local_70, &local_70);
    JGeometry::TVec3<f32> local_88;
    MTXMultVec(param_0->mPosCamMtx, &param_1->mPosition, &local_88);
    f32 particleX = param_0->mGlobalPtclScl.x * param_1->mParticleScaleX;
    f32 particleY = param_0->mGlobalPtclScl.y * param_1->mParticleScaleY;
    Mtx local_60;
    local_60[0][0] = local_70.x * particleX;
    local_60[0][1] = -local_70.y * particleY;
    local_60[0][3] = local_88.x;
    local_60[1][0] = local_70.y * particleX;
    local_60[1][1] = local_70.x * particleY;
    local_60[1][3] = local_88.y;
    local_60[2][2] = 1.0f;
    local_60[2][3] = local_88.z;
    local_60[0][2] = local_60[1][2] = local_60[2][0] = local_60[2][1] = 0.0f;
#if defined(DUSK_TARGET_3DS)
    submit_particle_quad(param_0, ctx, local_60, jpa_dl, sizeof(jpa_dl));
#else
    GXLoadPosMtxImm(local_60, 0);
    p_prj[param_0->mPrjType](param_0, local_60);
    GXCallDisplayList(jpa_dl, sizeof(jpa_dl));
#endif
}

#if defined(DUSK_TARGET_3DS)
// Native particle culling (JPAResource.cpp): the direction draw functions
// also carry each particle's base axis from one picture to the next (a
// parallel-transported frame around its direction). A particle the native
// path leaves out because it is off screen still takes that step, exactly as
// JPADrawDirection/JPADrawRotDirection take it, so its roll is the original's
// when it comes back into view.
bool JPANativeDrawKeepsBaseAxis(JPAResource::DrawParticleFunc func) {
    return func == JPADrawDirection || func == JPADrawRotDirection;
}

void JPANativeKeepBaseAxis(JPAEmitterWorkData* work, JPABaseParticle* ptcl) {
    if (ptcl->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }
    JGeometry::TVec3<f32> axisY;
    JGeometry::TVec3<f32> axisZ;
    p_direction[work->mDirType](work, ptcl, &axisY);
    if (axisY.isZero()) {
        return;
    }
    axisY.normalize();
    axisZ.cross(ptcl->mBaseAxis, axisY);
    if (axisZ.isZero()) {
        return;
    }
    axisZ.normalize();
    ptcl->mBaseAxis.cross(axisY, axisZ);
    ptcl->mBaseAxis.normalize();
}
#endif

void JPADrawRotation(JPAEmitterWorkData* param_0, JPABaseParticle* param_1 JPA_DRAW_CTX_PARAM) {
    if (param_1->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif

    f32 sinRot = JMASSin(param_1->mRotateAngle);
    f32 cosRot = JMASCos(param_1->mRotateAngle);
    f32 particleX = param_0->mGlobalPtclScl.x * param_1->mParticleScaleX;
    f32 particleY = param_0->mGlobalPtclScl.y * param_1->mParticleScaleY;
    Mtx auStack_88;
    p_rot[param_0->mRotType](sinRot, cosRot, auStack_88);
    p_plane[param_0->mPlaneType](auStack_88, particleX, particleY);
    auStack_88[0][3] = param_1->mPosition.x;
    auStack_88[1][3] = param_1->mPosition.y;
    auStack_88[2][3] = param_1->mPosition.z;
    MTXConcat(param_0->mPosCamMtx, auStack_88, auStack_88);
#if TARGET_PC
    submit_particle_quad(param_0, ctx, auStack_88, p_dl[param_0->mDLType], sizeof(jpa_dl));
#else
    GXLoadPosMtxImm(auStack_88, 0);
    p_prj[param_0->mPrjType](param_0, auStack_88);
    GXCallDisplayList(p_dl[param_0->mDLType], sizeof(jpa_dl));
#endif
}

void JPADrawPoint(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
    if (ptcl->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif

    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXBegin(GX_POINTS, GX_VTXFMT1, 1);
    GXPosition3f32(ptcl->mPosition.x, ptcl->mPosition.y, ptcl->mPosition.z);
    GXTexCoord2f32(0.0f, 0.0f);
    GXEnd();
    GXSetVtxDesc(GX_VA_POS, GX_INDEX8);
    GXSetVtxDesc(GX_VA_TEX0, GX_INDEX8);
}

void JPADrawLine(JPAEmitterWorkData* param_0, JPABaseParticle* param_1 JPA_DRAW_CTX_PARAM) {
    if (param_1->checkStatus(JPAPtclStts_Invisible)) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif

    JGeometry::TVec3<f32> local_1c(param_1->mPosition);
    JGeometry::TVec3<f32> local_28;
    param_1->getVelVec(&local_28);

    if (local_28.isZero()) {
        return;
    }

    local_28.setLength(param_0->mGlobalPtclScl.y * (25.0f * param_1->mParticleScaleY));
    local_28.sub(local_1c, local_28);
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXBegin(GX_LINES, GX_VTXFMT1, 2);
    GXPosition3f32(local_1c.x, local_1c.y, local_1c.z);
    GXTexCoord2f32(0.0f, 0.0f);
    GXPosition3f32(local_28.x, local_28.y, local_28.z);
    GXTexCoord2f32(0.0f, 1.0f);
    GXEnd();
    GXSetVtxDesc(GX_VA_POS, GX_INDEX8);
    GXSetVtxDesc(GX_VA_TEX0, GX_INDEX8);
}

JPANode<JPABaseParticle>* getNext(JPANode<JPABaseParticle>* param_0) {
    return param_0->getNext();
}

JPANode<JPABaseParticle>* getPrev(JPANode<JPABaseParticle>* param_0) {
    return param_0->getPrev();
}

typedef JPANode<JPABaseParticle>* (*getNodeFunc)(JPANode<JPABaseParticle>*);

void JPADrawStripe(JPAEmitterWorkData* param_0) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif

    JPABaseShape* shape = param_0->mpRes->getBsp();
    u32 ptcl_num = param_0->mpAlivePtcl->getNum();
    if (ptcl_num < 2) {
        return;
    }

    f32 coord = 0.0f;
    f32 step = 1.0f / (ptcl_num - 1.0f);
    f32 dVar14 = (1.0f + param_0->mPivot.x) * (25.0f * param_0->mGlobalPtclScl.x);
    f32 dVar13 = (1.0f - param_0->mPivot.x) * (25.0f * param_0->mGlobalPtclScl.x);
    Mtx local_c8;
    f32 dVar11;
    f32 dVar12;
    JGeometry::TVec3<f32> local_ec;
    JGeometry::TVec3<f32> local_e0[2];
    JGeometry::TVec3<f32> local_f8;
    JGeometry::TVec3<f32> local_104;
    JPANode<JPABaseParticle>* startNode = NULL;
    getNodeFunc node_func = NULL;
    if (shape->isDrawFwdAhead()) {
        startNode = param_0->mpAlivePtcl->getLast();
        node_func = getPrev;
        coord = 1.0f;
        step = -step;
    } else {
        startNode = param_0->mpAlivePtcl->getFirst();
        node_func = getNext;
    }

    GXLoadPosMtxImm(param_0->mPosCamMtx, 0);
    p_prj[param_0->mPrjType](param_0, param_0->mPosCamMtx);
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXBegin(GX_TRIANGLESTRIP, GX_VTXFMT1, ptcl_num << 1);
    for (JPANode<JPABaseParticle>* node = startNode; node != param_0->mpAlivePtcl->getEnd();
                                                     node = node_func(node), coord += step) {
        param_0->mpCurNode = node;
        JPABaseParticle* particle = node->getObject();
#if TARGET_PC && !defined(DUSK_TARGET_3DS)
        JPABaseParticle scratch;
        float age;
        particle = dusk::interp::particle::present(particle, scratch, age);
#endif
        local_ec.set(particle->mPosition);
        dVar11 = JMASSin(particle->mRotateAngle);
        dVar12 = JMASCos(particle->mRotateAngle);
        local_e0[0].set(-particle->mParticleScaleX * dVar14, 0.0f, 0.0f);
        local_e0[0].set(local_e0[0].x * dVar12, 0.0f, local_e0[0].x * dVar11);
        local_e0[1].set(particle->mParticleScaleX * dVar13, 0.0f, 0.0f);
        local_e0[1].set(local_e0[1].x * dVar12, 0.0f, local_e0[1].x * dVar11);
        p_direction[param_0->mDirType](param_0, particle, &local_f8);
        if (local_f8.isZero()) {
            local_f8.set(0.0f, 1.0f, 0.0f);
        } else {
            local_f8.normalize();
        }
        local_104.cross(particle->mBaseAxis, local_f8);
        if (local_104.isZero()) {
            local_104.set(1.0f, 0.0f, 0.0f);
        } else {
            local_104.normalize();
        }
        particle->mBaseAxis.cross(local_f8, local_104);
        particle->mBaseAxis.normalize();

        local_c8[0][0] = local_104.x;
        local_c8[0][1] = local_f8.x;
        local_c8[0][2] = particle->mBaseAxis.x;
        local_c8[0][3] = 0.0f;
        local_c8[1][0] = local_104.y;
        local_c8[1][1] = local_f8.y;
        local_c8[1][2] = particle->mBaseAxis.y;
        local_c8[1][3] = 0.0f;
        local_c8[2][0] = local_104.z;
        local_c8[2][1] = local_f8.z;
        local_c8[2][2] = particle->mBaseAxis.z;
        local_c8[2][3] = 0.0f;
        MTXMultVecArraySR(local_c8, (Vec*)local_e0, (Vec*)local_e0, 2);
        GXPosition3f32(local_e0[0].x + local_ec.x, local_e0[0].y + local_ec.y,
                       local_e0[0].z + local_ec.z);
        GXTexCoord2f32(0.0f, coord);
        GXPosition3f32(local_e0[1].x + local_ec.x, local_e0[1].y + local_ec.y,
                       local_e0[1].z + local_ec.z);
        GXTexCoord2f32(1.0f, coord);
    }
    GXEnd();
    GXSetVtxDesc(GX_VA_POS, GX_INDEX8);
    GXSetVtxDesc(GX_VA_TEX0, GX_INDEX8);
}

void JPADrawStripeX(JPAEmitterWorkData* param_0) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif

    JPABaseShape* shape = param_0->mpRes->getBsp();
    u32 ptcl_num = param_0->mpAlivePtcl->getNum();
    if (ptcl_num < 2) {
        return;
    }

    f32 start_coord = 0.0f;
    f32 coord = 0.0f;
    f32 step = 1.0f / (ptcl_num - 1.0f);
    f32 local_154 = (1.0f + param_0->mPivot.x) * (25.0f * param_0->mGlobalPtclScl.x);
    f32 local_158 = (1.0f - param_0->mPivot.x) * (25.0f * param_0->mGlobalPtclScl.x);
    f32 local_15c = (1.0f + param_0->mPivot.y) * (25.0f * param_0->mGlobalPtclScl.y);
    f32 local_160 = (1.0f - param_0->mPivot.y) * (25.0f * param_0->mGlobalPtclScl.y);
    Mtx local_90;
    f32 dVar11;
    f32 dVar12;
    JGeometry::TVec3<f32> local_b4;
    JGeometry::TVec3<f32> local_a8[2];
    JGeometry::TVec3<f32> local_c0;
    JGeometry::TVec3<f32> local_cc;
    JPANode<JPABaseParticle>* startNode = NULL;
    getNodeFunc node_func = NULL;
    if (shape->isDrawFwdAhead()) {
        startNode = param_0->mpAlivePtcl->getLast();
        node_func = getPrev;
        start_coord = coord = 1.0f;
        step = -step;
    } else {
        startNode = param_0->mpAlivePtcl->getFirst();
        node_func = getNext;
    }

    GXLoadPosMtxImm(param_0->mPosCamMtx, 0);
    p_prj[param_0->mPrjType](param_0, param_0->mPosCamMtx);
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXBegin(GX_TRIANGLESTRIP, GX_VTXFMT1, ptcl_num << 1);
    for (JPANode<JPABaseParticle>* node = startNode; node != param_0->mpAlivePtcl->getEnd();
                                                     node = node_func(node), coord += step) {
        param_0->mpCurNode = node;
        JPABaseParticle* particle = node->getObject();
#if TARGET_PC && !defined(DUSK_TARGET_3DS)
        JPABaseParticle scratch;
        float age;
        particle = dusk::interp::particle::present(particle, scratch, age);
#endif
        local_b4.set(particle->mPosition);
        dVar11 = JMASSin(particle->mRotateAngle);
        dVar12 = JMASCos(particle->mRotateAngle);
        local_a8[0].set(-particle->mParticleScaleX * local_154, 0.0f, 0.0f);
        local_a8[0].set(local_a8[0].x * dVar12, 0.0f, local_a8[0].x * dVar11);
        local_a8[1].set(particle->mParticleScaleX * local_158, 0.0f, 0.0f);
        local_a8[1].set(local_a8[1].x * dVar12, 0.0f, local_a8[1].x * dVar11);
        p_direction[param_0->mDirType](param_0, particle, &local_c0);
        if (local_c0.isZero()) {
            local_c0.set(0.0f, 1.0f, 0.0f);
        } else {
            local_c0.normalize();
        }
        local_cc.cross(particle->mBaseAxis, local_c0);
        if (local_cc.isZero()) {
            local_cc.set(1.0f, 0.0f, 0.0f);
        } else {
            local_cc.normalize();
        }
        particle->mBaseAxis.cross(local_c0, local_cc);
        particle->mBaseAxis.normalize();

        local_90[0][0] = local_cc.x;
        local_90[0][1] = local_c0.x;
        local_90[0][2] = particle->mBaseAxis.x;
        local_90[0][3] = 0.0f;
        local_90[1][0] = local_cc.y;
        local_90[1][1] = local_c0.y;
        local_90[1][2] = particle->mBaseAxis.y;
        local_90[1][3] = 0.0f;
        local_90[2][0] = local_cc.z;
        local_90[2][1] = local_c0.z;
        local_90[2][2] = particle->mBaseAxis.z;
        local_90[2][3] = 0.0f;
        MTXMultVecArraySR(local_90, (Vec*)local_a8, (Vec*)local_a8, 2);
        GXPosition3f32(local_a8[0].x + local_b4.x, local_a8[0].y + local_b4.y,
                       local_a8[0].z + local_b4.z);
        GXTexCoord2f32(0.0f, coord);
        GXPosition3f32(local_a8[1].x + local_b4.x, local_a8[1].y + local_b4.y,
                       local_a8[1].z + local_b4.z);
        GXTexCoord2f32(1.0f, coord);
    }
    GXEnd();

    coord = start_coord;
    GXBegin(GX_TRIANGLESTRIP, GX_VTXFMT1, ptcl_num << 1);
    for (JPANode<JPABaseParticle>* node = startNode; node != param_0->mpAlivePtcl->getEnd();
                                                     node = node_func(node), coord += step) {
        param_0->mpCurNode = node;
        JPABaseParticle* particle = node->getObject();
#if TARGET_PC && !defined(DUSK_TARGET_3DS)
        JPABaseParticle scratch;
        float age;
        particle = dusk::interp::particle::present(particle, scratch, age);
#endif
        local_b4.set(particle->mPosition);
        dVar11 = JMASCos(particle->mRotateAngle);
        dVar12 = -JMASSin(particle->mRotateAngle);
        local_a8[0].set(-particle->mParticleScaleY * local_15c, 0.0f, 0.0f);
        local_a8[0].set(local_a8[0].x * dVar12, 0.0f, local_a8[0].x * dVar11);
        local_a8[1].set(particle->mParticleScaleY * local_160, 0.0f, 0.0f);
        local_a8[1].set(local_a8[1].x * dVar12, 0.0f, local_a8[1].x * dVar11);
        p_direction[param_0->mDirType](param_0, particle, &local_c0);
        if (local_c0.isZero()) {
            local_c0.set(0.0f, 1.0f, 0.0f);
        } else {
            local_c0.normalize();
        }
        local_cc.cross(particle->mBaseAxis, local_c0);
        if (local_cc.isZero()) {
            local_cc.set(1.0f, 0.0f, 0.0f);
        } else {
            local_cc.normalize();
        }
        particle->mBaseAxis.cross(local_c0, local_cc);
        particle->mBaseAxis.normalize();

        local_90[0][0] = local_cc.x;
        local_90[0][1] = local_c0.x;
        local_90[0][2] = particle->mBaseAxis.x;
        local_90[0][3] = 0.0f;
        local_90[1][0] = local_cc.y;
        local_90[1][1] = local_c0.y;
        local_90[1][2] = particle->mBaseAxis.y;
        local_90[1][3] = 0.0f;
        local_90[2][0] = local_cc.z;
        local_90[2][1] = local_c0.z;
        local_90[2][2] = particle->mBaseAxis.z;
        local_90[2][3] = 0.0f;
        MTXMultVecArraySR(local_90, (Vec*)local_a8, (Vec*)local_a8, 2);
        GXPosition3f32(local_a8[0].x + local_b4.x, local_a8[0].y + local_b4.y,
                       local_a8[0].z + local_b4.z);
        GXTexCoord2f32(0.0f, coord);
        GXPosition3f32(local_a8[1].x + local_b4.x, local_a8[1].y + local_b4.y,
                       local_a8[1].z + local_b4.z);
        GXTexCoord2f32(1.0f, coord);
    }
    GXEnd();
    GXSetVtxDesc(GX_VA_POS, GX_INDEX8);
    GXSetVtxDesc(GX_VA_TEX0, GX_INDEX8);
}

void JPADrawEmitterCallBackB(JPAEmitterWorkData* work) {
#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif

    JPABaseEmitter* emtr = work->mpEmtr;
    if (emtr->mpEmtrCallBack == NULL) {
        return;
    }

    emtr->mpEmtrCallBack->draw(emtr);
}

void JPADrawParticleCallBack(JPAEmitterWorkData* work, JPABaseParticle* ptcl JPA_DRAW_CTX_PARAM) {
    JPABaseEmitter* emtr = work->mpEmtr;
    if (emtr->mpPtclCallBack == NULL) {
        return;
    }

#if !defined(DUSK_TARGET_3DS)
    ZoneScoped;
#endif
    emtr->mpPtclCallBack->draw(emtr, ptcl);
}

static void makeColorTable(GXColor** o_color_table, JPAClrAnmKeyData const* i_data, u8 param_2,
                           s16 i_size, JKRHeap* i_heap) {
    GXColor* p_clr_tbl = (GXColor*)JKRAllocFromHeap(i_heap, (i_size + 1) * 4, 4);
    JUT_ASSERT(1548, p_clr_tbl);
    f32 r_step, g_step, b_step, a_step;
    r_step = g_step = b_step = a_step = 0.0f;
    f32 r = i_data[0].color.r;
    f32 g = i_data[0].color.g;
    f32 b = i_data[0].color.b;
    f32 a = i_data[0].color.a;
    int j = 0;
    for (s16 i = 0; i < i_size + 1; i++) {
        if (i == i_data[j].index) {
            p_clr_tbl[i] = i_data[j].color;
            r = i_data[j].color.r;
            g = i_data[j].color.g;
            b = i_data[j].color.b;
            a = i_data[j].color.a;
            j++;
            if (j < param_2) {
                f32 base_step = 1.0f / (i_data[j].index - i_data[j - 1].index);
                r_step = base_step * ((f32)i_data[j].color.r - r);
                g_step = base_step * ((f32)i_data[j].color.g - g);
                b_step = base_step * ((f32)i_data[j].color.b - b);
                a_step = base_step * ((f32)i_data[j].color.a - a);
            } else {
                r_step = g_step = b_step = a_step = 0.0f;
            }
        } else {
            r += r_step;
            p_clr_tbl[i].r = r;
            g += g_step;
            p_clr_tbl[i].g = g;
            b += b_step;
            p_clr_tbl[i].b = b;
            a += a_step;
            p_clr_tbl[i].a = a;
        }
    }
    *o_color_table = p_clr_tbl;
}

DUSK_GAME_DATA GXBlendMode JPABaseShape::st_bm[3] = {
    GX_BM_NONE,
    GX_BM_BLEND,
    GX_BM_LOGIC,
};

DUSK_GAME_DATA GXBlendFactor JPABaseShape::st_bf[10] = {
    GX_BL_ZERO,      GX_BL_ONE,           GX_BL_SRCCLR, GX_BL_INVSRCCLR,
    GX_BL_DSTCLR, GX_BL_INVDSTCLR, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA,
    GX_BL_DSTALPHA, GX_BL_INVDSTALPHA,
};

DUSK_GAME_DATA GXLogicOp JPABaseShape::st_lo[16] = {
    GX_LO_CLEAR,   GX_LO_SET,     GX_LO_COPY,   GX_LO_INVCOPY, GX_LO_NOOP, GX_LO_INV,
    GX_LO_AND,     GX_LO_NAND,    GX_LO_OR,     GX_LO_NOR,      GX_LO_XOR,  GX_LO_EQUIV,
    GX_LO_REVAND, GX_LO_INVAND, GX_LO_REVOR, GX_LO_INVOR,
};

DUSK_GAME_DATA GXCompare JPABaseShape::st_c[8] = {
    GX_NEVER, GX_LESS, GX_LEQUAL, GX_EQUAL, GX_NEQUAL, GX_GEQUAL, GX_GREATER, GX_ALWAYS,
};

DUSK_GAME_DATA GXAlphaOp JPABaseShape::st_ao[4] = {
    GX_AOP_AND,
    GX_AOP_OR,
    GX_AOP_XOR,
    GX_AOP_XNOR,
};

DUSK_GAME_DATA GXTevColorArg JPABaseShape::st_ca[6][4] = {
    {
        GX_CC_ZERO,
        GX_CC_TEXC,
        GX_CC_ONE,
        GX_CC_ZERO,
    },
    {
        GX_CC_ZERO,
        GX_CC_C0,
        GX_CC_TEXC,
        GX_CC_ZERO,
    },
    {
        GX_CC_C0,
        GX_CC_ONE,
        GX_CC_TEXC,
        GX_CC_ZERO,
    },
    {
        GX_CC_C1,
        GX_CC_C0,
        GX_CC_TEXC,
        GX_CC_ZERO,
    },
    {
        GX_CC_ZERO,
        GX_CC_TEXC,
        GX_CC_C0,
        GX_CC_C1,
    },
    {
        GX_CC_ZERO,
        GX_CC_ZERO,
        GX_CC_ZERO,
        GX_CC_C0,
    },
};

DUSK_GAME_DATA GXTevAlphaArg JPABaseShape::st_aa[2][4] = {
    {
        GX_CA_ZERO,
        GX_CA_TEXA,
        GX_CA_A0,
        GX_CA_ZERO,
    },
    {
        GX_CA_ZERO,
        GX_CA_ZERO,
        GX_CA_ZERO,
        GX_CA_A0,
    },
};

JPABaseShape::JPABaseShape(u8 const* pData, JKRHeap* pHeap) {
    pBsd = (const JPABaseShapeData*)pData;

    if (isTexCrdAnm()) {
        mpTexCrdMtxAnmTbl = (const void*)(pData + sizeof(JPABaseShapeData));
    } else {
        mpTexCrdMtxAnmTbl = NULL;
    }

    if (isTexAnm()) {
        JUT_ASSERT(1698, pBsd->texAnmKeyNum != 0);
        u32 offs = sizeof(JPABaseShapeData);
        if (isTexCrdAnm()) {
            offs += 0x28;
        }
        mpTexIdxAnimTbl = (const u8*)(pData + offs);
    } else {
        mpTexIdxAnimTbl = NULL;
    }

    if (isPrmAnm()) {
        JUT_ASSERT(1707, pBsd->prmAnmKeyNum != 0);
        JPAClrAnmKeyData* anmKeyData = (JPAClrAnmKeyData*)(pData + pBsd->mClrPrmAnmOffset);
        makeColorTable(&mpPrmClrAnmTbl, anmKeyData,
                       pBsd->prmAnmKeyNum, pBsd->mClrAnmFrmMax, pHeap);
    } else {
        mpPrmClrAnmTbl = NULL;
    }

    if (isEnvAnm()) {
        JUT_ASSERT(1716, pBsd->envAnmKeyNum != 0);
        JPAClrAnmKeyData* anmKeyData = (JPAClrAnmKeyData*)(pData + pBsd->mClrEnvAnmOffset);
        makeColorTable(&mpEnvClrAnmTbl, anmKeyData,
                       pBsd->envAnmKeyNum, pBsd->mClrAnmFrmMax, pHeap);
    } else {
        mpEnvClrAnmTbl = NULL;
    }
}

void JPABaseShape::setGX(JPAEmitterWorkData* work) const {
    JPAExtraShape* extraShape = work->mpRes->getEsp();
    const GXTevColorArg* colorArg = st_ca[(pBsd->mFlags >> 0x0F) & 0x07];
    const GXTevAlphaArg* alphaArg = st_aa[(pBsd->mFlags >> 0x12) & 0x01];
    GXSetBlendMode(st_bm[pBsd->mBlendModeCfg & 0x03], st_bf[(pBsd->mBlendModeCfg >> 2) & 0x0F], st_bf[(pBsd->mBlendModeCfg >> 6) & 0x0F], st_lo[(pBsd->mBlendModeCfg >> 10) & 0x0F]);
    GXSetZMode(pBsd->mZModeCfg & 0x01, st_c[(pBsd->mZModeCfg >> 1) & 0x07], (pBsd->mZModeCfg >> 4) & 0x01);
    GXSetAlphaCompare(st_c[pBsd->mAlphaCompareCfg & 0x07], pBsd->mAlphaRef0, st_ao[(pBsd->mAlphaCompareCfg >> 3) & 0x03], st_c[(pBsd->mAlphaCompareCfg >> 5) & 0x07], pBsd->mAlphaRef1);
    GXSetTevColorIn(GX_TEVSTAGE0, colorArg[0], colorArg[1], colorArg[2], colorArg[3]);
    GXSetTevAlphaIn(GX_TEVSTAGE0, alphaArg[0], alphaArg[1], alphaArg[2], alphaArg[3]);
    GXSetTevDirect(GX_TEVSTAGE0);
    GXSetTevDirect(GX_TEVSTAGE1);
    GXSetZCompLoc((pBsd->mZModeCfg >> 5) & 0x01);
}
