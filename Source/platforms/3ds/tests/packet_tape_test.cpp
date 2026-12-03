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
// A material packet's calls (J3DMatPacket::draw's, without the tape's begin
// and end).
void packetCalls(bool isGame,Material& m,const Step& step){
    auto& s=stream(isGame);
    for(unsigned unit=0;unit<2;++unit){
        const auto& t=m.textures[unit];
        CHECK(s.writeBp(0xfe,0xffffff));CHECK(s.writeBp(u8(0x80+unit),t.mode));CHECK(s.writeBp(u8(0x84+unit),t.lod));
        CHECK(s.writeBp(u8(0x88+unit),t.attr));CHECK(s.writeBp(u8(0x94+unit),0x800000|t.token));
        if(t.palette){CHECK(s.writeBp(0x64,t.token));CHECK(s.writeBp(0x65,(unit<<3)|(1u<<10)));CHECK(s.writeBp(u8(0x98+unit),t.token&0xffff));}
    }
    CHECK(s.call(m.list));
    for(unsigned n=m.wildOps;n;--n){
        switch(pick(4)){
        case 0:{u32 reg=pick(256);if(reg==0x52||reg==0x65)reg=0x42;CHECK(s.writeBpMasked(u8(reg),random32(),random32()));break;}
        case 1:{std::uint32_t values[6];for(auto& w:values)w=random32();const u16 at=u16(0x1000+pick(0x58));
            CHECK(s.writeXf(at,{values,std::min<std::size_t>(1+pick(6),0x1058-at)}));break;}
        case 2:{const u8 regs[]{0x30,0x40,0x50,0x60,0x72,0x81,0x93,0xb4};CHECK(s.writeCp(regs[pick(8)],random32()&0x3fffffff));break;}
        default:CHECK(s.writeBp(u8(0xe0+pick(8)),(pick(2)<<23)|random32()));break;
        }
    }
    unsigned setup=~0u;
    for(unsigned n=0;n<m.shapeCount;++n){
        if(!(step.visible>>n&1))continue;
        auto& shape=m.shapes[n];
        const bool first=setup==~0u;
        if(first){
            // loadPreDrawSetting: vertex setup and matrix indices.
            setup=shape.setup;CHECK(s.call(setups[m.model*4+setup]));
            currentMatrix(s,m.current[0],m.current[1]);
        }
        const auto& diff=shape.diff[frameNumber&1];
        if(isGame)tape::differential(true);
        CHECK(s.call(diff));
        if(isGame)tape::differential(false);
        if(shape.setup!=setup){setup=shape.setup;CHECK(s.call(setups[m.model*4+setup]));}
        // The matrix indices again, or not, by what was drawn before
        // (J3DShape::sEnvelopeFlag): must not decide a hit.
        if(pick(3)==0)currentMatrix(s,m.current[0]+n,m.current[1]);
        if(step.endEarly==1&&n==1){CHECK(s.setDescriptor(GX_VA_CLR1,0));} // not noted: the capture ends here
        if(step.endEarly==2&&n==1&&isGame){queue->sync();}                // GPU work: the capture ends here
        CHECK(s.bindArray(12,drawMatrices[m.model],sizeof(drawMatrices[m.model]),48,true));
        CHECK(s.bindArray(13,normalMatrices[m.model],sizeof(normalMatrices[m.model]),36,true));
        for(unsigned group=0;group<shape.groups;++group){
            const unsigned slot=group%10;
            u32 words[12];std::memcpy(words,drawMatrices[m.model][(n+group)%10],sizeof(words));
            CHECK(s.writeXf(u16(12*slot),{words,12}));
            std::memcpy(words,normalMatrices[m.model][(n+group)%10],36);
            CHECK(s.writeXf(u16(0x400+9*slot),{words,9}));
            if(shape.textureMatrix){
                std::memcpy(words,drawMatrices[m.model][(n+group+3)%10],sizeof(words));
                CHECK(s.writeXf(u16(0x78+12*(group%4)),{words,12}));
            }
            gxworker::QueuedShape queued;
            queued.list=shapeLists+16*n+group;queued.listBytes=16+n+group;
            queued.generation=1+unsigned(&m-materials.data())*16+n*4+group;
            queued.casterSlot=shape.caster;queued.owner=shape.owner;queued.fade=shape.fade;
            queued.lodGroup=shape.fade!=255?static_cast<const void*>(shapeLists+n):nullptr;queued.lodLevels=shape.fade!=255?0x21:0;
            issueShape(isGame,queued);
        }
    }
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
    hooks.canQueue=+[]{return gxworker::queue().accepting()&&gxworker::queue().tapeAvailable();};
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
    std::thread worker;
    if(mode==gxworker::Mode::threaded)worker=std::thread([&]{q.run();});
    std::uint64_t hashedRecords=0;
    static_assert(sizeof(TargetExtent)%4==0&&sizeof(gxworker::QueuedShape)%4==0);
    referencePicture=0x811C9DC5u;referenceRecords=0;
    for(unsigned picture=0;picture<pictures;++picture){
        newPicture();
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
            const int taped=tape::begin(&m,m.slot,frameNumber);
            packetCalls(true,m,step);
            if(taped&&tape::end(&m,m.slot,0x5eed)){
                // Verify mode: the original code again, uncaptured.
                seed=saved;packetCalls(true,m,step);
                tape::verified(0x5eed);
            }
            if(bench){benchNanos+=nowNanos()-began;++benchPackets;}
            CHECK(seed==after);
            if(!testHandoff||step.material%5==0){
                if(testHandoff&&step.material%10==0)q.sync();
                sameBank(name,"after a packet");
            }
        }
        (void)gameStream->registers();
        q.sync();
        if(testHandoff)sameBank(name,"after a group of packets");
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
        if(picture%30==29)tape::report(30);
        if(pick(3)==0){const std::uint32_t a=random32(),b=random32();between(false,1,a,b);between(true,1,a,b);}
    }
    between(false,2,7,0);between(true,2,7,0);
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
    if(bench){
        const double n=double(benchPackets?benchPackets:1),h=double(st.hits?st.hits:1),k=double(st.packets?st.packets:1);
        std::printf("BENCH %s: game path %.0f ns per packet over %llu packets (%.1f %% from tape); end(): compare %.0f ns per captured packet, push %.0f and "
            "apply %.0f per hit, flush %.0f and build %.0f per captured packet\n",name,double(benchNanos)/n,(unsigned long long)benchPackets,
            100.0*double(st.hits)/n,double(st.ticksCompare)/k,double(st.ticksPush)/h,double(st.ticksApply)/h,double(st.ticksFlush)/k,double(st.ticksBuild)/k);
    }
    if(tapeMode!=tape::Mode::off&&!bench){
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
    else CHECK(shapeWords.load()==0);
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
    else {std::printf("usage: packet_tape_test on|off|census|verify|queue-verify|small-store|hash-on|hash-off|fuzz|fuzz-verify|threads|threads-verify|threads-fuzz|threads-small\n");return 2;}
    return 0;
}
