// Packet tapes (runtime/packet_tape.hpp) against the original path.
//
// Two command processors start from the same bank. The reference runs every
// call of a stream of synthetic J3D material packets through its own stream,
// as the original path does, and notes the bank and bindings each shape is
// issued under. The game processor runs the same calls with the tapes on:
// a packet whose calls repeat its tape goes to the queue as one tape record,
// the queue's mirror processor takes it, and the test's draw adapter notes
// the bank and bindings each shape is drawn under.
//
// The packets look like J3D's: texture loads, a material list, a vertex
// setup list with array bases, the matrix indices, and per shape a
// differential list (lights, fog, TEV colours with masks and both colour
// banks: new values every picture), the two matrix arrays, position and
// normal matrices as typed XF writes, now and then a texture matrix. From
// picture to picture a material list gets a new value (once, or for good),
// another shape (a miss), a texture is swapped, a shape is hidden, a packet
// meets a call the capture cannot note or GPU work in its middle; between
// packets other code writes registers, queues ordinary shapes and reads the
// bank.
//
// Checked for every shape, in order: the same list, generation, caster,
// owner, fade and levels; the same bindings, byte for byte; the same bank,
// EVERY word (epochs and state hashes included). Checked after every
// packet: the game thread's own bank and bindings equal the reference's,
// every word. The tapes' verify mode must report no mismatch on the same
// stream, the queue's verify mode none either, and the comparison hash of
// the queue's records (Queue::hashRecords: what a same-frame comparison in
// the emulator reads) must be, picture by picture, the hash of the
// reference's shapes, with the tapes on as with them off. Deferred and
// threaded queues (the threaded one also under ThreadSanitizer).
//
// The native Link (runtime/link_native.hpp), scenarios `link-*`: the packets
// of the first two models are the player's. With the switch on their notes
// are written directly (what J3D's direct builder does from its data: the
// same calls as notes, no stream) and the tape ships its record from them;
// with it off they go as every other packet; in verify the direct notes are
// kept and compared with the walk's. Some shapes are skinned: every group
// binds the matrix array and loads several position and normal matrices in
// one XF write each, new values every picture. The same checks hold: every
// shape in order under the original bank and bindings, the game thread's
// bank equal to the reference's after every packet (or, where runs of
// direct packets are left to the worker, at every fifth). Controls: notes of
// another form (a matrix load at another address) must never ship; one wrong
// matrix word must be the one difference verify reports.
#include "../runtime/packet_tape.hpp"
#include "../runtime/native_packets.hpp"
#include "../runtime/gx_bank_delta.hpp"
#include "../runtime/gx_compact_cache.hpp"
#include "../runtime/gx_profile.hpp"
#include "../runtime/perf_features.hpp"
#include <dolphin/gx/GXCommandList.h>
#include <dolphin/gx/GXAurora.h>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <string>
#include <unordered_map>
#include <vector>
using namespace dusk::native;
using namespace dusk::native::gx;
extern "C" void OSPanic(const char*,int,const char* message,...){throw std::runtime_error(message);}
extern "C" void DCFlushRange(void*,u32){}
thread_local dusk::native::gx::StaticGeometryHint dusk::native::gx::staticGeometryHint{};
namespace dusk::native {std::uint64_t gxProfileTick(){return 0;}}
namespace dusk::native::gx {
CommandStream* testStream{};
CommandStream* commandStream(){return testStream;}
}

namespace {
std::uint32_t seed=0x9E3779B9u;
std::uint32_t random32(){seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed;}
unsigned pick(unsigned n){return random32()%n;}
void streamState();
#define CHECK(condition) do{if(!(condition)){std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#condition);streamState();std::fflush(stdout);std::exit(1);}}while(0)

// ---- game memory ----
constexpr unsigned models=5,materialsPerModel=6,maxShapes=3;
alignas(32) float positions[models][512][3],normals[models][512][3];
alignas(32) std::uint8_t colours[models][512][4];
alignas(32) float drawMatrices[models][10][12],normalMatrices[models][10][9];
alignas(32) std::uint8_t shapeLists[256]; // never read by the test's draw adapter
bool live(std::uint64_t address,u32 size){
    auto inside=[&](const void* p,std::size_t bytes){
        const auto a=reinterpret_cast<std::uintptr_t>(p);return address>=a&&address+size<=a+bytes;};
    return inside(positions,sizeof(positions))||inside(normals,sizeof(normals))||inside(colours,sizeof(colours))||
           inside(drawMatrices,sizeof(drawMatrices))||inside(normalMatrices,sizeof(normalMatrices));
}

// ---- display lists ----
void put32(std::vector<u8>& v,std::uint32_t w){for(int s=24;s>=0;s-=8)v.push_back(u8(w>>s));}
void put16(std::vector<u8>& v,std::uint16_t w){v.push_back(u8(w>>8));v.push_back(u8(w));}
void bp(std::vector<u8>& v,u32 reg,u32 value){v.push_back(GX_LOAD_BP_REG);put32(v,(reg<<24)|(value&0xffffff));}
void cp(std::vector<u8>& v,u32 reg,u32 value){v.push_back(GX_LOAD_CP_REG);v.push_back(u8(reg));put32(v,value);}
void xf(std::vector<u8>& v,u32 address,std::initializer_list<u32> values){
    v.push_back(GX_LOAD_XF_REG);put16(v,u16(values.size()-1));put16(v,u16(address));for(u32 w:values)put32(v,w);
}
void arrayBase(std::vector<u8>& v,unsigned slot,const void* data,u32 size){
    v.push_back(GX_AURORA);put16(v,u16(GX_AURORA_LOAD_ARRAYBASE+slot));
    const auto address=std::uint64_t(reinterpret_cast<std::uintptr_t>(data));put32(v,u32(address>>32));put32(v,u32(address));
    put32(v,size);v.push_back(1);
}
void pad(std::vector<u8>& v){while(v.size()%32)v.push_back(GX_NOP);}
bool wild{}; // random register traffic inside the packets
// bench scenarios: material lists of a real J3D material's size, four
// lights, nothing that changes a packet's shape; the game path is timed.
bool bench{};
bool testHandoff{};
// ---- the native Link ----
constexpr unsigned linkModels=2; // the player's models
bool linkScenario{};
linknative::Mode linkMode{linknative::Mode::off};
bool linkHandoff{true};
bool linkEveryPacket{true};      // the bank after every packet; else after every fifth (runs form)
unsigned linkFormEvery{};        // every n-th direct packet writes one matrix load at another address
unsigned linkPlantPicture{};     // verify's control: from this picture on, one wrong matrix word, once
// The worker's queue closed for these pictures (the tour's onecore phase
// turns the worker off): directBegin leaves the packets to the walk, "not
// now" by the cause queue.
unsigned linkQueueClosedFrom{},linkQueueClosedTo{};
bool linkQueueClosed{};
// The test's own count of the packets offered to directBegin while the
// queue is closed, independent of the production counters it checks.
std::uint64_t linkClosedOffers{};
// The direct notes' own report (tape::reportDirectAlone) at every picture's
// end, before report(), and at the end, as game_startup.cpp calls it; its
// lines. link-tapes-off: packet-tape.txt 0, so report() says nothing.
bool linkAlone{};
std::vector<std::string> aloneLines;
bool linkPlanted{};
std::uint64_t linkFormPlants{},linkDirectPackets{};
// The material epoch (tape::materialEpoch; native Link PICA's proof):
// scenarios link-epoch*, the packets also make colour calls whose values
// change every picture (TEV colour 0xe4, fog colour 0xf2: not part of the
// epoch, which must stay) or, the control, a constant alpha call (0x42: part
// of it, the epoch must move).
enum class EpochCalls {none,colours,control};
EpochCalls epochCalls{};
// Resident room packets (packet_tape.hpp `bgresident`), scenarios resident-*:
// the admitted packets of even materials are "room packets" whose tapes keep
// their last record; the rest go the direct way as before. The harness's own
// checks (every shape under the original bank and bindings, the game bank
// after every packet) hold the shipped kept records to the original path.
bool residentScenario{};
tape::ResidentMode residentMode{tape::ResidentMode::on};
unsigned residentKilobytes{},residentPlantPicture{};
bool residentPlanted{};
std::uint64_t benchNanos{},benchPackets{};
std::uint64_t nowNanos(){return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
// A material list: TEV stages and orders, masked writes, both TEV colour
// banks, colour channels and texgens, now and then the matrix index, a
// vertex cache invalidation or a palette load.
std::vector<u8> materialList(unsigned commands){
    std::vector<u8> v;
    for(unsigned n=commands;n;--n){
        switch(pick(10)){
        case 0:bp(v,0xfe,random32()&0xffffff);bp(v,0xc0+pick(32),random32());break;
        case 1:bp(v,0xe0+pick(8),(pick(2)<<23)|(random32()&0x7ff7ff));break;
        case 2:bp(v,0xfe,0x00ff00);bp(v,0xe0+pick(8),(pick(2)<<23)|(random32()&0x7ff7ff));break;
        case 3:xf(v,0x1009+pick(6),{random32()&0xffff});break;
        case 4:xf(v,0x1040+pick(8),{random32()&0xffffff,random32()&0xffffff});break;
        case 5:if(!pick(4))xf(v,0x1018,{random32()&0xffffff,random32()&0xffffff});else bp(v,0x28+pick(8),random32());break;
        case 6:if(!pick(6))v.push_back(GX_CMD_INVL_VC);else bp(v,0xf3+pick(6),random32());break;
        case 7:if(!pick(8)){bp(v,0x64,random32()&0xffffff);bp(v,0x65,(pick(16)<<10)|pick(8));}else bp(v,0x10+pick(16),random32());break;
        case 8:xf(v,0x78+12*pick(8),{random32(),random32(),random32(),random32(),random32(),random32(),random32(),random32()});break;
        default:bp(v,0x40+pick(4),random32());break;
        }
    }
    pad(v);return v;
}
// A vertex setup list: array bases, descriptors, attribute formats, XF 0x1008.
std::vector<u8> setupList(unsigned model,unsigned variant){
    std::vector<u8> v;
    arrayBase(v,0,positions[model],sizeof(positions[model]));
    arrayBase(v,1,normals[model],sizeof(normals[model]));
    if(variant&1)arrayBase(v,2,colours[model],sizeof(colours[model]));
    cp(v,0x50,0x600|(variant&1?0x2000:0));cp(v,0x60,variant&2?1:0);
    cp(v,0x70+(variant&3),0x40000000u|variant);cp(v,0x80+(variant&3),variant*3);
    cp(v,0xb0,12);cp(v,0xb1,12);
    xf(v,0x1008,{1u|(variant&2?16u:0u)});
    pad(v);return v;
}
// The differential list of a shape: the same registers every picture, new
// values (or, `still`, the same: a camera that does not move).
void differential(std::vector<u8>& v,unsigned lights,bool still,std::uint32_t stillSeed){
    const auto saved=seed;
    if(still)seed=stillSeed;
    v.clear();
    for(unsigned light=0;light<lights;++light){
        std::initializer_list<u32> words{random32(),random32(),random32(),random32(),random32(),random32(),random32(),
                                         random32(),random32(),random32(),random32(),random32(),random32()};
        xf(v,0x600+light*16+3,words);
    }
    for(unsigned r=0xee;r<=0xf2;++r)bp(v,r,random32());
    bp(v,0xfe,0x0007ff);bp(v,0xe1,(pick(2)<<23)|random32());
    bp(v,0xe2,(1u<<23)|(random32()&0x7ff7ff));
    xf(v,0x100a,{random32()});
    pad(v);
    if(still)seed=saved;
}

struct Texture {std::uint32_t mode,lod,attr,token;bool palette;};
struct Shape {
    unsigned setup{},lights{},groups{};
    std::array<std::vector<u8>,2> diff; // the double buffer of J3DDisplayListObj
    std::uint32_t stillSeed{};
    u8 caster{},fade{255};u16 owner{};
    bool textureMatrix{};
    unsigned skinSlots{}; // a skinned shape: each group loads this many matrices (0: one, as a rigid shape)
    bool again{};         // link scenarios: it loads the matrix indices again (else: by chance, every picture)
};
struct Material {
    unsigned model{};std::vector<u8> list;
    std::array<Texture,2> textures{};
    std::array<u16,2> current{};
    unsigned shapeCount{};std::array<Shape,maxShapes> shapes;
    bool still{};      // its differential lists do not move
    unsigned wildOps{};
    std::uint32_t slot{}; // J3DMatPacket::mNativeTape
};
std::vector<Material> materials;
std::vector<std::vector<u8>> setups; // per model x 4 variants

// ---- what the shapes are issued and drawn under ----
struct Seen {
    gxworker::QueuedShape shape{};
    std::uint32_t bank{};
    CommandProcessor::ArrayBindings arrays{};
};
std::uint32_t bankHash(const CommandRegisters& r){
    const auto* w=bankWordsOf(r);std::uint32_t h=0x811C9DC5u;
    for(std::size_t i=0;i<bank_layout::words;++i)h=(h^w[i])*16777619u;
    return h;
}
std::vector<Seen> issued;
std::vector<Seen> drawn;std::mutex drawnLock;
constexpr std::size_t keptBanks=512;
std::vector<CommandRegisters> issuedBanks,drawnBanks;
void describe(const CommandRegisters& a,const CommandRegisters& b){
    const auto* x=bankWordsOf(a);const auto* y=bankWordsOf(b);unsigned shown=0;
    for(std::size_t i=0;i<bank_layout::words&&shown<8;++i)if(x[i]!=y[i]){
        ++shown;const char* space=i<bank_layout::bpAt?"CP":i<bank_layout::xfAt?"BP":i<bank_layout::xfAt+bank_layout::xfWords?"XF":"tail";
        const std::size_t base=i<bank_layout::bpAt?0:i<bank_layout::xfAt?bank_layout::bpAt:i<bank_layout::xfAt+bank_layout::xfWords?bank_layout::xfAt:0;
        std::printf("  word %zu (%s 0x%zx): %08x against the reference's %08x (state epoch at word %zu, setup epoch %zu, hashes %zu)\n",i,space,i-base,x[i],y[i],
            offsetof(CommandRegisters,stateEpoch)/4,offsetof(CommandRegisters,vertexSetupEpoch)/4,offsetof(CommandRegisters,stateHash)/4);
    }
}
std::atomic<std::size_t> byWorker{};
std::thread::id gameThread;

// ---- the two paths ----
CommandMemory memory;
CommandProcessor* reference{};CommandProcessor* game{};CommandProcessor* mirror{};
CommandStream* referenceStream{};CommandStream* gameStream{};
std::array<u8,64*1024> scratchA{},scratchB{};
std::array<std::uint32_t,64*1024> logWords{};
gxworker::Queue* queue{};
gx::CommandStream& stream(bool isGame){return isGame?*gameStream:*referenceStream;}
std::vector<std::string> reportLines;
// Queue::hashShape's sum (gx_worker.cpp) over the reference's shapes.
std::uint32_t referencePicture=0x811C9DC5u,referenceRecords{};
std::uint32_t wordsSum(std::uint32_t sum,const void* data,std::size_t bytes){
    const auto* b=static_cast<const std::uint8_t*>(data);
    for(std::size_t i=0;i+4<=bytes;i+=4){std::uint32_t w;std::memcpy(&w,b+i,4);sum=(sum^w)*16777619u;}
    return sum;
}
void hashReference(const gxworker::QueuedShape& shape){
    std::uint32_t h=bankHash(reference->registers())^referencePicture;
    h=wordsSum(h,&reference->currentArrayBindings(),sizeof(CommandProcessor::ArrayBindings));
    h=wordsSum(h,&currentTargetExtent,sizeof(currentTargetExtent));
    gxworker::QueuedShape fields=shape;fields.bankSum=0;
    h=wordsSum(h,&fields,sizeof(fields));
    referencePicture=h*16777619u;++referenceRecords;
}

// The original path of a shape (duskNativeDrawShape's own): queued with the
// bank words changed since the last one.
void queueShape(const gxworker::QueuedShape& shape){
    auto& s=*gameStream;
    CHECK(s.idle()&&queue->push(s.registers(),s.bankStores(),s.arrayBindings(),currentTargetExtent,shape));
    s.restartBankLog();
}
std::atomic<std::size_t> shapeWords{},shapeWordsKept{},shapeWordsWrong{};
// Material epochs as the draws see them: every tape shape has one, nothing
// else has one, and one epoch never covers two different material lists or
// texture calls of its packet (materialPrint: what the epoch covers of these
// packets that can change; matrices, differential lists and colour calls
// are not part of it; the control's constant alpha call is, and its epochs
// must move every picture).
struct EpochTrack {std::uint32_t last{};std::size_t draws{},changes{};};
std::mutex epochLock;
std::unordered_map<std::uint32_t,std::uint64_t> epochPrints;
std::unordered_map<const std::uint32_t*,EpochTrack> epochTracks;
std::size_t epochDraws{},epochMissing{},epochOutside{},epochMismatches{};
std::uint64_t materialPrint(const Material& m){
    std::uint64_t h=1469598103934665603ull;
    auto mix=[&](const void* p,std::size_t n){for(std::size_t i=0;i<n;++i)h=(h^static_cast<const u8*>(p)[i])*1099511628211ull;};
    mix(m.list.data(),m.list.size());
    for(const auto& t:m.textures){mix(&t.mode,4);mix(&t.lod,4);mix(&t.attr,4);mix(&t.token,4);mix(&t.palette,1);}
    return h;
}
void noteEpoch(const std::uint32_t* word,const gxworker::QueuedShape& shape){
    std::uint32_t epoch=0;
    const bool has=word&&tape::materialEpoch(epoch)&&epoch;
    std::lock_guard lock(epochLock);
    if(!word){epochOutside+=tape::materialEpoch(epoch);return;}
    if(!has){++epochMissing;return;}
    ++epochDraws;
    const unsigned index=(shape.generation-1)/16;
    if(shape.generation&&shape.generation<0x8000&&index<materials.size()){
        const auto print=materialPrint(materials[index]);
        const auto [at,fresh]=epochPrints.try_emplace(epoch,print);
        if(!fresh&&at->second!=print)++epochMismatches;
    }
    auto& t=epochTracks[word];
    ++t.draws;if(t.last&&t.last!=epoch)++t.changes;t.last=epoch;
}
void drawAdapter(const gxworker::QueuedShape& shape,const CommandRegisters& bank,const CommandProcessor::ArrayBindings& arrays,const TargetExtent&){
    Seen s;s.shape=shape;s.shape.bankSum=0;s.bank=bankHash(bank);s.arrays=arrays;
    // The consumer's word of a tape's shape: what it wrote is there the next
    // time the same shape of the same tape is drawn, and a tape made again
    // starts from 0.
    if(std::uint32_t* word=tape::shapeWord()){
        ++shapeWords;
        if(*word==shape.generation)++shapeWordsKept;
        else if(*word)++shapeWordsWrong;
        *word=shape.generation;
    }
    noteEpoch(tape::shapeWord(),shape);
    {std::lock_guard lock(drawnLock);drawn.push_back(s);if(drawnBanks.size()<keptBanks)drawnBanks.push_back(bank);}
    if(std::this_thread::get_id()!=gameThread)++byWorker;
    queue->sync(); // the draw code syncs: a no-op on the consumer
}
bool tapeApply(const std::uint32_t* body,std::size_t words,CommandProcessor& processor,const TargetExtent& at){
    return tape::consume(body,words,processor,at,drawAdapter);
}
void issueShape(bool isGame,const gxworker::QueuedShape& shape){
    if(!isGame){
        Seen s;s.shape=shape;s.bank=bankHash(reference->registers());s.arrays=reference->currentArrayBindings();
        issued.push_back(s);if(issuedBanks.size()<keptBanks)issuedBanks.push_back(reference->registers());
        hashReference(shape);
        return;
    }
    // duskNativeDrawShape.
    if(tape::capturing()&&tape::captureShape(shape))return;
    queueShape(shape);
}
// J3DCurrentMtx::load through duskNativeLoadCurrentMtx.
void currentMatrix(CommandStream& s,u32 a,u32 b){
    if(auto* capture=s.capturing();capture&&capture->tape){
        CHECK(s.acceptsTypedMatrixIndex(false));
    }
    const u32 both[2]{a,b};
    CHECK(s.writeCp(0x30,a));CHECK(s.writeCp(0x40,b));CHECK(s.writeXf(0x1018,both));
}
unsigned frameNumber{};
struct Step {int material;unsigned visible,endEarly,what;std::uint32_t a,b;};
// Where a packet's calls go. A stream: the original path, and on the game's
// stream what a tape's capture notes.
struct StreamCalls {
    bool isGame;CommandStream& s;
    bool palettes(){return true;}
    void bp(u8 reg,u32 value){CHECK(s.writeBp(reg,value));}
    void list(const std::vector<u8>& v,bool differential){
        if(isGame&&differential)tape::differential(true);
        CHECK(s.call(v));
        if(isGame&&differential)tape::differential(false);
    }
    bool wild(unsigned ops){
        for(unsigned n=ops;n;--n){
            switch(pick(4)){
            case 0:{u32 reg=pick(256);if(reg==0x52||reg==0x65)reg=0x42;CHECK(s.writeBpMasked(u8(reg),random32(),random32()));break;}
            case 1:{std::uint32_t values[6];for(auto& w:values)w=random32();const u16 at=u16(0x1000+pick(0x58));
                CHECK(s.writeXf(at,{values,std::min<std::size_t>(1+pick(6),0x1058-at)}));break;}
            case 2:{const u8 regs[]{0x30,0x40,0x50,0x60,0x72,0x81,0x93,0xb4};CHECK(s.writeCp(regs[pick(8)],random32()&0x3fffffff));break;}
            default:CHECK(s.writeBp(u8(0xe0+pick(8)),(pick(2)<<23)|random32()));break;
            }
        }
        return true;
    }
    void current(u32 a,u32 b){currentMatrix(s,a,b);}
    bool endEarly(unsigned kind){
        if(kind==1){CHECK(s.setDescriptor(GX_VA_CLR1,0));} // not noted: the capture ends here
        if(kind==2&&isGame){queue->sync();}                // GPU work: the capture ends here
        return true;
    }
    void bind(unsigned slot,const void* data,u32 size,u8 stride){CHECK(s.bindArray(slot,data,size,stride,true));}
    void xf(u16 address,const u32* words,u32 count){CHECK(s.writeXf(address,{words,count}));}
    void shape(const gxworker::QueuedShape& queued){issueShape(isGame,queued);}
};
// The direct notes of the native Link: the same calls as a tape's capture
// notes them, with no stream. What the direct builder does not cover is
// refused (the packet then takes the captured walk): a palette texture,
// calls it does not know, a packet the capture cannot hold whole.
struct NoteCalls {
    linknative::Notes& n;
    linknative::Fallback why{linknative::Fallback::none};
    bool otherForm{},plant{},planted{};
    const std::vector<u8>* ownedMaterial{};
    u32 materialRevision{};
    bool palettes(){why=linknative::Fallback::texture;return false;}
    void bp(u8 reg,u32 value){n.bp(reg,value);}
    void list(const std::vector<u8>& v,bool differential){
        if(&v==ownedMaterial){
            n.materialAt=n.used;
            n.materialRevision=materialRevision;
        }
        n.list(v.data(),std::uint32_t(v.size()),differential);
    }
    bool wild(unsigned){why=linknative::Fallback::packetData;return false;}
    void current(u32 a,u32 b){const u32 both[2]{a,b};n.cp(0x30,a);n.cp(0x40,b);n.xf(0x1018,both,2);}
    bool endEarly(unsigned){why=linknative::Fallback::cpuArrays;return false;}
    void bind(unsigned slot,const void* data,u32 size,u8 stride){n.bind(slot,data,size,stride,true);}
    void xf(u16 address,const u32* words,u32 count){
        if(otherForm&&address>=0x400&&address<0x1000){otherForm=false;++linkFormPlants;address=u16(address+9);}
        if(plant&&count>=12&&address<0x400){
            // One bit of one matrix word: what verify mode is there to find.
            u32 wrong[120];std::memcpy(wrong,words,count*4);wrong[count/2]^=0x00010000u;
            plant=false;planted=true;n.xf(address,wrong,count);return;
        }
        n.xf(address,words,count);
    }
    void shape(const gxworker::QueuedShape& queued){n.shape(&queued,sizeof(queued));}
};
// A material packet's calls (J3DMatPacket::draw's, without the tape's begin
// and end). False: the calls' receiver refused the packet (direct notes).
template <class Calls>
bool packetBody(Calls& out,Material& m,const Step& step){
    for(unsigned unit=0;unit<2;++unit){
        const auto& t=m.textures[unit];
        if(t.palette&&!out.palettes())return false;
        out.bp(0xfe,0xffffff);out.bp(u8(0x80+unit),t.mode);out.bp(u8(0x84+unit),t.lod);
        out.bp(u8(0x88+unit),t.attr);out.bp(u8(0x94+unit),0x800000|t.token);
        if(t.palette){out.bp(0x64,t.token);out.bp(0x65,(unit<<3)|(1u<<10));out.bp(u8(0x98+unit),t.token&0xffff);}
    }
    if(epochCalls==EpochCalls::colours){out.bp(0xe4,(frameNumber*7919u)&0x7ff7ff);out.bp(0xf2,(frameNumber*104729u)&0xffffff);}
    else if(epochCalls==EpochCalls::control)out.bp(0x42,frameNumber&0xffffff);
    out.list(m.list,false);
    if(m.wildOps&&!out.wild(m.wildOps))return false;
    unsigned setup=~0u;
    for(unsigned n=0;n<m.shapeCount;++n){
        if(!(step.visible>>n&1))continue;
        auto& shape=m.shapes[n];
        const bool first=setup==~0u;
        if(first){
            // loadPreDrawSetting: vertex setup and matrix indices.
            setup=shape.setup;out.list(setups[m.model*4+setup],false);
            out.current(m.current[0],m.current[1]);
        }
        out.list(shape.diff[frameNumber&1],true);
        if(shape.setup!=setup){setup=shape.setup;out.list(setups[m.model*4+setup],false);}
        // The matrix indices again, or not, by what was drawn before
        // (J3DShape::sEnvelopeFlag): must not decide a hit. In the link
        // scenarios it holds from picture to picture, as the order of a
        // scene's packets does, and changes now and then (newPicture): the
        // direct notes follow the form of the tape's last walk.
        if(linkScenario?shape.again:pick(3)==0)out.current(m.current[0]+n,m.current[1]);
        if(step.endEarly&&n==1&&!out.endEarly(step.endEarly))return false;
        out.bind(12,drawMatrices[m.model],sizeof(drawMatrices[m.model]),48);
        out.bind(13,normalMatrices[m.model],sizeof(normalMatrices[m.model]),36);
        for(unsigned group=0;group<shape.groups;++group){
            if(shape.skinSlots){
                // J3DShapeMtxMultiConcatView::load's runs: the position
                // matrix array on its table, then the slots' position
                // matrices in one XF write and their normals in another.
                u32 run[10*12];
                out.bind(12,drawMatrices[m.model],sizeof(drawMatrices[m.model]),48);
                for(unsigned k=0;k<shape.skinSlots;++k)std::memcpy(run+12*k,drawMatrices[m.model][(n+group+k)%10],48);
                out.xf(0,run,12*shape.skinSlots);
                for(unsigned k=0;k<shape.skinSlots;++k)std::memcpy(run+9*k,normalMatrices[m.model][(n+group+k)%10],36);
                out.xf(0x400,run,9*shape.skinSlots);
            }else{
                const unsigned slot=group%10;
                u32 words[12];std::memcpy(words,drawMatrices[m.model][(n+group)%10],sizeof(words));
                out.xf(u16(12*slot),words,12);
                std::memcpy(words,normalMatrices[m.model][(n+group)%10],36);
                out.xf(u16(0x400+9*slot),words,9);
                if(shape.textureMatrix){
                    std::memcpy(words,drawMatrices[m.model][(n+group+3)%10],sizeof(words));
                    out.xf(u16(0x78+12*(group%4)),words,12);
                }
            }
            gxworker::QueuedShape queued;
            queued.list=shapeLists+16*n+group;queued.listBytes=16+n+group;
            queued.generation=1+unsigned(&m-materials.data())*16+n*4+group;
            queued.casterSlot=shape.caster;queued.owner=shape.owner;queued.fade=shape.fade;
            queued.lodGroup=shape.fade!=255?static_cast<const void*>(shapeLists+n):nullptr;queued.lodLevels=shape.fade!=255?0x21:0;
            out.shape(queued);
        }
    }
    return true;
}
void packetCalls(bool isGame,Material& m,const Step& step){
    StreamCalls out{isGame,stream(isGame)};
    CHECK(packetBody(out,m,step));
}
// Code between packets: register writes, a list, an ordinary shape, a read.
void between(bool isGame,unsigned what,std::uint32_t a,std::uint32_t b){
    auto& s=stream(isGame);
    switch(what){
    case 0:CHECK(s.writeBp(u8(0x20+a%32),b));break;
    case 1:{std::vector<u8> v;bp(v,0xfe,a&0xffffff);bp(v,0x41,b);xf(v,0x1010+a%8,{b});pad(v);CHECK(s.call(v));break;}
    case 2:{
        CHECK(s.writeXf(u16(a%10*12),{reinterpret_cast<const u32*>(drawMatrices[0][a%10]),12}));
        gxworker::QueuedShape queued;queued.list=shapeLists+200;queued.listBytes=24;queued.generation=0x8000+a%100;
        issueShape(isGame,queued);
        break;}
    case 3:if(isGame)(void)s.registers();break;
    case 4:CHECK(s.bindArray(a%2?12:2,colours[a%models],sizeof(colours[0]),4,true));break;
    default:CHECK(s.writeCp(u8(0x70+a%8),b));break;
    }
}

void streamState(){
    for(auto* st:{referenceStream,gameStream})if(st)std::printf("  %s stream: error %u command %u at %zu\n",st==gameStream?"game":"reference",
        unsigned(st->error()),unsigned(st->commandError()),st->commandErrorOffset());
    const auto& st=tape::statistics();
    if(st.firstMismatch[0])std::printf("  tape verify: %s\n",st.firstMismatch);
}
Texture texture(){return {random32()&0xffff,random32()&0xffff,random32()&0xfffff,random32()&0x7fffff,pick(9)==0};}
void setUp(){
    for(auto& model:positions)for(auto& v:model)for(auto& f:v)f=float(pick(1000))/9.f;
    for(auto& model:normals)for(auto& v:model)for(auto& f:v)f=float(pick(100))/99.f;
    for(auto& model:colours)for(auto& v:model)for(auto& c:v)c=u8(random32());
    setups.clear();
    for(unsigned model=0;model<models;++model)for(unsigned variant=0;variant<4;++variant)setups.push_back(setupList(model,variant));
    materials.clear();
    for(unsigned model=0;model<models;++model)for(unsigned k=0;k<materialsPerModel;++k){
        Material m;m.model=model;
        m.list=materialList(wild?8+pick(40):bench?70+pick(40):20+pick(60));
        for(auto& t:m.textures)t=texture();
        m.current={u16(pick(1<<12)),u16(pick(1<<12))};
        m.shapeCount=1+pick(maxShapes);
        m.still=pick(4)==0;
        m.wildOps=wild?pick(6):0;
        for(auto& s:m.shapes){
            s.setup=pick(4);s.lights=bench?4:1+pick(4);s.groups=1+pick(3);s.stillSeed=random32()|1;
            s.caster=u8(pick(5)==0?1+pick(3):0);s.fade=u8(pick(6)==0?64+pick(128):255);s.owner=u16(pick(40));
            s.textureMatrix=pick(5)==0;
            if(linkScenario){s.skinSlots=pick(3)==0?2+pick(9):0;s.again=pick(3)==0;}
        }
        materials.push_back(std::move(m));
    }
    // Instances: the last model's materials are the first one's (the same
    // list bytes: one kept list for both).
    for(unsigned k=0;k<materialsPerModel;++k)materials[(models-1)*materialsPerModel+k].list=materials[k].list;
}
void patchValue(std::vector<u8>& v){
    for(std::size_t k=0;k<v.size();){
        const u8 code=v[k];
        if(code==GX_LOAD_BP_REG){if(v[k+1]!=0x52&&v[k+1]!=0x65&&v[k+1]!=0xfe&&v[k+1]!=0x64){v[k+4]=u8(random32());return;}k+=5;}
        else if(code==GX_LOAD_CP_REG)k+=6;
        else if(code==GX_LOAD_XF_REG){v[k+8]=u8(random32());return;}
        else k+=1; // NOP, invalidation
    }
}
void newPicture(){
    ++frameNumber;
    auto& any=materials[pick(unsigned(materials.size()))];
    switch(bench?11u:pick(12)){
    case 0:patchValue(any.list);break;                               // a value of a material list (a hit that carries the list)
    case 1:any.list=materialList(20+pick(60));break;                 // another material list (a miss)
    case 2:any.textures[pick(2)]=texture();break;                    // a texture swap (a hit that carries the call)
    case 3:any.shapes[pick(maxShapes)].setup=pick(4);break;          // another vertex setup
    case 4:any.shapeCount=1+pick(maxShapes);break;
    case 5:any.shapes[pick(maxShapes)].groups=1+pick(3);break;
    case 6:any.shapes[pick(maxShapes)].fade=u8(pick(2)?255:64+pick(128));break; // a value of the shape: still a hit
    case 7:any.still=!any.still;break;
    case 8:if(linkScenario){auto& shape=any.shapes[pick(maxShapes)];shape.again=!shape.again;}break; // another form, once
    default:break;
    }
    for(auto& model:drawMatrices)for(auto& m:model)for(auto& f:m)f=float(int(random32()%20000)-10000)/31.f;
    for(auto& model:normalMatrices)for(auto& m:model)for(auto& f:m)f=float(int(random32()%2000)-1000)/97.f;
    for(auto& m:materials)for(auto& s:m.shapes)differential(s.diff[frameNumber&1],s.lights,m.still,s.stillSeed);
}

std::mutex gate;std::condition_variable workerWake,gameWake;bool workerSignal{},gameSignal{};
gxworker::Platform threadedPlatform(){
    gxworker::Platform p;
    p.wakeWorker=+[]{{std::lock_guard lock(gate);workerSignal=true;}workerWake.notify_one();};
    p.waitForWorker=+[](unsigned microseconds){std::unique_lock lock(gate);
        gameWake.wait_for(lock,std::chrono::microseconds(microseconds),[]{return gameSignal;});gameSignal=false;};
    p.workerProgress=+[]{{std::lock_guard lock(gate);gameSignal=true;}gameWake.notify_one();};
    p.workerIdle=+[](unsigned microseconds){std::unique_lock lock(gate);
        workerWake.wait_for(lock,std::chrono::microseconds(microseconds),[]{return workerSignal;});workerSignal=false;};
    p.gpuToWorker=+[]{};p.gpuToGame=+[]{};
    p.now=+[]{return std::uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());};
    p.workerStuck=+[]{std::printf("FAIL the worker did not stop between two shapes within 20 s\n");std::fflush(stdout);std::_Exit(1);};
    return p;
}
void sameBank(const char* name,const char* when){
    const std::size_t word=firstBankDifference(game->registers(),reference->registers());
    if(word!=bank_layout::words){
        std::printf("FAIL %s: the game thread's bank differs from the reference's %s (picture %u)\n",name,when,frameNumber);
        describe(game->registers(),reference->registers());std::exit(1);
    }
    if(std::memcmp(&game->currentArrayBindings(),&reference->currentArrayBindings(),sizeof(CommandProcessor::ArrayBindings))){
        std::printf("FAIL %s: the game thread's bindings differ from the reference's %s (picture %u)\n",name,when,frameNumber);std::exit(1);
    }
}

void run(const char* name,gxworker::Mode mode,bool queueVerify,tape::Mode tapeMode,bool hashing,unsigned pictures,unsigned storeKilobytes=0){
    issued.clear();drawn.clear();issuedBanks.clear();drawnBanks.clear();byWorker=0;frameNumber=0;gameThread=std::this_thread::get_id();
    setUp();
    reference=new CommandProcessor(memory);game=new CommandProcessor(memory);mirror=new CommandProcessor(memory);
    for(auto* p:{reference,game,mirror})p->setLiveArrayResolver(live);
    referenceStream=new CommandStream(*reference,scratchA);gameStream=new CommandStream(*game,scratchB);
    testStream=gameStream;
    gameStream->attachBankLog(logWords);
    const std::size_t bytes=gxworker::Queue::minimumStorage+64*1024;
    void* storage=std::aligned_alloc(8,bytes);
    auto& q=gxworker::queue();queue=&q;
    gxworker::Adapter adapter{drawAdapter,mirror,nullptr,tapeApply};
    CHECK(q.start(mode,storage,bytes,adapter,mode==gxworker::Mode::threaded?threadedPlatform():gxworker::Platform{},queueVerify));
    q.hashRecords(hashing);
    tape::Hooks hooks;
    hooks.canQueue=+[]{return !linkQueueClosed&&gxworker::queue().accepting()&&gxworker::queue().tapeAvailable();};
    hooks.drawShape=queueShape;
    hooks.report=+[](const char* line){
        const std::size_t length=std::strlen(line);
        if(length>=255){std::printf("FAIL report line of %zu characters (the log keeps 254): %s",length,line);std::exit(1);}
        reportLines.emplace_back(line);
    };
    if(bench){hooks.now=nowNanos;tape::timing(true);}
    CHECK(tape::install(hooks));
    features::chosen[unsigned(features::Id::packetTape)]=tapeMode!=tape::Mode::off;
    tape::configure(tapeMode,storeKilobytes,storeKilobytes?64:0,testHandoff);
    features::moreChosen[unsigned(features::More::linkNative)]=linkMode!=linknative::Mode::off;
    tape::configureDirect(linkMode,linkHandoff);
    features::moreChosen[unsigned(features::More::bgResident)]=residentScenario;
    tape::configureResident(residentMode,residentKilobytes);
    std::thread worker;
    if(mode==gxworker::Mode::threaded)worker=std::thread([&]{q.run();});
    std::uint64_t hashedRecords=0;
    static_assert(sizeof(TargetExtent)%4==0&&sizeof(gxworker::QueuedShape)%4==0);
    referencePicture=0x811C9DC5u;referenceRecords=0;
    // The direct notes' counts at the two edges of the queue's closed window
    // (link-queue-closed): before its first picture and after its last.
    tape::DirectStatistics atClose{},atOpen{};
    auto alonePrint=+[](const char* line){
        const std::size_t length=std::strlen(line);
        if(length>=255){std::printf("FAIL report line of %zu characters (the log keeps 254): %s",length,line);std::exit(1);}
        aloneLines.emplace_back(line);
    };
    for(unsigned picture=0;picture<pictures;++picture){
        newPicture();
        if(linkQueueClosedTo&&picture==linkQueueClosedFrom)atClose=tape::directStatistics();
        if(linkQueueClosedTo&&picture==linkQueueClosedTo)atOpen=tape::directStatistics();
        linkQueueClosed=picture>=linkQueueClosedFrom&&picture<linkQueueClosedTo;
        std::vector<Step> steps;
        for(unsigned index=0;index<materials.size();++index){
            if(pick(8)==0)steps.push_back({-1,0,0,pick(6),random32(),random32()});
            const unsigned visible=!bench&&pick(10)==0?pick(8):7;
            const unsigned endEarly=!bench&&pick(25)==0?1+pick(2):0;
            steps.push_back({int(index),visible,endEarly,0,0,0});
            // The same packet twice in one picture, now and then.
            if(!bench&&pick(40)==0)steps.push_back({int(index),visible,0,0,0,0});
        }
        if(!pick(4))currentTargetExtent.logicalWidth=currentTargetExtent.pixelWidth=256+pick(64);
        for(const auto& step:steps){
            if(step.material<0){between(false,step.what,step.a,step.b);between(true,step.what,step.a,step.b);continue;}
            auto& m=materials[step.material];
            const auto saved=seed;
            packetCalls(false,m,step);
            const auto after=seed;
            seed=saved; // the same choices inside the packet on both paths
            const auto began=bench?nowNanos():0;
            // J3DMatPacket::draw: a packet of the player's models first asks
            // for direct notes; where they do not ship, its walk is noted
            // for a full tape.
            const bool admitted=tape::directMode()!=linknative::Mode::off&&m.model<linkModels;
            bool done=false;
            if(admitted){
                bool wantsState=false;
                if(linkQueueClosed)++linkClosedOffers;
                // J3DMatPacket::draw: a room model's packet says so first.
                tape::directResident(residentScenario&&step.material%2==0);
                if(residentPlantPicture&&!residentPlanted&&frameNumber>=residentPlantPicture&&step.material%2==0&&
                   tape::residentStatistics().verifyEqual>0){tape::residentPlantForTest=true;residentPlanted=true;}
                if(auto* notes=tape::directBegin(&m,m.slot,frameNumber,wantsState)){
                    CHECK(wantsState==(linkMode==linknative::Mode::verify||tapeMode==tape::Mode::verify));
                    NoteCalls out{*notes};
                    if(residentScenario&&step.material%2==0){
                        out.ownedMaterial=&m.list;
                        // Some packets have no proof, and fresh buffer words
                        // can be published with a different revision.
                        out.materialRevision=picture%7==0?0:1+unsigned(step.material)+
                            unsigned(materials.size())*(picture/13);
                    }
                    ++linkDirectPackets;
                    out.otherForm=linkFormEvery&&linkDirectPackets%linkFormEvery==0;
                    out.plant=linkPlantPicture&&!linkPlanted&&frameNumber>=linkPlantPicture;
                    if(!packetBody(out,m,step))tape::directFallback(out.why);
                    else switch(tape::directEnd(&m,m.slot,0x5eed)){
                    case linknative::End::shipped:done=true;break;
                    case linknative::End::tapeVerify:
                        // The tapes' verify mode: the original code, uncaptured.
                        seed=saved;packetCalls(true,m,step);
                        tape::verified(0x5eed);done=true;break;
                    case linknative::End::kept:linkPlanted=linkPlanted||out.planted;break;
                    case linknative::End::walk:break;
                    }
                }
            }
            if(!done){
                seed=saved;
                const int taped=admitted?tape::begin(&m,m.slot,frameNumber,true):tape::begin(&m,m.slot,frameNumber);
                packetCalls(true,m,step);
                if(taped&&tape::end(&m,m.slot,0x5eed)){
                    // Verify mode: the original code again, uncaptured.
                    seed=saved;packetCalls(true,m,step);
                    tape::verified(0x5eed);
                }
            }
            if(bench){benchNanos+=nowNanos()-began;++benchPackets;}
            CHECK(seed==after);
            if(linkScenario){
                if(linkEveryPacket||step.material%5==0){
                    if(!linkEveryPacket&&step.material%10==0)q.sync();
                    sameBank(name,"after a packet");
                }
            }else if(!testHandoff||step.material%5==0){
                if(testHandoff&&step.material%10==0)q.sync();
                sameBank(name,"after a packet");
            }
        }
        (void)gameStream->registers();
        q.sync();
        if(testHandoff||linkScenario)sameBank(name,"after a group of packets");
        if(hashing){
            // What the queue hashed for this picture's shapes, whichever way
            // each went, against the original path's shapes.
            const auto h=q.takePictureHash();
            if(h.hash!=referencePicture||h.records!=referenceRecords){
                std::printf("FAIL %s: picture %u, the queue's record hash %08x over %u records, the original path's %08x over %u\n",name,frameNumber,
                    h.hash,h.records,referencePicture,referenceRecords);std::exit(1);}
            hashedRecords+=h.records;
        }
        referencePicture=0x811C9DC5u;referenceRecords=0;
        if(linkAlone)tape::reportDirectAlone(false,alonePrint);
        if(picture%30==29)tape::report(30);
        if(pick(3)==0){const std::uint32_t a=random32(),b=random32();between(false,1,a,b);between(true,1,a,b);}
    }
    between(false,2,7,0);between(true,2,7,0);
    if(linkAlone)tape::reportDirectAlone(true,alonePrint);
    q.sync();
    if(mode==gxworker::Mode::threaded){q.stop();worker.join();}
    // Every shape in order under the original bank and bindings.
    CHECK(drawn.size()==issued.size());
    for(std::size_t i=0;i<issued.size();++i){
        const auto& want=issued[i];const auto& got=drawn[i];
        if(std::memcmp(&got.shape,&want.shape,sizeof(got.shape))){
            std::printf("FAIL %s: shape %zu differs in what it is (generation %u against %u, fade %u against %u)\n",name,i,got.shape.generation,
                want.shape.generation,got.shape.fade,want.shape.fade);std::exit(1);}
        if(std::memcmp(&got.arrays,&want.arrays,sizeof(got.arrays))){std::printf("FAIL %s: shape %zu drawn with other bindings\n",name,i);std::exit(1);}
        if(got.bank!=want.bank){std::printf("FAIL %s: shape %zu (generation %u) drawn under another bank\n",name,i,want.shape.generation);
            if(i<drawnBanks.size()&&i<issuedBanks.size())describe(drawnBanks[i],issuedBanks[i]);
            std::exit(1);}
    }
    sameBank(name,"at the end");
    const auto& st=tape::statistics();
    const auto& c=q.counters();
    CHECK(c.damaged==0&&c.unmarkedBlocks==0&&c.sumMismatches==0);
    CHECK(st.applyFailures==0&&st.consumerFailures==0);
    const bool shipping=tapeMode==tape::Mode::on;
    // The console's default mode: only the player's packets have tapes.
    const bool inputs=tapeMode==tape::Mode::materialInputs;
    const auto& ds=tape::directStatistics();
    if(bench){
        const double n=double(benchPackets?benchPackets:1),h=double(st.hits?st.hits:1),k=double(st.packets?st.packets:1);
        std::printf("BENCH %s: game path %.0f ns per packet over %llu packets (%.1f %% from tape); end(): compare %.0f ns per captured packet, push %.0f and "
            "apply %.0f per hit, flush %.0f and build %.0f per captured packet\n",name,double(benchNanos)/n,(unsigned long long)benchPackets,
            100.0*double(st.hits)/n,double(st.ticksCompare)/k,double(st.ticksPush)/h,double(st.ticksApply)/h,double(st.ticksFlush)/k,double(st.ticksBuild)/k);
    }
    if(tapeMode!=tape::Mode::off&&!bench&&!inputs){
        CHECK(st.packets>0&&st.built>0&&st.ended>0);
        CHECK(st.missBy[unsigned(tape::Miss::first)]>0);
        CHECK(!reportLines.empty());
    }
    if(shipping&&bench)CHECK(st.hits*10>st.packets*9);
    else if(shipping){
        CHECK(st.hits>0&&c.tapes==st.hits);
        CHECK(st.inlineLists>0&&st.changedLists>0&&st.changedOps>0&&st.referenced>0);
        CHECK(st.referencedDiffs>0);
        CHECK(st.transitionHits>0&&st.transitionMisses>0);
        CHECK(st.missBy[unsigned(tape::Miss::refresh)]>0);
        if(!storeKilobytes)CHECK(st.hits*2>st.packets);
        else CHECK(st.evicted>0||st.storeFull>0);
    }else if(inputs){
        CHECK(c.tapes==st.hits);
        if(linkMode==linknative::Mode::off)CHECK(st.hits==0&&st.packets==0);
        else CHECK(st.hits>0&&st.built>0);
    }else CHECK(c.tapes==0&&st.hits==0);
    if(tapeMode==tape::Mode::census)CHECK(st.census>0);
    if(tapeMode==tape::Mode::verify){
        CHECK(st.verifyPackets>0&&st.verifyShapes>0);
        if(st.verifyShapeMismatches||st.verifyBankMismatches||st.verifyBindingMismatches||st.verifyStateMismatches||st.verifyCountMismatches){
            std::printf("FAIL %s: verify mode found a difference: %s\n",name,st.firstMismatch);std::exit(1);}
    }
    if(mode==gxworker::Mode::threaded&&shipping)CHECK(byWorker.load()>0);
    if(testHandoff){
        CHECK(st.acquiredPackets>0);
        if(mode==gxworker::Mode::deferred)CHECK(st.localPackets>0);
    }
    if(shipping)CHECK(shapeWords.load()>0&&shapeWordsKept.load()*2>shapeWords.load()&&shapeWordsWrong.load()==0);
    else if(inputs)CHECK((shapeWords.load()>0)==(st.hits>0)&&shapeWordsWrong.load()==0);
    else CHECK(shapeWords.load()==0);
    {
        std::lock_guard lock(epochLock);
        std::size_t changes=0;for(const auto& [word,track]:epochTracks)changes+=track.changes;
        std::printf("  material epochs: %zu tape shapes drawn with one, %zu epochs, %zu changes from a shape's last draw; missing %zu, outside a tape %zu,"
            " one epoch over two materials %zu\n",epochDraws,epochPrints.size(),changes,epochMissing,epochOutside,epochMismatches);
        CHECK(epochMissing==0&&epochOutside==0&&epochMismatches==0&&epochDraws==shapeWords.load());
        if(epochCalls==EpochCalls::colours)CHECK(epochDraws>1000&&changes*4<epochDraws);
        if(epochCalls==EpochCalls::control)CHECK(epochDraws>1000&&changes*4>epochDraws*3);
    }
    if(linkScenario){
        std::uint64_t fallbacks=0,misses=0;
        for(auto v:ds.fallbackBy)fallbacks+=v;
        for(auto v:ds.missBy)misses+=v;
        std::printf("  native Link %s: admitted %llu, direct %llu, no tape %llu, not now %llu, walked for a case not covered %llu (textures %llu), misses: form %llu "
            "compare %llu ring %llu; notes %.0f words a direct packet; verify: checked %llu equal %llu different %llu skipped %llu%s%s; "
            "bank from the worker %llu packets, finished here %llu\n",
            linkMode==linknative::Mode::off?"off":linkMode==linknative::Mode::verify?"verify":"on",
            (unsigned long long)ds.admitted,(unsigned long long)ds.hits,(unsigned long long)ds.noTape,(unsigned long long)ds.notNow,
            (unsigned long long)fallbacks,(unsigned long long)ds.fallbackBy[unsigned(linknative::Fallback::texture)],
            (unsigned long long)ds.formMisses,(unsigned long long)misses,(unsigned long long)ds.ringRefused,
            ds.hits?double(ds.noteWords)/double(ds.hits):0.,
            (unsigned long long)ds.verifyChecked,(unsigned long long)ds.verifyEqual,(unsigned long long)ds.verifyDifferent,
            (unsigned long long)ds.verifySkipped,ds.firstDifference[0]?"; first: ":"",ds.firstDifference,
            (unsigned long long)st.acquiredPackets,(unsigned long long)st.localPackets);
        // Every "not now" has its cause.
        std::uint64_t notNowCauses=0;
        for(auto v:ds.notNowBy)notNowCauses+=v;
        CHECK(notNowCauses==ds.notNow);
        std::printf("  native Link not now by cause:");
        for(unsigned i=0;i<unsigned(tape::NotNow::count);++i)std::printf(" %s %llu",tape::notNowNames[i],(unsigned long long)ds.notNowBy[i]);
        std::printf("\n");
        if(linkQueueClosedTo){
            // While the queue is closed every packet offered is "not now" for
            // the queue and nothing else: between the window's two edges the
            // production counts admitted, not now and not now for the queue
            // each move by exactly the packets this test offered (counted
            // here, before directBegin), every other count stays. Before and
            // after, packets ship.
            const std::uint64_t offered=linkClosedOffers;
            const unsigned queueCause=unsigned(tape::NotNow::queue);
            std::printf("  queue closed for pictures %u to %u: offered %llu, admitted %llu, not now for the queue %llu\n",linkQueueClosedFrom,
                linkQueueClosedTo-1,(unsigned long long)offered,(unsigned long long)(atOpen.admitted-atClose.admitted),
                (unsigned long long)(atOpen.notNowBy[queueCause]-atClose.notNowBy[queueCause]));
            CHECK(offered>0);
            CHECK(atOpen.admitted-atClose.admitted==offered);
            CHECK(atOpen.notNowBy[queueCause]-atClose.notNowBy[queueCause]==offered&&atOpen.notNow-atClose.notNow==offered);
            for(unsigned i=0;i<unsigned(tape::NotNow::count);++i)if(i!=queueCause)CHECK(atOpen.notNowBy[i]==atClose.notNowBy[i]);
            CHECK(atOpen.hits==atClose.hits&&atOpen.noTape==atClose.noTape&&atOpen.rested==atClose.rested);
            CHECK(atOpen.formMisses==atClose.formMisses&&atOpen.ringRefused==atClose.ringRefused&&atOpen.noteWords==atClose.noteWords);
            CHECK(!std::memcmp(atOpen.missBy,atClose.missBy,sizeof(atOpen.missBy))&&!std::memcmp(atOpen.fallbackBy,atClose.fallbackBy,sizeof(atOpen.fallbackBy)));
            CHECK(atOpen.verifyChecked==atClose.verifyChecked&&atOpen.verifySkipped==atClose.verifySkipped);
            CHECK(atClose.hits>0&&ds.hits>atOpen.hits);
        }else{
            CHECK(ds.notNowBy[unsigned(tape::NotNow::queue)]==0);
        }
        if(linkMode==linknative::Mode::off)CHECK(ds.admitted==0&&ds.hits==0&&ds.verifyChecked==0);
        else if(tapeMode==tape::Mode::off){
            // packet-tape.txt 0: every packet offered is "not now" by the
            // cause off, and report() says nothing (it returns at once). The
            // direct notes' own report says it: every 450 pictures and at
            // the end.
            const unsigned offCause=unsigned(tape::NotNow::off);
            CHECK(ds.admitted>0&&ds.notNow==ds.admitted&&ds.notNowBy[offCause]==ds.admitted&&ds.hits==0&&ds.noTape==0);
            for(const auto& line:reportLines)CHECK(line.find("Native Link")==std::string::npos);
            CHECK(linkAlone&&pictures>450&&pictures<900);
            bool period=false,last=false,cause=false;
            char periodText[48],lastText[48];
            std::snprintf(periodText,sizeof(periodText),"Native Link on, last 450 pictures");
            std::snprintf(lastText,sizeof(lastText),"Native Link on, last %u pictures",pictures-450);
            for(const auto& line:aloneLines){
                period=period||line.rfind(periodText,0)==0;
                last=last||line.rfind(lastText,0)==0;
                cause=cause||line.rfind("Native Link not now, per picture: off ",0)==0;
                std::printf("  alone: %s",line.c_str());
            }
            CHECK(period&&last&&cause);
        }else CHECK(ds.admitted>0&&ds.noTape>0&&ds.fallbackBy[unsigned(linknative::Fallback::texture)]>0);
        if(linkMode==linknative::Mode::on&&tapeMode!=tape::Mode::verify&&tapeMode!=tape::Mode::off){
            CHECK(ds.hits>0&&ds.verifyChecked==0&&ds.noteWords>0);
            // Of the packets whose notes were written whole, most ship
            // (the rest: this stream changes its packets on purpose).
            if(!storeKilobytes)CHECK(ds.hits>2*(ds.formMisses+misses));
            // Notes of another form never ship: every planted one is a form miss.
            if(linkFormEvery)CHECK(linkFormPlants>0&&ds.formMisses>=linkFormPlants);
            if(linkHandoff&&!hashing)CHECK(st.acquiredPackets+st.localPackets>0);
            // A packet whose notes are given up every time (a palette
            // texture) rests: after three attempts in a row it is left to
            // the walk, so its refusals stay far below one a picture.
            if(!storeKilobytes){
                if(!ds.rested||ds.fallbackBy[unsigned(linknative::Fallback::texture)]>=ds.rested){
                    std::printf("FAIL %s: a packet that always falls back did not rest (rested %llu, texture fallbacks %llu)\n",name,
                        (unsigned long long)ds.rested,(unsigned long long)ds.fallbackBy[unsigned(linknative::Fallback::texture)]);std::exit(1);}
            }
        }
        if(linkMode==linknative::Mode::on&&tapeMode==tape::Mode::verify)CHECK(ds.hits==0&&st.verifyPackets>0);
        if(linkMode==linknative::Mode::verify){
            CHECK(ds.hits==0&&ds.verifyChecked>0&&ds.verifyEqual+ds.verifyDifferent==ds.verifyChecked);
            if(linkPlantPicture){
                // The control: the one wrong word, found and placed.
                if(!linkPlanted||ds.verifyDifferent!=1||!std::strstr(ds.firstDifference,"notes op")||!std::strstr(ds.firstDifference,"word")){
                    std::printf("FAIL %s: a planted wrong matrix word (planted %d) gave %llu differences: %s\n",name,int(linkPlanted),
                        (unsigned long long)ds.verifyDifferent,ds.firstDifference);std::exit(1);}
            }else if(ds.verifyDifferent){
                std::printf("FAIL %s: the direct notes differ from the walk's in %llu packets: %s\n",name,(unsigned long long)ds.verifyDifferent,ds.firstDifference);
                std::exit(1);
            }
        }
    }
    if(residentScenario){
        const auto& rs=tape::residentStatistics();
        std::uint64_t instead=0;
        std::printf("  bgresident %s: offered %llu, from the kept record %llu, ring refused %llu, kept %llu, not kept %llu, no room %llu, evicted %llu; "
            "compared instead:",residentMode==tape::ResidentMode::verify?"verify":"on",(unsigned long long)rs.offered,(unsigned long long)rs.replayed,
            (unsigned long long)rs.ringRefused,(unsigned long long)rs.made,(unsigned long long)rs.notKept,(unsigned long long)rs.noRoom,
            (unsigned long long)rs.evicted);
        for(unsigned i=1;i<unsigned(tape::ResidentWhy::count);++i){instead+=rs.compareBy[i];std::printf(" %s %llu",tape::residentWhyNames[i],(unsigned long long)rs.compareBy[i]);}
        std::printf("; verify: checked %llu equal %llu different %llu%s%s\n",(unsigned long long)rs.verifyChecked,(unsigned long long)rs.verifyEqual,
            (unsigned long long)rs.verifyDifferent,rs.firstDifference[0]?"; first: ":"",rs.firstDifference);
        // A packet that reaches directEnd either ships its kept record or takes the comparison.
        if(residentMode==tape::ResidentMode::on)CHECK(rs.offered==rs.replayed+rs.ringRefused+instead);
        // The tapes' verify mode walks every packet (no direct packet ships),
        // so nothing is kept and nothing may bypass that check.
        if(tapeMode==tape::Mode::verify)CHECK(rs.made==0&&rs.replayed==0&&rs.verifyChecked==0);
        else CHECK(rs.made>0&&rs.offered>0);
        if(tapeMode!=tape::Mode::verify&&residentMode==tape::ResidentMode::on){
            // Most room packets ship their kept record (this stream changes
            // its packets on purpose, a quarter of them a picture or so).
            if(epochCalls==EpochCalls::none)CHECK(rs.replayed>0);
            // Colour calls that change every picture are changed calls: such
            // a record is not kept (the comparison keeps deciding).
            if(epochCalls!=EpochCalls::none)CHECK(rs.notKept>0);
            else if(!residentKilobytes&&!storeKilobytes&&rs.replayed*3<rs.offered){
                std::printf("FAIL %s: only %llu of %llu room packets shipped their kept record\n",name,(unsigned long long)rs.replayed,
                    (unsigned long long)rs.offered);std::exit(1);}
            CHECK(rs.verifyChecked==0);
        }
        if(residentKilobytes)CHECK(rs.noRoom+rs.evicted>0);
        if(residentMode==tape::ResidentMode::verify){
            CHECK(rs.replayed==0&&rs.verifyChecked>100&&rs.verifyEqual+rs.verifyDifferent==rs.verifyChecked);
            CHECK(rs.versionedMaterialHits>0);
            if(residentPlantPicture){
                if(!residentPlanted||rs.verifyDifferent!=1||!std::strstr(rs.firstDifference,"record word")){
                    std::printf("FAIL %s: one planted wrong word (planted %d) gave %llu differences: %s\n",name,int(residentPlanted),
                        (unsigned long long)rs.verifyDifferent,rs.firstDifference);std::exit(1);}
            }else if(rs.verifyDifferent){
                std::printf("FAIL %s: the kept records differ from the comparison's in %llu packets: %s\n",name,(unsigned long long)rs.verifyDifferent,
                    rs.firstDifference);std::exit(1);
            }
        }
        bool said=false;
        for(const auto& line:reportLines)said=said||line.rfind("Native bgresident ",0)==0;
        CHECK(said);
    }
    std::printf("PASS %s: %zu shapes in order under the original bank and bindings, every word (%zu by the worker); %llu packets, %llu from "
        "their tape in %llu records of %llu words, %llu tapes made, misses: first %llu calls %llu kind %llu list size %llu list shape %llu list arrays %llu "
        "shapes %llu kept again %llu; ended early %llu (%s); per hit: kept calls %.1f, values %.1f, differential lists %.2f, changed lists %.3f, "
        "changed calls %.3f; store peak %lu of %lu KiB, evicted %llu, store full %llu; verify %llu packets %llu shapes\n",
        name,issued.size(),byWorker.load(),
        (unsigned long long)st.packets,(unsigned long long)st.hits,(unsigned long long)c.tapes,(unsigned long long)c.tapeWords,(unsigned long long)st.built,
        (unsigned long long)st.missBy[unsigned(tape::Miss::first)],(unsigned long long)st.missBy[unsigned(tape::Miss::opCount)],
        (unsigned long long)st.missBy[unsigned(tape::Miss::opKind)],(unsigned long long)st.missBy[unsigned(tape::Miss::listSize)],
        (unsigned long long)st.missBy[unsigned(tape::Miss::listStructure)],(unsigned long long)st.missBy[unsigned(tape::Miss::listBases)],
        (unsigned long long)st.missBy[unsigned(tape::Miss::shape)],(unsigned long long)st.missBy[unsigned(tape::Miss::refresh)],
        (unsigned long long)st.ended,st.firstEnd?st.firstEnd:"none",
        st.hits?double(st.referenced)/double(st.hits):0.,st.hits?double(st.inlineOps)/double(st.hits):0.,st.hits?double(st.inlineLists)/double(st.hits):0.,
        st.hits?double(st.changedLists)/double(st.hits):0.,st.hits?double(st.changedOps)/double(st.hits):0.,
        (unsigned long)(st.storePeakWords/256),(unsigned long)(st.storeWords/256),(unsigned long long)st.evicted,(unsigned long long)st.storeFull,
        (unsigned long long)st.verifyPackets,(unsigned long long)st.verifyShapes);
    if(hashing){
        CHECK(hashedRecords>1000);
        std::printf("  record hashes: %u pictures and %llu records with the hash of the original path's shapes\n",pictures,(unsigned long long)hashedRecords);
    }
    for(std::size_t i=reportLines.size()>4?reportLines.size()-4:0;i<reportLines.size();++i)std::printf("  log: %s",reportLines[i].c_str());
    q.accept(false);
    delete gameStream;delete referenceStream;testStream=nullptr;
    std::free(storage);
}
}
static void ordonColors(){
    CommandMemory memory;
    auto shared=std::make_unique<CommandProcessor>(memory);
    auto split=std::make_unique<CommandProcessor>(memory);
    auto reference=std::make_unique<CommandProcessor>(memory);
    CommandProcessor::MaterialInputs oldInputs{},newInputs{};
    shared->useMaterialInputs(&oldInputs);
    split->useMaterialInputs(&newInputs);
    setCompiledLists(true,false);
    using namespace dusk::native::features;
    chosen[unsigned(Id::ordon)]=true;
    setStage("F_SP103",false);
    for(unsigned frame=0;frame<128;++frame){
        std::vector<u8> list;
        for(unsigned color=1;color<=3;++color){
            bp(list,0xe0+color*2,(frame<<6)|color);
            for(unsigned n=0;n<3;++n)bp(list,0xe1+color*2,((frame%4)<<9)|color);
        }
        for(unsigned n=0;n<8;++n)bp(list,0xe0+n,0x800000|n|(frame%2)<<13);
        if(frame==70)list[76]=0xe2; // valid GX write but not the grouped command pattern
        CHECK(reference->execute(list));
        setWithout(maskOf("ordon"));CHECK(shared->executeList(list,true,true));
        setWithout(0);CHECK(split->executeList(list,true,true));
        CHECK(firstBankDifference(reference->registers(),shared->registers())==bank_layout::words);
        CHECK(firstBankDifference(reference->registers(),split->registers())==bank_layout::words);
    }
    CHECK(oldInputs.colorRuns==127&&newInputs.colorRuns==127);
    std::puts("PASS SP103 split colors: same register bank and epochs, including a fallback list");
}
// The switch `linknative` by its words: on by default since Alpha 32,
// linknative=0 in features.txt turns it off and "all" leaves it as it was,
// held off by an A/B (ab= and paint-ab.txt name it through moreMaskOf and
// setMoreWithout) and by a reference picture, each read by
// tape::directMode() at the next packet.
void linkSwitch(){
    const unsigned id=unsigned(features::More::linkNative);
    CHECK(features::moreChosen[id]&&features::on(features::More::linkNative));
    tape::configureDirect(linknative::Mode::on,true);
    CHECK(tape::directMode()==linknative::Mode::on);
    CHECK(features::parse("linknative=0")==0&&!features::moreChosen[id]);
    CHECK(tape::directMode()==linknative::Mode::off);
    CHECK(features::parse("all")==0&&!features::moreChosen[id]);
    CHECK(features::parse("linknative=1")==0&&features::moreChosen[id]);
    CHECK(tape::directMode()==linknative::Mode::on&&std::strstr(features::text()," linknative=1"));
    const unsigned mask=features::moreMaskOf("linknative");
    CHECK(mask==1u<<id);
    features::setMoreWithout(mask);
    CHECK(tape::directMode()==linknative::Mode::off&&std::strstr(features::text()," linknative=0"));
    features::setMoreWithout(features::moreMaskOf("recstore"));
    CHECK(tape::directMode()==linknative::Mode::on);
    features::setMoreWithout(0);
    features::setReference(true);
    CHECK(tape::directMode()==linknative::Mode::off);
    features::setReference(false);
    tape::configureDirect(linknative::Mode::verify,true);
    CHECK(tape::directMode()==linknative::Mode::verify);
    CHECK(features::parse("linknative=0")==0&&!features::moreChosen[id]&&tape::directMode()==linknative::Mode::off);
    CHECK(features::parse("none linknative=1 none")==0&&!features::moreChosen[id]);
    std::puts("PASS native Link switch: on by default, linknative=0 turns it off and `all` keeps that, linknative=1 chooses it, an A/B mask and a reference picture hold it off");
}
int main(int argc,char** argv){
    // One scenario per process (the tapes use the process's one queue).
    const char* which=argc>1?argv[1]:"";
    auto is=[&](const char* name){return !std::strcmp(which,name);};
    using gxworker::Mode;
    if(is("ordon-colors"))ordonColors();
    else if(is("on"))run("deferred queue, tapes on",Mode::deferred,false,tape::Mode::on,false,240);
    else if(is("off"))run("deferred queue, tapes off",Mode::deferred,false,tape::Mode::off,false,40);
    else if(is("census"))run("deferred queue, census",Mode::deferred,false,tape::Mode::census,false,120);
    else if(is("verify"))run("deferred queue, the tapes' verify mode",Mode::deferred,false,tape::Mode::verify,false,160);
    else if(is("queue-verify"))run("deferred queue with its verify mode, tapes on",Mode::deferred,true,tape::Mode::on,false,120);
    else if(is("small-store"))run("deferred queue, a store too small for every tape",Mode::deferred,false,tape::Mode::on,false,240,20);
    else if(is("hash-on"))run("record hashes, tapes on",Mode::deferred,false,tape::Mode::on,true,160);
    else if(is("hash-off"))run("record hashes, tapes off",Mode::deferred,false,tape::Mode::off,true,160);
    else if(is("fuzz")){wild=true;run("deferred queue, random register traffic in every packet",Mode::deferred,false,tape::Mode::on,false,240);}
    else if(is("fuzz-verify")){wild=true;run("random register traffic, the tapes' verify mode",Mode::deferred,false,tape::Mode::verify,false,160);}
    else if(is("threads"))run("queue with a consumer thread, tapes on",Mode::threaded,false,tape::Mode::on,false,240);
    else if(is("threads-verify"))run("queue with a consumer thread and its verify mode",Mode::threaded,true,tape::Mode::on,false,120);
    else if(is("threads-fuzz")){wild=true;run("queue with a consumer thread, random register traffic",Mode::threaded,false,tape::Mode::on,false,200);}
    else if(is("handoff")){testHandoff=true;run("shared completed bank",Mode::deferred,false,tape::Mode::on,false,240);}
    else if(is("threads-handoff")){testHandoff=true;wild=true;run("shared completed bank with a consumer",Mode::threaded,false,tape::Mode::on,false,240);}
    else if(is("bench-off")){bench=true;run("bench, original path",Mode::deferred,false,tape::Mode::off,false,400);}
    else if(is("bench-census")){bench=true;run("bench, census",Mode::deferred,false,tape::Mode::census,false,400);}
    else if(is("bench-on")){bench=true;run("bench, tapes on",Mode::deferred,false,tape::Mode::on,false,400);}
    else if(is("threads-small")){run("queue with a consumer thread, a store too small",Mode::threaded,false,tape::Mode::on,false,200,20);}
    else if(!std::strncmp(which,"link-",5)||!std::strncmp(which,"threads-link",12)){
        // The native Link. The tapes' mode is the console's default (material
        // inputs: only the player's packets have tapes) unless named.
        linkScenario=true;
        const auto inputs=tape::Mode::materialInputs;
        if(is("link-switch"))linkSwitch();
        else if(is("link-off")){run("native Link off",Mode::deferred,false,inputs,false,160);}
        else if(is("link-on")){linkMode=linknative::Mode::on;linkFormEvery=61;run("native Link on",Mode::deferred,false,inputs,false,240);}
        else if(is("link-on-tapes")){linkMode=linknative::Mode::on;linkFormEvery=61;run("native Link on, every packet taped",Mode::deferred,false,tape::Mode::on,false,240);}
        else if(is("link-runs")){linkMode=linknative::Mode::on;linkEveryPacket=false;run("native Link on, runs left to the worker",Mode::deferred,false,inputs,false,240);}
        else if(is("link-nohandoff")){linkMode=linknative::Mode::on;linkHandoff=false;run("native Link on, no hand-off",Mode::deferred,false,inputs,false,200);}
        else if(is("link-verify")){linkMode=linknative::Mode::verify;run("native Link verify",Mode::deferred,false,inputs,false,240);}
        else if(is("link-verify-tapes")){linkMode=linknative::Mode::verify;run("native Link verify, every packet taped",Mode::deferred,false,tape::Mode::on,false,200);}
        else if(is("link-verify-plant")){linkMode=linknative::Mode::verify;linkPlantPicture=40;run("native Link verify, one wrong matrix word",Mode::deferred,false,inputs,false,120);}
        else if(is("link-queue-closed")){linkMode=linknative::Mode::on;linkQueueClosedFrom=60;linkQueueClosedTo=96;
            run("native Link on, the worker's queue closed for 36 pictures",Mode::deferred,false,inputs,false,240);}
        else if(is("link-tapes-off")){linkMode=linknative::Mode::on;linkAlone=true;
            run("native Link on, packet-tape.txt 0: only the direct notes' own report speaks",Mode::deferred,false,tape::Mode::off,false,480);}
        else if(is("link-tape-verify")){linkMode=linknative::Mode::on;run("native Link on, the tapes' verify mode",Mode::deferred,false,tape::Mode::verify,false,160);}
        else if(is("link-queue-verify")){linkMode=linknative::Mode::on;run("native Link on, the queue's verify mode",Mode::deferred,true,inputs,false,120);}
        else if(is("link-small-store")){linkMode=linknative::Mode::on;run("native Link on, a store too small for every tape",Mode::deferred,false,tape::Mode::on,false,240,20);}
        else if(is("link-hash-on")){linkMode=linknative::Mode::on;run("record hashes, native Link on",Mode::deferred,false,inputs,true,160);}
        else if(is("link-hash-off")){run("record hashes, native Link off",Mode::deferred,false,inputs,true,160);}
        else if(is("threads-link")){linkMode=linknative::Mode::on;linkFormEvery=61;run("consumer thread, native Link on",Mode::threaded,false,inputs,false,240);}
        else if(is("threads-link-runs")){linkMode=linknative::Mode::on;linkEveryPacket=false;run("consumer thread, native Link on, runs left to the worker",Mode::threaded,false,inputs,false,240);}
        else if(is("threads-link-verify")){linkMode=linknative::Mode::verify;run("consumer thread, native Link verify",Mode::threaded,false,inputs,false,200);}
        else if(is("link-epoch")){linkMode=linknative::Mode::on;epochCalls=EpochCalls::colours;run("native Link on, colour calls every picture",Mode::deferred,false,inputs,false,240);}
        else if(is("link-epoch-control")){linkMode=linknative::Mode::on;epochCalls=EpochCalls::control;run("native Link on, a constant alpha call every picture",Mode::deferred,false,inputs,false,240);}
        else {std::printf("unknown native Link scenario %s\n",which);return 2;}
    }
    else if(!std::strncmp(which,"resident-",9)||!std::strncmp(which,"threads-resident",16)){
        // Resident room packets: the native Link's direct way, the tapes in
        // the console's default mode, some packets kept as room packets.
        linkScenario=true;residentScenario=true;linkMode=linknative::Mode::on;
        const auto inputs=tape::Mode::materialInputs;
        if(is("resident-on")){linkFormEvery=61;run("bgresident on",Mode::deferred,false,inputs,false,240);}
        else if(is("resident-runs")){linkEveryPacket=false;run("bgresident on, runs left to the worker",Mode::deferred,false,inputs,false,240);}
        else if(is("resident-nohandoff")){linkHandoff=false;run("bgresident on, no hand-off",Mode::deferred,false,inputs,false,200);}
        else if(is("resident-verify")){residentMode=tape::ResidentMode::verify;run("bgresident verify",Mode::deferred,false,inputs,false,240);}
        else if(is("resident-verify-plant")){residentMode=tape::ResidentMode::verify;residentPlantPicture=40;
            run("bgresident verify, one wrong word planted in a kept record",Mode::deferred,false,inputs,false,120);}
        else if(is("resident-tape-verify")){run("bgresident on, the tapes' verify mode",Mode::deferred,false,tape::Mode::verify,false,160);}
        else if(is("resident-small-store")){residentKilobytes=4;run("bgresident on, a kept-record store too small",Mode::deferred,false,inputs,false,240);}
        else if(is("resident-hash-on")){run("record hashes, bgresident on",Mode::deferred,false,inputs,true,160);}
        else if(is("resident-epoch")){epochCalls=EpochCalls::colours;run("bgresident on, colour calls every picture",Mode::deferred,false,inputs,false,240);}
        else if(is("threads-resident")){linkFormEvery=61;run("consumer thread, bgresident on",Mode::threaded,false,inputs,false,240);}
        else if(is("threads-resident-runs")){linkEveryPacket=false;run("consumer thread, bgresident on, runs left to the worker",Mode::threaded,false,inputs,false,240);}
        else if(is("threads-resident-verify")){residentMode=tape::ResidentMode::verify;run("consumer thread, bgresident verify",Mode::threaded,false,inputs,false,200);}
        else {std::printf("unknown bgresident scenario %s\n",which);return 2;}
    }
    else {std::printf("usage: packet_tape_test on|off|census|verify|queue-verify|small-store|hash-on|hash-off|fuzz|fuzz-verify|threads|threads-verify|threads-fuzz|threads-small\n");return 2;}
    return 0;
}
