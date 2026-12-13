#pragma once
// Packet tapes (Alpha 27): a J3D material packet that was painted before is
// painted from what was kept of it.
//
// Until Alpha 26 every picture ran every packet through GX again: the
// material's texture loads, its register list, the vertex setup list and the
// differential lists were parsed into the game thread's register bank word
// by word, the words that changed were logged and queued with each shape, and
// the second-core worker stored them into its copy (gx_worker.hpp). Most of
// that repeats the last picture: the material list of a packet is rebuilt by
// J3D every picture with the same bytes, the vertex setup never changes, and
// what does change (lights in view space, fog, the TEV and konst colours of
// the differential list, the matrices) changes in value, not in shape.
//
// A tape is what a packet's GX calls come to, kept from a picture that ran
// them: its typed register writes, a private copy of each register list with
// the list's template (gx_commands.hpp tapeTemplate: where each value sits
// and which register takes it, array bases resolved), including differential
// lists, and its shapes. In later pictures J3D walks the packet
// with the same code as before (so everything J3D keeps between packets ends
// as before), but the command stream only notes the calls (the capture of
// gx_stream.hpp, which runs nothing). At the packet's end the notes are
// compared with the tape:
// - a call that repeats the tape, value for value (a list: byte for byte),
//   becomes a reference to the tape;
// - a call the tape holds with other values (a differential list, a material
//   list an animation rewrote, a texture that was swapped) or one that is a
//   value by nature (a matrix load, the matrix indices) travels in the
//   record as it is;
// - any other difference (another shape, list or call) is a miss: the notes
//   run on the game thread's processor in their order, which is the
//   original path, and the tape is made again from them.
// A hit ships ONE record for the whole packet (Queue::pushTape) instead of
// the bank's changed words with every shape. Both banks then take the
// packet from the record: the consumer on its copy, drawing each shape at
// its place, and the game thread on its own bank without the bank log. The
// functions that apply it are the ones the original path ends in
// (CommandProcessor::writeBp/writeCp/writeXf, and runTemplateFast, the equal
// of the list walk), so both banks hold what the original path would have
// left: every register, valid bit, colour latch, palette load, epoch and
// state hash. Nothing is parsed and no texture is looked up for the part
// that repeats.
//
// Exact by construction where it can be, and checked where it cannot:
// - the J3D side is the unchanged J3D code;
// - verify mode (packet-tape.txt `v`): a packet that would be a hit is
//   applied to a scratch processor instead of being shipped, then J3D's
//   state is put back and the original code runs uncaptured; every shape's
//   bank, bindings, extent and fields, the final bank and bindings and the
//   J3D state must be equal (Statistics::verify*);
// - the queue's comparison hash (Queue::hashRecords, paint-ab.txt) hashes a
//   tape's shapes under the game thread's own bank at each of them: the
//   same frame with the tapes on and off must give the same hash.
//
// Console (what Azahar does not show):
// - nothing here is read by the GPU: a tape is CPU memory, and every PICA
//   command still comes from the unchanged draw code under the bank the
//   consumer holds;
// - the store is written by the game thread and read by the consumer. A
//   record names a tape by its place in the store and its serial; the words
//   of a tape and of the segments it names are written before the record is
//   published (Queue::publish: release) and never again while a record of
//   that picture can name them: a tape or segment is only freed or made
//   again when it was not used in the current picture, and the picture's
//   close has every record of the one before drawn (frameEnd sync);
// - the consumer never reads J3D's lists: a list that repeats is the
//   tape's copy, one that changed is copied into the record.
//
// SD switch packet-tape.txt (read once): `0` off, `1` on (the default; the
// improvement switch `tape` of perf_features.hpp still decides per picture),
// `c` census (every packet is captured, compared and counted, then run on
// the original path: what the tapes would hit, nothing shipped), `v` verify,
// `m` reuses decoded material inputs during the original packet draw,
// then optional words: `kb=N` the store's size, `builds=N` tapes made per
// picture at most.
//
// Direct notes (link_native.hpp, the switch `linknative`): for an admitted
// packet that has a tape the notes are not captured from a walk but written
// from J3D's data (directBegin .. directEnd). They are compared, shipped and
// applied by the same code as a capture's. Admitted packets use full tapes
// in the material inputs mode too (begin's `full`).
#include "gx_stream.hpp"
#include "gx_worker.hpp"
#include "link_native.hpp"
#include <cstdint>

namespace dusk::native::tape {
enum class Mode:std::uint8_t {off,census,on,verify,materialInputs};
// What the draw adapter (gx_command_draw.cpp) provides. Game thread.
struct Hooks {
    // Shapes would be queued right now (painter open, queue accepting, the
    // consumer has its processor and takes tape records).
    bool (*canQueue)(){};
    // A shape the capture noted, drawn as duskNativeDrawShape and, where it
    // declines, J3DShape draw it, under the values it was noted with (owner,
    // caster, fade, levels of detail); the caller's own values come back.
    void (*drawShape)(const gxworker::QueuedShape& shape){};
    void (*report)(const char* line){};
    std::uint64_t (*now)(){};
    std::uint64_t ticksPerMillisecond{1};
};
bool install(const Hooks& hooks);
void configure(Mode mode,unsigned storeKilobytes=0,unsigned buildsPerPicture=0,bool handoff=false);
void configureFromSd();
Mode mode();

// ---- J3D (J3DMatPacket::draw) ----
// 0: the packet takes the original path, nothing was done. 1: its calls are
// noted until end(). 2: the same in verify mode (the caller saves J3D's
// state first). 3 runs the original packet with the input cache attached
// until end(). `slot` is the packet's own word (its tape's place + 1).
// `picture`: a number that moves once per painted picture.
// `full`: a packet the direct notes admit (link_native.hpp): its calls are
// noted for a full tape in the material inputs mode as well.
int begin(const void* packet,std::uint32_t& slot,std::uint32_t picture,bool full=false);
// The packet's calls are complete. True (verify mode only): the caller puts
// J3D's state back, runs the original code again and calls verified().
// `stateHash`: the J3D state the noted walk left (verify mode).
bool end(const void* packet,std::uint32_t& slot,std::uint32_t stateHash);
void verified(std::uint32_t stateHash);
// The next list call is a differential list (true) / is not (false).
void differential(bool on);
// True while a packet's calls are noted.
bool capturing();
// duskNativeDrawShape while capturing: the shape as it would be queued.
// False: the capture ended here, draw the shape the usual way.
bool captureShape(const gxworker::QueuedShape& shape);
// GPU work or a queued job is about to be issued, or the stream met a call
// it cannot note: the notes run on the original path and the packet goes on
// uncaptured.
void endCapture();
// PacketSettle of the stream (gx_stream.hpp), in front of native packets'.
bool settle(gx::CommandStream& stream);

// ---- direct notes (link_native.hpp; J3DMatPacket::drawNativeLink) ----
// `handoff`: a run of direct packets is the worker's until the game thread
// next needs its bank (the rule of packet-tape.txt `handoff`, on for these
// packets unless link-native.txt says `nohandoff`).
void configureDirect(linknative::Mode mode,bool handoff);
// The mode of this picture: `off` while the switch `linknative` is.
linknative::Mode directMode();
// The notes of `packet` may be written now: it has a tape made from a walk,
// and everything begin() asks for holds. Null: the captured walk (counted).
// `wantsState`: directEnd compares or keeps the J3D state hash.
linknative::Notes* directBegin(const void* packet,std::uint32_t slot,std::uint32_t picture,bool& wantsState);
// The notes are complete. `stateHash`: the J3D state they left (when asked).
linknative::End directEnd(const void* packet,std::uint32_t& slot,std::uint32_t stateHash);
// The notes were given up (a case they do not cover): nothing happened.
void directFallback(linknative::Fallback why);
// `nativeall` (J3DPacket.cpp): whether the packet about to go the direct way
// is the player's (rests 30 pictures after three give-ups) or another
// actor's (300); and whether a packet rests now (walked with the ordinary
// tape then, not a full one).
void directOwner(bool player);
bool directResting(const void* packet,std::uint32_t slot,std::uint32_t picture);

// ---- resident room packets (perf_features.hpp `bgresident`) ----
// A room model's packet goes the direct way (above). The comparison of its
// notes with the tape (compare(): every call against its entry, every list
// against its kept copy) is what a direct packet pays most for after the
// push. Once one of its records shipped from a comparison that found no
// changed call and no changed material list (every call and list of the
// tape a reference; values, differential lists and shapes as this
// picture's), the tape keeps beside it that record and its layout: which
// runs of notes words never move, where each value operation, differential
// list and shape of the notes sits in the record, and which lists were the
// tape's own bytes. The next picture's notes then go through the layout
// instead of the comparison:
// - the unchanging runs must be the kept words exactly (texture loads, array
//   bindings, register writes: memcmp), every operation header and its
//   register or address must be the kept ones (the form), the notes as long;
// - every list's bytes are held against the tape's copy, as the comparison
//   does: a list that was a reference must still be one, a differential list
//   that travelled must still differ and still parse as kept;
// - the tape must be the one the record was kept from (its serial), with the
//   same form, the same material epoch, no refresh pending, the registry's
//   generation and the live arrays' epoch it was proven under.
// The kept record then gets this picture's value operations (matrices,
// matrix indices), differential lists and shapes copied in at their places:
// the words the comparison would have written, in the same items, so the
// record is the comparison's word for word (verify mode compares the two).
// Anything else (a call that changed, a list that changed kind, another
// form) is the comparison's, in the same picture, which ships or misses as
// before and keeps a new layout. The game thread's J3D work is the direct
// notes' (unchanged); only the comparison is replaced.
enum class ResidentMode:std::uint8_t {on,verify};
// From bg-resident.txt, once at startup (game_startup.cpp). `kilobytes`: the
// store of the kept records (0: the default).
void configureResident(ResidentMode mode,unsigned kilobytes=0);
ResidentMode residentMode();
// J3DMatPacket::draw, before its direct notes: whether the packet is a room
// model's (and `bgresident` on). Read by the next directBegin.
void directResident(bool room);
// J3DMatPacket::draw, profiled pictures: the game thread's time for a whole
// room packet (direct attempt and, where it was not shipped, the walk), by
// what it came to: `shipped` from its direct notes (the kept record or the
// comparison's), or walked.
void residentPacketTicks(std::uint64_t ticks,bool shipped);
// Why a room packet's notes took the comparison instead of the kept record.
enum class ResidentWhy:std::uint8_t {none,noRecord,tape,length,unchanging,valueForm,listForm,listBytes,listShape,shapeForm,count};
inline constexpr const char* residentWhyNames[unsigned(ResidentWhy::count)]{
    "none","no record","tape moved","length","calls","value form","list form","list bytes","list shape","shape"};
struct ResidentStatistics {
    // offered: room packets whose notes reached directEnd with a tape. Then
    // replayed (shipped from the kept record) or compareBy (the comparison
    // instead, by reason); ringRefused: the kept record was made but the
    // queue would not take it (the comparison then decides, as before).
    std::uint64_t offered{},replayed{},ringRefused{};
    std::uint64_t compareBy[unsigned(ResidentWhy::count)]{};
    // Kept records made (from a comparison that shipped), refused (a
    // changed call or list in it), no room in their store.
    std::uint64_t made{},notKept{},noRoom{},evicted{};
    std::uint64_t versionedMaterialHits{};
    // Ticks (Hooks::now) of the kept record's check and copy, replayed only.
    std::uint64_t replayTicks{};
    // J3DMatPacket::draw ticks of room packets in profiled pictures, by
    // outcome: replayed, shipped from the comparison, walked.
    std::uint64_t packetTicks[3]{},packetCount[3]{};
    // Verify mode: kept records made and compared with the comparison's.
    std::uint64_t verifyChecked{},verifyEqual{},verifyDifferent{};
    char firstDifference[112]{};
    std::uint32_t storeWords{},storeUsedWords{},storePeakWords{};
};
const ResidentStatistics& residentStatistics();
// Host test control of the verify mode (tests/packet_tape_test.cpp
// resident-verify-plant): the next record made from a kept one gets one
// wrong word, which verify mode must report as the only difference.
inline bool residentPlantForTest{};

// ---- consumer (Adapter::tape) ----
using DrawShape=void(*)(const gxworker::QueuedShape&,const gx::CommandRegisters&,const gx::CommandProcessor::ArrayBindings&,
                        const gx::TargetExtent&);
bool consume(const std::uint32_t* body,std::size_t words,gx::CommandProcessor& processor,const gx::TargetExtent& extent,DrawShape draw);
// Inside `draw` of a tape's shape, on the thread that draws: one 32-bit
// word kept with that shape of that tape, which only the drawing side reads
// and writes (the place of the shape's native record, say). It is 0 when
// the tape is made (a tape made again starts from 0) and stays readable
// memory for the whole session; null for a shape that is not a tape's.
std::uint32_t* shapeWord();
// Inside `draw` of a tape's shape: the packet's material epoch. Two shapes
// of one tape drawn under the same epoch had the same material calls and
// lists (every BP, CP and texture binding call and every list that is not an
// inline diff list, compared on the game thread with the tape) up to a
// 32-bit hash of those that differ from the tape. Not part of it: XF writes,
// matrices, raw bytes, indexed loads, inline diff lists and the BP writes of
// the TEV colours (0xe0-0xe7) and the fog colour (0xf2); a drawing side that
// relies on the epoch checks what it builds from those itself. A new tape,
// or one made again, has a new epoch; no epoch value is given out twice in
// a session (but for 2^32 wraps). False outside a tape's shape.
bool materialEpoch(std::uint32_t& out);

// ---- diagnostics ----
enum class Miss:std::uint8_t {none,first,opCount,opKind,listSize,listStructure,listBases,shape,recordFull,proof,registry,refresh,count};
struct Statistics {
    std::uint64_t pictures{},packets{},hits{},census{},built{},shapes{};
    std::uint64_t refusedStream{},refusedQueue{},refusedBudget{},refusedBackoff{},refusedStore{},refusedPackets{};
    std::uint64_t ended{},untapeable{},pushRefused{},applyFailures{},consumerFailures{};
    std::uint64_t missBy[unsigned(Miss::count)]{};
    // What a hit shipped: references (entries of the tape), calls and lists
    // that travelled as values, their words; the body's words.
    std::uint64_t referenced{},inlineOps{},inlineLists{},changedLists{},changedOps{},bodyWords{},captureWords{};
    std::uint64_t transitionHits{},transitionMisses{},referencedDiffs{};
    std::uint64_t acquiredPackets{},localPackets{};
    std::uint64_t evicted{},storeFull{},reproofs{};
    std::uint64_t verifyPackets{},verifyShapes{},verifyShapeMismatches{},verifyBankMismatches{},verifyBindingMismatches{},
        verifyStateMismatches{},verifyCountMismatches{};
    std::uint32_t storeWords{},storeUsedWords{},storePeakWords{},tapes{},segments{};
    // Host bench only (timing(true), Hooks::now): where end() goes.
    std::uint64_t ticksCompare{},ticksPush{},ticksApply{},ticksFlush{},ticksBuild{};
    const char* firstEnd{};
    char firstMismatch[80]{};
};
const Statistics& statistics();
// The direct notes' own counters (game thread).
// Why directBegin left a packet to the walk "not now" (DirectStatistics
// notNowBy): off (no tapes installed, census, native packets on), stream (the
// command stream is busy: capturing, verifying, a pending run, not ready),
// queue (the second-core worker's queue does not take records: worker off or
// resting, painter closed, the second painter's front thread owns the front
// end), backoff (the tape's skip window after a refusal), memory (scratch
// could not be allocated, or verify mode's copy of the registers).
enum class NotNow:std::uint8_t {off,stream,queue,backoff,memory,count};
inline constexpr const char* notNowNames[unsigned(NotNow::count)]{"off","stream","queue","back-off","memory"};
struct DirectStatistics {
    // admitted: packets offered (directBegin). Then one of: hits (shipped),
    // noTape (no tape made from a walk yet, or evicted), notNow (begin()'s
    // refusals, by cause in notNowBy), rested (its notes were given up
    // three times in a row: left to the walk for thirty pictures), a
    // fallback by its reason, a miss: form (the notes' shape is not the kept
    // walk's), by the comparison's reason, ring (the queue would not take
    // the record).
    std::uint64_t admitted{},hits{},noTape{},notNow{},rested{},formMisses{},ringRefused{},noteWords{};
    std::uint64_t notNowBy[unsigned(NotNow::count)]{};
    std::uint64_t missBy[unsigned(Miss::count)]{};
    std::uint64_t fallbackBy[unsigned(linknative::Fallback::count)]{};
    // Verify mode (link-native.txt v): packets whose direct notes met the
    // walk's; skipped: the walk did not come (the tape path refused it).
    std::uint64_t verifyChecked{},verifyEqual{},verifyDifferent{},verifySkipped{};
    char firstDifference[112]{};
};
const DirectStatistics& directStatistics();
// Host bench: time the parts of end() with Hooks::now.
void timing(bool on);
// The periodic report (a few log lines over the pictures since the last).
void report(unsigned pictures);
// The direct notes' lines on their own, through `print` (game thread): called
// at every picture's end before the worker's report, and at the end
// (`always`: what is left). They are said when report() did not say them for
// 450 pictures (packet-tape.txt 0, the worker off). Once it is called, both
// divide by the pictures it counted.
void reportDirectAlone(bool always,void (*print)(const char*));
}
