#ifndef D_NATIVE_LOD_H
#define D_NATIVE_LOD_H

// Native New 3DS level of detail: every rule and threshold in one place.
//
// The owner's ask (2026-11-18): far things drawn with less, things too small
// on the 400x240 screen not drawn, the game complete and playable, the picture
// changed only subtly; shadows and fog stay. Each rule is decided per picture
// from what the camera sees and only changes what is drawn: no rule changes
// game logic, collision or what an actor computes.
//
//   far    actors, grass and other clipper users stop at this camera distance
//          (room geometry keeps the original one)                [Candidate 91]
//   bg     room shapes whose box projects under N px are hidden  [Candidate 91]
//          (switch `bgdist`, Alpha 25: measured by the distance to the box's
//          near edge, hidden under N px, back above 1.25 N; without it by the
//          depth along the view, as since Alpha 13. In 14 zones of the
//          automatic test it hid no shape: room shapes are large.)
//   actor  actors whose cull volume projects under N px are not drawn (Link
//          and events exempt)                                     [Candidate 91]
//          (bg and actor use the Candidate 91 measure: radius x 240 / depth)
//   parts  a part (J3D shape) of an ordinary actor's model whose box projects
//          under N screen pixels (radius) is not entered: the eyes of a
//          villager 1200 units away, a fish a few pixels long. Link, Epona, the
//          locked-on actor and every actor during an event are exempt. Sizes
//          come from the SHP1 boxes, checked on all 13,371 shapes of the disc
//          (a one-off survey; its tool was not kept): a one-matrix shape's box is its
//          extent in its joint's space (scaled by the joint's world matrix); a
//          shape of several matrices has its bind-pose extent in the model's
//          space (taken 1.5 times: the largest bind-pose-to-box ratio of such
//          shapes on the disc is 1.40), placed by the model's base matrix and
//          widened by the root joint's animated offset.
//   shadow outside events, the model shadow of a caster other than Link and
//          Epona whose near edge is past this camera depth is drawn as a blob
//          of the same darkness (the original fades model shadows out between
//          depths 1000 and 2000; Alpha 13 made the blob past 1400)
//   grass  grass and flowers: half density past the first camera depth, a
//          quarter past the second, none past the third
//   skin   the skin (envelope) matrices of a model are made for the picture
//          that draws it, not on the logic ticks in between whose picture is
//          never drawn: the picture is the same, the ticks cost less
//   levels (switch `lod`, runtime/perf_features.hpp) a shape with levels of
//          detail (sdmc:/3ds/DuskLight/zelda.lod, Tools/3ds/model_lod.py) is
//          drawn with the coarsest level whose error (the largest distance
//          of the shape's surface to the reduced one, model units) projects
//          under N screen pixels at the near edge of the shape's bound;
//          going coarser needs 0.8 N, going back finer happens past N, so a
//          shape at the edge does not flicker. Never Link's models, never an
//          actor's during an event by default. Room models keep their levels.
//          demolevels enables a separate subpixel limit for DEMO00 models.
//          A model's record is read from the SD by a thread of its own
//          (Alpha 25, runtime/model_lod.cpp): the model is drawn whole for the
//          few pictures the read takes instead of stalling the picture.
//   shadowlevels (switch `shadow`) every model shadow caster, Link and
//          Epona too, is replayed with the coarsest level whose error stays
//          under N pixels of the shadow image (its tile is 64 or 128 pixels
//          for a box of 0.8 x the caster's shadow size)
//   shadowpx (switch `shadow`) outside events, the model shadow of a caster
//          other than Link and Epona whose half-width projects under N
//          pixels at its near edge is a blob of the same darkness, as past
//          the shadow depth
//   fade   (switch `fade`, Alpha 24) an ordinary actor is not hidden in one
//          picture: over the last `fade` part of the distance where "actor"
//          (its size) or "actorfar" (a hard distance) stops drawing it, its
//          models are drawn with an opacity that follows the distance, and
//          its shadow with them. The distance is the camera's to the near
//          edge of the cull volume, not its depth, so turning the camera
//          never changes it. Link, Epona, the locked-on actor and every actor
//          during an event are exempt; game logic is untouched (the original
//          "not drawn" condition still follows the frustum alone).
//          (Alpha 25, switch `farfade`) The far plane of the clipper (the
//          stage's own cull distance, at most "far") times the actor's own
//          cull distance factor ends an ordinary actor the same way, over the
//          last 15 % (farBand): it used to be cut there in one picture, by the
//          depth along the view, so an actor at the side of the picture was
//          drawn and vanished when the camera turned to face it.
//          Grass and flowers keep the steps' distances but lose their tufts
//          one at a time, in a fixed scattered order, by the camera's
//          distance: the share kept falls from 1 at the first step to 0.35
//          at the second and 0 at the third, instead of halving in one
//          picture. A model shadow that becomes a blob ("shadow", "shadowpx")
//          is drawn as both over a band before the threshold, the blob
//          growing as darkness moves to it from the model shadow.
//          (2026-12-05, the owner: "the fade must be on everything that pops")
//          In time too: the opacity shown moves at most fadeStepPerPicture a
//          picture (timedOpacity), so what the rules switch at once (an event
//          starting or ending, a lock-on, a camera cut) fades over about a
//          third of a second; during an event and for the locked-on actor the
//          far plane's band is kept (farOnlyConfig), as the clipper still cuts
//          there. What an actor draws besides its models follows its opacity:
//          the twilight citizens' spirit flames (emitter alpha), line material
//          0 strands as material 1 (width), and the packets of flag cloth and
//          the wall chain (entryFadedPacket: translucent list, opacity).
//
// sdmc:/3ds/DuskLight/lod.txt, read once at boot: words separated by spaces or
// lines. "none" turns every rule off (the original game), "alpha13" restores
// Alpha 13 (the Candidate 91 rules and the 1400 shadow depth only); after them
// "key=value" words change one value: far=6000 bg=6 actor=8 parts=1.5
// shadow=1100 grass=500,1200,2400 skin=1 census=1 levels=0.75
// shadowlevels=0.75 shadowpx=16 fade=0.3 actorfar=3500 (0 turns a rule off;
// shadow=2000 never makes a blob). The older draw-distance.txt
// ("FAR [BG [ACTOR]]") is read first and still works.
// census=1 writes two log lines every 300 drawn pictures ("Native LOD ...").

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace dNativeLod {

// Defaults (Alpha 14): the Alpha 13 picture (parts off, shadow blob past 1400,
// grass 600/1400/2800) plus the exact skin rule. Measured in Azahar, Ordon
// village, one tick per picture: parts=1.5 shadow=1100 grass=500,1200,2400
// saved 2 draws of 275 and no time (94.1 against 93.5 ms), so the picture
// stays as it was; lod.txt still selects them.
struct Config {
    float drawFar = 6000.0f;
    float bgPixels = 6.0f;
    float actorPixels = 8.0f;
    float partPixels = 0.0f;
    float shadowDepth = 1400.0f;
    float grass[3] = {600.0f, 1400.0f, 2800.0f};
    bool skin = true;
    bool census = true;
    // Behind their switches (perf_features.hpp lod, shadow): measured in the
    // emulator against the reference picture before they were turned on.
    float levelPixels = 0.75f;
    float demoLevelPixels = 0.0f;
    // 2.0 was measured on the console on 2026-12-02 together with a glow made
    // every other picture (v6): no gain (cases 112/115/125: -0.95/+0.60/-0.55
    // FPS), so 0.75 stays.
    float shadowLevelPixels = 0.75f;
    float shadowPixels = 16.0f;
    // Behind the switch `fade`: the part of the limit distance an actor
    // fades over, and the hard distance of ordinary actors up to
    // actorFarRadius. Alpha 24, chosen with pictures and counts in F_SP103
    // and F_SP104 (Build/alpha24/ws-fade/evidence): a villager (cull radius
    // 346) fades from 2450 units, about 10 pixels tall, and is gone at 3500,
    // about 7; the clipper's far plane (6000) no longer cuts one that is
    // still drawn.
    float actorFade = 0.3f;
    float actorFar = 3500.0f;
    // Also behind `fade`: where an actor's size limit ends, as a part of the
    // distance where Alpha 23 hid it in one picture. 1.15 with a band of 0.3
    // puts the fade around that point (whole to 0.8 of it, gone at 1.15), so
    // a thing is seen about as far as before and never goes at once. The
    // owner asked (2026-11-21) to bring stones and grass nearer "to save
    // more"; measured at 0.75 in the emulator it saved 8 to 10 draws of 250
    // in the village and none at the spring path's arrival (the size rule
    // already hides what is small there), and a stone 14 pixels wide beside
    // the path was not drawn: not worth it. lod.txt `reach=0.75` tries it.
    float reach = 1.15f;
};

// The hard distance applies to actors whose cull volume has a radius up to
// this (people, animals, stones, pots); larger ones (scenery that is an
// actor) keep only the size rule and the clipper's far plane.
constexpr float actorFarRadius = 400.0f;
// Scaled/animated bounds can straddle 400 from one picture to the next.
constexpr float actorFarRadiusBand = 40.0f;

inline Config noneConfig() {
    Config c;
    c.drawFar = 1.0e9f;
    c.bgPixels = c.actorPixels = c.partPixels = 0.0f;
    c.shadowDepth = 2000.0f;
    c.grass[0] = c.grass[1] = c.grass[2] = 0.0f;
    c.skin = false;
    c.levelPixels = c.shadowLevelPixels = c.shadowPixels = 0.0f;
    c.actorFade = 0.0f;
    c.actorFar = 1.0e9f;
    c.reach = 1.0f;
    return c;
}

inline Config alpha13Config() {
    Config c;
    c.partPixels = 0.0f;
    c.shadowDepth = 1400.0f;
    c.grass[0] = 600.0f;
    c.grass[1] = 1400.0f;
    c.grass[2] = 2800.0f;
    c.skin = false;
    return c;
}

// Applies the words of lod.txt to c; returns the number of words not
// understood (each is left without effect).
inline int parseConfig(const char* text, Config& c) {
    int refused = 0;
    char word[64];
    const char* at = text;
    while (*at != '\0') {
        while (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n' || *at == ';') {
            ++at;
        }
        size_t n = 0;
        while (at[n] != '\0' && at[n] != ' ' && at[n] != '\t' && at[n] != '\r' && at[n] != '\n' &&
               at[n] != ';') {
            ++n;
        }
        if (n == 0) {
            break;
        }
        const size_t kept = n < sizeof(word) - 1 ? n : sizeof(word) - 1;
        std::memcpy(word, at, kept);
        word[kept] = '\0';
        at += n;
        if (!std::strcmp(word, "none") || !std::strcmp(word, "0") || !std::strcmp(word, "off")) {
            c = noneConfig();
            continue;
        }
        if (!std::strcmp(word, "alpha13")) {
            c = alpha13Config();
            continue;
        }
        char* value = std::strchr(word, '=');
        if (value == nullptr) {
            ++refused;
            continue;
        }
        *value++ = '\0';
        char* end = nullptr;
        const float v = std::strtof(value, &end);
        if (end == value) {
            ++refused;
            continue;
        }
        if (!std::strcmp(word, "far") && v >= 1000.0f && v <= 1.0e9f) {
            c.drawFar = v;
        } else if (!std::strcmp(word, "bg") && v >= 0.0f && v <= 64.0f) {
            c.bgPixels = v;
        } else if (!std::strcmp(word, "actor") && v >= 0.0f && v <= 64.0f) {
            c.actorPixels = v;
        } else if (!std::strcmp(word, "parts") && v >= 0.0f && v <= 16.0f) {
            c.partPixels = v;
        } else if (!std::strcmp(word, "shadow") && (v == 0.0f || (v >= 1000.0f && v <= 2000.0f))) {
            c.shadowDepth = v == 0.0f ? 2000.0f : v;
        } else if (!std::strcmp(word, "grass") && v >= 0.0f) {
            float steps[3] = {v, 0.0f, 0.0f};
            int count = 1;
            while (count < 3 && *end == ',') {
                const char* next = end + 1;
                steps[count] = std::strtof(next, &end);
                if (end == next || steps[count] < steps[count - 1]) {
                    break;
                }
                ++count;
            }
            if (v == 0.0f) {
                c.grass[0] = c.grass[1] = c.grass[2] = 0.0f;
            } else if (count == 3) {
                c.grass[0] = steps[0];
                c.grass[1] = steps[1];
                c.grass[2] = steps[2];
            } else {
                ++refused;
            }
        } else if (!std::strcmp(word, "skin") && (v == 0.0f || v == 1.0f)) {
            c.skin = v != 0.0f;
        } else if (!std::strcmp(word, "census") && (v == 0.0f || v == 1.0f)) {
            c.census = v != 0.0f;
        } else if (!std::strcmp(word, "levels") && v >= 0.0f && v <= 8.0f) {
            c.levelPixels = v;
        } else if (!std::strcmp(word, "demolevels") && v >= 0.0f && v <= 0.75f) {
            c.demoLevelPixels = v;
        } else if (!std::strcmp(word, "shadowlevels") && v >= 0.0f && v <= 8.0f) {
            c.shadowLevelPixels = v;
        } else if (!std::strcmp(word, "shadowpx") && v >= 0.0f && v <= 64.0f) {
            c.shadowPixels = v;
        } else if (!std::strcmp(word, "fade") && v >= 0.0f && v <= 0.9f) {
            c.actorFade = v;
        } else if (!std::strcmp(word, "actorfar") && (v == 0.0f || (v >= 500.0f && v <= 1.0e9f))) {
            c.actorFar = v == 0.0f ? 1.0e9f : v;
        } else if (!std::strcmp(word, "reach") && v >= 0.2f && v <= 1.5f) {
            c.reach = v;
        } else {
            ++refused;
        }
    }
    return refused;
}

// Screen pixels per world unit at depth 1 for the radius of a sphere, from
// the clipper's cot(fovy) (mDoLib_clipper::getFovyRate): the vertical half
// field of view covers 120 of the 240 lines.
inline float pixelsPerUnit(float cotFovy) {
    if (!(cotFovy > -1.0e6f && cotFovy < 1.0e6f)) {
        return 208.0f;
    }
    return 120.0f * (cotFovy + std::sqrt(1.0f + cotFovy * cotFovy));
}

// A sphere of this radius at this depth (world units in front of the camera)
// covers less than minPixels of radius on the top screen. A sphere that
// reaches the camera plane never does.
inline bool partTooSmall(float radius, float depth, float unitPixels, float minPixels) {
    if (minPixels <= 0.0f || !(radius > 0.0f) || depth <= 1.0f) {
        return false;
    }
    return radius * unitPixels < minPixels * depth;
}

// Level of detail of a shape (rules "levels" and "shadowlevels"): the
// coarsest of `levels` whose error (model units, error[l - 1] for level l)
// times `pixelsPerUnit` stays under the limit; a level coarser than the one
// kept so far must stay under 0.8 of it. 0: the shape is drawn whole.
inline unsigned chooseLevel(const float* error, unsigned levels, float pixelsPerUnit, float limit, unsigned previous) {
    if (limit <= 0.0f || !(pixelsPerUnit > 0.0f) || !(pixelsPerUnit < 1.0e6f)) {
        return 0;
    }
    for (unsigned l = levels; l >= 1; --l) {
        const float allowed = l <= previous ? limit : 0.8f * limit;
        if (error[l - 1] * pixelsPerUnit <= allowed) {
            return l;
        }
    }
    return 0;
}

// Rule "shadowpx": a model shadow whose half-width (0.4 x the caster's
// shadow size, setReal) projects under minPixels at the near edge of its
// volume. A volume that reaches the camera plane never does.
inline bool shadowTooSmall(float size, float nearDepth, float unitPixels, float minPixels) {
    if (minPixels <= 0.0f || !(size > 0.0f) || !(nearDepth > 1.0f)) {
        return false;
    }
    return 0.4f * size * unitPixels < minPixels * nearDepth;
}

// Rule "bg" by distance (switch `bgdist`): a room shape of this radius whose
// near edge is this far from the camera is hidden under minPixels by the
// Candidate 91 measure (radius x 240 / distance); one hidden in the previous
// picture comes back only above 1.25 x minPixels. A shape that reaches the
// camera is never hidden.
constexpr float roomShapeHysteresis = 1.25f;
inline bool roomShapeSmall(float radius, float distance, float minPixels, bool wasHidden) {
    if (minPixels <= 0.0f || !(radius > 0.0f) || !(distance > 0.0f)) {
        return false;
    }
    const float limit = wasHidden ? minPixels * roomShapeHysteresis : minPixels;
    return radius * 240.0f < limit * distance;
}

// Rule "fade": 1 up to (1 - band) x limit, 0 from the limit on, and a
// smooth step between, so neither end of the ramp shows. Band 0: the step.
inline float fadeRamp(float distance, float limit, float band) {
    if (!(limit > 0.0f)) {
        return 1.0f;
    }
    if (!(distance < limit)) {
        return 0.0f;
    }
    const float start = limit * (1.0f - band);
    if (!(band > 0.0f) || distance <= start) {
        return 1.0f;
    }
    const float t = (limit - distance) / (limit - start);
    return t * t * (3.0f - 2.0f * t);
}

// Rule "farfade": the part of the clip distance an actor fades over before
// the clipper's far plane (or its own cull distance) would cut it. Half the
// actor band: the far plane is the game's own limit in most stages, so the
// actor stays whole to 85 % of it.
inline float farBand(const Config& c) { return 0.5f * c.actorFade; }

// Opacity (0 to 255) of an ordinary actor whose cull volume, of this radius
// (world units), has its near edge at this distance from the camera. Rule
// "actor" ends where the radius is actorPixels by the Candidate 91 measure
// (radius x 240 / distance), "actorfar" at its distance, "farfade" at `far`
// (the distance where the clipper cuts it; 1e9: none); 0: not drawn.
// The clipper cuts by the near edge's depth along the view, never more than
// this distance, so an actor the clipper cuts already has opacity 0 here.
inline unsigned actorOpacity(float radius, float distance, const Config& c, float far = 1.0e9f) {
    float opacity = 1.0f;
    if (c.actorPixels > 0.0f && radius > 0.0f) {
        opacity = fadeRamp(distance, c.reach * radius * 240.0f / c.actorPixels, c.actorFade);
    }
    if (c.actorFar < 1.0e9f && (radius <= actorFarRadius ||
        (c.actorFade > 0.f && radius < actorFarRadius + actorFarRadiusBand))) {
        const float t = std::max(0.f, radius - actorFarRadius) / actorFarRadiusBand;
        const float hard = fadeRamp(distance * (1.f - t * t), c.actorFar, c.actorFade);
        opacity = hard < opacity ? hard : opacity;
    }
    if (far < 1.0e9f) {
        const float clip = fadeRamp(distance, far, farBand(c));
        opacity = clip < opacity ? clip : opacity;
    }
    return unsigned(opacity * 255.0f + 0.5f);
}

// The rules an actor keeps while it is exempt from "fade" (during an event, the locked-on actor):
// only the far plane's band, because the clipper still cuts it there. Size and hard distance off.
inline Config farOnlyConfig(const Config& c) {
    Config only = c;
    only.actorPixels = 0.0f;
    only.actorFar = 1.0e9f;
    return only;
}

// A model drawn opaque in its previous picture stays opaque until its
// opacity falls under 255 - fadeHysteresis: an actor standing at the start
// of its band does not move between the opaque and the faded path (two
// places in the drawing order) from one picture to the next.
constexpr unsigned fadeHysteresis = 8;
inline unsigned fadeWithHysteresis(unsigned opacity, unsigned previous) {
    return previous >= 255 && opacity + fadeHysteresis >= 255 ? 255u : opacity;
}

// Rule "fade" in time (2026-12-05): an actor's opacity moves toward what the rules above give by
// at most fadeStepPerPicture a picture. Some things switch the rules in one picture: an event
// starting or ending (every actor is exempt while it runs), a lock-on (that actor is exempt), a
// camera cut. Before, every faded or hidden walker of Castle Town appeared at once when a talk
// began and vanished at once when it ended; now they fade over about a third of a second.
// Walking and turning change the opacity far slower than the step, so they are followed exactly.
// Keyed by the process id; an entry not used for staleFadePictures starts again from the rules'
// value (an actor coming back into view, or a new one, is drawn as the rules say at once).
constexpr unsigned fadeStepPerPicture = 24;
constexpr unsigned staleFadePictures = 30;
constexpr unsigned fadeSlots = 512;  // a power of two
struct TimedFade {
    unsigned id = 0, phase = 0;
    unsigned char shown = 255;
    bool used = false;
};
inline TimedFade timedFades[fadeSlots];
inline unsigned timedOpacity(unsigned id, unsigned target, unsigned phase, TimedFade* table = timedFades) {
    if (target > 255) target = 255;
    const unsigned home = (id * 2654435761u) >> 23;
    TimedFade* free = nullptr;
    for (unsigned i = 0; i < 8; ++i) {
        TimedFade& slot = table[(home + i) & (fadeSlots - 1)];
        if (slot.used && slot.id == id) {
            if (slot.phase != phase) {
                const unsigned age = phase - slot.phase;
                if (age > staleFadePictures) {
                    slot.shown = static_cast<unsigned char>(target);
                } else {
                    const unsigned step = fadeStepPerPicture * age;
                    const unsigned shown = slot.shown;
                    slot.shown = static_cast<unsigned char>(
                        target > shown ? (target - shown > step ? shown + step : target)
                                       : (shown - target > step ? shown - step : target));
                }
                slot.phase = phase;
            }
            return slot.shown;
        }
        if (!free && (!slot.used || phase - slot.phase > staleFadePictures)) free = &slot;
    }
    if (free) {
        *free = TimedFade{id, phase, static_cast<unsigned char>(target), true};
    }
    return target;  // a new actor, or no slot free: the rules' value, as before
}

// Rule "fade" for grass and flowers: the share of tufts kept at this
// distance, 1 up to the first step, then straight down to 0.35 at the
// second and to 0 at the third (about as many tufts as the steps keep).
inline float foliageDensity(const Config& c, float distance) {
    if (!(c.grass[2] > 0.0f) || distance <= c.grass[0]) {
        return 1.0f;
    }
    if (!(distance < c.grass[2])) {
        return 0.0f;
    }
    if (distance <= c.grass[1]) {
        const float span = c.grass[1] - c.grass[0];
        return span > 0.0f ? 1.0f - 0.65f * (distance - c.grass[0]) / span : 0.35f;
    }
    const float span = c.grass[2] - c.grass[1];
    return span > 0.0f ? 0.35f * (c.grass[2] - distance) / span : 0.0f;
}

// A tuft's place in the thinning order (0 to 65535): a multiplicative hash of
// its index, so the tufts that go first are scattered over the field.
inline bool foliageThinned(const Config& c, float distance, int index) {
    const unsigned rank = (unsigned(index) * 2654435761u) >> 16;
    return float(rank & 0xffffu) >= foliageDensity(c, distance) * 65536.0f;
}

// The old density cutoff of one tuft, inverted from the two linear spans.
inline unsigned grassOpacity(const Config& c, float distance, int index) {
    if (!(c.grass[2] > 0.0f)) return 255;
    const float rank = float((unsigned(index) * 2654435761u) >> 16) / 65536.0f;
    const float limit = rank >= 0.35f
        ? c.grass[0] + (1.0f - rank) * (c.grass[1] - c.grass[0]) / 0.65f
        : c.grass[2] - rank * (c.grass[2] - c.grass[1]) / 0.35f;
    return unsigned(255.0f * fadeRamp(distance, limit, c.actorFade) + 0.5f);
}

// The flower update uses the original density boundary to free animation slots.
inline unsigned tuftVisualOpacity(const Config& c, float distance, unsigned tuft, float clipEnd) {
    if (clipEnd >= 1.e9f || tuft == 0) return tuft;
    return std::min(tuft, unsigned(255.f * fadeRamp(distance, clipEnd, farBand(c)) + .5f));
}

// Rule "fade" for shadows: the share of a model shadow drawn as a blob (0:
// the model shadow, 1: the blob, as the step rules decide at their
// thresholds). depthPart is the original fade's fraction (0 at depth 1000,
// 1 at 2000) and threshold the fraction where "shadow" makes a blob; pixels
// the shadow's half-width on screen and minPixels "shadowpx" (0: that rule
// does not apply). The bands: 100 units of depth, and 1.25 x shadowpx down
// to shadowpx.
constexpr float shadowDepthBand = 0.1f;
constexpr float shadowPixelBand = 0.25f;
inline float shadowBlobShare(float depthPart, float threshold, float pixels, float minPixels) {
    float share = 0.0f;
    if (depthPart > threshold - shadowDepthBand) {
        share = (depthPart - (threshold - shadowDepthBand)) / shadowDepthBand;
    }
    const float top = minPixels * (1.0f + shadowPixelBand);
    if (minPixels > 0.0f && pixels > 0.0f && pixels < top) {
        const float bySize = (top - pixels) / (minPixels * shadowPixelBand);
        share = bySize > share ? bySize : share;
    }
    return share < 1.0f ? share : 1.0f;
}

// Grass and flower density in steps, by camera depth; a step at 0 is off.
inline bool foliageHidden(const Config& c, float depth, int index) {
    if (c.grass[2] > 0.0f && depth > c.grass[2]) {
        return true;
    }
    if (c.grass[1] > 0.0f && depth > c.grass[1]) {
        return (index & 3) != 0;
    }
    return c.grass[0] > 0.0f && depth > c.grass[0] && (index & 1) != 0;
}

// Grass and flowers are drawn in runs of one fade opacity. The fade is a
// ramp over the distance, so tufts in the fade band each had an opacity of
// their own and broke the run (Faron Woods, console 2026-12-01: 107 grass
// draws a picture, the CPU and the PICA past 33 ms). Their opacity is drawn
// in eight steps (at most 16 of 255 apart from the ramp) and each step's
// tufts in one run: kFoliageRunLevels[k], drawn from the most opaque down
// (d_grass.inc, d_flower.inc; tests/foliage_runs_property_test.cpp).
constexpr unsigned kFoliageRunLevelCount = 9;
constexpr unsigned kFoliageRunLevels[kFoliageRunLevelCount] = {255, 240, 208, 176, 144, 112, 80, 48, 16};
inline unsigned foliageRunLevelIndex(unsigned opacity) {
    return opacity >= 248 ? 0u : 8u - (opacity >> 5);
}
inline unsigned foliageRunLevelMask(unsigned opacity) {
    return opacity == 0 ? 0u : 1u << foliageRunLevelIndex(opacity);
}

}  // namespace dNativeLod

#if defined(DUSK_TARGET_3DS)

#include <dolphin/mtx.h>
#include <dolphin/os.h>
#include <cstdio>
#include "../../platforms/3ds/runtime/perf_features.hpp"

namespace dNativeLod {

inline const Config& config() {
    static const Config value = [] {
        Config result;
        if (FILE* file = std::fopen("sdmc:/3ds/DuskLight/draw-distance.txt", "rb")) {
            float drawFar = 0.0f, bgPixels = 0.0f, actorPixels = 0.0f;
            const int count = std::fscanf(file, "%f %f %f", &drawFar, &bgPixels, &actorPixels);
            std::fclose(file);
            if (count >= 1 && drawFar >= 1000.0f && drawFar <= 1000000.0f) {
                result.drawFar = drawFar;
            }
            if (count >= 2 && bgPixels >= 0.0f && bgPixels <= 64.0f) {
                result.bgPixels = bgPixels;
            }
            if (count >= 3 && actorPixels >= 0.0f && actorPixels <= 64.0f) {
                result.actorPixels = actorPixels;
            }
        }
        int refused = 0;
        if (FILE* file = std::fopen("sdmc:/3ds/DuskLight/lod.txt", "rb")) {
            char text[512] = {};
            (void)std::fread(text, 1, sizeof(text) - 1, file);
            std::fclose(file);
            refused = parseConfig(text, result);
        }
        OSReport("Native LOD far=%.0f bg=%.1f actor=%.1f parts=%.1f px shadow=%.0f "
                 "grass=%.0f,%.0f,%.0f skin=%s census=%s levels=%.2f shadowlevels=%.2f shadowpx=%.1f "
                 "fade=%.2f actorfar=%.0f reach=%.2f%s (SD switch lod.txt: none, alpha13, key=value)\n",
                 result.drawFar, result.bgPixels, result.actorPixels, result.partPixels,
                 result.shadowDepth, result.grass[0], result.grass[1], result.grass[2],
                 result.skin ? "on" : "off", result.census ? "on" : "off", result.levelPixels,
                 result.shadowLevelPixels, result.shadowPixels, result.actorFade,
                 result.actorFar < 1.0e9f ? result.actorFar : 0.0f, result.reach,
                 refused ? "; words refused in lod.txt" : "");
        return result;
    }();
    return value;
}

// What the rules did, counted over the pictures of one census window (game
// thread only: the draw phase and the logic ticks).
struct Census {
    unsigned pictures, eventPictures;
    unsigned shapes, groups;          // entered by the model entry helpers
    unsigned partShapes, partGroups;  // left out by the parts rule
    unsigned actors, actorGroups;     // tiny actors (actor rule), groups they did not enter
    unsigned shadowKept, shadowBlobs; // model shadows of other casters: kept, made blobs
    unsigned foliageTested, foliageHidden;
    unsigned fadingActors;            // rule "fade": actors drawn with an opacity under 255
    unsigned fadedModels, fadedShadows;
    unsigned groupsByProc[800];
    // Rule "bg": room shapes tested (not clipped), hidden by size, and of
    // those the ones the other measure (depth or distance) would show.
    unsigned bgTested, bgHidden, bgOtherMeasure;
    // Rule "farfade": actors whose opacity the far plane lowered (faded or
    // left out), and of them the ones it left out.
    unsigned farFaded, farHidden;
    // Rule "levels": indices of the entered shapes that have levels, by
    // owner (0 room, 1 ordinary actor, 2 Link or an event), and what the
    // coarsest level within 0.75, 1.5 and 3 pixels of error would save.
    unsigned levelIndices[3], levelSaved[3][3];
};
inline Census census{};

// The process whose draw method is running (f_pc_draw.cpp), or null, and
// whether it is an actor too small to enter its models (f_op_actor.cpp).
inline const void* drawOwner = nullptr;
inline short drawOwnerName = -1;
inline bool drawOwnerTiny = false;
// Rule "fade": the opacity of the actor whose draw method runs (255: drawn
// as the original, 0: tiny). Always 255 with the switch off.
inline unsigned char drawOwnerFade = 255;

// Draw phase of one picture (m_Do_ext.cpp): per-picture values, the census.
void beginDrawPhase();
// Counts draw phases: a shape packet's level is used by the painter only
// when the packet was entered in the latest one (J3DPacket.cpp).
inline unsigned drawPhase = 0;
// Screen pixels per world unit at depth 1 of this draw phase (pixelsPerUnit).
inline float unitPixels = 208.0f;

// True when a sphere (local center/radius under mtx) projects smaller than the
// pixel threshold (Candidate 91 measure: 240 x radius / depth).
inline bool tooSmall(const Mtx mtx, const Vec& center, f32 radius, f32 minPixels) {
    if (minPixels <= 0.0f) {
        return false;
    }
    const f32 scale = std::sqrt(mtx[0][0] * mtx[0][0] + mtx[1][0] * mtx[1][0] +
                                mtx[2][0] * mtx[2][0]);
    const f32 z = mtx[2][0] * center.x + mtx[2][1] * center.y + mtx[2][2] * center.z + mtx[2][3];
    const f32 r = radius * scale;
    const f32 distance = -z - r;
    if (distance <= 0.0f) {
        return false;
    }
    return r * 240.0f < minPixels * distance;
}

inline bool tooSmall(const Mtx mtx, const Vec& min, const Vec& max, f32 minPixels) {
    const Vec center = {(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f, (min.z + max.z) * 0.5f};
    const f32 dx = max.x - min.x, dy = max.y - min.y, dz = max.z - min.z;
    return tooSmall(mtx, center, 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz), minPixels);
}

// A bit of J3DShape's flags no J3D code uses (0x0001-0x0200 and the texture
// matrix load type 0xF000 are J3D's): the room shape was left out by the
// "bg" size rule in the previous picture (d_a_bg.cpp), the hysteresis state.
constexpr u32 roomShapeSmallFlag = 0x40000000;

// Distance to the nearest point of an axis-aligned room-space detail.
inline float roomDetailDistance(const Vec& eye, const Vec& lo, const Vec& hi) {
    const auto gap = [](float v, float a, float b) { return std::max(0.f, std::max(a - v, v - b)); };
    const float x = gap(eye.x, lo.x, hi.x);
    const float y = gap(eye.y, lo.y, hi.y);
    const float z = gap(eye.z, lo.z, hi.z);
    return std::sqrt(x * x + y * y + z * z);
}

// Rule "bg" for a room shape (box under the view matrix), switch `bgdist`
// (Alpha 25): the Candidate 91 size measured by the distance from the
// camera to the box's near edge, not its depth along the view, so turning
// the camera never shows or hides a shape (with the depth, a far detail
// vanished as the camera turned to face it); and hidden only below the
// threshold, shown again only above 1.25 times it, so a shape at the limit
// does not flicker as Link moves. `wasHidden`: the size rule left it out in
// the previous picture (not the clipper: a shape coming into view is judged
// as one seen before). Without the switch: tooSmall, as since Alpha 13.
inline bool roomShapeTooSmall(const Mtx mtx, const Vec& min, const Vec& max, f32 minPixels, bool wasHidden) {
    if (minPixels <= 0.0f) {
        return false;
    }
    const Vec center = {(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f, (min.z + max.z) * 0.5f};
    const f32 dx = max.x - min.x, dy = max.y - min.y, dz = max.z - min.z;
    const f32 scale = std::sqrt(mtx[0][0] * mtx[0][0] + mtx[1][0] * mtx[1][0] + mtx[2][0] * mtx[2][0]);
    const f32 r = 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz) * scale;
    const f32 x = mtx[0][0] * center.x + mtx[0][1] * center.y + mtx[0][2] * center.z + mtx[0][3];
    const f32 y = mtx[1][0] * center.x + mtx[1][1] * center.y + mtx[1][2] * center.z + mtx[1][3];
    const f32 z = mtx[2][0] * center.x + mtx[2][1] * center.y + mtx[2][2] * center.z + mtx[2][3];
    const bool distanceSmall = roomShapeSmall(r, std::sqrt(x * x + y * y + z * z) - r, minPixels, wasHidden);
    const bool depthSmall = tooSmall(mtx, center, 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz), minPixels);
    const bool byDistance = dusk::native::features::on(dusk::native::features::Id::bgDistance);
    if (config().census) {
        ++census.bgTested;
        census.bgHidden += byDistance ? distanceSmall : depthSmall;
        census.bgOtherMeasure += byDistance ? (distanceSmall && !depthSmall) : (depthSmall && !distanceSmall);
    }
    return byDistance ? distanceSmall : depthSmall;
}

// Rule "fade": the opacity of a sphere (local center/radius under mtx = view
// x model) by actorOpacity, its distance measured from the camera (the view
// space origin) to its near edge.
inline unsigned sphereOpacity(const Mtx mtx, const Vec& center, f32 radius, f32 far = 1.0e9f, bool sphereClip = true,
                              bool farOnly = false) {
    const f32 scale = std::sqrt(mtx[0][0] * mtx[0][0] + mtx[1][0] * mtx[1][0] +
                                mtx[2][0] * mtx[2][0]);
    const f32 x = mtx[0][0] * center.x + mtx[0][1] * center.y + mtx[0][2] * center.z + mtx[0][3];
    const f32 y = mtx[1][0] * center.x + mtx[1][1] * center.y + mtx[1][2] * center.z + mtx[1][3];
    const f32 z = mtx[2][0] * center.x + mtx[2][1] * center.y + mtx[2][2] * center.z + mtx[2][3];
    const f32 r = radius * scale;
    const f32 distance = std::sqrt(x * x + y * y + z * z) - r;
    // J3DUClipper transforms the center but takes the sphere radius in world units.
    const unsigned opacity = std::min(actorOpacity(r, distance, farOnly ? farOnlyConfig(config()) : config(), far),
        sphereClip && far < 1.0e9f && r > radius ? unsigned(255.f * fadeRamp(distance + r - radius,
            far, farBand(config())) + .5f) : 255u);
    if (far < 1.0e9f && config().census) {
        const unsigned without = actorOpacity(r, distance, config());
        census.farFaded += opacity < without;
        census.farHidden += opacity == 0 && without != 0;
    }
    return opacity;
}

inline unsigned sphereOpacity(const Mtx mtx, const Vec& min, const Vec& max, f32 far = 1.0e9f, bool farOnly = false) {
    const Vec center = {(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f, (min.z + max.z) * 0.5f};
    const f32 dx = max.x - min.x, dy = max.y - min.y, dz = max.z - min.z;
    return sphereOpacity(mtx, center, 0.5f * std::sqrt(dx * dx + dy * dy + dz * dz), far, false, farOnly);
}

// Grass/flower level of detail in steps (see "grass" above).
inline unsigned foliageDrawOpacity(const Mtx view, const Vec& pos, int index, bool perTuft,
                                   u8* drawOpacity = nullptr, float clipEnd = 1.e9f) {
    unsigned opacity;
    if (dusk::native::features::on(dusk::native::features::Id::fade)) {
        // Rule "fade": by the distance (turning the camera changes nothing).
        const f32 x = view[0][0] * pos.x + view[0][1] * pos.y + view[0][2] * pos.z + view[0][3];
        const f32 y = view[1][0] * pos.x + view[1][1] * pos.y + view[1][2] * pos.z + view[1][3];
        const f32 z = view[2][0] * pos.x + view[2][1] * pos.y + view[2][2] * pos.z + view[2][3];
        const float distance = std::sqrt(x * x + y * y + z * z);
        const unsigned tuft = grassOpacity(config(), distance, index);
        opacity = perTuft ? tuft : (foliageThinned(config(), distance, index) ? 0u : 255u);
        if (drawOpacity) *drawOpacity = u8(tuftVisualOpacity(config(), distance, tuft, clipEnd));
    } else {
        const f32 depth =
            -(view[2][0] * pos.x + view[2][1] * pos.y + view[2][2] * pos.z + view[2][3]);
        opacity = foliageHidden(config(), depth, index) ? 0u : 255u;
        if (drawOpacity) *drawOpacity = u8(opacity);
    }
    ++census.foliageTested;
    census.foliageHidden += opacity == 0;
    return opacity;
}

inline bool hideFoliage(const Mtx view, const Vec& pos, int index) {
    return foliageDrawOpacity(view, pos, index, false) == 0;
}

}  // namespace dNativeLod

#endif
#endif
