// The second painter (runtime/gx_front.hpp), phase B: the front thread owns
// the front end from the painter's first call until the game thread takes it
// back.
//  1. The ring and the run protocol: random runs of written calls with
//     arguments of every size, GXCmd byte runs (also longer than one byte
//     record: written in pieces) and records large enough to wrap a small
//     ring; the front thread makes every call once, in order, with the values
//     the game thread had when it wrote it. Half the runs end the painter
//     without waiting (pause) and write more calls behind it, as the logic
//     tick does, before the picture's take; a take returns only when the last
//     call is made. The GX game party moves to the front thread at begin and
//     back at the take, never while it makes a call. The same without a
//     thread (deferred mode: the game thread makes the calls at the take).
//  2. The hand-over of the register bank: the same random command sequences
//     made directly on one command stream, and written by the game thread
//     and made by the front thread on another: at every shape the bank (every
//     word: registers, valid bits, epochs, hashes, colour latches, palette
//     loads) and the processor's log of the words it changed (what the worker
//     queue sends) are identical, and so is the final bank and the array
//     bindings.
//  3. The game thread's copies of per-thread values (gx_front_wrap.cpp
//     FRONT_MIRROR: the fade, the shadow caster, the levels of detail and the
//     owner label written with each shape): random setters written for the
//     front thread and mirrored on the game thread, shapes that carry the
//     game thread's copy, the started record applying it at begin and the
//     ending record handing the front thread's back at the take: at every
//     shape the carried value is the one the front thread holds, and at every
//     take the game thread's copy is the front thread's.
// Built a second time with ThreadSanitizer.
#include "../runtime/gx_front.hpp"
#include "../runtime/gx_stream.hpp"
#include "../runtime/gx_bank_delta.hpp"
#include "../runtime/gx_compact_cache.hpp"
#include <dolphin/gx/GXCommandList.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace dusk::native;
using namespace dusk::native::gx;
extern "C" void OSPanic(const char*,int,const char* message,...){throw std::runtime_error(message);}
extern "C" void DCFlushRange(void*,u32){}
thread_local dusk::native::gx::StaticGeometryHint dusk::native::gx::staticGeometryHint{};


namespace {
std::uint32_t seed=0x9E3779B9u;
std::uint32_t random32(){seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed;}
unsigned pick(unsigned n){return random32()%n;}
#define CHECK(condition) do{if(!(condition)){std::printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#condition);std::exit(1);}}while(0)

// ---- a platform: the front thread, its wake-ups, and the party ----
std::mutex lock;std::condition_variable wakeUp,progress;bool wakePending{},progressPending{};
std::atomic<bool> making{};          // the front thread is inside a call
std::atomic<int> party{0};           // 0 game thread, 1 front thread
std::atomic<unsigned> partyMoves{};
void wake(){{std::lock_guard g(lock);wakePending=true;}wakeUp.notify_one();}
void waitForFront(unsigned us){
    std::unique_lock g(lock);
    progress.wait_for(g,std::chrono::microseconds(us),[]{return progressPending;});progressPending=false;
}
void frontIdle(unsigned us){
    std::unique_lock g(lock);
    wakeUp.wait_for(g,std::chrono::microseconds(us),[]{return wakePending;});wakePending=false;
}
void frontProgress(){{std::lock_guard g(lock);progressPending=true;}progress.notify_one();}
void toFront(){CHECK(!making.load());CHECK(party.exchange(1)==0);++partyMoves;}
void toGame(){CHECK(!making.load());CHECK(party.exchange(0)==1);++partyMoves;}
front::Platform platform(bool threaded){
    front::Platform p{};
    p.toFront=toFront;p.toGame=toGame;
    if(threaded){p.wakeFront=wake;p.waitForFront=waitForFront;p.frontIdle=frontIdle;p.frontProgress=frontProgress;}
    return p;
}

// ---- part 1: calls with their values, in order ----
struct Made {std::uint32_t kind,a,b,c;};
std::vector<Made> made;      // the front thread's (read by the game thread after a run)
std::vector<Made> expected;  // the game thread's
struct Twelve {float m[12];};
void callSmall(std::uint8_t a,std::uint16_t b,std::uint32_t c){making=true;made.push_back({1,a,b,c});making=false;}
void callWide(std::uint64_t a,float b,const void* c){
    making=true;std::uint32_t bits;std::memcpy(&bits,&b,4);
    made.push_back({2,std::uint32_t(a^(a>>32)),bits,std::uint32_t(reinterpret_cast<std::uintptr_t>(c))});making=false;
}
void callMatrix(Twelve m,std::uint32_t id){
    making=true;std::uint32_t sum=0;for(float v:m.m){std::uint32_t bits;std::memcpy(&bits,&v,4);sum=sum*31+bits;}
    made.push_back({3,sum,id,0});making=false;
}
void callNothing(){making=true;made.push_back({4,0,0,0});making=false;}
// A run of words copied into its record (GXNativeLoadXf's form).
void callWords(const std::uint32_t* words,std::uint32_t count){
    making=true;std::uint32_t sum=0;for(std::uint32_t i=1;i<count;++i)sum=sum*131+words[i];
    made.push_back({5,words[0],count,sum});making=false;
}
void bytesSink(const std::uint8_t* data,std::size_t count){
    making=true;for(std::size_t i=0;i<count;++i)made.push_back({6,data[i],0,0});making=false;
}
void protocol(bool threaded,unsigned rounds){
    unsigned paused=0;
    alignas(8) static std::uint8_t storage[front::Front::minimumStorage];
    auto& f=front::front();
    f.detachForTest();
    CHECK(f.start(storage,sizeof(storage),platform(threaded),!threaded));
    front::Front::bytesSink=bytesSink;
    std::thread thread;
    if(threaded)thread=std::thread([&f]{f.run();});
    made.clear();expected.clear();
    Twelve scratch{};
    for(unsigned round=0;round<rounds;++round){
        f.setPainting(true);CHECK(f.tryBegin());CHECK(front::recording&&f.owns());
        if(threaded){CHECK(party.load()==1);}
        for(unsigned n=pick(400);n;--n){
            switch(pick(6)){
            case 0:{const std::uint8_t a=std::uint8_t(random32());const std::uint16_t b=std::uint16_t(random32());const std::uint32_t c=random32();
                CHECK(front::defer<&callSmall>(a,b,c));expected.push_back({1,a,b,c});break;}
            case 1:{const std::uint64_t a=(std::uint64_t(random32())<<32)|random32();const float b=float(random32()%1000)*0.25f;
                const void* c=reinterpret_cast<const void*>(std::uintptr_t(random32()&~3u));
                CHECK(front::defer<&callWide>(a,b,c));std::uint32_t bits;std::memcpy(&bits,&b,4);
                expected.push_back({2,std::uint32_t(a^(a>>32)),bits,std::uint32_t(reinterpret_cast<std::uintptr_t>(c))});break;}
            case 2:{ // the caller's matrix is scratch it rewrites at once: the record keeps the values
                for(float& v:scratch.m)v=float(random32()%5000);
                const std::uint32_t id=random32()%64;
                std::uint32_t sum=0;for(float v:scratch.m){std::uint32_t bits;std::memcpy(&bits,&v,4);sum=sum*31+bits;}
                CHECK(front::defer<&callMatrix>(scratch,id));expected.push_back({3,sum,id,0});
                for(float& v:scratch.m)v=-1;break;}
            case 3:CHECK(front::defer<&callNothing>());expected.push_back({4,0,0,0});break;
            case 4:{ // large records: the ring wraps
                const std::uint32_t count=1+pick(pick(8)?40:1500);
                std::uint32_t* at=f.reserve(count);CHECK(at);
                std::uint32_t sum=0;at[0]=random32();
                for(std::uint32_t i=1;i<count;++i){at[i]=random32();sum=sum*131+at[i];}
                expected.push_back({5,at[0],count,sum});
                f.publish(+[](const std::uint32_t* words,std::uint32_t count){callWords(words,count);},count);break;}
            default:{ // GXCmd bytes, one value at a time, and raw blocks longer than a byte record
                if(pick(8)==0){
                    std::uint8_t block[700];const unsigned size=1+pick(sizeof(block));
                    for(unsigned i=0;i<size;++i){block[i]=std::uint8_t(random32());expected.push_back({6,block[i],0,0});}
                    f.bytes(block,size);break;
                }
                for(unsigned k=1+pick(12);k;--k){
                    const unsigned size=1u<<pick(3);std::uint8_t value[4];
                    for(unsigned i=0;i<size;++i){value[i]=std::uint8_t(random32());expected.push_back({6,value[i],0,0});}
                    f.bytes(value,size);
                }
                break;}
            }
        }
        if(pick(2)){
            // The painter ends without waiting: the front thread still owns
            // the front end and goes on; the logic tick's calls are written
            // behind the painter's, then the picture's close takes it back.
            f.setPainting(false);f.pause();++paused;
            CHECK(!front::recording&&f.owns());
            for(unsigned n=pick(40);n;--n){
                const std::uint8_t a=std::uint8_t(random32());const std::uint16_t b=std::uint16_t(random32());const std::uint32_t c=random32();
                CHECK(front::defer<&callSmall>(a,b,c));expected.push_back({1,a,b,c});
            }
            f.take(front::EndCause::picture,0);
        }
        else{f.setPainting(false);f.take(front::EndCause::other,0);}
        CHECK(!front::recording&&!f.owns()&&party.load()==0);
        // Every call made, in order, with the values written.
        CHECK(made.size()==expected.size());
        for(std::size_t i=0;i<made.size();++i)
            CHECK(made[i].kind==expected[i].kind&&made[i].a==expected[i].a&&made[i].b==expected[i].b&&made[i].c==expected[i].c);
        made.clear();expected.clear();
    }
    CHECK(f.counters().damaged==0);
    if(threaded){f.stop();thread.join();}
    std::printf("protocol %s: %u runs (%u ended without waiting), %llu records, %llu byte records, %llu waits for room, ok\n",
        threaded?"threaded":"deferred",rounds,paused,
        static_cast<unsigned long long>(f.counters().records),static_cast<unsigned long long>(f.counters().byteRecords),
        static_cast<unsigned long long>(f.counters().fullWaits));
}

// ---- part 2: the same command sequence direct and through the front ----
// Each thread's stream (the game thread's own for the direct path, the
// second stream for the front thread), as gx::commandStream() is per thread.
thread_local CommandStream* stream{};
struct Shape {std::uint32_t bankSum,logSum,logWords,arraysSum;bool lost,grew;};
std::vector<Shape> shapes; // of the thread that made the calls
std::uint32_t sum(const void* data,std::size_t bytes){
    const auto* w=static_cast<const std::uint8_t*>(data);std::uint32_t h=0x811C9DC5u;
    for(std::size_t i=0;i<bytes;++i)h=(h^w[i])*16777619u;
    return h;
}
// The bindings' bytes carry padding left over from their assignments: only
// the meaningful fields of each slot (as native_packets.cpp bindingsSum).
std::uint32_t bindingsSum(const CommandProcessor::ArrayBindings& arrays){
    std::uint32_t h=0x811C9DC5u;
    for(unsigned slot=0;slot<16;++slot){
        const auto* b=arrays.bytes.data()+slot*32;
        for(unsigned i=0;i<32;++i)if(i<17||i>=24)h=(h^b[i])*16777619u;
    }
    return h;
}
// What the worker queue reads at a shape (gx_command_draw.cpp drawShapeNormal
// with the queue's push): the bank, the log since the last shape, the bindings.
void shape(){
    const auto& log=stream->bankStores();
    shapes.push_back({sum(&stream->registers(),sizeof(CommandRegisters)),sum(log.words,log.used*4),log.used,
                      bindingsSum(stream->arrayBindings()),log.lost,log.grewValid});
    stream->restartBankLog();
}
void bp(u8 reg,u32 value){CHECK(stream->writeBp(reg,value));}
void bpMasked(u8 reg,u32 mask,u32 value){CHECK(stream->writeBpMasked(reg,mask,value));}
void cp(u8 reg,u32 value){CHECK(stream->writeCp(reg,value));}
struct Words {std::uint32_t w[12];};
void xf(u16 address,Words values,u32 count){CHECK(stream->writeXf(address,{values.w,count}));}
void indexed(u8 code,u16 index,u16 packed){CHECK(stream->loadIndexed(code,index,packed));}
void callList(const void* list,u32 size){CHECK(stream->call({static_cast<const u8*>(list),size}));}
void bytes(const std::uint8_t* data,std::size_t count){CHECK(stream->write({data,count}));}
alignas(32) float matrixArray[64][12];
alignas(32) std::uint8_t lists[16][96];unsigned listSizes[16];
// One random operation, made directly (front==false) or written for the front.
void operation(bool front){
    using front::defer;
    switch(pick(9)){
    case 0:{u8 reg=u8(pick(256));if(reg==0x52||reg==0x65||reg==0xfe)reg=0x40;const u32 value=random32()&0xffffff;
        if(front)CHECK(defer<&bp>(reg,value));else bp(reg,value);break;}
    case 1:{u8 reg=u8(pick(256));if(reg==0x52||reg==0x65||reg==0xfe)reg=0xc0;const u32 mask=random32()&0xffffff,value=random32()&0xffffff;
        if(front)CHECK(defer<&bpMasked>(reg,mask,value));else bpMasked(reg,mask,value);break;}
    case 2:{const u8 regs[]{0x30,0x40,0x50,0x60,0x70,0x80,0x90,0x77,0xb0,0xb1};const u8 reg=regs[pick(10)];const u32 value=random32()&0x1fffff;
        if(front)CHECK(defer<&cp>(reg,value));else cp(reg,value);break;}
    case 3:{Words values;for(auto& v:values.w)v=random32();
        const u16 at=u16(pick(2)?pick(10)*12:0x400+pick(10)*9);const u32 count=at<0x400?12u:9u;
        if(front)CHECK(defer<&xf>(at,values,count));else xf(at,values,count);break;}
    case 4:{const u16 index=u16(pick(64)),packed=u16(0xb000|(pick(10)*12));
        if(front)CHECK(defer<&indexed>(u8(GX_LOAD_INDX_A),index,packed));else indexed(GX_LOAD_INDX_A,index,packed);break;}
    case 5:{const unsigned n=pick(16); // a display list (J3D's lists stay as they are until the painter ends)
        if(front)CHECK(defer<&callList>(static_cast<const void*>(lists[n]),u32(listSizes[n])));else callList(lists[n],listSizes[n]);break;}
    case 6:{ // GXCmd bytes: a register load written a value at a time
        std::uint8_t command[9];std::size_t size;
        if(pick(2)){command[0]=GX_LOAD_CP_REG;command[1]=u8(0x70+pick(8));const u32 v=random32();
            for(int i=0;i<4;++i)command[2+i]=u8(v>>(24-8*i));size=6;}
        else{command[0]=GX_LOAD_BP_REG;const u32 v=(u32(0x20+pick(0x20))<<24)|(random32()&0xffffff);
            for(int i=0;i<4;++i)command[1+i]=u8(v>>(24-8*i));size=5;}
        // The front path writes the bytes in the pieces GXCmd1u8/16/32 make
        // (opcode, register, value), without drawing more random numbers.
        if(front){
            const std::size_t pieces[3]={1,size==6?1u:0u,4};std::size_t at=0;
            for(std::size_t piece:pieces)if(piece){front::front().bytes(command+at,piece);at+=piece;}
        }
        else bytes(command,size);
        break;}
    default:if(front)CHECK(defer<&shape>());else shape();break;
    }
}
void prepare(CommandStream& s){
    // The two matrix arrays an indexed load reads (slots 12, 13).
    CHECK(s.bindArray(12,matrixArray,sizeof(matrixArray),48,true));
    CHECK(s.bindArray(13,matrixArray,sizeof(matrixArray),36,true));
}
void handOver(unsigned rounds){
    for(unsigned m=0;m<64;++m)for(unsigned i=0;i<12;++i)matrixArray[m][i]=float(m*12+i);
    for(unsigned n=0;n<16;++n){
        unsigned at=0;
        auto word=[&](std::uint32_t v){for(int s=24;s>=0;s-=8)lists[n][at++]=u8(v>>s);};
        for(unsigned k=0;k<6;++k){lists[n][at++]=GX_LOAD_BP_REG;word((std::uint32_t(0xc0+((n+k)&15))<<24)|(random32()&0xffffff));}
        lists[n][at++]=GX_LOAD_XF_REG;lists[n][at++]=0;lists[n][at++]=1;lists[n][at++]=0x10;lists[n][at++]=u8(0x0a+(n&3));word(random32());word(random32());
        while(at%32)lists[n][at++]=GX_NOP;
        listSizes[n]=at;
    }
    static CommandMemory memoryA,memoryB;
    alignas(8) static std::array<u8,64*1024> scratchA,scratchB;
    static std::array<std::uint32_t,4096> logA,logB;
    static CommandProcessor processorA(memoryA),processorB(memoryB);
    static CommandStream direct(processorA,scratchA),deferred(processorB,scratchB);
    for(auto* p:{&processorA,&processorB})p->setLiveArrayResolver(+[](std::uint64_t,u32){return true;});
    direct.attachBankLog(logA);deferred.attachBankLog(logB);
    prepare(direct);prepare(deferred);
    alignas(8) static std::uint8_t storage[front::Front::minimumStorage];
    auto& f=front::front();
    f.detachForTest();
    CHECK(f.start(storage,sizeof(storage),platform(true),false));
    front::Front::bytesSink=bytes;
    std::thread thread([&f]{stream=&deferred;f.run();});
    std::uint64_t compared=0;
    for(unsigned round=0;round<rounds;++round){
        const auto saved=seed;
        // Direct: the game thread itself.
        stream=&direct;shapes.clear();
        const unsigned count=1+pick(300);
        for(unsigned n=0;n<count;++n)operation(false);
        shape();
        const auto directShapes=shapes;
        // The same operations written for the front thread (same random
        // sequence: the seed is replayed).
        seed=saved;(void)pick(300);
        shapes.clear();
        f.begin();
        for(unsigned n=0;n<count;++n)operation(true);
        CHECK(front::defer<&shape>());
        f.take(front::EndCause::other,0);
        stream=&direct;
        CHECK(shapes.size()==directShapes.size());
        for(std::size_t i=0;i<shapes.size();++i){
            CHECK(shapes[i].bankSum==directShapes[i].bankSum);
            CHECK(shapes[i].logWords==directShapes[i].logWords&&shapes[i].logSum==directShapes[i].logSum);
            CHECK(shapes[i].lost==directShapes[i].lost&&shapes[i].grew==directShapes[i].grew);
            CHECK(shapes[i].arraysSum==directShapes[i].arraysSum);
            ++compared;
        }
        CHECK(firstBankDifference(processorA.registers(),processorB.registers())==bank_layout::words);
    }
    f.stop();thread.join();
    std::printf("hand-over: %u rounds, %llu shapes with the same bank, log and bindings direct and through the front thread, ok\n",
        rounds,static_cast<unsigned long long>(compared));
}

// ---- part 3: the game thread's copies of per-thread values ----
// One per-thread value stands for the fade, the caster slot, the levels and
// the owner label: each thread has its own (thread_local, as in gx_pica.cpp);
// a setter is written for the front thread and mirrored on the game thread;
// a shape carries the game thread's copy and the front thread compares it
// with its own; the started record gives the front thread the game thread's
// value, the ending record hands the front thread's back.
thread_local std::uint32_t drawValue{};
std::uint32_t exportedValue{};
std::atomic<std::uint64_t> shapesChecked{},wrongShapes{},takesChecked{},wrongTakes{};
void setValue(std::uint32_t v){drawValue=v;}
void shapeWith(std::uint32_t carried){++shapesChecked;if(carried!=drawValue)++wrongShapes;}
void applyValue(std::uint32_t v){drawValue=v;}
void exportValue(){exportedValue=drawValue;}
void startedValue(){CHECK(front::defer<&applyValue>(drawValue));}
void endingValue(){CHECK(front::defer<&exportValue>());}
void toGameValue(){toGame();++takesChecked;if(drawValue!=exportedValue)++wrongTakes;drawValue=exportedValue;}
void copies(bool threaded,unsigned rounds){
    alignas(8) static std::uint8_t storage[front::Front::minimumStorage];
    auto& f=front::front();
    f.detachForTest();
    auto p=platform(threaded);p.started=startedValue;p.ending=endingValue;p.toGame=toGameValue;
    CHECK(f.start(storage,sizeof(storage),p,!threaded));
    std::thread thread;
    if(threaded)thread=std::thread([&f]{f.run();});
    drawValue=0;
    for(unsigned round=0;round<rounds;++round){
        // Before the painter the game thread owns the front end: its own
        // setters change its own value (the started record carries it).
        for(unsigned n=pick(4);n;--n)drawValue=random32();
        f.setPainting(true);CHECK(f.tryBegin());
        for(unsigned n=pick(300);n;--n){
            if(pick(3)){const std::uint32_t v=random32();CHECK(front::defer<&setValue>(v));drawValue=v;} // FRONT_MIRROR
            else CHECK(front::defer<&shapeWith>(drawValue));                                     // duskNativeDrawShape
        }
        f.setPainting(false);
        if(pick(2)){
            f.pause();
            for(unsigned n=pick(20);n;--n){const std::uint32_t v=random32();CHECK(front::defer<&setValue>(v));drawValue=v;}
        }
        f.take(front::EndCause::picture,0);
    }
    if(threaded){f.stop();thread.join();}
    CHECK(wrongShapes.load()==0&&wrongTakes.load()==0);
    std::printf("copies %s: %u runs, %llu shapes with the front thread's value, %llu takes with the same value on both threads, ok\n",
        threaded?"threaded":"deferred",rounds,static_cast<unsigned long long>(shapesChecked.load()),
        static_cast<unsigned long long>(takesChecked.load()));
    shapesChecked=0;takesChecked=0;
}
}
int main(int argc,char** argv){
    const bool threadsOnly=argc>1&&!std::strcmp(argv[1],"threads");
    if(!threadsOnly)protocol(false,300);
    protocol(true,threadsOnly?120:300);
    handOver(threadsOnly?60:200);
    if(!threadsOnly)copies(false,200);
    copies(true,threadsOnly?100:200);
    std::printf("gx_front_test: pass\n");
    return 0;
}
