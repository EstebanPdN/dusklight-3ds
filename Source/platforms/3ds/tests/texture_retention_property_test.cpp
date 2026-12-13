// Property test of texture retention over heaps destroyed wholesale
// (runtime/texture_resources.cpp, the code the game links; protocol item P23,
// I-MEM-7 and I-MEM-8). Built by Tools/3ds/test_texture_retention.py.
//
// A fake scene heap holds owner objects (JUTTexture/JPATexture stand-ins), a
// few owners live outside it (one exactly at its end), and six image
// addresses are reloaded with new formats and pixels as the next scene's data
// would be. Random operations from fixed seeds:
//   retain        retainRawTextureResource(owner, current pixels at an address)
//   release       the owner's destructor (releaseTextureResources)
//   destroy       the heap destroyed as dPa_control_c::removeRoomScene does:
//                 releaseTextureResourcesInRange(heap) first (I-MEM-8)
//   destroy-raw   a heap freed without destructors and without the range
//                 release: its owners' records stay behind
//   reconstruct   a new owner object at a dead owner's address releases what
//                 is left at its address before it retains, as
//                 JUTTexture::storeTIMG does (I-MEM-7)
//   reload        the next scene's image at an address (new format/pixels)
//   collect       collectTextureResources
// An independent model of owners and records predicts every answer: retain
// succeeds exactly when no live record holds other pixels or another layout
// at that address; the range release returns the records of owners inside
// [begin, end) and nothing else; a successful retain of new pixels makes the
// address's command token decode to those pixels (an item never shows the
// previous one's image); statistics (images, owners, bytes) match after each
// collect. A failure prints COUNTEREXAMPLE with its seed and step.
#include "../runtime/texture_resources.hpp"
#include "../runtime/gx_state.hpp"
#include "../runtime/gpu_sync.hpp"
#include <dolphin/os.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <vector>
namespace {
std::recursive_mutex mutex;
thread_local bool interrupts=true;
thread_local OSThread thread{};
}
extern "C" {
OSThread* OSGetCurrentThread(){return &thread;}
BOOL OSDisableInterrupts(){const auto previous=interrupts;if(previous){mutex.lock();interrupts=false;}return previous;}
BOOL OSRestoreInterrupts(BOOL enabled){const auto previous=interrupts;if(enabled&&!interrupts){interrupts=true;mutex.unlock();}return previous;}
void OSReport(const char*,...){}
}
namespace dusk::native {
OSThread* platformGpuOwner(){return &thread;}
GpuCompletion platformCompleteGpu(std::uint64_t){return GpuCompletion::complete;}
bool releaseGxTexture(gx::TextureHandle){return true;}
}
namespace {
using namespace dusk::native;
std::uint32_t state=1;
std::uint32_t next(){state^=state<<13;state^=state>>17;state^=state<<5;return state;}

constexpr unsigned heapOwners=64,outsideOwners=16,slots=6;
// The heap's owners at 8-byte steps, then the owners outside it: the first one
// sits exactly at the heap's end (the end is exclusive).
alignas(32) std::array<unsigned char,heapOwners*8+outsideOwners*8> ownerMemory{};
const void* owner(unsigned n){return ownerMemory.data()+8*n;}
const unsigned char* heapBegin(){return ownerMemory.data();}
const unsigned char* heapEnd(){return ownerMemory.data()+8*heapOwners;}
struct Layout {unsigned format,width,height,bytes;};
constexpr Layout layouts[]{{0,16,16,128},{1,16,16,256},{3,16,16,512},{4,16,16,512},{6,16,16,1024},{1,32,16,512}};
struct Slot {alignas(32) std::array<unsigned char,1024> pixels{};unsigned layout{};};
std::array<Slot,slots> images{};
// The model: live records (owner, slot); the layout and pixels each image was
// retained with.
struct Kept {unsigned layout;std::vector<unsigned char> pixels;};
std::set<std::pair<unsigned,unsigned>> records;
std::map<unsigned,Kept> kept;
std::vector<unsigned char> current(unsigned s){const auto& l=layouts[images[s].layout];return {images[s].pixels.begin(),images[s].pixels.begin()+l.bytes};}
void reload(unsigned s){
    images[s].layout=next()%std::size(layouts);
    // Same pixels as before one time in three: a reload need not change them.
    if(next()%3)for(auto& b:images[s].pixels)b=static_cast<unsigned char>(next());
}
bool held(unsigned s){for(const auto& r:records)if(r.second==s)return true;return false;}
void dropOwner(unsigned o){for(auto it=records.begin();it!=records.end();)it=it->first==o?records.erase(it):std::next(it);}
void forgetUnheld(){for(auto it=kept.begin();it!=kept.end();)it=held(it->first)?std::next(it):kept.erase(it);}

struct Run {std::uint32_t seed;unsigned step{};unsigned long long bad{},retains{},conflicts{},rangeReleases{},reconstructs{};};
void fail(Run& r,const char* what,unsigned a,unsigned b,long long got,long long want){
    if(++r.bad<=6)std::printf("COUNTEREXAMPLE seed=%u step=%u %s (%u, %u): got %lld, want %lld\n",r.seed,r.step,what,a,b,got,want);
}
void retain(Run& r,unsigned o,unsigned s){
    const auto& l=layouts[images[s].layout];
    const auto pixels=current(s);
    bool want;
    if(records.count({o,s}))want=true;            // already held: answered at once
    else if(held(s))want=kept.at(s).layout==images[s].layout&&kept.at(s).pixels==pixels;
    else want=true;                                // a new image
    const bool got=retainRawTextureResource(owner(o),std::span<const unsigned char>(images[s].pixels.data(),l.bytes),l.width,l.height,l.format);
    ++r.retains;r.conflicts+=!got;
    if(got!=want){fail(r,"retain",o,s,got,want);return;}
    if(!got)return;
    if(!held(s))kept[s]={images[s].layout,pixels};
    records.insert({o,s});
    // The address now decodes to the pixels the image was retained with, and a
    // new retain of new pixels shows them (not the previous scene's).
    std::uint32_t token{};gx::Texture texture{};
    const bool bound=gx::textureCommandToken(images[s].pixels.data(),token)&&gx::textureFromCommandToken(token,texture);
    const auto& k=kept.at(s);
    if(!bound||texture.format!=layouts[k.layout].format||texture.image.size()!=k.pixels.size()||
       std::memcmp(texture.image.data(),k.pixels.data(),k.pixels.size()))fail(r,"bound image differs from the retained one",o,s,bound,1);
}
void checkStatistics(Run& r){
    if(!collectTextureResources()){fail(r,"collect",0,0,0,1);return;}
    forgetUnheld();
    const auto t=textureResourceStatistics();
    std::size_t bytes=0;for(const auto& [s,k]:kept)bytes+=32+k.pixels.size();
    if(t.owners!=records.size())fail(r,"owner records",0,0,t.owners,long(records.size()));
    if(t.images!=kept.size())fail(r,"images",0,0,t.images,long(kept.size()));
    if(t.bytes!=bytes)fail(r,"bytes",0,0,long(t.bytes),long(bytes));
}
void run(Run& r,unsigned steps){
    state=r.seed*2654435761u;if(!state)state=1;
    for(unsigned s=0;s<slots;++s)reload(s);
    // Owners of the heap that died without destructors (destroy-raw), until a
    // new object is made at their address.
    std::set<unsigned> dead;
    for(r.step=1;r.step<=steps&&r.bad<6;++r.step){
        const unsigned op=next()%100;
        const unsigned o=next()%(heapOwners+outsideOwners),s=next()%slots;
        if(dead.count(o)&&op<60){
            // reconstruct: a new texture object at a dead owner's address.
            releaseTextureResources(owner(o));dropOwner(o);dead.erase(o);++r.reconstructs;retain(r,o,s);
        }else if(op<60){if(!dead.count(o))retain(r,o,s);}
        else if(op<72){if(!dead.count(o)){releaseTextureResources(owner(o));dropOwner(o);}}
        else if(op<80)reload(s);
        else if(op<85){
            // destroy: removeRoomScene's order, the range release first.
            long long want=0;for(const auto& rec:records)want+=rec.first<heapOwners;
            const auto got=releaseTextureResourcesInRange(heapBegin(),heapEnd());++r.rangeReleases;
            if(static_cast<long long>(got)!=want)fail(r,"range release count",heapOwners,0,static_cast<long long>(got),want);
            for(unsigned n=0;n<heapOwners;++n){dropOwner(n);dead.erase(n);}
        }else if(op<88){
            // destroy-raw: the old bug's heap, freed with no release at all.
            for(unsigned n=0;n<heapOwners;++n)for(const auto& rec:records)if(rec.first==n){dead.insert(n);break;}
        }else if(op<92){
            // Empty, reversed and outside ranges release nothing.
            const auto a=releaseTextureResourcesInRange(heapEnd(),heapBegin()),b=releaseTextureResourcesInRange(heapBegin(),heapBegin());
            if(a||b)fail(r,"empty or reversed range released",unsigned(a),unsigned(b),long(a+b),0);
        }else checkStatistics(r);
    }
    checkStatistics(r);
    // Clean slate for the next seed: every owner releases.
    for(unsigned n=0;n<heapOwners+outsideOwners;++n)releaseTextureResources(owner(n));
    records.clear();kept.clear();
    if(!collectTextureResources()||textureResourceStatistics().owners||textureResourceBytes())fail(r,"final release",0,0,1,0);
}
}
int main(int argc,char** argv){
    const unsigned seeds=argc>1?unsigned(std::strtoul(argv[1],nullptr,10)):200,steps=argc>2?unsigned(std::strtoul(argv[2],nullptr,10)):400;
    gx::resetState();
    unsigned long long bad=0,retains=0,conflicts=0,ranges=0,reconstructs=0;unsigned failing=0;
    for(std::uint32_t seed=1;seed<=seeds;++seed){
        Run r{seed};run(r,steps);
        bad+=r.bad;failing+=r.bad!=0;retains+=r.retains;conflicts+=r.conflicts;ranges+=r.rangeReleases;reconstructs+=r.reconstructs;
    }
    std::printf("texture-retention: %u seeds x %u steps, %llu retains (%llu refused as the model predicts), %llu range releases, %llu objects remade at a dead owner's address, %llu counterexamples in %u seeds\n",
                seeds,steps,retains,conflicts,ranges,reconstructs,bad,failing);
    return bad?1:0;
}
