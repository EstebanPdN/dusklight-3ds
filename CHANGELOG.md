# Changelog

This file records public source milestones. Public Beta entries name the matching GitHub pre-release.

## Public Beta 03 — 2026-12-13

Pre-release `beta-03` (`DuskLight-Public-Beta-03.cia`, title version 1000).
Still a beta: slow areas and graphical glitches remain.
Same `zelda.twilight`, `zelda.lod` and saves as Beta 02.

New
- Lower-screen interface: hearts, A/B, Midna, Tears of Light,
  and touch pages for items, map and collection.
- Based on [igawa6's Dusklight Dual-Screen](https://github.com/igawa6/dusklight)
  (3.0.3, CC0), redrawn for the 3DS lower screen.
- Dual-screen title: crest below, logo above.
- Top bar: release name and current room.

Faster (real New 3DS, the 80 rooms also measured for Beta 02)
- Average 25.3 → 28.0 FPS; median 25.8 → 28.8.
- Rooms at 30 FPS: 13 → 31. Under 20 FPS: 11 → 1.
- GPU time per picture: 27.5 → 21.8 ms.
- Native Link drawing, ordered index lists, world textures in VRAM,
  earlier culling, profile-guided build.
- CIA: 17.6 → 16.0 MB.

Fixed
- Item wheel freeze.
- Distant NPCs stay visible up to the far plane.
- Small gaps in room meshes.
- Lower screen stays steady through scene changes and pause.

Known
- Large overworld areas: 22-25 FPS. Palace of Twilight: about 18.
- Dumps: the DUMP bar is gone. Put an empty `dev-console.txt` in
  `sdmc:/3ds/DuskLight/` and press L+R+A.

## Unreleased — repository cleanup (2026-12-03)

The repository now holds only what the New 3DS build, its host tests and its
tools read. About 17,000 upstream files that only the desktop port used are
gone: the desktop CMake build and the other platforms, the desktop interface,
mod system and mods, Borealis, the GameCube/Wii SDK and runtime
decompilations, the desktop parts of Aurora and the resource headers of the
other game versions. They remain at the pinned revisions in
[Upstream](docs/UPSTREAM.md) and in this repository's history. Built from
the same path before and after the removal, the public 3DS executable is
byte-identical.

Six port tools that needed the desktop trace build, Git submodules or
deleted planner snapshots are removed, and `test_native_contracts.py` keeps
its heap contracts. CodeRabbit reviews are no longer configured.

## Public Beta 02 — 2026-12-03

Pre-release `beta-02` (`DuskLight-Public-Beta-02.cia`, title version 6). It
follows Public Beta 01 (2026-11-25) and carries Alpha 22 to Alpha 27 plus the
console protocol work below. Same `zelda.twilight` format: files made by the
Beta 01 converter still work.

Measured on a real New 3DS (protocol round 1, 295 rooms, 4.9 hours):
average 25.4 FPS per room (25.0 weighted by time, median 26.0, cap 30).
169 rooms average 25 FPS or more and no room averages under 15 FPS. In the
reference sweep taken days after Beta 01, 298 of 303 rooms had at least one
situation at 25 FPS or less. Large overworld areas still dip to 16-20 FPS.

Fixed
- C-Stick: the horizontal camera axis was inverted in Beta 01.
- Shield attack and other L+R moves with L-Targeting set to Hold: holding L
  and R together cut all input in Beta 01 because the full-dump chord
  (L+R+A) took the pad on L+R alone. Only the complete chord does now. While
  the public lower screen is on, dumps come from its DUMP bar only and L+R+A
  stays with the game; an empty `dev-console.txt`, which turns that screen
  off, brings the L+R+A dump back.
- Palace of Twilight freezes (Zant's ground search is bounded) and the Magic
  Armor crash (models without TEX1).
- Console GPU stops from shader outputs written twice; Midna's eye.

Faster
- Disc read-ahead: about 12x fewer SD calls when rooms load.
- Packet and screen tapes, resident culling, material memo, skin matrix runs:
  less CPU per draw on the game thread and the GX worker.
- J2D/J3D: retained screens, packed font pages, cheaper packets.
- Game-side cuts in the slowest rooms (collision reuse, shadows, grass fades,
  dialogue glow, NPC and enemy work that cannot change the picture).
- Optional `zelda.lod` (format 2) adds model levels, joins and mip levels.

Public build
- Bottom screen reads PUBLIC BETA 02 with FPS, speed, frame time and DUMP.
- `DUSK_PICA_GAME_DRAW` defaults OFF; the native model path stays
  experimental.

## Unreleased — Alpha 27

The normal 3DS renderer now reuses eligible J3D material commands, worker
translations, shadow receiver vertices and HUD work across pictures. It
checks live inputs when the camera or actors move. Two-texture indirect
draws can reuse object-space vertices while applying the current camera,
fog and warp. The PICA guard also reuses validation of identical shader
uploads. These paths apply across the game.

At ten loaded Azahar checkpoints spanning eleven rooms, all 60 screenshots
and 8,972 guarded draws matched. The number of ordinary pictures taking
over 50 ms fell from 1,189 to 938 out of 7,100. The C5 renderer's separate
Hidden Village comparison improved from 66.59 to 59.31 ms per walking
picture. Every walking picture in that test exceeded 50 ms.

The 3DS full-body animation blend also handles clips with fewer tracks
than the model has joints. In an Ordon Spring cutscene started in wolf
form, the model now uses its authored rest pose while the event controls
root motion. On the packaged C6 executable the event reached the same
position with zero rejected draws and 14 finite movement samples.

The shared 3DS weather drawer now writes the original dark mist and
blowing snow quads to GX in blocks. In Azahar the full picture averaged
101.90 → 77.27 ms during a Palace of Twilight event and 53.46 → 50.21 ms
in Snowpeak Ruins. The walking-only Snowpeak comparison averaged
37.72 → 37.90 ms and its 95th percentile fell from 53.79 to 48.77 ms.
Physical New 3DS timing remains open. The private workspace report is
at `Build/alpha27/gate/combined-7/RESULTS.md`.

## Unreleased — Alpha 26 (the game thread: cheaper packets, fewer packets, the 2D layer, logic ticks)

Asked what can be done so the game thread spends less, the lead named five
items (cheaper J3D packets, fewer packets, the 2D layer, the second painter,
logic ticks) and the owner said to do all of them, well, with no faults, and
to deliver a CIA with the test mode. Alpha 25 has not run on a console yet, so
every figure below is from the built-in emulator (instruction time: blind to
the PICA, to caches and to SD speed) unless marked console or estimate. Every
change is exact (the same picture from one save state, or a verify mode with
0 differences) unless said otherwise, and lives behind a switch.

Cheaper J3D packets (agent paint)
- `calls` (on): a packet's register lists run in one pass over their own
  bytes; the template lookup and its check pass are gone (console, village:
  0.96 of the 2.75 ms the lists cost). Verify: 125,085 lists against the
  interpreter, 0 differences; same frame 0 of 96,000 pixels, 973 of 973 queue
  hashes equal. Paint 0.8 to 2.6 ms less in four of five places.
- `records` (on): a queued shape sends the TLUT words and the array binding
  slots only when they changed (marked when written): about 217 KB a picture
  less between the game thread and the worker in the village. Same frame 0
  pixels and every shape hash equal in the village, Faron and the Sacred
  Grove. A binding struct's 7 bytes of uninitialised padding made byte sums
  nondeterministic: now an explicit zeroed member.
- Estimate for both: about 1.3 to 1.8 ms less game thread a picture.
- The second painter (Alpha 25 phase B) is in the build, OFF (`paint2=1` or
  `gx-front.txt`): exact, but its thread needs 22 to 46 ms of calls a picture
  and the picture is slower in Faron (+3.9 ms) and the Grove (+10.5).
- Measured no: a binding memo, a skin-matrix memo (9.5 % hits), shipping
  lists by reference (village loop 72 -> 83 ms).

Fewer packets (agent pack)
- `zelda.lod` format 2: join classes per material. `join` (on, format 2
  only): consecutive packets of one model whose materials draw the same, or
  copies of one model with the same material, are painted with one material
  load after a byte-for-byte comparison. Hidden Village skirmish 199 -> 165
  packets a picture, Forest Temple 81 -> 57; same frame 0 pixels in three
  places. Format 1 (the file on the owner's SD) is read exactly as before.
- Link's own models (the warp-capable `bmwr`/`bmwe` ones) never matched their
  records because the game rewrites their display lists at load; the
  converter now does the same rewrite, so Link's shadow takes levels (a few
  edge pixels at a distance) and his packets join.
- A log line names the models drawn without a record: in 45 rooms they are
  all small (every shape under 64 triangles) or do not reduce.
- Measured no: splitting room models by area (hundreds more packets for at
  most 0.6 ms of GPU).

The 2D layer (agent text)
- `matcolor` (on): animated colours left out of the J2D material memo's key
  and issued live; `settle` (on): a quiet retained child is replayed again
  within 40 draws instead of 255. A finished message's text 4.8 -> 3.7 ms a
  draw.
- No more screens or HUD missing from a picture with `keep` on: texture
  storages read by recordings are pinned in the texture cache until their
  replay, a released image drops its recordings before a replay is decided,
  a replay counts as a texture use, and the HUD tape is dropped at a frame
  begin after a pool restart. Story 018, zone 092, the village: 0 refused
  replays. The n_43 widescreen pane's scale is applied once.
- `pictape` (retained direct pictures) is in the build, OFF: not proven exact.

Logic ticks (agent logic; `logic.txt` words, all on)
- `anmcache`, `anmheap`: Link's and Midna's animation files decoded once and
  kept in a 1 MiB ring from the zelda heap. `calcwait`: a model's first calc
  after the painter does not wait for the worker. `rdjoints`: Bulblins on
  undrawn ticks calculate only the 15 joints the game reads. Verify modes:
  535, 2,352 and 64,019 checks, 0 differences. Estimate: about -4 ms a picture
  in the final duel, about -0.9 ms in the Hidden Village skirmish.

Test mode
- Rooms take three groups of knock-outs in turn; the third is Alpha 26's
  `calls`, `records`, `join`, `matcolor`, so the console run says what each is
  worth.

Memory
- The load image is 123,952 bytes larger than Alpha 25's; the app region has
  20,480 bytes left (Alpha 25: 139,264). `Build/alpha26/package.py` refuses an
  image over Alpha 25 + 135,000 bytes.

Checked (emulator, the merged tree)
- Build gates green (shared-state audit 0 without a judgement, enum
  boundary, shader check). Host runners: 50 pass, 0 regressions, 25 failing
  on the Alpha 25 base too.
- The console's own test (START+SELECT plan, mode everything, seed
  53544f52, `zelda.lod` format 2): 110 zones complete, clean exit, 0 audio
  underruns, no GPU stop record, 0 pin failures, 0 queued replays refused in
  ordinary pictures. 80 of 81 story steps pass; step 26
  `castle-west-portal` ends `outcome-missing` exactly as the delivered Alpha 25
  does in the same emulator run (it passed on the owner's console in Alpha
  24). Rooms: no clear change in the emulator's picture time against Alpha
  25 (within +-3 ms either way); the gains are estimates for the console.
- Every verify mode at once in the Hidden Village (logic `verify`, worker
  records `wv`, compiled lists, J2D material memo, screen tape): 0
  mismatches; 1,484 joined packets in the window.
- The owner's format 1 `zelda.lod`: read as before (1,439 models, no join).

## Unreleased — Alpha 25 (what the first console run with every improvement showed: Midna's eye, the stop that ended the test, levels in the whole game)

The owner ran Alpha 24's automatic test on his New 3DS on 2026-11-21
(`dumps/alpha24`, private; second core on, `zelda.lod` on the SD): 81 story
steps (80 pass) and 24 rooms with twelve measurements each, then a GPU stop
in zone 106 ended it. He reported Midna without the iris and pupil of her
eye, the test that did not complete, and performance still far from the
target (never under 20 FPS, 24 to 30 on average in every room), and asked for
levels of detail in the whole game with every transition done well. Figures
marked console are from that run; every other figure is from the built-in
emulator (instruction time: blind to the PICA, to caches and to SD speed).
Nothing of Alpha 25 has run on a console yet.

What that run showed
- 24 rooms: 41.2 ms per picture on average; 3 under 20 FPS, 8 between 20 and
  25, 13 over 25; the 95th percentile is 60 to 67 ms in the eleven slow ones.
  The owner's own play before the test: the village 16.2 FPS (exec 58.7 ms =
  update 19.4 at 1.86 logic ticks + draw 9.8 + paint 28.7; GPU busy 40.5),
  the spring path 18.4 FPS (GPU busy 47.5, the game thread waiting 13.1).
- **The game thread limits almost every slow room** (it waits 1 to 3 ms for
  the GPU): exec 41 to 49 ms = paint 22 to 37 + update 4 to 11 + draw 6 to
  11, while the second-core worker is busy 26 to 69 % of a picture and core
  3 only mixes audio. Named sections, mean over 92 zones (inclusive, inflated
  by their timers): J3D material packets 13.1 ms (about 170 us each), the 2D
  layer 6.7, the drawn logic tick 5.6, the undrawn ticks 3.65 (33.6 in
  Castle Town's square, 27.4 in the Hidden Village skirmish, 12 to 16 in the
  fields).
- What Alpha 21 to 24's improvements are worth there: all together -4.55 +-
  0.86 ms a picture (GPU lists -5.69); `mips` -2.07 +- 0.72 (GPU -3.16, 16
  of 23 rooms faster); `fade` -0.34; `lod` -0.34; `cull` +0.51 +- 0.26.
- A message window was up while four zones were measured: 14 to 19 ms of 2D
  per picture there.

Fixed
- **Midna's eye** (story step 6: a plain yellow disc). Since Alpha 23 `mips`
  continued the chains the game authored short, made the new levels from
  their last authored level, and let a world draw read all of them whatever
  the game's own sampler reads. Midna's eyeball has a flat yellow level 1
  that the game never reads (max LOD 0); the wolf's has a dark disc as level
  2 under the same clamp; 92 chains of the disc are sampled with no mipmap
  filter (villagers' eye highlights, Zelda's eyeball, the spring path's
  ground). The levels after the last level the game reads are now made from
  that level (`gxLastLevelRead`, `runtime/gx_world_mip_use.hpp`), and a bind
  reads generated levels only when they were made from its own last-read
  level. Same number and size of levels. It showed now because ordinary play
  had `mips` in two stages only and the test has it in all. Same frame from
  one save state: 395 pixels of a 45x30 box around the eye differ from the
  reference by more than 16 levels on the Alpha 24 base, 16 with the fix.
  Host tests `test_gx_texture_backend.py` (fails on the base at the iris)
  and `test_world_mips.py`. Not changed: her light-world form's eyeball,
  whose flat level the game reads itself.
- **The stop that ended the test.** The same room as Alpha 21's stop
  (`F_SP117` room 3), again in a measurement picture that sends one draw per
  command list; this time the picture's present got no completion and the
  next fill never signalled. The cause common to both records is NOT
  decided. What was found and changed:
  - an emulator dump of that room in a measurement shows the picture's last
    list (147 retained 2D draws) reaching the present with no framebuffer
    flush after its last draw: raw HUD and retained-screen replays bypass
    the Citro3D bit that makes it emit one, and all 98 console captures of
    ordinary pictures do flush. The flush, invalidate and early-depth clear
    are now emitted before the present when the picture used raw replay
    (`gpu-present-flush-off.txt` restores the old order);
  - a silent transfer is advanced only when a bounded read-back shows the
    transfer engine idle, finished and on the same descriptor; a transfer
    stop's record now carries what a list stop carries (the PICA's
    registers, the command span before it, RAM against the CPU's view);
  - a stop inside a one-draw picture is recorded as `measurement-stop` and
    no longer turns the transfer fallback on for ordinary play (after Alpha
    24's stop the installed build ran without bloom, glow, monochrome and
    haze until `gpu-skip.txt` was deleted);
  - the automatic test and a manual dump leave the one-draw stage out in
    that room (`measured::oneDrawPictures`; `one-draw-everywhere.txt` keeps
    it): the room keeps its other measurements. Emulator: zone 106, twelve
    measurements, twelve without that stage, status ok.
- The text buffers of `features::text()` and `maskText()` held twelve
  improvement names and added what did not fit to their write position; with
  twenty-one they are sized from the count and cannot write past the end.
- `measure_report.py` failed on a room measured without one-draw lists.

Changed
- **Texture levels in the whole game** (`staged` is empty). What made them
  wrong for some images is the rule above; coverage was already complete for
  world models (console: 24 to 57 world images with levels per room, 1 to 4
  tiny ones without; the 2 MiB cap never refused). `mipsharp` (new): the
  generated chains are read at bias -1.0 instead of -0.5, so the carved
  lettering of the Hidden Village sign reads again and the picture is nearer
  the original (30.7 % of pixels differing from the reference instead of
  37.2 %); it gives back part of the fill `mips` saves, by how much only a
  console can say. Eleven rooms compared at the same frame; what a player
  could notice is floors seen at a grazing angle near the camera, softer.
- **The forest floor's tree shade gets levels** (`shademips`, new). The
  console's still captures of all 24 rooms show the terrain of every forest
  room sampling a 256x256 image with one level on its first unit (5,000 to
  17,000 indices a picture in Faron Woods rooms 0, 1, 4, 5, 6, 8 and Sacred
  Grove rooms 1, 3: the rooms the GPU limits most; in room 6 a single list
  took 29 ms for 10,941 indices). It is `C_a_HM_Kokage`, sampled through a
  position texgen that the levels rule refused. Opaque depth-writing static
  world draws with a fixed affine position texgen now qualify. One-level
  indices in room 6: 11,481 to 3,696; estimate 1.2 to 6.1 ms of fill there.
- **Retained 2D screens no longer stop the second core to record**
  (`screen`, new) **and survive unrelated texture and pool events** (`keep`,
  new). A screen that had to be recorded synced with the worker and the game
  thread drew every queued shape in its place: 5.9 ms a picture in the
  console's dialogue zone, 1.2 ms on average over the 24 rooms; and any
  texture eviction dropped every recording (console session: 5,551 drops for
  14,652 recordings, 1,784 refused replays that left a screen out of its
  picture). Faron Woods rooms 0 to 2: recordings 1,984 to 193, exec of the
  first measurement -8.8, -11.7 and -19.7 ms. Same pictures in the village
  HUD, the collection screen and Midna's warp question. A static dialogue
  still costs an estimated 4 to 6 ms on the console and the idle HUD 3.1 to
  4.5 (2.0 of it deciding that nothing changed): not reached.
- **Castle Town's walkers make their joints only for a picture that shows
  them** (`crowd`, new; console: 74 walkers cost 10.7 ms per logic tick,
  about 15 are drawn). The same matrices for every walker on screen (58,000
  verify checks, 0 differences); an unseen walker's voice may come from up to
  13 units off. The square: logic 10.2 to 5.2 ms per tick.
- **Midna's face in the puppet-Zelda fight is calculated once per picture**
  (`logic.txt drawcalc`, exact: 916 checks, 0 differences; console: 16 ms
  per logic tick).
- **Model levels are read off the game thread.** The console spent 79.3 s
  reading 1,649 records of `zelda.lod` on the game thread, 48 ms each in the
  picture that first showed the model; a reader thread does it now and the
  model is drawn whole until its record is in (`lod-read-sync.txt` restores).
- **Actors fade at the far plane** (`farfade`, new) instead of being cut by
  their depth along the view, and room shapes left out by size are measured
  by distance with hysteresis (`bgdist`, new; it hid none in 15 rooms).
- `foliage` (new): alpha-tested room geometry sends only its runs inside
  the view, in their order (spring path 86,438 to 83,150 indices).
  `directcopy` (new): the scene capture is sampled where the resolve left it
  instead of from a copy (one 512 KiB transfer less a picture where the
  effect runs). Byte for byte the same pictures in five places and a walk.
- `cull` is off by default (console: +0.51 ms a picture; in the room the
  GPU limits most it sent 6,200 fewer indices and took 0.92 ms longer).
- The automatic test: a room waits for an event that starts on its arrival
  and answers message windows before and while it measures (`report.txt`:
  `arrival_event_pictures`, `event_pictures_in_zone`; no room of the
  emulator runs had one, so this path has only run in story steps); rooms
  take two groups of four improvements to leave out, in turn (`mips`, `lod`,
  `fade`, `shademips`; `mipsharp`, `foliage`, `directcopy`, `crowd`).

Measured "no"
- A second painter thread (`paint2`; not in this release): a core-3 thread
  made the GX calls of J3D material-packet runs while the game thread walked
  them. Exact (same pictures, same worker records in 300 of 300 pictures),
  and 1.5 to 4.2 ms SLOWER: the walk it can overlap is 2 to 5 ms a picture
  against 9 to 27 ms of GX calls, and the game thread waits at each run's
  end. The cost of painting is the GX call layer, not the J3D walk.
- Thinning foliage by size (six indices a picture in the spring: the foliage
  is large connected cards); shadow casters by scissor (0.04 to 0.14 ms);
  polygon levels at twice the error (0.12 ms); a cap of two logic ticks a
  picture (3 to 6 ms, but the slowest zones would run 11 to 16 % slower
  than real time; `tick-pace.txt` keeps it as a switch).

Checked
- Host: 43 runners pass, none regressed; 20 failed on the base too.
- Emulator, the merged build, the console's own plan (seed 53544f52, mode
  everything, zones 1 to 107): complete, 80 of 81 story steps pass (step 26,
  a scripted fight, missed its outcome and passes when run alone; the
  console's failed step 49 passes), 26 rooms with twelve measurements each,
  no draw left undrawn, no measurement dropped. Midna's eye has its iris.
- The same frame with the defaults and with every improvement off: Faron
  Woods room 6, 25.95 % of pixels differ (3.87 % by more than 16 levels);
  the village, 36.61 % (5.07 %): far texture detail, thinned grass and
  flowers, a small far actor faded, as in Alpha 24.

Open
- No room is expected to gain more than a few ms from this release (by
  estimate about 2 to 4 ms in a typical room, more in forest rooms, Castle
  Town and dialogues): "never under 20 FPS" is not reached.
- The cause of the GPU stop in `F_SP117` room 3.
- The game thread's GX call layer: the front thread must take every GX call
  of the painter without the game thread waiting (in work).
- Faron Woods room 6's 29 ms list is only partly explained by the tree shade.
- Link's animation loads (about 6.4 ms each; 3.5 ms per logic tick in the
  final duel on the console); the worker wait inside `J3DModel::calc`.
- The idle HUD's measure; a typed dialogue, the file select and the place
  name banner were not compared picture by picture.

## Unreleased — Alpha 24 (nothing pops: small things fade by distance; the test measures each improvement in every room)

The owner played Alpha 23 on his New 3DS on 2026-11-21, with `zelda.lod` on
the SD for the first time: somewhat better, and the texture levels look good
to him, but 14.3 FPS in the centre of the village while turning the camera,
and things pop: a stone at the start of the spring path appears whole in one
picture as he walks up to it and vanishes as he walks off. He left no dumps.
His order: fade them (opacity growing on the way in, falling on the way out),
for every small thing (grass, flowers, stones, bugs), in the whole game; then
a build to run the automatic test over every zone. Every figure below is from
the built-in emulator unless it says estimate; nothing of Alpha 24 has run on
a console yet.

What the pop was
- The port's own size rule (Alpha 13): an actor under 8 pixels of radius is
  left out, decided in one picture from its depth along the view (so turning
  the camera moved the limit too). The stone of F_SP104 is absent at one
  picture and whole four pictures later.
- An actor left out still asked for its blob shadow: round shadows lay on the
  ground with no stone on them (the owner's first dump of Alpha 22 shows it:
  five blob shadows for three drawn stones).

Changed
- **Nothing pops in or out** (`fade`, the whole game). An actor near the
  distance where the size rule stops drawing it fades over the last 30 % of
  that distance (`lod.txt fade=0.3`), measured from the camera to the actor so
  turning never changes it; its shadow fades with it and an actor that is not
  drawn has no shadow. Small actors (cull radius up to 400: people, animals,
  bugs, stones, pots) also get a hard distance with the same band
  (`actorfar=3500`). Grass and flowers thin tuft by tuft in a fixed hashed
  order instead of halving at a step, and a model shadow turns into a blob
  over a band. The fade is the blend unit's constant alpha
  (`GPUREG_BLEND_COLOR`), so the material, alpha test and depth of the draw
  stay as they were; a faded model's opaque packets are drawn with the
  translucent ones, sorted by depth. Link, Epona, locked-on actors and event
  actors are never faded. Spring path arrival: 164 to 134 draws (the orphan
  shadows are gone). With `fade=0` in `features.txt` the Alpha 23 path runs.
- **The fade sits around the old limit, not inside it** (`lod.txt reach`,
  default 1.15): an actor is whole to 81 % of the distance where Alpha 23
  dropped it and gone at 115 %. The stone of the owner's report is whole to
  1,207 units and gone at 1,725 (it was cut at 1,500). `reach=0.75` draws
  small things 25 % nearer: measured, it saves 8 to 10 draws of 250 in the
  village and none at the spring arrival (about 1 ms on the console,
  estimate), and a 14-pixel stone beside the path is then missing; not the
  default. Grass distances are not scaled by it.
- **Painting work kept between pictures** (`memo`, exact): a J3D vertex-setup
  list is run once and kept by its address while the heap it points into is
  the same; a light is encoded once while its 0x48 bytes are the same; a skin
  palette entry's normal matrix is made once per run; the painting thread's
  array-liveness proofs have 1,024 slots instead of 64. The verify mode
  (`compiled-lists.txt` with `v`) does each the old way beside the shortcut:
  0 differences in six runs (the village standing and turning, Link's house,
  the spring path, Faron Woods, Hyrule Field, Castle Town). Village: 1.2 to
  1.9 ms less per picture on the game thread.
- **The automatic test measures each improvement in every room.** A room took
  six measurements and left out one improvement, a different one in each
  zone, so a zone said nothing about most of them. Now a room takes up to
  twelve with Link standing: the named sections, ordinary, the reference
  (every improvement off), ordinary, and then one without each of `mips`,
  `lod`, `fade` and `cull` in turn (the ones that change what the PICA is
  sent or how much is drawn), each followed by an ordinary one. One run of
  the test over the game says, room by room, what the texture levels, the
  model levels, the fade and the cull are worth on the console. A room's
  measurements wait in RAM until the room ends: that buffer grows from 48 to
  128 KiB (with 48 the last three to five of the twelve were dropped, and
  nothing said so: `measure.txt` had the line, `measure_report.py` now prints
  it). About 7 to 10 seconds more per room at 15 FPS.
- `input-script.txt` takes two more columns for the C-stick (camera), for
  scripted runs that turn the camera.

Measured and not done
- **A shorter terrain distance covered by fog** (agent `horizon`): the fog of
  these zones ends near 40,000 units at the owner's time of day, so nothing
  of the terrain is fully fogged; a cut at 80 % nearer with more fog removes
  7,956 terrain indices at the spring entrance (1.2 ms, estimate) and none
  elsewhere, and opens patches of sky through the trees that move as Link
  walks (7,084 pixels of one picture). The terrain keeps its distance.
- **A level of detail for the terrain by region** (agent `terrain`, built and
  not merged): each opaque room batch split into regions with a coarser mesh
  whose error is bounded, chosen per region by projected error. At 0.75 and
  1.5 pixels of error it sends the same indices in the spring path (83,529)
  and the village, six fewer at Ordon Ranch; at 8 pixels, 288 fewer. The
  terrain is not finely tessellated: of the spring path's 88,926 terrain
  indices in the owner's dump, 19,233 are in triangles under 4 pixels, and
  15,789 of those are alpha-tested foliage, which this path leaves alone.
  52,611 of the 88,926 are alpha-tested: the foliage, not the ground, is
  where that zone's vertex work is (about 8 ms on the console's figures,
  estimate). The patch also needs a new level file (format 2, 17.7 MiB) and
  refuses the one on the owner's SD, so merging it would have turned `lod`
  and `shadow` off on his console for no saving. Kept in
  `Build/alpha24/ws-terrain` (private).
- The village stays bound by the game thread (two logic ticks a picture at 15
  FPS, about 11 ms each on the console): the fade and `memo` take 1 to 3 ms
  of it by estimate. The next step there changes behaviour (joint matrices
  not made on logic ticks that draw nothing) and waits for the owner.

## Unreleased — Alpha 23 (what a draw costs the PICA, read from the owner's dumps)

The owner played Alpha 22 on his New 3DS on 2026-11-21 with the second core on
and took 13 dumps in the first two outdoor zones (`dumps/alpha22`, private):
13 to 20 FPS, as in the three builds before. Figures marked console are from
those dumps; every other figure is from the built-in emulator (instruction
time, blind to the PICA). Nothing of Alpha 23 has run on a console yet.

What the dumps showed
- **The spring path (F_SP104) waits for the PICA.** Its command lists take 45
  to 66 ms a picture and the game thread idles 12 to 25 ms of each; the
  terrain alone is 20 to 40 ms. Each dump holds the time of every draw (one
  draw per command list); matched with the draws of the last picture, about
  1,200 timed draws give: 0.155 us per index, on screen or not; and a fill
  cost that depends on how far apart neighbouring pixels read the texture:
  0.2 to 0.9 ms per screen of area where the image is small or magnified,
  2 to 6 ms where a 128 or 256 texel image with one level is read far away
  (the same terrain material 0.41 under the camera, 4.3 to 5.9 far away).
  That is 14 to 25 ms of a picture there, and one flower draw of the village
  takes 4.9 ms the same way.
- **The village (F_SP103 room 0) is bound by the game thread**: 59 to 70 ms
  for 266 to 318 draws (about 11 ms per logic tick, two ticks a picture, and
  0.11 ms of paint per draw) with the PICA at 44 to 48. Mapped down to pieces
  of half a millisecond in the emulator (agent `village`): no piece is over
  4.5 ms; two exact cuts below take 1.3 to 2 ms (estimate for the console).
- The off-screen cull of Alpha 16 already removes most of what is out of
  view; of what it still submits, 20 to 31 % of the triangles are fully
  outside in the spring path (about 4 ms of vertex work at most).
- **The console never had the level-of-detail file.** Its log says "no level
  file: every model is drawn whole" in this session and in the Alpha 21 run:
  `zelda.lod` is a separate 15 MB file for the SD and was never copied there,
  so `lod` and `shadow` (the far models and the shadow casters of Alpha 21)
  have done nothing on the console so far.

Changed
- **Texture levels of detail are on** (`mips`, built in Alpha 21 and left off
  until a console could say what they save), in the two zones of the dumps:
  F_SP103 and F_SP104 in ordinary play, every zone while the automatic test
  runs or when `features.txt` names `mips=1` (the owner's order: these two
  zones first, the rest after his test of all zones;
  `runtime/perf_features.hpp`, `staged`). World images the game authored with
  one level get the whole chain, and chains the game authored short (most
  stop at the third level) are continued to 8x8 under the game's own filter
  and bias (`runtime/texture_gx.cpp`). 1-bit and tested alpha keep their
  coverage from the level the new ones are made from. The spring path's 54
  world images take 0.46 MB of levels and the village's 131 take 0.54 MB;
  they are made while 1.5 MB of the linear heap stays free (it was 3 MB, which
  the village never has). The same game picture with and without: 39 % of the
  pixels differ in the spring path, 2.9 % by more than 16 levels (the far
  shimmer is gone; near surfaces are as before). `texture-levels-bias.txt`
  holds another sharpness (levels, default -0.5).
- **A dump measures each improvement where it is taken.** Before its full
  measurement, L+R+A takes six ordinary pictures as chosen, without each
  improvement that changes what the PICA is sent (`mips`, `cull`, `lod`,
  `shadow`, `vertex`) and without any: `[measure compare]` in `info.txt`,
  printed by `measure_report.py`. About 3 to 5 seconds more per dump.
- **A dump's draws can be read one by one.** Its last picture keeps one draw
  per command list, so the lists in its RAM are the timed ones
  (`gpu_jobs_report.py <extracted> --draws N`). In Alpha 21 and 22 one more
  ordinary picture overwrote them.
- **A finer off-screen cull** (`cull`): a 64-triangle block that crosses the
  view is refined into boxes of eight triangles in the list's own order, at
  most eight runs a draw; the same picture pixel for pixel in eight
  comparisons. It removes 10 to 45 % of the fully outside triangles still
  submitted: 0.7 to 1.7 ms of vertex work per picture on the console's
  figures (estimate) for 7 to 43 more draw commands. Ordering a list's
  triangles in space would remove about twice as much (11,640 indices against
  5,358 in a replay of the first dump) but can change which of two coplanar
  triangles wins a depth tie; not done.
- **Collision shortcut with Epona around** (`crrstore`). Still pumpkins,
  items and seven of Ordon's villagers take their collision correction from
  the store even when a horse is in play: only the horse's own collision
  object reads the horse's state, and the console log showed "horse in play"
  refusing the shortcut 26 to 36 times a picture in the village. Verify mode
  (`crrskip=2`): 174,549 checks, 0 mismatches. Emulator: update -0.40 ms per
  logic tick in the village.
- The skinned-matrix loads no longer bind the same matrix array again for
  every slot of a group (`paint`; host-proven identical over 2 x 9,216 cases;
  `mtx.multi` 4.65 to 3.28 ms in the village's sections stage, emulator).
- **A missing level file is said on the screen.** The STATS page shows
  `Model levels file on` or, in red, `NO zelda.lod ON SD: lod+shadow off`; a
  dump records `model_levels_file=` and `measure_report.py` heads its report
  with it.
- The release has one name: a `static_assert` keeps the bottom screen's
  upper-case literal equal to the one in the dumps.

Estimate for the console (not measured): the spring path's PICA time from
67 ms to about 46 in its worst view and from 48-59 to 33-42 in the others;
the village 1.3 to 2 ms less on the game thread.

Verified (emulator and host): 40 host runners pass, none regressed, 19
failed on the base too; the automatic test from the title completes five
rooms with the final package (the fifth is the Hyrule Field room 13 water
reject Alpha 21 and 22 have too); the publication and public host checks pass.

Open
- The village's game thread: 12 to 20 ms more are needed there. Ranked by the
  agent's measurements (emulator): joint matrices made on logic ticks that no
  picture shows (2.2 ms per such tick; changes behaviour slightly, the
  owner's decision); display lists walked twice in paint (2 to 3 ms); the
  eight lights re-encoded per material every picture (1 to 2 ms); display
  lists of unlocked packets rebuilt every picture (1.45 ms); grass, flowers
  and cloth rebuilt as immediate geometry every picture (3.9 ms of paint).
- The casters of Link and Epona (13 to 36 thousand indices redrawn for
  shadows); the three full-screen passes and copies of the effects chain
  (about 5 ms); the other zones, after the owner's test of all of them.

## Unreleased — Alpha 22 (what the first console run of the measured test showed)

The owner ran Alpha 21's automatic test on his New 3DS on 2026-11-20
(`dumps/alpha21`, private). 104 of 399 zones ran before a GPU stop ended it.
Figures marked console are from that run; every other figure is from the
built-in emulator (instruction time, blind to the PICA, to caches and to SD
speed). Nothing of Alpha 22 has run on a console yet.

What that run showed
- **It ran on one core.** The first start gave up on the title after 900
  pictures (15 s at the title's 60 pictures a second) while it was still
  loading from the SD; the restart's exit met a loader in the middle of a read
  and died in "Corrupt native thread mutex ownership"; the next start then
  learned to leave the second-core worker off for the build. Every picture of
  the run, and of the owner's play afterwards, was painted by the game thread
  alone: 64.2 ms per picture on average over 88 measured zones (58 under
  20 FPS), paint 46.7 ms of it. In the emulator the same build takes 1.55 to
  1.65 times as long on one core as on two (16 rooms, the test's `onecore`
  phase against `still`).
- By process, console, ms per picture over the 88 zones: Link 13.8 (10.1 of
  it painting his models), the terrain 7.2, Midna 3.0 but 31.8 in four zones
  where 36 of her draws take the CPU vertex route (0.78 ms a draw).
- The SD: 44,315 reads, 484 MiB, 1,540 of the run's 5,001 seconds; 34.8 ms
  and 11.2 KiB per read; a room took 8.7 s to load.
- The Alpha 21 improvements together, on that one core: -5.0 +- 2.7 ms per
  picture over the 27 zones whose two ordinary measurements saw the same
  picture (-2.7 +- 1.3 over all 68). `skin` merged nothing there: with the
  worker off its merged lists were never drawn, so never recorded (0 merged
  runs in all 231 report periods of the console log); its section timer read
  five times the emulator's figure because it is inclusive and held the
  groups' own draws.

Fixed
- **Exit while a load is in progress.** A cancelled worker releases its
  mutexes where it stands, before its stack unwinds, as the original OS does
  (it never unwinds): `JKRDvdAramRipper::loadToAram` waits for the stream
  thread with the mutex of a `JKRDvdFile` of its own stack held, and after
  the unwind the list of owned mutexes ran through destroyed storage
  (`runtime/os_thread.cpp`, `leave`; a condition wait gives its mutex up for
  good, `os_sync.cpp`). The exit barrier stops the workers one at a time, the
  oldest first: the JKR stream, decompression and ARAM threads serve the DVD
  and audio task threads made after them, which hand them objects of their
  own stacks; cancelled all at once, the asking thread unwound its file while
  the stream thread was still inside an SD read on it (the data abort of the
  same exit). The barrier's deadline is 5 s. Host test: both cases fail on the
  old runtime with the console's message.
- **A title that is still loading is not a stuck zone.** The automatic test
  waits for a refused warp in seconds (150, as for a load), not in pictures.
- **One failure no longer leaves the second core off.** A start counts
  against the worker only while its thread exists (not after `stopGxWorker`,
  where the exit barrier comes), and the second such start of a build turns
  it off, not the first (`gx-worker-learned.txt`: `strikes=N build=...`). The
  STATS page says `Second core on` or, in red, why it is off; `tour.txt` and
  every measurement record it (`second_core=`), and `measure_report.py`
  heads a report with the zones that ran without it.

Changed
- **A room's comparisons are measured with Link standing.** The still phase
  goes on after its own pictures (after 90 logic ticks of standing) for five
  measurements: ordinary, reference, ordinary, without one improvement,
  ordinary. In Alpha 21 the second group fell across the action, target and
  items phases and the console read the phase, not the improvement (124 draws
  of difference in one zone). A room has six measurements, a story step its
  seven as before. `measure_report.py` leaves out a comparison whose two
  ordinary neighbours differ by over 10 % in draws or indices and says how
  many it left out.
- **Loading reads the SD card in few large calls** (`runtime/disc_read_ahead.hpp`;
  `disc-readahead-off.txt` restores the old path). On the console a read cost
  about 27 ms per call whatever its size (a fit over the 201 report windows
  of the run; the cost per byte cannot be told from zero), and the game read
  in 8 and 16 KiB steps, each about three FS calls under newlib's 1 KiB
  buffer. Two 256 KiB read-ahead windows (process heap, never freed, under
  the DVD service mutex) serve those steps; a fill stops at its file's end.
  Emulator, title and 4 zones: 3,066 game reads in 251 SD calls, every byte
  identical (checksums of 7,095 distinct reads with the windows on and off).
  Console estimate, not a measurement: a median room's 8.2 s of reads become
  0.3 to 2.4 s. The log adds `Native SD file reads` by size (the next console
  run splits call cost from byte cost), the read-ahead line and the disc
  readers per caller and thread. `zelda.lod` is read unbuffered.

Added
- **Midna's shadow form on the GPU route** (switch `litalpha`, on). Her
  light-world model draws each joint twice, a depth pass with colour writes
  off and then translucent colours, with a material whose combiner reads only
  the lit alpha (one spot light). The planner refused that (rigid plan
  reject 4) and 36 draws a picture took the CPU vertex route: 27.7 to 28.5 ms
  per picture on the console in four zones. The multi-texture vertex program
  now lights the alpha through its light loop in the RGB lanes nothing reads
  (three words; 493 of 512). Emulator: MIDNA 50.9 -> 7 to 8 ms per picture at
  Eldin's twilight entry, the same picture to the pixel in three places. The
  other rejects stay: together under 6,000 draws in the 83 minutes of the run.
- **The skinned-shape merge works with the worker off.** A merged run that is
  neither queued nor replayed (the worker off or resting, the painter closed)
  is drawn by the game thread's command processor, as the instance batches
  are, so it is recorded and replayed. Emulator, worker off: village
  300.8 -> 278.8 draws, `j3d.skinPalette` 20.7 -> 15.4 ms; worker on unchanged.
  The section is split into `j3d.skinMatrices` (13 to 15 us per run) and
  `j3d.skinGroups`.
- **A GPU stop leaves a record that can decide its cause, and a lost
  completion event no longer ends the session.** The stop of zone 106 could
  not be decided from its record: the silent list's shader upload is
  byte-identical to that of 68 completed lists, its seven draws use the
  general program with every output written once, its state matches 9,892
  completed draws, nothing was pending. Three causes remain (a stale cache
  line, a lost P3D event, a real stop). Now, when a list is silent for 6 s, a
  helper thread reads the PICA's registers through GSP and sends a list of two
  FINALIZE writes: an idle PICA runs it and the game goes on with a note in
  `gpu-hangs.txt` (at most 4 per session; `gpu-lost-list-test.txt` drops one
  event in the emulator). A real stop records the state and the lists its
  span began with, the registers read back, and RAM against the CPU's view
  after a cache invalidate (`gpu_hang_report.py` reads them). After a recorded
  GPU stop the automatic test resumes at the next zone instead of the same
  one. The stop came right after a measurement's pictures with one draw per
  list, which only the test and the full dump send.
- The shader build gate also walks every path of every program for stack
  depth (call 4, if 8, loop 4), two MOVA across a call, return or loop edge,
  blocks ending on the same instruction and a path past the code
  (`Tools/3ds/pica_shader_paths.py`); all 15 programs pass.

Checked
- Host: 45 runners that compile a changed file pass, none regressed; 24
  failed on the base too. The thread test fails on the old runtime with the
  console's own message and with every worker cancelled at once.
- Emulator, the merged build: story steps 16 to 18 and ten rooms of the
  automatic test complete, no failure, no draw left undrawn, six measurements
  in every room; two failed starts forced on the worker turn it off at the
  third start and the measurements say `second_core=0`, one does not.
- The same game picture with and without the improvements: Forest Temple 0 of
  96,000 pixels, Hidden Village 185 (7 by more than 16 levels), village 781
  (132 by more than 16: small far things the fish rule's random numbers
  move), Eldin twilight with Midna in view 0.
- The exported package (`alpha22-r1`): the automatic test from the title in
  mode everything, story steps 1 to 4 pass (step 1 is the one the console
  gave up on); six rooms complete with six measurements each, 497,264 fast
  replays without a held-list mismatch. The CI checks pass on the tree.
- Not run on a console. What the next console run must show: `second_core=1`
  in the measurements, `onecore` against `still` per room (what the second
  core is worth there), no `vertexCpu` in the four Midna zones, the SD read
  lines by size, the table per improvement from the held comparisons, and,
  if the GPU stops again, the record that names the cause.

Open
- Archive loads run on the title's core above the game thread: after the
  audio starts, the DVD thread forwards every command to the audio task
  thread (`m_Do_dvd_thread.cpp`, `SyncWidthSound`), so stage loads and their
  decompression are not on core 2. A threading change; not made here.
- `zelda.lod` is still read on the game thread at first sight of a model.
- Hyrule Field room 13: the murky water (`cc_MA06_NigoriWater_v`) is left out
  for about the first 30 pictures after arriving ("GX vertex indirect
  operation pending", 79 to 133 draws, zone status `render-rejected`). Alpha 21
  does the same in the same room; found by this batch's gate, not caused by it.

## Unreleased — Alpha 21 (measured per process and per draw; six improvements behind switches)

Every figure below is from the built-in emulator (instruction time: CPU work
only, the PICA's time is not in it) unless it says console. It ran on the
owner's console on 2026-11-20: what that run showed is in the Alpha 22 entry.

Added
- **Measured dump.** A full dump (L+R+A) first measures a burst of 26
  ordinary pictures, 2 to 3 seconds, the game going on as it was
  (`runtime/measured_dump.hpp`): 4 not measured, 12 with the process timers
  alone (every process profile: its execute method, its draw method, the game
  thread painting its models, the GPU-owning thread drawing them; exclusive
  times), 6 with every named section timer, 3 with one draw per GPU command
  list, 1 to let those lists complete. `info.txt` gains the `[measure ...]`
  sections and `dump.dpk` the `gpu-job-owners` blob: the process that owns
  the model of each timed draw (`J3DModel::mNativeOwner`, carried by the
  queued shape and the remembered shadow caster to the GSP job record).
- **The automatic test (START+SELECT) measures every zone seven times** while
  it plays: the first with the named sections, then two groups of three that
  start right after each other: an ordinary measurement, one with
  improvements off, an ordinary one. The first group turns every improvement
  off (the reference), the second a single one, the next in every zone. Each
  measurement is 4 pictures not measured, 8 with the process timers, 2 with
  one draw per GPU list (time, draws and indices summed by owner on the
  console itself, `ctru_gxqueue.c`) and 1 to let them complete. Only the
  phases that count in a zone's figures are measured. The second-core
  worker's own trials do not start inside a measurement and a measurement
  waits for one that runs (`gx_worker_runtime.hpp`). The results wait in RAM
  and are written to `<zone>/measure.txt` where the zone writes its results;
  what a stopped test leaves goes to `measure-unfinished.txt`.
- `measure-at.txt` on the SD takes the same measurements in scripted runs
  (`"600 900r 1200 1500-lod"`: `r` a reference, `-name` without that
  improvement) and appends them to `measure.txt`.
- `runtime/perf_features.hpp`: one switch per improvement, asked at the moment
  of each decision so that it can change between two pictures.
  `features.txt` (`all`, `none`, `mips=1 lod=0 ...`) chooses them for a
  session; a STATS-page line on the bottom screen turns them all off and on
  (with an emulator save state: the same game frame with and without them).
- `Tools/3ds/measure_report.py <dump folder | measure.txt | test folder>`:
  time by process, named sections (also inside each process), the GPU's time
  by owner and painter phase; for a zone one line per measurement and each
  measurement with improvements off against the ordinary ones around it; for
  a test folder a table of what the improvements are worth together and each
  by itself over the zones, with the standard error. `--extracted` adds the
  per-draw view of a dump.
- **Levels of detail** (switches `lod`, `shadow`, on). `Tools/3ds/model_lod.py`
  makes `zelda.lod` (14.5 MiB) from the owner's own `zelda.twilight`: up to
  three reduced index lists per shape over the same vertex records, cut into
  the runtime's own draws (proven against the runtime's command processor over
  the 23,113 display lists of the disc, deterministic). A far shape is drawn
  with the coarsest level whose error stays under 0.75 pixel (never Link,
  never an actor in an event), every shadow caster with the coarsest under
  0.75 pixel of its shadow tile, and a small caster's shadow is a blob. A
  level is drawn only where it is shorter than the list the off-screen cull
  would have left. Indices: village and Hidden Village -18 to -21 %, Snowpeak
  -18 %, spring path -8 %, nothing in the field and the mines (their shapes
  hold the camera). Without `zelda.lod` on the SD nothing changes.
- **Vertex programs per kind of material** (switch `vertex`, on). Four variants
  of the multi-texture vertex program in the same shader binary (490 of the
  512 words) run only what lit draws with fog need; a change of variant sends
  no shader code. 22 to 24 % fewer vertex instructions per picture in five
  scenes, the same picture byte for byte. A GPU stop learned for a variant
  turns the variants off at the next start. `DVLE_s` is read through
  `runtime/ctru_shader_abi.hpp` (its layout depends on the enum size).
- **Fewer draws for skinned models** (switch `skin`, on). The matrix groups of
  a skinned shape merge into runs that load up to 20 matrices at once. Exact
  for unweighted bones; a weighted bone takes its normal from its position
  matrix only while that is within 4 degrees of J3D's (bound in
  `skin_palette.hpp`, checked against 40,000 random blends), otherwise the
  shape is drawn the original way that picture. About 30 draws fewer where
  villagers or Bulblins are in view (village 295 -> 263, Hidden Village
  395 -> 360), at most 19 of 96,000 pixels by 4 levels. A shape drawn at a
  reduced level of detail that picture keeps its own groups (the levels are
  cut for them; `J3DShape::drawMtxGroups`), so with `zelda.lod` on the SD the
  merge is left to the near shapes. Hidden Village, per picture: reference
  393.5 draws and 141.5k indices, everything on 389 and 111.1k, without `lod`
  358 and 140.1k (30 draws against 29,000 indices: the console's table per
  improvement says which is worth more there).
- **Cheaper material packets** (switch `paint`, on). Display-list replays
  answer held registers before the call, a vertex-setup list whose values and
  bindings are all in place is not run (it was 10 ms of the village's paint
  that no timer named), and J3D's current matrix goes as typed writes. Exact
  (48,894 replays and 11,355 held lists verified, 0 mismatches). Paint -6 to
  -12 % (Hidden Village 45.7 -> 40.3 ms, village 34.3 -> 30.8, pond
  32.9 -> 30.8).
- **Fish out of view rest** (switch `logic`, on). A fish that the last picture
  culled, swims calmly, is over 3000 units from the player and has no rod or
  frog near does not run, as the game's own NOEXEC actors. Fishing pond:
  update 5.9 -> 3.55 ms per logic tick. It changes which random numbers the
  game draws afterwards.
- **Mip levels for world textures** (switch `mips`, off). Levels made at
  conversion for J3D world textures authored without them (768 KiB cap, never
  under 3 MiB of free linear memory). Off: once the levels reached the draws
  the picture changed where it can be seen (30 to 39 % of the pixels, sign
  lettering goes soft) and what the PICA saves by it is not measured.
  `Tools/3ds/mip_register_check.py` reads a dump's texture registers.
- `boot-loadout.txt` (`SEED [wolf]`): a scripted zone starts with the automatic
  test's random state for that seed.

Changed
- Display-list commands written by J3D and GD go out as one run of bytes per
  command with one read of the thread's current list, instead of one read (a
  call on this target, `-mtp=soft`) per byte. Same bytes (host test, 1,386
  cases); the draw phase is 35 % cheaper (village 16.2 -> 10.3 ms).
  `logic.txt gdwrite=0` restores the old writer.
- The collision skip of Alpha 16 (`crrskip`) also keeps barrels, pumpkins and
  items on the ground (verify mode, per profile: 45,674, 94,090 and 30,641
  checks, 0 mismatches).
- Process timers are exclusive: a scene that runs its children inside its own
  method is no longer charged for them.

Fixed
- Host tests the batch had left behind, found by running every runner that
  compiles a changed file (`Build/alpha21/host_tests.py`): old stub
  signatures, a texture header that pulled in the command processor, a
  program counter that read through a null pointer.
  `test_gx_rigid_texgen` and `test_gx_indirect` pass again (their shader
  interpreter did not know `ifu` blocks).

Checked
- Emulator, the merged build with every switch on against its reference in the
  same run, the player standing: village 72.8 -> 62 ms of game-thread time
  per picture, fishing pond 48.6 -> 43.1, Hidden Village 86.1 -> 77.1 (the
  exported package); a measurement without an improvement the emulator cannot
  time reads zero.
- Ten slow zones (village, spring path, field, Hidden Village, Snowpeak,
  fishing pond, Zora's Domain, Arbiter's Grounds, Lakebed Temple, Goron
  Mines) run with everything on: no stop, no draw left undrawn.
- The exported package, the automatic test over 12 zones from a scripted
  start (seed 24da0b9b, `zelda.lod` on the SD): complete, no failure, no draw
  left undrawn, no held-list mismatch in 1.6 million replays, seven
  measurements in every zone's folder. There the view moves between two
  measurements: everything on against the reference is 21 draws and 4,755
  indices fewer per picture and -1.0 +- 1.6 ms, which twelve zones cannot
  tell from zero; the rows of one improvement have two zones each and say
  nothing yet.
- The same game picture with and without the improvements (the game's own
  capture from one save state; two passes with them on give the same bytes).
  The exported package: Hidden Village 101 of 96,000 pixels (4 by more than
  16 levels), village 1,069 (175 by more than 16: small things far away that
  the fish rule's random numbers move). Before the rule for skinned shapes
  with a level: Forest Temple 0, Snowpeak 175 (none by more than 16).
- START+SELECT from the title runs the story steps and the room zones, writes
  each zone's seven measurements into its folder; a full dump is written and
  verified.
- Not run on a console. What the console must say: the automatic test's table
  per improvement.

## Unreleased — Alpha 18 to Alpha 20 (automatic tours, minimap, story drivers)

Test builds between Alpha 17 and Alpha 21. Their figures are from the
built-in emulator unless they say console; Alpha 20 has not run on a
console.

Added
- Alpha 18: an automatic tour of 81 steps with loads, fights and
  cutscenes (`tour-auto.txt`). A pressed during a tour writes a diagnostic
  marked as manual while the script goes on; a tour stopped by a crash
  records the failed step and continues from the next one on the next
  start. Console: the first 191 cases of the full route took about
  2 h 17 min.
- Alpha 19: **Test everything** (START+SELECT), 399 cases over the game's
  rooms and story. Both screens are captured about every ten seconds of
  play and at each room's entry, exit and milestones; each room entry
  keeps two GPU command samples (`gpu-camera.bin`, `gpu-still.bin`); up to
  24 automatic RAM and VRAM dumps per run (`RAM+VRAM/ZONE` asks for one
  per case). An interrupted case is retried once on the next start.
- Alpha 20: story drivers for the two fights that stopped the story test:
  the west portal (case 26) holds B until the last two enemies are tied,
  and the Darknut of the Temple of Time (case 61) locks on, circles the
  shield and strikes through the opening with the game's own buttons.
  Both now finish with no draw left undrawn.

Changed (Alpha 20)
- Minimap: the paths of every visited room were redrawn every 15 pictures
  even when nothing changed. The background is reused; doors, icons and
  Link's position are still drawn at each refresh. Outside the Citadel
  with 18 rooms visited, the median refresh went from 1,030 draws and
  477.76 ms to 4 draws and 7.10 ms; the 46,656 pixel indices and 408
  palette bytes matched in all 348 refreshes compared.
- A synchronous primitive replay reads the live register bank instead of
  copying its 19,960 bytes per list; compatible sky and foliage geometry
  is packed in one pass.
- Terrain and fog passes share one selection of visible indices: 33,034
  triangles fewer over 10 paired pictures, the same pixels.
- Stars wholly outside the view are not projected or sent (81-90 % fewer
  star vertices in four night replays).
- Actors: animation tracks are prepared at load and redundant collision
  checks are skipped. The 20 archers took 11.37 % fewer ARM instructions,
  the 20 cats 4.0-5.0 %, the 24 Snowpeak bats 8.33 %; movements, events,
  random sequences and 12,546 sphere collision decisions matched.
- HUD panes without rotation build their local matrix directly (weighted
  instructions per matrix 695.84 -> 102.90 on the console's recovered
  data, the same 48 bytes in all 15,574 entries).
- GPU list captures are written by the SD thread; the next picture goes on
  while they are written.

Fixed (Alpha 20)
- Three draws left out in Alpha 19: the Lakebed slime's depth pass now
  follows the model's own entry decision, and the ice room keeps projected
  coordinates whose divisor is negative over the whole primitive.
- End of a tour: the input and SD threads could exit before the main
  thread asked for their handles, which lost the last capture and the
  timing CSVs. Both handles are taken before the stop signal.

Measured
- Emulator, the same 18 field rooms as Alpha 19: 13.01 -> 18.24 FPS
  (p95 293.00 -> 83.76 ms); outside the Citadel 11.71 -> 23.33 FPS.
- Console, Alpha 19: 253 of 399 cases complete; 14,369 of 30,329
  capture-free pictures over 50 ms; manual play in Ordon 15.03 FPS.

## Unreleased — Alpha 17 (repeated models drawn together)

Changed
- Instance batches: the rope bridge (OBJ_BRG: 23 planks, 46 knots, one model
  data per kind) and the monkey cage bars (OBJ_SO) run `calc()` per model but
  enter one carrier per kind with the light set once
  (`mDoExt_nativeInstancesUpdateDL`). The carrier draws up to 8 models per
  draw: their matrices in GX slots 0..7 (made as J3D makes them) and a merged
  list with a matrix index in front of every vertex (`J3DNativeInstances.h`,
  `J3DShape.cpp`). The 24 rope line materials with the same texture, colour
  and tevStr are one strip. The census on F_SP104 shows the bridge's matrix
  groups going from 69 to 2 per picture.
  - Refusals (the original per-model code runs instead):
    - a material animation track that is on (dRes gives every loaded
      material an empty `J3DMaterialAnm`, which does not refuse);
    - light types 9/10;
    - the parts rule;
    - skinned, deformed or callback models;
    - z-sorted lists.
  - Switch: `batch-instances.txt` with `0` (original) or `v` (verify: every
    model also builds its own differed lists and compares them byte for byte).
- Measured in the built-in emulator, real speed, pictures 300-900:

  | Scene | Alpha 15 | Alpha 17 |
  |---|---|---|
  | F_SP104 spawn | 56.5 ms (17.7 FPS) | 40.2 ms (24.9 FPS) |
  | Epona ride | 50.7 ms (19.7 FPS) | 38.0 ms (26.3 FPS) |
  | Epona/Ilia | 47.7 ms (21.0 FPS) | 36.6 ms (27.3 FPS) |
  | village | 84.0 ms | 86.2 ms (no change) |
  | goats | 53.5 ms | 53.9 ms (no change) |

- Checks:
  - verify: 32,629 model comparisons, 0 differences;
  - bridge view (F_SP104 1 5): on against off differs less than off against
    off (run-to-run sway);
  - 8-zone gate complete.

## Unreleased — Alpha 16 (flicker, exit crash, console GPU time)

From the owner's 15 Alpha 15 dumps and a Luma crash dump.

Fixed
- 2D and water flicker: with the overlap, `CommandProcessor::adopt` refused on
  the worker while the game thread recorded a J2D material (the material memo),
  so queued shapes and runs were dropped silently (dump 014: 7,272). `adopt`
  now refuses only on the recorded processor; log `queued draws not drawn 0`.
- Exit abort and kernel crash at power-off/HOME: devkitARM's libstdc++ keeps one
  process-wide `__cxa_eh_globals` (no TLS keys), so the six workers' concurrent
  `ThreadExit` unwinds in the shutdown barrier corrupted each other and
  `unwind_phase2` aborted; `_exit` then unmapped the heap under live workers.
  `__cxa_get_globals` is wrapped with a per-thread block (`runtime/eh_globals.cpp`,
  build check `Tools/3ds/check_eh_globals.py`); audio stops and joins first; the
  SD writer is joined.

Changed
- GPU (console): off-screen 64-triangle blocks of resident rigid draws are not
  submitted (`gpu-cull-off.txt`), and a picture's first submissions are 8/16/32
  draws (`gpu-first-part.txt`). The owner's dumps showed the PICA busy 66-77 ms
  of 80-86 ms pictures, ~0.38 ms per 1000 indices even off screen.
- GPU time per picture in frames.csv (`gpu_busy_ms` ... `gpu_jobs`), a periodic
  log line, `gpu-phases.txt` and `gpu-draw-times.txt` diagnostics and
  `Tools/3ds/gpu_jobs_report.py`.
- Dungeon logic: CrrPos is replayed for unchanged doors/pots when the input
  image and every relevant collision slot version match (`logic.txt` crrskip);
  30-zone verify tour 259,763 comparisons, 0 mismatches.

## Unreleased — Alpha 15 (drawing overlaps the next picture's logic, audio on core 3, exact logic cuts)

Built-in Azahar: 30 zones at real speed (seed `54737253`) Alpha 14 73.6 ->
about 54 ms per picture (zones under 20 FPS 23 -> 16); 8 zones (one tick per
picture) 54.8 -> 41.6 ms; F_SP104 r1 13 -> 25 FPS; Ordon village at real speed
145.6 (Alpha 13) -> 84.1 ms.

Changed
- The GX worker draws picture N while the game thread runs picture N+1's
  logic and draw phase: the painter ends without a sync, the picture's close
  syncs. A 1 MiB ring, a full ring draws only until the record fits, `retain()`
  of a held texture, font pages and the minimap palette no longer take the GPU,
  the 2D passes, HUD tape and retained screens queue as jobs, particle tables
  are const (immutable range), and `configureMainFramebuffer` returns at once
  when nothing changes. Targeted syncs before heap frees/resets, process
  deletion/creation and CPU-skinned vertex swaps. Village: 89.0 -> 67.3 ms
  (real-speed-off), 0 differing pixels against `gx-overlap.txt` 0.
- Audio mixer on core 3 when a thread there provably runs beside the caller,
  else core 2 (`audio-core.txt`: auto/3/2/1 [percent]); 0 underruns in the
  village and the ranch minigame.
- Logic, all exact (verify modes 0 mismatches; exhaustive host proofs; the
  game is not run-to-run deterministic from a boot stage because loading is
  asynchronous, so position replays cannot judge exactness):
  - actor searches by id and by profile name through tables kept where the
    actor list changes (~380 walks of ~30k nodes per village picture -> 0);
  - skin matrices: one joint x inverse-bind product per joint, not per weight;
  - integer `frsqrte` for normal floats, inline `fmaf`, exact `cM_rnd` fraction;
  - twilight mist (KYTAG12): per-tick lookups out of the per-particle loop.
  `logic.txt` switches every part (`none`, `verify`, `key=0|1|2`).
- The bottom screen shows the right release (Alpha 14 still said Alpha 13).

## Unreleased — Alpha 14 (second core, audio mixer, file-select glow)

From the owner's 18 Alpha 13 dumps: paint on the console grows by about 175 us
per draw (least squares over the session: F_SP104 r1 172 us, Ordon village
181 us), while core 2 was busy 12-30 %. Built-in Azahar, 8 zones (seed
`54737253`, one logic tick per picture): Alpha 13 59.3 ms -> Alpha 14 54.8 ms
(-7.6 %; F_SP108 -16 %); Ordon village 94.6 -> 89.7 ms.

Fixed
- File select: the selected slot's light was a hard white rectangle. Its J2D
  material warps an IA4 mask through an indirect texture, and the warp read the
  texture size from BP 0x30-0x3F, which the port's typed GX does not refresh
  for J2D (they held 304x224 from an earlier list, the mask is 72x96). The
  warp now uses the sampled texture's own size. Host test with the console's
  stale values. Same fix for the copy/erase effects and the details screens.
- An old screen-size actor rule set the "not drawn" flag, which game code
  reads (goats deleted themselves, rooms deleted actors, a door's collision
  move stopped): tiny actors now skip only their model entry.

Changed
- Audio mixer at 32 kHz, the GameCube's own rate (7 subframes, 17.5 ms
  blocks), fixed-point resampling and volume ramps, faster ADPCM decode, silent
  voices only advanced. Ranch, same scene: 23 % -> 15 % of core 2; verify
  against the float mixer: largest difference 0.027/32768, no sample over one
  step; no underruns.
- Core 2 keeps more of the drawing: the refraction particles' "frame copy
  made?" check is a conditional section in the queue instead of a sync; bloom
  and the shadow-caster start are queued jobs; the palette refresh takes the
  GPU only for indexed copy images; particles after the translucent lists are
  queued; the worker rests only after a measured 30-picture trial says it is
  faster without it.
- Display lists are parsed once into templates and replayed with live values
  (interpreted lists in the village 55k -> 10k); 0 mismatches against the
  interpreter.
- LOD: skin (envelope) matrices are made only for ticks whose picture is drawn
  (same picture). `lod.txt` holds every rule; defaults keep the Alpha 13 look.

Measured, not used (pictures exact, but slower in Azahar)
- Native packets (J3D records replayed on core 2): +14 ms per village picture.
- One draw per skinned shape (merged matrix groups): only ~8 draws saved per
  picture (each light takes palette rows), +2.8 ms.
- Cached PICA blocks with patched projection/light/texture rows: exact (95k
  checks, 0 bad) but a hit cost 134 us; +12 ms, and +12 ms again after the
  uniform/state re-send fix (p3).

## Unreleased — Alpha 13 (the owner's slow scenes)

From the owner's eight Alpha 12 console dumps (spring path 12-14 FPS, Ordon
village 8-11, ranch goat minigame 4.7, pause/save screen 5.5) and Azahar
reproductions with profiling.

Fixed
- Ranch minigame and its pause screen: the minigame timer reloaded its 12
  digit textures by name every logic tick (a lookup across every mounted
  archive plus a 2,048-record texture release under the global lock, which the
  audio mixer also waited on). The ten digit images are looked up once, an
  unchanged digit is not re-stored, texture records are chained by owner
  (O(1) release), and the DVD drive status is read without the DVD lock.
  Azahar, ranch layer 5: TIMER 5.3 ms per picture -> gone; logic 19 -> 7.7 ms.
- Spring-path sand (F_SP104 r1) far too dark: its 4-stage material (light
  texture + konst + vertex alpha, x4) was refused by the planner and drawn as a
  one-stage stand-in. New exact planner rule (register chain), host-proven
  against the GX evaluator.
- Ordon village logic: fish searched every process three times each per tick
  (now once per tick, same results); fish, pumpkins, chickens and frogs no
  longer run a water check whose result they never read. Azahar village logic
  90 -> 48 ms per picture at 4 ticks.

Changed
- Collision walks skip an object when its own root box test would reject the
  query (same test, same live box, before the virtual call): 822,525 query
  results identical on 305 scenes of real collision data.
- Per-tick profile scopes no longer carry a thread-safe static guard.

Measured, not used
- Offline merging of room geometry: the ROM's 5,486 room shapes each have
  their own material, so merging saves 14 draws game-wide
  (`Tools/3ds/model_prep.py`).

## Unreleased — Alpha 12 (zone transitions, cheaper textures and logic, native-path groundwork)

Read of the owner's Alpha 11 console run (91 zones, no crash, mean 75 ms) and
their ask: 30 FPS, native PICA rendering instead of per-frame GX translation, no
freeze after a fade, shadows kept. Measured in the built-in Azahar on 8 zones
(seed `54737253`, one logic tick per picture): Alpha 11 63.8 ms, Alpha 12 59.8
ms with the default switches (logic per tick -2 to -4 ms per zone).

Added
- Zone transitions keep the curtain closed until the zone is ready
  (`runtime/scene_transition.*`): the overlap does not send its out request
  while anything is being created or the DVD thread has work (1 s stall rule,
  10 s timeout), then the scene runs one tick per picture behind an opaque,
  frozen fader with the sound paused until two pictures in a row are steady
  (45 pictures / 4 s at most), and the game clock is reset before the original
  fade-in plays. Console Alpha 11 showed 354 + 161 + 655 ms right after the
  F_SP104 fade. `transition-hold-off.txt` restores the original reveal.
- 16-bit texture storage where it holds the same picture (`texture_gx`
  compact plans): all-opaque RGB5A3 -> RGBA5551 and full-table palettes exact,
  CMPR -> RGB565/RGBA5551 within one 5/6-bit step. Halves those images in the
  12 MiB cache; 256 slots instead of 128. `texture-compact-off.txt`.
- CMPR interior tiles decode through a per-block palette in the output format
  (exact against the pinned Aurora decoder on 2.29 M disc texels).
- Native draw groundwork, all exact under verify and OFF by default because
  they do not yet beat the original path in Azahar:
  `native-packets.txt` (J3D packets captured or built directly from J3D data and
  replayed on core 2; verify: 38,927 direct records and 272,507 shapes with 0
  mismatches), `pica-blocks.txt` (recorded shapes replayed as cached PICA words
  with patched matrix/uniform rows; verify ok 243k, bad 0),
  `immediate-fog.txt` (fogged immediate records).
- Exact TEV planner rules (`gx_pica_material.cpp`): ADDHALF, clamp-off
  intermediates, register lifetimes; operation refusals on Alpha 11 materials
  148 -> 42. Refusals now logged per rule.
- Particles: emitters with nothing on screen set no GX state; emitters of one
  resource share one setup and batch when their footprints do not overlap
  (`particle-runs.txt`).

Changed
- Game logic, exact: KCol collision data converted to native byte order at
  room load (305/305 disc files byte-identical on 2,800 queries each); small
  vector helpers inlined (no FMA on the 3DS FPU); collision walks stop at the
  last used slot; `C_MTXConcat` reads its inputs once (4 M cases identical);
  KYTAG12 compares the stage name once per tick.
- Depth peeks (sun / lens flare) only on the tick that paints: later ticks
  waited for the picture just submitted (F_SP104: 104-147 waits per 300
  pictures, 8-16 ms each).
- Geometry arena 1 MiB (512 KiB): a full arena waited for the whole GPU.
- Twilight mist: quads with the same TEV register merge into one GXBegin
  (identical pixels); the second mist pass carries C0 in the vertex colour and
  C1 as C0 x konst (red and green exact, blue within 8/255) in one draw.
- Per-tick profile scopes for collision, camera and J3D calc.

Found
- F_SP104's darkness is the original 18:00 palette (dump read byte for byte).
- Pre-converted textures in zelda.twilight would load slower on the console
  (3.5x the bytes at 0.63 MB/s); built and tested, not used.

## Unreleased — Alpha 11 (no first-time stutter)

The owner's report: on the console an action stutters the first time and
not the second, and zones stutter while they start. The Alpha 10 console run
(13 zones, seed `45704950`) named the causes; none of them was a missing
preload.

Fixed
- The test ended in zone 14 (R_SP107 room 3): the room places an actor
  whose release profile has no methods (NPC_KDK, NPC_HENNA0, PATH_LINE and
  Obj_DamCps carry `Actor SubMtd = NULL`) and creation read address 0. Such
  an actor is no longer created (`f_op_actor.cpp`), as when the map tool
  removes an enemy group; the log names it once.
- First-time stutter: the GPU guard ran the first draw of every new kind
  alone, after a GPU drain and two SD writes with flush. On the console that
  was up to 3.7 s per 300 pictures, 600 ms pictures with two new draws, and
  400-650 ms when the collection menu opened; the known-good table started
  empty with every new build, so every CIA stuttered again. Canaries are off
  by default (`gpu-canary-on.txt` brings them back); the stopped-job watchdog,
  its evidence, the transfer/shadow/HUD-tape stop classes and the learned
  skips stay. No P3D draw has stopped the PICA since Alpha 0.
- Periodic stalls: the log was written to the SD on the game thread every
  5 s (console: 27-110 ms per flush on average, up to 5 s, outside the
  picture telemetry) and the guard's session record every 60 pictures.
  Both are written by a low-priority SD writer thread now; fatal paths still
  write synchronously, and a final session record can never be overwritten
  by a late "running" one.

Changed
- The DVD thread (archive reads, Yaz0 decompression, archive parsing) runs
  on the New 3DS's second core, below the audio mixer and the GX worker. On
  the game's core it ran above the game (priority main - 2, as on the
  GameCube), so an archive loaded during play held the picture while it was
  decompressed. Completion goes through a release/acquire pair on
  `mIsDone`. `loader-core0.txt` keeps the old place.
- The log reports disc reads every 300 pictures, game thread against loader
  threads (`Native disc reads, last N pictures`), so the next console run
  shows whether anything is still read on the game thread.

## Unreleased — Alpha 10 (the second core)

The owner asked for two things: cut the per-draw cost of the 3D material and
shape packets, and run the GX translation on the New 3DS's second
application core. Alpha 10 does both. Pictures and times are Azahar's, on the
14 zones Alpha 9 was measured on (seed `54737253`, one logic tick per
picture); no console has run Alpha 8, 9 or 10.

Added
- Second-core worker (`runtime/gx_worker*`, `runtime/gx_bank_delta.hpp`,
  docs/ARCHITECTURE.md). The game thread walks the draw lists and runs the GX
  side of every packet on its command processor; each 3D shape (a J3D
  display list, or a run of primitive packets copied into the queue) is
  queued with the words of the register bank that changed since the last
  one. A thread on core 2 keeps a copy of the bank and draws the shapes with
  the same code. A sync does not wait for the queue to empty: the worker
  stops between two records and the game thread draws the rest itself.
- Work between two shapes that the game does not wait for is queued as a
  job instead of a sync: the shadow caster pass, a frame copy into an
  existing image, `GXInvalidateTexAll`.
- On by default, with guards. The worker runs below the audio mixer, which
  shares core 2, and the game thread raises it only while it waits for it;
  where the mixer leaves it under half of the shapes (Death Mountain in
  Azahar) the worker rests for a while and tries again. A fatal error or a
  GPU stop met on the worker is handed to the main thread, which ends the
  program as for its own; a start that had the worker on and ended on a
  fatal error, a CPU exception or a GPU stop leaves it off from then on
  (`gx-worker-learned.txt`). SD switch `gx-worker.txt`: `0` off, `w` on,
  `d` the same records drawn by the game thread, a `v` behind them adds the
  verify checks (docs/DIAGNOSTICS.md).
- The automatic test measures every zone once more with the worker off
  (phase `onecore`; `onecore_ms - still_ms` in `summary.csv`, printed by
  `analyze_tour.py`); the `still` phase before it keeps the worker on even
  where it would rest. The test's second and third captures come 60
  pictures later than in Alpha 9 because of it.
- Build check `Tools/3ds/audit_shared_state.py`: from the image's object
  files, every writable variable the game thread and the drawing side can
  both reach without a sync in between; one without a written verdict
  (`Tools/3ds/shared_state_judged.tsv`) fails the build. Its first run
  listed 298; 63 remain, each judged.
- `gpu-trace.txt` lists one picture's draws in the log, to find which draw
  differs between two modes; `mixer-plain.txt` and `mixer-verify.txt`
  select and check the audio mixer's paths.

Changed
- The texture registry is read by two threads: its lookups use exact
  indexes kept up to date by every registration and release (they no longer
  walk the tables, and no lookup rebuilds anything), and a registration
  becomes visible in one step.
- Per-draw costs: the GPU guard parses a single plain register write
  without its general path; texture objects, registrations and image
  identities are found through exact indexes; the checksum of an image the
  game can rewrite reads two words at a time; an archive texture kept for
  the archive's lifetime is answered from a memo.
- The audio mixer adds each voice straight into the stereo mix instead of
  clearing and filling a buffer per voice (`mixer-plain.txt` restores the
  Alpha 9 path, `mixer-verify.txt` renders both and counts differences).

Fixed (in the second core, before it shipped)
- Each of these differed in pictures between the worker on and off, and was
  found that way: the capture state of `GXCopyTex` changed before the shapes
  issued earlier were drawn; the shadow caster list was read before the
  casters were drawn; the particles asked whether the frame copy had been
  made before the refracting water was drawn, and left the ripples around
  Link out (Ordon Spring).
- The learned switch-off did not trigger after a fatal error: the session
  record's word was followed by a colon. The guard's host test now reads
  every record format.
- The first Alpha 10 gate found the `onecore` measurement wrong at real
  speed: the worker had started a rest during the phase before `still`, so
  `still` and `onecore` both measured it off (Ordon Village: -1.3 ms "gained"
  where the worker saves 9 ms). `still` now suspends the rest.

Tests
- `Tools/3ds/test_gx_worker.py`: bank deltas against a real command
  processor, the queue in deferred and threaded mode (ASan/UBSan and
  ThreadSanitizer), jobs, copied runs, a sync after every shape, and a
  watchdog that turns a stuck queue into a failure.
- `test_gx_lookup.py`: 6,000 random registrations, releases and aliases with
  every answer checked against a walk of the table.

Performance (Azahar, 14 zones, ms per picture)
- Alpha 9 80.4; Alpha 10 with the worker off (the per-draw cuts alone) 78.1
  (-3.0 %, every zone -1.7 to -4.1 %); Alpha 10 as shipped 71.1 (-11.6 %,
  12.4 to 14.1 pictures per second). Eleven zones gain 7 to 20 % over
  Alpha 9; in Death Mountain, Zora's Domain and the Bulblin camp the audio
  mixer leaves the worker too little of core 2, it rests, and those zones
  keep the -3 %.
- A draft that left the worker above the mixer reached 63.3 ms over three
  zones but the mixer missed blocks; that was a bookkeeping error and is
  gone. Taking the mixer off core 2 (core 1) is the next step for those
  zones: the core probe at the end of the automatic test measures what core
  1 gives on a console.
- At real speed (as on a console), worker off -> on: Ordon Village 67.6 ->
  56.3 ms, Faron Woods 78.1 -> 63.8, Ordon Spring at night 100.7 -> 86.9,
  Lakebed: Morpheel 132.7 -> 116.8, Death Mountain 100.0 -> 98.1. The
  35-zone plan at real speed: Alpha 9 83.9 -> Alpha 10 78.5 ms (31 zones
  ok in both).
- Pictures: the worker on and off give the same three captures in all 14
  zones, pixel for pixel; the first capture is identical to Alpha 9's in
  all 14.

Not verified on a console: everything above. On a console the mixer's cost
on core 2, cross-core memory and cache behaviour and the GPU from two
threads are what Azahar cannot show; the `onecore` phase and the guards
above exist for that.

## Unreleased — Alpha 9 (the Alpha 8 water, corrected)

The owner put an Alpha 8 picture of Ordon Spring beside the Alpha 7 one: the
water was flat beside the camera, with a hard edge and a grey shape in it.
The Alpha 8 gate had measured an 18 % pixel difference in that zone and it
was written down as "calmer water" without opening the picture. Alpha 9 is
that correction and nothing else. Pictures and times are Azahar's, on the 14
zones Alpha 8 was measured on (seed `54737253`, one logic tick per picture);
no console run of Alpha 8 or Alpha 9 exists.

Fixed
- Water that shows the scene behind it (Ordon Spring, Faron Woods, Zora's
  Domain, the Lakebed Temple). Its texture is a copy of the frame projected
  through the camera. When a water mesh crossed the camera plane, Alpha 8
  divided that projection per vertex with a clamped divisor, which reads the
  border of the copy: one flat colour over every such triangle (all 990
  water draws of the Ordon Spring run). A projection whose divisor is the
  clip w times a positive factor is now proved from the draw's matrices, once
  per draw, and left to the PICA per pixel: the rasteriser clips at the near
  plane before any pixel divides. `camera-divisor-off.txt` restores the
  Alpha 8 division.
- The distortion of warped water changes from point to point and moves again.
  Alpha 8 replaced the warp of a GX indirect stage by one constant per mesh.
  The warp is now that constant plus what the warp map adds at each vertex:
  the CPU reads the map at the vertex (nothing else of the vertex runs on the
  CPU) and the number travels in the record's second texture coordinate,
  which these materials leave unused, so the vertex layout the console
  already draws is unchanged. The shader adds it to the units the stage
  warps, times the projection's divisor for the projected one. Against the
  Alpha 7 pictures (CPU vertex route) the first picture of each of the 14
  zones differs in 0 pixels in twelve and in 5 and 8 pixels of 96,000 in
  Faron Woods and Ordon Spring; Alpha 8 differed in 18.2 %, 2.6 %, 2.0 % and
  0.2 % of the pixels in four of them. `vertex-warp-off.txt` restores the
  constant alone.
- The Alpha 8 record said the 2 % difference in Faron Woods came from the
  flowers lit in the combiner. It was the water as well: with the warp
  corrected that zone is 5 pixels from Alpha 7.

Performance (what the correction costs, and what keeps it small)
- The mean of the 14 zones is 80.4 ms per picture (Alpha 8: 79.9, Alpha 7:
  145.4). The six zones with warped water cost 0.3 to 1.7 ms more than in
  Alpha 8, the other eight 0.1 to 0.3 ms.
- The map read at a vertex is an all-integer bilinear sample (about 110
  instructions; the first version took 530): the coordinate is kept in turns
  of the map, so the wrap is the overflow of a 32-bit sum.
- Warps that stand still are copied. In three Lakebed Temple rooms 95 to
  99 % of the warped vertices get the same numbers picture after picture; a
  static mesh keeps them with the plan they were read under
  (`warp-repeat-off.txt` reads every time).
- A draw whose records are decoded into the frame's geometry arena returns
  the part of its reservation they do not fill (60 bytes a vertex were
  reserved for records of 32). Warped water is decoded every picture and had
  filled the 512 KiB arena in one Lakebed room, which waits for the GPU in
  the middle of the picture (`arena-shrink-off.txt`).
- The vertex decoder's field passes and readers are always inlined. Adding
  the warp pass made the compiler stop inlining them, three times in three
  different places, at 0.5 to 1 % of a picture in every zone.
  `Tools/3ds/check_hot_inlining.py` now fails the build when the linked
  image holds one of them as a function.

Tests
- The test of this path on the real draw adapter
  (`gx_indirect_hookup_test.cpp`) had not linked since Alpha 8. It is
  repaired, covers the camera projection and the per-vertex warp, and runs
  with the standard runner (`Tools/3ds/test_gx_indirect.py`).
- Host research runners: 73 of 113 pass, the same 40 fail as on the Alpha 7
  tree.

Not verified on a console: the projection divided per pixel with vertices
behind the camera, the per-vertex warp, the arena return and every time
above. Each has its switch (docs/DIAGNOSTICS.md).

## Unreleased — Alpha 8 (after the Alpha 7 console run)

The Alpha 7 console run (New 3DS, 56 zones of the random test, seed
`54737253`) ended in zone 57 with a crash and gave the first timing of that
build on hardware: 100 ms per picture on average (10 pictures per second),
62 ms of it painting. Its log also carries the named time parts of 118
profiled pictures, so the costs below are ranked from the console, not from
the emulator. Every "after" figure is Azahar time on the same zones with one
logic tick per picture (`real-speed-off.txt`); no console run of Alpha 8
exists yet.

Fixed
- The crash of the console run. Part of the game logic lives in the scene's
  draw function (collision pass, moving backgrounds, particles, the frame
  counter). With real-time logic a picture carries several logic ticks and
  that function ran once per picture, so colliders of actors deleted between
  two ticks stayed registered and were read after their memory was reused.
  That logic now runs on every tick (`dScnPly_LogicOnlyDraw`), and an actor
  removes its colliders when it is deleted. In the zone that ended the run,
  131 stale colliders per run became 0.

Performance
- CPU vertex route. On the console the draws that the GPU routes refused cost
  14.8 ms of a picture on average and 100 to 190 ms in the worst zones. Most
  of them now stay on the GPU:
  - Warped water: every indirect warp takes the constant-offset GPU route
    (Alpha 7 took it only when the result was exact). Non-linear GX fog goes
    through a ramp texture, positions with two components are accepted, and a
    projected unit crossing the vertices divides per vertex with a clamp
    instead of leaving the route. Lakebed Temple room 2: 317 to 81 ms per
    picture. `indirect-constant.txt` = `0` restores Alpha 7.
  - Environment maps on skinned models (Magic Armor, the Lakebed creatures,
    Morpheel): J3D gives every bone its own texture matrix and each vertex
    selects it. When all of them are one matrix after the bone's normal
    matrix, which is checked for every bone of every draw, the shader reads
    the normal it already transformed. A Lakebed Temple room went from 259 to
    116 ms per picture; `mt-paired-texgen-off.txt` restores the CPU route.
  - Texture coordinates outside the compact range: float coordinates beyond
    32 repeats and U16 ones above 32767 are stored with fewer fraction bits
    (1/256 of a repeat or coarser instead of 1/1024) instead of refusing the
    draw. Ordon Spring had 90 such strips a picture.
  - Vertex formats with attributes no plan reads (TEX2 to TEX7, a second
    colour) are decoded; they were refused.
  - Flowers: the batched draw used two colour channels (the lit colour times
    the colour of the leaf vertex). The PICA rasterizes one, so they were lit
    on the CPU: 46 ms of a picture in a Faron Woods room. On the 3DS the
    batch uses one channel and makes the same product in the combiner; Faron
    Woods rooms went from 120 to 92 and from 170 to 109 ms per picture.
  - 3D lines (reeds, ropes): all the lines of a material are one triangle
    strip, tied by repeated vertices, instead of one strip and one draw per
    line (Ordon Spring: 95 strips a picture became 25).
  - Materials whose texgens read three texture coordinate sets (a lit cellar
    floor in Kakariko, 2,080 vertices: 38 ms of a 65 ms picture on the CPU)
    are drawn from 36-byte records with the third set beside the second;
    that room went from 65 to 41 ms per picture.
    `mt-third-coordinate-off.txt` restores the CPU route.
  - Reverse exponential fog on unlit materials that leave the vertex alpha
    unread (two or three draws a picture in Faron Woods and Ordon Spring)
    takes its curve from the fog ramp texture instead of the CPU vertex
    route (`fog-alpha-ramp-off.txt`).
  - Indexed vertex arrays stored in the console's byte order (the volume of
    the simple shadow, one or two draws in every picture) are converted while
    decoding instead of refusing the draw (`swapped-arrays-off.txt`).
- Vertex decoding of draws that change every picture (flowers, grass, ropes:
  4,000 to 7,000 vertices a picture outdoors, 11 to 20 ms of it). The decoder
  makes one pass over the vertices per attribute, so a format is chosen once
  per draw and not per vertex; it reads each attribute where it lies, in its
  own byte order, rounds without a library call per value, and converts the
  small tables that grass and flowers index (float normals and coordinates)
  once per draw. A grass vertex went from 2.05 to 0.54 microseconds.
- GX vertex calls. Every `GXPosition3f32`, `GXColor` or `GXTexCoord` went
  through the complete command stream write, about 2 microseconds a call. A
  value that only adds to the primitive being collected is now appended
  directly (`CommandStream::writeValue`), for every caller: weather sprites,
  particle trails, 2D pictures and text. The 1,200 stars of a night sky
  (7,200 calls a picture) and the corners of each particle are also written
  in blocks.
- Menus and HUD (file select ran at about 5 pictures per second on the
  console). A 2D screen is fingerprinted from everything its panes read; an
  unchanged screen replays the PICA command words of its last recording and
  the register words that recording changed. A screen that keeps changing is
  split: runs of unchanged sibling panes are recordings of their own and only
  the panes that move are drawn. Images the game can rewrite (item icons, the
  minimap) enter the fingerprint with a checksum of their pixels. File
  select: 105.5 to 33.8 ms per picture, the same picture pixel for pixel in
  seven captures. In play the HUD tape of Alpha 7 (one recording of the 2D
  pass every second picture) stays on and the retained screens work inside
  its recordings. `screen-tape.txt`: `0` off, `v` verify (draws as well and
  compares the command words). See
  `Source/platforms/3ds/runtime/screen_tape.hpp`.
- Vertex data of batched draws (flowers, 3D lines) is written to the GX
  stream in blocks, as the grass batch already did: a vertex call per value
  cost about 8 ms of a picture for 2,100 line vertices.
- Archive textures asked for again get their answer from a memo (1.4 ms of a
  picture in 3D zones); the texture object, image and token lookups probe two
  places instead of scanning the table when the first is taken.
- `-fno-math-errno` for the platform layer and the game libraries.

Added
- A first, incomplete picture rate lock (`picture-rate.txt`, off without the
  file). The game speed has not depended on the picture rate since Alpha 1
  (30 logic steps per second of real time). The file spaces the start of
  the pictures by a whole number of display refreshes; each picture is still
  presented when its painting ends, so the rate on screen is not steady yet
  (Azahar, one zone at 12 per second: starts 83.6 ms apart, pictures 67 to
  117 ms apart). A steady lock needs the wait before the presentation and
  rates that are a whole number of logic steps (30, 15, 10).

Automatic test (START+SELECT)
- When every zone has run, the bottom screen shows TESTS FINISHED with the
  zones run and failed, the test time and the folder of the results. After 15
  minutes without a button or a touch the console powers off (shutdown
  notification, then PTM); any input keeps it on. `tour-options.txt`
  `hold=` sets the seconds (`0`: no screen, no power-off).
- A menu phase: the collection screen is opened and closed in every zone, with
  its own picture (`shot3.bmp`) and times.
- A probe at the end, after the results are on the card: how fast a busy
  thread runs on cores 1 (at 30, 50 and 80 percent), 2 and 3 against core 0,
  what a GSP request costs meanwhile and what a cache flush costs through GSP
  and through the kernel (`core_probe_*` lines of `tour.txt`; `probe=0`
  leaves it out). The next step, GX translation on a second core, needs
  these numbers from a console.
- Zone reports carry the CPU-route gates and reject codes, the retained
  screens and their panes, battery level and charger state.

## Unreleased — Alpha 7 (after the Alpha 6 console run)

Measured in Azahar on the first 8 zones of the console's random plan (seed
`0e7bc814`), mean of the 7 zones that ended normally in every run: 159 ms per
picture in Alpha 6, 133 after the first batch below, 121 after the second and
108 with the HUD tape. This is emulator time; console gains are modelled, not
measured. The numbers and the per-scope profile are in
`Build/alpha7/wave1-azahar-measurements.md` (local, not in the repository).

Performance
- Audio mixer (core 2): a managed thread that finds a mutex taken now waits on
  the lock word and is woken by the unlock, instead of retrying in 1 ms sleeps.
  The mixer holds the JAS lock only around `updateDSP`; voice rendering, PCM
  conversion and the cache flush run outside it. The per-subframe cache
  invalidation of the DSP channel table (CPU-only data, 600 kernel calls per
  second) is skipped.
- GPU command arena 256 KiB → 1 MiB. The hardware build never received the
  512 KiB the code asked for: that request depended on `DUSK_PICA_GAME_DRAW`,
  which is off in that build. Arena reclaims (each one a full GPU drain, half
  of all frames on the console) fell to zero in Azahar. `gpu-arena-256k.txt`
  restores the old size.
- GPU waits poll every 100 µs for their first 2 ms instead of sleeping 1 ms.
- The dynamic textures the game re-decodes every frame (the minimap) no longer
  wait for the whole GPU after the per-frame `GXInvalidateTexAll`. Storage last
  bound in an earlier frame is rewritten in place; storage bound in the
  current frame gets a spare (at most 4 spares, 1 MiB in all).
- Static geometry with a compact matrix palette is cached and replayed like
  other static batches. The static geometry pool is emptied when a stage
  changes, not in the middle of play when it fills up. The resident index pool
  grew from 256 KiB to 1 MiB: it filled up to five times per zone.
- Texture coordinates generated from the normal (environment maps on swords,
  bottles, the bow, Freezards; about 540 disc materials) run on the
  multi-texture GPU shader instead of the CPU vertex route
  (`mt-normal-texgen-off.txt` restores the CPU route). The CPU route itself
  normalizes with one square root and unrolls its matrix products.
- Snow flakes wholly behind the camera or wholly past a scissor edge are
  skipped before `GXBegin` (the GPU discarded them anyway).
- Minimap paths: inside the map's merge scope, line strips, lines and points
  become one line list and one point list.
- HUD: `J2DMaterial::setGX` can be replayed from recorded register writes
  (`material-memo.txt`: `0` off, `v` verify). The hit rate is still low.
- The log is copied out of its ring under the lock and written to the SD
  outside it, at most every 5 seconds, 32 KiB per write.
- HUD tape: the 2D pass over the picture (hearts, buttons, minimap) was more
  than a third of the painter with no single hot spot. It is now translated
  every second picture; the picture in between runs the PICA command words of
  the last recorded pass again, so the PICA draws the same HUD with the same
  blending and the game's 2D lists are not walked. The HUD is then at most one
  picture old. Full-screen menus are too large for the store and are drawn in
  every picture. `hud-tape.txt` holds the pictures per recording (`1` = every
  picture as before, `2` default, up to `8`). See
  `Source/platforms/3ds/runtime/hud_tape.hpp`.
- Immediate draw records: choosing the slot for a new record no longer empties
  it. A draw that ends without a record used to cost another draw its record
  (5 to 12 evictions a picture). A new record replaces the same draw's stale
  record first, then the record unused for longest.
- Native shape replays plan less: the projection and fog plans are kept while
  the registers they read stand, and a replay finishes the record's uniform
  block in place (`native-lean-replay.txt`).
- HUD immediate draws: an unchanged draw copies its previous vertices, and
  the lookup key is kept while the state epoch stands
  (`immediate-shortcuts.txt`).
- Draw submission: uniform rows are compared as words, the attribute layout
  and the vertex buffers are sent only when they differ from Citro3D's copy,
  and the frame is handed to the PICA in parts of 64 draws instead of 24
  (`gpu-chunk-draws.txt`).
- The typed TEV setters make one masked write instead of two, the native state
  key is kept as an incremental hash of the register bank (`state-hash.txt`),
  and the J2D material memo covers more materials and gives up on the ones it
  keeps refusing.
- GPU guard: the command parse is about twice as fast with the same
  signatures; the known-good table holds 12,288 signatures and no longer
  forgets them in a session.
- More draws stay on the GPU: formats with only a position, lit meshes whose
  matrix palette overflowed (drawn as runs of triangles, `palette-split.txt`),
  additive water layers with two alpha tests (`alpha-union.txt`), and draws
  whose only fallback is the TEV stand-in or the relaxed alpha test are
  recorded like other static shapes (`fallback-records.txt`).
- TEV planner: sums of three and four terms are translated with the combiner
  buffer (`tev-sum-rules.txt`). In the 8-zone run the `equation` stand-ins fell
  from 10,726 to 0.

Fixed
- Zone 84 of the Alpha 6 test ended the game: the mirrored night-sky stars
  (F_SP103 and F_SP127 at night) made one triangle list larger than the
  64 KiB immediate scratch. The stars are now drawn in lists of at most 3,600
  vertices, and the command stream splits any fixed-count list of independent
  primitives at a primitive boundary.
- Water shine (material MA09, used in 26 game stages) was drawn black or
  opaque. It now translates
  in 5 PICA stages, which leaves the sixth for its fog. Other TEV forms that
  Alpha 6 replaced by a one-stage stand-in are translated too: divide-by-2
  scale, clamp off on the last stage, signed D, and the GX compare operations.
- Dungeon minimap door, chest, key and boss icons were missing: their GX
  compare pass is translated.
- Darkhammer's room (D_MN11B room 49) was mostly black: 844 draws whose
  channel reads a vertex colour the format does not carry were refused. They
  are drawn with white, as Dolphin does (the console reuses the last colour
  sent, which depends on the draw order).
- Warp maps in RGB565, RGBA8 and CMPR are accepted by the per-vertex indirect
  route (the Snowpeak iron ball was not drawn).
- Frame copies smaller than their texture repeat their last row and column
  into the padding, so bilinear samples at the edge no longer read black.
- A full dump taken on the title screens read the cutscene camera through a
  demo object that exists only inside a play scene (a null read). The check
  is now made first; the same call in this cycle's scene-change log was
  caught by the title gate before any build left the machine.
- Clip-disabled draws on the multi-texture GPU route get the depth clamp
  their single-texture equivalents had (sky, weather, backdrops).
- Particles could show another texture after a room change: the textures of a
  particle scene heap are released before the heap is destroyed.
- Frame-copy ("refraction") particles are drawn in frames where the frame
  copy already exists, with a sway in place of the warp
  (`refraction.txt`: `0` left out as in Alpha 6, `3` always).
- A fatal error now records itself in the GPU session file, so the next start
  no longer reports "switched off or frozen".
- A thread join that timed out counted as finished (the kernel's timeout code
  passes `R_SUCCEEDED`). Latent: never seen in a log.
- `abort`, `exit` and `_exit` ended the process without a word; they now log
  their caller first.
- Random test: the fishing rod is given; Link keeps at least three hearts and
  his health is restored at every phase, and a zone where he dies anyway is
  reported as `died`; start points inside events are avoided; every scene
  change during a zone is logged with its exit and caller; dump folders carry
  the zone number; the elapsed time survives a restart.
- `CalcDivideInfo` log lines are rate-limited per message (9,049 lines in one
  Alpha 6 run).

## Unreleased — after the Alpha 5 console run

Added
- Random automatic test (the default START+SELECT mode): 94 rooms drawn from
  every stage in a shuffled order, outdoor stages as the wolf one time in
  four. Each zone gets its own random state from the plan seed: clothes,
  sword, shield, the items on X and Y, hearts and health, rupees and time of
  day. The seed is written to `tour.txt`, the plan to `zones.csv`, and each
  zone's state to its `report.txt` and to the L+R+A dump note;
  `tour-options.txt` `seed=` replays a plan.

Fixed
- Using an item whose model the game reads from ARAM into Link's item heap
  (the slingshot was the first found, by the random test) ended the game:
  that heap is a solid heap, and J3D texture retention only knew archives
  and expandable heaps. It now takes the live extent in solid heaps; an image
  with no bounded storage is left out (its draws counted) instead of ending
  the game. A new texture also drops owner records left at its address by a
  heap freed without destructors, so an item never shows the previous one's
  image.
- Models lost all their textures after several stage changes (Link drew
  as a floating sword in the eighth zone of a random test): destroying a GX
  texture object left its packed address slot taken, so the table filled
  with stale slots while reporting a fifth in use, and new objects were
  refused without a report. `gx_lookup_test` now destroys a full table and
  fills it again at new addresses.
- A particle texture number past the emitter's list (only asserted by the
  original) read address 0x48 through a null texture entry, a fault on the
  console; the load is now skipped and reported.
- Wolf form was lost when a test zone resumed after a restart.
- A test travel changed the save (empty save, equipment, form, time) while
  the previous scene's Link was still drawn during the fade. With random
  clothes this ended the game: Link created in the Zora Armor drew the Magic
  Armor's animations, which he had never loaded. The state is now applied
  when the next play scene starts, after the previous one is deleted.
- The model-shadow pass replayed pointers into the frame geometry arena even
  when the arena had been reclaimed (and refilled) since the scene draw:
  nearly once per pass in the opening cutscene (measured in Azahar). Such
  replays are now left out. The console stopped in this pass twice.
- The automatic test (START+SELECT) started on the warning screen never
  warped: those scenes wait for A and the test ignores the pad. It now
  presses A once a second until the warp is accepted.

Changed
- A stop in the model-shadow pass makes the next start use blob shadows
  (model shadows stay the default; `shadows.txt` overrides).
- The GPU guard no longer asks the next start to run every draw alone after
  an unexplained stop (that start played at 1.4 pictures per second); the
  stopped list is recorded for offline decoding instead. A hand-written
  `gpu-isolate.txt` still selects that mode.
- The guard recognises every command list queued during the model-shadow
  pass, not only the one that switches the colour target.

## Unreleased — HUD and menus on 3DS, model-shadow pass

Fixed
- HUD minimap visible during cutscenes on the console: its alpha was never
  written on 3DS (the original line is removed for every `TARGET_PC` build
  and the desktop replacement is excluded on 3DS), so it kept heap contents.
- Same gap in the options menu (an uninitialised index used as an array
  index; frozen animations), the letters menu (never opened, closed or slid),
  the explanation window (its open/close counters never advanced), the item
  message box (no animation, no box alpha) and the name-entry cursor.
- Console GPU stop in the first model-shadow pass: casters are drawn with a
  position-only shader (`gx_caster.v.pica`) that reads no scene state, with
  texture units off, in their own command lists.

Added
- GPU guard: a stop in a list that renders into the shadow image is recorded
  as `shadow-stop`; the next start keeps blob shadows instead of running every
  draw alone.

## Unreleased — console test fixes and source cleanup

Fixed
- Cutscene cameras and other file-backed enums: the tree is built with
  int-sized enums; SDK structures whose layout depends on it are read through
  `runtime/ctru_abi.hpp` and checked at build time.
- First gameplay picture on the console: render targets are read back by the
  CPU from VRAM instead of the transfer engine.
- START+SELECT from the title no longer clears the title scene's memory pools.
- Saves on the SD card: the container is replaced as a whole file; the empty
  save left by earlier builds is removed.
- The L+R+A dump no longer reads GPU hardware registers (that read froze the
  console).
- Black presentation between scenes no longer uses an SDK inline that reads
  render-target fields at the wrong offsets.
- Host test runners: the substitutes and fixtures of eight research runners
  follow the current runtime again (six-attribute compact vertices, the
  hardware clip guard, the GPU guard, the multi-texture default route, F32
  texture coordinates as fixed point); two no longer need private baselines.

Added
- Real-speed game logic: 30 logic steps per second of real time, up to four
  per picture.
- Console GPU guard: new draw kinds run alone once, hang records with the last
  GPU jobs, transfer-stop fallback levels, per-build learned state.
- Bottom-screen developer console, START+SELECT automatic multi-zone test,
  frame telemetry, and one folder per L+R+A dump with screenshots and a
  readable state report.
- Native bloom and model shadows drawn with PICA-native passes.
- Tools: `check_ctru_abi.py`, `check_pica_shader.py`, `gpu_hang_report.py`,
  `pica_list_decode.py`, `pica_shader_disasm.py`, `analyze_tour.py`,
  `generate_zone_table.py`.

Changed
- GX sync calls are ordered on the GPU instead of waiting for it.
- An oversized real-shadow request (the title's wall of light) is skipped.

Removed
- Closed investigations: the capture94 and FRAME76 draw captures, the
  VITAL80 log, the strict material74 mode, and the scene-creation,
  ground-creation and background-budget compile-time probes.
- Four functions with no caller and an orphan test source no build compiled.

No release, tag or binary is published. Console results are recorded in
[Verification status](docs/STATUS.md).

## Unreleased — PAL input and GX compatibility fixes

- Accept European/PAL revision-0 (`GZ2P01`) data alongside USA revision-0
  (`GZ2E01`) in the packer and disc reader without relabeling original data.
- Preserve game/maker IDs in new save metadata and reject foreign ownership
  without reading, overwriting or converting the existing save container.
- Route native card permission errors through the existing non-formatting menu
  error state instead of leaving file selection busy.
- Translate supported dual-raster GX materials using independently interpolated
  RGBA colors, keeping their multiplication in the fragment combiner.
- Preserve both lookup bindings when an untextured dual-raster draw appends a
  third fog sampler, including its separate texture-coordinate output.
- Retain ordinary two-texture rendering when raster-1 alpha is unobserved;
  alpha tests, blending and alpha writes keep their real dependencies.
- Add regional data/save regressions, full-color adapter checks and an asset-free
  GPU probe; repair the archive test harness's Linux worker linkage.
- Keep the unfinished native-model renderer default and performance work separate.
  These fixes target `DUSK_PICA_GAME_DRAW=OFF`; no hardware 30-FPS claim is made.

## Native renderer checkpoint — 2026-10-29

- Add the standalone direct Citro3D/PICA200 engine, six vertex shader variants,
  resource lifetime/budget contracts and native model/scene submission.
- Include offline geometry, texture, material, sampler and pose conversion tools,
  native bank/envelope readers and original source identity checks.
- Connect actual game model packets, resource identity, shared frame lifecycle,
  palette gather and selected high-level camera publication. Complete live
  material/environment input, UI/effects and full-game migration remain pending.
- Add synthetic renderer/converter/format/shader tests and complete the missing
  camera test dependency. Replace a machine-specific model-plan SDK include path.
- Document implementation boundaries, build/test commands, source ownership,
  the ten-step roadmap and the native architecture decision using Code Atlas.
- Extend read-only source CI with five SDK-independent new-native conversion
  and bank-format suites.
- Keep prepared native game banks ignored and retain GitHub's existing owner
  documentation changes while reconciling the source histories.

This is unfinished source work. No playable binary, hardware validation or
performance improvement is claimed.

## Historical initial source publication — 2026-10-25

- Publish the current New3DS platform layer, shared engine changes and Aurora
  adaptations based on Dusklight v2.0.1.
- Include pinned dependency source, native fixtures, PICA programs, open-source
  audio component and the current development tools.
- Add a consistent project README, documentation index, architecture, build,
  configuration, data, testing, compatibility, diagnostic and provenance guides.
- Add an explicit public build helper, reproducible synthetic host checks and
  a tracked-file publication check.
- Replace five machine-specific SDK paths in research tools with explicit
  `DEVKITPRO` / `DEVKITARM` configuration.
- Keep generated packages, game inputs, saves, captures and private engineering
  records outside public Git.

No release, prerelease, version tag, installation QR or end-user binary is created
for this milestone. Full-game and physical performance acceptance remain pending.
