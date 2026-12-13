#ifndef D_NATIVE_LOGIC_H
#define D_NATIVE_LOGIC_H

// Native New 3DS: cheaper game logic and draw-phase maths with the same
// results. Every rule here gives the original values bit for bit; each one has
// a switch and a verify mode that runs the original next to it, counts the
// differences and keeps the original result.
//
//   procindex  fpcEx_SearchByID (fopAcM_SearchByID and every search of a
//              process by id) reads an id table kept by the layer queues
//              instead of walking every process of every layer. The table
//              mirrors exactly the processes the walk can reach.
//   actorindex fopAcM_SearchByID and fopAcM_SearchByName (fpcSch_JudgeByID and
//              fpcSch_JudgeForPName on the actor list, fopAcIt_Judge) read
//              tables kept where an actor enters and leaves the actor list
//              (f_op/f_op_actor_index.h): the actor with the id, the first
//              actor of the name in list order. Other judges still walk.
//   frsqrte    the GameCube estimate frsqrte (JMAFastSqrt, PSVECMag,
//              PSVECNormalize, PSVECDistance) from 32-bit integer work for
//              positive normal floats (dolphin/ppc_math.h; proven on all of
//              them).
//   fmaf       newlib's fmaf ((float)((double)a * b + c) on the 3DS) inline in
//              PSVECSquareMag and ppc_rsqrte.
//   rnd        the random generators' fmodf(x, 1) as x - trunc(x)
//              (c_math.cpp; proven on every float with |x| < 2^31).
//   math       frsqrte, fmaf and rnd together.
//   kytag12    the twilight mist (KYTAG12, up to 2000 particles per tick)
//              reads the point lights and dark-mist spheres from compact lists
//              made once per tick, and Link's wolf form and the event state
//              once per tick: nothing in its particle loop changes them.
//   split      measurement only (default 0, not changed by none/verify): the
//              profiled pictures time collision corrections (acch.s.*) and
//              the collider checks (cc.s.*) in sections one after another
//              instead of the nested per-query scopes (d_tick_profile.h), and
//              print the cost of one timer (profile.emptyPair).
//   ccpre      push colliders (cCcS::ChkCo): a cylinder/sphere pair that
//              passes the area test is tested first with the function its
//              CrossCo would reach, on the live shapes; "no cross" leaves the
//              pair out before ChkNoHitCo and the virtual dispatch
//              (c_cc_s.cpp). Same pairs, same hits, same order.
//   crrskip    dBgS_Acch::CrrPos of a still door (DOOR20) or carried object
//              (Obj_Carry): a call whose complete input (the acch, its wall
//              circles, the actor's position, old position, speed, angles) is
//              byte-identical to its last call, while no collision object its
//              queries could reach has changed (slot versions, d_bg_s.cpp),
//              gets that call's stored output (d_bg_s_acch.cpp). Default off
//              until the verify tour accepts it; 2 = make every call and
//              compare all output bytes.
//   crrall     crrskip for every other actor profile (2026-12-02): an idle
//              actor's identical CrrPos call gets its stored output under the
//              same conditions as crrskip. Each profile's first 8 stored hits
//              are made and compared before any is served, then 1 hit in 16;
//              a profile whose output ever differs is never served again
//              (d_bg_s_acch.cpp). 2 = make and compare every call.
//   envelope   skin (envelope) matrices: each joint's world x inverse-bind
//              product is made once per model and calculation instead of
//              once per envelope that uses the joint, and the inverse-bind
//              matrices are read in host order (converted once per model
//              data). Same operations on the same values: bit-identical.
//   gdwrite    display-list commands written by J3D and GD (material diffs and
//              loads, texture, light and matrix commands) as one run of bytes
//              per command with one read of the thread's current list, instead
//              of one read (a call on the ARM11) per byte. Same bytes, same
//              order; a command that does not fit takes the per-byte path.
//              No verify mode (2 = on); the host test gd_native_test compares
//              both writers on every command kind and at every list end.
//   drawcalc   Midna's demo face (FC_blend, a blend-shape mesh entered while
//              FLG0_UNK_10 is set: 13 to 17 ms a calc in the emulator during
//              the puppet-Zelda fight, 16 ms a tick on the console) is
//              calculated in her draw method just before it is entered, so
//              once per drawn picture and not on ticks that draw nothing or
//              while Midna is not drawn. Same base matrix, same weights: the
//              deform makes every covered vertex from the blend keys and the
//              animation's weights, nothing from the last calc, and nothing in
//              the logic reads the face. Verify (drawcalc=2) calculates it in
//              the execute as the original and again in the draw method, and
//              compares hashes of the vertices, normals and joint matrices.
//   anmcache   the player's and Midna's animation loads (daPy_anmHeap_c::
//              loadData) read a file of the AlAnm ARAM archive into their
//              buffer: the ARAM chunk reads and the Yaz0 decode, whose frees
//              hand the second-core worker's remaining shapes to the game
//              thread during the overlap. The bytes a read wrote and its size
//              are kept by file index and buffer size in a 1 MiB ring taken
//              once from the zelda heap (runtime/logic_anm_cache.hpp); a later
//              read of the same file into a buffer of the same size copies
//              them. The archive never changes once mounted. Verify
//              (anmcache=2) reads every file the original way and compares
//              size and bytes with what is kept.
//   anmheap    the freeAll of a player animation heap in that load
//              (daPy_anmHeap_c::setAnimeHeap from loadData) does not hand the
//              second-core worker's remaining shapes to the game thread. The
//              heap holds only the animation objects J3DAnmLoaderDataBase
//              makes there (bck, btp, btk, brk), read by the joint and material
//              calcs on the game thread; a queued shape reads register words,
//              arrays, display lists and textures, none of them in that heap.
//              The free still ends every array proof (the heap epoch), and
//              freeAll changes no heap bounds or tree link the worker's proofs
//              walk. Same shapes drawn, only by the worker. No verify mode.
//   calcwait   J3DModel::calc of a model whose vertex arrays the CPU rewrites
//              (blend shapes, CPU skinning, vertex colours) waited for the
//              second-core worker to finish the last picture's shapes
//              (syncGxOverlap(4)) on every calc. Each of those writers swaps a
//              pair of arrays and writes the one the previous calc did not, so
//              the first calc of a model after the painter started writes
//              arrays that the painted shapes do not read; only a second calc
//              of the model in the same picture comes back to them and waits.
//              Verify (calcwait=2) waits as before and checks, for every first
//              calc, that no array written is one the painted shapes read.
//   rdjoints   an ordinary Bulblin (E_RD, d_a_e_rd.cpp) on a logic tick whose
//              picture is not drawn, outside a blend and an event, makes only
//              the joints the game reads on such a tick and their parents (15
//              of 26); the others keep their last matrices, and the pose the
//              morph keeps for them is made from the recorded animation and
//              frame when a blend starts. A picture that draws the Bulblin
//              after such a calc first gets the whole calc of that tick, made
//              from the recorded animation, frame, base matrix and joint
//              callback inputs. Verify (rdjoints=2) makes the whole calc as
//              the original and compares every read joint, the kept pose and
//              the whole calc the draw would make, bit for bit.
//   crowd      verify only (crowd=2): the walkers of features::crowdJoints
//              (d/d_native_crowd.h) make their joints on every tick as the
//              original, and each shortcut the rule would take is made beside
//              it and compared: the pose kept at setAnm, the matrices a calc in
//              the draw method makes, and the eyePos estimate (its error in
//              units). crowd=0|1 leave the rule to features.txt.
//
//   jointmask  (2026-12-03, package logic) a model animated by a morph
//              (mDoExt_McaMorfSO) on a logic tick whose picture is not drawn
//              makes only the joints the game reads before the model's next
//              calc, and their parents. What is read is learned per model data
//              and calling profile: the first 8 eligible calcs are whole calcs
//              whose reads (J3DModel::getAnmMtx/setAnmMtx) are recorded; the
//              next 8 and then 1 in 16 are verify calcs (the partial calc,
//              then the whole calc that stays, compared bit for bit on the
//              joints made; a later read of a joint left out counts as a
//              mismatch); a mismatch bans the slot for the run. A served
//              partial calc keeps its inputs (animation, frame, base matrix
//              and scale): a read of a joint it left out, a draw of the model
//              (entry, viewCalc) or a blend start first makes the whole calc of
//              that tick from them, and the joints it made keep whatever the
//              game wrote to them. Only models without joint callbacks, morph
//              callbacks, CPU-written arrays or a calc callback, outside a
//              blend and an event (m_Do_ext.cpp). 2 = verify every eligible
//              calc. On by default (verify: 0 mismatches in 13 rooms).
//   restdeco   tier (a) of the far-logic rule, decorative parts (2026-12-03,
//              package logic): the mane of a shadow beast (E_S1, 22 strands
//              of 16 points, read only by its draw method) does not move on a
//              tick after a picture the beast was not drawn in; the random
//              generator and calc_mtx are left as the whole update leaves
//              them, so the game state is the same. The draw method moves a
//              rested mane with its root and starts it from rest. What a
//              player could see: the strands' swing in the first pictures after
//              the beast comes into view again. Off by default. 2 = verify:
//              the whole update runs and must leave the beast's bytes outside
//              the mane, both random generators and calc_mtx as the rest
//              would leave them.
//   tobylist   (2026-12-03, package logic) the leaf tiles of the Forest Temple
//              (OBJ_TOBY, d_a_obj_toby.cpp) search every process two or three
//              times per tile and tick (an E_HZ waiting under the tile, a
//              charged boomerang or a flying E_MK_BO, an exploding bomb). The
//              judges only read state that nothing changes while the tiles
//              run, and they can only answer for those four names: one walk
//              per execute keeps those actors in the walk's order, and each
//              search asks the judge of the list (the same first answer).
//              2 = verify: each search also walks as the original, which
//              answers.
//   searchlist (measurement 2026-12-03) the census prints the process and actor
//              judge searches with their callers, nodes walked and time.
//   nodrawtick (P63, off by default) the actors' "not drawn" condition on a
//              logic tick that enters no draw lists: after the logic-only
//              pass's camera matrices, the draw tags are walked as in
//              dScnPly_Draw and every actor gets fopAc_Draw's test without its
//              draw method (fopAc_LogicOnlyNotDrawn, f_op_actor.cpp), so each
//              tick's logic reads the condition of the tick before, as on the
//              GameCube, not of the previous picture. 2 = count only: the test
//              is made and its differences from the condition the logic reads
//              are counted ("Native logic nodrawtick"), nothing is written.
//              Not exact against today's 3DS by design: it changes the game
//              state toward the GameCube's (Tools/3ds/test_not_drawn_ticks.py).
//   culljoints (2026-12-10, off by default) jointmask on a logic tick that
//              draws, for an actor that was not drawn in the last picture
//              (fopAcCnd_NODRAW_e at its execute): the morph of its own model
//              (the one its culling box follows, fopAcM_GetMtx) makes only the
//              joints the game reads and their parents. Same learning, verify
//              and catch-up as jointmask: an entry, viewCalc or calcMaterial of
//              the model (the actor came into view, or anyone draws it), a read
//              of a joint left out, or a blend start first makes the whole calc
//              of that tick from the recorded animation, frame, base matrix and
//              scale. Only profiles reviewed for reads that bypass getAnmMtx
//              (emitters that keep a joint matrix pointer) and for joint
//              callbacks that touch only their own joint (m_Do_ext.cpp
//              cullReviewed): E_BA, E_RB, E_TT, E_HM, E_YR, E_KR. A pending
//              record older than 64 ticks is made whole before it is reused
//              when its actor still lives. 2 = verify every eligible calc.
//   rodground  (2026-12-10, off by default) the fishing line (MG_ROD,
//              line_control1 and line_control1_u) asks the ground height under
//              each of its 99 points on every tick (dBgS_GndChk from the point's
//              last position plus 50). A point whose query position is
//              byte-identical to its query of the tick before gets that
//              tick's answer while no collision object that could answer in
//              the XZ box of the stored queries has changed (slot versions,
//              d_bg_s.cpp, as crrskip). The check object is a local one whose
//              only use is the returned height. 2 = verify: every query is made
//              and a stored answer that would have been served is compared.
//   farrest    (2026-12-10, off by default; NOT exact) far-logic tier for
//              reviewed profiles beyond features::farLogic's fish: the actor
//              skips its execute like an original NOEXEC actor while it was
//              not drawn (f_op_actor.cpp fopAc_farLogicRests). E_SG (skullfish,
//              d_a_e_sg.cpp daE_SG_FarRest): idle wandering (ACT_MOVE, mode
//              idle or active), no event, the player more than 3000 units away
//              in XZ, no wooden box (OBJ_KBOX) in the room and no fishing hook
//              in the water it would swim to. What a player could notice: a
//              fish out of view keeps its place and swim phase instead of
//              wandering, and when it comes into view it swims on from there;
//              it draws no random numbers meanwhile, so the global random
//              sequence differs for every later caller; it has no collider
//              while it rests. 2 = count only: the rule is asked and counts the
//              fish that would rest, and nothing rests.
//   pcensus    measurement only (default 0): the per-profile census (execute
//              and joint calc time of every process profile, drawn and undrawn
//              ticks apart) and the section timers (particles, collider and
//              background moves, judge searches, audio) time every picture;
//              with 0 they time the profiled pictures only (one in 30 and the
//              test's profile phase).
//
// sdmc:/3ds/DuskLight/logic.txt, read once at the first use: words separated
// by spaces or lines. "none" turns every rule off (Alpha 14), "verify" turns
// every rule on in verify mode; then "key=value" for one rule:
// procindex actorindex envelope frsqrte fmaf rnd math kytag12 ccpre crrskip crrall gdwrite drawcalc anmcache
// anmheap calcwait rdjoints jointmask culljoints restdeco tobylist nodrawtick rodground farrest, each =0|1|2
// (0 off: the original code path; 1 on; 2 verify). Every rule's state
// before logic.txt is read (boot, first actors) is off., census=0|1 (one
// log line every 300 drawn pictures, "Native logic ..."), pcensus=0|1.

#include <cstring>

namespace dNativeLogic {

enum Mode { Off = 0, On = 1, Verify = 2 };

struct Config {
    unsigned char procIndex = On;
    unsigned char actorIndex = On;
    unsigned char envelope = On;
    unsigned char frsqrte = On;
    unsigned char fmaf = On;
    unsigned char rnd = On;
    unsigned char kytag12 = On;
    unsigned char ccPre = On;
    // On since the lead's acceptance (2026-11-19): 30-zone verify tour, seed 54737253,
    // 259,763 skipped calls compared with the original CrrPos, 0 mismatches.
    unsigned char crrSkip = On;
    unsigned char crrAll = On;
    unsigned char gdWrite = On;
    unsigned char drawCalc = On;
    unsigned char anmCache = On;
    unsigned char anmHeap = On;
    unsigned char calcWait = On;
    unsigned char rdJoints = On;
    unsigned char crowdVerify = Off;
    bool census = true;
    bool split = false;
    bool tlsCache = false;
    // Package logic (2026-12-03). jointmask On: verify tours of 13 rooms with
    // enemies and NPCs (Forest Temple, Hyrule Field room 5), 0 mismatches;
    // restdeco Off: it changes the picture (see its line above).
    unsigned char jointMask = On;
    unsigned char restDeco = Off;
    bool profileCensus = false;
    // On: exact by construction; verify tour of the 13 Forest Temple rooms,
    // 7 with OBJ_TOBY: 574,946 searches compared, 0 mismatches.
    unsigned char tobyList = On;
    // P63: off until the console's same-run A/B (ab=logic:nodrawtick).
    unsigned char noDrawTick = Off;
    // 2026-12-10: off until a verify tour (culljoints=2) shows 0 mismatches.
    unsigned char cullJoints = Off;
    unsigned char rodGround = Off;
    // Not exact (see farrest above): off; 2 counts only.
    unsigned char farRest = Off;
};

inline int parseConfig(const char* text, Config& c) {
    int refused = 0;
    char word[64];
    const char* at = text;
    while (*at != '\0') {
        while (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n' || *at == ';') {
            ++at;
        }
        unsigned n = 0;
        while (at[n] != '\0' && at[n] != ' ' && at[n] != '\t' && at[n] != '\r' && at[n] != '\n' &&
               at[n] != ';') {
            ++n;
        }
        if (n == 0) {
            break;
        }
        const unsigned kept = n < sizeof(word) - 1 ? n : unsigned(sizeof(word) - 1);
        std::memcpy(word, at, kept);
        word[kept] = '\0';
        at += n;
        if (!std::strcmp(word, "none") || !std::strcmp(word, "off")) {
            c.procIndex = c.actorIndex = c.envelope = c.frsqrte = c.fmaf = c.rnd = c.kytag12 = c.ccPre =
                c.crrSkip = c.crrAll = c.gdWrite = c.drawCalc = c.anmCache = c.anmHeap = c.calcWait = c.rdJoints = c.crowdVerify = Off;
            c.tlsCache = false;
            c.jointMask = c.restDeco = c.tobyList = Off;
            c.cullJoints = c.rodGround = c.farRest = Off;
            c.noDrawTick = Off;
            continue;
        }
        if (!std::strcmp(word, "verify")) {
            c.procIndex = c.actorIndex = c.envelope = c.frsqrte = c.fmaf = c.rnd = c.kytag12 = c.ccPre =
                c.crrSkip = c.crrAll = c.gdWrite = c.drawCalc = c.anmCache = c.anmHeap = c.calcWait = c.rdJoints = c.crowdVerify = Verify;
            c.jointMask = c.tobyList = c.restDeco = Verify;
            c.noDrawTick = Verify;
            c.cullJoints = Verify;
            c.rodGround = Verify;
            c.farRest = Verify;
            continue;
        }
        const char* eq = std::strchr(word, '=');
        if (eq == nullptr || eq[1] < '0' || eq[1] > '2' || eq[2] != '\0') {
            refused++;
            continue;
        }
        const unsigned char value = (unsigned char)(eq[1] - '0');
        const unsigned keyLength = unsigned(eq - word);
        if (keyLength == 9 && !std::memcmp(word, "procindex", 9)) {
            c.procIndex = value;
        } else if (keyLength == 10 && !std::memcmp(word, "actorindex", 10)) {
            c.actorIndex = value;
        } else if (keyLength == 8 && !std::memcmp(word, "envelope", 8)) {
            c.envelope = value;
        } else if (keyLength == 4 && !std::memcmp(word, "math", 4)) {
            c.frsqrte = c.fmaf = c.rnd = value;
        } else if (keyLength == 7 && !std::memcmp(word, "frsqrte", 7)) {
            c.frsqrte = value;
        } else if (keyLength == 4 && !std::memcmp(word, "fmaf", 4)) {
            c.fmaf = value;
        } else if (keyLength == 3 && !std::memcmp(word, "rnd", 3)) {
            c.rnd = value;
        } else if (keyLength == 7 && !std::memcmp(word, "kytag12", 7)) {
            c.kytag12 = value;
        } else if (keyLength == 5 && !std::memcmp(word, "ccpre", 5)) {
            c.ccPre = value;
        } else if (keyLength == 7 && !std::memcmp(word, "crrskip", 7)) {
            c.crrSkip = value;
        } else if (keyLength == 6 && !std::memcmp(word, "crrall", 6)) {
            c.crrAll = value;
        } else if (keyLength == 7 && !std::memcmp(word, "gdwrite", 7)) {
            c.gdWrite = value;
        } else if (keyLength == 8 && !std::memcmp(word, "drawcalc", 8)) {
            c.drawCalc = value;
        } else if (keyLength == 8 && !std::memcmp(word, "anmcache", 8)) {
            c.anmCache = value;
        } else if (keyLength == 7 && !std::memcmp(word, "anmheap", 7)) {
            c.anmHeap = value;
        } else if (keyLength == 8 && !std::memcmp(word, "rdjoints", 8)) {
            c.rdJoints = value;
        } else if (keyLength == 8 && !std::memcmp(word, "calcwait", 8)) {
            c.calcWait = value;
        } else if (keyLength == 5 && !std::memcmp(word, "crowd", 5)) {
            c.crowdVerify = value == Verify ? Verify : Off;
        } else if (keyLength == 6 && !std::memcmp(word, "census", 6) && value <= 1) {
            c.census = value != 0;
        } else if (keyLength == 5 && !std::memcmp(word, "split", 5) && value <= 1) {
            c.split = value != 0;
        } else if (keyLength == 8 && !std::memcmp(word, "tlscache", 8) && value <= 1) {
            c.tlsCache = value != 0;
        } else if (keyLength == 9 && !std::memcmp(word, "jointmask", 9)) {
            c.jointMask = value;
        } else if (keyLength == 8 && !std::memcmp(word, "restdeco", 8)) {
            c.restDeco = value;
        } else if (keyLength == 7 && !std::memcmp(word, "pcensus", 7) && value <= 1) {
            c.profileCensus = value != 0;
        } else if (keyLength == 8 && !std::memcmp(word, "tobylist", 8)) {
            c.tobyList = value;
        } else if (keyLength == 10 && !std::memcmp(word, "nodrawtick", 10)) {
            c.noDrawTick = value;
        } else if (keyLength == 10 && !std::memcmp(word, "culljoints", 10)) {
            c.cullJoints = value;
        } else if (keyLength == 9 && !std::memcmp(word, "rodground", 9)) {
            c.rodGround = value;
        } else if (keyLength == 7 && !std::memcmp(word, "farrest", 7)) {
            c.farRest = value;
        } else {
            refused++;
        }
    }
    return refused;
}

// Read on the first call (game thread). No thread-safe static guard: the
// first call happens during boot, on the game thread, before any other
// thread runs game logic.
const Config& config();

// Counters of one census window (game thread only).
struct Census {
    unsigned ticks;
    unsigned searchById, searchByIdIndexed, searchByIdMissing;
    unsigned searchByJudge, actorListJudge, createListJudge;
    unsigned nodesVisited;
    unsigned verifyChecks, verifyMismatches;
    unsigned actorById, actorByIdIndexed, actorByName, actorByNameIndexed;
    unsigned actorNodesById, actorNodesByName, actorNodesOther, actorOther;
    unsigned actorVerifyChecks, actorVerifyMismatches;
    unsigned rndCalls;
    unsigned kclCalls[6], kclPrisms[6], kclTriPnt;  // line gnd wallSort wall roof spl
    unsigned ccCoPairs, ccCoArea, ccCoShape, ccAtTgPairs, ccAtTgArea, ccAtTgShape;
    unsigned j3dJoints;
    unsigned ccCoHits, ccPreSkipped, ccPreChecks, ccPreMismatches;
    unsigned bgScanned[5], bgWalks[5];
    unsigned bgChanges;
    unsigned crrEligible, crrHits, crrSkipped, crrChecks, crrMismatches;  // line gnd wall roof spl: slots visited, walks
    unsigned kytagTicks, kytagParticles, kytagChecks, kytagMismatches;
    unsigned envelopeModels, envelopeEntries, envelopeProducts;
    unsigned envelopeChecks, envelopeMismatches;
    // features::farLogic: actors of a reviewed profile asked while culled, and
    // those that rested (f_op_actor.cpp).
    unsigned farCandidates, farRested;
    // features::crowdJoints (d/d_native_crowd.h): walker calcs made in the
    // execute, left to wait, made in the draw method, and poses kept at setAnm.
    unsigned crowdMade, crowdRested, crowdMadeInDraw, crowdPosesKept;
    // Its verify mode (logic.txt crowd=2): poses and draw-time matrices
    // compared, those that differed, eyePos estimates and their error.
    unsigned crowdChecks, crowdMismatches, crowdEyeChecks;
    // drawcalc: face calcs left out of the execute, made in the draw method,
    // and in verify mode the comparisons and those that differed.
    unsigned faceDeferred, faceMadeInDraw, faceChecks, faceMismatches;
    float crowdEyeErrorSum, crowdEyeErrorMax;
    // anmcache: loads answered from the ring, read the original way, kept,
    // and in verify mode the comparisons and those that differed.
    unsigned anmHits, anmReads, anmChecks, anmMismatches;
    // calcwait: calcs of models with CPU-written arrays, first after the
    // painter (no wait) and later ones (wait as before); verify checks.
    unsigned calcFirst, calcAgain, calcChecks, calcMismatches;
    // rdjoints: partial calcs, whole calcs on undrawn ticks, poses kept at a
    // blend start, whole calcs owed to a draw, and the verify checks.
    unsigned rdPartial, rdWhole, rdPoseKept, rdCatchUp;
    unsigned rdChecks, rdMismatches, rdPoseChecks, rdPoseMismatches, rdCatchChecks, rdCatchMismatches;
    // jointmask: morph calcs on undrawn ticks asked, refused by reason
    // (rule off, blend or no animation, callbacks or CPU arrays, joints over 64
    // or no slot, event, banned or no gain), learning calcs, partial calcs
    // served, verify calcs, joints made and left out by the partial calcs,
    // whole calcs owed (read of a joint left out, draw, blend start), records
    // lost, and the verify counts.
    unsigned jmAsked, jmOff, jmBlend, jmShape, jmSize, jmEvent, jmBanned, jmLearn, jmServed, jmVerify;
    unsigned jmJointsMade, jmJointsLeft, jmLateRead, jmCatchDraw, jmPoseKept, jmLost;
    unsigned jmChecks, jmMismatches, jmReadMismatches, jmCatchChecks, jmCatchMismatches;
    // restdeco: mane updates of shadow beasts not drawn, and rested; verify
    // checks and mismatches (restdeco=2).
    unsigned decoCandidates, decoRested, decoChecks, decoMismatches;
    // Timed pictures (pcensus or profiled) in this census window.
    unsigned timedPictures;
    // tobylist: lists made, searches served from them (and walked as the
    // original because the list was full), verify checks and mismatches.
    unsigned tobyLists, tobyServed, tobyFull, tobyChecks, tobyMismatches;
    // nodrawtick (P63): passes on undrawn ticks, actors tested, the condition
    // set or cleared by the test (in mode 2: that would be), one-tick
    // statuses cleared.
    unsigned noDrawPasses, noDrawActors, noDrawSet, noDrawCleared, noDrawStatus;
    // culljoints: morph calcs of reviewed actors not drawn in the last picture
    // on drawing ticks (also counted in jm*): asked, served partial, learning,
    // verify calcs, whole calcs owed to a draw or a read of a joint left out,
    // and old records made whole before reuse.
    unsigned cjAsked, cjServed, cjLearn, cjVerify, cjCatchDraw, cjCatchRead, cjOld;
    // rodground: ground queries of the fishing line asked, answered from the
    // tick before, line passes whose kept answers the world change dropped,
    // verify checks and mismatches.
    unsigned rodPoints, rodServed, rodWorld, rodChecks, rodMismatches;
    // farrest: executes of reviewed profiles asked while not drawn, those the
    // rule allows to rest, and those that rested (farrest=1).
    unsigned farRestAsked, farRestWould, farRestRested;
};
extern Census census;

// Actor-list walks by any other judge, by judge function (census line); the
// time is 0 on pictures that are not timed.
void countOtherJudge(void* judge, unsigned nodes, unsigned long long ticks = 0);

// A census line of any length: OSReport keeps 255 bytes of a line
// (platforms/3ds/runtime/bootstrap.cpp), so a long line goes out in pieces cut
// at spaces, the later ones headed "Native logic (cont.):".
void reportLine(const char* text);

// Measurement aid (census=1): logic time of a tagged piece of code by (tag,
// id), summed over the census window; the largest print with the census
// ("Native logic hot"). Tags are string literals. The clock is the system
// tick (game thread).
unsigned long long hotClock();
void noteHot(const char* tag, int id, unsigned long long ticks);

// Called once per drawn picture from the process manager; prints the census
// every 300 drawn pictures when census=1.
void endPicture();

// Package logic (2026-12-03): timing of the logic by section and by process
// profile, on the timed pictures (pcensus=1: every picture; else the profiled
// ones). Game thread only.
enum Section {
    secParticle3D,  // dPa_control_c::calc3D in the play scene's draw logic
    secParticle2D,  // dPa_control_c::calc2D
    secBgMove,      // dBgS::Move (moving backgrounds)
    secCcMove,      // dCcS::Move (the collider pass)
    secAudio,       // mDoAud_Execute (the game side of the sound)
    secAudioLock,   // time the game thread waited for the audio lock in it
    secProcSearch,  // fpcEx_Search (every process, by a judge function)
    secActorSearch, // fopAcIt_Judge by a judge other than id and name
    secCalc,        // J3DModel::calc and partial calcs
    secCount
};
extern bool g_timing;     // this picture is timed
extern bool g_tickDraws;  // the logic tick running enters the draw lists
// The process whose execute runs (fpcEx_Execute; NULL outside).
extern void* g_execProcess;
struct SectionTimes {
    unsigned long long ticks[2][secCount];
    unsigned calls[2][secCount];
    unsigned timedTicks[2];
};
extern SectionTimes sections;
unsigned long long hotClock();
struct SectionScope {
    int section;
    unsigned long long start;
    explicit SectionScope(int s) : section(g_timing ? s : -1), start(0) {
        if (section >= 0) start = hotClock();
    }
    ~SectionScope() {
        if (section >= 0) {
            sections.ticks[g_tickDraws][section] += hotClock() - start;
            sections.calls[g_tickDraws][section]++;
        }
    }
};
// Start of a logic tick's execute phase (f_pc_manager.cpp).
void beginTick(bool draws, bool profiled);
// A timed process execute (fpcEx_Execute) and a timed joint calc.
int timedExecute(void* process);
void noteCalc(unsigned long long ticks);
// An actor executed while it was not drawn (culled), by profile.
void noteCulledExecute(int prof, unsigned long long ticks);
// Judge searches by judge function: calls, nodes walked, time (timed only).
void countProcessJudge(void* judge, void* caller, unsigned nodes, unsigned long long ticks);
// The automatic test's in-run A/B (dev_console.cpp ab=logic:NAME): the rule
// NAME of logic.txt (a key of parseConfig; math names three) set to its
// value at the session's start (flipped false) or the opposite (true: on or
// verify becomes off, off becomes on). Game thread, between two pictures.
// False for a name that is no rule.
bool switchRule(const char* name, bool flipped);

}  // namespace dNativeLogic

#endif /* D_NATIVE_LOGIC_H */
