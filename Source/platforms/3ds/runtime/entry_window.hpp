#pragma once
// Entry window telemetry (Alpha 28): the first painted pictures after a scene
// or room entry, measured with the profiler already armed.
//
// Alpha 27 physical dumps: the picture after a transition paints 167 draws in
// 306 ms (F_SP103 -> F_SP104, frame 3819) or 212 in 325 ms (frame 6171, the
// village), the GPU idle behind it, and the log could not say whether the
// time was geometry setup, texture conversion, texture upload, the second core
// or a wait. The detailed profiles ran on a button press, after the picture.
//
// This window opens by itself when the zone is released (scene_transition.cpp;
// with transition-hold-off.txt, at the stage change) or at a room change, and
// closes at a bounded number of pictures. Only while it is open do the profile
// scopes (gx_profile.hpp) and the worker's sync keep exclusive time; outside it
// the cost is one load and a test. The result is a few lines in log.txt, no
// file of its own.
//
// Attribution, without counting a span twice:
//   * main: the game thread's picture cut at seven marks, in order, so the
//     segments add up to the loop time (rest = what no mark reaches).
//   * game: every profile scope on the game thread keeps its EXCLUSIVE time,
//     the time of scopes inside it taken out, as are the worker's sync wait
//     and the draws the game thread makes in its place. Scoped parts plus
//     `unscoped` equal the loop time.
//   * bg: the same parts on the other threads (the second-core worker, the
//     second painter's front thread). They run in parallel with the loop and
//     are never added to it.
//   * gpu, sync, tex lines: the platform's own counters. Waits there are
//     subsets of main segments, not extra time.
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace dusk::native {
struct FrameTelemetryInput;
}

namespace dusk::native::entry {
// GxProfilePart has 22 values (gx_profile.hpp asserts it fits below the two
// extra parts the worker's sync adds).
inline constexpr unsigned partCount=24,partSyncWait=22,partSyncTakeover=23,maxDepth=12;
inline constexpr const char* partName[partCount]={"cmd","tex","dec","vtx","sub","gpuwait","strm","copy","enc","vdec","vxf","vlit","vfog",
    "paint","upd","draw","aval","vrig","vcpu","vpos","fconv","fflush","syncwait","syncdraw"};

// ---- Exclusive time of nested scopes ----
// The scopes open on one thread nest; each keeps the time of the scopes that
// ended inside it so it can charge itself the rest.
struct Stack {
    std::array<std::uint32_t,maxDepth+1> child{};
    unsigned depth{};
    bool gameThread{};
    bool push(){if(depth>=maxDepth)return false;child[++depth]=0;return true;}
    // The scope's exclusive ticks; the whole of it counts as a child of its parent.
    std::uint32_t pop(std::uint32_t elapsed){
        const std::uint32_t inner=std::min(elapsed,child[depth]);
        --depth;child[depth]+=elapsed;return elapsed-inner;
    }
};
// [0] the game thread, [1] every other thread.
struct Table {
    std::array<std::array<std::uint32_t,partCount>,2> ticks{},calls{};
};
inline std::atomic_bool windowOn{};
inline bool active(){return windowOn.load(std::memory_order_relaxed);}
inline thread_local Stack stack{};
inline Table table{};
inline void add(std::uint32_t& dst,std::uint32_t value){
    std::atomic_ref<std::uint32_t>(dst).fetch_add(value,std::memory_order_relaxed);
}
inline std::uint32_t read(std::uint32_t& src){
    return std::atomic_ref<std::uint32_t>(src).load(std::memory_order_relaxed);
}
inline Table snapshotTable(){
    Table t;
    for(unsigned row=0;row<2;++row)for(unsigned part=0;part<partCount;++part){
        t.ticks[row][part]=read(table.ticks[row][part]);
        t.calls[row][part]=read(table.calls[row][part]);
    }
    return t;
}
inline std::uint32_t decodedBytes{},evictions{},workerDraws{},otherDraws{},syncs{},takeovers{};
inline std::array<std::uint32_t,2> indirectStatsTicks{},indirectStatsCalls{};

// Ticks are 32 bit: a picture is far below 16 s, and the reader takes deltas.
inline void scopeEnd(Stack& local,unsigned part,std::uint64_t elapsed){
    const unsigned cls=local.gameThread?0:1;
    add(table.ticks[cls][part],local.pop(std::uint32_t(elapsed)));add(table.calls[cls][part],1);
}
inline void scopeEnd(unsigned part,std::uint64_t elapsed){scopeEnd(stack,part,elapsed);}
// A span that is not a scope but ended with a known length on the game thread
// (the worker's sync): open before it, close after it. What scopes charged
// inside the span stays theirs; the rest is the span's own and is charged to
// `part`, then counted as the parent's child.
struct SpanMark {std::uint32_t child{};bool on{};};
inline SpanMark spanOpen(){
    if(!active())return {};
    const auto& local=stack;
    if(!local.gameThread)return {};
    return {local.child[local.depth],true};
}
inline void spanClose(const SpanMark& mark,unsigned part,std::uint64_t elapsed){
    if(!mark.on)return;
    auto& local=stack;
    const std::uint32_t whole=std::uint32_t(elapsed),inner=std::min(whole,local.child[local.depth]-mark.child),own=whole-inner;
    add(table.ticks[0][part],own);add(table.calls[0][part],1);local.child[local.depth]+=own;
}

// ---- One picture ----
enum Segment:unsigned {segPace,segGpuBegin,segSetup,segExec,segJoin,segFinish,segGpuEnd,segRest,segCount};
inline constexpr const char* segmentName[segCount]={"pace","gbegin","setup","exec","join","finish","gend","rest"};
struct Picture {
    std::uint32_t frame{},index{};
    char stage[9]{};
    std::int8_t room{};
    bool partial{},warming{};
    std::uint8_t ticks{};
    std::uint16_t draws{};
    float loop{},audioCall{};
    std::array<float,segCount> seg{};
    std::array<float,partCount> game{},bg{};
    float unscoped{};
    float gpuBegin{},gpuEnd{},gpuComplete{},gpuPresent{},gpuTail{},gpuBusy{},gpuIdle{},gpuLongest{};
    std::uint32_t gpuJobs{},chunks{},completes{},reclaims{};
    std::uint32_t syncs{},takeovers{},drawnByWorker{},drawnByGame{};
    std::uint32_t binds{},conversions{},evictions{};
    float decodedKb{};
    // Fills `rest` and `unscoped` from the other values.
    void close(){
        float marked=0,scoped=0;
        for(unsigned s=0;s<segRest;++s)marked+=seg[s];
        for(const float g:game)scoped+=g;
        seg[segRest]=std::max(0.0f,loop-marked);unscoped=std::max(0.0f,loop-scoped);
    }
};

// ---- The window ----
struct Config {
    unsigned maxPictures=120,quietAfterSpike=8,settledPictures=40,settledQuiet=20,keepFirstDrawn=2,keepWorst=6;
    float maxMs=8000,quietMs=50,spikeMs=80;
};
inline constexpr unsigned rankedCapacity=8,keptCapacity=rankedCapacity+1;
struct Totals {
    std::array<float,segCount> seg{};
    std::array<float,partCount> game{},bg{};
    float loop{},unscoped{};
};
enum class Close:unsigned {none,settled,afterSpike,cap,rearmed,shutdown};
inline const char* closeName(Close reason){
    switch(reason){case Close::settled:return "settled";case Close::afterSpike:return "after-spike";
        case Close::cap:return "cap";case Close::rearmed:return "rearmed";case Close::shutdown:return "shutdown";default:return "open";}
}
class Window {
public:
    explicit Window(Config config={}):config_(config){}
    bool open()const{return open_;}
    unsigned id()const{return id_;}
    void arm(unsigned id,const char* reason,float holdMs,bool curtain){
        *this=Window(config_);
        open_=true;id_=id;holdMs_=holdMs;curtain_=curtain;
        std::snprintf(reason_,sizeof(reason_),"%s",reason?reason:"");
    }
    // Takes the picture; true when the window closes with it.
    bool add(const Picture& p){
        if(!open_)return false;
        ++pictures_;spanMs_+=p.loop;
        totals_.loop+=p.loop;totals_.unscoped+=p.unscoped;
        for(unsigned n=0;n<segCount;++n)totals_.seg[n]+=p.seg[n];
        for(unsigned n=0;n<partCount;++n){totals_.game[n]+=p.game[n];totals_.bg[n]+=p.bg[n];}
        const bool quiet=p.loop<=config_.quietMs,spike=p.loop>=config_.spikeMs;
        if(!quiet&&p.draws&&!p.partial&&!haveSlow_){firstSlow_=p;haveSlow_=true;}
        quietRun_=quiet?quietRun_+1:0;
        if(spike){++spikes_;sinceSpike_=0;}else if(spikes_)++sinceSpike_;
        if(p.loop>worst_){worst_=p.loop;worstFrame_=p.frame;}
        if(p.draws>0&&!p.partial&&firstDrawn_<config_.keepFirstDrawn){
            if(!firstDrawFrame_)firstDrawFrame_=p.frame;
            ++firstDrawn_;keep(p);
        }else if(spike)keepWorst(p);
        if(pictures_>=config_.maxPictures||spanMs_>=config_.maxMs)return finish(Close::cap);
        if(spikes_&&quietRun_>=config_.quietAfterSpike&&sinceSpike_>=config_.quietAfterSpike)return finish(Close::afterSpike);
        if(!spikes_&&pictures_>=config_.settledPictures&&quietRun_>=config_.settledQuiet)return finish(Close::settled);
        return false;
    }
    // Ends the window early (another one is armed); returns false if it was closed.
    bool abandon(Close reason=Close::rearmed){return open_?finish(reason),true:false;}
    Close reason()const{return closeReason_;}
    const char* armReason()const{return reason_;}
    float holdMs()const{return holdMs_;}
    bool curtain()const{return curtain_;}
    unsigned pictures()const{return pictures_;}
    unsigned spikes()const{return spikes_;}
    float spanMs()const{return spanMs_;}
    float worst()const{return worst_;}
    std::uint32_t worstFrame()const{return worstFrame_;}
    std::uint32_t firstDrawFrame()const{return firstDrawFrame_;}
    unsigned firstSlowFrame()const{return haveSlow_?firstSlow_.frame:0;}
    const Totals& totals()const{return totals_;}
    // The kept pictures, oldest first.
    unsigned kept(const Picture** out)const{
        unsigned n=0;
        for(unsigned i=0;i<keptCount_;++i)out[n++]=&kept_[i];
        if(haveSlow_&&std::none_of(out,out+n,[this](const Picture* p){return p->frame==firstSlow_.frame;}))out[n++]=&firstSlow_;
        std::sort(out,out+n,[](const Picture* a,const Picture* b){return a->frame<b->frame;});
        return n;
    }
private:
    bool finish(Close reason){open_=false;closeReason_=reason;return true;}
    // The first drawn pictures are pinned; spikes fill the rest, the cheapest of them replaced.
    void keep(const Picture& p){if(keptCount_<rankedCapacity){pinned_[keptCount_]=true;kept_[keptCount_++]=p;}}
    void keepWorst(const Picture& p){
        const unsigned limit=std::min(config_.keepFirstDrawn+config_.keepWorst,rankedCapacity);
        if(keptCount_<limit){pinned_[keptCount_]=false;kept_[keptCount_++]=p;return;}
        int slot=-1;
        for(unsigned i=0;i<keptCount_;++i){
            if(pinned_[i])continue;
            if(slot<0||kept_[i].loop<kept_[unsigned(slot)].loop)slot=int(i);
        }
        if(slot>=0&&p.loop>kept_[unsigned(slot)].loop)kept_[unsigned(slot)]=p;
    }
    Config config_;
    bool open_{},curtain_{};
    unsigned id_{},pictures_{},spikes_{},sinceSpike_{},quietRun_{},firstDrawn_{};
    float holdMs_{},spanMs_{},worst_{};
    std::uint32_t worstFrame_{},firstDrawFrame_{};
    char reason_[16]{};
    Close closeReason_{Close::none};
    Totals totals_{};
    bool haveSlow_{};
    Picture firstSlow_{};
    std::array<Picture,rankedCapacity> kept_{};
    std::array<bool,rankedCapacity> pinned_{};
    unsigned keptCount_{};
};

// ---- Text ----
// Lines for the log (OSReport cuts at 256 characters): items are added to a
// line that starts with `prefix`; a full line is emitted and the next one
// starts with the same prefix, so each line names its window and picture.
template<class Emit> class Lines {
public:
    Lines(Emit emit,const char* prefix):emit_(emit){std::snprintf(prefix_,sizeof(prefix_),"%s",prefix);restart();}
    void item(const char* format,...) __attribute__((format(printf,2,3))){
        char piece[64];
        va_list args;va_start(args,format);
        const int length=std::vsnprintf(piece,sizeof(piece),format,args);
        va_end(args);
        if(length<=0)return;
        const unsigned size=unsigned(std::min<int>(length,int(sizeof(piece))-1));
        if(used_+1+size>=sizeof(text_)){flush();}
        text_[used_++]=' ';std::memcpy(text_+used_,piece,size);used_+=size;text_[used_]=0;
    }
    void flush(){if(used_>prefixLength_)emit_(text_);restart();}
    ~Lines(){flush();}
private:
    void restart(){used_=prefixLength_=unsigned(std::snprintf(text_,sizeof(text_),"%s",prefix_));}
    Emit emit_;
    char prefix_[128]{},text_[232]{};
    unsigned used_{},prefixLength_{};
};
inline constexpr float visibleMs=0.005f;
template<class Emit> void formatParts(const std::array<float,partCount>& parts,Lines<Emit>& line){
    for(unsigned n=0;n<partCount;++n)if(parts[n]>=visibleMs)line.item("%s=%.2f",partName[n],double(parts[n]));
}
template<class Emit> void formatPicture(unsigned window,const Picture& p,Emit emit){
    char prefix[128];
    {
        const char* flags=p.partial&&p.warming?"pw":p.partial?"p":p.warming?"w":"-";
        std::snprintf(prefix,sizeof(prefix),"Native entry pic w=%u n=%u f=%lu %.8s/%d fl=%s t=%u d=%u loop=%.2f | main:",window,p.index,
            static_cast<unsigned long>(p.frame),p.stage,int(p.room),flags,unsigned(p.ticks),unsigned(p.draws),double(p.loop));
        Lines<Emit> line(emit,prefix);
        for(unsigned s=0;s<segCount;++s)line.item("%s=%.2f",segmentName[s],double(p.seg[s]));
        line.item("| audioCallInExec=%.2f",double(p.audioCall));
    }
    {
        std::snprintf(prefix,sizeof(prefix),"Native entry game w=%u f=%lu (exclusive; with unscoped = loop):",window,static_cast<unsigned long>(p.frame));
        Lines<Emit> line(emit,prefix);
        line.item("unscoped=%.2f",double(p.unscoped));
        formatParts(p.game,line);
    }
    {
        std::snprintf(prefix,sizeof(prefix),"Native entry bg w=%u f=%lu (other threads, parallel, not in loop):",window,static_cast<unsigned long>(p.frame));
        Lines<Emit> line(emit,prefix);
        formatParts(p.bg,line);
    }
    {
        std::snprintf(prefix,sizeof(prefix),"Native entry gpu w=%u f=%lu (waits are subsets of main):",window,static_cast<unsigned long>(p.frame));
        Lines<Emit> line(emit,prefix);
        line.item("begin=%.2f",double(p.gpuBegin));line.item("end=%.2f",double(p.gpuEnd));
        line.item("complete=%.2f",double(p.gpuComplete));line.item("present=%.2f",double(p.gpuPresent));
        line.item("tail=%.2f",double(p.gpuTail));line.item("busy=%.2f",double(p.gpuBusy));line.item("idle=%.2f",double(p.gpuIdle));
        line.item("longest=%.2f",double(p.gpuLongest));line.item("jobs=%lu",static_cast<unsigned long>(p.gpuJobs));
        line.item("chunks=%lu",static_cast<unsigned long>(p.chunks));line.item("completes=%lu",static_cast<unsigned long>(p.completes));
        line.item("reclaims=%lu",static_cast<unsigned long>(p.reclaims));
        line.item("| sync=%lu",static_cast<unsigned long>(p.syncs));line.item("takeovers=%lu",static_cast<unsigned long>(p.takeovers));
        line.item("by_worker=%lu",static_cast<unsigned long>(p.drawnByWorker));line.item("by_game=%lu",static_cast<unsigned long>(p.drawnByGame));
        line.item("| tex binds=%lu",static_cast<unsigned long>(p.binds));line.item("conv=%lu",static_cast<unsigned long>(p.conversions));
        line.item("kb=%.0f",double(p.decodedKb));line.item("evict=%lu",static_cast<unsigned long>(p.evictions));
    }
}
template<class Emit> void formatSummary(const Window& w,unsigned printed,const char* stage,int room,Emit emit){
    char prefix[128];
    {
        std::snprintf(prefix,sizeof(prefix),"Native entry window %u end:",w.id());
        Lines<Emit> line(emit,prefix);
        line.item("reason=%s",closeName(w.reason()));line.item("armed=%s",w.armReason());line.item("stage=%.8s/%d",stage?stage:"",room);
        line.item("pictures=%u",w.pictures());line.item("span_ms=%.0f",double(w.spanMs()));line.item("spikes=%u",w.spikes());
        line.item("worst=%.2f@%lu",double(w.worst()),static_cast<unsigned long>(w.worstFrame()));
        line.item("first_draw_f=%lu",static_cast<unsigned long>(w.firstDrawFrame()));line.item("first_slow_f=%u",w.firstSlowFrame());line.item("printed=%u",printed);
    }
    const auto& t=w.totals();
    {
        std::snprintf(prefix,sizeof(prefix),"Native entry window %u totals main (ms over all pictures):",w.id());
        Lines<Emit> line(emit,prefix);
        line.item("loop=%.1f",double(t.loop));
        for(unsigned s=0;s<segCount;++s)line.item("%s=%.1f",segmentName[s],double(t.seg[s]));
    }
    {
        std::snprintf(prefix,sizeof(prefix),"Native entry window %u totals game:",w.id());
        Lines<Emit> line(emit,prefix);
        line.item("unscoped=%.1f",double(t.unscoped));
        for(unsigned n=0;n<partCount;++n)if(t.game[n]>=0.05f)line.item("%s=%.1f",partName[n],double(t.game[n]));
    }
    {
        std::snprintf(prefix,sizeof(prefix),"Native entry window %u totals bg:",w.id());
        Lines<Emit> line(emit,prefix);
        for(unsigned n=0;n<partCount;++n)if(t.bg[n]>=0.05f)line.item("%s=%.1f",partName[n],double(t.bg[n]));
    }
}

// ---- Console side (entry_window.cpp) ----
// The game thread marks itself once, before its loop: the exclusive table
// splits its scopes from the other threads' by this.
inline void markGameThread(){stack.gameThread=true;}
// Opens a window now (the zone was released, or the room changed). A window
// still open is closed first. `curtain`: a fade hides the first pictures.
void finishEntryOnShutdown();
void armEntryWindow(const char* reason,float holdMs,bool curtain);
// Game thread, the stage or room the picture runs in (called once per
// picture, window or not): arms a window at a room change, and at a stage
// change when the transition hold is off (the hold arms its own).
void entryObserveScene(const char* stage,int room,bool holdEnabled,bool transitionIdle);
// Game thread, at the top of each picture; `loopStart` is its first tick.
void entryPictureBeginSlow(std::uint64_t loopStart);
void entryMarkSlow(unsigned segment);
// Game thread, after the picture's telemetry sample was filled.
void entryPictureEndSlow(const FrameTelemetryInput& sample,bool warming,std::uint64_t audioTicks);
inline void entryPictureBegin(std::uint64_t loopStart){if(active())[[unlikely]]entryPictureBeginSlow(loopStart);}
inline void entryMark(Segment segment){if(active())[[unlikely]]entryMarkSlow(segment);}
inline void entryPictureEnd(const FrameTelemetryInput& sample,bool warming,std::uint64_t audioTicks){if(active())[[unlikely]]entryPictureEndSlow(sample,warming,audioTicks);}
}
