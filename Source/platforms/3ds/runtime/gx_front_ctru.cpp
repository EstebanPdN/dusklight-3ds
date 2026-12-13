#include "gx_front_runtime.hpp"
#include "gx_worker_runtime.hpp"
#include "gx_worker.hpp"
#include "gx_stream.hpp"
#include "gx_state.hpp"
#include "gx_target_extent.hpp"
#include "gx_compact_cache.hpp"
#include "gx_profile.hpp"
#include "gpu_canary.hpp"
#include "bootstrap.hpp"
#include "os_thread.hpp"
#include "perf_features.hpp"
#include "release.hpp"
#include "build_identity.hpp"
#include "dev_console.hpp"
#include <3ds.h>
#include <malloc.h>
#include <dolphin/os.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" void OSReport(const char*,...);
namespace dusk::native {
// game_startup.cpp: a forge.test run applies no learned strike (the run measures the build as built).
bool forgeTestRun();
// gx_worker_ctru.cpp: the thread that is the game side of the queue and the
// GPU (the game thread, or the front thread during a run), the game
// thread's record, and the session word of the GPU guard's record.
void setGxGameParty(OSThread* party);
OSThread* gxGameThread();
void gxSessionWords(bool front);
// gx_command_draw.cpp: shapes are queued now (the painter is open, the
// worker's queue takes them, no native packet capture); the levels of detail
// of the matrix group drawn next.
bool nativeFrontAllowed(bool idle);
void nativeLodState(const void*& group,unsigned& levels);
void setNativeLodState(const void* group,unsigned levels);
// gx_pica.cpp: the fade and the shadow caster of the shape drawn next.
unsigned gxDrawFade();void setGxDrawFade(unsigned fade);
unsigned gxShadowCasterSlot();void setGxShadowCasterSlot(unsigned slot);
namespace front {extern std::uintptr_t gameStackLow,gameStackHigh;}
// game_startup.cpp: this thread's array proofs take the painter's table.
void markPaintingThread();
namespace {
enum class FrontMode:std::uint8_t {off,thread,deferred};
FrontMode mode{};bool verify{},buttonToggles{},buttonPressed{};int core{3};
// gx-front.txt `b`: the STATS page's improvements button (dev_console.cpp,
// game thread) steps the second painter through three states instead, for
// same-frame pictures of each: 0 on; 1 its thread off, the game thread makes
// the calls under the same configuration (the retained 2D screens and the
// J2D material memo still left out: the thread alone is compared); 2 the
// second painter off (as without gx-front.txt).
unsigned buttonState{};
bool takeButton(){buttonPressed=true;return true;}
// paint-ab.txt "<improvement name>" (perf_features.hpp names): the same
// button turns that improvement alone off and on instead, and the worker
// queue's records are hashed per picture as in the verify mode above (the
// worker draws whatever it is given): the same-frame comparison of pictures
// and record hashes from one save state for one improvement (Build/alpha26
// ab.sh's method). Without the second painter as with it.
features::Mask abMask{};bool abPressed{};
// The same for an improvement of features::More (its own mask).
unsigned abMoreMask{};
bool takeAbButton(){abPressed=true;return true;}
void startImprovementAb(){
    char name[features::textBytes]{};
    if(auto* file=std::fopen("sdmc:/3ds/DuskLight/paint-ab.txt","rb")){
        (void)std::fread(name,1,sizeof(name)-1,file);std::fclose(file);
    }else return;
    for(char& c:name)if(c=='\r'||c=='\n'||c==' ')c=0;
    // Several names joined by '+' turn together ("records+binds").
    abMask=0;
    for(char* at=name;*at;){
        char* end=std::strchr(at,'+');
        if(end)*end=0;
        const auto mask=features::maskOf(at);
        const unsigned more=features::moreMaskOf(at);
        if(!mask&&!more){abMask=0;abMoreMask=0;break;}
        abMask|=mask;abMoreMask|=more;
        if(!end)break;
        at=end+1;
    }
    if(!abMask&&!abMoreMask){OSReport("Native improvement A/B: no improvement named '%s' (paint-ab.txt)\n",name);return;}
    features::manualReferenceTaker=&takeAbButton;
    wantGxWorker(true,true);
    gxworker::queue().hashRecords(true);
    OSReport("Native improvement A/B: the STATS button turns %s alone off and on; record hashes per picture (paint-ab.txt)\n",name);
}
// 12 (0x27), below the audio mixer (6, 0x20) on core 3 as the worker is on
// core 2: the mixer keeps its blocks on time, also while the game thread
// waits at a take. Phase A raised it to 5 for those waits (a run's end, a few
// milliseconds); a take now waits for up to a picture of calls (the
// picture's close, an overlap sync), and above the mixer it left NDSP dry:
// emulator, 3-9 underruns per zone, up to 135 ms of silence.
constexpr int frontPriority=12;
OSThread frontRecord;
bool threadRunning{};
Handle wakeEvent{},progressEvent{};
std::uint32_t gameFpscr{};
gx::CommandStream* gameStream{};
// A fatal error or GPU stop met on the front thread: it stops there for good
// and the game thread, the next time it waits for it, ends the program as for
// its own (the second-core worker's relay, gx_worker_ctru.cpp).
std::atomic<const char*> frontFatal{};
std::atomic<int> frontHang{}; // 1: GPU stop, restart advice; 2: GPU stop, send the folder
char frontFatalText[360];
bool (*workerFatalRelay)(const char*){};
bool (*workerHangRelay)(const char*,bool){};
bool relayFatal(const char* text){
    if(threadRunning&&OSGetCurrentThread()==&frontRecord){
        std::snprintf(frontFatalText,sizeof(frontFatalText),"%s [second painter]",text?text:"");
        frontFatal.store(frontFatalText,std::memory_order_release);
        svcSignalEvent(progressEvent);
        return true;
    }
    return workerFatalRelay&&workerFatalRelay(text);
}
bool relayHang(const char* text,bool restart){
    if(threadRunning&&OSGetCurrentThread()==&frontRecord){
        std::snprintf(frontFatalText,sizeof(frontFatalText),"%s",text?text:"");
        frontHang.store(restart?1:2,std::memory_order_release);
        svcSignalEvent(progressEvent);
        return true;
    }
    return workerHangRelay&&workerHangRelay(text,restart);
}
void relayed(){
    if(const int hang=frontHang.load(std::memory_order_acquire))restartAfterGpuHang(frontFatalText,hang==1);
    if(const char* text=frontFatal.load(std::memory_order_acquire))fatal(text);
}
std::atomic<std::uint64_t> gameWaitTicks{},frontIdleTicks{};
void wakeFront(){svcSignalEvent(wakeEvent);}
void waitForFront(unsigned microseconds){
    // At the front thread's own priority: the mixer's blocks still come
    // first on core 3 (frontPriority).
    const auto start=svcGetSystemTick();
    svcWaitSynchronization(progressEvent,s64(microseconds)*1000);
    gameWaitTicks.fetch_add(svcGetSystemTick()-start,std::memory_order_relaxed);
}
void frontProgress(){svcSignalEvent(progressEvent);}
void frontIdle(unsigned microseconds){
    const auto start=svcGetSystemTick();
    svcWaitSynchronization(wakeEvent,s64(microseconds)*1000);
    frontIdleTicks.fetch_add(svcGetSystemTick()-start,std::memory_order_relaxed);
}
std::uint64_t now(){return std::uint64_t(svcGetSystemTick())*1000000ull/SYSCLOCK_ARM11;}
void toFront(){if(mode==FrontMode::thread)setGxGameParty(&frontRecord);}
void toGame();
__attribute__((target("arm"))) std::uint32_t readFpscr(){std::uint32_t value;__asm__ volatile("vmrs %0, fpscr":"=r"(value));return value;}
__attribute__((target("arm"))) void writeFpscr(std::uint32_t value){__asm__ volatile("vmsr fpscr, %0"::"r"(value));}
// The per-thread GX state the calls read: the render target, the owner
// label, the fade, the shadow caster and the levels of detail of the shape
// drawn next, the static geometry hint. It goes with the front end: written
// for the front thread at begin() (started) and handed back at take()
// (ending, then toGame), so each thread works on the values the other left.
struct ThreadState {
    gx::TargetExtent extent{};gx::StaticGeometryHint hint{};const void* lodGroup{};
    unsigned lodLevels{},fade{},caster{};std::uint32_t owner{};
};
ThreadState captureState(){
    ThreadState t;t.extent=gx::currentTargetExtent;t.hint=gx::staticGeometryHint;nativeLodState(t.lodGroup,t.lodLevels);
    t.fade=gxDrawFade();t.caster=gxShadowCasterSlot();t.owner=gxPaintOwner;
    return t;
}
void applyState(ThreadState t){
    gx::currentTargetExtent=t.extent;gx::staticGeometryHint=t.hint;setNativeLodState(t.lodGroup,t.lodLevels);
    setGxDrawFade(t.fade);setGxShadowCasterSlot(t.caster);gxPaintOwner=std::uint16_t(t.owner);
}
ThreadState exported{}; // written by the front thread's last record of a take, read after the wait
void exportState(){exported=captureState();}
void importState(){applyState(exported);}
void toGame(){
    if(mode==FrontMode::thread)setGxGameParty(gxGameThread());
    // Verify mode: the game thread's own copies of the values it reads
    // while the front thread owns (FRONT_MIRROR, duskNativePaintOwner) are
    // the front thread's at the take. The render target and the static
    // geometry hint have none: the game thread reads them only after a take
    // (JFWDisplay::clearEfb, the area map, the star cull).
    if(front::verifying()){
        const auto game=captureState();
        front::noteAnswer(game.fade==exported.fade&&game.caster==exported.caster&&game.lodGroup==exported.lodGroup&&
                          game.lodLevels==exported.lodLevels&&game.owner==exported.owner,"the game thread's copies at a take");
    }
    importState();
}
// The front thread's stream pointer, set by its first record ever: the stream
// is idle then (allowedNow asks for that before the first run).
bool streamBound{};
void bindStream(){
    if(!gx::commandStream()&&!gx::setCommandStream(gameStream))fatal("Second painter: the game thread's command stream was not idle");
}
bool allowedNow(){
    return mode!=FrontMode::off&&buttonState==0&&features::on(features::Id::secondPainter)&&nativeFrontAllowed(!streamBound);
}
void startedRun(){
    if(!streamBound){streamBound=true;(void)front::defer<&bindStream>();}
    (void)front::defer<&applyState>(captureState());
}
void endingRun(){(void)front::defer<&exportState>();}
// GXCmd bytes of a run (gx_command_api.cpp write()), into the same stream.
void writeFrontBytes(const std::uint8_t* data,std::size_t count){
    auto* s=gx::commandStream();
    if(!s||!s->write({data,count}))fatal("Second painter: the command stream refused GXCmd bytes");
}
void* runFrontThread(void*){
    front::onFrontThread=true;
    // The game thread's rounding mode, flush-to-zero and default-NaN bits:
    // the calls compute the same floats on either thread.
    writeFpscr((readFpscr()&0xf80000ffu)|(gameFpscr&~0xf80000ffu));
    markPaintingThread();
    OSReport("Native second painter: running on core %d (svcGetProcessorID %ld), FPSCR %08lx (game thread %08lx)\n",core,
        static_cast<long>(svcGetProcessorID()),static_cast<unsigned long>(readFpscr()),static_cast<unsigned long>(gameFpscr));
    front::front().run();
    return nullptr;
}
// SD switch and what this build learned (as chooseGxWorker in game_startup.cpp).
constexpr unsigned strikesOff=2;
struct Choice {FrontMode mode{FrontMode::thread};bool verify{},button{};unsigned state{};int core{3};const char* why{"default"};};
Choice choose(){
    constexpr char switchPath[]="sdmc:/3ds/DuskLight/gx-front.txt",learnedPath[]="sdmc:/3ds/DuskLight/gx-front-learned.txt";
    char text[8]{},learned[200]{};
    if(auto* file=std::fopen(switchPath,"rb")){(void)std::fread(text,1,sizeof(text)-1,file);std::fclose(file);}
    if(auto* file=std::fopen(learnedPath,"rb")){(void)std::fread(learned,1,sizeof(learned)-1,file);std::fclose(file);}
    char label[40]{};unsigned strikes=0;
    const bool thisBuild=std::sscanf(learned,"strikes=%u build=%39[^;\n]",&strikes,label)==2&&!std::strcmp(label,dusk::native::build_identity::buildCode());
    if(!thisBuild){if(learned[0])std::remove(learnedPath);learned[0]=0;strikes=0;}
    // A start that had the front thread and ended on a fatal error, a CPU
    // exception or a GPU stop counts against it (its session record carries
    // the word "front"); one that ended after its thread had stopped does
    // not (stopGxFront clears the word). Two such starts leave it off.
    if(strikes<strikesOff&&gpuCanaryPreviousSessionWord("front")){
        const auto end=gpuCanaryPreviousEnd();
        const char* how=end==GpuPreviousEnd::fatal?"a fatal error or CPU exception":end==GpuPreviousEnd::gpuStop?"a GPU stop":nullptr;
        if(how){
            ++strikes;
            std::snprintf(learned,sizeof(learned),"strikes=%u build=%s; the start before had the second painter running and ended on %s "
                "(see gpu-hangs.txt and log-1.txt); %u such starts turn it off\n",strikes,dusk::native::build_identity::buildCode(),how,strikesOff);
            if(auto* file=std::fopen(learnedPath,"wb")){std::fputs(learned,file);std::fclose(file);}
        }
    }
    Choice choice;
    const bool forced=text[0]=='w'||text[0]=='2'||text[0]=='d';
    // Without the file the improvement's choice decides (perf_features.hpp
    // `chosen`, or features.txt, read before this): left out (perf_features.hpp:
    // the emulator's pictures gain only where the front thread has slack).
    // The file's w, 2 and d choose it for the session.
    auto& chosen=features::chosen[unsigned(features::Id::secondPainter)];
    if(text[0]=='0'){choice.mode=FrontMode::off;choice.why="gx-front.txt 0";return choice;}
    if(forced)chosen=true;
    else if(!chosen){choice.mode=FrontMode::off;choice.why="not chosen (perf_features.hpp, features.txt paint2)";return choice;}
    if(strikes>=strikesOff&&!forced&&!forgeTestRun()){choice.mode=FrontMode::off;choice.why="learned (gx-front-learned.txt)";return choice;}
    if(text[0]=='d'){choice.mode=FrontMode::deferred;choice.why="gx-front.txt d";}
    else if(text[0]=='2'){choice.core=2;choice.why="gx-front.txt 2";}
    else if(forced)choice.why="gx-front.txt w";
    choice.verify=forced&&text[1]=='v';
    // `b` after `v`: the STATS page's improvements button turns the second
    // painter alone off and on (every other improvement stays as chosen), for
    // the same-frame comparison of pictures and record hashes from one save
    // state (Build/alpha25 ab.sh's method).
    choice.button=choice.verify&&text[2]=='b';
    // A digit after `b`: the button's state at the start (1: the thread off
    // under the same configuration, 2: off), for a whole automatic test run
    // in that state to compare with one run with the thread on.
    if(choice.button&&text[3]>='0'&&text[3]<='2')choice.state=unsigned(text[3]-'0');
    return choice;
}
}
bool startGxFront(void* stream){
    startImprovementAb();
    const auto choice=choose();
    if(choice.mode==FrontMode::off){OSReport("Native second painter: off (%s)\n",choice.why);return false;}
    auto& queue=gxworker::queue();
    // A run hands the front end to a thread that queues shapes for the
    // worker: without the worker's thread there is nothing to gain.
    if(queue.mode()!=gxworker::Mode::threaded||!gxWorkerDrawing()){
        OSReport("Native second painter: off (the second-core worker is not drawing)\n");return false;
    }
    // 768 KiB of records: the front thread may be a whole painter behind
    // the game thread (the village's painter writes about 300 KiB), so the
    // game thread rarely waits for room.
    constexpr std::size_t bytes=768*1024;
    void* storage=memalign(32,bytes);
    if(!storage){OSReport("Native second painter: off (no memory for its records)\n");return false;}
    gameStream=static_cast<gx::CommandStream*>(stream);
    gameFpscr=readFpscr();
    if(auto* file=std::fopen("sdmc:/3ds/DuskLight/gx-front-test.txt","rb")){
        unsigned long at=0;
        if(std::fscanf(file,"fatal=%lu",&at)==1&&at){
            front::testFatalAt=at;
            OSReport("Native second painter test: a fatal error on the front thread's shape %lu (gx-front-test.txt)\n",at);
        }
        std::fclose(file);
    }
    front::Platform platform{};
    platform.toFront=toFront;platform.toGame=toGame;platform.now=now;platform.relayed=relayed;
    platform.allowed=allowedNow;platform.started=startedRun;platform.ending=endingRun;
    if(choice.mode==FrontMode::thread){
        if(R_FAILED(svcCreateEvent(&wakeEvent,RESET_ONESHOT))||R_FAILED(svcCreateEvent(&progressEvent,RESET_ONESHOT))){
            OSReport("Native second painter: off (no kernel events)\n");std::free(storage);return false;
        }
        platform.wakeFront=wakeFront;platform.waitForFront=waitForFront;platform.frontIdle=frontIdle;platform.frontProgress=frontProgress;
    }
    front::Front::bytesSink=writeFrontBytes;
    if(!front::front().start(storage,bytes,platform,choice.mode==FrontMode::deferred)){
        OSReport("Native second painter: off (the ring did not start)\n");std::free(storage);return false;
    }
    mode=choice.mode;verify=choice.verify;core=choice.core;front::verifyOn=verify;buttonToggles=choice.button;buttonState=choice.state;
    // This is the thread that paints: its wrapped GX calls are written, and
    // a pointer into its stack is never kept (gx_front_wrap.cpp). The bounds
    // are its record's, or 256 KiB (the main thread's stack) on both sides of
    // where it is now (a pointer beyond the stack in that window is only
    // made at once too).
    front::gameSide=true;
    {
        const auto* self=OSGetCurrentThread();
        const auto high=reinterpret_cast<std::uintptr_t>(self?self->stackBase:nullptr),low=reinterpret_cast<std::uintptr_t>(self?self->stackEnd:nullptr);
        const auto here=reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
        if(high&&low&&low<here&&here<high){front::gameStackLow=low;front::gameStackHigh=high;}
        else{front::gameStackLow=here-256*1024;front::gameStackHigh=here+256*1024;}
        OSReport("Native second painter: the game thread's stack %08lx-%08lx\n",static_cast<unsigned long>(front::gameStackLow),
            static_cast<unsigned long>(front::gameStackHigh));
    }
    if(buttonToggles)features::manualReferenceTaker=&takeButton;
    // Verify: the worker draws whatever it is given, with no rest or trial
    // (those follow timing, and the record hashes must not).
    if(verify)wantGxWorker(true,true);
    // Verify: what the worker receives, hashed per picture (gxFrontPictureEnd).
    queue.hashRecords(verify);
    if(mode==FrontMode::thread){
        if(!createThreadOnCore(&frontRecord,runFrontThread,nullptr,nullptr,64*1024,frontPriority,0,core)){
            // No thread: no run ever starts (duskFrontPacket asks gxFrontRunning).
            OSReport("Native second painter: off (no thread on core %d)\n",core);
            mode=FrontMode::off;return false;
        }
        threadRunning=true;OSResumeThread(&frontRecord);
        workerFatalRelay=fatalRelayHook;workerHangRelay=gpuHangRelayHook;
        fatalRelayHook=relayFatal;gpuHangRelayHook=relayHang;
        // Every session record of this start says the front thread ran: a
        // fatal end or a GPU stop then counts against it at the next start.
        gxSessionWords(true);
    }
    OSReport("Native second painter: %s%s (SD switch gx-front.txt: 0 off, w core 3, 2 core 2, d same thread, v verify; %s), %lu KiB of records\n",
        mode==FrontMode::thread?(core==3?"thread on core 3":"thread on core 2"):"deferred on the game thread",verify?", verify":"",choice.why,
        static_cast<unsigned long>(bytes/1024));
    if(buttonToggles)OSReport("Native second painter: starts %s (gx-front.txt b%u; the STATS button steps it)\n",
        buttonState==0?"on":buttonState==1?"with its thread off, same configuration":"off",buttonState);
    return true;
}
void stopGxFront(){
    auto& f=front::front();
    if(!f.started())return;
    front::endRun(front::EndCause::other);
    if(!threadRunning)return;
    f.stop();
    const auto deadline=svcGetSystemTick()+2*SYSCLOCK_ARM11;
    while(!OSIsThreadTerminated(&frontRecord)&&svcGetSystemTick()<deadline)svcSleepThread(1000000);
    if(OSIsThreadTerminated(&frontRecord)){
        OSJoinThread(&frontRecord,nullptr);
        // Whatever ends this start from here on is not the front thread's doing.
        gxSessionWords(false);
    }else OSReport("Native second painter: the thread did not end within 2 s\n");
    threadRunning=false;
}
bool gxFrontRunning(){return mode!=FrontMode::off;}
const char* gxFrontMode(){return mode==FrontMode::thread?(core==3?"w3":"w2"):mode==FrontMode::deferred?"d":"off";}
void gxFrontPictureEnd(){
    if(abMask||abMoreMask){
        // Names of features::More are printed by hand: maskText knows the 32.
        const auto abText=[]{
            static char line[96];
            std::size_t at=0;line[0]=0;
            if(abMask)at+=std::size_t(std::snprintf(line,sizeof(line),"%s",features::maskText(abMask)));
            for(unsigned n=0;n<unsigned(features::More::count)&&at<sizeof(line)-1;++n)if(abMoreMask>>n&1u)
                at+=std::size_t(std::snprintf(line+at,sizeof(line)-at,"%s%s",at?"+":"",features::moreNames[n]));
            return line;
        };
        const auto abOff=[]{return abMask?(features::without&abMask)!=0:(features::moreWithout&abMoreMask)!=0;};
        if(!verify){
            // The picture just made, under the state it was made with;
            // counted in game memory: a save state's pictures carry the same
            // numbers.
            static unsigned abPictures;
            const auto taken=gxworker::queue().takePictureHash();
            OSReport("Native improvement A/B: picture %u hash %08lx records %lu (%s %s)\n",++abPictures,static_cast<unsigned long>(taken.hash),
                static_cast<unsigned long>(taken.records),abText(),abOff()?"off":"on");
        }
        if(abPressed){
            // Between two pictures, game thread, as the improvements switch.
            abPressed=false;features::setWithout(features::without^abMask);features::setMoreWithout(features::moreWithout^abMoreMask);
            OSReport("Native improvement A/B: %s %s from the next picture (STATS button, paint-ab.txt)\n",abText(),abOff()?"off":"on");
        }
    }
    if(!verify)return;
    // What the worker queue received in the picture (gx_worker.cpp hashes
    // every record it takes in verify mode): the line the same-frame A/B
    // compares with the second painter on and off.
    const auto taken=gxworker::queue().takePictureHash();
    static unsigned pictures;
    // gx-front-dump.txt: the picture (counted as these lines) whose records
    // go word by word to queue-dump-<button state>.bin (gx_worker.hpp
    // dumpRecords), for the same-frame comparison of two states.
    // "N M": M pictures from N, one file each (queue-dump-<state>-<picture>.bin).
    static unsigned dumpCount=1;
    static const unsigned dumpAt=[]{
        unsigned at=0,count=1;
        if(auto* file=std::fopen("sdmc:/3ds/DuskLight/gx-front-dump.txt","rb")){
            if(std::fscanf(file,"%u %u",&at,&count)<1)at=0;
            std::fclose(file);
        }
        dumpCount=count?count:1;
        return at;
    }();
    static std::FILE* dump{};
    if(dump){gxworker::queue().dumpRecords(nullptr);std::fclose(dump);dump=nullptr;}
    if(dumpAt&&pictures+2>=dumpAt&&pictures+2<dumpAt+dumpCount){
        char path[80];std::snprintf(path,sizeof(path),"sdmc:/3ds/DuskLight/queue-dump-%u-%u.bin",buttonState,pictures+1);
        if((dump=std::fopen(path,"wb")))gxworker::queue().dumpRecords(dump);
    }
    // The picture's number (counted in game memory: a save state's pictures
    // carry the same numbers) and the button's state it was made in.
    OSReport("Native second painter verify: picture %u hash %08lx records %lu (state %u)\n",++pictures,static_cast<unsigned long>(taken.hash),
        static_cast<unsigned long>(taken.records),buttonState);
    if(buttonPressed){
        // Between two pictures, game thread: the button's press (taken from
        // the improvements switch, which stays as it was) switches the second
        // painter from the next picture.
        buttonPressed=false;
        buttonState=(buttonState+1)%3;
        OSReport("Native second painter: %s (STATS button, gx-front.txt b)\n",
            buttonState==0?"on":buttonState==1?"thread off, same configuration":"off");
    }

}
void reportGxFront(bool always){
    if(mode==FrontMode::off)return;
    static unsigned pictures;static std::uint64_t reportTick;
    static front::Counters last{};static std::uint64_t lastWait,lastIdle;
    if(!always&&++pictures<300)return;
    const auto& c=front::front().counters();
    const double n=pictures?double(pictures):1.0;
    const auto per=[&](std::uint64_t value,std::uint64_t before){return double(value-before)/n;};
    const auto nowTick=svcGetSystemTick();
    const auto idle=frontIdleTicks.load(std::memory_order_relaxed),wait=gameWaitTicks.load(std::memory_order_relaxed);
    const double busy=mode==FrontMode::thread&&reportTick&&nowTick>reportTick?100.0-100.0*double(idle-lastIdle)/double(nowTick-reportTick):0.0;
    char ends[160];int used=0;
    for(unsigned i=0;i<unsigned(front::EndCause::count);++i)if(c.endsBy[i]!=last.endsBy[i])
        used+=std::snprintf(ends+used,sizeof(ends)-std::size_t(used)," %s %.1f",front::endCauseNames[i],per(c.endsBy[i],last.endsBy[i]));
    if(!used)std::snprintf(ends,sizeof(ends)," -");
    // Per picture (two lines: OSReport keeps 255 characters): runs, records
    // and words written, GXCmd bytes, the game thread's time walking runs
    // (the most a front thread can overlap) and waiting at their ends and for
    // room; the front thread's time making calls, how busy it was, how late
    // it joined a run; runs ended by cause.
    const double starts=double(c.startLatencies-last.startLatencies);
    OSReport("Native second painter (%s), last %u pictures, per picture: runs %.1f, records %.0f (%.0f words, %.0f GXCmd bytes); "
        "game walked runs %.3f ms, waited %.3f ms at their ends (%.1f sleeps), %.3f ms for room\n",
        gxFrontMode(),pictures,per(c.runs,last.runs),per(c.records+c.byteRecords,last.records+last.byteRecords),per(c.words,last.words),
        per(c.bytes,last.bytes),per(c.walkMicros,last.walkMicros)/1000.0,per(c.endWaitMicros,last.endWaitMicros)/1000.0,
        per(c.endSleeps,last.endSleeps),per(c.fullWaitMicros,last.fullWaitMicros)/1000.0);
    OSReport("Native second painter (%s) front: made calls %.3f ms a picture, busy %.0f %%, joined a run after %.0f us; runs ended by%s\n",
        gxFrontMode(),per(c.busyMicros,last.busyMicros)/1000.0,busy,starts>0?double(c.startLatencyMicros-last.startLatencyMicros)/starts:0.0,ends);
    // The takes by site over these pictures, the costliest first: address
    // (the caller of the entry point), cause, takes and ms a picture, the
    // longest take in ms. The next step is at the top of this list.
    {
        struct Row {std::uintptr_t address;std::uint8_t cause;double takes,ms,longest;};
        Row rows[front::siteCount];unsigned count=0;
        for(const auto& entry:c.sites){
            if(!entry.address)continue;
            std::uint32_t takes=entry.takes,micros=entry.micros;
            for(const auto& before:last.sites)if(before.address==entry.address&&before.cause==entry.cause){takes-=before.takes;micros-=before.micros;break;}
            if(!takes)continue;
            rows[count++]={entry.address,entry.cause,double(takes)/n,double(micros)/1000.0/n,entry.longest/1000.0};
        }
        for(unsigned i=1;i<count;++i)for(unsigned j=i;j>0&&rows[j].ms>rows[j-1].ms;--j){const Row t=rows[j];rows[j]=rows[j-1];rows[j-1]=t;}
        for(unsigned first=0;first<count&&first<12;first+=4){
            char text[220];int used=0;
            for(unsigned i=first;i<count&&i<first+4&&used>=0&&std::size_t(used)<sizeof(text);++i)
                used+=std::snprintf(text+used,sizeof(text)-std::size_t(used)," %08lx:%s/%.1f/%.3f/%.1f",static_cast<unsigned long>(rows[i].address),
                    front::endCauseNames[rows[i].cause],rows[i].takes,rows[i].ms,rows[i].longest);
            OSReport("Native second painter takes (site:cause/a picture/ms a picture/longest ms):%s\n",text);
        }
        OSReport("Native second painter: longest take %.3f ms, sites lost %llu\n",c.longestTakeMicros/1000.0,static_cast<unsigned long long>(c.sitesLost));
        front::front().resetLongest();
    }
    const auto& v=front::verifyCounts;
    const auto violations=v.violations.load(std::memory_order_relaxed),stale=v.stalePointees.load(std::memory_order_relaxed),
        fallbacks=v.runFallbacks.load(std::memory_order_relaxed),answers=v.answers.load(std::memory_order_relaxed),
        wrong=v.wrongAnswers.load(std::memory_order_relaxed);
    const char* first=v.firstViolation.load(std::memory_order_relaxed);
    if(verify||c.damaged||violations||fallbacks||wrong)
        OSReport("Native second painter verify (all so far): front-end entries while the front thread owned it %llu%s%s, list bytes changed before the call %llu, "
            "shapes declined %llu, damaged records %llu, answers %llu (wrong %llu)\n",static_cast<unsigned long long>(violations),first?", first: ":"",
            first?first:"",static_cast<unsigned long long>(stale),static_cast<unsigned long long>(fallbacks),static_cast<unsigned long long>(c.damaged),
            static_cast<unsigned long long>(answers),static_cast<unsigned long long>(wrong));
    (void)wait;last=c;lastIdle=idle;lastWait=wait;reportTick=nowTick;pictures=0;
}
void describeGxFront(char* text,std::size_t size){
    const auto& c=front::front().counters();const auto& v=front::verifyCounts;
    const auto violations=v.violations.load(std::memory_order_relaxed),stalePointees=v.stalePointees.load(std::memory_order_relaxed),
        runFallbacks=v.runFallbacks.load(std::memory_order_relaxed);
    std::snprintf(text,size,"paint2:%s runs:%llu records:%llu walk_ms:%.1f end_wait_ms:%.1f room_wait_ms:%.1f front_ms:%.1f violations:%llu stale:%llu fallbacks:%llu damaged:%llu",
        gxFrontMode(),static_cast<unsigned long long>(c.runs),static_cast<unsigned long long>(c.records+c.byteRecords),c.walkMicros/1000.0,c.endWaitMicros/1000.0,
        c.fullWaitMicros/1000.0,c.busyMicros/1000.0,static_cast<unsigned long long>(violations),static_cast<unsigned long long>(stalePointees),
        static_cast<unsigned long long>(runFallbacks),static_cast<unsigned long long>(c.damaged));
}
}
// The painter begins (f_pc_manager.cpp, before cAPIGph_Painter): from its
// first GX call the front thread owns the front end (gx_front_wrap.cpp).
extern "C" void duskFrontPainterBegin(void){
    using namespace dusk::native;
    if(mode==FrontMode::off||buttonState==2)return;
    // The front thread never sweeps the texture object table (gx_state.cpp):
    // the painter starts with room for its new objects.
    unsigned used=0,capacity=0;gx::textureObjectUsage(used,capacity);
    if(used+512>capacity)(void)gx::reclaimTextureObjects();
    front::front().setPainting(true);
}
// J2DMaterial.cpp: while this is true the J2D material memo is left out.
extern "C" bool duskFrontWriting(void){
    using namespace dusk::native;
    return front::gameSide&&(front::front().painting()||front::front().owns());
}
