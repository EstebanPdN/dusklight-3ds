#include "gx_worker.hpp"
#include "gx_profile.hpp"
#include "perf_features.hpp"
#include <cstdio>
#include <cstring>
#include <new>

namespace dusk::native::gxworker {
namespace {
Queue theQueue;
static_assert(std::is_trivially_copyable_v<QueuedShape>&&std::is_trivially_copyable_v<gx::TargetExtent>&&
              std::is_trivially_copyable_v<gx::CommandProcessor::ArrayBindings>);
constexpr std::size_t shapeWords=(sizeof(QueuedShape)+3)/4,extentWords=(sizeof(gx::TargetExtent)+3)/4,
    arraysWords=(sizeof(gx::CommandProcessor::ArrayBindings)+3)/4;
// Verify mode: a sum that depends on every word and on its place.
std::uint32_t bankSum(const gx::CommandRegisters& bank){
    const auto* words=gx::bankWordsOf(bank);std::uint32_t sum=0x811C9DC5u;
    for(std::size_t i=0;i<gx::bank_layout::words;++i)sum=(sum^words[i])*16777619u;
    return sum;
}
// The same for the array bindings (compactRecords sends them slot by slot).
std::uint32_t arraysSum(const gx::CommandProcessor::ArrayBindings& arrays,std::uint32_t sum=0x811C9DC5u){
    for(std::size_t i=0;i<arraysWords;++i){std::uint32_t w;std::memcpy(&w,arrays.bytes.data()+4*i,4);sum=(sum^w)*16777619u;}
    return sum;
}
std::uint32_t wordsSum(std::uint32_t sum,const void* data,std::size_t bytes){
    const auto* b=static_cast<const std::uint8_t*>(data);
    std::size_t i=0;
    for(;i+4<=bytes;i+=4){std::uint32_t w;std::memcpy(&w,b+i,4);sum=(sum^w)*16777619u;}
    for(;i<bytes;++i)sum=(sum^b[i])*16777619u;
    return sum;
}
constexpr std::size_t slotBytes=sizeof(gx::CommandProcessor::ArrayBindings)/16,slotWords=slotBytes/4;
static_assert(slotBytes*16==sizeof(gx::CommandProcessor::ArrayBindings)&&slotBytes%4==0);
struct Consuming {
    bool& flag;const bool before;
    explicit Consuming(bool& value):flag(value),before(value){flag=true;}
    ~Consuming(){flag=before;}
};
}
thread_local bool Queue::consumer_=false;
thread_local bool Queue::consumerRun_=false;
Queue& queue(){return theQueue;}

bool Queue::start(Mode mode,void* storage,std::size_t bytes,const Adapter& adapter,const Platform& platform,bool verify){
    if(mode_!=Mode::off||mode==Mode::off||!storage||bytes<minimumStorage||reinterpret_cast<std::uintptr_t>(storage)%8||!adapter.draw)return false;
    if(mode==Mode::threaded&&(!platform.wakeWorker||!platform.waitForWorker||!platform.workerProgress||!platform.workerIdle||
                              !platform.gpuToWorker||!platform.gpuToGame))return false;
    auto* at=static_cast<std::byte*>(storage);
    sent_=new(at)gx::CommandRegisters{};mirror_=new(at+sizeof(gx::CommandRegisters))gx::CommandRegisters{};
    sentArrays_=new(at+2*sizeof(gx::CommandRegisters))gx::CommandProcessor::ArrayBindings{};
    tailKnown_=arraysKnown_=arraysModel_=false;
    // Native packets: the worker's copy of the bank is the mirror
    // processor's own (the first record always sends the whole bank).
    mirrorProcessor_=adapter.native||adapter.tape?adapter.mirror:nullptr;
    if(mirrorProcessor_){mirror_=&mirrorProcessor_->mirrorRegisters();mirrorProcessor_->adoptArrays({});}
    constexpr std::size_t front=2*sizeof(gx::CommandRegisters)+sizeof(gx::CommandProcessor::ArrayBindings);
    ring_=reinterpret_cast<std::uint32_t*>(at+front);
    capacity_=std::uint32_t((bytes-front)/4);
    adapter_=adapter;platform_=platform;verify_=verify;
    head_=tail_=0;head.store(0);tail.store(0);++publication_;completedTapeCommands_=0;
    sentValid_=sentExtentValid_=sentArraysValid_=false;owned_.store(false);
    park_.store(running);resync_.store(false);stopping_.store(false);pictureWaiting_.store(false);
    overlapping_.store(false);drainNotice_.store(false);drainedBusy_.store(false);
    mode_=mode;accepting_=true;
    return true;
}
std::size_t Queue::largestRecord(std::size_t logWords,std::size_t copiedBytes){
    return (1+gx::bank_layout::words)+(1+logWords+gx::bankTailRunCapacity)+(1+extentWords)+(1+arraysWords)+(1+shapeWords+(copiedBytes+3)/4);
}
// Room for `words` contiguous words at the head. One word always stays free
// behind a record (the wrap marker's) and the head never reaches the tail
// from behind, so equal indices only ever mean "empty".
std::uint32_t* Queue::reserve(std::size_t words){
    // ringPeakWords: the most words queued at once, this record included
    // ([memory peaks] gx_worker_ring_peak; the ring's size has no other data).
    const auto noted=[&](std::uint32_t t){
        const std::uint64_t queuedWords=(head_>=t?head_-t:capacity_-t+head_)+words;
        if(queuedWords>counters_.ringPeakWords)counters_.ringPeakWords=queuedWords;
        return ring_+head_;
    };
    for(;;){
        const std::uint32_t t=tail.load(std::memory_order_acquire);
        if(head_>=t){
            if(capacity_-head_>words)return noted(t);
            if(t>words){
                // Not enough to the end: the records go on at the start.
                ring_[head_]=header(wrap,1);head_=0;head.store(0);++counters_.wraps;
                continue;
            }
        }else if(t-head_>words)return noted(t);
        // The consumer is that far behind: the game thread draws what is
        // queued (Alpha 15: only until the record fits, in worker mode).
        ++counters_.ringFull;
        if(owned_.load())drain(SyncCause::ringFull,partialDrain_&&mode_==Mode::threaded?words:0);
        else if(tail.load()==t)return nullptr; // nothing queued and still no room: the record is larger than the ring
    }
}
// reserve()'s test, with the consumer's place as the game thread holds it
// inside drain (the worker parked).
bool Queue::roomFor(std::size_t words)const{
    const std::uint32_t t=tail_;
    if(head_>=t)return capacity_-head_>words||t>words;
    return t-head_>words;
}
bool Queue::beginOverlap(){
    if(mode_!=Mode::threaded||!owned_.load(std::memory_order_relaxed))return false;
    // Nothing left: the caller's sync is a hand-back without a takeover.
    if(tail.load(std::memory_order_acquire)==head_)return false;
    overlapping_.store(true,std::memory_order_relaxed);++counters_.overlaps;
    // The worker submits what it drew once the queue is empty (Platform::
    // drained); the look before it sleeps sees the notice too.
    drainNotice_.store(true,std::memory_order_release);
    if(workerSleeping_.load())platform_.wakeWorker();
    return true;
}
void Queue::pushShape(const gx::CommandRegisters& bank,const gx::BankLog& log,const gx::CommandProcessor::ArrayBindings& current,
                      bool sendArrays,const gx::TargetExtent& extent,const QueuedShape& queued,const void* copied,std::size_t copiedBytes){
    // Verify mode keeps the worker's bindings known (a whole record after a
    // native record), so that every shape's sum can include them.
    const gx::CommandProcessor::ArrayBindings* const arrays=sendArrays||(verify_&&!arraysModel_)?&current:nullptr;
    if(resync_.exchange(false))sentValid_=sentExtentValid_=sentArraysValid_=false;
    if(hashing_)[[unlikely]]hashShape(bank,current,extent,queued,copied,copiedBytes);
    if(shapeObserver)[[unlikely]]if(!queued.job&&!copiedBytes)shapeObserver(bank,current,extent,queued);
    const std::size_t copiedWords=(copiedBytes+3)/4;
    const std::size_t worst=largestRecord(log.used,copiedBytes);
    // Profiled pictures: where a queued shape's time on the game thread goes.
    static const auto reserveIndex=registerGxNamedProfile("queue.reserve");GxNamedProfileSpan reserveSpan(reserveIndex);
    std::uint32_t* const at=reserve(worst);
    reserveSpan.stop();
    if(!at){
        // Cannot happen with minimumStorage; the shape is drawn right here.
        ++counters_.damaged;
        Consuming scope(consumer_);
        QueuedShape direct=queued;
        if(copiedBytes){direct.list=copied;direct.listBytes=std::uint32_t(copiedBytes);}
        adapter_.draw(direct,bank,arrays?*arrays:mirrorArrays(),extent);
        sentValid_=sentExtentValid_=sentArraysValid_=false;
        return;
    }
    std::size_t used=writePrelude(at,bank,log,arrays,extent);
    static const auto restIndex=registerGxNamedProfile("queue.records");GxNamedProfileSpan restSpan(restIndex);
    QueuedShape shape=queued;
    // The bindings the worker's copy holds now are summed too (compactRecords
    // sends them slot by slot): the ones last sent, which J3D cannot change
    // without moving the vertex setup epoch.
    if(verify_)shape.bankSum=arraysSum(*sentArrays_,bankSum(bank));
    if(copiedBytes){
        // The run's bytes right behind the record; the consumer points the
        // shape's list at them.
        shape.list=nullptr;shape.listBytes=std::uint32_t(copiedBytes);
        at[used+shapeWords+copiedWords]=0;
        std::memcpy(at+used+1+shapeWords,copied,copiedBytes);
        ++counters_.runs;counters_.runBytes+=copiedBytes;
    }
    at[used]=header(shapeRecord,1+shapeWords+copiedWords);std::memcpy(at+used+1,&shape,sizeof(shape));used+=1+shapeWords+copiedWords;
    head_+=std::uint32_t(used);
    restSpan.stop();
    ++counters_.queued;
    publish();
}
std::size_t Queue::writePrelude(std::uint32_t* at,const gx::CommandRegisters& bank,const gx::BankLog& log,
                                const gx::CommandProcessor::ArrayBindings* arrays,const gx::TargetExtent& extent){
    constexpr std::size_t wholeBank=1+gx::bank_layout::words;
    std::size_t used=0;
    // `sent` (what the mirror holds) is kept in verify mode only.
    // compactRecords (perf_features.hpp): the record carries only the tail
    // words and array binding slots the worker's copy lacks.
    const bool compact=features::on(features::Id::compactRecords);
    auto whole=[&]{
        at[used]=header(full,wholeBank);std::memcpy(at+used+1,&bank,sizeof(bank));
        if(verify_)*sent_=bank;
        tailKnown_=compact;
        sentValid_=true;used+=wholeBank;++counters_.fullBanks;
    };
    static const auto bankIndex=registerGxNamedProfile("queue.bank");GxNamedProfileSpan bankSpan(bankIndex);
    if(!sentValid_||log.lost)whole();
    else{
        // One record: the processor's stores as they are, then the words
        // behind the arrays.
        std::uint32_t* const body=at+used+1;
        if(log.used)std::memcpy(body,log.words,log.used*sizeof(std::uint32_t));
        std::size_t words;
        if(compact)words=log.used+compactTail(bank,log,body+log.used);
        else{words=log.used+gx::copyBankTail(bank,log.grewValid,body+log.used);tailKnown_=false;}
        at[used]=header(delta,1+words);
        if(verify_&&(!gx::applyBankDelta(*sent_,body,words)||gx::firstBankDifference(bank,*sent_)!=gx::bank_layout::words)){
            // A word of the arrays the log left behind, or a valid bit it did
            // not announce: counted, and the whole bank sent in place of the
            // delta so the pictures stay right.
            ++counters_.unmarkedBlocks;whole();
        }else{used+=1+words;counters_.deltaWords+=words;}
    }
    bankSpan.stop();
    if(!sentExtentValid_||std::memcmp(&sentExtent_,&extent,sizeof(extent))){
        at[used]=header(extentRecord,1+extentWords);std::memcpy(at+used+1,&extent,sizeof(extent));used+=1+extentWords;
        sentExtent_=extent;sentExtentValid_=true;
    }
    if(arrays||!sentArraysValid_){
        // The caller passes them whenever the setup epoch moved (push()).
        if(arrays){
            used+=writeArrays(at+used,*arrays,log,compact);
            sentArraysValid_=true;
        }
        sentSetupEpoch_=bank.vertexSetupEpoch;
    }
    return used;
}
// compactRecords. The tail (colour latches, palette loads, matrix indices,
// epochs, copy setup, state hashes: 150 words) went whole with every shape,
// 96 of them the TLUT loads, which only a palette load changes; the array
// bindings (512 bytes) went whole whenever the vertex setup epoch moved,
// which J3D's matrix arrays make it do for nearly every shape, although one
// or two slots changed. Both are now known at the moment they change (the
// processor marks them in its log: BankLog::tlutsChanged, dirtySlots), so
// leaving the rest out costs no comparison: the record holds the TLUT words
// only when they changed and the slots that changed. Everything left out is
// what the worker's copy already holds.
std::size_t Queue::compactTail(const gx::CommandRegisters& bank,const gx::BankLog& log,std::uint32_t* out){
    using namespace gx::bank_layout;
    constexpr std::size_t tlutAt=offsetof(gx::CommandRegisters,tluts)/4,tlutEnd=tlutAt+sizeof(gx::CommandRegisters::tluts)/4;
    static_assert(tailAt<=tlutAt&&tlutEnd<=words);
    const std::size_t first=log.grewValid?cpValidAt:tailAt;
    const std::uint32_t* const all=gx::bankWordsOf(bank);
    if(log.tlutsChanged||!tailKnown_){
        // One run, as copyBankTail makes it.
        tailKnown_=true;
        out[0]=std::uint32_t(first<<16|(words-first));std::memcpy(out+1,all+first,(words-first)*4);
        return 1+words-first;
    }
    counters_.tailWordsKept+=tlutEnd-tlutAt;
    std::size_t n=0;
    out[n++]=std::uint32_t(first<<16|(tlutAt-first));std::memcpy(out+n,all+first,(tlutAt-first)*4);n+=tlutAt-first;
    out[n++]=std::uint32_t(tlutEnd<<16|(words-tlutEnd));std::memcpy(out+n,all+tlutEnd,(words-tlutEnd)*4);n+=words-tlutEnd;
    return n;
}
std::size_t Queue::writeArrays(std::uint32_t* at,const gx::CommandProcessor::ArrayBindings& arrays,const gx::BankLog& log,bool compact){
    if(!compact||!arraysKnown_||log.lost){
        ++counters_.arrayRecords;
        at[0]=header(arraysRecord,1+arraysWords);std::memcpy(at+1,&arrays,sizeof(arrays));
        // Followed only where it is used (verify's sums).
        if(verify_){std::memcpy(sentArrays_,&arrays,sizeof(arrays));arraysModel_=true;}
        arraysKnown_=compact;
        return 1+arraysWords;
    }
    const std::uint32_t mask=log.dirtySlots;
    if(verify_){
        // The worker's copy after these slots must be the bindings: a slot
        // that changed without its mark is counted and the whole record sent.
        gx::CommandProcessor::ArrayBindings after=*sentArrays_;
        for(unsigned slot=0;slot<16;++slot)if(mask>>slot&1u)
            std::memcpy(after.bytes.data()+slot*slotBytes,arrays.bytes.data()+slot*slotBytes,slotBytes);
        if(std::memcmp(&after,&arrays,sizeof(arrays))){
            ++counters_.unmarkedBlocks;
            arraysKnown_=false;return writeArrays(at,arrays,log,compact);
        }
    }
    if(!mask){++counters_.arrayRecordsKept;return 0;}
    std::uint32_t n=2;
    for(unsigned slot=0;slot<16;++slot)if(mask>>slot&1u){
        const std::uint8_t* now=arrays.bytes.data()+slot*slotBytes;
        std::memcpy(at+n,now,slotBytes);n+=slotWords;
        if(verify_)std::memcpy(sentArrays_->bytes.data()+slot*slotBytes,now,slotBytes);
    }
    at[0]=header(arraysDelta,n);at[1]=mask;
    counters_.arraySlots+=(n-2)/slotWords;
    return n;
}
// The comparison hash (hashRecords): what the shape is drawn with, whatever
// form its records take.
void Queue::hashShape(const gx::CommandRegisters& bank,const gx::CommandProcessor::ArrayBindings& arrays,const gx::TargetExtent& extent,
                      const QueuedShape& shape,const void* copied,std::size_t copiedBytes){
    std::uint32_t h=bankSum(bank)^pictureHash_;
    h=arraysSum(arrays,h);h=wordsSum(h,&extent,sizeof(extent));
    QueuedShape fields=shape;fields.bankSum=0;
    if(copiedBytes){fields.list=nullptr;h=wordsSum(h,copied,copiedBytes);}
    h=wordsSum(h,&fields,sizeof(fields));
    pictureHash_=h*16777619u;++pictureRecords_;
}
// The records written at head_ become the consumer's: the release store of
// `head` makes every word of them (and whatever the game thread wrote before:
// display lists, the bytes a native record points at) visible to the
// consumer's acquire load (both default to sequentially consistent).
void Queue::publish(){
    static const auto publishIndex=registerGxNamedProfile("queue.publish");GxNamedProfileSpan publishSpan(publishIndex);
    if(dump_)[[unlikely]]{
        // The words written since the last publish, in ring order: exactly
        // what the consumer will read (gx-front-dump.txt).
        std::uint32_t at=head.load(std::memory_order_relaxed);
        for(unsigned guard=0;at!=head_&&guard<capacity_;++guard){
            const std::uint32_t first=ring_[at];
            if((first&0xff)==wrap){at=0;continue;}
            const std::uint32_t words=first>>8;
            if(!words||words>capacity_-at)break;
            (void)std::fwrite(ring_+at,sizeof(std::uint32_t),words,dump_);
            at+=words;
        }
    }
    if(!owned_.load(std::memory_order_relaxed)){owned_.store(true);if(platform_.gpuToWorker)platform_.gpuToWorker();}
    ++publication_;
    head.store(head_);
    if(mode_==Mode::threaded&&workerSleeping_.load())platform_.wakeWorker();
}
bool Queue::pushNative(const gx::CommandRegisters& bank,const gx::BankLog& log,const gx::CommandProcessor::ArrayBindings& arrays,
                       const gx::TargetExtent& extent,const std::uint32_t* body,std::size_t words,bool prelude,unsigned shapes){
    if(!nativeFits(log.used,words))return false;
    // A resync asked for by the consumer needs the whole bank, which is
    // only right with a prelude (nativeFits refuses the other case).
    if(prelude&&resync_.exchange(false))sentValid_=sentExtentValid_=sentArraysValid_=false;
    const std::size_t worst=largestRecord(log.used,words*4);
    static const auto reserveIndex=registerGxNamedProfile("queue.reserve");GxNamedProfileSpan reserveSpan(reserveIndex);
    std::uint32_t* const at=reserve(worst);
    reserveSpan.stop();
    if(!at){++counters_.damaged;return false;}
    std::size_t used=0;
    if(prelude)used=writePrelude(at,bank,log,!sentArraysValid_||sentSetupEpoch_!=bank.vertexSetupEpoch?&arrays:nullptr,extent);
    else if(!sentExtentValid_||std::memcmp(&sentExtent_,&extent,sizeof(extent))){
        at[used]=header(extentRecord,1+extentWords);std::memcpy(at+used+1,&extent,sizeof(extent));used+=1+extentWords;
        sentExtent_=extent;sentExtentValid_=true;
    }
    // The record: its shape count, then the body.
    at[used]=header(nativeRecord,2+words);at[used+1]=shapes;std::memcpy(at+used+2,body,words*sizeof(std::uint32_t));used+=2+words;
    // Its operations change the worker's copy of the bank and bindings.
    tailKnown_=arraysKnown_=arraysModel_=false;
    if(hashing_)[[unlikely]]{
        std::uint32_t h=wordsSum(pictureHash_^shapes,body,words*sizeof(std::uint32_t));
        if(prelude){h=bankSum(bank)^h;h=arraysSum(arrays,h);}
        pictureHash_=h*16777619u;++pictureRecords_;
    }
    head_+=std::uint32_t(used);
    ++counters_.natives;counters_.nativeWords+=words;counters_.queued+=shapes;
    publish();
    return true;
}
bool Queue::pushTape(const gx::CommandRegisters& bank,const gx::BankLog& log,const gx::CommandProcessor::ArrayBindings& arrays,
                     const gx::TargetExtent& extent,const std::uint32_t* body,std::size_t words,unsigned shapes,bool batchStart){
    return emitTape(&bank,&log,&arrays,extent,body,words,shapes,batchStart?0xc0000000u:0u);
}
bool Queue::continueTape(std::uint64_t previous,const gx::TargetExtent& extent,const std::uint32_t* body,std::size_t words,unsigned shapes){
    if(previous!=publication_||resync_.load())return false;
    return emitTape(nullptr,nullptr,nullptr,extent,body,words,shapes,0x40000000u);
}
bool Queue::takeCompletedTape(std::uint64_t previous,gx::CommandProcessor& game){
    // A consumer whose tail equals this publication already finished every
    // callback for the batch. It cannot touch its bank again until the game
    // thread publishes another record. A busy worker keeps running.
    if(!accepting()||stopping_.load()||previous!=publication_||!mirrorProcessor_||
       tail.load(std::memory_order_acquire)!=head_||resync_.load())return false;
    return game.adoptCompletedTape(*mirror_,mirrorArrays(),completedTapeCommands_);
}
bool Queue::emitTape(const gx::CommandRegisters* bank,const gx::BankLog* log,const gx::CommandProcessor::ArrayBindings* arrays,
                     const gx::TargetExtent& extent,const std::uint32_t* body,std::size_t words,unsigned shapes,std::uint32_t batchFlags){
    if(!tapeFits(log?log->used:0,words)||shapes>=0x40000000u)return false;
    if(bank&&resync_.exchange(false))sentValid_=sentExtentValid_=sentArraysValid_=false;
    const std::size_t worst=bank?largestRecord(log->used,words*4):words+3+extentWords;
    static const auto reserveIndex=registerGxNamedProfile("queue.reserve");GxNamedProfileSpan reserveSpan(reserveIndex);
    std::uint32_t* const at=reserve(worst);
    reserveSpan.stop();
    if(!at){++counters_.damaged;return false;}
    if(!bank&&resync_.load())return false;
    // The worker's copy is brought to the game bank of this moment first,
    // as for a shape: the tape's writes start from it.
    std::size_t used=0;
    if(bank)used=writePrelude(at,*bank,*log,!sentArraysValid_||sentSetupEpoch_!=bank->vertexSetupEpoch||(verify_&&!arraysModel_)?arrays:nullptr,extent);
    else if(!sentExtentValid_||std::memcmp(&sentExtent_,&extent,sizeof(extent))){
        at[0]=header(extentRecord,1+extentWords);std::memcpy(at+1,&extent,sizeof(extent));used=1+extentWords;
        sentExtent_=extent;sentExtentValid_=true;
    }
    static const auto restIndex=registerGxNamedProfile("queue.tape");GxNamedProfileSpan restSpan(restIndex);
    at[used]=header(tapeRecord,2+words);at[used+1]=shapes|batchFlags;std::memcpy(at+used+2,body,words*sizeof(std::uint32_t));used+=2+words;
    // Verify mode: its model of the worker's copy does not follow a tape.
    if(verify_){sentValid_=false;arraysKnown_=arraysModel_=false;}
    head_+=std::uint32_t(used);
    restSpan.stop();
    ++counters_.tapes;counters_.tapeWords+=words;counters_.queued+=shapes;
    publish();
    return true;
}
// Consumer: one record. False when there is none.
bool Queue::consumeOne(bool worker){
    const std::uint32_t h=head.load();
    if(tail_==h)return false;
    const std::uint32_t first=ring_[tail_],words=first>>8;
    const std::uint32_t* body=ring_+tail_+1;
    // Measured dump: the record's own work, outside the draws it holds.
    GxQueueRecordScope recordScope;
    static const auto applyIndex=registerGxNamedProfile("queue.apply");GxNamedProfileSpan applySpan(applyIndex);
    bool sound=words>=1&&words<=capacity_-tail_;
    if(sound)switch(Kind(first&0xff)){
    case wrap:tail_=0;tail.store(0);return true;
    case full:
        sound=words==1+gx::bank_layout::words;
        if(sound)std::memcpy(static_cast<void*>(mirror_),body,sizeof(*mirror_));
        break;
    case delta:sound=gx::applyBankDelta(*mirror_,body,words-1);break;
    case extentRecord:
        sound=words==1+extentWords;
        if(sound)std::memcpy(static_cast<void*>(&mirrorExtent_),body,sizeof(mirrorExtent_));
        break;
    case arraysRecord:
        sound=words==1+arraysWords;
        if(sound){
            if(mirrorProcessor_){gx::CommandProcessor::ArrayBindings arrays;std::memcpy(arrays.bytes.data(),body,sizeof(arrays.bytes));mirrorProcessor_->adoptArrays(arrays);}
            else std::memcpy(static_cast<void*>(&mirrorArrays_),body,sizeof(mirrorArrays_));
        }
        break;
    case arraysDelta:{
        sound=words>=2&&body[0]&&body[0]<=0xffffu;
        if(!sound)break;
        const std::uint32_t mask=body[0];
        sound=words==2+std::uint32_t(__builtin_popcount(mask))*slotWords;
        if(!sound)break;
        const std::uint32_t* slot=body+1;
        for(unsigned n=0;n<16;++n)if(mask>>n&1u){
            if(mirrorProcessor_)mirrorProcessor_->adoptArraySlot(n,reinterpret_cast<const std::uint8_t*>(slot));
            else std::memcpy(mirrorArrays_.bytes.data()+n*slotBytes,slot,slotBytes);
            slot+=slotWords;
        }
        break;}
    case nativeRecord:
        sound=mirrorProcessor_&&adapter_.native&&words>=2;
        if(!sound)break;
        applySpan.stop();
        // The packet's operations on the copy of the bank, its shapes drawn
        // in between (Adapter::native).
        adapter_.native(body+1,words-2,*mirrorProcessor_,mirrorExtent_);
        (worker?counters_.drawnByWorker:counters_.drawnByGame)+=body[0];
#if defined(__3DS__)
        if(entry::active())entry::add(worker?entry::workerDraws:entry::otherDraws,body[0]);
#endif
        break;
    case tapeRecord:{
        sound=mirrorProcessor_&&adapter_.tape&&words>=2;
        if(!sound)break;
        applySpan.stop();
        // The kept packet's writes on the copy of the bank, its shapes drawn
        // in between (Adapter::tape).
        const bool handedOff=(body[0]&0x40000000u)!=0;
        const auto before=handedOff?mirrorProcessor_->statistics().commands:0;
        sound=adapter_.tape(body+1,words-2,*mirrorProcessor_,mirrorExtent_);
        if(handedOff){
            if(body[0]&0x80000000u)completedTapeCommands_=0;
            completedTapeCommands_+=mirrorProcessor_->statistics().commands-before;
        }
        (worker?counters_.drawnByWorker:counters_.drawnByGame)+=body[0]&0x3fffffffu;
#if defined(__3DS__)
        if(entry::active())entry::add(worker?entry::workerDraws:entry::otherDraws,body[0]&0x3fffffffu);
#endif
        break;}
    case shapeRecord:{
        sound=words>=1+shapeWords;
        if(!sound)break;
        QueuedShape shape;std::memcpy(static_cast<void*>(&shape),body,sizeof(shape));
        // A copied run lies behind the record.
        const std::size_t copiedWords=words-1-shapeWords;
        sound=copiedWords?!shape.list&&(shape.listBytes+3u)/4==copiedWords:true;
        if(!sound)break;
        if(copiedWords)shape.list=body+shapeWords;
        if(verify_&&shape.bankSum!=arraysSum(mirrorArrays(),bankSum(*mirror_)))++counters_.sumMismatches;
        applySpan.stop();
        consumerRun_=copiedWords!=0;
        adapter_.draw(shape,*mirror_,mirrorArrays(),mirrorExtent_);
        consumerRun_=false;
        ++(worker?counters_.drawnByWorker:counters_.drawnByGame);
#if defined(__3DS__)
        if(entry::active())entry::add(worker?entry::workerDraws:entry::otherDraws,1);
#endif
        break;}
    default:sound=false;break;
    }
    if(!sound){
        // Never seen; if a record is ever unreadable, what is queued is given
        // up (those shapes are missing from one picture) and the producer
        // sends the whole bank again.
        ++counters_.damaged;resync_.store(true);tail_=h;tail.store(h);return false;
    }
    tail_+=words;tail.store(tail_);++counters_.records;
    return true;
}
// Game thread: every queued shape drawn, the GPU back with the game thread.
void Queue::waitForPictureWorker(unsigned budgetMicroseconds){
    if(mode_!=Mode::threaded||!platform_.now||tail.load(std::memory_order_acquire)==head_)return;
    // The producer has closed the picture. Keep the render owner and its
    // command state on the worker while it finishes the published records.
    const auto start=platform_.now();
#if defined(__3DS__)
    const auto entryWait=entry::spanOpen();
    const auto entryStart=entryWait.on?gxProfileTick():0;
#endif
    pictureWaiting_.store(true,std::memory_order_release);
    if(workerSleeping_.load())platform_.wakeWorker();
    while(tail.load(std::memory_order_acquire)!=head_&&platform_.now()-start<budgetMicroseconds)
        platform_.waitForWorker(1000);
    pictureWaiting_.store(false,std::memory_order_release);
    counters_.waitMicrosBy[unsigned(SyncCause::frameEnd)]+=platform_.now()-start;
#if defined(__3DS__)
    if(entryWait.on)entry::spanClose(entryWait,entry::partSyncWait,gxProfileTick()-entryStart);
#endif
}
void Queue::drain(SyncCause cause,std::size_t room){
    ++counters_.syncs;++counters_.syncsBy[unsigned(cause)];
    const std::uint64_t began=platform_.now?platform_.now():0;
#if defined(__3DS__)
    // Entry window (entry_window.hpp): the wait for the worker and the draws the
    // game thread makes in its place are spans of their own in the exclusive table.
    if(entry::active())entry::add(entry::syncs,1);
    const auto entryWait=entry::spanOpen();const std::uint64_t entryBegan=entryWait.on?gxProfileTick():0;
#endif
    const bool ending=overlapping_.load(std::memory_order_relaxed)&&!room;
    const auto byGameBefore=counters_.drawnByGame;
    if(ending){
        ++counters_.overlapEndsBy[unsigned(cause)];
        if(cause==SyncCause::frameEnd&&tail.load(std::memory_order_acquire)==head_)++counters_.overlapsFinished;
    }
    if(mode_==Mode::threaded){
        // A worker that drew the last shape of an overlap may be submitting
        // (Platform::drained) with the GPU: no new submission once the notice
        // is down, and the one under way ends first (see run()).
        drainNotice_.store(false);
        while(drainedBusy_.load())platform_.waitForWorker(200);
        if(tail.load(std::memory_order_acquire)!=head_){
            // The worker is not through: it stops between two records and the
            // game thread draws the rest (see the rules in gx_worker.hpp).
            park_.store(parkAsked);
            if(workerSleeping_.load())platform_.wakeWorker();
            bool slept=false,urgent=false;std::uint64_t began=0;
            // A cheap look first, without a barrier per round: a worker that
            // is drawing parks within a shape.
            for(unsigned spins=0;spins<parkSpinRounds&&park_.load(std::memory_order_relaxed)!=parked;++spins){}
            // The acquire load that ends the wait makes what the worker wrote
            // before it parked (its place in the ring, the mirror, the
            // counters) visible here; a relaxed one does not (on the console
            // either: the ARM11 orders nothing on its own).
            while(park_.load(std::memory_order_acquire)!=parked){
                if(!urgent&&platform_.workerUrgent){platform_.workerUrgent(true);urgent=true;}
                gameWaiting_.store(true);
                if(park_.load()!=parked){platform_.waitForWorker(1000);slept=true;}
                gameWaiting_.store(false);
                // A shape takes microseconds to a few milliseconds.
                if(platform_.now&&platform_.workerStuck){
                    const auto now=platform_.now();
                    if(!began)began=now;
                    else if(now-began>stuckMicroseconds)platform_.workerStuck();
                }
            }
            if(slept)++counters_.parkWaits;
            if(urgent)platform_.workerUrgent(false);
        }
    }
    if(platform_.gpuToGame)platform_.gpuToGame();
    const std::uint64_t parkedAt=platform_.now?platform_.now():0;
#if defined(__3DS__)
    const std::uint64_t entryParked=entryWait.on?gxProfileTick():0;
    if(entryWait.on)entry::spanClose(entryWait,entry::partSyncWait,entryParked-entryBegan);
    const auto entryTake=entry::spanOpen();
#endif
    if(tail.load()!=head_){
        ++counters_.takeovers;++counters_.takeoversBy[unsigned(cause)];
#if defined(__3DS__)
        if(entry::active())entry::add(entry::takeovers,1);
#endif
        Consuming scope(consumer_);
        // The worker's place in the ring, its copy of the bank and of the
        // bindings: it wrote them before it parked.
        if(room){
            // Only until the record fits (the worker is behind by a whole
            // ring): the rest stays the worker's.
            ++counters_.partialDrains;
            while(!roomFor(room)&&consumeOne(false)){}
        }else while(consumeOne(false)){}
    }
#if defined(__3DS__)
    if(entryTake.on)entry::spanClose(entryTake,entry::partSyncTakeover,gxProfileTick()-entryParked);
#endif
    if(platform_.now){
        counters_.waitMicrosBy[unsigned(cause)]+=parkedAt-began;
        counters_.takeoverMicrosBy[unsigned(cause)]+=platform_.now()-parkedAt;
    }
    if(room&&tail.load()!=head_){
        // Records are left: the worker draws them, with the GPU. The release
        // store of park_ hands it the place in the ring, the copy of the bank
        // and the bindings this thread advanced (as at the end of a sync).
        if(platform_.gpuToWorker)platform_.gpuToWorker();
        park_.store(running);
        return;
    }
    if(ending)counters_.overlapShapesByGame+=counters_.drawnByGame-byGameBefore;
    overlapping_.store(false,std::memory_order_relaxed);drainNotice_.store(false,std::memory_order_relaxed);
    owned_.store(false);
    // The worker goes on with the next shape queued (it may sleep until then).
    if(mode_==Mode::threaded)park_.store(running);
}
void Queue::run(){
    consumer_=true;
    while(!stopping_.load(std::memory_order_acquire)){
        std::uint32_t asked=parkAsked;
        if(park_.load()!=running){
            // Between two records: the game thread takes the queue from here
            // and gives it back by setting the state to running.
            if(park_.compare_exchange_strong(asked,parked)&&gameWaiting_.load())platform_.workerProgress();
            // The game thread hands the queue back when it has drawn the
            // rest. Any state but parked ends the look: the game thread may
            // hand the queue back and ask for it again before this loop sees
            // `running` (it then waits for `parked`, set at the top).
            bool back=false;
            for(unsigned n=0;!back&&n<spinRounds;++n)
                back=park_.load(std::memory_order_relaxed)!=parked||stopping_.load(std::memory_order_relaxed);
            if(back)continue;
            workerSleeping_.store(true);
            if(park_.load()!=running&&!stopping_.load())platform_.workerIdle(2000);
            workerSleeping_.store(false);
            continue;
        }
        if(consumeOne(true))continue;
        // The painter ended and this was its last shape (beginOverlap): the
        // GPU is still this thread's, let it start on what was drawn.
        // drainedBusy_ goes up before the notice is taken (both sequentially
        // consistent): a drain() that cleared the notice and then saw the
        // flag down knows this thread will not touch the GPU (drain waits
        // while it is up).
        if(drainNotice_.load(std::memory_order_relaxed)){
            drainedBusy_.store(true);
            if(drainNotice_.exchange(false)&&platform_.drained)platform_.drained();
            drainedBusy_.store(false);
            continue;
        }
        if(pictureWaiting_.exchange(false,std::memory_order_acq_rel))platform_.workerProgress();
        // Nothing queued. The game thread queues a shape every 100 to 300
        // microseconds while it walks a list: look again for a moment before
        // sleeping (a sleep and its wake-up are two system calls).
        bool more=false;
        for(unsigned n=0;!more&&n<spinRounds;++n)
            more=head.load(std::memory_order_relaxed)!=tail_||park_.load(std::memory_order_relaxed)!=running||stopping_.load(std::memory_order_relaxed)||
                 drainNotice_.load(std::memory_order_relaxed)||pictureWaiting_.load(std::memory_order_relaxed);
        if(more)continue;
        workerSleeping_.store(true);
        if(head.load()==tail_&&park_.load()==running&&!stopping_.load()&&!drainNotice_.load()&&!pictureWaiting_.load())platform_.workerIdle(2000);
        workerSleeping_.store(false);
    }
}
void Queue::stop(){
    stopping_.store(true);
    if(mode_==Mode::threaded)platform_.wakeWorker();
}
}
