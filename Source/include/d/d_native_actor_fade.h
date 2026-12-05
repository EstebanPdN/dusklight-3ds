#ifndef D_NATIVE_ACTOR_FADE_H
#define D_NATIVE_ACTOR_FADE_H

#include "d/d_native_lod.h"

namespace dNativeLod {

inline unsigned risingOpacity(float value, float start, float end) {
    return unsigned(255.f * (1.f - fadeRamp(value - start, end - start, 1.f)) + .5f);
}

// Simulation sleeps only when the anchor is both distant and behind the eye.
inline unsigned rearDistanceOpacity(float distance, float forward, float limit, float band) {
    return std::max(unsigned(255.f * fadeRamp(distance, limit, band) + .5f),
                    risingOpacity(forward, 0.f, limit * band));
}

constexpr unsigned walkerArrivalTicks = 16;
constexpr float walkerDepartureBand = 160.f;

// Distance along the remaining path, capped once the walker is fully visible.
// checkPoint() can finish from either horizontal proximity or its travel budget.
template<class Point, class Waypoint>
unsigned walkerDepartureOpacity(const Point& pos, const Waypoint* points, int count, int index,
                                int direction, float travelLeft, float speed) {
    if (!points || index < 0 || index >= count) return 255;
    const auto horizontal = [](const auto& a, const auto& b) {
        const float x = a.x - b.x, z = a.z - b.z;
        return std::sqrt(x * x + z * z);
    };
    const int step = direction > 0 ? 1 : -1;
    const int last = step > 0 ? count - 1 : 0;
    float remaining = std::max(0.f, std::min(travelLeft, horizontal(pos, points[index].m_position)));
    const float stop = std::max(10.f, 2.f * speed);
    while (index != last && remaining < stop + walkerDepartureBand) {
        remaining += horizontal(points[index].m_position, points[index + step].m_position);
        index += step;
    }
    return risingOpacity(remaining, stop, stop + walkerDepartureBand);
}

// Find the nearest point of a rotated or scaled actor box to the eye (view origin).
// With shear this still picks a point inside the box. If the clipper can reject
// all eight corners at the far plane, this point is at least that far away.
template<class Point>
float actorBoxDistance(const float view[][4], const Point& lo, const Point& hi) {
    float p[3] = {view[0][3], view[1][3], view[2][3]};
    const float low[3] = {lo.x, lo.y, lo.z};
    const float high[3] = {hi.x, hi.y, hi.z};
    for (int i = 0; i < 3; ++i) {
        const float x = view[0][i], y = view[1][i], z = view[2][i];
        const float norm = x * x + y * y + z * z;
        if (norm > 0.f) {
            const float local = -(x * p[0] + y * p[1] + z * p[2]) / norm;
            const float along = std::clamp(local, std::min(low[i], high[i]), std::max(low[i], high[i]));
            p[0] += x * along;
            p[1] += y * along;
            p[2] += z * along;
        }
    }
    return std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
}

} // namespace dNativeLod

#if defined(DUSK_TARGET_3DS)
#include "d/d_com_inf_game.h"
#include "JSystem/J3DGraphBase/J3DDrawBuffer.h"
#include "JSystem/J3DGraphBase/J3DPacket.h"
#include "JSystem/J3DGraphBase/J3DSys.h"

namespace dNativeLod {
inline bool actorTransitionEnabled(fopAc_ac_c* actor) {
    return dusk::native::features::on(dusk::native::features::Id::fade) &&
           config().actorFade > 0.f && !fopAcM_CheckStatus(actor, fopAcStts_NOPAUSE_e) && !dComIfGp_event_runCheck() &&
           (!dComIfGp_getAttention() || dComIfGp_getAttention()->LockonTarget(0) != actor);
}

// Rule "fade" for a J3DPacket an actor draws itself (flag cloth): the actor's opacity is kept in
// the packet when its draw method enters it; a faded packet goes to the translucent list, as a
// faded model does (m_Do_ext.cpp mDoExt_entry), a hidden one is not entered, and its draw runs
// with that opacity (gx_fade.hpp). Packets drawn whole keep the original path.
extern "C" void duskNativeDrawFade(unsigned opacity);
inline void entryFadedPacket(J3DPacket* packet, u8& packetFade, J3DDrawBuffer* opaque = nullptr) {
    packetFade = drawOwnerFade;
    if (packetFade == 0) return;
    if (packetFade != 255) j3dSys.getDrawBuffer(1)->entryImm(packet, 0);
    else (opaque ? opaque : j3dSys.getDrawBuffer(0))->entryImm(packet, 0);
}
struct PacketFadeScope {
    const u8 fade;
    explicit PacketFadeScope(u8 opacity) : fade(opacity) { if (fade != 255) duskNativeDrawFade(fade); }
    ~PacketFadeScope() { if (fade != 255) duskNativeDrawFade(255); }
};

class ScopedActorOpacity {
    u8 previous;
    bool tiny;
public:
    explicit ScopedActorOpacity(unsigned limit) : previous(drawOwnerFade), tiny(drawOwnerTiny) {
        drawOwnerFade = std::min<unsigned>(previous, limit);
        drawOwnerTiny = tiny || drawOwnerFade == 0;
    }
    ~ScopedActorOpacity() {
        drawOwnerFade = previous;
        drawOwnerTiny = tiny;
    }
};
} // namespace dNativeLod
#endif
#endif
