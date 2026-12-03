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
#include "gx_stream.hpp"
#include "gx_worker.hpp"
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
int begin(const void* packet,std::uint32_t& slot,std::uint32_t picture);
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
// Host bench: time the parts of end() with Hooks::now.
void timing(bool on);
// The periodic report (a few log lines over the pictures since the last).
void report(unsigned pictures);
}
