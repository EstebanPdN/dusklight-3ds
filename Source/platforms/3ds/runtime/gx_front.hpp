#pragma once
// The second painter (switch `paint2`): the GX work of the painter runs on a
// thread of its own (the front thread, core 3) while the game thread walks
// the draw lists, and while it goes on with the next logic tick.
//
// Painting is two kinds of work. The game side walks what is drawn: draw
// lists, J3D packets and their materials, particles, 2D panes, actors' own
// draw code. The GX side runs what that walk issues: the command stream and
// its processor, the register bank with its comparisons, logs, hashes and
// epochs, the texture registry, display lists through their templates, the
// queueing of every shape for the second-core worker (gx_worker.hpp) and the
// GPU work between shapes. Alpha 25 measured the GX side at 9 to 27 ms a
// picture in the emulator and the walk at 2 to 5 ms inside J3D lists.
//
// The front end (stream, processor, bank, texture registry, the game side of
// the worker queue and of the GPU) has one owner at a time. From the first GX
// call of the painter the owner is the front thread (begin()): the game
// thread writes each call it makes, with its arguments, into a ring and goes
// on; the front thread makes the same calls, in the same order, on the same
// objects. At the painter's end the game thread stops writing (pause()) but
// does not wait: the front thread finishes while the logic tick runs. The
// game thread takes the front end back (take()) only where it needs it: a GX
// call that has no written form (one that returns what the GPU or the bank
// holds), the picture's close, and the overlap syncs before game code frees,
// creates or rewrites what written calls read (gx_worker_sync.hpp). Taking it
// back waits until every written call is made: bounded by what is in the
// ring. Every take is counted by the address it came from.
//
// Why one owner and not a second register bank: the bank is one chain
// through the whole painter (masked BP merges, epochs, hashes, held draws),
// so a second recorder's output would depend on state the other one is still
// writing. Here the chain is never split; the worker receives exactly the
// records it would have received.
//
// A call is kept as its function (a word) and a copy of its arguments. A
// pointer argument is kept only where what it points at stays unchanged until
// the call is made (display lists of the game's resources and J3D's double
// buffered lists, vertex and matrix arrays, texture images: what the worker's
// queued shapes already read during the overlap, under the same syncs); a
// matrix, a light, a list of descriptors is copied into the record.
// Immediate-mode bytes (vertex values, GXCmd) go into byte records in the
// stream's own byte form.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <tuple>
#include <type_traits>

namespace dusk::native::front {
// One written call: its function, run on the front thread with the argument
// words of its record.
using Thunk=void(*)(const std::uint32_t* arguments,std::uint32_t words);
// What the front needs from the system (gx_front_ctru.cpp; the host test has
// its own).
struct Platform {
    void (*wakeFront)();               // records were published and the front thread may be asleep
    void (*waitForFront)(unsigned us); // game thread: until the front thread reports progress, at most this long
    void (*frontIdle)(unsigned us);    // front thread: nothing to do, sleep until woken, at most this long
    void (*frontProgress)();           // front thread: it made the last call while the game thread waits
    // The GX game party (who uses the stream, the queue and the GPU on the
    // game's side): the front thread from begin() to take(). Called on the
    // game thread with the front thread idle.
    void (*toFront)();void (*toGame)();
    std::uint64_t (*now)(){};          // a clock in microseconds (optional)
    // Optional, game thread, while it waits: a fatal error or GPU stop the
    // front thread met is handed over here and ends the program.
    void (*relayed)(){};
    // Optional, game thread. allowed: a run may begin now (the painter's
    // conditions). started: right after begin(), writes the game thread's
    // per-thread GX state for the front thread (the first record). ending:
    // at take(), before the wait, writes the record that hands the front
    // thread's per-thread state back (read by toGame()).
    bool (*allowed)(){};void (*started)(){};void (*ending)(){};
};
// Why the game thread took the front end back.
enum class EndCause:std::uint8_t {claim,stream,sync,gpu,hook,picture,painter,full,other,count};
inline constexpr const char* endCauseNames[unsigned(EndCause::count)]{"claim","stream","sync","gpu","hook","picture","painter","full","other"};
// Takes by the code address they came from (the caller of the entry point
// that needed the front end), with the time waited.
struct Site {std::uintptr_t address{};std::uint32_t takes{},micros{},longest{};std::uint8_t cause{};};
inline constexpr unsigned siteCount=48;
struct Counters {
    std::uint64_t runs{},records{},words{},byteRecords{},bytes{};
    std::uint64_t endsBy[unsigned(EndCause::count)]{};
    // Game thread: time waiting at takes and for room in the ring
    // (Platform::now), and how often it slept.
    std::uint64_t endWaitMicros{},endSleeps{},fullWaitMicros{},fullWaits{};
    // Game thread: its time while it wrote records (from begin() to pause()
    // or take(), the take's wait left out): the painting it did itself.
    std::uint64_t walkMicros{};
    // Front thread: records made, and its time making them (now()); the
    // time from the start of a run to its first call made (how late the
    // front thread joins: a wake-up, or a core that does not run beside the
    // game thread's). The two ends are read on two cores: in the emulator
    // their clocks differ by a few microseconds, a negative difference counts
    // as zero.
    std::uint64_t made{},busyMicros{},startLatencyMicros{},startLatencies{};
    std::uint64_t damaged{}; // unreadable records: never seen; counted, the rest of the ring is dropped
    std::uint64_t longestTakeMicros{}; // since the last resetLongest()
    Site sites[siteCount]{};std::uint64_t sitesLost{};
};
class Front {
public:
    // `storage` (8-byte aligned, `bytes` long) holds the ring and stays with
    // it. False: not started (too small, or no platform). `deferred`: no
    // front thread; the game thread makes the written calls itself when it
    // takes the front end back (the same records without a second thread:
    // the cost of writing them).
    static constexpr std::size_t minimumStorage=16*1024;
    bool start(void* storage,std::size_t bytes,const Platform& platform,bool deferred=false);
    bool deferred()const{return deferred_;}
    // Host test: the ring may be started again (nothing owned, no thread).
    void detachForTest(){ring_=nullptr;capacity_=0;counters_={};owns_=painting_=false;}
    bool started()const{return ring_!=nullptr;}
    // ---- game thread ----
    // The front thread owns the front end (begin() to take()).
    bool owns()const{return owns_;}
    // The painter is painting: GX calls are written (gx_front_wrap.cpp).
    bool painting()const{return painting_;}
    void setPainting(bool on){painting_=on;}
    // Painting and allowed (Platform::allowed): begin(). False: the caller
    // makes its call itself.
    bool tryBegin();
    void begin();
    // The game thread stops writing (the painter ended); the front thread
    // keeps the front end and finishes what is written.
    void pause();
    // The front end is the game thread's again: every written call is made
    // first. Nothing happens when the front thread does not own it.
    void take(EndCause cause,std::uintptr_t site);
    // Room for a call record whose arguments take `words` words: the
    // returned pointer is where they go; publish() hands the record over.
    // Waits for room. Null for a record over half the ring (the caller then
    // takes the front end back and makes the call itself).
    std::uint32_t* reserve(std::size_t words);
    void publish(Thunk thunk,std::size_t words);
    // GXCmd and vertex bytes: appended to an open byte record while such
    // calls follow one another; any other record, and the end of the run,
    // close it.
    void bytes(const void* data,std::size_t count);
    // Records are handed over in batches (one release store for several):
    // this hands over what is written.
    void flush();
    void resetLongest(){counters_.longestTakeMicros=0;}
    // ---- front thread ----
    void run();  // until stop()
    void stop(); // game thread
    // Game thread, at the picture's close: the front thread may sleep again.
    // From the first run of a picture to here it does not: runs follow one
    // another a few hundred microseconds apart, and a sleep and its wake-up
    // cost more than that.
    void rest(){awake_.store(false,std::memory_order_relaxed);}
    const Counters& counters()const{return counters_;}
    // The front thread writes byte records into the stream through this.
    static inline void (*bytesSink)(const std::uint8_t* data,std::size_t count)=nullptr;
private:
    enum Kind:std::uint32_t {wrap=1,call,byteRun};
    static constexpr std::uint32_t header(Kind kind,std::size_t words){return std::uint32_t(kind)|std::uint32_t(words<<8);}
    static constexpr std::size_t thunkWords=(sizeof(Thunk)+3)/4; // one word on the console, two on the host test
    // Records are handed over in batches: the release store (a barrier on the
    // ARM11) once per 32 records; outside a run each goes at once.
    static constexpr unsigned publishEvery=32,storeEvery=32;
    std::uint32_t* room(std::size_t words);
    void closeBytes();
    void waitDrained(std::uint64_t& micros,std::uint64_t& sleeps);
    void noteSite(EndCause cause,std::uintptr_t site,std::uint64_t micros);
    bool makeOne(); // front thread: false when there is nothing
    std::uint32_t* ring_{};std::uint32_t capacity_{};
    Platform platform_{};
    bool deferred_{};
    // Game thread.
    std::uint32_t head_{};unsigned unpublished_{};bool owns_{},painting_{};
    std::uint32_t bytesAt_{},bytesCount_{};bool bytesOpen_{};
    // Front thread.
    std::uint32_t tail_{};unsigned unstored_{};
    // Shared: the published head, the consumed tail, and the sleep flags.
    alignas(32) std::atomic<std::uint32_t> published_{};
    alignas(32) std::atomic<std::uint32_t> consumed_{};
    // gameWantsRoom_: the game thread waits for room (any record made frees
    // some); gameWantsDrain_: it waits for a take (every record made).
    std::atomic<bool> frontSleeping_{},gameWantsRoom_{},gameWantsDrain_{},stopping_{};
    // awake_: the front thread spins instead of sleeping (begin() to rest()).
    // runSerial_/runBegan_: the run being written and when it began (start
    // latency, counted by the front thread).
    std::atomic<bool> awake_{};
    std::atomic<std::uint32_t> runSerial_{};std::atomic<std::uint64_t> runBegan_{};
    std::uint32_t runSeen_{};
    std::uint64_t writing_{}; // game thread: when the current stretch of writing began
    Counters counters_{};
    // The front thread looks at the head this many rounds before it sleeps
    // (a packet's records arrive every few microseconds while the game
    // thread walks a list). The game thread waits at a take by looking at
    // the tail while the front thread makes progress (it has nothing else to
    // do); it sleeps only after endSpinMicros without one record made (the
    // front thread was preempted).
    static constexpr unsigned spinRounds=4000;
    static constexpr std::uint64_t endSpinMicros=1000;
};
// The one front of the process (gx_front_ctru.cpp starts it).
inline Front theFront;
inline Front& front(){return theFront;}
// Game thread: it is writing records (begin() to pause() or take()). The
// written entry points check it before they touch the front end; the front
// thread's copy stays false, so the calls it makes run their bodies.
inline thread_local bool recording=false;
// The thread that paints (the game thread), set once at start. Takes happen
// only on it: the front thread and the worker never take.
inline thread_local bool gameSide=false;
inline std::uintptr_t siteOf(const void* address){return reinterpret_cast<std::uintptr_t>(address);}
// Game thread: the front end is needed now (an entry point that has no
// written form, the stream itself, a sync). Inlined into the entry point:
// the site is the entry point's caller.
[[gnu::always_inline]] inline void claimFrontEnd(EndCause cause){
    if(gameSide&&theFront.owns())[[unlikely]]theFront.take(cause,siteOf(__builtin_return_address(0)));
}
[[gnu::always_inline]] inline void endRun(EndCause cause){theFront.take(cause,siteOf(__builtin_return_address(0)));}
// A written entry point on the thread that paints: true when this call is to
// be written for the front thread (a run is open, or one begins now in the
// painter). After the painter, while the front thread still owns the front
// end, the game's GX calls (the logic tick loads lights, sets state for the
// next picture) are written behind the painter's, in their order, as the
// GameCube's FIFO took them behind the frame's draws; each is handed over at
// once (publish flushes outside a run).
inline bool wantRecording(std::uintptr_t site){
    if(!gameSide)return false;
    auto& f=theFront;
    if(f.painting())return f.tryBegin();
    (void)site;
    return f.owns();
}
// Verify mode (gx-front.txt `v`, gx_front_ctru.cpp; the host test has its
// own): the game thread reached front-end state while the front thread owned
// it, without a written call or a take; a list's bytes changed between the
// call being written and made; a shape the queue declined while the front
// thread drew; a game-side answer that differs from the bank's. All must
// stay 0.
struct VerifyCounts {
    std::atomic<std::uint64_t> violations{},stalePointees{},runFallbacks{},answers{},wrongAnswers{};
    std::atomic<const char*> firstViolation{},firstWrongAnswer{};
};
inline VerifyCounts verifyCounts;
inline bool verifyOn=false; // set once at start (gx_front_ctru.cpp), before the front thread exists
inline bool verifying(){return verifyOn;}
inline void noteViolation(const char* where){
    if(gameSide&&theFront.owns())[[unlikely]]{
        verifyCounts.violations.fetch_add(1,std::memory_order_relaxed);
        const char* none=nullptr;verifyCounts.firstViolation.compare_exchange_strong(none,where);
    }
}
inline void noteStalePointee(){verifyCounts.stalePointees.fetch_add(1,std::memory_order_relaxed);}
inline void noteAnswer(bool right,const char* what){
    verifyCounts.answers.fetch_add(1,std::memory_order_relaxed);
    if(!right){
        verifyCounts.wrongAnswers.fetch_add(1,std::memory_order_relaxed);
        const char* none=nullptr;verifyCounts.firstWrongAnswer.compare_exchange_strong(none,what);
    }
}
// Development test (gx-front-test.txt "fatal=N", gx_front_ctru.cpp): the
// front thread meets a fatal error at the Nth shape it queues, to show the
// relay to the game thread and what the next starts learn (as the worker's
// gx-worker-test.txt). onFrontThread: set by the front thread for itself.
inline unsigned long testFatalAt=0;
inline thread_local bool onFrontThread=false;
inline void noteRunFallback(){verifyCounts.runFallbacks.fetch_add(1,std::memory_order_relaxed);}
// Sweeps of the texture object table made on the front thread (must stay 0:
// the painter starts with room, gx_front_ctru.cpp duskFrontPainterBegin).
inline std::atomic<std::uint64_t> frontSweeps{};


// ---- the ring and the run protocol ----
inline bool Front::start(void* storage,std::size_t bytes,const Platform& platform,bool deferred){
    if(ring_||!storage||bytes<minimumStorage||reinterpret_cast<std::uintptr_t>(storage)%8)return false;
    if(!platform.toFront||!platform.toGame)return false;
    if(!deferred&&(!platform.wakeFront||!platform.waitForFront||!platform.frontIdle||!platform.frontProgress))return false;
    platform_=platform;deferred_=deferred;
    head_=tail_=0;unpublished_=0;unstored_=0;published_.store(0);consumed_.store(0);
    owns_=painting_=bytesOpen_=false;bytesAt_=bytesCount_=0;
    frontSleeping_.store(false);gameWantsRoom_.store(false);gameWantsDrain_.store(false);stopping_.store(false);
    capacity_=std::uint32_t(bytes/4);
    ring_=static_cast<std::uint32_t*>(storage);
    return true;
}
// `words` contiguous words at the head. One word always stays free behind a
// record (room for the wrap marker) and the head never reaches the tail from
// behind, so equal indices only ever mean "empty". Waits while the front
// thread is a whole ring behind.
inline std::uint32_t* Front::room(std::size_t words){
    for(bool waited=false;;){
        const std::uint32_t t=consumed_.load(std::memory_order_acquire);
        if(head_>=t){
            if(capacity_-head_>words)return ring_+head_;
            if(t>words){
                // Not enough to the end: the records go on at the start. The
                // marker is published with the next record.
                ring_[head_]=header(wrap,1);head_=0;
                continue;
            }
        }else if(t-head_>words)return ring_+head_;
        // The ring is full: what is in it is handed over first, the front
        // thread makes it (it sleeps only on an empty ring). Without a front
        // thread the game thread makes the oldest records itself.
        flush();
        if(deferred_){
            ++counters_.fullWaits;
            const bool saved=recording,side=gameSide;recording=false;gameSide=false;
            (void)makeOne();
            recording=saved;gameSide=side;
            continue;
        }
        const std::uint64_t began=platform_.now?platform_.now():0;
        if(!waited){waited=true;++counters_.fullWaits;}
        gameWantsRoom_.store(true);
        if(consumed_.load()==t){
            platform_.waitForFront(1000);
            if(platform_.relayed)platform_.relayed();
        }
        gameWantsRoom_.store(false);
        if(platform_.now)counters_.fullWaitMicros+=platform_.now()-began;
    }
}
inline bool Front::tryBegin(){
    if(owns_){recording=true;if(platform_.now)writing_=platform_.now();return true;}
    if(!ring_||(platform_.allowed&&!platform_.allowed()))return false;
    begin();
    return true;
}
inline void Front::begin(){
    if(owns_||!ring_)return;
    // The front end becomes the front thread's before it can see a record
    // of this run (the publish of the first record releases the change).
    platform_.toFront();
    owns_=true;recording=true;++counters_.runs;
    if(platform_.now){writing_=platform_.now();runBegan_.store(writing_,std::memory_order_relaxed);}
    runSerial_.fetch_add(1,std::memory_order_release);
    awake_.store(true,std::memory_order_relaxed);
    if(platform_.started)platform_.started();
}
inline std::uint32_t* Front::reserve(std::size_t words){
    if(bytesOpen_)closeBytes();
    const std::size_t total=1+thunkWords+words;
    if(total>=capacity_/2)return nullptr;
    return room(total)+1+thunkWords;
}
inline void Front::flush(){
    unpublished_=0;
    // The records' words (and everything written before them) become the
    // front thread's with this release store.
    published_.store(head_,std::memory_order_release);
    if(!deferred_&&frontSleeping_.load(std::memory_order_relaxed))platform_.wakeFront();
}
inline void Front::publish(Thunk thunk,std::size_t words){
    const std::size_t total=1+thunkWords+words;
    std::uint32_t* at=ring_+head_;
    at[0]=header(call,total);
    std::uint32_t pointer[thunkWords]{};std::memcpy(pointer,&thunk,sizeof(thunk));
    for(std::size_t i=0;i<thunkWords;++i)at[1+i]=pointer[i];
    head_+=std::uint32_t(total);
    ++counters_.records;counters_.words+=total;
    if(++unpublished_>=publishEvery||!recording)flush();
}
inline void Front::bytes(const void* data,std::size_t count){
    // A byte record holds up to 256 bytes: room for that much is taken when
    // it opens, so appending never has to look for room. Longer writes go in
    // pieces (the stream takes bytes in any pieces: CommandStream::write).
    constexpr std::uint32_t most=256;
    const auto* from=static_cast<const std::uint8_t*>(data);
    while(count){
        if(bytesOpen_&&bytesCount_==most)closeBytes();
        if(bytesOpen_&&bytesCount_+count>most&&count<=most)closeBytes();
        if(!bytesOpen_){
            room(2+most/4);
            bytesAt_=head_;bytesCount_=0;bytesOpen_=true;
        }
        const std::size_t piece=count<most-bytesCount_?count:most-bytesCount_;
        std::memcpy(reinterpret_cast<std::uint8_t*>(ring_+bytesAt_+2)+bytesCount_,from,piece);
        bytesCount_+=std::uint32_t(piece);from+=piece;count-=piece;
    }
}
inline void Front::closeBytes(){
    if(!bytesOpen_)return;
    bytesOpen_=false;
    const std::uint32_t words=2+(bytesCount_+3)/4;
    ring_[bytesAt_]=header(byteRun,words);ring_[bytesAt_+1]=bytesCount_;
    head_=bytesAt_+words;
    ++counters_.byteRecords;counters_.bytes+=bytesCount_;counters_.words+=words;
    if(++unpublished_>=publishEvery||!recording)flush();
}
// Game thread: until the front thread has made every published record.
inline void Front::waitDrained(std::uint64_t& micros,std::uint64_t& sleeps){
    if(consumed_.load(std::memory_order_acquire)==head_)return;
    const std::uint64_t began=platform_.now?platform_.now():0;
    if(deferred_){
        // The game thread is the front thread (recording is off): its calls
        // run their bodies as on the front thread (no take inside a take).
        const bool side=gameSide;gameSide=false;
        while(makeOne()){}
        gameSide=side;
        if(platform_.now)micros+=platform_.now()-began;
        return;
    }
    // Look first: the front thread is busy with the last calls. The clock is
    // read every 256 looks (a system call); the wait goes on while the tail
    // moved since the last reading.
    std::uint32_t seen=consumed_.load(std::memory_order_relaxed);
    std::uint64_t moved=began;
    for(unsigned n=0;consumed_.load(std::memory_order_relaxed)!=head_;++n){
        if((n&255)!=255)continue;
        if(!platform_.now)break;
        const std::uint64_t at=platform_.now();
        if(const std::uint32_t tail=consumed_.load(std::memory_order_relaxed);tail!=seen){seen=tail;moved=at;}
        else if(at-moved>=endSpinMicros)break;
    }
    // The acquire load that ends the wait makes everything the front thread
    // did for these records visible here (stream, processor, queue, tables).
    while(consumed_.load(std::memory_order_acquire)!=head_){
        gameWantsDrain_.store(true);
        if(consumed_.load()!=head_){platform_.waitForFront(1000);++sleeps;}
        gameWantsDrain_.store(false);
        if(platform_.relayed)platform_.relayed();
    }
    if(platform_.now)micros+=platform_.now()-began;
}
inline void Front::pause(){
    if(!recording)return;
    recording=false;
    if(platform_.now)counters_.walkMicros+=platform_.now()-writing_;
    closeBytes();flush();
    // Nothing more comes until a take or the next painter: once through, the
    // front thread may sleep.
    rest();
}
inline void Front::noteSite(EndCause cause,std::uintptr_t site,std::uint64_t micros){
    const auto us=std::uint32_t(micros>0xffffffffu?0xffffffffu:micros);
    if(micros>counters_.longestTakeMicros)counters_.longestTakeMicros=micros;
    Site* free=nullptr;
    for(auto& entry:counters_.sites){
        if(entry.address==site&&entry.cause==std::uint8_t(cause)){++entry.takes;entry.micros+=us;if(us>entry.longest)entry.longest=us;return;}
        if(!entry.address&&!free)free=&entry;
    }
    if(!free){++counters_.sitesLost;return;}
    *free={site,1,us,us,std::uint8_t(cause)};
}
inline void Front::take(EndCause cause,std::uintptr_t site){
    if(!owns_)return;
    if(recording){
        recording=false;
        if(platform_.now)counters_.walkMicros+=platform_.now()-writing_;
    }
    // The front thread's per-thread state comes back with the last record
    // (Platform::ending writes it; toGame reads it).
    if(platform_.ending)platform_.ending();
    closeBytes();flush();
    const std::uint64_t began=platform_.now?platform_.now():0;
    waitDrained(counters_.endWaitMicros,counters_.endSleeps);
    platform_.toGame();
    owns_=false;
    ++counters_.endsBy[unsigned(cause)];
    noteSite(cause,site,platform_.now?platform_.now()-began:0);
}
// Front thread: one record. False when there is none.
inline bool Front::makeOne(){
    const std::uint32_t h=published_.load(std::memory_order_acquire);
    if(tail_==h)return false;
    const std::uint32_t first=ring_[tail_],words=first>>8;
    bool sound=words>=1&&words<=capacity_-tail_;
    if(sound)switch(Kind(first&0xff)){
    case wrap:
        tail_=0;consumed_.store(0,std::memory_order_release);
        return true;
    case call:{
        sound=words>=1+thunkWords;
        if(!sound)break;
        std::uint32_t pointer[thunkWords];
        for(std::size_t i=0;i<thunkWords;++i)pointer[i]=ring_[tail_+1+i];
        Thunk thunk;std::memcpy(&thunk,pointer,sizeof(thunk));
        thunk(ring_+tail_+1+thunkWords,std::uint32_t(words-1-thunkWords));
        break;}
    case byteRun:
        sound=words>=2&&ring_[tail_+1]<=(words-2)*4;
        if(sound&&bytesSink)bytesSink(reinterpret_cast<const std::uint8_t*>(ring_+tail_+2),ring_[tail_+1]);
        break;
    default:sound=false;break;
    }
    if(!sound){
        // Never seen. What is left of the ring is given up (its calls are not
        // made) and counted: the verify report must show zero.
        ++counters_.damaged;tail_=h;consumed_.store(h,std::memory_order_release);
        if(!deferred_&&(gameWantsRoom_.load()||gameWantsDrain_.load()))platform_.frontProgress();
        return false;
    }
    tail_+=words;++counters_.made;
    // Statistics only: the fence orders the read of runBegan_ behind the new
    // serial, without an ordered load on every record.
    if(const auto serial=runSerial_.load(std::memory_order_relaxed);serial!=runSeen_)[[unlikely]]{
        std::atomic_thread_fence(std::memory_order_acquire);
        runSeen_=serial;
        if(platform_.now){
            const std::uint64_t at=platform_.now(),began=runBegan_.load(std::memory_order_relaxed);
            counters_.startLatencyMicros+=at>began?at-began:0;++counters_.startLatencies;
        }
    }
    // The consumed place is handed back every storeEvery records, when this
    // thread has made all it saw published, and while the game thread waits
    // for room or for a take: each hand-back and each ordered look at the
    // game thread's flags is a barrier on the ARM11 (about 10,000 records a
    // picture). The game thread only ever reads it as "at least this much is
    // made": a later hand-back gives it less room for a moment, never a
    // record that is not made. A take waits for every record, and the last
    // one always hands back.
    if(tail_==h||++unstored_>=storeEvery||gameWantsRoom_.load(std::memory_order_relaxed)||gameWantsDrain_.load(std::memory_order_relaxed)){
        unstored_=0;
        consumed_.store(tail_,std::memory_order_release);
        // A game thread waiting for room goes on at once; one waiting for a
        // take only when every record is made.
        if(!deferred_&&(gameWantsRoom_.load()||(gameWantsDrain_.load()&&tail_==published_.load())))platform_.frontProgress();
    }
    return true;
}
// Not inlined: the front audit (shared_state_front_roots.tsv) roots the front
// thread at this function, whichever caller starts it.
[[gnu::noinline]] inline void Front::run(){
    std::uint64_t busySince=0;
    while(!stopping_.load(std::memory_order_acquire)){
        if(makeOne()){
            if(!busySince&&platform_.now)busySince=platform_.now();
            continue;
        }
        if(busySince){counters_.busyMicros+=platform_.now()-busySince;busySince=0;}
        if(gameWantsDrain_.load()||gameWantsRoom_.load())platform_.frontProgress();
        // The game thread writes a record every few microseconds while it
        // walks a list: look again for a moment before sleeping (a sleep and
        // its wake-up are two system calls).
        bool more=false;
        for(unsigned n=0;!more&&(n<spinRounds||awake_.load(std::memory_order_relaxed));++n)
            more=published_.load(std::memory_order_relaxed)!=tail_||stopping_.load(std::memory_order_relaxed);
        if(more)continue;
        frontSleeping_.store(true);
        if(published_.load()==tail_&&!stopping_.load())platform_.frontIdle(2000);
        frontSleeping_.store(false);
    }
}
inline void Front::stop(){
    stopping_.store(true);
    if(!deferred_)platform_.wakeFront();
}

// ---- written calls ----
// The arguments of a call, each in whole words in their order.
template<class T> inline constexpr std::size_t argumentWords=(sizeof(T)+3)/4;
template<class T> void putArgument(std::uint8_t*& at,const T& value){
    static_assert(std::is_trivially_copyable_v<T>,"written arguments are copied as bytes");
    std::memcpy(at,&value,sizeof(T));at+=4*argumentWords<T>;
}
template<class T> T takeArgument(const std::uint8_t*& at){
    T value;std::memcpy(static_cast<void*>(&value),at,sizeof(T));at+=4*argumentWords<T>;return value;
}
template<auto Fn,class... A> void callThunk(const std::uint32_t* words,std::uint32_t){
    [[maybe_unused]] const auto* at=reinterpret_cast<const std::uint8_t*>(words); // unused by a call without arguments
    // A braced list is evaluated left to right: the arguments in their order.
    std::tuple<A...> values{takeArgument<A>(at)...};
    std::apply(Fn,values);
}
// Writes the call of Fn(args...) for the front thread. False: not written
// (the record does not fit; the caller takes the front end back and makes the
// call itself).
template<auto Fn,class... A> bool defer(A... args){
    constexpr std::size_t words=(std::size_t{0}+...+argumentWords<A>);
    auto& f=front();
    std::uint32_t* at=f.reserve(words);
    if(!at)return false;
    [[maybe_unused]] auto* bytes=reinterpret_cast<std::uint8_t*>(at); // unused by a call without arguments
    (putArgument(bytes,args),...);
    f.publish(&callThunk<Fn,A...>,words);
    return true;
}
}
