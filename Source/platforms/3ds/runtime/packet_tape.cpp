#include "packet_tape.hpp"
#include "native_packets.hpp"
#include "gx_bank_delta.hpp"
#include "gx_profile.hpp"
#include "gx_target_extent.hpp"
#include "perf_features.hpp"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace dusk::native::tape {
namespace {
using gx::CommandProcessor;using gx::CommandRegisters;using gx::CommandStream;using gx::PacketOp;
using gxworker::QueuedShape;
using Binding=CommandProcessor::TapeBinding;
// A packet's notes: a J3D material packet makes 20 to 60 calls (lists by
// reference) and a skinned shape a few hundred matrix words. A packet that
// needs more ends its capture ("record full") and runs on the original path.
constexpr std::uint32_t captureCapacity=6*1024,bodyCapacity=8*1024;
constexpr std::uint32_t pendingCapacity=64*1024;
constexpr unsigned tapeCapacity=640,segmentHeads=256;
// A list's template: two words per command (a material list has 60 to 120).
constexpr unsigned templateEntries=1024,scratchBindings=64;
constexpr std::uint32_t defaultStoreWords=96*1024,defaultBuilds=24;
constexpr std::size_t shapeWords=(sizeof(QueuedShape)+3)/4;
static_assert(std::is_trivially_copyable_v<QueuedShape>&&sizeof(QueuedShape)%4==0);
// Direct notes (link_native.hpp) are written in the capture's own numbers.
static_assert(linknative::opBp==std::uint32_t(PacketOp::bp)&&linknative::opCp==std::uint32_t(PacketOp::cp)&&
              linknative::opXf==std::uint32_t(PacketOp::xf)&&linknative::opList==std::uint32_t(PacketOp::list)&&
              linknative::opBind==std::uint32_t(PacketOp::bind)&&linknative::opDiff==std::uint32_t(PacketOp::diff)&&
              linknative::opShape==std::uint32_t(PacketOp::tapeShape));
// Items of a record's body behind its two header words (the tape's place in
// the store, its serial): `kind | words << 8`, then
//   segment  first entry | entries << 16      entries of the tape, as kept
//   op       one captured operation, as the capture wrote it (gx_stream.hpp)
//   list     entry, bytes, the list's bytes (padded)   a list of the tape with this picture's values
//   shape    entry, the queued shape
//   epoch    the tape's material epoch (always the first item; materialEpoch())
enum Item:std::uint32_t {itemSegment=1,itemOp,itemList,itemShape,itemEpoch};
// The word of the tape's shape entry being drawn (shapeWord()).
thread_local std::uint32_t* drawnShapeWord{};
// The material epoch of the record being applied (materialEpoch()).
thread_local std::uint32_t drawnEpoch{};
thread_local bool drawnEpochValid{};

// ---- the store ----
// One allocation of 32-bit words, cut into blocks: two header words (the
// block's words, header included, with bit 31 set while it is free; the
// second word is not used) so that a block's contents are 8-byte aligned.
constexpr std::uint32_t freeBit=0x80000000u,blockHeader=2;
struct Store {
    std::uint32_t* words{};std::uint32_t capacity{},used{},peak{},rover{};
    bool failed{};
    void format(){words[0]=capacity|freeBit;words[1]=0;used=0;rover=0;}
    std::uint32_t sizeAt(std::uint32_t at)const{return words[at]&~freeBit;}
    bool freeAt(std::uint32_t at)const{return (words[at]&freeBit)!=0;}
    // The block at `at` joined with the free blocks behind it.
    void join(std::uint32_t at){
        std::uint32_t size=sizeAt(at);
        while(at+size<capacity&&freeAt(at+size))size+=sizeAt(at+size);
        words[at]=size|freeBit;
        // The rover stood at a block this one swallowed.
        if(rover>at&&rover<at+size)rover=at;
    }
    // `count` words (rounded up to a whole number of 8 bytes); 0: no room.
    std::uint32_t allocate(std::uint32_t count){
        if(!words)return 0;
        const std::uint32_t need=blockHeader+((count+1)&~1u);
        for(unsigned pass=0;pass<2;++pass){
            std::uint32_t at=pass?0:rover;const std::uint32_t end=pass?rover:capacity;
            while(at<end){
                if(freeAt(at)){
                    join(at);
                    const std::uint32_t size=sizeAt(at);
                    if(size>=need){
                        if(size-need>=blockHeader+2){words[at+need]=(size-need)|freeBit;words[at+need+1]=0;words[at]=need;}
                        else words[at]=size;
                        used+=sizeAt(at);if(used>peak)peak=used;
                        rover=at+sizeAt(at)<capacity?at+sizeAt(at):0;
                        return at+blockHeader;
                    }
                }
                at+=sizeAt(at);
            }
        }
        return 0;
    }
    void release(std::uint32_t contents){
        const std::uint32_t at=contents-blockHeader;
        used-=sizeAt(at);words[at]|=freeBit;
        // The rover may stand inside what the next join swallows.
        if(rover>at)rover=at;
    }
    template<class T> T* contents(std::uint32_t at){return reinterpret_cast<T*>(words+at);}
    template<class T> const T* contents(std::uint32_t at)const{return reinterpret_cast<const T*>(words+at);}
};
// A register list kept once for every tape that calls a list with these
// bytes (a model's shapes share their vertex setup, instances of a model
// their material lists). A differential list can repeat too, including
// when animation rewrites its backing buffer. Share the private bytes.
struct alignas(8) Segment {
    std::uint32_t hash,references,next; // next: the chain of its hash (store place, 0 none)
    std::uint32_t size;                 // the list's bytes
    std::uint32_t commands;             // what a run of it counts
    std::uint32_t registry;             // the memory registry's generation its bindings were resolved under
    std::uint16_t templateCount,bindingCount;
    std::int16_t lastBp;
    bool transitionTried;
    // Only the producer uses this copy. The worker reads the immutable
    // list and template below, even while the producer learns a new input.
    CommandProcessor::TapeTransition* producerTransition;
    // behind it: the template (2 words an entry), the bindings, the bytes.
    const std::uint32_t* entries()const{return reinterpret_cast<const std::uint32_t*>(this+1);}
    const Binding* bindings()const{return reinterpret_cast<const Binding*>(entries()+2*templateCount);}
    const std::uint8_t* bytes()const{return reinterpret_cast<const std::uint8_t*>(bindings()+bindingCount);}
};
static_assert(sizeof(Segment)%8==0&&alignof(Binding)<=8);
// One call of a tape that a later picture can repeat.
struct Entry {
    std::uint8_t kind,slot,stride,little; // PacketOp; an array binding: its slot, stride, byte order
    std::uint32_t a,b,c;                  // bp: reg, value | bpMasked: reg, mask, value | cp: reg, value
                                          // bind: bytes, its place in the tape's bindings
                                          // list, diff: its segment | tapeShape: bytes, generation
    std::uint32_t consumer;               // tapeShape: the consumer's own word (shapeWord()); 0 when the tape is made
    std::uintptr_t pointer;               // bind: the array | tapeShape: the list
};
struct TapeBlock {
    std::uint32_t serial;
    std::uint16_t entryCount,bindingCount;
    const Entry* entries()const{return reinterpret_cast<const Entry*>(this+1);}
    Entry* entries(){return reinterpret_cast<Entry*>(this+1);}
    const Binding* bindings()const{return reinterpret_cast<const Binding*>(entries()+entryCount);}
    Binding* bindings(){return reinterpret_cast<Binding*>(entries()+entryCount);}
};
static_assert(sizeof(TapeBlock)==8&&sizeof(Entry)%8==0);
// The game thread's own record of a tape.
struct Tape {
    const void* packet{};
    std::uint32_t block{};       // its TapeBlock in the store, 0 none
    std::uint32_t lastPicture{}; // the picture it was last used or made in
    std::uint32_t skipUntil{};   // a packet that keeps missing is left alone until this picture
    std::uint32_t registry{},liveEpoch{}; // what its resolved bindings were proven under
    std::uint32_t changedHash{};
    // The form (formOf) of the notes of the walk this tape was made from or
    // last matched, for an admitted packet (begin's `full`); 0: none yet.
    std::uint32_t form{};
    // Direct notes given up in a row (a case they do not cover, another form
    // than the walk's); from three on the packet rests until `directRest`:
    // its notes are not tried, the noted walk takes it at once.
    std::uint32_t directRest{};
    std::uint8_t missStreak{},changedSame{},directStreak{};
    bool refresh{},live{};       // live: a binding of it names a live array (proven again when the heap epoch moves)
    // The material epoch (materialEpoch()): a new value whenever the tape is
    // made or the calls and lists that differ from it (`changed` of
    // compare()) are not the ones of the last comparison.
    std::uint32_t materialHash{},materialEpoch{};
    // `bgresident`: the kept record of a room packet and its layout, in the
    // resident store (ResidentHead); 0 none.
    std::uint32_t resident{};
};

// A room packet's kept record (packet_tape.hpp "resident room packets"): its
// layout as steps over the notes, in their order, then the words of the
// unchanging runs, then the record itself.
//   unchanging  a run of calls the record has as references to the tape
//               (register writes, array bindings): the notes words must be
//               the kept ones; `mask`: what the run leaves of the comparison's
//               full BP mask (0 nothing, 1 full, 2 not)
//   value       an operation the record carries as it is (XF, matrix index,
//               raw bytes, indexed load): its header and register or address
//               must be the kept ones; copied into its item
//   list        a list or differential list: its header and size must be the
//               kept ones; its bytes are held against the tape's copy and must
//               come out as they did (a reference, `bodyAt` 0, or a list that
//               travels: copied into its item)
//   shape       its list, size and generation must be the kept ones; the
//               queued shape is copied into its item
enum ResidentStepKind:std::uint8_t {stepUnchanging,stepValue,stepList,stepShape};
struct ResidentStep {
    std::uint8_t kind,mask,differential,unused;
    std::uint32_t notesAt,words; // the step's first notes word, its words
    std::uint32_t bodyAt;        // value, shape, a list that travels: its item in the record (0: a list that is a reference)
    std::uint32_t place;         // unchanging: where its words are kept | list: its segment
    std::uint32_t header,size;   // list: the operation's header word and byte count
    std::uint32_t spare;
};
struct ResidentHead {
    std::uint32_t serial,form,epoch;          // the tape it was kept from: its block's serial, form and material epoch
    std::uint32_t noteWords,noteOps,shapes;   // the notes it was made from
    std::uint32_t bodyWords,steps,keptWords;
    std::uint32_t referenced,inlineOps,inlineLists,referencedDiffs; // what the comparison counted for it
    std::uint32_t unused;
    ResidentStep* stepAt(){return reinterpret_cast<ResidentStep*>(this+1);}
    const ResidentStep* stepAt()const{return reinterpret_cast<const ResidentStep*>(this+1);}
    std::uint32_t* kept(){return reinterpret_cast<std::uint32_t*>(stepAt()+steps);}
    const std::uint32_t* kept()const{return reinterpret_cast<const std::uint32_t*>(stepAt()+steps);}
    std::uint32_t* body(){return kept()+keptWords;}
    const std::uint32_t* body()const{return kept()+keptWords;}
};
static_assert(sizeof(ResidentHead)%8==0&&sizeof(ResidentStep)%8==0&&std::is_trivially_copyable_v<ResidentStep>);
constexpr unsigned residentStepCapacity=1024;
constexpr std::uint32_t defaultResidentWords=24*1024; // 96 KiB

struct Seen {std::uint32_t bank,arrays,fields;};
constexpr unsigned seenCapacity=96;
struct Game {
    Mode mode=Mode::on;bool configured{},installed{};
    Hooks hooks{};
    gx::PacketCapture capture{};
    CommandStream* stream{};
    bool open{};
    const void* packet{};
    std::uint32_t picture{},builds{},buildLimit=defaultBuilds,storeWords=defaultStoreWords,sweep{};
    std::uint32_t* captureWords{};std::uint32_t* body{};std::uint32_t* templates{};Binding* bindings{};
    Tape* tapes{};std::uint32_t serial{};
    std::uint32_t materialEpochs{}; // the last material epoch given out (never 0)
    std::uint32_t heads[segmentHeads]{};
    bool cacheTransitions{true};
    unsigned transitionCount{};
    bool handoff{},endsWithFullMask{};
    CommandStream* pendingStream{};
    CommandProcessor::MaterialInputs materialInputs{};
    CommandProcessor* materialProcessor{};
    std::uint32_t* pendingBodies{};
    std::uint32_t pendingWords{},pendingPackets{};
    std::uint64_t pendingPublication{};
    Store store{};
    // Verify mode.
    CommandProcessor* scratch{};Seen* expected{};Seen* real{};unsigned expectedCount{},realCount{};
    std::uint32_t verifyState{};bool verifying{},verifyApplied{};
    Statistics stats{},reported{};
    // Direct notes (link_native.hpp).
    bool full{}; // the open capture is an admitted packet's
    linknative::Mode directMode=linknative::Mode::off;bool directHandoff{true};
    linknative::Notes notes{};std::uint32_t* directWords{};
    CommandStream* directStream{};const void* directPacket{};bool directOpen{};
    Tape* directTape{}; // the tape of the open direct notes (directBegin .. their end)
    // Their verify mode: the notes above and the body they came to, kept
    // until the walk's end().
    bool kept{},keptForm{};const void* keptPacket{};Miss keptMiss{};
    std::uint32_t* keptBody{};std::uint32_t keptWords{},keptState{};
    DirectStatistics direct{},directReported{};
    // Pictures since their lines were last reported, counted by
    // reportDirectAlone once it is called (directTicking): either report
    // then divides by them.
    unsigned directPictures{};bool directTicking{};
    // Resident room packets (packet_tape.hpp `bgresident`).
    ResidentMode residentMode=ResidentMode::on;unsigned residentKilobytes{};
    bool residentPending{};   // directResident: the next directBegin is a room packet's
    bool directResident{};    // the open direct notes are a room packet's (and the switch on)
    bool residentReplayed{};  // the last room packet's direct end shipped the kept record
    Store residentStore{};
    std::uint32_t* residentBody{}; // verify mode: the kept record made beside the comparison's
    ResidentStep* residentSteps{};  // residentMake's layout before it is stored
    ResidentStatistics resident{},residentReported{};
} game;
// A material epoch no tape has had (Tape::materialEpoch).
std::uint32_t nextMaterialEpoch(){if(!++game.materialEpochs)++game.materialEpochs;return game.materialEpochs;}
// Written by the consumer, read by the report.
std::atomic<std::uint64_t> consumerFailures{};
bool timed{};
struct Lap {
    std::uint64_t& into;const std::uint64_t began;
    explicit Lap(std::uint64_t& total):into(total),began(timed&&game.hooks.now?game.hooks.now():0){}
    void stop(){if(timed&&game.hooks.now&&began){into+=game.hooks.now()-began;}}
};
// True while a packet's calls are noted: duskNativeDrawShape and
// J3DMatPacket::draw ask on every shape and differential list.
bool captureOpen{};

const void* pointerAt(const std::uint32_t* at){
    return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(std::uint64_t(at[0])|(std::uint64_t(at[1])<<32)));
}
struct Reader {
    const std::uint32_t* at;const std::uint32_t* end;
    PacketOp kind{};std::uint32_t words{};const std::uint32_t* op{};
    bool next(){
        if(at>=end)return false;
        op=at;kind=PacketOp(at[0]&0xff);words=at[0]>>8;
        if(!words||words>std::size_t(end-at))return false;
        at+=words;return true;
    }
};
std::uint32_t mix(std::uint32_t h,const void* data,std::size_t bytes){
    const auto* b=static_cast<const std::uint8_t*>(data);std::size_t i=0;
    for(;i+4<=bytes;i+=4){std::uint32_t w;std::memcpy(&w,b+i,4);h=(h^w)*16777619u;}
    for(;i<bytes;++i)h=(h^b[i])*16777619u;
    return h;
}
std::uint32_t bankSum(const CommandRegisters& bank){return mix(0x811C9DC5u,&bank,sizeof(bank));}
// The matrix index registers travel as values: J3D loads them or not by
// what the shape before left (J3DShape::sEnvelopeFlag), so a tape that held
// them would miss by the neighbour's doing.
bool valueOp(PacketOp kind,const std::uint32_t* a){
    return kind==PacketOp::xf||kind==PacketOp::bytes||kind==PacketOp::indexed||(kind==PacketOp::cp&&(a[1]==0x30||a[1]==0x40));
}
// The form of a packet's notes: its operations in their order with their
// sizes, and of each what the picture's values do not move (a register, an
// XF address, an array slot and stride, a list's size). The comparison
// below does not look at the operations that travel as values (a matrix
// load is not held against the tape), so direct notes are held against the
// form of the walk the tape last saw: of another form they never ship.
std::uint32_t formOf(const std::uint32_t* words,std::uint32_t used){
    std::uint32_t h=0x811C9DC5u;
    Reader r{words,words+used};
    while(r.next()){
        const std::uint32_t* a=r.op;std::uint32_t detail=0;
        switch(r.kind){
        case PacketOp::bp:case PacketOp::bpMasked:case PacketOp::cp:case PacketOp::xf:case PacketOp::bind:detail=a[1];break;
        case PacketOp::list:case PacketOp::diff:detail=a[3];break;
        default:break;
        }
        h=(h^a[0])*16777619u;h=(h^detail)*16777619u;
    }
    return h?h:1;
}

bool storage(){
    if(game.store.words)return true;
    if(game.store.failed)return false;
    game.captureWords=new(std::nothrow)std::uint32_t[captureCapacity];
    game.body=new(std::nothrow)std::uint32_t[bodyCapacity];
    game.templates=new(std::nothrow)std::uint32_t[2*templateEntries];
    game.bindings=new(std::nothrow)Binding[scratchBindings];
    game.tapes=new(std::nothrow)Tape[tapeCapacity];
    // 8-byte aligned: a block's contents hold 64-bit fields.
    auto* words=static_cast<std::uint32_t*>(::operator new(std::size_t(game.storeWords)*4,std::align_val_t(8),std::nothrow));
    if(!game.captureWords||!game.body||!game.templates||!game.bindings||!game.tapes||!words){
        game.store.failed=true;
        if(game.hooks.report)game.hooks.report("Native packet tapes: no memory for the store; every packet stays on the original path\n");
        return false;
    }
    game.store.words=words;game.store.capacity=game.storeWords;game.store.format();
    game.stats.storeWords=game.storeWords;
    return true;
}

// ---- segments ----
const Segment& segmentAt(std::uint32_t at){return *game.store.contents<Segment>(at);}
void releaseSegment(std::uint32_t at){
    auto* segment=game.store.contents<Segment>(at);
    if(--segment->references)return;
    std::uint32_t* link=&game.heads[segment->hash%segmentHeads];
    while(*link&&*link!=at)link=&game.store.contents<Segment>(*link)->next;
    if(*link)*link=segment->next;
    if(segment->producerTransition){delete segment->producerTransition;--game.transitionCount;}
    game.store.release(at);--game.stats.segments;
}
// The segment of a list: an existing one with these bytes, or a new one.
// 0: the list cannot be kept (it
// holds anything but register loads, an array of it is not live) or the
// store is full (`full`).
std::uint32_t internSegment(const CommandProcessor& p,const std::uint8_t* bytes,std::uint32_t size,bool differential,bool& full){
    full=false;
    if(!size||size>templateEntries*4)return 0;
    unsigned bindingCount=0,commands=0;
    const int count=p.tapeTemplate({bytes,size},{game.templates,2*templateEntries},{game.bindings,scratchBindings},bindingCount,commands);
    if(count<0||(differential&&bindingCount))return 0;
    const std::uint32_t registry=p.memoryRegistry().generation();
    std::uint32_t hash=mix(0x811C9DC5u^size,bytes,size);
    if(!hash)hash=1;
    for(std::uint32_t at=game.heads[hash%segmentHeads];at;at=segmentAt(at).next){
        auto* s=game.store.contents<Segment>(at);
        if(s->hash!=hash||s->size!=size||s->templateCount!=count||s->registry!=registry)continue;
        if(std::memcmp(s->bytes(),bytes,size)!=0)continue;
        ++s->references;return at;
    }
    const std::uint32_t words=std::uint32_t((sizeof(Segment)+std::size_t(count)*8+bindingCount*sizeof(Binding)+size+3)/4);
    const std::uint32_t at=game.store.allocate(words);
    if(!at){full=true;return 0;}
    auto* s=game.store.contents<Segment>(at);
    *s={};s->hash=hash;s->references=1;s->size=size;s->commands=commands;s->registry=registry;
    s->templateCount=std::uint16_t(count);s->bindingCount=std::uint16_t(bindingCount);
    s->lastBp=static_cast<std::int16_t>(CommandProcessor::tapeLastBp(game.templates,count));
    std::memcpy(const_cast<std::uint32_t*>(s->entries()),game.templates,std::size_t(count)*8);
    if(bindingCount)std::memcpy(const_cast<Binding*>(s->bindings()),game.bindings,bindingCount*sizeof(Binding));
    std::memcpy(const_cast<std::uint8_t*>(s->bytes()),bytes,size);
    s->next=game.heads[hash%segmentHeads];game.heads[hash%segmentHeads]=at;
    ++game.stats.segments;
    return at;
}

// ---- tapes ----
void releaseResident(Tape& t){
    if(t.resident){game.residentStore.release(t.resident);t.resident=0;}
}
void freeTape(Tape& t){
    releaseResident(t);
    if(t.block){
        auto* block=game.store.contents<TapeBlock>(t.block);
        for(unsigned i=0;i<block->entryCount;++i){
            const Entry& e=block->entries()[i];
            if(e.kind==std::uint8_t(PacketOp::list)||e.kind==std::uint8_t(PacketOp::diff))releaseSegment(e.a);
        }
        game.store.release(t.block);--game.stats.tapes;
    }
    t.block=0;t.refresh=false;t.live=false;t.changedHash=0;t.changedSame=0;t.form=0;t.materialHash=0;t.materialEpoch=0;
}
Tape* tapeOf(const void* packet,std::uint32_t slot){
    if(!slot||slot>tapeCapacity||!game.tapes)return nullptr;
    Tape& t=game.tapes[slot-1];
    return t.packet==packet?&t:nullptr;
}
// The tape that was used longest ago and not in this picture: its words are
// in no record the consumer can still read (packet_tape.hpp).
Tape* oldestTape(bool withBlock){
    Tape* oldest=nullptr;
    for(unsigned i=0;i<tapeCapacity;++i){
        Tape& t=game.tapes[i];
        if(!t.packet)continue;
        if(t.lastPicture==game.picture||(withBlock&&!t.block))continue;
        if(!oldest||game.picture-t.lastPicture>game.picture-oldest->lastPicture)oldest=&t;
    }
    return oldest;
}
Tape* newTape(const void* packet,std::uint32_t& slot){
    Tape* place=nullptr;
    for(unsigned i=0;i<tapeCapacity&&!place;++i)if(!game.tapes[i].packet)place=&game.tapes[i];
    if(!place){
        place=oldestTape(false);
        if(!place)return nullptr;
        freeTape(*place);++game.stats.evicted;
    }
    *place={};place->packet=packet;
    slot=std::uint32_t(place-game.tapes)+1;
    return place;
}
std::uint32_t allocateEvicting(std::uint32_t words,const Tape* keep){
    for(;;){
        if(const std::uint32_t at=game.store.allocate(words))return at;
        Tape* victim=oldestTape(true);
        if(!victim||victim==keep)return 0;
        freeTape(*victim);++game.stats.evicted;
    }
}
// Every live array a tape's resolved bindings name is still an allocation
// (what bindArray proves on the original path each time).
bool prove(const Tape& t,const CommandProcessor& p){
    const auto* block=game.store.contents<TapeBlock>(t.block);
    auto alive=[&](const Binding& binding){
        std::uint32_t size=0;const std::uint64_t address=CommandProcessor::tapeLiveAddress(binding,size);
        return !address||p.liveArray(address,size);
    };
    for(unsigned i=0;i<block->bindingCount;++i)if(!alive(block->bindings()[i]))return false;
    for(unsigned i=0;i<block->entryCount;++i){
        const Entry& e=block->entries()[i];
        if(e.kind!=std::uint8_t(PacketOp::list))continue;
        const Segment& s=segmentAt(e.a);
        for(unsigned b=0;b<s.bindingCount;++b)if(!alive(s.bindings()[b]))return false;
    }
    return true;
}
// A tape from the notes of a packet that just ran on the original path.
// False: the packet cannot be kept (`full`: for want of room).
bool build(Tape& t,const gx::PacketCapture& c,const CommandProcessor& p,bool& full){
    full=false;
    unsigned entryCount=0,bindingCount=0;
    {
        Reader r{c.words,c.words+c.used};
        while(r.next()){
            if(valueOp(r.kind,r.op))continue;
            switch(r.kind){
            case PacketOp::bp:case PacketOp::bpMasked:case PacketOp::cp:case PacketOp::list:case PacketOp::diff:case PacketOp::tapeShape:break;
            case PacketOp::bind:++bindingCount;break;
            default:return false;
            }
            ++entryCount;
        }
        if(r.at!=r.end||!entryCount||entryCount>0xffff||bindingCount>0xffff)return false;
    }
    const std::uint32_t words=std::uint32_t((sizeof(TapeBlock)+entryCount*sizeof(Entry)+bindingCount*sizeof(Binding)+3)/4);
    const std::uint32_t at=allocateEvicting(words,&t);
    if(!at){full=true;return false;}
    auto* block=game.store.contents<TapeBlock>(at);
    block->serial=++game.serial;block->entryCount=0;block->bindingCount=0;
    t.block=at;++game.stats.tapes;
    // The bindings lie behind all the entries (bindings() follows the count
    // of the entries written so far).
    Binding* const bindings=reinterpret_cast<Binding*>(block->entries()+entryCount);
    bool live=false;
    Reader r{c.words,c.words+c.used};
    auto fail=[&](bool noRoom){
        // Entries written so far name their segments: freeTape releases them.
        freeTape(t);full=noRoom;return false;
    };
    while(r.next()){
        if(valueOp(r.kind,r.op))continue;
        const std::uint32_t* a=r.op;
        Entry e{};e.kind=std::uint8_t(r.kind);
        switch(r.kind){
        case PacketOp::bp:case PacketOp::cp:e.a=a[1];e.b=a[2];break;
        case PacketOp::bpMasked:e.a=a[1];e.b=a[2];e.c=a[3];break;
        case PacketOp::bind:{
            e.slot=std::uint8_t(a[1]);e.stride=std::uint8_t(a[1]>>8);e.little=std::uint8_t((a[1]>>16)&1);
            e.pointer=reinterpret_cast<std::uintptr_t>(pointerAt(a+2));e.a=a[4];e.b=block->bindingCount;
            Binding& resolved=bindings[block->bindingCount];
            if(!p.tapeResolve(e.pointer,e.a,e.little!=0,resolved))return fail(false);
            std::uint32_t size=0;live|=CommandProcessor::tapeLiveAddress(resolved,size)!=0;
            ++block->bindingCount;
            break;}
        case PacketOp::list:case PacketOp::diff:{
            bool noRoom=false;
            const std::uint32_t segment=internSegment(p,static_cast<const std::uint8_t*>(pointerAt(a+1)),a[3],r.kind==PacketOp::diff,noRoom);
            if(!segment)return fail(noRoom);
            e.a=segment;
            const Segment& s=segmentAt(segment);
            for(unsigned b=0;b<s.bindingCount;++b){std::uint32_t size=0;live|=CommandProcessor::tapeLiveAddress(s.bindings()[b],size)!=0;}
            break;}
        case PacketOp::tapeShape:{
            QueuedShape shape;std::memcpy(static_cast<void*>(&shape),a+1,sizeof(shape));
            e.pointer=reinterpret_cast<std::uintptr_t>(shape.list);e.a=shape.listBytes;e.b=shape.generation;
            break;}
        default:return fail(false);
        }
        block->entries()[block->entryCount++]=e;
    }
    if(block->entryCount!=entryCount||block->bindingCount!=bindingCount)return fail(false);
    t.registry=p.memoryRegistry().generation();t.liveEpoch=p.liveEpoch();t.live=live;
    t.refresh=false;t.changedHash=0;t.changedSame=0;t.form=0;
    t.materialHash=0;t.materialEpoch=nextMaterialEpoch();
    ++game.stats.built;
    return true;
}

// ---- applying a record ----
using ShapeFn=void(*)(void* context,const QueuedShape&,const CommandRegisters&,const CommandProcessor::ArrayBindings&);
// A masked BP write as its two plain writes: the same bank, epochs and
// command count as writeBpMasked (gx_commands.hpp), without that call's
// counters, which belong to the game thread's own typed setters (the
// consumer makes these writes too).
bool maskedBp(CommandProcessor& p,std::uint32_t reg,std::uint32_t mask,std::uint32_t value){
    return p.writeBp(0xfe,mask&0xffffff)&&p.writeBp(std::uint8_t(reg),value);
}
// One captured operation on a processor, through the entry point the
// original path ends in.
bool applyOp(CommandProcessor& p,const std::uint32_t* a,std::uint32_t words){
    const PacketOp kind=PacketOp(a[0]&0xff);
    if((a[0]>>8)!=words)return false;
    switch(kind){
    case PacketOp::bp:return words==3&&p.writeBp(std::uint8_t(a[1]),a[2]);
    case PacketOp::bpMasked:return words==4&&maskedBp(p,a[1],a[2],a[3]);
    case PacketOp::cp:return words==3&&p.writeCp(std::uint8_t(a[1]),a[2]);
    case PacketOp::xf:return words>=4&&a[2]==words-3&&p.writeXf(std::uint16_t(a[1]),{a+3,a[2]});
    case PacketOp::bytes:return words>=3&&(a[1]+3)/4==words-2&&p.execute({reinterpret_cast<const std::uint8_t*>(a+2),a[1]});
    case PacketOp::bind:return words==5&&p.bindArray(a[1]&0xff,pointerAt(a+2),a[4],std::uint8_t(a[1]>>8),(a[1]>>16)&1);
    case PacketOp::indexed:{
        const std::uint32_t count=((a[1]>>16)>>12)+1;
        return words==4+count&&p.loadIndexedValues(std::uint8_t(a[1]),std::uint16_t(a[1]>>16),{reinterpret_cast<const std::uint8_t*>(a+4),count*4},a[3]!=0);}
    default:return false;
    }
}
bool applyEntry(CommandProcessor& p,const TapeBlock& block,const Entry& e,bool producer){
    switch(PacketOp(e.kind)){
    case PacketOp::bp:return p.writeBp(std::uint8_t(e.a),e.b);
    case PacketOp::bpMasked:return maskedBp(p,e.a,e.b,e.c);
    case PacketOp::cp:return p.writeCp(std::uint8_t(e.a),e.b);
    case PacketOp::bind:return e.b<block.bindingCount&&p.tapeBind(e.slot,block.bindings()[e.b],e.stride);
    case PacketOp::list:case PacketOp::diff:{
        Segment& s=*game.store.contents<Segment>(e.a);
        if(producer&&game.cacheTransitions&&s.templateCount>=8){
            if(!s.transitionTried&&game.transitionCount<224){
                s.transitionTried=true;
                auto* t=new(std::nothrow) CommandProcessor::TapeTransition;
                if(t&&t->prepare(s.entries(),s.templateCount)){s.producerTransition=t;++game.transitionCount;}
                else delete t;
            }
            if(s.producerTransition){
                bool reused=false;
                const bool ok=p.tapeRunCached(*s.producerTransition,s.entries(),s.templateCount,s.commands,s.bytes(),s.bindings(),reused);
                if(reused)++game.stats.transitionHits;else ++game.stats.transitionMisses;
                return ok;
            }
        }
        return p.tapeRun(s.entries(),s.templateCount,s.commands,s.bytes(),s.bindings());}
    default:return false;
    }
}
// A record on a processor: the consumer's copy of the bank, the game
// thread's own bank, or verify mode's scratch. `shape` is called with each
// shape under the bank and bindings of that moment.
bool apply(const std::uint32_t* body,std::size_t words,CommandProcessor& p,ShapeFn shape,void* context,bool producer=false){
    drawnEpochValid=false;
    if(words<2||!game.store.words||body[0]<blockHeader||body[0]>=game.store.capacity)return false;
    const auto& block=*game.store.contents<TapeBlock>(body[0]);
    if(block.serial!=body[1])return false;
    std::size_t at=2;
    while(at<words){
        const std::uint32_t* a=body+at;
        const std::uint32_t count=a[0]>>8;
        if(!count||count>words-at)return false;
        switch(a[0]&0xff){
        case itemSegment:{
            const std::uint32_t first=a[1]&0xffff,entries=a[1]>>16;
            if(count!=2||first+entries>block.entryCount)return false;
            for(std::uint32_t i=0;i<entries;++i)if(!applyEntry(p,block,block.entries()[first+i],producer))return false;
            break;}
        case itemOp:
            if(count<2||!applyOp(p,a+1,count-1))return false;
            break;
        case itemList:{
            if(count<3||a[1]>=block.entryCount)return false;
            const Entry& e=block.entries()[a[1]];
            if(e.kind!=std::uint8_t(PacketOp::list)&&e.kind!=std::uint8_t(PacketOp::diff))return false;
            const Segment& s=segmentAt(e.a);
            // Only a list without array bases travels as values (compare()).
            if(s.size!=a[2]||count!=3+(a[2]+3)/4||s.bindingCount)return false;
            if(!p.tapeRun(s.entries(),s.templateCount,s.commands,reinterpret_cast<const std::uint8_t*>(a+3),nullptr))return false;
            break;}
        case itemShape:{
            if(count!=2+shapeWords||a[1]>=block.entryCount)return false;
            if(shape){
                QueuedShape queued;std::memcpy(static_cast<void*>(&queued),a+2,sizeof(queued));
                // The entry's consumer word belongs to whoever draws. The
                // worker may write it: the block outlives this run because
                // every freeTape needs lastPicture!=game.picture (or 600
                // pictures unused), tapes ship only from the painter (tick
                // 0, once per loop pass) and the loop's frameEnd sync drains
                // the worker before the next painter moves game.picture.
                drawnShapeWord=const_cast<std::uint32_t*>(&block.entries()[a[1]].consumer);
                shape(context,queued,p.registers(),p.currentArrayBindings());
                drawnShapeWord=nullptr;
            }
            break;}
        case itemEpoch:
            if(count!=2)return false;
            drawnEpoch=a[1];drawnEpochValid=true;
            break;
        default:return false;
        }
        at+=count;
    }
    return at==words;
}

// A run belongs to the worker until the game next needs its bank. If the
// worker already consumed that exact publication, acquire its final state.
// Otherwise finish just the register writes on the game thread, without
// parking the worker. The immutable segments live through the picture.
void materialize(){
    auto* stream=game.pendingStream;
    if(!stream)return;
    game.pendingStream=nullptr;
    stream->setNativePending(false);
    auto& p=stream->nativeProcessor();
    p.onTapeRead(nullptr);
    static const auto index=registerGxNamedProfile("tape.materialize");
    GxNamedProfileScope scope(index);
    if(gxworker::queue().takeCompletedTape(game.pendingPublication,p)){
        game.stats.acquiredPackets+=game.pendingPackets;
    }else{
        const auto saved=p.tapeLogOff();
        for(std::uint32_t at=0;at<game.pendingWords;){
            const auto count=game.pendingBodies[at++];
            if(!apply(game.pendingBodies+at,count,p,nullptr,nullptr,true)){
                ++game.stats.applyFailures;stream->nativeReject();break;
            }
            at+=count;
        }
        p.tapeLogOn(saved);
        game.stats.localPackets+=game.pendingPackets;
    }
    game.pendingWords=game.pendingPackets=0;
}

// ---- a packet's notes against its tape ----
// BP writes of the TEV colour registers (0xe0-0xe7) and of the fog colour
// (0xf2): the material epoch leaves them out, as it leaves out inline diff
// lists. A drawing side plans the constants they become from its bank
// (gx_command_draw.cpp nativeDynamic and linkPicaDraw).
bool dynamicColour(PacketOp kind,const std::uint32_t* a){
    return kind!=PacketOp::cp&&((a[1]>=0xe0&&a[1]<=0xe7)||a[1]==0xf2);
}
// Miss::none: a hit, and game.body holds its record (`bodyWords`).
Miss compare(Tape& t,const gx::PacketCapture& c,const CommandProcessor& p,std::uint32_t& bodyWords){
    if(t.refresh)return Miss::refresh;
    if(t.registry!=p.memoryRegistry().generation())return Miss::registry;
    if(t.live&&t.liveEpoch!=p.liveEpoch()){
        ++game.stats.reproofs;
        if(!prove(t,p))return Miss::proof;
        t.liveEpoch=p.liveEpoch();
    }
    const auto& block=*game.store.contents<TapeBlock>(t.block);
    const Entry* entries=block.entries();
    // The epoch item comes first; its value is known at the end.
    std::uint32_t* out=game.body;std::uint32_t used=4;
    out[0]=t.block;out[1]=block.serial;out[2]=itemEpoch|(2u<<8);out[3]=0;
    unsigned cursor=0;int first=-1;
    bool fullMask=true;
    std::uint32_t references=0,inlineOps=0,inlineLists=0,changedLists=0,changedOps=0,changed=0;
    // The material epoch's own hash: `changed` without the dynamic colours.
    std::uint32_t materialChanged=0;bool materialMoved=false;
    auto close=[&]{
        if(first<0)return;
        out[used]=itemSegment|(2u<<8);out[used+1]=std::uint32_t(first)|(std::uint32_t(cursor-first)<<16);used+=2;first=-1;
    };
    // Room for the item and a segment item behind it.
    auto room=[&](std::uint32_t count){return bodyCapacity-used>=count+2;};
    auto value=[&](const std::uint32_t* op,std::uint32_t count){
        close();
        if(!room(1+count))return false;
        out[used]=itemOp|((1+count)<<8);std::memcpy(out+used+1,op,count*4);used+=1+count;
        return true;
    };
    auto list=[&](std::uint32_t entry,const std::uint8_t* bytes,std::uint32_t size){
        close();
        const std::uint32_t count=3+(size+3)/4;
        if(!room(count))return false;
        out[used]=itemList|(count<<8);out[used+1]=entry;out[used+2]=size;out[used+count-1]=0;
        std::memcpy(out+used+3,bytes,size);used+=count;
        return true;
    };
    Reader r{c.words,c.words+c.used};
    while(r.next()){
        const std::uint32_t* a=r.op;
        if(valueOp(r.kind,a)){
            // Raw words may leave a mask. A later explicit BP write can still
            // prove that the next packet starts with the full mask.
            if(r.kind==PacketOp::bytes)fullMask=false;
            if(!value(a,r.words))return Miss::recordFull;
            ++inlineOps;continue;
        }
        if(cursor>=block.entryCount)return Miss::opCount;
        const Entry& e=entries[cursor];
        if(e.kind!=std::uint8_t(r.kind))return Miss::opKind;
        switch(r.kind){
        case PacketOp::bp:case PacketOp::cp:case PacketOp::bpMasked:{
            if(r.kind!=PacketOp::cp)fullMask=a[1]!=0xfe||(a[r.kind==PacketOp::bp?2:3]&0xffffff)==0xffffff;
            if(e.a!=a[1])return Miss::opKind;
            const bool same=r.kind==PacketOp::bpMasked?e.b==a[2]&&e.c==a[3]:e.b==a[2];
            if(same){if(first<0)first=int(cursor);++references;}
            else{
                if(!value(a,r.words))return Miss::recordFull;
                ++changedOps;changed=mix(changed^cursor,a,r.words*4);
                if(!dynamicColour(r.kind,a)){materialMoved=true;materialChanged=mix(materialChanged^cursor,a,r.words*4);}
            }
            break;}
        case PacketOp::bind:{
            if(e.slot!=std::uint8_t(a[1]))return Miss::opKind;
            const bool same=e.stride==std::uint8_t(a[1]>>8)&&e.little==std::uint8_t((a[1]>>16)&1)&&
                e.pointer==reinterpret_cast<std::uintptr_t>(pointerAt(a+2))&&e.a==a[4];
            if(same){if(first<0)first=int(cursor);++references;}
            else{
                if(!value(a,r.words))return Miss::recordFull;
                ++changedOps;changed=mix(changed^cursor,a,r.words*4);
                materialMoved=true;materialChanged=mix(materialChanged^cursor,a,r.words*4);
            }
            break;}
        case PacketOp::list:case PacketOp::diff:{
            const Segment& s=segmentAt(e.a);
            const auto* bytes=static_cast<const std::uint8_t*>(pointerAt(a+1));
            if(s.size!=a[3])return Miss::listSize;
            if(s.lastBp>=0){
                const auto* bp=bytes+s.lastBp;
                fullMask=bp[1]!=0xfe||(bp[2]==255&&bp[3]==255&&bp[4]==255);
            }
            if(!std::memcmp(bytes,s.bytes(),s.size)){
                if(first<0)first=int(cursor);
                ++references;
                if(r.kind==PacketOp::diff)++game.stats.referencedDiffs;
                break;
            }
            // Its values moved: the list travels, if it still parses as kept.
            if(s.bindingCount)return Miss::listBases;
            if(!CommandProcessor::tapeTemplateMatches(s.entries(),s.templateCount,bytes))return Miss::listStructure;
            if(!list(cursor,bytes,s.size))return Miss::recordFull;
            if(r.kind==PacketOp::diff)++inlineLists;
            else{
                ++changedLists;changed=mix(changed^cursor,bytes,s.size);
                materialMoved=true;materialChanged=mix(materialChanged^cursor,bytes,s.size);
            }
            break;}
        case PacketOp::tapeShape:{
            QueuedShape shape;std::memcpy(static_cast<void*>(&shape),a+1,sizeof(shape));
            if(e.pointer!=reinterpret_cast<std::uintptr_t>(shape.list)||e.a!=shape.listBytes||e.b!=shape.generation)return Miss::shape;
            close();
            if(!room(2+shapeWords))return Miss::recordFull;
            out[used]=itemShape|(std::uint32_t(2+shapeWords)<<8);out[used+1]=cursor;std::memcpy(out+used+2,a+1,shapeWords*4);used+=2+shapeWords;
            break;}
        default:return Miss::opKind;
        }
        ++cursor;
    }
    if(r.at!=r.end||cursor!=block.entryCount)return Miss::opCount;
    close();
    bodyWords=used;
    // A call or list that holds new values for good (a texture was swapped,
    // an animation ended on other values) is kept again: two pictures with
    // the same changed values, then the next picture makes the tape anew.
    if(changedOps||changedLists){
        if(!changed)changed=1;
        if(changed==t.changedHash){if(++t.changedSame>=2)t.refresh=true;}
        else{t.changedHash=changed;t.changedSame=0;}
    }else{t.changedHash=0;t.changedSame=0;}
    // Material epoch: the same calls and lists differ from the tape as at the
    // last comparison (or none does) -> the same epoch. Value operations
    // (XF writes, matrices, raw bytes, indexed loads), inline diff lists and
    // the dynamic colour writes travel every picture and are not part of it:
    // what a drawing side builds from them it checks itself
    // (gx_command_draw.cpp linkPicaDraw). Idempotent: a comparison whose
    // record does not ship and its repetition by the walk give the same epoch.
    const std::uint32_t material=materialMoved?(materialChanged?materialChanged:1u):0u;
    if(!t.materialEpoch||material!=t.materialHash){t.materialHash=material;t.materialEpoch=nextMaterialEpoch();}
    out[3]=t.materialEpoch;
    auto& st=game.stats;
    st.referenced+=references;st.inlineOps+=inlineOps;st.inlineLists+=inlineLists;st.changedLists+=changedLists;st.changedOps+=changedOps;
    st.bodyWords+=used;
    game.endsWithFullMask=fullMask;
    return Miss::none;
}

// The notes on the game thread's processor, in their order, through the
// entry points the stream would have called: the original path, later.
bool flush(CommandStream& s,const gx::PacketCapture& c){
    materialize();
    auto& p=s.nativeProcessor();
    const bool fast=features::on(features::Id::packetPaint),direct=features::on(features::Id::paintCalls);
    Reader r{c.words,c.words+c.used};
    while(r.next()){
        const std::uint32_t* a=r.op;bool ok=true;
        switch(r.kind){
        case PacketOp::list:case PacketOp::diff:
            ok=p.executeList({static_cast<const std::uint8_t*>(pointerAt(a+1)),a[3]},fast,direct);break;
        case PacketOp::indexed:
            // Read again through the binding, as the original call.
            ok=p.loadIndexed(std::uint8_t(a[1]),std::uint16_t(a[2]),std::uint16_t(a[1]>>16));break;
        case PacketOp::tapeShape:{
            QueuedShape shape;std::memcpy(static_cast<void*>(&shape),a+1,sizeof(shape));
            if(game.hooks.drawShape)game.hooks.drawShape(shape);
            break;}
        // The original path itself: its own call, counters and all.
        case PacketOp::bpMasked:ok=r.words==4&&p.writeBpMasked(std::uint8_t(a[1]),a[2],a[3]);break;
        default:ok=applyOp(p,a,r.words);break;
        }
        if(!ok){s.nativeReject();return false;}
    }
    return true;
}
void touch(Tape& t){t.lastPicture=game.picture;t.missStreak=0;}
void describe(const char* what,unsigned index,std::uint32_t expected,std::uint32_t real){
    auto& st=game.stats;
    if(st.firstMismatch[0])return;
    std::snprintf(st.firstMismatch,sizeof(st.firstMismatch),"%s %u: tape %08lx original %08lx",what,index,
                  static_cast<unsigned long>(expected),static_cast<unsigned long>(real));
}
std::uint32_t fieldsSum(const QueuedShape& shape){
    QueuedShape fields=shape;fields.bankSum=0;
    return mix(0x811C9DC5u,&fields,sizeof(fields));
}
void seeExpected(void*,const QueuedShape& shape,const CommandRegisters& bank,const CommandProcessor::ArrayBindings& arrays){
    if(game.expectedCount<seenCapacity)
        game.expected[game.expectedCount]={bankSum(bank),mix(0x811C9DC5u,&arrays,sizeof(arrays)),fieldsSum(shape)};
    ++game.expectedCount;
}
void seeReal(const CommandRegisters& bank,const CommandProcessor::ArrayBindings& arrays,const gx::TargetExtent&,const QueuedShape& shape){
    if(game.realCount<seenCapacity)
        game.real[game.realCount]={bankSum(bank),mix(0x811C9DC5u,&arrays,sizeof(arrays)),fieldsSum(shape)};
    ++game.realCount;
}
void hashTapeShape(void* context,const QueuedShape& shape,const CommandRegisters& bank,const CommandProcessor::ArrayBindings& arrays){
    static_cast<gxworker::Queue*>(context)->hashTapeShape(bank,arrays,gx::currentTargetExtent,shape);
}
// A hit's record (game.body), from a capture's notes or from direct ones:
// queued in the packet's place, and on the game thread's own bank by the
// tapes' rules (applied now, or the worker's until the bank is next needed).
// verify: the tapes' verify mode applied it to the scratch bank instead (the
// caller has the original code run and calls verified()). unverifiable: that
// mode found no memory. refused: the ring would not take the record.
enum class Ship:std::uint8_t {done,verify,unverifiable,refused};
Ship ship(Tape& t,CommandStream& s,std::uint32_t words,unsigned shapes,std::uint32_t stateHash,bool handoffChosen){
    auto& st=game.stats;
    auto& p=s.nativeProcessor();
    static const auto pushIndex=registerGxNamedProfile("tape.push"),applyIndex=registerGxNamedProfile("tape.apply");
    if(game.mode==Mode::verify){
        // The record on a scratch processor that starts from this bank,
        // then the original code (the caller runs it), compared in
        // verified().
        if(!game.scratch){
            game.scratch=new(std::nothrow)CommandProcessor(p.memoryRegistry());
            game.expected=new(std::nothrow)Seen[seenCapacity];game.real=new(std::nothrow)Seen[seenCapacity];
            if(game.scratch)game.scratch->setLiveArrayResolver(p.liveResolver());
        }
        if(!game.scratch||!game.expected||!game.real||!game.scratch->adopt(p.registers(),p.arrayBindings()))return Ship::unverifiable;
        game.expectedCount=0;game.realCount=0;
        game.verifyApplied=apply(game.body,words,*game.scratch,seeExpected,nullptr,true);
        game.verifyState=stateHash;game.verifying=true;game.stream=&s;
        touch(t);
        gxworker::Queue::shapeObserver=seeReal;
        return Ship::verify;
    }
    auto& queue=gxworker::queue();
    bool handoff=handoffChosen&&game.endsWithFullMask&&!queue.hashing();
    if(handoff&&!game.pendingBodies){
        game.pendingBodies=new(std::nothrow)std::uint32_t[pendingCapacity];
        if(!game.pendingBodies){game.handoff=game.directHandoff=handoff=false;}
    }
    if(game.pendingStream&&(!handoff||1+words>pendingCapacity-game.pendingWords||game.pendingPublication!=queue.publication()))
        materialize();
    GxNamedProfileSpan pushSpan(pushIndex);
    Lap pushLap(st.ticksPush);
    const bool pushed=game.pendingStream
        ?queue.continueTape(game.pendingPublication,gx::currentTargetExtent,game.body,words,shapes)
        :queue.pushTape(p.registers(),p.bankStores(),p.currentArrayBindings(),gx::currentTargetExtent,game.body,words,shapes,handoff);
    pushLap.stop();
    pushSpan.stop();
    if(!pushed)return Ship::refused;
    p.restartBankLog();
    if(handoff){
        game.pendingBodies[game.pendingWords++]=words;
        std::memcpy(game.pendingBodies+game.pendingWords,game.body,words*sizeof(std::uint32_t));
        game.pendingWords+=words;
        ++game.pendingPackets;
        game.pendingPublication=queue.publication();
        game.pendingStream=&s;
        s.setNativePending(true);
        p.onTapeRead(materialize);
        ++st.hits;touch(t);
        return Ship::done;
    }
    // The same record on this thread's own bank; the worker has its
    // writes already, so the log takes none of them.
    GxNamedProfileScope scope(applyIndex);
    Lap applyLap(st.ticksApply);
    const auto saved=p.tapeLogOff();
    const bool ok=apply(game.body,words,p,queue.hashing()?hashTapeShape:nullptr,&queue,true);
    p.tapeLogOn(saved);
    applyLap.stop();
    if(!ok){++st.applyFailures;s.nativeReject();}
    ++st.hits;touch(t);
    return Ship::done;
}
// Direct notes that did not stand for the walk for a reason of their own (a
// case they do not cover, another form). A packet whose notes keep ending so
// would pay for them and for the walk in every picture: after three in a row
// it rests for a second, and after that one more failure rests it again.
constexpr std::uint32_t directRestPictures=30;
// `nativeall`: a packet of another actor than the player that gives up three
// times rests ten times longer, and while it rests it is walked with the
// ordinary tape (begin without `full`), not with a full one made again in
// every picture (J3DPacket.cpp asks directResting).
constexpr std::uint32_t directRestOtherPictures=300;
bool directOwnerIsPlayer=true;
void directGaveUp(Tape* t){
    if(!t)return;
    if(t->directStreak<3)++t->directStreak;
    if(t->directStreak>=3)t->directRest=game.picture+(directOwnerIsPlayer?directRestPictures:directRestOtherPictures);
}
// A new picture: the tapes' own count of them, and the sweep.
void turnPicture(std::uint32_t picture){
    if(picture==game.picture)return;
    game.picture=picture;game.builds=0;++game.stats.pictures;
    // A tape nothing asked for in twenty seconds: its packet is gone.
    Tape& old=game.tapes[game.sweep++%tapeCapacity];
    if(old.packet&&picture-old.lastPicture>600){freeTape(old);old={};}
}
// Verify mode of the direct notes (link-native.txt v): the notes kept by
// directEnd against the walk's notes `c` (null: the walk's capture ended
// inside the packet), the two record bodies and the two J3D states.
void checkKept(const gx::PacketCapture* c,Miss walkMiss,std::uint32_t walkWords,std::uint32_t walkState){
    auto& ds=game.direct;
    game.kept=false;
    ++ds.verifyChecked;
    char line[sizeof(ds.firstDifference)];line[0]=0;
    const auto& n=game.notes;
    if(!c)std::snprintf(line,sizeof(line),"walk: its capture ended inside the packet (%s)",game.stats.firstEnd?game.stats.firstEnd:"?");
    else if(n.used!=c->used||std::memcmp(n.words,c->words,std::size_t(n.used)*4)){
        Reader a{n.words,n.words+n.used},b{c->words,c->words+c->used};
        for(unsigned op=0;;++op){
            const bool more=a.next(),other=b.next();
            if(!more||!other){
                std::snprintf(line,sizeof(line),"notes op %u: direct %s, walk %s",op,more?"goes on":"ends",other?"goes on":"ends");
                break;
            }
            if(a.words==b.words&&!std::memcmp(a.op,b.op,std::size_t(a.words)*4))continue;
            std::uint32_t word=0;
            while(word<a.words&&word<b.words&&a.op[word]==b.op[word])++word;
            std::snprintf(line,sizeof(line),"notes op %u kind %u/%u word %lu: direct %08lx walk %08lx",op,unsigned(a.kind),unsigned(b.kind),
                static_cast<unsigned long>(word),static_cast<unsigned long>(word<a.words?a.op[word]:0),
                static_cast<unsigned long>(word<b.words?b.op[word]:0));
            break;
        }
    }else if(game.keptMiss!=walkMiss)
        std::snprintf(line,sizeof(line),"outcome: direct miss %u, walk miss %u",unsigned(game.keptMiss),unsigned(walkMiss));
    else if(walkMiss==Miss::none&&(game.keptWords!=walkWords||std::memcmp(game.keptBody,game.body,std::size_t(walkWords)*4))){
        // The item of the walk's body the first other word lies in.
        std::uint32_t word=0;
        while(word<walkWords&&word<game.keptWords&&game.keptBody[word]==game.body[word])++word;
        std::uint32_t at=2,item=0;
        while(at<walkWords&&at+(game.body[at]>>8)<=word&&(game.body[at]>>8)){at+=game.body[at]>>8;++item;}
        std::snprintf(line,sizeof(line),"body item %lu kind %lu entry %lu word %lu: direct %08lx walk %08lx (words %lu/%lu)",
            static_cast<unsigned long>(item),static_cast<unsigned long>(at<walkWords?game.body[at]&0xff:0),
            static_cast<unsigned long>(at+1<walkWords?game.body[at+1]&0xffff:0),static_cast<unsigned long>(word>=at?word-at:word),
            static_cast<unsigned long>(word<game.keptWords?game.keptBody[word]:0),static_cast<unsigned long>(word<walkWords?game.body[word]:0),
            static_cast<unsigned long>(game.keptWords),static_cast<unsigned long>(walkWords));
    }else if(game.keptState!=walkState)
        std::snprintf(line,sizeof(line),"J3D state: direct %08lx walk %08lx",static_cast<unsigned long>(game.keptState),
            static_cast<unsigned long>(walkState));
    if(!line[0]){++ds.verifyEqual;return;}
    ++ds.verifyDifferent;
    if(!ds.firstDifference[0])std::memcpy(ds.firstDifference,line,sizeof(line));
}

// ---- resident room packets (packet_tape.hpp; `bgresident`) ----
// The kept records' own store, apart from the tapes': a kept record is never
// a reason to evict a tape. Made at the first record kept.
bool residentStorage(){
    auto& store=game.residentStore;
    if(store.words)return true;
    if(store.failed)return false;
    const std::uint32_t words=game.residentKilobytes?game.residentKilobytes*256u:defaultResidentWords;
    game.residentSteps=new(std::nothrow)ResidentStep[residentStepCapacity];
    store.words=static_cast<std::uint32_t*>(::operator new(std::size_t(words)*4,std::align_val_t(8),std::nothrow));
    if(!store.words||!game.residentSteps){
        if(store.words)::operator delete(store.words,std::align_val_t(8));
        store.words=nullptr;store.failed=true;
        if(game.hooks.report)game.hooks.report("Native bgresident: no memory for the kept records; room packets keep the comparison\n");
        return false;
    }
    store.capacity=words;store.format();
    game.resident.storeWords=words;
    return true;
}
// Room for `words`: the kept record of the tape used longest ago (and not in
// this picture) gives its place, a few times at most.
std::uint32_t residentAllocate(std::uint32_t words,const Tape* keep){
    for(unsigned tries=0;tries<8;++tries){
        if(const std::uint32_t at=game.residentStore.allocate(words))return at;
        Tape* oldest=nullptr;
        for(unsigned i=0;i<tapeCapacity;++i){
            Tape& t=game.tapes[i];
            if(!t.resident||&t==keep||t.lastPicture==game.picture)continue;
            if(!oldest||game.picture-t.lastPicture>game.picture-oldest->lastPicture)oldest=&t;
        }
        if(!oldest)return 0;
        releaseResident(*oldest);++game.resident.evicted;
    }
    return 0;
}
// After a comparison of the room packet's notes `n` that shipped its record
// (game.body, `bodyWords`): the record and its layout are kept with the tape.
// Only a record whose calls and material lists are all references to the
// tape is kept (its comparison moved neither the material epoch nor the
// count towards keeping changed values again); any other leaves the packet
// to the comparison.
void residentMake(Tape& t,const linknative::Notes& n,std::uint32_t bodyWords){
    auto& rs=game.resident;
    auto refuse=[&]{releaseResident(t);++rs.notKept;};
    if(!residentStorage()){++rs.noRoom;return;}
    const auto& block=*game.store.contents<TapeBlock>(t.block);
    const std::uint32_t* body=game.body;
    if(bodyWords<4||body[2]!=(itemEpoch|(2u<<8))||body[3]!=t.materialEpoch)return refuse();
    ResidentStep* steps=game.residentSteps;
    unsigned count=0;int open=-1;
    std::uint32_t keptWords=0,at=4,entry=0,remaining=0;
    std::uint32_t referenced=0,inlineOps=0,inlineLists=0,referencedDiffs=0;
    auto push=[&](const ResidentStep& step){if(count>=residentStepCapacity)return false;steps[count++]=step;return true;};
    Reader r{n.words,n.words+n.used};
    while(r.next()){
        const std::uint32_t offset=std::uint32_t(r.op-n.words);
        if(valueOp(r.kind,r.op)){
            // compare() closes the run of references before a value item.
            open=-1;
            if(remaining||at+1+r.words>bodyWords||body[at]!=(itemOp|((1+r.words)<<8))||std::memcmp(body+at+1,r.op,std::size_t(r.words)*4))
                return refuse();
            if(!push({stepValue,std::uint8_t(r.kind==PacketOp::bytes?2:0),0,0,offset,r.words,at,0,0,0,0}))return refuse();
            at+=1+r.words;++inlineOps;
            continue;
        }
        if(entry>=block.entryCount)return refuse();
        const Entry& e=block.entries()[entry];
        if(!remaining&&at+2<=bodyWords&&(body[at]&0xff)==itemSegment){
            if((body[at]>>8)!=2||(body[at+1]&0xffff)!=entry||!(body[at+1]>>16))return refuse();
            remaining=body[at+1]>>16;at+=2;
        }
        if(remaining){
            // A reference to the tape's entry.
            --remaining;++referenced;
            switch(r.kind){
            case PacketOp::list:case PacketOp::diff:
                open=-1;
                if(r.kind==PacketOp::diff)++referencedDiffs;
                if(!push({stepList,0,std::uint8_t(r.kind==PacketOp::diff),0,offset,r.words,0,e.a,r.op[0],r.op[3],
                          r.kind==PacketOp::list&&offset==n.materialAt?n.materialRevision:0}))return refuse();
                break;
            case PacketOp::bp:case PacketOp::bpMasked:case PacketOp::cp:case PacketOp::bind:{
                // compare()'s full mask after this call.
                std::uint8_t mask=0;
                if(r.kind!=PacketOp::cp&&r.kind!=PacketOp::bind)
                    mask=r.op[1]!=0xfe||(r.op[r.kind==PacketOp::bp?2:3]&0xffffff)==0xffffff?1:2;
                if(open<0){
                    if(!push({stepUnchanging,0,0,0,offset,0,0,keptWords,0,0,0}))return refuse();
                    open=int(count-1);
                }
                steps[open].words+=r.words;keptWords+=r.words;
                if(mask)steps[open].mask=mask;
                break;}
            default:return refuse();
            }
            ++entry;continue;
        }
        // An item of its own for this entry: a differential list with this
        // picture's bytes, or a shape. A changed call or material list is
        // not kept.
        if(at+2>bodyWords||body[at+1]!=entry)return refuse();
        const std::uint32_t item=body[at]&0xff,itemWords=body[at]>>8;
        if(!itemWords||itemWords>bodyWords-at)return refuse();
        open=-1;
        if(item==itemList&&r.kind==PacketOp::diff){
            if(!push({stepList,0,1,0,offset,r.words,at,e.a,r.op[0],r.op[3],0}))return refuse();
            ++inlineLists;
        }else if(item==itemShape&&r.kind==PacketOp::tapeShape){
            if(r.words!=1+shapeWords||!push({stepShape,0,0,0,offset,r.words,at,0,0,0,0}))return refuse();
        }else return refuse();
        at+=itemWords;++entry;
    }
    if(r.at!=r.end||at!=bodyWords||remaining||entry!=block.entryCount)return refuse();
    const std::uint32_t need=std::uint32_t(sizeof(ResidentHead)/4+count*(sizeof(ResidentStep)/4))+keptWords+bodyWords;
    auto& store=game.residentStore;
    if(t.resident&&store.sizeAt(t.resident-blockHeader)-blockHeader<need)releaseResident(t);
    if(!t.resident){
        t.resident=residentAllocate(need,&t);
        if(!t.resident){++rs.noRoom;return;}
    }
    auto* head=store.contents<ResidentHead>(t.resident);
    *head={block.serial,t.form,t.materialEpoch,n.used,n.ops,n.shapes,bodyWords,count,keptWords,
           referenced,inlineOps,inlineLists,referencedDiffs,0};
    std::memcpy(static_cast<void*>(head->stepAt()),steps,count*sizeof(ResidentStep));
    std::uint32_t* kept=head->kept();
    for(unsigned i=0;i<count;++i)if(steps[i].kind==stepUnchanging)
        std::memcpy(kept+steps[i].place,n.words+steps[i].notesAt,std::size_t(steps[i].words)*4);
    std::memcpy(head->body(),body,std::size_t(bodyWords)*4);
    ++rs.made;
    if(store.used>rs.storePeakWords)rs.storePeakWords=store.used;
}
// The record compare() would make of the notes `n`, from the kept one, into
// `out` (`words`, and compare()'s full mask in `fullMask`). ResidentWhy::none:
// made; anything else: nothing of the tape was touched, the comparison decides.
ResidentWhy residentReplay(const Tape& t,const linknative::Notes& n,const CommandProcessor& p,std::uint32_t* out,
                           std::uint32_t& words,bool& fullMask){
    if(!t.resident)return ResidentWhy::noRecord;
    const auto& head=*game.residentStore.contents<ResidentHead>(t.resident);
    const auto& block=*game.store.contents<TapeBlock>(t.block);
    // compare()'s own refusals (refresh, registry, array proof) and what the
    // record was made under: the same tape, form and material epoch.
    if(head.serial!=block.serial||head.form!=t.form||head.epoch!=t.materialEpoch||t.materialHash||t.refresh||
       t.registry!=p.memoryRegistry().generation()||(t.live&&t.liveEpoch!=p.liveEpoch()))
        return ResidentWhy::tape;
    if(n.used!=head.noteWords||n.ops!=head.noteOps||n.shapes!=head.shapes)return ResidentWhy::length;
    const std::uint32_t* kept=head.kept();const std::uint32_t* body=head.body();
    std::memcpy(out,body,std::size_t(head.bodyWords)*4);
    bool mask=true;
    const ResidentStep* step=head.stepAt();
    for(const ResidentStep* end=step+head.steps;step<end;++step){
        const std::uint32_t* a=n.words+step->notesAt;
        switch(step->kind){
        case stepUnchanging:
            if(std::memcmp(a,kept+step->place,std::size_t(step->words)*4))return ResidentWhy::unchanging;
            if(step->mask)mask=step->mask==1;
            break;
        case stepValue:
            // Its kind and size (the header), register or XF address.
            if(a[0]!=body[step->bodyAt+1]||a[1]!=body[step->bodyAt+2])return ResidentWhy::valueForm;
            std::memcpy(out+step->bodyAt+1,a,std::size_t(step->words)*4);
            if(step->mask)mask=false;
            break;
        case stepList:{
            if(a[0]!=step->header||a[3]!=step->size)return ResidentWhy::listForm;
            const Segment& s=segmentAt(step->place);
            const auto* bytes=static_cast<const std::uint8_t*>(pointerAt(a+1));
            if(s.lastBp>=0){
                const auto* bp=bytes+s.lastBp;
                mask=bp[1]!=0xfe||(bp[2]==255&&bp[3]==255&&bp[4]==255);
            }
            const bool publishedMaterial=step->spare&&step->notesAt==n.materialAt&&step->spare==n.materialRevision;
            if(publishedMaterial)++game.resident.versionedMaterialHits;
            const bool same=publishedMaterial||!std::memcmp(bytes,s.bytes(),s.size);
            if(!step->bodyAt){
                if(!same)return ResidentWhy::listBytes;
            }else{
                if(same)return ResidentWhy::listBytes;
                if(!CommandProcessor::tapeTemplateMatches(s.entries(),s.templateCount,bytes))return ResidentWhy::listShape;
                std::memcpy(out+step->bodyAt+3,bytes,s.size);
            }
            break;}
        case stepShape:{
            if(a[0]!=(std::uint32_t(PacketOp::tapeShape)|(step->words<<8)))return ResidentWhy::shapeForm;
            QueuedShape now,was;
            std::memcpy(static_cast<void*>(&now),a+1,sizeof(now));std::memcpy(static_cast<void*>(&was),body+step->bodyAt+2,sizeof(was));
            if(now.list!=was.list||now.listBytes!=was.listBytes||now.generation!=was.generation)return ResidentWhy::shapeForm;
            std::memcpy(out+step->bodyAt+2,a+1,shapeWords*4);
            break;}
        default:return ResidentWhy::length;
        }
    }
    words=head.bodyWords;fullMask=mask;
    if(residentPlantForTest)[[unlikely]]{residentPlantForTest=false;out[words-1]^=0x00010000u;}
    return ResidentWhy::none;
}
}

bool install(const Hooks& hooks){
    game.hooks=hooks;game.installed=hooks.canQueue&&hooks.drawShape;
    if(game.installed){
        CommandStream::setPacketSettle(&settle);
        gxworker::Queue::captureHook=endCapture;
    }
    return game.installed;
}
void configure(Mode mode,unsigned storeKilobytes,unsigned buildsPerPicture,bool handoff){
    materialize();
    game.handoff=handoff;
    game.mode=mode;game.configured=true;
    if(storeKilobytes&&!game.store.words)game.storeWords=storeKilobytes*256u;
    if(buildsPerPicture)game.buildLimit=buildsPerPicture;
}
void configureFromSd(){
    if(game.configured)return;
    char text[64]{};
    if(auto* file=std::fopen("sdmc:/3ds/DuskLight/packet-tape.txt","rb")){(void)std::fread(text,1,sizeof(text)-1,file);std::fclose(file);}
    Mode chosen=text[0] ? Mode::on : Mode::materialInputs;
    if(text[0]=='0')chosen=Mode::off;
    else if(text[0]=='c')chosen=Mode::census;
    else if(text[0]=='v')chosen=Mode::verify;
    else if(text[0]=='m')chosen=Mode::materialInputs;
    unsigned kilobytes=0,builds=0;
    if(const char* at=std::strstr(text,"kb="))kilobytes=unsigned(std::strtoul(at+3,nullptr,10));
    if(const char* at=std::strstr(text,"builds="))builds=unsigned(std::strtoul(at+7,nullptr,10));
    if(kilobytes&&(kilobytes<64||kilobytes>4096))kilobytes=0;
    configure(chosen,kilobytes,builds,std::strstr(text,"handoff")!=nullptr);
    game.cacheTransitions=std::strstr(text,"uncached")==nullptr;
    if(game.hooks.report){
        char line[200];
        std::snprintf(line,sizeof(line),"Native packet tapes: %s, store %lu KiB, %lu made per picture at most (packet-tape.txt: m material inputs (default), 0 off, 1 full tape, c census, v verify, kb=N, builds=N; switch `tape`)\n",
            chosen==Mode::off?"off":chosen==Mode::census?"census (nothing shipped)":chosen==Mode::verify?"verify (nothing shipped)":chosen==Mode::materialInputs?"material inputs":"on",
            static_cast<unsigned long>(game.storeWords/256),static_cast<unsigned long>(game.buildLimit));
        game.hooks.report(line);
    }
}
Mode mode(){return game.mode;}
bool capturing(){return captureOpen;}

int begin(const void* packet,std::uint32_t& slot,std::uint32_t picture,bool full){
    if(!game.installed||!features::on(features::Id::packetTape))return 0;
    if(!game.configured)configureFromSd();
    if(game.mode==Mode::off||packets::mode()!=packets::Mode::off)return 0;
    auto& st=game.stats;
    auto* s=gx::commandStream();
    if(game.mode==Mode::materialInputs&&!full){
        // A run of direct packets the worker holds ends at the first packet
        // that is not one of them.
        if(game.pendingStream)materialize();
        if(!s||game.materialProcessor||s->capturing()||s->nativePendingRun())return 0;
        game.materialProcessor=&s->nativeProcessor();
        game.materialProcessor->useMaterialInputs(&game.materialInputs);
        return 3;
    }
    if(game.pendingStream&&(s!=game.pendingStream||picture!=game.picture))materialize();
    if(!s||game.open||game.verifying||game.materialProcessor||s->capturing()||(s->nativePendingRun()&&s!=game.pendingStream)||
       !s->nativeCaptureReady()||gx::materialMemoRecording()){
        ++st.refusedStream;return 0;
    }
    if(!game.hooks.canQueue()){++st.refusedQueue;return 0;}
    if(!storage()){++st.refusedStore;return 0;}
    turnPicture(picture);
    Tape* t=tapeOf(packet,slot);
    if(t){
        if(t->skipUntil-picture<0x80000000u&&t->skipUntil!=picture){++st.refusedBackoff;return 0;}
    }else if(game.builds>=game.buildLimit){++st.refusedBudget;return 0;}
    auto& c=game.capture;
    c={};c.words=game.captureWords;c.capacity=captureCapacity;c.tape=true;
    game.stream=s;game.packet=packet;game.open=true;captureOpen=true;game.full=full;
    s->setPacketCapture(&c);
    return game.mode==Mode::verify?2:1;
}
void differential(bool on){if(captureOpen)game.capture.differential=on;}
bool captureShape(const QueuedShape& shape){
    if(!captureOpen)return false;
    auto& c=game.capture;
    if(!shape.list||!shape.listBytes||c.capacity-c.used<1+shapeWords){
        if(!c.ended)c.ended=!shape.listBytes?"empty shape list":"record full";
        endCapture();
        return false;
    }
    std::uint32_t* at=c.words+c.used;
    at[0]=std::uint32_t(PacketOp::tapeShape)|(std::uint32_t(1+shapeWords)<<8);
    std::memcpy(at+1,&shape,sizeof(shape));
    c.used+=1+shapeWords;++c.ops;++c.shapes;
    return true;
}
bool settle(CommandStream& s){
    if(game.open&&s.capturing()==&game.capture){
        auto& st=game.stats;
        ++st.ended;
        if(!st.firstEnd)st.firstEnd=game.capture.ended?game.capture.ended:"GPU work";
        s.setPacketCapture(nullptr);game.open=false;captureOpen=false;
        return flush(s,game.capture);
    }
    if(game.pendingStream==&s){materialize();return s.error()==gx::StreamError::none;}
    return packets::settleStream(s);
}
void endCapture(){
    if(game.open&&game.stream)(void)settle(*game.stream);
    else packets::endCapture();
}
bool end(const void* packet,std::uint32_t& slot,std::uint32_t stateHash){
    if(game.materialProcessor){
        game.materialProcessor->useMaterialInputs(nullptr);
        game.materialProcessor=nullptr;
        return false;
    }
    auto& st=game.stats;
    Tape* t=tapeOf(packet,slot);
    const bool fullTape=game.full;game.full=false;
    const bool kept=game.kept&&game.keptPacket==packet;
    if(!game.open){
        // The capture ended inside the packet (settle): its notes ran, the
        // rest of the packet went the original way. A packet that does this
        // (CPU-skinned arrays, an immediate draw inside it) is left alone
        // for a while.
        if(kept)checkKept(nullptr,Miss::first,0,stateHash);
        if(!t&&game.builds<game.buildLimit){t=newTape(packet,slot);++game.builds;}
        if(t){
            if(t->lastPicture!=game.picture)freeTape(*t);
            if(t->missStreak<8)++t->missStreak;
            t->skipUntil=game.picture+(8u<<t->missStreak);
        }
        ++st.untapeable;
        return false;
    }
    auto& s=*game.stream;auto& c=game.capture;
    s.setPacketCapture(nullptr);game.open=false;captureOpen=false;
    auto& p=s.nativeProcessor();
    ++st.packets;st.shapes+=c.shapes;st.captureWords+=c.used;
    Miss miss=Miss::first;std::uint32_t words=0;
    // Profiled pictures: where the end of a noted packet goes.
    static const auto compareIndex=registerGxNamedProfile("tape.compare"),flushIndex=registerGxNamedProfile("tape.flush"),
        buildIndex=registerGxNamedProfile("tape.build");
    if(t&&t->block){GxNamedProfileScope scope(compareIndex);Lap lap(st.ticksCompare);miss=compare(*t,c,p,words);lap.stop();}
    if(kept)checkKept(&c,miss,words,stateHash);
    if(miss==Miss::none){
        // An admitted packet's tape follows the form of the walk it matches.
        if(fullTape)t->form=formOf(c.words,c.used);
        if(game.mode==Mode::census){++st.census;touch(*t);GxNamedProfileScope scope(flushIndex);Lap lap(st.ticksFlush);(void)flush(s,c);lap.stop();return false;}
        switch(ship(*t,s,words,c.shapes,stateHash,game.handoff)){
        case Ship::verify:return true;
        case Ship::done:return false;
        case Ship::unverifiable:(void)flush(s,c);return false;
        case Ship::refused:break;
        }
        // The ring would not take it now: the original path, the tape stays.
        ++st.pushRefused;touch(*t);
        GxNamedProfileScope scope(flushIndex);
        (void)flush(s,c);
        return false;
    }
    ++st.missBy[unsigned(miss)];
    GxNamedProfileSpan flushSpan(flushIndex);
    Lap flushLap(st.ticksFlush);
    const bool ran=flush(s,c);
    flushLap.stop();
    flushSpan.stop();
    GxNamedProfileScope buildScope(buildIndex);
    struct BuildLap {Lap lap;~BuildLap(){lap.stop();}} buildLap{Lap(st.ticksBuild)};
    // A packet drawn twice in one picture keeps the tape its first draw may
    // have shipped: the consumer can still read it.
    if(!ran||(t&&t->lastPicture==game.picture&&t->block))return false;
    if(!t){
        t=newTape(packet,slot);
        if(!t){++st.storeFull;return false;}
    }
    ++game.builds;
    const std::uint8_t streak=t->missStreak;
    freeTape(*t);
    bool full=false;
    if(!build(*t,c,p,full)){
        if(full)++st.storeFull;else ++st.refusedPackets;
        t->missStreak=streak<8?streak+1:8;
        t->skipUntil=game.picture+(16u<<t->missStreak);
        t->lastPicture=game.picture;
        return false;
    }
    t->lastPicture=game.picture;
    if(fullTape)t->form=formOf(c.words,c.used);
    // A packet whose calls differ in shape from picture to picture would be
    // made again every time: after three misses in a row it rests.
    t->missStreak=miss==Miss::first?0:std::uint8_t(streak<8?streak+1:8);
    if(t->missStreak>=3)t->skipUntil=game.picture+(4u<<t->missStreak);
    return false;
}
void verified(std::uint32_t stateHash){
    gxworker::Queue::shapeObserver=nullptr;
    if(!game.verifying)return;
    game.verifying=false;
    auto& st=game.stats;
    ++st.verifyPackets;
    if(!game.verifyApplied){++st.verifyCountMismatches;describe("record refused",0,0,0);}
    if(game.expectedCount!=game.realCount){++st.verifyCountMismatches;describe("shapes",0,game.expectedCount,game.realCount);}
    const unsigned count=game.expectedCount<game.realCount?game.expectedCount:game.realCount;
    for(unsigned i=0;i<count&&i<seenCapacity;++i){
        ++st.verifyShapes;
        const Seen& e=game.expected[i];const Seen& r=game.real[i];
        if(e.bank!=r.bank||e.arrays!=r.arrays||e.fields!=r.fields){
            ++st.verifyShapeMismatches;
            describe(e.bank!=r.bank?"shape bank":e.arrays!=r.arrays?"shape bindings":"shape fields",i,
                     e.bank!=r.bank?e.bank:e.arrays!=r.arrays?e.arrays:e.fields,e.bank!=r.bank?r.bank:e.arrays!=r.arrays?r.arrays:r.fields);
        }
    }
    auto* s=game.stream;
    if(!s)return;
    auto& p=s->nativeProcessor();
    const std::size_t word=gx::firstBankDifference(game.scratch->registers(),p.registers());
    if(word!=gx::bank_layout::words){
        ++st.verifyBankMismatches;
        describe("bank word",unsigned(word),gx::bankWordsOf(game.scratch->registers())[word],gx::bankWordsOf(p.registers())[word]);
    }
    if(std::memcmp(&game.scratch->currentArrayBindings(),&p.currentArrayBindings(),sizeof(CommandProcessor::ArrayBindings))){
        ++st.verifyBindingMismatches;describe("bindings",0,0,0);
    }
    if(stateHash!=game.verifyState){++st.verifyStateMismatches;describe("J3D state",0,game.verifyState,stateHash);}
}

// ---- direct notes (link_native.hpp) ----
void configureDirect(linknative::Mode mode,bool handoff){
    materialize();
    game.directMode=mode;game.directHandoff=handoff;
    game.directOpen=false;game.kept=false;game.directTape=nullptr;
}
linknative::Mode directMode(){
    return features::on(features::More::linkNative)?game.directMode:linknative::Mode::off;
}
const DirectStatistics& directStatistics(){return game.direct;}
linknative::Notes* directBegin(const void* packet,std::uint32_t slot,std::uint32_t picture,bool& wantsState){
    auto& ds=game.direct;
    wantsState=false;
    ++ds.admitted;
    // A room packet's (bgresident): directEnd may ship its kept record.
    game.directResident=game.residentPending&&
        (features::on(features::More::bgResident)||features::on(features::More::mirrorPackets));
    game.residentPending=false;game.residentReplayed=false;
    // Verify mode: the walk the notes of the last packet waited for did not come.
    if(game.kept){game.kept=false;++ds.verifySkipped;}
    game.directOpen=false;
    auto notNow=[](NotNow why)->linknative::Notes*{++game.direct.notNow;++game.direct.notNowBy[unsigned(why)];return nullptr;};
    if(!game.installed||!features::on(features::Id::packetTape))return notNow(NotNow::off);
    if(!game.configured)configureFromSd();
    // Census ships nothing; with the native packets on the tapes stand aside.
    if(game.mode==Mode::off||game.mode==Mode::census||packets::mode()!=packets::Mode::off)return notNow(NotNow::off);
    // From here as begin(): the same stream, queue and tape conditions, so a
    // packet refused here is refused there too, or walked and noted.
    auto* s=gx::commandStream();
    if(game.pendingStream&&(s!=game.pendingStream||picture!=game.picture))materialize();
    if(!s||game.open||game.verifying||game.materialProcessor||s->capturing()||(s->nativePendingRun()&&s!=game.pendingStream)||
       !s->nativeCaptureReady()||gx::materialMemoRecording())return notNow(NotNow::stream);
    // A shipped record is drawn from the second-core worker's queue: with the
    // worker off (the tour's onecore phase turns it off on purpose) or
    // resting, or the queue closed, there is nowhere to ship it.
    if(!game.hooks.canQueue())return notNow(NotNow::queue);
    if(!storage())return notNow(NotNow::memory);
    turnPicture(picture);
    Tape* t=tapeOf(packet,slot);
    // No tape, or one no admitted walk has matched yet: the walk makes it.
    if(!t||!t->block||!t->form){++ds.noTape;return nullptr;}
    if(t->skipUntil-picture<0x80000000u&&t->skipUntil!=picture)return notNow(NotNow::backoff);
    if(t->directRest-picture<0x80000000u&&t->directRest!=picture){++ds.rested;return nullptr;}
    if(!game.directWords){
        game.directWords=new(std::nothrow)std::uint32_t[captureCapacity];
        if(!game.directWords)return notNow(NotNow::memory);
    }
    if(game.directMode==linknative::Mode::verify&&!game.keptBody){
        game.keptBody=new(std::nothrow)std::uint32_t[bodyCapacity];
        if(!game.keptBody)return notNow(NotNow::memory);
    }
    game.notes={};game.notes.words=game.directWords;game.notes.capacity=captureCapacity;
    game.directStream=s;game.directPacket=packet;game.directOpen=true;game.directTape=t;
    wantsState=game.directMode==linknative::Mode::verify||game.mode==Mode::verify;
    return &game.notes;
}
void directOwner(bool player){directOwnerIsPlayer=player;}
bool directResting(const void* packet,std::uint32_t slot,std::uint32_t picture){
    if(!game.installed)return false;
    const Tape* t=tapeOf(packet,slot);
    return t&&t->directRest-picture<0x80000000u&&t->directRest!=picture;
}
void configureResident(ResidentMode mode,unsigned kilobytes){
    game.residentMode=mode;
    if(kilobytes&&!game.residentStore.words&&kilobytes>=4&&kilobytes<=1024)game.residentKilobytes=kilobytes;
}
ResidentMode residentMode(){return game.residentMode;}
void directResident(bool room){game.residentPending=room;}
void residentPacketTicks(std::uint64_t ticks,bool shipped){
    auto& rs=game.resident;
    const unsigned kind=!shipped?2u:game.residentReplayed?0u:1u;
    rs.packetTicks[kind]+=ticks;++rs.packetCount[kind];
    game.residentReplayed=false;
}
const ResidentStatistics& residentStatistics(){
    auto& rs=game.resident;
    rs.storeUsedWords=game.residentStore.used;
    return rs;
}
void directFallback(linknative::Fallback why){
    if(game.directOpen)directGaveUp(game.directTape);
    game.directOpen=false;game.directTape=nullptr;
    ++game.direct.fallbackBy[unsigned(why)<unsigned(linknative::Fallback::count)?unsigned(why):0];
}
linknative::End directEnd(const void* packet,std::uint32_t& slot,std::uint32_t stateHash){
    using linknative::End;
    auto& ds=game.direct;
    if(!game.directOpen||game.directPacket!=packet)return End::walk;
    game.directOpen=false;game.directTape=nullptr;
    const auto& n=game.notes;
    Tape* t=tapeOf(packet,slot);
    if(n.full){directGaveUp(t);++ds.fallbackBy[unsigned(linknative::Fallback::notesFull)];return End::walk;}
    if(!t||!t->block||!t->form){++ds.noTape;return End::walk;}
    auto& s=*game.directStream;auto& p=s.nativeProcessor();
    // A room packet with a kept record (bgresident): the record the
    // comparison would make, from the kept one, without the comparison.
    const bool resident=game.directResident&&game.directMode==linknative::Mode::on;
    game.directResident=false;
    const bool residentVerify=resident&&game.residentMode==ResidentMode::verify;
    ResidentWhy residentWhy=ResidentWhy::noRecord;
    std::uint32_t residentWords=0;bool residentMask=true;
    if(resident){
        auto& rs=game.resident;
        ++rs.offered;
        if(residentVerify&&!game.residentBody)game.residentBody=new(std::nothrow)std::uint32_t[bodyCapacity];
        static const auto replayIndex=registerGxNamedProfile("bgresident.replay");
        GxNamedProfileSpan replaySpan(replayIndex);
        const std::uint64_t began=gxSparseVertexProfiling&&game.hooks.now?game.hooks.now():0;
        if(!residentVerify||game.residentBody)
            residentWhy=residentReplay(*t,n,p,residentVerify?game.residentBody:game.body,residentWords,residentMask);
        replaySpan.stop();
        if(residentWhy!=ResidentWhy::none)++rs.compareBy[unsigned(residentWhy)];
        else if(!residentVerify){
            if(began)rs.replayTicks+=game.hooks.now()-began;
            // compare()'s side effects for such a record: nothing changed
            // against the tape, so the count towards keeping changed values
            // again starts over and the material epoch stays.
            t->changedHash=0;t->changedSame=0;
            game.endsWithFullMask=residentMask;
            static const auto shipIndex=registerGxNamedProfile("linknative.ship");
            GxNamedProfileSpan shipSpan(shipIndex);
            const Ship shipped=ship(*t,s,residentWords,n.shapes,stateHash,game.directHandoff);
            shipSpan.stop();
            if(shipped==Ship::done||shipped==Ship::verify){
                const auto& head=*game.residentStore.contents<ResidentHead>(t->resident);
                auto& st=game.stats;
                st.referenced+=head.referenced;st.inlineOps+=head.inlineOps;st.inlineLists+=head.inlineLists;
                st.referencedDiffs+=head.referencedDiffs;st.bodyWords+=residentWords;
            }
            switch(shipped){
            case Ship::done:
                t->directStreak=0;
                ++game.stats.packets;game.stats.shapes+=n.shapes;game.stats.captureWords+=n.used;
                ++ds.hits;ds.noteWords+=n.used;++rs.replayed;game.residentReplayed=true;
                return End::shipped;
            case Ship::verify:return End::tapeVerify;
            case Ship::unverifiable:++ds.notNow;++ds.notNowBy[unsigned(NotNow::memory)];return End::walk;
            case Ship::refused:break;
            }
            ++ds.ringRefused;++rs.ringRefused;
            return End::walk;
        }
    }
    // The verify mode of the kept records: the comparison's outcome against
    // the record made from the kept one (made: residentWhy none).
    auto residentChecked=[&](Miss miss,std::uint32_t words){
        if(!residentVerify||residentWhy!=ResidentWhy::none)return;
        auto& rs=game.resident;
        ++rs.verifyChecked;
        char line[sizeof(rs.firstDifference)];line[0]=0;
        if(miss!=Miss::none)std::snprintf(line,sizeof(line),"comparison missed (%u) where the kept record was made",unsigned(miss));
        else if(words!=residentWords)
            std::snprintf(line,sizeof(line),"record words: kept %lu comparison %lu",static_cast<unsigned long>(residentWords),static_cast<unsigned long>(words));
        else if(std::memcmp(game.residentBody,game.body,std::size_t(words)*4)){
            std::uint32_t word=0;
            while(word<words&&game.residentBody[word]==game.body[word])++word;
            std::snprintf(line,sizeof(line),"record word %lu of %lu: kept %08lx comparison %08lx",static_cast<unsigned long>(word),
                static_cast<unsigned long>(words),static_cast<unsigned long>(game.residentBody[word]),static_cast<unsigned long>(game.body[word]));
        }else if(residentMask!=game.endsWithFullMask)
            std::snprintf(line,sizeof(line),"full BP mask at the end: kept %d comparison %d",int(residentMask),int(game.endsWithFullMask));
        if(!line[0]){++rs.verifyEqual;return;}
        ++rs.verifyDifferent;
        if(!rs.firstDifference[0])std::memcpy(rs.firstDifference,line,sizeof(line));
    };
    // The notes as a capture's: the comparison reads nothing else of it.
    gx::PacketCapture c{};
    c.words=n.words;c.capacity=n.capacity;c.used=n.used;c.ops=n.ops;c.shapes=n.shapes;c.tape=true;
    const bool sameForm=formOf(n.words,n.used)==t->form;
    static const auto compareIndex=registerGxNamedProfile("tape.compare");
    // What a hit's comparison moves in the tape (the count towards keeping
    // changed values again): put back unless this record ships, so that the
    // walk that follows finds the tape as this call did.
    const std::uint32_t changedHash=t->changedHash;const std::uint8_t changedSame=t->changedSame;const bool refresh=t->refresh;
    const auto unmoved=[&]{t->changedHash=changedHash;t->changedSame=changedSame;t->refresh=refresh;};
    if(game.directMode==linknative::Mode::verify){
        // Built, compared, kept, not shipped: the walk's end() checks it.
        const Statistics before=game.stats;
        std::uint32_t words=0;
        game.keptMiss=compare(*t,c,p,words);
        game.stats=before;unmoved();
        game.keptWords=game.keptMiss==Miss::none?words:0;
        if(game.keptWords)std::memcpy(game.keptBody,game.body,std::size_t(words)*4);
        game.keptForm=sameForm;game.keptState=stateHash;game.keptPacket=packet;game.kept=true;
        if(!sameForm){++ds.formMisses;directGaveUp(t);}else t->directStreak=0;
        return End::kept;
    }
    if(!sameForm){residentChecked(Miss::opKind,0);++ds.formMisses;directGaveUp(t);return End::walk;}
    Miss miss;std::uint32_t words=0;
    // A miss here is found again, and counted, by the walk that follows.
    const Statistics before=game.stats;
    {GxNamedProfileScope scope(compareIndex);Lap lap(game.stats.ticksCompare);miss=compare(*t,c,p,words);lap.stop();}
    residentChecked(miss,words);
    if(miss!=Miss::none){game.stats=before;unmoved();++ds.missBy[unsigned(miss)];return End::walk;}
    static const auto shipIndex=registerGxNamedProfile("linknative.ship");
    GxNamedProfileSpan shipSpan(shipIndex);
    const Ship shipped=ship(*t,s,words,n.shapes,stateHash,game.directHandoff);
    shipSpan.stop();
    switch(shipped){
    case Ship::done:
        t->directStreak=0;
        ++game.stats.packets;game.stats.shapes+=n.shapes;game.stats.captureWords+=n.used;
        ++ds.hits;ds.noteWords+=n.used;
        // A room packet keeps this record and its layout for the next picture.
        if(resident){
            static const auto keepIndex=registerGxNamedProfile("bgresident.keep");
            GxNamedProfileScope keepScope(keepIndex);
            residentMake(*t,n,words);
        }
        return End::shipped;
    case Ship::verify:return End::tapeVerify;
    case Ship::unverifiable:unmoved();++ds.notNow;++ds.notNowBy[unsigned(NotNow::memory)];return End::walk;
    case Ship::refused:break;
    }
    unmoved();++ds.ringRefused;
    return End::walk;
}

bool consume(const std::uint32_t* body,std::size_t words,CommandProcessor& processor,const gx::TargetExtent& extent,DrawShape draw){
    struct Context {DrawShape draw;const gx::TargetExtent* extent;} context{draw,&extent};
    const bool ok=apply(body,words,processor,+[](void* c,const QueuedShape& shape,const CommandRegisters& bank,
                                                const CommandProcessor::ArrayBindings& arrays){
        auto& use=*static_cast<Context*>(c);use.draw(shape,bank,arrays,*use.extent);},&context);
    if(!ok){
        // Never seen: the game thread made the same writes on its own bank.
        // The copy is no longer the game's: the queue asks for a whole bank.
        processor.clearFailure();consumerFailures.fetch_add(1,std::memory_order_relaxed);
    }
    return ok;
}

std::uint32_t* shapeWord(){return drawnShapeWord;}
bool materialEpoch(std::uint32_t& out){
    if(!drawnShapeWord||!drawnEpochValid)return false;
    out=drawnEpoch;return true;
}
void timing(bool on){timed=on;}

const Statistics& statistics(){
    auto& st=game.stats;
    st.consumerFailures=consumerFailures.load(std::memory_order_relaxed);
    st.storeUsedWords=game.store.used;st.storePeakWords=game.store.peak;
    return st;
}
namespace {
// reportDirectAlone speaks after this many pictures without a report: half as
// many again as the worker's report period (300), so that while that report
// runs it never does.
constexpr unsigned directAlonePictures=450;
// The direct notes' lines (link_native.hpp), through `print`, over the last
// `pictures` pictures: from report() with the tapes' lines, or on their own
// (reportDirectAlone). Nothing when no packet was admitted since the last
// (every count moves with `admitted`); the pictures are counted again from
// here either way.
void reportDirect(unsigned pictures,void (*print)(const char*)){
    if(!print)return;
    game.directPictures=0;
    const DirectStatistics& ds=game.direct;const DirectStatistics& was=game.directReported;
    if(game.directMode==linknative::Mode::off||ds.admitted==was.admitted)return;
    const double n=pictures?double(pictures):1.0;
    auto per=[&](std::uint64_t now,std::uint64_t before){return double(now-before)/n;};
    char line[512];
    auto say=[&](int length){
        if(length<0)return;
        if(length>253){line[252]='\n';line[253]=0;}
        print(line);
    };
    std::uint64_t misses=0,fallbacks=0;
    for(unsigned i=0;i<unsigned(Miss::count);++i)misses+=ds.missBy[i]-was.missBy[i];
    for(unsigned i=0;i<unsigned(linknative::Fallback::count);++i)fallbacks+=ds.fallbackBy[i]-was.fallbackBy[i];
    const std::uint64_t hits=ds.hits-was.hits,admitted=ds.admitted-was.admitted;
    say(std::snprintf(line,sizeof(line),"Native Link %s, last %u pictures, per picture: admitted %.1f, direct %.1f (%.1f %%), no tape %.2f, not now %.2f, "
        "rest %.2f, fallbacks %.2f, misses: form %.2f compare %.2f ring %.2f; notes %.0f words a packet, hand-off %s\n",
        game.directMode==linknative::Mode::verify?"verify":"on",pictures,double(admitted)/n,double(hits)/n,
        admitted?100.0*double(hits)/double(admitted):0.0,per(ds.noTape,was.noTape),per(ds.notNow,was.notNow),per(ds.rested,was.rested),double(fallbacks)/n,
        per(ds.formMisses,was.formMisses),double(misses)/n,per(ds.ringRefused,was.ringRefused),
        hits?double(ds.noteWords-was.noteWords)/double(hits):0.0,game.directHandoff?"on":"off"));
    if(fallbacks||misses){
        // Only the reasons that happened: the line stays short.
        int at=std::snprintf(line,sizeof(line),"Native Link walked instead, per picture:");
        for(unsigned i=1;i<unsigned(linknative::Fallback::count)&&at>0&&at<200;++i)if(ds.fallbackBy[i]!=was.fallbackBy[i])
            at+=std::snprintf(line+at,sizeof(line)-std::size_t(at)," %s %.2f",linknative::fallbackNames[i],per(ds.fallbackBy[i],was.fallbackBy[i]));
        static constexpr const char* missNames[unsigned(Miss::count)]{"none","first sight","calls","call kind","list size","list shape","list arrays",
            "shapes","record full","array proof","registry","kept again"};
        for(unsigned i=1;i<unsigned(Miss::count)&&at>0&&at<200;++i)if(ds.missBy[i]!=was.missBy[i])
            at+=std::snprintf(line+at,sizeof(line)-std::size_t(at)," miss(%s) %.2f",missNames[i],per(ds.missBy[i],was.missBy[i]));
        if(at>0&&at<250){line[at]='\n';line[at+1]=0;say(at+1);}
    }
    if(ds.notNow!=was.notNow){
        int at=std::snprintf(line,sizeof(line),"Native Link not now, per picture:");
        for(unsigned i=0;i<unsigned(NotNow::count)&&at>0&&at<200;++i)if(ds.notNowBy[i]!=was.notNowBy[i])
            at+=std::snprintf(line+at,sizeof(line)-std::size_t(at)," %s %.2f",notNowNames[i],per(ds.notNowBy[i],was.notNowBy[i]));
        if(at>0&&at<250){line[at]='\n';line[at+1]=0;say(at+1);}
    }
    if(game.directMode==linknative::Mode::verify||ds.verifyChecked)
        say(std::snprintf(line,sizeof(line),"Native Link verify (all so far): checked %llu equal %llu different %llu, walk did not come %llu%s%s\n",
            static_cast<unsigned long long>(ds.verifyChecked),static_cast<unsigned long long>(ds.verifyEqual),
            static_cast<unsigned long long>(ds.verifyDifferent),static_cast<unsigned long long>(ds.verifySkipped),
            ds.firstDifference[0]?"; first: ":"",ds.firstDifference));
    game.directReported=ds;
    // Resident room packets (bgresident): only when room packets came.
    const ResidentStatistics& rs=residentStatistics();const ResidentStatistics& rw=game.residentReported;
    if(rs.versionedMaterialHits!=rw.versionedMaterialHits)
        say(std::snprintf(line,sizeof(line),"Native Mirror versioned materials: %llu template hits total\n",
            static_cast<unsigned long long>(rs.versionedMaterialHits)));
    if(rs.offered!=rw.offered||rs.packetCount[2]!=rw.packetCount[2]){
        const bool verify=game.residentMode==ResidentMode::verify;
        std::uint64_t instead=0;
        for(unsigned i=1;i<unsigned(ResidentWhy::count);++i)instead+=rs.compareBy[i]-rw.compareBy[i];
        const std::uint64_t offered=rs.offered-rw.offered,replayed=rs.replayed-rw.replayed;
        const double ticksPerMicrosecond=game.hooks.ticksPerMillisecond?double(game.hooks.ticksPerMillisecond)/1000.0:1.0;
        const std::uint64_t timed=rs.packetCount[0]-rw.packetCount[0];
        say(std::snprintf(line,sizeof(line),"Native bgresident %s, last %u pictures, per picture: room packets offered %.1f, from the kept record %.1f (%.1f %%), "
            "compared instead %.2f, ring refused %.2f; records kept %.2f, not kept %.2f, no room %.2f, evicted %.2f; store %lu of %lu KiB (peak %lu)\n",
            game.directMode==linknative::Mode::verify?"idle (the Link verify mode ships the walk's records)":verify?"verify":"on",pictures,double(offered)/n,double(replayed)/n,offered?100.0*double(replayed)/double(offered):0.0,double(instead)/n,
            per(rs.ringRefused,rw.ringRefused),per(rs.made,rw.made),per(rs.notKept,rw.notKept),per(rs.noRoom,rw.noRoom),per(rs.evicted,rw.evicted),
            static_cast<unsigned long>(rs.storeUsedWords/256),static_cast<unsigned long>(rs.storeWords/256),static_cast<unsigned long>(rs.storePeakWords/256)));
        if(instead){
            int at=std::snprintf(line,sizeof(line),"Native bgresident compared instead, per picture:");
            for(unsigned i=1;i<unsigned(ResidentWhy::count)&&at>0&&at<200;++i)if(rs.compareBy[i]!=rw.compareBy[i])
                at+=std::snprintf(line+at,sizeof(line)-std::size_t(at)," %s %.2f",residentWhyNames[i],per(rs.compareBy[i],rw.compareBy[i]));
            if(at>0&&at<250){line[at]='\n';line[at+1]=0;say(at+1);}
        }
        // Profiled pictures only (the clock is read there): the record's
        // check and copy per replayed packet, and each room packet's whole
        // J3DMatPacket::draw by what it came to.
        auto mean=[&](unsigned kind){
            const std::uint64_t count=rs.packetCount[kind]-rw.packetCount[kind];
            return count?double(rs.packetTicks[kind]-rw.packetTicks[kind])/double(count)/ticksPerMicrosecond:0.0;
        };
        if(rs.packetCount[0]+rs.packetCount[1]+rs.packetCount[2]!=rw.packetCount[0]+rw.packetCount[1]+rw.packetCount[2])
            say(std::snprintf(line,sizeof(line),"Native bgresident us a room packet (profiled pictures): kept record %.1f (%llu, its check and copy %.1f), "
                "comparison %.1f (%llu), walked %.1f (%llu)\n",mean(0),static_cast<unsigned long long>(timed),
                timed?double(rs.replayTicks-rw.replayTicks)/double(timed)/ticksPerMicrosecond:0.0,
                mean(1),static_cast<unsigned long long>(rs.packetCount[1]-rw.packetCount[1]),
                mean(2),static_cast<unsigned long long>(rs.packetCount[2]-rw.packetCount[2])));
        if(verify||rs.verifyChecked)
            say(std::snprintf(line,sizeof(line),"Native bgresident verify (all so far): checked %llu equal %llu different %llu%s%s\n",
                static_cast<unsigned long long>(rs.verifyChecked),static_cast<unsigned long long>(rs.verifyEqual),
                static_cast<unsigned long long>(rs.verifyDifferent),rs.firstDifference[0]?"; first: ":"",rs.firstDifference));
        game.residentReported=rs;
    }
}
}
// Every picture's end before the worker's report, and at the end (`always`):
// the direct notes' lines when report() has not carried them for
// directAlonePictures pictures. report() returns early with packet-tape.txt
// 0, and the worker's report that calls it does not run while the worker is
// off; the direct notes are counted all the same ("not now" by the cause off
// or queue).
void reportDirectAlone(bool always,void (*print)(const char*)){
    game.directTicking=true;
    if(!always)++game.directPictures;
    if(always||game.directPictures>=directAlonePictures)reportDirect(game.directPictures,print);
}
void report(unsigned pictures){
    if(!game.hooks.report||game.mode==Mode::off||!game.configured)return;
    reportDirect(game.directTicking?game.directPictures:pictures,game.hooks.report);
    if(game.mode==Mode::materialInputs){
        const auto& inputs=game.materialInputs;
        char line[192];
        std::snprintf(line,sizeof(line),"Native material inputs total: light reused %llu of %llu, TEV reused %llu of %llu, storage %lu bytes\n",
            static_cast<unsigned long long>(inputs.lightHits),static_cast<unsigned long long>(inputs.lightRuns),
            static_cast<unsigned long long>(inputs.colorHits),static_cast<unsigned long long>(inputs.colorRuns),
            static_cast<unsigned long>(sizeof(inputs)));
        game.hooks.report(line);
        // Admitted packets of the direct notes use full tapes in this mode:
        // their lines below, when there were any.
        if(game.stats.packets==game.reported.packets)return;
    }
    const Statistics st=statistics();const Statistics& was=game.reported;
    if(st.packets==was.packets&&st.refusedStream==was.refusedStream&&st.refusedQueue==was.refusedQueue&&st.refusedBudget==was.refusedBudget&&
       st.refusedBackoff==was.refusedBackoff)return;
    const double n=pictures?double(pictures):1.0;
    auto per=[&](std::uint64_t now,std::uint64_t before){return double(now-before)/n;};
    // The log keeps 254 characters of a line: a longer one is cut there.
    char line[512];
    auto say=[&](int length){
        if(length<0)return;
        if(length>253){line[252]='\n';line[253]=0;}
        game.hooks.report(line);
    };
    const std::uint64_t taken=(st.hits-was.hits)+(st.census-was.census)+(st.verifyPackets-was.verifyPackets);
    const std::uint64_t seen=(st.packets-was.packets)+(st.untapeable-was.untapeable)+(st.refusedBudget-was.refusedBudget)+
        (st.refusedBackoff-was.refusedBackoff)+(st.refusedStream-was.refusedStream)+(st.refusedQueue-was.refusedQueue)+(st.refusedStore-was.refusedStore);
    say(std::snprintf(line,sizeof(line),"Native packet tapes, last %u pictures, per picture: packets %.1f, captured %.1f, from tape %.1f (%.1f %%), "
        "shapes %.1f, made %.1f, left alone: budget %.1f back-off %.1f stream %.1f queue %.1f, ended early %.1f, ring refused %.2f\n",
        pictures,double(seen)/n,per(st.packets,was.packets),double(taken)/n,seen?100.0*double(taken)/double(seen):0.0,
        per(st.shapes,was.shapes),per(st.built,was.built),per(st.refusedBudget,was.refusedBudget),per(st.refusedBackoff,was.refusedBackoff),
        per(st.refusedStream,was.refusedStream),per(st.refusedQueue,was.refusedQueue),per(st.untapeable,was.untapeable),
        per(st.pushRefused,was.pushRefused)));
    auto miss=[&](Miss m){return per(st.missBy[unsigned(m)],was.missBy[unsigned(m)]);};
    say(std::snprintf(line,sizeof(line),"Native packet tapes misses per picture: first sight %.1f, calls %.2f, call kind %.2f, list size %.2f, list shape %.2f, "
        "list arrays %.2f, shapes %.2f, record full %.2f, array proof %.2f, registry %.2f, kept again %.2f, not kept %.2f, store full %.2f%s%s\n",
        miss(Miss::first),miss(Miss::opCount),miss(Miss::opKind),miss(Miss::listSize),miss(Miss::listStructure),miss(Miss::listBases),
        miss(Miss::shape),miss(Miss::recordFull),miss(Miss::proof),miss(Miss::registry),miss(Miss::refresh),
        per(st.refusedPackets,was.refusedPackets),per(st.storeFull,was.storeFull),st.firstEnd?"; first early end: ":"",st.firstEnd?st.firstEnd:""));
    const std::uint64_t hits=taken?taken:1;
    say(std::snprintf(line,sizeof(line),"Native packet tapes per packet from tape: kept calls %.1f, values %.1f, differential lists %.2f, changed lists %.3f, "
        "changed calls %.3f, record %.0f words (capture %.0f); store %lu of %lu KiB (peak %lu), tapes %lu, lists %lu, evicted %llu, proofs again %.1f a picture\n",
        double(st.referenced-was.referenced)/double(hits),double(st.inlineOps-was.inlineOps)/double(hits),
        double(st.inlineLists-was.inlineLists)/double(hits),double(st.changedLists-was.changedLists)/double(hits),
        double(st.changedOps-was.changedOps)/double(hits),double(st.bodyWords-was.bodyWords)/double(hits),
        double(st.captureWords-was.captureWords)/double(st.packets-was.packets?st.packets-was.packets:1),
        static_cast<unsigned long>(st.storeUsedWords/256),static_cast<unsigned long>(st.storeWords/256),static_cast<unsigned long>(st.storePeakWords/256),
        static_cast<unsigned long>(st.tapes),static_cast<unsigned long>(st.segments),static_cast<unsigned long long>(st.evicted),
        per(st.reproofs,was.reproofs)));
    if(st.transitionHits!=was.transitionHits||st.transitionMisses!=was.transitionMisses)
        say(std::snprintf(line,sizeof(line),"Native packet list transitions per picture: reused %.1f, interpreted %.1f, allocated %u, identical differential lists %.1f\n",
            per(st.transitionHits,was.transitionHits),per(st.transitionMisses,was.transitionMisses),game.transitionCount,
            per(st.referencedDiffs,was.referencedDiffs)));
    if(game.handoff||(game.directHandoff&&game.directMode==linknative::Mode::on))
        say(std::snprintf(line,sizeof(line),"Native packet bank per picture: acquired %.1f packets from worker, %.1f finished locally\n",
            per(st.acquiredPackets,was.acquiredPackets),per(st.localPackets,was.localPackets)));
    if(game.mode==Mode::verify||st.applyFailures||st.consumerFailures){
        say(std::snprintf(line,sizeof(line),"Native packet tapes verify (all so far): packets %llu shapes %llu, mismatches: shape %llu bank %llu bindings %llu "
            "J3D state %llu count %llu; apply failures %llu, consumer failures %llu%s%s\n",
            static_cast<unsigned long long>(st.verifyPackets),static_cast<unsigned long long>(st.verifyShapes),
            static_cast<unsigned long long>(st.verifyShapeMismatches),static_cast<unsigned long long>(st.verifyBankMismatches),
            static_cast<unsigned long long>(st.verifyBindingMismatches),static_cast<unsigned long long>(st.verifyStateMismatches),
            static_cast<unsigned long long>(st.verifyCountMismatches),static_cast<unsigned long long>(st.applyFailures),
            static_cast<unsigned long long>(st.consumerFailures),st.firstMismatch[0]?"; first: ":"",st.firstMismatch));
    }
    game.reported=st;
}
}
