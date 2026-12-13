#pragma once
#include <cstddef>
#include <cstdint>
// HUD tape: the 2D pass on top of the picture (hearts, buttons, minimap) cost
// more than a third of the painter (Alpha 7 wave 2, Azahar: 34.7 of 92.8 ms a
// profiled frame; console Alpha 6: 23 ms a picture), spread over every layer
// with no single hot spot. The pass is therefore not translated every picture.
// When it is drawn, the PICA command words it produced are kept; the pictures
// in between run those words again, so the PICA draws the same HUD over the
// new 3D picture with the same blending, and the game's 2D lists are not
// walked at all. The HUD then shows the state of the last recorded picture
// (up to three pictures old with the default of four pictures per recording since 2026-12-02).
//
// A recording is self-contained: every Citro3D state group is marked changed
// before the first draw (the list Citro3D itself uses after the GPU was lost),
// so the words set the framebuffer, viewport, scissor, program, textures,
// combiner, raster state and uniforms they need. After a replay the same marks
// make the next draw send Citro3D's own record again. The geometry of a
// recorded pass lives in a buffer that frame begins do not reset
// (beginGxTapeGeometry).
//
// A recording is refused (the pass is simply drawn) when the command span
// moved while it was made (a submission, a reclaim, a draw the GPU guard ran
// alone), when a texture, copy or target changed, when the geometry buffer
// overflowed or when it is larger than the store: full-screen menus stay out
// by size. A kept tape is dropped when texture storage was retired or copied
// to, when the resident geometry pools were cleared or when the target changed.
namespace dusk::native {
// Pictures per recording: 1 turns the tape off (every picture translates the
// pass), 4 is the default. SD switch hud-tape.txt (developer_script.cpp).
void setHudTapePictures(unsigned pictures);
unsigned hudTapePictures();
// Retained screens (screen_tape.hpp) inside a pass being recorded are
// replayed or recorded as anywhere else: their command words are part of the
// pass, and the pass's tape then runs them again. Such a tape points at
// vertices in the retained screens' buffer, so they call this when that
// buffer is recycled: the kept tape is not run again.
void dropHudTape();
// Alpha 32 (item wheel freeze): a retained screen is about to record over
// [at, at + bytes) of that buffer (byte offsets), on the thread that draws.
// True: in place is safe (a kept tape that may read there is dropped first).
// False: the tape already ran in this frame and may read those vertices; the
// recording must go elsewhere.
bool hudTapeScreenRewrite(std::size_t at,std::size_t bytes);
// Alpha 26 image pins, called by the retained screens (screen_tape_ctru.cpp)
// with the worker idle or on the thread that draws: at a frame begin the
// tape is dropped when a pool it may read restarted, and (pin: keep on) the
// storages it reads are pinned (dropped when one is gone); and the tape is
// dropped when the game releases a storage at physical address `at` that it
// may read. True: dropped.
void pinHudTapeImages(bool pin);
bool dropHudTapeReading(std::uint32_t at);
struct HudTapeStatistics {
    std::uint64_t recorded{},replayed{},refusedSpan{},refusedState{},refusedGeometry{},refusedSize{},dropped{};
    std::uint32_t words{},largestWords{};
    // Alpha 15 (gx-overlap.txt 2): passes whose replay or recording was a job
    // of the second-core worker's queue, and queued replays the drawing side
    // refused (that picture had no HUD).
    std::uint64_t queuedReplays{},queuedRecordings{},queuedReplayFailures{};
};
HudTapeStatistics hudTapeStatistics();
// gxJobHudTape (gx_worker_sync.hpp): the queued replay or an end of a queued
// recording, on the thread that draws.
void runHudTapeJob(const void* arguments,std::size_t bytes);
// Profiled-frame line, when a count moved.
void reportHudTape();
// The picture number of the pass that duskHudTapeBegin just answered for
// (game thread): a recording begun there is kept under this number.
std::uint32_t hudTapeCurrentPicture();

// hudchange (features::Id::hudChange, batch 2026-12-03). The tape above
// records the pass every N pictures: the HUD then follows the game at 7.5 Hz
// and one picture in four pays the whole pass (+4.1 ms median, 8.3 ms at the
// 90th percentile on the console, autocorrelation 0.60 at lag 4). With this
// switch the pass is recorded when what it draws from changed and replayed in
// every other picture.
//
// What the pass draws from is collected while it is drawn:
//  - every object the retained screens' fingerprint mixes (J2DScreen.cpp: the
//    pane objects, materials with their blocks and texture matrices, texture
//    and palette objects with their image headers, the text of text boxes,
//    the pixels of images the game rewrites), and the picture object and
//    textures of a J2DPicture drawn directly;
//  - each entry of the 2D list and every heap block it points to (the pane
//    managers, screens, pictures and animation objects of the meter), the
//    meter's tuning table, the graf port, the play flags the entries' draws
//    read (m_Do_graphic.cpp);
//  - the GX mode registers no pane sets, as the retained screens take them.
// The list is kept, sorted and merged; in the following pictures its bytes are
// hashed before the pass (no pane tree is walked). The tape is replayed only
// when that hash equals the key of a recording whose draw left every listed
// byte as it found it (a "pure" draw: the hash after it equals the hash before
// it, over the same list). So a replay gives the picture the draw would give,
// and skipping the draw skips no change of state: the meter's sparkles
// advance their frame in the draw, which makes it impure, and the pass is
// then recorded in every picture as the game draws it (30 Hz). A change costs
// two recordings (the second confirms the draw is pure); an idle HUD none.
// The pass is not keyed (the periodic tape above runs) when a draw in it was
// outside what is collected: a GX draw outside a measured J2D draw, a screen
// that was not measured, an entry that is not a heap block, or a list that
// overflowed.
// C5 (protocol J29, I-HUD-17): the key also holds the bank before the pass
// (gx::screenBankKey), the texture registration serial, the whole 2D list,
// the frame clock's class, the message object's kind and status, the screen
// geometry and the message tuning table; every recording starts with the
// blend constant at zero (P19); verify compares only replays that would have
// run and draws the retained screens inside the pass plainly (plainScreens).
// SD switch hud-change.txt: `refresh=N` records at least every N
// pictures (0: never; default below), `verify` records instead of every
// replay and compares the words and vertices of the two recordings (every
// recording then starts from a normalised context, as the retained screens'
// verify mode), `log` prints the region that changed first, `drawn` draws
// the pass in every picture while the switch is off (paint-ab.txt hudchange:
// the STATS button then compares the replays with the game's own draw).
struct HudChangeRegion {const void* data;std::uint32_t bytes;};
namespace hudchange {
// GX draw hooks (gx_api.cpp): 1 while a pass is collected outside every
// covered draw, more inside one, 0 otherwise.
// Defined here, not in hud_tape_ctru.cpp: the GX entry points (gx_api.cpp,
// gx_command_api.cpp) also link into the host tests without the HUD tape.
inline int coverage{};
// A GX draw made while collecting outside every covered scope; hudchange
// takes it when the collection stops.
inline bool uncoveredGxDraw{};
inline void noteGxDraw(){if(coverage==1)uncoveredGxDraw=true;}
// C5 (I-HUD-17): while a pass is collected in verify mode, the retained screens
// and pictures inside it are drawn plainly (duskScreenTapeBegin answers 0,
// after their measure collected what they read). Their own tapes replay,
// record, rest or recycle by their history, not by what the key holds: a
// replay sends their kept words and marks the context changed, a recording
// sends a whole-state prologue, a plain draw neither. Pictures alike, words
// not; verify compares words, so every recording of verify mode draws them
// the same way. The retained screens' own verify (screen-tape.txt v) checks
// their replays. Game thread only (begin and stop of the collection).
inline bool plainScreens{};
inline bool collecting(){return coverage!=0;}
// J2D (J2DScreen.cpp, J2DPicture.cpp): a draw whose reads are collected.
inline void enterCovered(){if(coverage)++coverage;}
inline void leaveCovered(){if(coverage>1)--coverage;}
// What a measured draw read (stack memory is left out).
void collect(const void* data,std::size_t bytes);
// Log mode's breakdown of the collected bytes: who collects (0 the screens'
// measure, 1 image pixels, 2 direct pictures, 3 the 2D list's entries).
enum : unsigned {sourceMeasure,sourceImage,sourcePicture,sourceEntry,sourceCount};
extern unsigned source;
// A draw of the pass whose reads cannot be collected: the pass stays periodic.
void uncovered(unsigned cause);
enum : unsigned {causeGxDraw,causeScreen,causeEntry,causeOverflow,causeCount};
// A text window changes the meter independently of the ordinary HUD cadence.
// Count its picture without recording or reusing a pass.
void livePicture();
// Game thread, around the pass (m_Do_graphic.cpp). `words` say what the pass
// draws from that is not memory (the entries, play flags); `objects` are
// hashed in every picture where they are (the graf port). True: keyed.
bool begin(const std::uint32_t* words,unsigned count,const HudChangeRegion* objects,unsigned objectCount);
// After duskHudTapeBegin: collect while the pass is drawn (tapeResult 1).
void startCollecting(int tapeResult);
void stopCollecting();
// After the pass, with duskHudTapeBegin's answer.
void end(int tapeResult);
// Before end(), duskHudTapeBegin having answered 2: the tape ran because the
// pass was keyed (a pure draw's recording), not periodically. P37/P56
// (m_Do_graphic.cpp): only the other replays skip a draw that advances state.
bool replayKeyed();
// hud-change.txt (developer_script.cpp).
void configure(const char* text);
void report();
}
}
extern "C" {
// Before the pass: 0 = draw it (no tape), 1 = draw it and call
// duskHudTapeEnd afterwards, 2 = the tape was run, skip the pass.
int duskHudTapeBegin(void);
void duskHudTapeEnd(void);
}
