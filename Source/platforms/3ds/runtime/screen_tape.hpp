#pragma once
#include <cstddef>
#include <cstdint>
// Retained 2D screens (Alpha 8). A menu or HUD screen is a J2DScreen: a tree
// of panes drawn one quad at a time through the whole GX path (material
// setters, register bank, state key, record lookup, vertex decode, Citro3D).
// The file select screen draws about 600 quads that way: 112-116 ms of a
// picture in Azahar, 5 pictures a second on the console (Alpha 7), with the
// time spread over every layer (PC profile, 940 samples: register writes
// 13 %, texture retention 10 %, memory copies and fills 14 %, GPU guard 5 %,
// vertex decode 5 %, Citro3D 9 %). Most pictures of a menu draw the same
// screens again unchanged.
//
// J2DScreen::draw therefore asks first whether the screen changed. It walks
// its pane tree and mixes into a fingerprint everything the draw would read:
// the bytes of each pane object, of each material with its blocks and texture
// matrices, of each texture and palette object, the text of each text box,
// the graf context and the GX mode registers no pane sets (J2DScreen.cpp).
// Then:
//  - a screen whose fingerprint equals its last recording's: the PICA command
//    words of that recording are sent again, the register bank receives the
//    words that recording changed, and the pane tree is not drawn;
//  - any other screen is drawn as before, and its command words are kept.
// A recording is self-contained in the same way as the HUD tape's
// (hud_tape.hpp): every Citro3D state group is marked changed before its
// first draw and after a replay, and its vertices live in a buffer frame
// begins do not reset.
//
// P42 (I-HUD-6): a replay leaves the bank a fresh draw would leave. A
// recording is kept under gx::screenBankKey of the bank before it (the state
// hash plus every other register word; not the XF matrix memory) and found
// only under the key of the bank as it is now; the XF words its draw wrote
// (whole words, matrix memory included) are tracked and replayed even when
// they kept their value.
// Before P42 a replay over another bank missed: words a pane wrote with the
// value they already had; the bits a pane did not write of a word it changed
// in part (a masked BP write, a read-modify-write of a CP word); and the
// matrix index, which a replay always set to the recording's
// (tests/hud_rows_bank_test.cpp). The screen's own closing state
// (J2DScreen::draw) is always executed for real.
//
// P19 (I-HUD-16): a recording's first draw sends every Citro3D group whole,
// so its words also held state no pane reads and no key covers: the normal
// rows of the multi-texture route (the 3D scene's last normal matrix) and the
// blend constant (the last faded actor's opacity). Both are fixed at the
// source: zero normal rows for draws that read no normal
// (gx_rigid_vertex.hpp), the constant zero at each recording's start
// (gx_pica.cpp resetPicaBlendConstant). Neither ever reached a pixel.
//
// A recording is not kept (the screen is simply drawn every picture) when a
// texture it binds can be rewritten by the game and its content is not part
// of the fingerprint, when a pane has a type other than the eight J2D classes, when the command
// span moved while it was made, when a copy or a target change happened in
// it, or when it does not fit the store. Kept recordings are dropped when
// texture storage was retired or re-housed, when the resident geometry pools
// were cleared, when the target changed or when their geometry buffer is
// recycled.
//
// A screen that keeps changing (a pulsing cursor, a counter) is split: the
// child subtrees of its root pane become recordings of their own, and a child
// that keeps changing is split again, so that only the pane that moves is
// drawn in every picture (J2DScreen.cpp). A pane with no children that keeps
// changing rests: it is drawn without recording for a while.
//
// Alpha 25, with the painter's draws queued for the second-core worker
// (gx-overlap.txt 2): a recording no longer syncs with the worker first (the
// game thread then drew every shape still queued, 5.9 ms a picture in the
// owner's dialogue zone). The screen is drawn as queued runs between two jobs
// and the thread that draws keeps the words; the game thread keeps the bank
// words and learns at the next frame begin whether the recording was kept
// (features::Id::screenJobs, screen_tape_ctru.cpp jobBegin). A kept recording
// notes what its words read (screen_tape_scan.hpp) and is dropped only when a
// storage it may read was given up or a buffer it reads is outside its own
// geometry buffer, not on every texture or pool event (features::Id::
// screenKeep). Screens whose fingerprint holds a rewritable image keep the
// synced recording.
//
// Alpha 26: no screen is left out of a picture for a storage event that does
// not touch it. A queued replay refused on the drawing side left its screen
// out of that picture (the game thread had skipped the panes): story step 018
// in the emulator, 10 refusals in one cutscene, and the HUD tape refused 4.
// The causes: a recording's images were known only as a 64-bit mask (a
// storage freed anywhere refused it in one event of four to six); recordings
// made while the keep switch was off (a measurement without it) were never
// noted and so could never be vouched for; the HUD tape required that no
// storage at all had changed; and a replay never counted as a use of its
// images, so under memory pressure the cache evicted exactly those first.
// Recordings now list their image addresses (screen_tape_scan.hpp), are
// always noted, the HUD tape follows the same rule (hud_tape_ctru.cpp), and a
// replay counts as a use (gx_texture_pica.hpp gxTextureTouchSlot). The report
// line "queued replays refused N (images unknown/log short/image given
// up/pools/room/words ...)" and "Native HUD tape replays refused by ..." say
// why, if one still happens.
//
// SD switch screen-tape.txt (developer_script.cpp): 0 off (Alpha 7), 1 on
// (default), v verify: a screen that could be replayed is drawn as well, and
// the two command runs are compared word for word (counts in the report).
// In verify mode every recording starts from zeroed Citro3D uniforms, one
// fixed texture on every unit and default combiner stages: a recording sends
// all of them, and the ones no pane of the screen sets would otherwise carry
// whatever the 3D scene left there and differ from picture to picture.
namespace dusk::native::gx { struct Texture; }
namespace dusk::native {
enum class ScreenTapeMode : std::uint8_t {off, on, verify};
// For a screen's fingerprint: the content checksum of an image the game can
// rewrite (an item icon copied to the heap, the minimap). The image is then
// known to this picture's fingerprints, and a recording that binds it is
// kept: its fingerprint changes with the pixels. False when the image cannot
// be read or too many were asked for in one picture.
bool screenTapeTextureSum(const gx::Texture& texture,std::uint64_t& sum);
void setScreenTapeMode(ScreenTapeMode mode);
// Thread that draws: the texture cache slot of each image a recording lists
// (screen_tape_scan.hpp), for its replays to count as uses (the HUD tape too).
struct TapeImageList;
void findImageSlots(TapeImageList& images);
// Alpha 26 image pins (gx_texture_pica.hpp gxTexturePinStorage): every listed
// storage of the texture cache pinned; false when one of them is gone.
bool pinTapeImages(const TapeImageList& images);
// Report only (SD switch screen-walk.txt): in profiled pictures each screen's
// pane tree is walked once more without a fingerprint, timed apart (the
// report's "walk"); the 2D sections of those pictures then include it.
void setScreenTapeWalkTiming(bool on);
bool screenTapeWalkTiming();
// Alpha 15 (gx-overlap.txt 1 and 2): a screen met while the painter's draws
// go to the second-core worker's queue is drawn as plain runs without a sync
// first (off: the Alpha 14 sync, then the same plain draw).
void setScreenTapeQueuedPlain(bool on);
// gxJobScreenTape (gx_worker_sync.hpp): a queued replay on the thread that draws.
void runScreenTapeJob(const void* arguments,std::size_t bytes);
ScreenTapeMode screenTapeMode();
struct ScreenTapeStatistics {
    // inPlace: recordings that took the command words of the owner's older
    // recording instead of new ones.
    std::uint64_t begins{},replayed{},recorded{},inPlace{},plain{},volatileScreens{},refusedSpan{},refusedState{},refusedGeometry{},
        refusedSize{},dropped{},recycled{},verified{},verifyMismatches{},bankWords{};
    std::uint32_t tapes{},words{},largestWords{},geometryBytes{};
    // Indexed by DuskScreenTapeNote.
    std::uint64_t notes[8]{};
};
ScreenTapeStatistics screenTapeStatistics();
// Profiled-frame line, when a count moved.
void reportScreenTape();
// Once per frame, before the first draw: recycles the geometry buffer when a
// recording asked for it (no command list of the previous frame refers to it
// any more: the frame begin waited for the GPU).
void beginScreenTapeFrame();
}
extern "C" {
// The fingerprint of the screen about to be drawn (two 32-bit halves) and
// whether it may be recorded at all (bit 0), and whether its fingerprint holds
// an image the game rewrites (bit 1: such a recording is made after a sync,
// the other ones by the thread that draws, screen_tape_ctru.cpp jobBegin).
// Returns 0: draw the screen (no tape);
// 1: draw it and call duskScreenTapeEnd afterwards; 2: the recording was
// replayed, skip the pane tree (the caller still restores its closing state).
int duskScreenTapeBegin(const void* screen,unsigned long fingerprintA,unsigned long fingerprintB,int recordable);
// Ends the recording. Returns 1 when this owner was now recorded several
// times in a row without one replay: something in it changes in every
// picture. The caller either records its parts separately from then on
// (J2DScreen.cpp splits the pane) or calls duskScreenTapeRest.
int duskScreenTapeEnd(void);
// The owner is drawn without recording for a while (longer each time in a row).
void duskScreenTapeRest(const void* screen);
// The screen object is going away.
void duskScreenTapeForget(const void* screen);
// The image bound by a draw can be rewritten by the game: a recording in
// progress is kept only when a fingerprint of this picture holds the image's
// content (screenTapeTextureSum); gx_texture_pica.cpp.
void duskScreenTapeVolatileTexture(unsigned long long handle);
// The picture being drawn (counts frame begins).
unsigned duskScreenTapePicture(void);
// Counts of the pane-tree side (J2DScreen.cpp) for the report: screens drawn
// split, their measured children, the children that joined a run, the ones
// that changed lately, the ones that cannot be recorded, pictures in which
// what every recording of a screen depends on changed (position, graf
// context, ambient GX state), and children left out for lack of room.
enum DuskScreenTapeNote {
    duskScreenNoteSplitScreens, duskScreenNoteChildren, duskScreenNoteInRun, duskScreenNoteUnsettled,
    duskScreenNoteUnrecordable, duskScreenNoteBaseChanged, duskScreenNoteOverflow, duskScreenNoteCount
};
void duskScreenTapeNote(unsigned which);
// Alpha 25 diagnostics: one screen draw as J2DScreen::draw saw it, for the
// report's per-screen line (the screens of the period by time). `tag` names
// the screen by its first tagged pane; `whole` is what the whole-screen begin
// returned (-1: not asked, 3: split). Ticks are system ticks, taken in
// profiled pictures only (`timed`).
struct DuskScreenTapeDraw {
    const void* screen;
    unsigned long long tag, measureTicks, totalTicks;
    unsigned panes, drawn, words, childrenPlain, runs, runsReplayed, runsRecorded;
    int whole;
    unsigned wordsBy[5], imageLookups, pixelSums;
    int timed;
    // Panes drawn through drawSelf in this draw, and the walk without a
    // fingerprint (screenTapeWalkTiming) in ticks.
    unsigned plainPanes;
    unsigned long long walkTicks;
};
void duskScreenTapeNoteDraw(const struct DuskScreenTapeDraw* draw);
// The tag of an owner that was just recorded (the report's recording line).
void duskScreenTapeNoteOwnerTag(const void* owner, unsigned long long tag);
// A child of a split pane drawn plainly in this picture (changed lately, or
// not recordable), for the report's line of the children drawn most.
void duskScreenTapeNotePlainChild(const void* child, unsigned long long tag, unsigned panes, unsigned drawn, int recordable);
}
