#pragma once
// hudchange's decisions (hud_tape.hpp), apart from the console: what the HUD
// pass is keyed on, when its tape may be run instead of the pass and when the
// pass is recorded. hud_tape_ctru.cpp drives it on the console (with the
// statistics, the verify mode and the logs); tests/hud_change_property_test.cpp
// drives it on the host against a HUD that is drawn in every picture.
//
// The rule: a pass is replayed only when the bytes it read when it was last
// recorded hash (with the words and objects given before the pass) to the
// key of a recording whose draw was pure: the hash after that draw equals the
// hash before it over the same list, and nothing it drew was left out of the
// list. Then the draw now would read the same bytes, draw the same and change
// nothing, so its tape gives the same picture and skipping it skips no change.
#include "hud_tape.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace dusk::native::hudchange {
// Two lanes. b is linear (rotate, xor); a multiplies, so that no pattern of
// changed bits cancels in both. With two linear lanes (a added rotated by 5,
// b xored rotated by 13: 4x5 = 4x13 mod 32) bit x of one word and bit x+20 of
// the fourth word after it cancelled in both lanes: the property test found
// a HUD replayed stale after two flags changed (seed 168).
struct Sum {std::uint32_t a=2166136261u,b=0x9e3779b9u;};
constexpr std::uint32_t sumMultiplier=0x9e3779b1u;
inline void mixWord(Sum& s,std::uint32_t w){s.a=(((s.a<<5)|(s.a>>27))^w)*sumMultiplier;s.b=((s.b<<13)|(s.b>>19))^w;}
inline void mixBytes(Sum& s,const void* data,std::size_t size){
    const auto* bytes=static_cast<const std::uint8_t*>(data);
    std::size_t i=0;
    std::uint32_t a=s.a,b=s.b;
    if((reinterpret_cast<std::uintptr_t>(bytes)&3u)==0){
        const auto* words=reinterpret_cast<const std::uint32_t*>(bytes);
        const std::size_t count=size/4;
        #pragma GCC unroll 4
        for(std::size_t n=0;n<count;++n){const std::uint32_t w=words[n];a=(((a<<5)|(a>>27))^w)*sumMultiplier;b=((b<<13)|(b>>19))^w;}
        i=count*4;
    }else{
        for(;i+4<=size;i+=4){std::uint32_t w;std::memcpy(&w,bytes+i,4);a=(((a<<5)|(a>>27))^w)*sumMultiplier;b=((b<<13)|(b>>19))^w;}
    }
    s.a=a;s.b=b;
    std::uint32_t tail=std::uint32_t(size)<<24;
    for(unsigned shift=0;i<size;++i,shift+=8)tail^=std::uint32_t(bytes[i])<<shift;
    mixWord(s,tail);
}
inline std::uint64_t finishSum(const Sum& s){
    std::uint32_t x=s.a^((s.b<<16)|(s.b>>16));
    x^=x>>16;x*=0x85ebca6bu;x^=x>>13;x*=0xc2b2ae35u;x^=x>>16;
    std::uint32_t y=s.b+s.a*0x9e3779b1u;
    y^=y>>15;y*=0x2c1b3c6du;y^=y>>12;y*=0x297a2d39u;y^=y>>15;
    return (std::uint64_t(x)<<32)|y;
}
// Sorted by address, overlapping and touching regions joined.
inline unsigned mergeRegions(HudChangeRegion* regions,unsigned count){
    std::sort(regions,regions+count,[](const HudChangeRegion& l,const HudChangeRegion& r){
        return reinterpret_cast<std::uintptr_t>(l.data)<reinterpret_cast<std::uintptr_t>(r.data);});
    unsigned out=0;
    for(unsigned n=0;n<count;++n){
        const auto at=reinterpret_cast<std::uintptr_t>(regions[n].data);
        if(out){
            auto& last=regions[out-1];
            const std::uintptr_t lastAt=reinterpret_cast<std::uintptr_t>(last.data),lastEnd=lastAt+last.bytes;
            if(at<=lastEnd){
                const std::uintptr_t end=std::max<std::uintptr_t>(lastEnd,at+regions[n].bytes);
                last.bytes=std::uint32_t(end-lastAt);continue;
            }
        }
        regions[out++]=regions[n];
    }
    return out;
}
inline std::uint64_t listSum(const HudChangeRegion* regions,unsigned count){
    Sum s;mixWord(s,count);
    for(unsigned n=0;n<count;++n){mixWord(s,std::uint32_t(reinterpret_cast<std::uintptr_t>(regions[n].data)));mixWord(s,regions[n].bytes);}
    return finishSum(s);
}
// The GX mode words no pane sets, as the retained screens' measure takes them
// (J2DScreen.cpp nativeMeasureAmbient). Before C5 this was the whole of the
// key's GX part. Registers: gx::CommandRegisters (or a bank with its members).
template<class Registers> std::uint64_t gxModeSum(const Registers& r){
    Sum s;
    auto bp=[&](unsigned reg){mixWord(s,r.bpValid[reg]?r.bp[reg]:0xa5000000u|reg);};
    auto xf=[&](unsigned at){mixWord(s,r.xfValid[at]?r.xf[at]:0x5a000000u|at);};
    bp(0x00);
    for(unsigned reg=0x20;reg<=0x27;++reg)bp(reg);
    for(unsigned reg=0x40;reg<=0x45;++reg)bp(reg);
    bp(0x59);
    const bool fog=r.bpValid[0xf1]&&((r.bp[0xf1]>>21)&7)!=0;
    if(fog||!r.bpValid[0xf1]){for(unsigned reg=0xee;reg<=0xf2;++reg)bp(reg);}else mixWord(s,0xf1f1f1f1u);
    bp(0xf3);
    xf(0x1005);
    for(unsigned at=0x101a;at<=0x1026;++at)xf(at);
    mixWord(s,r.bpMask);
    return finishSum(s);
}
// C5 (protocol J29, docs/INVARIANTS.md I-HUD-17): what the pass draws from
// outside the listed bytes, the words and the objects. The console verify
// (b1203f-verify, case 90: checks=547 mismatches=188) recorded other words
// than the key's recording under an equal key; the key now holds, besides the
// GX modes above:
//  - bank: gx::screenBankKey of the bank before the pass (every register word
//    but the XF matrix memory). The pass's draws read words no pane sets (TEV
//    colours, konstant selections, channel colours, CP words) that the GX
//    modes leave out; the retained screens inside the pass are keyed on this
//    bank (P42), and the bank words a keyed replay applies (P37) are exact only
//    over the bank they were collected on;
//  - registrations: gx::textureRegistrationSerial. A texture registered or
//    registered again changes the address its bind writes into the words (the
//    retained screens' fingerprint mixes the handle; the bytes listed here do
//    not hold it).
struct Surroundings {std::uint64_t gxModes{},bank{},registrations{};};
inline std::uint64_t surroundingsSum(const Surroundings& in){
    Sum s;
    for(const std::uint64_t v:{in.gxModes,in.bank,in.registrations}){mixWord(s,std::uint32_t(v));mixWord(s,std::uint32_t(v>>32));}
    return finishSum(s);
}
// Verify mode (hud_tape_ctru.cpp checkPending): a recording made instead of a
// replay is compared with the key's recording. Each normalised recording
// publishes its sum when it was kept, or that it was not kept (refused: span,
// state, geometry, size; or never started on the drawing side). A recording
// that was not kept leaves no tape, so no replay could follow from it: the
// check is counted apart (notKept), not late. Before C5 a refused recording
// published nothing and every such check was counted late after 12 pictures
// (case 90: late=77 with refused span=135, dropped=35). A check is queued only
// when the key's tape is still held (the replay would have run: tapeHeld).
struct RecordingNote {bool seen{},kept{};std::uint32_t sum{};};
enum class Check : std::uint8_t {equal,mismatch,notKept,waiting,late};
constexpr std::uint32_t verifyLateAfter=12;
inline Check resolveCheck(const RecordingNote& now,const RecordingNote& key,std::uint32_t picturesSince){
    if((now.seen&&!now.kept)||(key.seen&&!key.kept))return Check::notKept;
    if(now.seen&&key.seen)return now.sum==key.sum?Check::equal:Check::mismatch;
    return picturesSince>verifyLateAfter?Check::late:Check::waiting;
}
// What the pass draws from apart from the listed bytes: words (the 2D list's
// entries, play flags), objects hashed in every picture, the GX modes.
struct Inputs {
    const std::uint32_t* words{};unsigned wordCount{};
    const HudChangeRegion* objects{};unsigned objectCount{};
    std::uint64_t ambient{};
};
inline std::uint64_t stateSum(const Inputs& in,const HudChangeRegion* regions,unsigned count){
    Sum s;
    mixWord(s,in.wordCount);
    for(unsigned n=0;n<in.wordCount;++n)mixWord(s,in.words[n]);
    for(unsigned n=0;n<in.objectCount;++n)mixBytes(s,in.objects[n].data,in.objects[n].bytes);
    mixWord(s,std::uint32_t(in.ambient));mixWord(s,std::uint32_t(in.ambient>>32));
    mixWord(s,count);
    for(unsigned n=0;n<count;++n)mixBytes(s,regions[n].data,regions[n].bytes);
    return finishSum(s);
}
// The tape side (hud_tape_ctru.cpp queuedBegin, beginSynced): whether the kept
// tape is run for this picture. tape: 0 the periodic tape (a tape of the last
// `picturesPerRecording` pictures), 1 record, 2 the tape of `keyedPicture`.
inline bool replayTape(int tape,bool held,std::uint32_t heldPicture,std::uint32_t keyedPicture,std::uint32_t picture,
                       unsigned picturesPerRecording){
    if(!held)return false;
    if(tape==2)return heldPicture==keyedPicture;
    return tape==0&&std::uint32_t(picture-heldPicture)<picturesPerRecording;
}
// P38 (queued mode, gx-overlap.txt 2; hud_tape_ctru.cpp queuedBegin). The game
// thread skips the pass when it queues a replay, and the drawing side checks
// the tape only when it reaches the job: a refusal there left that picture
// without a HUD (hud2d run 1: six, all "image given up"). So a replay is
// queued only on the drawing side's promise, made at the frame begin with the
// worker idle: the tape is valid, the storages it reads were checked against
// the retire log and pinned, all of them listed. A storage it reads given up
// before the game thread takes the promise withdraws it (the pass is then
// drawn and recorded); after, the texture cache gives up every other storage
// first. Taking and withdrawing are one atomic step each (exactly one wins).
// The game thread also needs the tape it saw published to be the promised one
// and its target and extent to be the ones it draws to now (its own state).
inline bool queuedReplayPromised(bool promised,std::uint32_t promisedPicture,std::uint32_t heldPicture,bool sameTarget){
    return promised&&promisedPicture==heldPicture&&sameTarget;
}
enum class Cause : std::uint8_t {replay,verify,periodic,refresh,first,changed,confirm};
struct Decision {int tape;Cause cause;std::uint32_t keyPicture;};
struct Ending {bool collected,pure,complete,sameList;unsigned count;};
// One HUD pass's state between pictures. The two lists are the caller's
// storage (capacity regions each).
struct Core {
    HudChangeRegion* kept{};unsigned keptCount{};std::uint64_t keptList{};bool keptComplete{};
    HudChangeRegion* fresh{};unsigned freshCount{};unsigned capacity{};bool overflow{},uncovered{};
    // The key: the hash of a recording whose draw was pure, and its picture.
    bool keyValid{};std::uint64_t key{};std::uint32_t keyPicture{};unsigned sinceKey{};
    // This picture.
    Inputs inputs{};std::uint64_t pre{};bool collected{};std::uint32_t recordedIn{};

    void attach(HudChangeRegion* first,HudChangeRegion* second,unsigned regions){kept=first;fresh=second;capacity=regions;}
    // Not keyed this picture (switch off, second painter): the next key needs a recording.
    void forget(){keyValid=false;collected=false;}
    // Before the pass. refreshPictures: record at least every that many
    // pictures (0 never); verify: record instead of a replay.
    Decision begin(const Inputs& in,unsigned refreshPictures,bool verify){
        inputs=in;collected=false;
        pre=stateSum(inputs,kept,keptCount);
        ++sinceKey;
        // The last collection missed a draw: the periodic tape (its next
        // recording collects again).
        if(!keptComplete&&keptCount)return {0,Cause::periodic,0};
        const bool same=keyValid&&pre==key;
        if(same&&(!refreshPictures||sinceKey<refreshPictures))return verify?Decision{1,Cause::verify,keyPicture}:Decision{2,Cause::replay,keyPicture};
        if(same)return {1,Cause::refresh,0};
        if(!keptCount)return {1,Cause::first,0};
        return {1,keyValid?Cause::changed:Cause::confirm,0};
    }
    // A recording of the pass begins (the tape's answer was 1).
    void startCollecting(std::uint32_t picture){freshCount=0;overflow=false;uncovered=false;collected=true;recordedIn=picture;}
    // What the draw read. False: the list is full (the collection is incomplete).
    bool collect(const void* data,std::size_t bytes){
        if(!collected||!data||!bytes)return true;
        if(freshCount>=capacity){overflow=true;return false;}
        // Consecutive objects of one block often follow each other.
        if(freshCount){
            auto& last=fresh[freshCount-1];
            if(static_cast<const std::uint8_t*>(last.data)+last.bytes==data){last.bytes+=std::uint32_t(bytes);return true;}
            if(last.data==data&&last.bytes>=bytes)return true;
        }
        fresh[freshCount++]={data,std::uint32_t(bytes)};
        return true;
    }
    void markUncovered(){uncovered=true;}
    // After the pass, with the tape's answer (2: the tape ran, nothing drawn).
    Ending end(int tapeResult){
        if(tapeResult==2)return {false,false,false,false,0};
        if(!collected){keyValid=false;return {false,false,false,false,0};} // drawn, what it changed unknown
        collected=false;
        const unsigned count=mergeRegions(fresh,freshCount);
        const std::uint64_t list=listSum(fresh,count);
        const bool complete=!uncovered&&!overflow;
        const std::uint64_t post=stateSum(inputs,fresh,count);
        const bool sameList=keptCount==count&&list==keptList;
        const bool pure=complete&&keptComplete&&sameList&&post==pre;
        if(pure){keyValid=true;key=post;keyPicture=recordedIn;sinceKey=0;}
        else keyValid=false;
        std::swap(kept,fresh);
        keptCount=count;keptList=list;keptComplete=complete;freshCount=0;
        return {true,pure,complete,sameList,count};
    }
};
}
