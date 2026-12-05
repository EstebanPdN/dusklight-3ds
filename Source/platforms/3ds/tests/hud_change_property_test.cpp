// Property test (protocol item P17 b): the HUD tape with record-on-change
// (hudchange, runtime/hud_change.hpp) gives the picture of a HUD drawn in
// every picture.
//
// A random HUD reads cells of a game world, chosen by its input words and by
// the bytes it reads (a pane reads a second cell named by its first), draws
// a picture (a hash of everything it read) and may animate (writes a cell it
// read) or read a cell without listing it (an uncovered draw). Between
// pictures the game changes random bytes, words, objects and GX modes, in
// idle, light and heavy stretches, and the switch is turned off at times.
// The reference draws in every picture on its own copy of the world. The
// subject runs the real hudchange::Core and the tape's replay rule
// (hudchange::replayTape, as queuedBegin and beginSynced use it), with a tape
// that is started invalid by every recording (startRecording), refused at
// random (finishRecording), dropped at random (pinHudTapeImages) and, in the
// queued mode, seen by the game side one picture late (publishedValid).
//
// Checked in every picture:
//  - a keyed replay gives the reference's picture (and is the recorded one);
//  - a drawn picture equals the reference's, and the worlds stay equal (a
//    skipped draw changed nothing): only a periodic-tape replay, the
//    fallback that is inexact by design, may differ (the worlds are then
//    resynchronised and the replay counted);
//  - no keyed replay follows an incomplete collection (uncovered, overflow);
//  - no more than refresh-1 keyed replays follow a key;
//  - verify mode: every recording made instead of a replay draws the key's
//    recorded picture;
//  - liveness: in a pure, idle stretch with nothing refused or dropped, every
//    picture after the third replays except the refresh recordings;
//  - P38, queued mode: the drawing side also drops its tape after the frame
//    begin, before the game thread decides (the game side still sees it
//    published) and after it queued a replay, before the job runs. A replay
//    of a dropped tape leaves that picture without a HUD. The game thread
//    queues a replay only on the frame begin's promise
//    (hudchange::queuedReplayPromised), which a drop before the decision
//    withdraws; after the decision the texture cache gives up other storage
//    first, except when it has nothing else (a broken promise, counted). So
//    every picture without a HUD is a broken promise. Negative control: the
//    same runs with the Alpha 25 rule (the published tape alone) must leave
//    pictures without a HUD.
#include "../runtime/hud_change.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

namespace {
using namespace dusk::native;
using namespace dusk::native::hudchange;

struct Random {
    std::uint64_t s;
    explicit Random(std::uint64_t seed):s(seed*0x9e3779b97f4a7c15ull+1){if(!s)s=1;}
    std::uint64_t next(){s^=s<<13;s^=s>>7;s^=s<<17;return s;}
    unsigned below(unsigned n){return unsigned(next()%n);}
    bool chance(unsigned percent){return below(100)<percent;}
};

unsigned failures=0;bool trace=false;
void fail(const char* what,std::uint64_t seed,unsigned step,long long a,long long b){
    if(++failures<=20)std::printf("COUNTEREXAMPLE %s seed=%llu step=%u values=%lld %lld\n",what,
                                  static_cast<unsigned long long>(seed),step,a,b);
}

constexpr unsigned cellBytes=32,cells=64,wordCount=8,objectBytes=48;
struct World {
    alignas(16) std::uint8_t cell[cells][cellBytes];
    alignas(16) std::uint8_t object[objectBytes];
    std::uint32_t words[wordCount];
    std::uint64_t ambient;
};
struct Pane {unsigned cell;bool animated,uncovered,follows;};
struct Hud {std::vector<Pane> panes;};

std::uint64_t fnv(std::uint64_t h,const void* data,std::size_t bytes){
    const auto* b=static_cast<const std::uint8_t*>(data);
    for(std::size_t i=0;i<bytes;++i){h^=b[i];h*=0x100000001b3ull;}
    return h;
}
// The pass: what it draws (a hash of what it read) and what it changes. With
// a Core, every cell it reads is listed, except the uncovered panes' cells.
std::uint64_t draw(const Hud& hud,World& w,Core* core){
    std::uint64_t h=0xcbf29ce484222325ull;
    h=fnv(h,w.words,sizeof(w.words));h=fnv(h,w.object,sizeof(w.object));h=fnv(h,&w.ambient,sizeof(w.ambient));
    for(unsigned j=0;j<hud.panes.size();++j){
        if(!((w.words[0]>>(j&31))&1u))continue; // hidden by the 2D list
        const Pane& p=hud.panes[j];
        std::uint8_t* c=w.cell[p.cell];
        if(p.uncovered){if(core)core->markUncovered();}
        else if(core)core->collect(c,cellBytes);
        h=fnv(h,&j,sizeof(j));h=fnv(h,c,cellBytes);
        // A pane that follows a pointer in its cell (a screen naming its panes).
        if(p.follows&&(c[0]&1u)){
            std::uint8_t* d=w.cell[c[1]%cells];
            if(core&&!p.uncovered)core->collect(d+8,16);
            h=fnv(h,d+8,16);
        }
        // An animation: a frame that advances in every drawn picture.
        if(p.animated&&(c[2]&0x80u))++c[3];
        // An idempotent write: the same bytes again (a pure draw).
        c[4]=c[5];
    }
    return h;
}

enum Stretch {idle,light,heavy};
void update(Random& r,World& w,Stretch s,const Hud& hud){
    const unsigned changes=s==idle?0:s==light?(r.chance(15)?1:0):1+r.below(4);
    for(unsigned n=0;n<changes;++n){
        const unsigned what=r.below(10);
        if(what<6){
            // Often a cell the HUD reads.
            const unsigned c=r.chance(70)&&!hud.panes.empty()?hud.panes[r.below(unsigned(hud.panes.size()))].cell:r.below(cells);
            w.cell[c][r.below(cellBytes)]=std::uint8_t(r.next());
        }else if(what<8)w.words[r.below(wordCount)]^=1u<<r.below(32);
        else if(what<9)w.object[r.below(objectBytes)]=std::uint8_t(r.next());
        else w.ambient^=1ull<<r.below(64);
    }
}

struct Tape {bool valid{};std::uint32_t picture{};std::uint64_t output{};};

struct RunTotals {std::uint64_t pictures,replays,keyed,periodicReplays,recordings,idlePictures,idleRecordings,
                  withoutHud,broken,withdrawn,unpromised,lateDrops;};

// oldRule: the queued replay decided on the published tape alone (before P38).
void run(std::uint64_t seed,RunTotals& totals,bool oldRule=false){
    Random r(seed);
    Hud hud;
    const unsigned paneCount=1+r.below(24);
    const bool anyAnimated=r.chance(40),anyUncovered=r.chance(20),drops=r.chance(30),refusals=r.chance(30),
               failedStarts=r.chance(15),offStretches=r.chance(25);
    // P38: drops after the frame begin (queued mode), tapes with more images than their list holds (no promise).
    const bool queuedDrops=r.chance(40),unlisted=r.chance(15);
    for(unsigned j=0;j<paneCount;++j)
        hud.panes.push_back({r.below(cells),anyAnimated&&r.chance(25),anyUncovered&&r.chance(15),r.chance(40)});
    const unsigned capacity=r.chance(20)?2+r.below(10):512;
    const unsigned refresh=r.chance(20)?0:2+r.below(200);
    const bool verify=r.chance(15),queued=r.chance(50);
    const unsigned perRecording=2+r.below(7);
    // Pure and clean: the liveness check applies.
    if(trace)std::printf("panes=%u animated=%d uncovered=%d drops=%d refusals=%d failedStarts=%d off=%d capacity=%u refresh=%u verify=%d queued=%d perRecording=%u\n",
        paneCount,anyAnimated,anyUncovered,drops,refusals,failedStarts,offStretches,capacity,refresh,verify,queued,perRecording);
    const bool ideal=!anyAnimated&&!anyUncovered&&!drops&&!refusals&&!failedStarts&&!offStretches&&capacity>=512&&!verify&&
                     !queuedDrops&&!unlisted;

    World sut{},ref{};
    for(auto& c:sut.cell)for(auto& b:c)b=std::uint8_t(r.next());
    for(auto& b:sut.object)b=std::uint8_t(r.next());
    for(auto& w:sut.words)w=std::uint32_t(r.next());
    sut.words[0]|=1u; // at least one pane shown
    sut.ambient=r.next();
    ref=sut;

    std::vector<HudChangeRegion> first(capacity),second(capacity);
    Core core;core.attach(first.data(),second.data(),capacity);
    const HudChangeRegion object{sut.object,objectBytes};
    Tape tape;Tape published;                 // drawing side, game side's view
    std::map<std::uint32_t,std::uint64_t> recorded; // picture -> recorded output
    bool lastComplete=true;unsigned replayRun=0;
    Stretch stretch=idle;unsigned stretchLeft=0,stretchAge=0;bool switchOn=true;unsigned switchLeft=0;

    const unsigned pictures=300+r.below(500);
    for(unsigned step=0;step<pictures;++step){
        const std::uint32_t picture=step+1;
        if(!stretchLeft){stretch=Stretch(r.below(3));stretchLeft=5+r.below(60);stretchAge=0;}
        --stretchLeft;++stretchAge;
        if(offStretches){if(!switchLeft){switchOn=!switchOn||r.chance(70);switchLeft=3+r.below(40);}--switchLeft;}
        update(r,sut,stretch,hud);
        std::memcpy(&ref.words,&sut.words,sizeof(sut.words));
        // The same update on the reference (same bytes: the worlds are equal
        // before it unless a periodic replay left them apart, resynchronised below).
        std::memcpy(ref.cell,sut.cell,sizeof(sut.cell));std::memcpy(ref.object,sut.object,sizeof(sut.object));ref.ambient=sut.ambient;
        // A drop at the frame begin (pinHudTapeImages).
        if(drops&&r.chance(4)){tape.valid=false;published.valid=false;}
        // P38: the promise made there (worker idle: the drawing side's tape as it is).
        enum {none,made,taken,withdrawn} promise=tape.valid&&!(unlisted&&r.chance(30))?made:none;
        const std::uint32_t promisedPicture=tape.picture;
        // A drop on the drawing side before the game thread decides (a storage
        // given up): the game side still sees the tape published.
        if(queued&&queuedDrops&&r.chance(5)&&tape.valid){tape.valid=false;if(promise==made){promise=withdrawn;++totals.withdrawn;}}
        // The reference: drawn in every picture.
        const std::uint64_t want=draw(hud,ref,nullptr);

        int tapeKind=0;std::uint32_t keyed=0;Cause cause=Cause::periodic;
        if(switchOn){
            // The objects are part of the inputs (hashed in every picture).
            const Inputs in{sut.words,wordCount,&object,1,sut.ambient};
            const Decision d=core.begin(in,refresh,verify);
            tapeKind=d.tape;keyed=d.keyPicture;cause=d.cause;
        }else core.forget();
        const Tape& seen=queued?published:tape;
        bool replay=replayTape(tapeKind,seen.valid,seen.picture,keyed,picture,perRecording);
        if(replay&&queued&&!oldRule){
            if(queuedReplayPromised(promise==made,promisedPicture,seen.picture,true))promise=taken;
            else{replay=false;++totals.unpromised;}
        }
        // A drop after the decision, before the replay job runs: with a taken
        // promise the texture cache gives up another storage, unless it has
        // nothing else (exhausted: a broken promise).
        bool broken=false;
        if(replay&&queued&&queuedDrops&&r.chance(8)&&tape.valid){
            const bool exhausted=r.chance(10);
            if(oldRule||promise!=taken||exhausted){tape.valid=false;++totals.lateDrops;broken=promise==taken;}
        }
        int result;std::uint64_t got;
        if(replay&&queued&&!tape.valid){
            // The drawing side refuses the job: this picture has no HUD.
            result=2;got=0;++totals.withoutHud;++totals.replays;
            if(broken)++totals.broken;
            else if(!oldRule)fail("a picture without a HUD that is not a broken promise",seed,step,tapeKind,promise);
            replayRun=0;
            // The pass was skipped: a periodic skip may leave the worlds apart (resynchronised below).
        }else if(replay){
            result=2;got=tape.output;
            if(!tape.valid)fail("replay of an invalid tape",seed,step,tapeKind,0);
            ++totals.replays;
            if(tapeKind==2){
                ++totals.keyed;++replayRun;
                if(got!=want)fail("keyed replay differs from the drawn picture",seed,step,(long long)(got&0x7fffffff),(long long)(want&0x7fffffff));
                if(tape.picture!=keyed||recorded[keyed]!=got)fail("keyed replay is not the key's recording",seed,step,tape.picture,keyed);
                if(!lastComplete)fail("keyed replay after an incomplete collection",seed,step,0,0);
                if(refresh&&replayRun>=refresh)fail("more keyed replays than refresh allows",seed,step,replayRun,refresh);
            }else ++totals.periodicReplays;
        }else{
            replayRun=0;
            result=failedStarts&&r.chance(5)?0:1;
            if(result==1){
                tape.valid=false; // startRecording
                if(switchOn)core.startCollecting(picture);
            }
            got=draw(hud,sut,result==1&&switchOn?&core:nullptr);
            if(got!=want)fail("drawn picture differs from the reference",seed,step,(long long)(got&0x7fffffff),(long long)(want&0x7fffffff));
            if(result==1){
                ++totals.recordings;
                if(stretch==idle)++totals.idleRecordings;
                if(switchOn&&cause==Cause::verify&&recorded.count(keyed)&&recorded[keyed]!=got)
                    fail("verify: the recording differs from the key's",seed,step,picture,keyed);
                if(!(refusals&&r.chance(10))){tape={true,picture,got};recorded[picture]=got;}
            }
        }
        if(stretch==idle)++totals.idlePictures;
        if(trace)std::printf("step %u on=%d stretch=%d tape=%d cause=%d keyed=%u replay=%d result=%d tape(valid=%d picture=%u) published(%d,%u) keyValid=%d kept=%u complete=%d\n",
            step,switchOn,int(stretch),tapeKind,int(cause),keyed,replay,result,tape.valid,tape.picture,published.valid,published.picture,
            core.keyValid,core.keptCount,core.keptComplete);
        if(switchOn){
            const Ending e=core.end(result);
            if(e.collected)lastComplete=e.complete;
            if(result==1&&e.collected&&!e.complete&&e.pure)fail("an incomplete collection keyed",seed,step,0,0);
        }
        // Liveness: a pure idle stretch replays after its third picture.
        if(ideal&&stretch==idle&&stretchAge>3+(queued?1:0)&&!replay&&cause!=Cause::refresh)
            fail("idle pure HUD recorded again",seed,step,int(cause),stretchAge);
        // The worlds: equal unless a periodic replay skipped a draw (or a
        // refused queued replay, a picture without a HUD, did).
        if(std::memcmp(sut.cell,ref.cell,sizeof(sut.cell))){
            if(replay&&(tapeKind!=2||(queued&&!tape.valid&&result==2)))std::memcpy(sut.cell,ref.cell,sizeof(sut.cell));
            else fail("a skipped draw left the world different",seed,step,tapeKind,result);
        }
        // The game side sees the drawing side's tape one picture late.
        published=tape;
        ++totals.pictures;
    }
}
}

// The sum against structured changes: every pair of changed bits within 40
// words of each other (each polarity) must change it.
void twoBitChanges(std::uint64_t seed){
    Random r(seed);
    constexpr unsigned words=48;
    std::uint32_t base[words];
    for(auto& w:base)w=std::uint32_t(r.next());
    const auto sum=[](const std::uint32_t* data){Sum s;mixBytes(s,data,words*4);return finishSum(s);};
    const std::uint64_t want=sum(base);
    std::uint32_t data[words];
    unsigned step=0;
    for(unsigned i=0;i<words;++i)for(unsigned bi=0;bi<32;++bi)for(unsigned j=i+1;j<words&&j<=i+40;++j)for(unsigned bj=0;bj<32;++bj){
        std::memcpy(data,base,sizeof(base));data[i]^=1u<<bi;data[j]^=1u<<bj;++step;
        if(sum(data)==want)fail("two changed bits leave the sum unchanged",seed,step,i*32+bi,j*32+bj);
    }
}

int main(int argc,char** argv){
    const unsigned seeds=argc>1?unsigned(std::strtoul(argv[1],nullptr,10)):400;
    const std::uint64_t only=argc>2?std::strtoull(argv[2],nullptr,10):0;
    trace=argc>3;
    RunTotals totals{},old{};
    for(std::uint64_t seed=only?only:1;seed<=(only?only:seeds);++seed)run(seed,totals);
    // P38 negative control: the Alpha 25 rule must leave pictures without a HUD.
    const unsigned before=failures;
    for(std::uint64_t seed=only?only:1;seed<=(only?only:seeds);++seed)run(seed,old,true);
    if(failures!=before)std::printf("(the failures above came from the Alpha 25 rule's runs)\n");
    if(!only&&(old.withoutHud==0||totals.withdrawn==0||totals.unpromised==0||totals.lateDrops==0||totals.broken==0)){
        std::printf("COUNTEREXAMPLE P38 the generator missed a case (Alpha 25 rule pictures without a HUD %llu, withdrawn %llu, "
                    "unpromised %llu, late drops %llu, broken %llu)\n",static_cast<unsigned long long>(old.withoutHud),
                    static_cast<unsigned long long>(totals.withdrawn),static_cast<unsigned long long>(totals.unpromised),
                    static_cast<unsigned long long>(totals.lateDrops),static_cast<unsigned long long>(totals.broken));
        ++failures;
    }
    for(std::uint64_t seed=1;seed<=2&&!only;++seed)twoBitChanges(seed);
    std::printf("hud change property: seeds=%u pictures=%llu replays=%llu keyed=%llu periodic-replays=%llu recordings=%llu "
                "idle recordings per 100 pictures=%.1f; P38 queued drops: pictures without a HUD %llu, all broken promises "
                "(late drops %llu, promises withdrawn %llu, replays without a promise recorded %llu), Alpha 25 rule %llu "
                "(negative control) failures=%u\n",only?1u:seeds,
                static_cast<unsigned long long>(totals.pictures),static_cast<unsigned long long>(totals.replays),
                static_cast<unsigned long long>(totals.keyed),static_cast<unsigned long long>(totals.periodicReplays),
                static_cast<unsigned long long>(totals.recordings),
                totals.idlePictures?100.0*double(totals.idleRecordings)/double(totals.idlePictures):0.0,
                static_cast<unsigned long long>(totals.withoutHud),static_cast<unsigned long long>(totals.lateDrops),
                static_cast<unsigned long long>(totals.withdrawn),static_cast<unsigned long long>(totals.unpromised),
                static_cast<unsigned long long>(old.withoutHud),failures);
    return failures?1:0;
}
