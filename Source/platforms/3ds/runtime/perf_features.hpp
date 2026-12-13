#pragma once
// Switches of the performance improvements added from Alpha 21 on.
//
// Every improvement that changes what is drawn or computed asks `on(Id)` at
// the moment it decides (never once at load), so that it can be turned off
// and on between two pictures: the automatic test measures the same spot of a
// zone with the improvements, as a reference without them, and without one of
// them alone (measured_dump.hpp: what that one is worth in that zone), and
// sdmc:/3ds/DuskLight/features.txt selects them for a session ("none", "all",
// or words like "lod=0 mips=1"; read once at boot).
//
// Rules for a new improvement:
// - add its Id and name here, default on only once its pictures were compared
//   with the reference in several zones;
// - with the switch off the code must take exactly the path it took before
//   the improvement existed;
// - the switch changes only at a picture boundary, on the game thread, with
//   the second-core worker idle: a reader on either thread sees one value for
//   a whole picture, and anything cached under one value (a record, a list, a
//   sampler) must be keyed by what it was built from, not assumed.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace dusk::native::features {
enum class Id : unsigned {
    modelLod,       // far models drawn with the converter's reduced index lists
    shadowLod,      // model shadows by size on screen, with the reduced lists
    skinPalette,    // fewer draw groups for skinned models
    vertexVariants, // vertex program that runs only what the material needs
    worldMips,      // mip levels for minified world textures authored without them or with a short chain
    farLogic,       // cheaper logic for actors far away and out of view
    packetPaint,    // cheaper painting of a material packet on the game thread
    litAlpha,       // a lit alpha read alone (Midna's shadow form) lit by the vertex program
    worldCull,      // smaller off-screen blocks in a resident list's original order
    crrStore,       // the collision-correction store (logic.txt crrskip) with Epona in play and for villagers
    fade,           // actors fade by distance and size instead of appearing and vanishing in one picture
    paintMemo,      // painting work kept between pictures while its inputs are byte for byte the same
    screenJobs,     // retained 2D screens recorded by the thread that draws, without a sync with the worker
    screenKeep,     // retained 2D screens kept across texture and pool events that do not touch what they read
    crowdJoints,    // Castle Town's walkers make their joints only for a picture that draws them
    farFade,        // actors fade before the clipper's far plane or their own cull distance instead of being cut there
    bgDistance,     // room shapes left out by size are measured by distance, with hysteresis
    mipSharp,       // generated texture levels read half a level sharper again (lettering stays readable)
    roomFoliage,    // compact proven visible runs of alpha-tested room geometry
    directCapture,  // sample the scene capture render target without a return copy
    affineShadeMips, // mip filtering of affine shade images on opaque world models
    secondPainter,  // the painter's GX calls made by a thread on core 3 while the game thread goes on
    paintCalls,     // the GX calls of a J3D packet's paint cheaper on the game thread, with the same results
    compactRecords, // a queued shape's records leave out the TLUT words and binding slots that did not change
    packetJoin,     // consecutive packets of one model whose materials draw the same are painted as one (zelda.lod format 2)
    liveColours,    // J2D material memo keyed without the material's colours, which are issued live
    screenSettle,   // a retained screen's child that stopped changing is replayed after 40 quiet pictures at most
    pictureTape,    // a J2DPicture drawn directly is retained like a screen, keyed on its inputs and the register bank
    packetTape,     // a J3D material packet painted from what was kept of it: one record instead of its lists and register words
    retainedShapes, // retain rigid GX translation and the guarded indexed-draw packet
    keptWork,       // batched shadow receiver vertices and HUD recording reference scan
    ordon,          // spring terrain minification and village material reuse
    replayLighting, // reuse the combiner read mask and unchanged projection and light rows
    targetState,    // preserve shader, uniform and geometry tracking on a framebuffer-only bind
    recordProbe,    // wider native record search without growing the record cache
    hudChange,      // the HUD pass recorded when what it draws from changed (hud_tape.hpp), not every N pictures
    glowLineEnd,    // the last letter of a text glow run drawn standalone (d_msg_scrn_talk.cpp, d_msg_scrn_item.cpp)
    count
};
using Mask = std::uint64_t;
inline constexpr const char* names[unsigned(Id::count)]{"lod","shadow","skin","vertex","mips","logic","paint","litalpha","cull","crrstore","fade","memo",
                                                        "screen","keep","crowd","farfade","bgdist","mipsharp","foliage","directcopy","shademips",
                                                        "paint2","calls","records","join","matcolor","settle","pictape","tape","blocks","kept","ordon",
                                                        "lightonce","statekeep","recordprobe","hudchange","glowend"};
// One distinct, non-empty name per Id: a missing name would leave a null
// that maskOf() and parse() pass to strcmp.
inline constexpr bool namesComplete=[]{
    for(unsigned a=0;a<unsigned(Id::count);++a){
        if(!names[a]||!names[a][0])return false;
        for(unsigned b=0;b<a;++b){
            const char* x=names[a];const char* y=names[b];
            while(*x&&*x==*y){++x;++y;}
            if(*x==*y)return false;
        }
    }
    return true;
}();
static_assert(namesComplete,"perf_features.hpp: every feature Id needs its own name");
// The session's choice (features.txt) and the overrides: the two a
// measurement holds for its pictures (every improvement off, or the ones of a
// mask only), and the one of the bottom-screen button (STATS page), which
// stays until it is touched again: with an emulator save state it gives the
// same game frame with and without the improvements, pixel for pixel.
// On since Alpha 21, each after its pictures were compared with the reference
// in the built-in emulator (the game's own capture of one picture number from
// a save state, with and without; Build/alpha21/gate and the agents' evidence
// folders):
// - modelLod, shadowLod: 0 to 171 of 96,000 pixels in three places, indices at
//   or under the reference in the ten slow zones measured; they do nothing
//   without sdmc:/3ds/DuskLight/zelda.lod;
// - skinPalette: exact for unweighted bones, a normal within 4 degrees of
//   J3D's for weighted ones (at most 19 pixels by 4 levels in three places);
// - vertexVariants, packetPaint: the same picture byte for byte;
// - farLogic: fish out of view and over 3000 units away rest.
// - litAlpha (Alpha 22): draws whose combiner reads the lit alpha and no lit
//   RGB took the CPU vertex route (rigid plan reject 4); the vertex program
//   now lights the alpha. The same light loop and clamp on the same values.
// - worldMips (on since Alpha 23; built in Alpha 21 and left off because the
//   picture changes where it can be seen: 30 to 39 % of the pixels, 1.3 to
//   2.3 % by more than 16 levels, the lettering of the Hidden Village sign
//   goes soft). The owner's Alpha 22 console dumps measured what its absence
//   costs: with one draw per command list, the same terrain material took
//   0.4 ms per screen of area under the camera and 4.3 to 5.9 ms far away,
//   and the terrain's fill 14 to 25 ms of the 45 to 66 ms the PICA needed for
//   a picture of the spring path (13 to 20 FPS). He accepted the softer far
//   textures for that. Since Alpha 23 it also continues the chains the game
//   authored short. `mips=0` in features.txt turns it off for a session.
//   In ordinary play it applies in F_SP103 and F_SP104 only (`staged`
//   below); `mips=1` or the automatic test apply it in every stage.
// - worldCull (Alpha 23): the off-screen cull of resident lists refines a
//   64-triangle block that crosses the view into boxes of eight triangles,
//   in the list's original order (at most eight runs a draw). The same
//   picture pixel for pixel in eight emulator comparisons (spring path,
//   village, Faron Woods, Sacred Grove, ranch, Link's house, a camera turn).
//   It removes 10 to 45 % of the triangles fully outside the view that were
//   still submitted (0.7 to 1.7 ms of vertex work per picture by the
//   console's 0.155 us per index, estimated) for 7 to 43 more draw commands
//   and 0.1 to 0.5 ms on the drawing thread. What is left of that on a
//   console is the `-cull` row of a dump's comparison: it is on so that the
//   row exists.
// - crrStore (Alpha 23): the collision corrections of still pumpkins, items
//   and Ordon's villagers come from the store with Epona in the village too
//   (d_bg_s_acch.cpp). The same outputs byte for byte: 174,549 checks in
//   verify mode (logic.txt crrskip=2), 0 mismatches, two walks through the
//   village; emulator update -0.40 ms per logic tick there.
// - fade (Alpha 24): an ordinary actor near the distance where the rules of
//   d_native_lod.h stop drawing it ("actor" by size, "actorfar" by distance)
//   is drawn with an opacity that follows its distance, and so is its
//   shadow, instead of appearing and vanishing in one picture (the owner's
//   stones of F_SP104). With it off none of that path runs and the "actor"
//   rule is the step of Alpha 13. Evidence: Build/alpha24/ws-fade/evidence.
// - paintMemo (Alpha 24): game-thread painting work kept while what it was
//   made from is the same byte for byte: J3D vertex setup lists by their
//   address (gx_commands.cpp runSetupList), each light's 0x48 bytes by its
//   info (J3DTevs.cpp), a skin palette entry's normal matrix within its run
//   (J3DNativeSkinPalette.h), and the array-liveness proofs of the thread
//   that paints in 1,024 slots instead of 64 (game_startup.cpp
//   liveGameArray). Exact: the verify mode (compiled-lists.txt `v`) does
//   the work the old way beside each shortcut and compares; 0 differences
//   in six emulator runs (the village standing and turning the camera, its
//   room 1, the spring path, Faron Woods, Hyrule Field, Castle Town), the
//   same captures pixel for pixel on and off, and a host test
//   (gx_commands_test.cpp setupMemoTests). Village, emulator: 1.2 to 1.9 ms
//   less per picture on the game thread.
// - screenJobs (Alpha 25, text agent): with the painter's draws queued for
//   the second-core worker, a retained 2D screen (runtime/screen_tape.hpp)
//   that had to be recorded synced first, and the game thread drew every
//   shape still queued in the worker's place. On the owner's Alpha 24
//   console run that sync site (queuedBegin) cost 5.9 ms a picture over the
//   whole of zone 104 (F_SP117 room 1, a dialogue on screen: 13.7 ms of
//   `j2d.screenTape` in the measured pictures), 4.3 in zone 092 and 1.2 on
//   average in the 24 rooms. With it on, the two ends of a recording are
//   jobs of the queue and the thread that draws keeps the words; screens
//   whose measure reads an image the game rewrites keep the sync. Evidence:
//   Build/alpha25/ws-text/evidence (same-picture captures on and off, the
//   verify mode screen-tape.txt `v`).
// - screenKeep (Alpha 25, text agent): a kept screen recording was dropped by
//   any texture eviction, spare release or move to VRAM anywhere, and by any
//   restart of the resident index pool or the compact vertex cache, and a
//   queued replay refused for it left that screen out of its picture and
//   dropped every recording (Alpha 24 console session: 5,551 drops for
//   14,652 recordings, 1,784 refused replays). With it on a recording notes
//   what its words read (runtime/screen_tape_scan.hpp, host test
//   test_screen_tape_scan.py) and is dropped only when one of its own images
//   left its storage or a buffer it reads is outside the retained screens'
//   geometry buffer; frame begins carry the others over. Alpha 26 (text):
//   with it on, the texture storages of the recordings a queued replay of
//   the picture may read, and of the HUD tape, are pinned in the texture
//   cache (gx_texture_pica.hpp gxTexturePinStorage), and a recording whose
//   image the game releases is dropped before the game thread decides on it:
//   a queued replay is no longer refused for an image (story step 018 and
//   zone 092 in the emulator: one HUD replay each, Alpha 26 phase 2).
// - liveColours (Alpha 26, text agent): the J2D material memo keyed a
//   material on all its bytes, so one whose colours animate (a pane fading,
//   a pulsing marker, a message window opening) missed in every picture and
//   ran its 40 to 80 setters through the stream, and so did the material
//   drawn after it (the colours it left in the bank were part of that one's
//   key). Its colours are now left out of the key and of the recording and
//   issued live after the replay, to registers no other material setter
//   touches (J2DMaterial.cpp). Exact: material-memo.txt `v` replays every
//   call against the setters, 0 mismatches. Emulator, story step 018 (the
//   spirit's message): memo misses 4,552 -> 223 and calls left to the
//   setters as volatile 2,989 -> 0 over the step.
// - screenSettle (Alpha 26, text agent): a child of a split retained screen
//   joins a recorded run again after at most 40 unchanged draws instead of
//   up to 255 (J2DScreen.cpp nativeSettled). A message that had been typed
//   for a while stayed drawn pane by pane for seconds after its last letter,
//   and so did the HUD after it faded in or back. Only which draws are
//   recorded changes; the pictures are the recordings' or the panes' own.
//   Emulator, story step 018: the message's text 4.81 -> 3.66 ms a draw.
// - pictureTape (Alpha 26, text agent): a J2DPicture drawn directly
//   (J2DPicture::draw with a position and a size: the HUD's item counts and
//   other direct quads) set its whole GX state and sent its quad through the
//   GX layer in every picture (about 0.1 ms each in the emulator). It is a
//   retained owner like a screen, keyed on its arguments, the picture, its
//   textures and the register bank before the draw (J2DScreen.cpp
//   j2dNativePictureTapeBegin), so a replay starts from the bank its
//   recording started from. Off: with it on, the screen-tape verify mode in
//   zone 092 reports a retained screen drawn after such a replay whose
//   recording differs in its alpha test word (GPU register 0x103) under an
//   equal fingerprint, which it does not report with it off (two runs each):
//   the screen's words depend on draw state outside the register bank that a
//   replayed picture leaves differently. Not proven exact, so not on.
// - crowdJoints (Alpha 25, agent logic): the walkers of Castle Town
//   (NPC_PASSER, NPC_PASSER2) make their joint matrices in their draw method,
//   so only for a picture that draws them, instead of on every logic tick
//   (d/d_native_crowd.h). Console, Alpha 24 tour: 74 walkers in the square
//   cost 10.7 ms per logic tick, j3d.calc 60 % of it; about 15 are drawn.
//   A drawn walker is made from the same base matrix and frame as before;
//   never during a blend, and a blend that starts after resting starts from
//   the pose the missed calc would have kept. What differs: eyePos (the
//   walker's voice position) holds the head's offset from the last calc
//   while it rests (emulator: 2.6 to 3.0 units on average, 12.7 at most).
//   Verify mode (logic.txt crowd=2), emulator, the square standing, as the
//   wolf and the test's Castle Town steps: 58,000 checks of the pose kept at
//   setAnm and of the matrices made in the draw method against the
//   original's, 0 mismatches. Emulator, the square at two ticks a picture:
//   update 10.17 -> 5.21 ms per tick, picture 47.6 -> 38.2 ms.
//   Evidence: Build/alpha25/ws-logic/evidence.
// - farFade (Alpha 25, agent world): the clipper's far plane (the stage's
//   own cull distance, at most the 6,000 units of d_native_lod.h "far")
//   and an actor's own cull distance factor (fopAcM_setCullSizeFar) cut an
//   actor in one picture, by the depth of its near edge along the view, so
//   turning the camera moved the cut too. Actors bigger than the "actorfar"
//   radius (scenery that is an actor) and every actor of a stage whose cull
//   distance is under 3,500 were cut that way. They now fade over the last
//   15 % of that distance measured from the camera (d_native_lod.h
//   actorOpacity), as the fade of Alpha 24; the clip itself is unchanged.
//   Evidence: Build/alpha25/ws-world/evidence.
// - bgDistance (Alpha 25, agent world): the "bg" rule of d_native_lod.h
//   (room shapes whose box projects under 6 pixels are not drawn) measured
//   the box by its depth along the view: a far detail at the side of the
//   picture was drawn and vanished when the camera turned to face it, and a
//   shape at the limit could change from one picture to the next as Link
//   walked. Now by the distance to the box's near edge, with hysteresis
//   (hidden under the limit, back above 1.25 times it).
//   Evidence: Build/alpha25/ws-world/evidence.
// - mipSharp (Alpha 25, agent world): the levels worldMips makes for images
//   the game authored with one level are read one level sharper than the
//   GPU's own choice instead of half a level (bias -1.0 instead of -0.5,
//   gx_texture_pica.cpp; texture-levels-bias.txt still moves both). At -0.5
//   the carved lettering of the Hidden Village sign was gone (plain wood);
//   at -1.0 it reads, and the picture is nearer the original: 30.7 % of the
//   pixels differ from the reference instead of 37.2 %, 1.67 % by more than
//   16 levels instead of 2.15 % (emulator, same game frame,
//   Build/alpha25/ws-world/evidence/ab/hidden-village*). It costs part of
//   the fill that worldMips saves where far surfaces are read minified (up
//   to about twice the texel footprint of -0.5 there; not measured on a
//   console: the test's `-mipsharp` row says what it costs). Off: Alpha 24.
// - roomFoliage (Alpha 25, agent gpu): the spring's two manual console draws with
//   51,657 and 46,833 alpha-tested room indices still submit up to 5,184
//   indices in off-screen eight-triangle blocks. Copy surviving runs in
//   their original order only when the clip test saves enough work. In
//   Azahar the spring's BG submits 86,438 -> 83,150 indices, or
//   90,170 -> 84,266 when fine cull is off on both sides.
// - directCapture (Alpha 25, agent gpu): the 256x512 scene capture already lives in
//   VRAM after the resolve. The console's camera captures in zones 082,
//   085 and 089 took 0.61-0.98 ms to copy the same bytes back to linear RAM.
//   Azahar emits one fewer 512 KiB transfer where the resolve runs. The two
//   switches together match five locations and seven walking pictures
//   pixel for pixel (Build/alpha25/ws-gpu/evidence/findings.md).
// - affineShadeMips (Alpha 25, agent gpu): the Faron console still (zone 098)
//   sent 11,181 terrain indices sampling the 256x256 one-level tree shade.
//   Affine position texgens with constant Q can filter that repeating image
//   like an ordinary colour texture. Requires worldMips.
// - secondPainter (Alpha 25-26, agent paint; runtime/gx_front.hpp): from the
//   painter's first GX call a thread on core 3 owns the front end (command
//   stream, register bank, worker queue, texture registry, the game side of
//   the GPU) and makes every GX call the game thread writes into a ring, in
//   order; the painter's end does not wait (the front thread goes on through
//   the logic tick) and the picture's close takes it back. Exact: same frame
//   from one save state, village, 0 of 96,000 pixels and 1,039 of 1,039
//   pictures with the same worker-queue words, verify counters 0 (Alpha 26,
//   with paintCalls; Alpha 25 checked 11 more places). Picture time,
//   emulator, without -> with it: village 69.3 -> 65.1 ms, Faron Woods zone
//   92 39.4 -> 43.3, Sacred Grove zone 104 40.5 -> 51.0, Hidden Village story
//   64 76.7 -> 74.0, Castle Town story 32 60.8 -> 61.0: the game thread paints
//   13-24 ms less, but the front thread needs 22-46 ms of calls a picture and
//   the retained 2D screens and the J2D material memo stay out while it
//   paints (they read the register bank at their place in the calls). Off:
//   chosen by name only (`paint2=1` in features.txt; "all" leaves it as it
//   is) or by gx-front.txt w/2/d, and only with the second-core worker
//   drawing; a start that ends on a failure with it running counts against it
//   (gx-front-learned.txt). Build/alpha26/ws-paint/evidence.
// - paintCalls (Alpha 26, agent paint): the GX calls of a J3D material packet
//   made cheaper on the thread that paints, with the same results. A
//   register list (the material's, a shape's differential list) runs in one
//   pass over its own bytes instead of a template lookup, a pass to prove the
//   template still parses the bytes and a pass to read the values
//   (gx_commands.cpp runListDirect; console Alpha 24 village: 0.96 ms of
//   lookup and 1.79 of run for 105 lists a picture); a texture load asks for
//   its unit's binding once instead of twice (gx_api.cpp GXLoadTexObj); the
//   native packet kind is not worked out while native packets are off
//   (J3DPacket.cpp). Exact: verify mode (compiled-lists.txt `v`) compares
//   every list with the interpreter, 125,085 lists in the village, 0
//   mismatches (bank, bindings, log words, counts, errors); the same frame
//   from one save state with it on and off (paint-ab.txt), 0 of 96,000
//   pixels and 973 of 973 pictures with the same worker-queue words; host
//   test gx_commands_test.cpp (39,183 lists against the interpreter,
//   malformed lists fail at the same offset). Game-thread paint per picture,
//   emulator, off -> on: village 29.0 -> 27.9 ms, Faron Woods zone 92 25.3 ->
//   24.6, Sacred Grove zone 104 23.9 -> 23.0, Hidden Village story 64 40.8 ->
//   38.2, Castle Town story 32 32.9 -> 32.9.
// - compactRecords (Alpha 26, agent paint; gx_worker.cpp compactTail,
//   writeArrays): a queued shape's records leave out what the worker's copy
//   already holds: the 96 TLUT words of the 150-word bank tail unless a
//   palette load changed them, and of the 512-byte array bindings only the
//   32-byte slots that changed (both marked by the processor when they
//   change: BankLog::tlutsChanged, dirtySlots; no comparison). Village: about
//   24,600 tail words and 120 KB of array records a picture less, about 217
//   KB a picture less written by the game thread and read by the worker.
//   Exact: verify mode (gx-worker.txt `v`) rebuilds the worker's copy and
//   compares: 0 unmarked slots, 0 sum mismatches, 0 damaged records over
//   every place below; same frame from one save state on and off
//   (paint-ab.txt records, shape hashes in one canonical form for both
//   record formats): 0 of 96,000 pixels in the village, Faron Woods zone 92
//   and Sacred Grove zone 104, 1,035 / 1,045 / 1,032 pictures with the same
//   shape hashes. Game-thread paint per picture, emulator, off -> on: village
//   27.78 -> 27.65 ms (queue.bank 5.59 -> 4.69 us, queueShape 23.9 -> 22.3
//   us), Faron Woods 92 25.04 -> 24.78, Sacred Grove 104 23.51 -> 23.30,
//   Hidden Village story 64 39.45 -> 38.28, Castle Town story 32 32.61 ->
//   32.75 (its second room 27.06 -> 26.62). The emulator counts
//   instructions; on the console the copies are memory traffic (estimate
//   -0.3 to -0.5 ms a picture in the village). Build/alpha26/ws-paint/evidence.
// - packetJoin (Alpha 26, agent pack): consecutive material packets of one
//   model whose materials the converter found identical (zelda.lod format
//   2, Tools/3ds/model_lod_join.hpp), or of instances of one model data with
//   the same material, are painted as one packet: one material load, the
//   shapes chained as J3D chains the packets of materials that share an id
//   (J3DDrawBuffer.cpp). The painter compares what each follower would load
//   (material list bytes, textures, mode, NBT scale, shape lists, differed
//   texture matrices, matrix index registers) before joining it. Nothing
//   happens with a format 1 zelda.lod (the owner's SD before Alpha 26) or
//   none. Emulator, six places, packets painted per picture (joined): Hidden
//   Village skirmish 199 -> 165 (paint -1.7 ms), Forest Temple 81 -> 57
//   (-1.25 ms), village 115 -> 110, Castle Town, Faron Woods, Hyrule Field
//   one fewer each; same picture from one save state, 0 of 96,000 pixels in
//   the Hidden Village, the Forest Temple and the village.
//   Evidence: Build/alpha26/ws-pack/evidence/ab, ws-pack/runs.
// - packetTape (Alpha 27, agent tape; runtime/packet_tape.hpp): a J3D
//   material packet whose GX calls repeat the ones kept from an earlier
//   picture is not run through GX again. J3D walks it as before, the command
//   stream only notes its calls, and where they repeat the kept ones the
//   packet goes to the second-core worker as one record that names what was
//   kept and carries what changes every picture (matrices, the differential
//   lists' values); both register banks take the packet from that record
//   through the functions the original path ends in. With the switch off, or
//   for a packet that differs in shape, the original path runs. Evidence and
//   figures: Build/alpha27/ws-tape/evidence, Build/alpha27/reports.
// Defaults of Alpha 25, set by the lead from the owner's console run of
// Alpha 24 (dumps/alpha24, 24 rooms with twelve measurements each;
// Build/alpha25/console/measure-report.txt):
// - worldCull is OFF: over 22 matched comparisons it added 0.51 +- 0.26 ms
//   to a picture (exec +0.56 ms for 0.33 ms less of GPU lists); in Faron
//   Woods room 6, the room the GPU limits most, it sent 6,200 fewer indices
//   and the picture took 0.92 ms longer. `cull=1` in features.txt brings it
//   back for a session.
// - worldMips applies in every stage (`staged` below is empty): -2.07 +-
//   0.72 ms a picture over 23 rooms (GPU lists -3.16), 16 of them faster, and
//   the owner on its look in the two stages it was limited to: "the texture
//   level of detail even looks good". What made it wrong for some images is
//   corrected by rule (gx_world_mip_use.hpp gxLastLevelRead: Midna's eye).
// - roomFoliage, directCapture and affineShadeMips came from their agent
//   switched off, for a console measurement. They are on: the first two give
//   the same pictures byte for byte in five places and a walk, the third the
//   same picture but for softer far shade (six rooms and five walking pairs
//   looked at), and an improvement that is off is never measured: the
//   automatic test times a room without each of them in turn.
// The automatic test measures every zone with all of the chosen ones off and
// with one of them off: a console run says what each is worth
// (measure_report.py).
// The shipped defaults (constexpr, for the static_asserts of leftByAll below).
inline constexpr auto shipped=std::to_array<bool>({
    true,true,true,true,true,true,true,true,
    false, // worldCull
    true,true,true,
    true,true,true,true,true,true,true,true,true,
    false, // secondPainter
    true, // paintCalls
    true, // compactRecords
    true, // packetJoin
    true,true, // liveColours, screenSettle
    false, // pictureTape: the Alpha26 verification found an alpha-test difference in Faron.
    // Combined renderer comparisons in Build/alpha27/gate/combined-4/gameplay-by-phase.csv.
    true, // packetTape: reuse matched material inputs while visiting the normal shape queue
    true, // retainedShapes: replay validated translations in the original geometry route
    true, // keptWork: batch shadow receiver vertices and scan retained HUD inputs
    true, // ordon: local diagnostic, can be disabled in the same physical dump
    false,false,false, // worker experiments, enabled by name
    // hudChange is OFF until a console run: same-frame captures in six places
    // gave identical pictures and the host property test finds no stale HUD,
    // but its key hashes about 200 KB of pane and list memory in every
    // picture (1.4 to 2.6 ms on the emulator) and an animating HUD is recorded
    // in every picture, so it is not yet shown to cost less than the periodic
    // tape (Build/batch-1203/hud2d/REPORT.md). `hudchange=1` in features.txt.
    false, // hudChange
    // glowLineEnd: the per-line glow (canGroupGlyphs) skipped setup2D before
    // the last letter's screen draw; with that letter alpha-culled the line
    // ended with the previous letter's material state instead of setup2D's
    // (tests/glyph_halo_property_test.cpp: 60 counterexamples in 300 seeds,
    // 0 with the last letter standalone, which is the original's path for it).
    true});
inline auto chosen=shipped;

// What "all" (and "on") in features.txt turns on (P45, I-BUILD-9): every
// switch that ships on, plus the ones that ship off but whose worth was
// measured (allTurnsOn). The switches below ship off as rejected or not yet
// measured experiments: "all" leaves them as they were and only their own
// name turns them on (`hudchange=1`), so no test run and no "all" session
// turns them on unasked.
// - secondPainter: a way of running the same calls (paint2, or gx-front.txt);
// - pictureTape: not proven exact (the Alpha 26 alpha-test difference);
// - replayLighting, targetState, recordProbe: worker experiments;
// - hudChange: believed exact but not shown cheaper than the periodic tape.
inline constexpr Id leftByAll[]{Id::secondPainter,Id::pictureTape,Id::replayLighting,Id::targetState,Id::recordProbe,
                                Id::hudChange};
inline constexpr Id allTurnsOn[]{Id::worldCull}; // ships off, measured: 0.51 +- 0.26 ms over 22 comparisons
inline constexpr bool listed(const Id* list,std::size_t size,Id id){
    for(std::size_t k=0;k<size;++k)if(list[k]==id)return true;
    return false;
}
inline constexpr bool isLeftByAll(Id id){return listed(leftByAll,std::size(leftByAll),id);}
// Every switch that ships off is in exactly one of the two lists, and every
// listed one ships off: a new switch appended off needs that decision here.
static_assert([]{
    for(unsigned n=0;n<unsigned(Id::count);++n){
        const bool left=isLeftByAll(Id(n)),measured=listed(allTurnsOn,std::size(allTurnsOn),Id(n));
        if(left&&measured)return false;
        if(shipped[n]==(left||measured))return false;
    }
    return true;
}(),"perf_features.hpp: a switch that ships off must be in leftByAll or allTurnsOn, and only such a switch");

static_assert(unsigned(Id::worldMips)==4&&unsigned(Id::worldCull)==8&&unsigned(Id::fade)==10,"the defaults above and `staged` below are in the order of Id");
static_assert(chosen.size()==unsigned(Id::count) && unsigned(Id::count)<=8*sizeof(Mask),"improvements must fit in the comparison mask");
inline constexpr Mask bit(unsigned n){return Mask(1)<<n;}
inline bool reference{},manualReference{};
inline Mask without{}; // bit n: improvement n is off
// An improvement limited to the stages its pictures were checked in. Alpha
// 23: worldMips in the spring path and the village (the owner's order of
// 2026-11-21: the textures in these two zones first, then his test of every
// zone and the same work there). `fade` was limited the same way while it was
// built and is not since the owner saw it described: "then you apply it to
// the whole game, obviously". The limit does not hold while the automatic
// test runs (its comparisons must say what the improvement is worth in every
// zone it visits) nor for a session whose features.txt names the improvement
// (`mips=1`, `all`): that session asked for it in every stage.
// Alpha 25: nothing is limited. The owner ran the automatic test of every
// zone with Alpha 24 and asked for the levels in the whole game; the list
// and the mechanism stay for the next improvement that is tried in two
// stages first (tests/gx_texture_backend_test.cpp sets a limit itself).
inline constexpr const char* stagedStages[]{"F_SP103","F_SP104"};
inline Mask staged{};       // bit n: improvement n is limited to stagedStages
inline Mask outOfStage{};   // bit n: improvement n does not apply in the stage being played
enum class OrdonStage { none, village, spring };
inline OrdonStage ordonStage{};
inline bool diababaStage{};
inline bool mirrorChamber{};
// The stage being played, by name (null: none yet), and whether the
// automatic test runs. Between two pictures, game thread, as the switches
// above: a draw sees one value for a whole picture.
inline void setStage(const char* stage,bool everywhere){
    const bool village=stage&&!std::strncmp(stage,stagedStages[0],8);
    const bool spring=stage&&!std::strncmp(stage,stagedStages[1],8);
    ordonStage=village?OrdonStage::village:spring?OrdonStage::spring:OrdonStage::none;
    diababaStage=stage&&!std::strcmp(stage,"D_MN05A");
    mirrorChamber=stage&&!std::strcmp(stage,"F_SP125");
    const bool listed=village||spring;
    outOfStage=listed||everywhere?Mask{0}:staged;
}
// Improvements past the 32 the comparison mask above holds (batch 2026-12-03,
// package link). The same features.txt words turn them on and off
// (`pktskip=1`), paint-ab.txt compares one of them on and off on the same
// frame, the reference pictures and the STATS button turn them off with the
// others; what they do not have yet is a bit in `without`, so the automatic
// test's one-by-one measurement does not time them (measured_dump.hpp works
// on the 32-bit mask). "all" leaves them as they were, like the second
// painter: each ships off until a console run says what it is worth.
// - packetSkip (`pktskip`; gx_commands.cpp runKeptList): a register display
//   list of a J3D material packet (the material's list, a shape's
//   differential list) whose bytes are the ones of its last run, called on a
//   bank whose words it reads or writes are the ones it started from then, is
//   not run again: the words, epochs, state hashes and bank log words that
//   run made are put in place. Any other case runs the list as before and
//   keeps what it did. pktskip.txt `v` runs both and compares everything.
// - selectorSkin (`selskin`; J3DNativeSkinPalette.h): the skin palette
//   (`skin`) also merges the matrix groups of a shape whose vertices carry a
//   texture matrix selector no texgen of its material reads, in every stage
//   (it did so only in the Diababa fight). Link's five skinned shapes and the
//   wolf's body are such shapes: they were refused ("texture matrix per
//   bone") and drew 44 and 38 matrix groups one by one. The merged draw
//   lights weighted bones within the 4 degree bound of skin_palette.hpp, as
//   it does for every other skinned actor: not the same pixels, so off.
// - keyTrim (`keytrim`; gx_command_draw.cpp nativeStateKey, C3 of batch
//   1203): a recorded J3D shape is found under a key whose BP and texture
//   parts hold only the words the record's plans read (runtime/
//   gx_record_key.hpp), not the words an earlier draw left behind (indirect
//   matrices, stages past the count, maps no stage samples). Same plans,
//   fewer re-plans on the worker; off until a console A/B (key-miss-detail.txt
//   tells which misses it turns into hits).
// - recordStore (`recstore`; gx_command_draw.cpp, C3b of batch 1203): two
//   kinds of static list the worker never stored are stored and replayed.
//   A batch drawn as a palette split (drawPaletteSplit: Link's lit draws
//   whose matrices and lights overflow the uniform rows) keeps one record
//   per run; a replay places each run's palette from the live matrices and
//   checks that the live split ends every run where it was recorded and
//   that the draw still does not fit one palette, before any run is drawn.
//   A list with a batch that cannot be recorded (an indirect or CPU-vertex
//   batch) keeps the records of its other batches and replays them batch by
//   batch, the original list drawing the rest, instead of dropping them and
//   recording them again in every picture. retained-verify.txt compares a
//   re-recorded split with its records. Off until a console A/B.
// - linkNative (`linknative`; runtime/packet_tape.hpp "direct notes",
//   J3DPacket.cpp J3DMatPacket::drawNativeLink; Build/pica/NATIVE-LINK-M1.md):
//   a material packet of the player actor's models that has a packet tape is
//   not walked through J3D and GX on the game thread: its notes (the tape
//   capture's format) are written straight from J3D's data, its matrices
//   worked out without GX, and the tape's own comparison, record and banks do
//   the rest. Such packets use full tapes whatever packet-tape.txt chose for
//   the others (the default there is the material inputs mode); the switch
//   `tape` must be on. Anything the direct notes do not cover, and every
//   miss, takes the captured walk in the same picture. link-native.txt `v`
//   builds the direct notes, ships nothing, and compares them with the
//   walk's. On since Alpha 32 (console verify 0 different, cases 82 and 90).
// - linkPica (`linkpica`; runtime/link_pica.hpp, gx_command_draw.cpp
//   linkPicaDraw, gx_pica.cpp submitLinkPica; Build/pica/NATIVE-LINK-M1.md
//   section 9): the worker draws a shape of the player's packets from a
//   prepared copy of the PICA words today's path sent for it, proven by the
//   tape's material epoch, the record key's parts and a few live words, with
//   its palette and model rows written in and its draw appended: no record
//   search, plans, texture resolution or Citro3D state per draw. Any miss
//   draws the shape by today's path in the same picture. SD link-pica.txt: 0 off, 1 on, v verify
//   (today's path draws, its words are compared with the native ones); it
//   chooses the switch too. Needs linknative. On since Alpha 32 (console verify 0 different, cases 82 and 90).
// - weatherBatch (`weatherbatch`; d_kankyo_rain.cpp dKyr_drawSnow and
//   dKyr_drawRain, helpers/native_weather_quad.h NativeWeatherQuadBatch;
//   Alpha 32): the snow flakes of the weather packet (Snowpeak Ruins: 1,680-
//   2,000 quads a picture, about 800-1,300 drawn; the packet painted 5-12.5 ms
//   a picture on the console, runs aef25476/3e7b07de) are sent 32 quads to one
//   GXBegin instead of one GXBegin, two header writes, one payload write and
//   one GXEnd per quad; the rain streaks (four quads a drop, each a GXBegin,
//   twelve scalar vertex calls and a GXEnd) the same way. Same vertex bytes in
//   the same order; inside the merge scope the stream joins them into the
//   same draws (32 quads = 128 vertices divides the 1,024-vertex merge limit),
//   so the PICA gets the same draws. The snow's stage name test of every
//   flake is made once per picture. Off until a console A/B.
// - nativeAll (`nativeall`; J3DPacket.cpp nativeDirectOwner): the native
//   Link's direct notes for the packets of every actor's models. Console A/B
//   (2026-12-09): no gain, a direct packet ~113 µs (notes, compare 37, ship 28).
// - bgResident (`bgresident`; packet_tape.hpp "resident room packets",
//   J3DPacket.cpp J3DMatPacket::draw): a material packet of a room model
//   (d_a_bg.cpp NATIVE_ROOM_MODEL) goes the native Link's direct way (its
//   notes from J3D's data, its own full tape), and once a record of it was
//   shipped the tape keeps that record with the place of every word that
//   can change: its notes are then not compared with the tape entry by
//   entry; the next picture's notes are held against the kept ones (the
//   unchanging calls word for word, the lists' bytes against the tape's
//   copies) and the kept record ships with this picture's matrices, lists
//   and shapes written in. Any other difference takes today's comparison in
//   the same picture. Needs linknative. SD bg-resident.txt: `v` verify (the
//   kept record is made and compared word for word with the comparison's,
//   which ships), `kb=N` its store. Off until an emulator verify and a
//   console A/B (branch bgres, 2026-12-10).
// - mantQueue (`mantqueue`; d_a_mant.cpp daMant_packet_c::draw and mant_move;
//   2026-12-10): Ganondorf's cape (MANT; zone 321, D_MN09B "Ganon: horseback")
//   draws two display-list runs whose position, normal and texture
//   coordinate arrays are writable memory, so deferNativeRun kept them on the
//   game thread (runs refused for writable arrays 2.0 a picture) and the
//   first one's draw barrier handed the about 50 shapes still queued to the
//   game thread in every picture (draw syncs 1.0, takeovers 1.0, 6.7 to 8.0
//   ms a picture drawn there; console run a10baf37, 2026-12-09). With the
//   switch the cape declares its arrays stable (duskNativeArraysStable)
//   around the two calls and the worker draws its runs in their place in the
//   queue, under the same bank. The arrays stay as they are until drawn: the
//   positions are double-buffered (mant_move fills the other buffer in the
//   next logic tick), the normals and texture coordinates are never written
//   after they are loaded, and mant_move has every queued draw drawn first
//   (syncGxOverlap 4, the overlap's vertex reason) when it is about to fill
//   the buffer the last queued cape draw reads (a tick without a picture, a
//   tick the draw did not follow). Same draws in the same order: same
//   pixels expected. Off until a console A/B (`ab=mantqueue`).
// - mipEven (`mipeven`; gx_texture_pica.cpp bindGxTexture,
//   runtime/gx_world_mip_bias.hpp; GPU batch 2026-12-10): levels the port
//   generated for an image the game authored with one level are read at the
//   game's own level of detail (bias 0, the way the GameCube reads the chains
//   it was given) instead of half a level sharper (worldMipDefaultBias -0.5,
//   or texture-levels-bias.txt when it is lower than 0). Chains the game
//   authored keep their own bias as before. Fill on this GPU follows how far
//   apart neighbouring pixels read: `mipsharp` going from -1 to -0.5 took
//   4.5-5.2 ms off the heaviest Forest Temple views on the console
//   (2026-12-02); this is the next half level. Not the same pixels: distant
//   generated-level textures are half a level softer (sheet against the
//   GameCube references). Counter: `world_mips_even_binds=`. Off until a
//   console A/B (features.txt mipeven=1, then ab=mipeven) and visual_gate.
// - farLights (`farlights`; runtime/gx_rigid_vertex.hpp farLightOf and
//   writeRigidLightRows, gx_rigid_mt_parts.v.pica farLights; GPU batch
//   2026-12-10 `litcost`): a light of a multi-texture plan's mask that is
//   at least 40,000 units from the camera, spot off, with an attenuation
//   that moves less than 1/512 over 5,000 units around that distance (TP's
//   sun and moon: placed 80,000-94,000 units from the eye, STEEP at 10,000)
//   leaves the per-vertex loop: its rows become the unit direction from the
//   camera and the colour times the attenuation there, and a second loop
//   (i1, under b1) adds max(0, N.L) x colour, 4 instructions a vertex
//   instead of 20-26. Not the same pixels: the direction is the camera's,
//   not each vertex's (angle <= D / (d - D) for a vertex D units from the
//   eye, 0.6 % for D = 500 at d = 80,000) and the far lights are summed after
//   the others. Every multi-texture program tests b1 once a vertex, switch
//   on or off (one instruction). Counter: `far_lights=`. Off until a console
//   A/B (features.txt farlights=1, then ab=farlights) and visual_gate.
// - rangeFlush (`rangeflush`): switch between the existing written-range
//   and whole-linear-heap frame-end cache paths during a console A/B.
// - sceneScale (`scenescale`): opt into a 320x192 world with a native HUD.
// - beastPrepared (`beastprepared`): prepare E_S2 material packets and native
//   PICA draws in the Mirror Chamber, with the same checked replay fallback.
// - aramScratch (`aramscratch`): stack-owned ARAM transfers and reusable decoder buffers.
// - beastStrips (`beaststrips`): shorter exact index streams for resident E_S2 draws.
// - workerFinish (`workerfinish`): bounded wait for core 2 at the picture boundary.
// - beastBodyLod (`beastbodylod`): test the first body LOD of non-targeted E_S2 at distance.
// - beastCasters (`beastcasters`): batch resident E_S2 silhouette draws per atlas tile.
// - mirrorPlanes (`mirrorplanes`): reuse clip planes for recurring matrices in a Mirror Chamber list.
// - heapPublish (`heappublish`): publish an initialized, freshly allocated child heap.
// - archiveRetire (`archiveretire`): keep cleared archive entries alive through GX completion.
// - mirrorClipReuse: reuse a list's prior clip decisions when its transforms match.
// - mirrorGatePack: submit separated visible palette runs as one smaller list.
// - markRetire: release faded ground marks after GPU completion.
// - mirrorPackets: prepare resident material records for the mirror and the room.
// - mirrorLod: select the mirror mechanism's lower scene mesh without changing its caster.
// - linkBodyLod: use the current Link body's smaller scene mesh within its pixel budget.
// - vertexOrder (`vorder`; runtime/vertex_order.hpp, gx_geometry_pica.cpp
//   orderedResidentIndices, gx_pica.cpp nativeOrderedIndices): a resident
//   rigid draw sends the twin of its index list, the same triangles in an
//   order that keeps the PICA's store of computed vertices warm (the last 24
//   to 31 by index, console 2026-12-13: a miss runs the vertex program, a hit
//   costs a quarter). The plain list stays what records, hashes, levels and
//   recipes read; the twin is made at the list's first draw and dies with the
//   resident pool's epoch. Only draws whose picture cannot depend on the
//   order of their triangles: depth test and write with a comparison that
//   sorts by distance, no blending and no fade (a fade blends an opaque
//   plan), no alpha union; not the spring room's lists, the Mirror Chamber's,
//   foliage recipes or a block capture's whole list. A picture orders new
//   lists for 3 ms at most; the others wait with their own order. Same
//   pixels except where two triangles of ONE draw lie at the same depth.
//   Count before (run 1f0c0656): 18-26 % of all misses removed in 7 rooms.
//   Counter: `Native ordered lists:` (with the time spent ordering).
//   Console A/B (New 3DS, run 43c49c00, 2026-12-13, six rooms, blocks on,
//   off, on): GPU busy -3.0 ms in Ordon Village (32.8 -> 29.8), -5.2 in
//   Morpheel's room (27.9 -> 22.7), -1.2 to -1.5 in the other four; game
//   thread unchanged; 528 twins, 158 KiB of the 256 KiB pool at most. Against
//   the same route without it (run aa139510, Ordon, two views): 0.6-0.7 % of
//   the pixels differ, by 5 of 255 at most. On since Alpha 33.
enum class More : unsigned { packetSkip, selectorSkin, keyTrim, recordStore, linkNative, linkPica, weatherBatch, nativeAll, mantQueue, bgResident, mipEven, farLights, rangeFlush, sceneScale, beastPrepared, aramScratch, beastStrips, workerFinish, beastBodyLod, beastCasters, mirrorPlanes, heapPublish, archiveRetire, mirrorClipReuse, mirrorGatePack, markRetire, mirrorPackets, mirrorLod, linkBodyLod, vertexOrder, count };
inline constexpr const char* moreNames[unsigned(More::count)]{"pktskip","selskin","keytrim","recstore","linknative","linkpica","weatherbatch","nativeall","mantqueue","bgresident","mipeven","farlights","rangeflush","scenescale","beastprepared","aramscratch","beaststrips","workerfinish","beastbodylod","beastcasters","mirrorplanes","heappublish","archiveretire","mirrorclipreuse","mirrorgatepack","markretire","mirrorpackets","mirrorlod","linkbodylod","vorder"};
inline auto moreChosen=std::to_array<bool>({false,false,false,false,true,true,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,true}); // Alpha 32: native Link on (console verify 0 different, 2026-12-09); Alpha 33: vorder on (console A/B 43c49c00, 2026-12-13)
static_assert(moreChosen.size()==unsigned(More::count));
inline unsigned moreWithout{}; // bit n: improvement n of `More` is off (paint-ab.txt)
// The session's choice in this stage: what is built or kept for an
// improvement (an image's levels) follows this, whatever a measurement
// holds off for a few pictures.
inline bool applies(Id id){return chosen[unsigned(id)]&&!(outOfStage>>unsigned(id)&1u);}
inline bool on(Id id){return applies(id)&&!reference&&!manualReference&&!(without>>unsigned(id)&1u);}
inline bool on(More id){return moreChosen[unsigned(id)]&&!reference&&!manualReference&&!(moreWithout>>unsigned(id)&1u);}
inline constexpr unsigned mirrorRoomOwner=732+1;   // fpcNm_BG_e plus one
inline constexpr unsigned mirrorChainOwner=0xb1+1; // fpcNm_Obj_MirrorChain_e plus one
inline bool preparedMirrorPacket(unsigned owner){
    return mirrorChamber&&(owner==mirrorRoomOwner||owner==mirrorChainOwner)&&on(More::mirrorPackets);
}
inline constexpr unsigned shadowBeastOwner=0x1b4+1; // fpcNm_E_S1_e plus one
inline bool preparedShadowBeast(unsigned owner){
    return owner==shadowBeastOwner&&mirrorChamber&&on(More::beastPrepared);
}
inline bool stripShadowBeast(unsigned owner){
    return owner==shadowBeastOwner&&mirrorChamber&&on(More::beastStrips);
}
// The mask of one improvement of `More` by its name; 0 for a name that is none.
inline unsigned moreMaskOf(const char* name){
    for(unsigned n=0;n<unsigned(More::count);++n)if(!std::strcmp(name,moreNames[n]))return 1u<<n;
    return 0;
}
inline void setMoreWithout(unsigned mask){moreWithout=mask;}
// Between two pictures, game thread: every improvement off (true) or as chosen.
inline void setReference(bool value){reference=value;}
// A press of the STATS page's improvements button can be taken by the second
// painter's same-frame A/B (gx-front.txt `vb`, gx_front_ctru.cpp): it then
// switches only that improvement, from the next picture, and no picture is
// painted as a reference.
inline bool (*manualReferenceTaker)()=nullptr;
inline void setManualReference(bool value){if(manualReferenceTaker&&manualReferenceTaker())return;manualReference=value;}
// Between two pictures, game thread: the improvements of `mask` off (0: none).
inline void setWithout(Mask mask){without=mask;}
// The mask of one improvement by its name; 0 for a name that is none.
inline Mask maskOf(const char* name){
    for(unsigned n=0;n<unsigned(Id::count);++n)if(!std::strcmp(name,names[n]))return Mask{1}<<n;
    return 0;
}
// The chosen improvements as a mask, and the n-th of them (n counted round).
inline Mask chosenMask(){
    Mask mask=0;
    for(unsigned n=0;n<unsigned(Id::count);++n)if(chosen[n])mask|=Mask{1}<<n;
    return mask;
}
// The chosen improvements that apply in the stage being played.
inline Mask appliedMask(){return chosenMask()&~outOfStage;}
inline Mask chosenOne(unsigned n){
    const Mask mask=chosenMask();
    if(!mask)return 0;
    unsigned count=0;
    for(unsigned f=0;f<unsigned(Id::count);++f)count+=mask>>f&1u;
    n%=count;
    for(unsigned f=0;f<unsigned(Id::count);++f)if(mask>>f&1u&&!n--)return Mask{1}<<f;
    return 0;
}
// Room for every name with "=1" and a space: the two lines below held twelve
// names in 160 and 128 bytes, and snprintf's return adds what did not fit, so
// a thirteenth to fifteenth name was one more away from writing past the end.
inline constexpr std::size_t textBytes=16*(unsigned(Id::count)+unsigned(More::count))+16;
// The longest line, text() with every name ("name=1" joined by spaces, and the
// terminator), fits: no line is ever cut (maskText's is shorter). Names of
// more than 13 letters on average would break it (docs/INVARIANTS.md I-HUD-13).
static_assert([]{
    std::size_t bytes=1;
    for(unsigned n=0;n<unsigned(Id::count);++n){std::size_t letters=0;while(names[n][letters])++letters;bytes+=letters+2+(n?1:0);}
    for(unsigned n=0;n<unsigned(More::count);++n){std::size_t letters=0;while(moreNames[n][letters])++letters;bytes+=letters+3;}
    return bytes<=textBytes;
}(),"perf_features.hpp: features::text() of every name must fit textBytes");
// "lod+shadow" for a mask, "-" for none: for measurement labels.
inline const char* maskText(Mask mask){
    static char line[textBytes];
    std::size_t at=0;line[0]=0;
    for(unsigned n=0;n<unsigned(Id::count)&&at<sizeof(line)-1;++n)if(mask>>n&1u)
        at+=std::size_t(std::snprintf(line+at,sizeof(line)-at,"%s%s",at?"+":"",names[n]));
    return at?line:"-";
}
// "lod=1 shadow=0 ...": for logs and measurement labels.
inline const char* text(){
    static char line[textBytes];
    std::size_t at=0;line[0]=0;
    for(unsigned n=0;n<unsigned(Id::count)&&at<sizeof(line)-1;++n)
        at+=std::size_t(std::snprintf(line+at,sizeof(line)-at,"%s%s=%d",n?" ":"",names[n],int(on(Id(n)))));
    for(unsigned n=0;n<unsigned(More::count)&&at<sizeof(line)-1;++n)
        at+=std::size_t(std::snprintf(line+at,sizeof(line)-at," %s=%d",moreNames[n],int(on(More(n)))));
    return line;
}
// Applies the words of features.txt; returns the number not understood.
inline int parse(const char* words){
    int refused=0;
    char word[32];
    const char* at=words;
    while(*at){
        while(*at==' '||*at=='\t'||*at=='\r'||*at=='\n'||*at==';')++at;
        std::size_t n=0;
        while(at[n]&&at[n]!=' '&&at[n]!='\t'&&at[n]!='\r'&&at[n]!='\n'&&at[n]!=';')++n;
        if(!n)break;
        const std::size_t kept=n<sizeof(word)-1?n:sizeof(word)-1;
        std::memcpy(word,at,kept);word[kept]=0;at+=n;
        if(!std::strcmp(word,"none")||!std::strcmp(word,"off")){chosen.fill(false);moreChosen.fill(false);continue;}
        if(!std::strcmp(word,"all")||!std::strcmp(word,"on")){
            // Every switch but leftByAll (above): those keep their state.
            for(unsigned f=0;f<unsigned(Id::count);++f){
                if(isLeftByAll(Id(f)))continue;
                chosen[f]=true;
            }
            staged=0;continue;
        }
        char* value=std::strchr(word,'=');
        bool known=false;
        if(value&&(value[1]=='0'||value[1]=='1')&&!value[2]){
            *value=0;
            for(unsigned f=0;f<unsigned(Id::count);++f)if(!std::strcmp(word,names[f])){
                chosen[f]=value[1]=='1';known=true;
                if(chosen[f])staged&=~(Mask{1}<<f); // named: in every stage
            }
            for(unsigned f=0;f<unsigned(More::count);++f)if(!std::strcmp(word,moreNames[f])){moreChosen[f]=value[1]=='1';known=true;}
        }
        refused+=!known;
    }
    return refused;
}
}
