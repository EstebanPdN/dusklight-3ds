// Property test of the texture cache's storage lifetime against a GPU that
// finishes late (gx_texture_pica.cpp, the code the game links; protocol item
// P23, I-MEM-4). Built with ASan/UBSan by Tools/3ds/test_texture_cache_lifetime.py.
//
// The fake GPU never finishes a queued draw by itself: a queued read ends only
// at a completion (platformCompleteGpu that returns complete) or a frame begin
// (platformBeginGpuFrame completes the queue, or the game stops; then
// beginGxGeometryFrame advances textureFrameCounter). Completions may time out.
// Random operations from fixed seeds, on 8 images (RGB565 8x8 and 16x16, RGBA8
// 8x8; some mutable, some immutable) in a cache of random budget and slots:
//   draw         a draw scope of 1-3 images bound to units 0..n-1, then a
//                queued read of each storage the units hold (with its bytes)
//   bind         one image bound with no draw scope, and drawn
//   rewrite      a mutable image's source changes and is invalidated (one
//                image, or every image as JFWDisplay::preGX does)
//   frame        frame begin: the queue completes, the counter advances, the
//                pins go and come back for the 2D recordings still valid
//   release      the caller's completion, then releaseGxTexture (the contract)
//   pressure     releaseLeastNeededTexture (the linear-heap fallback)
//   vram         gpuCaptureVramTexture of an RGBA8 mutable image
//   commit       gpuCaptureCommit (a GPU capture marks the image current)
//   record       a 2D recording keeps the storages a draw read (HUD tape)
//   replay       the recording's words are queued again, after the retired
//                log check the tapes make (gxTextureStorageRetiredSince)
//   timeout      the next completions time out; linear allocations refused
// Properties, checked at every storage free and every completion:
//   freed        no storage is freed while a queued read (a draw or a replay)
//                may still reach it, or while a texture unit holds it;
//   rewritten    no storage changes while a queued draw reads it;
//   current      a draw reads the decode of the image's current source;
//   logged       a replay never reads storage that was freed (or reused for
//                another image) without the retired log reporting it;
//   no leak      after the end-of-session drain and destroyGxTextures, no
//                storage is left;
//   release      (liveness, P53) a release the caller makes after its own
//                completion never fails: the session starts as game_startup
//                does, configureGxTextureCache then reserveGxTextureServiceImage,
//                so a release that repoints a unit never needs a new
//                allocation. Negative control --lazy-service-image (the
//                start-up before P53, the service image made at the first
//                repoint): refused linear allocations then refuse releases.
// First, exhaustively, the source checksum that decides whether a rewritten
// image is decoded again (gxTextureSourceSum, the same function): every
// single bit changed in one word, and the same bit changed in every pair of
// words, of a 16x16 RGB565 image must change it. With xor and multiply only,
// the top bit changed in two words of one sum cancelled (found by `current`).
// A failure prints COUNTEREXAMPLE with its seed and step. Mutants of the GPU
// (--lying-completion, --frame-without-completion) must fail.
#include "../gx_texture_pica.hpp"
#include "host_fused_copy_off.hpp"
#include "../runtime/texture_gx.hpp"
#include "../runtime/gpu_sync.hpp"
#include "../runtime/gx_texture_commands.hpp"
#include "../runtime/gx_state_serial.hpp"
#include <3ds/types.h>
#include <3ds/gpu/enums.h>
extern "C" {
#include <c3d/texture.h>
}
#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <vector>
using namespace dusk::native;

namespace {
std::uint32_t state=1;
std::uint32_t next(){state^=state<<13;state^=state>>17;state^=state<<5;return state;}
bool chance(unsigned percent){return next()%100<percent;}

struct Allocation {std::size_t bytes;bool vram;std::uint64_t id;};
std::map<void*,Allocation> allocations;
std::uint64_t allocationIds;
std::array<C3D_Tex*,3> bindings{};
// A queued read: the storage, the allocation it was, and for a draw (not a
// replay) the bytes it was queued with.
struct Read {std::uint64_t id;bool content;std::vector<u8> bytes;};
std::multimap<const void*,Read> queued;
unsigned timeouts,refuseCount;
bool lyingCompletion,frameWithoutCompletion,lazyServiceImage,trace;
struct Run {std::uint32_t seed{};unsigned step{};unsigned long long bad{};} run;
struct Totals {
    unsigned long long draws{},reads{},replays{},replayRefusals{},completions{},timedOut{},frees{},freesWithQueue{},
        releases{},releaseRefusals{},pressure{},vram{},commits{},frames{},contentChecks{};
    unsigned long long idle{},spare{},unfenced{},fenced{},spareReleases{};
} totals;
void fail(const char* what,const void* at,const char* detail=""){
    if(++run.bad<=6)std::printf("COUNTEREXAMPLE seed=%u step=%u %s (storage %p)%s\n",run.seed,run.step,what,at,detail);
}
// Every queued read ends: a draw's storage must still hold its bytes.
void drain(){
    for(const auto& [data,read]:queued){
        if(!read.content)continue;
        const auto it=allocations.find(const_cast<void*>(data));
        if(it==allocations.end()||it->second.id!=read.id)continue; // reported when it was freed
        if(!std::equal(read.bytes.begin(),read.bytes.end(),static_cast<const u8*>(data)))
            fail("rewritten: storage changed while a queued draw read it",data);
    }
    queued.clear();
}
}

namespace dusk::native {
GpuCompletion platformCompleteGpu(std::uint64_t timeout){
    if(timeout!=500000000)fail("completion with an unexpected timeout",nullptr);
    ++totals.completions;
    if(timeouts){--timeouts;++totals.timedOut;return GpuCompletion::timedOut;}
    if(!lyingCompletion)drain();
    return GpuCompletion::complete;
}
std::uint64_t gxProfileTick(){return 0;}
namespace gx {const void* textureAliasImage(TextureHandle){return nullptr;}}
}
extern "C" void duskScreenTapeVolatileTexture(unsigned long long){}
extern "C" void OSReport(const char*,...){}
extern "C" Result GSPGPU_InvalidateDataCache(const void*,u32){return 0;}
extern "C" u32 linearSpaceFree(void){return 64u<<20;}
bool C3D_TexInitWithParams(C3D_Tex* tex,C3D_TexCube* cube,C3D_TexInitParams p){
    if(refuseCount){--refuseCount;return false;}
    if(cube||p.type!=GPU_TEX_2D){fail("unexpected texture kind",nullptr);return false;}
    unsigned bpp=0;
    switch(p.format){case GPU_RGBA8:bpp=4;break;case GPU_RGB565:case GPU_LA8:case GPU_RGBA5551:case GPU_RGBA4:bpp=2;break;
    case GPU_LA4:case GPU_L8:case GPU_A8:bpp=1;break;default:fail("unexpected texture format",nullptr);return false;}
    *tex={};tex->width=p.width;tex->height=p.height;tex->fmt=p.format;tex->size=p.width*p.height*bpp;tex->maxLevel=p.maxLevel;
    const auto bytes=C3D_TexCalcTotalSize(tex->size,p.maxLevel);
    tex->data=std::calloc(bytes,1);
    if(!tex->data){std::printf("COUNTEREXAMPLE host allocation failed\n");std::exit(1);}
    allocations[tex->data]={bytes,p.onVram,++allocationIds};return true;
}
void C3D_TexDelete(C3D_Tex* tex){
    ++totals.frees;
    const auto it=allocations.find(tex->data);
    if(it==allocations.end()){fail("freed storage the cache never allocated (double free)",tex->data);*tex={};return;}
    const auto [first,last]=queued.equal_range(tex->data);
    if(first!=last){
        ++totals.freesWithQueue;
        char detail[96];std::snprintf(detail,sizeof detail," (%ld queued reads, %s)",long(std::distance(first,last)),
                                      first->second.content?"a draw":"a replay");
        fail("freed: storage freed while a queued read may reach it",tex->data,detail);
        queued.erase(first,last);
    }
    for(unsigned unit=0;unit<bindings.size();++unit)
        if(bindings[unit]&&bindings[unit]->data==tex->data)fail("freed: storage freed while a texture unit holds it",tex->data);
    allocations.erase(it);std::free(tex->data);*tex={};
}
void C3D_TexFlush(C3D_Tex* tex){if(!allocations.contains(tex->data))fail("flush of storage not allocated",tex->data);}
void C3D_TexBind(int unit,C3D_Tex* tex){
    if(unit<0||unit>=3||!allocations.contains(tex->data))fail("bind of storage not allocated",tex?tex->data:nullptr);
    bindings[unsigned(unit)]=tex;
}

namespace {
struct Image {
    std::vector<u8> source;gx::Texture texture{};
    // Moved to VRAM, or marked current by a GPU capture: the PICA, not the
    // source, wrote its pixels (no content check).
    bool vram{},captured{};
    bool gpuOwned()const{return vram||captured;}
};
std::array<Image,8> images;
std::vector<u8> bti(unsigned format,unsigned side){
    const unsigned payload=format==6?side*side*4:((side+3)/4)*((side+3)/4)*32;
    std::vector<u8> b(32+payload,0);b[0]=u8(format);b[2]=u8(side>>8);b[3]=u8(side);b[4]=u8(side>>8);b[5]=u8(side);
    b[20]=b[21]=1;b[24]=1;b[31]=32;
    for(unsigned i=32;i<b.size();++i)b[i]=u8(next());
    return b;
}
void makeImages(){
    for(unsigned n=0;n<images.size();++n){
        auto& image=images[n];
        const unsigned kind=next()%3,format=kind==2?6:4,side=kind==1?16:8;
        image.source=bti(format,side);image.vram=image.captured=false;
        image.texture={gx::TextureHandle(90000+n),image.source,std::span<const u8>(image.source).subspan(32),u16(side),u16(side),u8(format),0,0,0,0};
        image.texture.immutablePixels=chance(30);
    }
}
void rewrite(Image& image){
    for(unsigned n=0,count=1+next()%4;n<count;++n)image.source[32+next()%(image.source.size()-32)]^=u8(1+next()%255);
}
// The decode of the image's current source, as the cache stores it.
bool current(const Image& image,const void* data){
    NativeTexturePlan plan;
    if(!inspectNativeTexture(image.source,plan))return false;
    std::vector<u8> expected(plan.outputBytes);
    if(!decodeNativeTexture(image.source,plan,expected,true))return false;
    return !std::memcmp(expected.data(),data,expected.size());
}
void queueRead(const void* data,bool content){
    const auto it=allocations.find(const_cast<void*>(data));
    if(it==allocations.end()){fail("a draw reads storage that is not allocated",data);return;}
    Read read{it->second.id,content,{}};
    if(content)read.bytes.assign(static_cast<const u8*>(data),static_cast<const u8*>(data)+it->second.bytes);
    queued.emplace(data,std::move(read));++totals.reads;
}
// A 2D recording (the HUD tape, a retained screen): storages its words read,
// the slot each was in, the storage serial when it was made, and
// its fingerprint's checksums of the images the game can rewrite
// (screen_tape.hpp). As the tapes do (screenKeep on), a recording is replayed
// only while its storages are pinned for this picture (at record time, as a
// retained screen is, or at the next frame begin, as the HUD tape is) and
// only while its fingerprint holds.
struct Recording {
    std::uint32_t serial;std::vector<const void*> data;std::vector<int> slots;std::vector<std::uint64_t> ids;
    std::vector<std::pair<unsigned,std::uint64_t>> sums;bool valid,pinned;
};
std::vector<Recording> recordings;
int slotOf(const void* data){
    for(unsigned slot=0;slot<gxTextureSlotCount();++slot)if(gxTextureSlotData(slot)==data)return int(slot);
    return -1;
}
void pinnedStorageReleased(const void* data){
    for(auto& r:recordings)if(r.valid&&std::find(r.data.begin(),r.data.end(),data)!=r.data.end())r.valid=false;
}
void draw(const std::vector<unsigned>& chosen,bool scoped){
    std::vector<gx::Texture> textures;for(const auto n:chosen)textures.push_back(images[n].texture);
    std::optional<GxTextureDrawScope> scope;
    if(scoped&&!scope.emplace(textures))return;
    float u{},v{};
    for(unsigned unit=0;unit<chosen.size();++unit)if(!bindGxTexture(images[chosen[unit]].texture,u,v,unit))return;
    ++totals.draws;
    std::vector<const void*> read;
    for(unsigned unit=0;unit<chosen.size();++unit){
        const auto& image=images[chosen[unit]];
        const void* data=bindings[unit]->data;
        if(!image.gpuOwned()){
            ++totals.contentChecks;
            if(!current(image,data)){
                fail("current: a draw reads pixels other than its image's current source",data);
                if(trace)std::printf("  image %u unit %u immutable %d format %u side %u\n",chosen[unit],unit,int(image.texture.immutablePixels),
                                     unsigned(image.texture.format),unsigned(image.texture.width));
            }
        }
        queueRead(data,true);read.push_back(data);
    }
    if(chance(20)){
        Recording r{gxTextureStorageSerial,{},{},{},{},true,false};
        for(const auto* data:read){r.data.push_back(data);r.slots.push_back(slotOf(data));r.ids.push_back(allocations.at(const_cast<void*>(data)).id);}
        for(const auto n:chosen){
            std::uint64_t sum{};
            if(images[n].texture.immutablePixels)continue;
            if(!gxTextureSourceSum(images[n].texture,sum)){r.valid=false;break;}
            r.sums.emplace_back(n,sum);
        }
        if(r.valid&&chance(50)){
            r.pinned=true;
            for(unsigned n=0;n<r.data.size();++n)if(!gxTexturePinStorage(r.slots[n],r.data[n])){r.valid=r.pinned=false;break;}
        }
        recordings.push_back(std::move(r));
        if(recordings.size()>6)recordings.erase(recordings.begin());
    }
}
struct Visit {const Recording* r;bool hit;};
void replay(Recording& r){
    if(!r.valid||!r.pinned)return;
    for(const auto& [n,sum]:r.sums){
        std::uint64_t now{};
        if(!gxTextureSourceSum(images[n].texture,now)||now!=sum)return; // drawn again, not replayed
    }
    Visit visit{&r,false};
    const bool logged=gxTextureStorageRetiredSince(r.serial,[](const void* data,void* context){
        auto& v=*static_cast<Visit*>(context);
        if(std::find(v.r->data.begin(),v.r->data.end(),data)!=v.r->data.end())v.hit=true;
    },&visit);
    if(!logged||visit.hit){r.valid=false;++totals.replayRefusals;return;}
    r.serial=gxTextureStorageSerial;
    for(unsigned n=0;n<r.data.size();++n){
        const auto it=allocations.find(const_cast<void*>(r.data[n]));
        if(it==allocations.end()||it->second.id!=r.ids[n]){
            fail("logged: a replay reads storage freed or reused without a retired-log entry",r.data[n]);r.valid=false;return;
        }
    }
    for(unsigned n=0;n<r.data.size();++n){gxTextureTouchSlot(r.slots[n],r.data[n]);queueRead(r.data[n],false);}
    ++totals.replays;
}
void frameBegin(){
    // platformBeginGpuFrame: the queue completes or the game stops.
    if(!frameWithoutCompletion)drain();
    ++gx::textureFrameCounter;++totals.frames;
    invalidateGxTextureBindings();
    // screen_tape_ctru.cpp pinImages: every pin goes, the valid recordings'
    // storages are pinned again; a recording with a storage gone is dropped.
    gxTextureUnpinAll();
    for(auto& r:recordings){
        r.pinned=false;
        if(!r.valid)continue;
        r.pinned=true;
        for(unsigned n=0;n<r.data.size();++n)if(!gxTexturePinStorage(r.slots[n],r.data[n])){r.valid=r.pinned=false;break;}
    }
}
void session(unsigned steps){
    state=run.seed*2654435761u;if(!state)state=1;
    makeImages();recordings.clear();queued.clear();timeouts=refuseCount=0;
    const std::size_t budget=768+next()%2400;const unsigned slots=3+next()%8;
    if(!configureGxTextureCache(budget,slots)){fail("cache configuration refused",nullptr);return;}
    // game_startup.cpp: the service image right after the configuration (P53).
    if(!lazyServiceImage&&!reserveGxTextureServiceImage()){fail("service image reservation refused",nullptr,gxTextureFailure());return;}
    gxTexturePinnedReleaseHook=&pinnedStorageReleased;
    const unsigned frameRate=5+next()%35;
    for(run.step=1;run.step<=steps&&run.bad<6;++run.step){
        const unsigned op=next()%100;
        Image& image=images[next()%images.size()];
        if(trace)std::printf("step %u op %u image %u queued %zu\n",run.step,op,unsigned(&image-images.data()),queued.size());
        if(op<frameRate/2+1){
            frameBegin();
            // JFWDisplay::preGX: a few mutable sources change, every image is invalidated.
            if(chance(80)){for(auto& i:images)if(!i.texture.immutablePixels&&chance(30))rewrite(i);
                           invalidateGxTextures();}
        }else if(op<40){
            std::vector<unsigned> chosen;const unsigned count=1+next()%3;
            while(chosen.size()<count){const unsigned n=next()%images.size();if(std::find(chosen.begin(),chosen.end(),n)==chosen.end())chosen.push_back(n);}
            draw(chosen,true);
        }else if(op<46){draw({unsigned(&image-images.data())},false);}
        else if(op<60){
            if(image.texture.immutablePixels)continue;
            rewrite(image);
            if(!invalidateGxTexture(image.texture.handle))fail("invalidation refused",nullptr);
            // A per-image invalidation hands a GPU capture back to the CPU
            // bytes; a VRAM image keeps its PICA-written pixels.
            image.captured=false;
        }else if(op<64){
            for(auto& i:images)if(!i.texture.immutablePixels&&chance(40))rewrite(i);
            invalidateGxTextures();
        }else if(op<68){
            // The caller's contract: its own completion first.
            if(platformCompleteGpu(500000000)!=GpuCompletion::complete)continue;
            // A release that must repoint a unit uses the cache's 256-byte
            // service image, reserved at start-up (P53): no release may fail
            // (collect() would fail, which game_startup treats as fatal).
            if(!releaseGxTexture(image.texture.handle)){
                char detail[96];std::snprintf(detail,sizeof detail,": %s",gxTextureFailure());
                fail("release: a release after completion refused",nullptr,detail);
                ++totals.releaseRefusals;continue;
            }
            image.vram=image.captured=false;++totals.releases;
        }else if(op<71){
            bool fenced=false;
            for(unsigned n=0,count=1+next()%3;n<count&&releaseLeastNeededTexture(fenced);++n)++totals.pressure;
        }else if(op<75){
            unsigned w{},h{};
            if(gpuCaptureVramTexture(image.texture.handle,w,h)){image.vram=true;++totals.vram;}
        }else if(op<78){
            unsigned w{},h{};
            if(gpuCaptureTexture(image.texture.handle,w,h)){gpuCaptureCommit(image.texture.handle);image.captured=true;++totals.commits;}
        }else if(op<88){
            if(!recordings.empty())replay(recordings[next()%recordings.size()]);
        }else if(op<94){
            timeouts=1+next()%2;
        }else{
            refuseCount=1+next()%2;
        }
    }
    // The end of the session: runOriginalGame's final completion, C3D_Fini,
    // then destroyGxPica -> destroyGxTextures.
    timeouts=refuseCount=0;
    drain();
    const auto s=gxTextureRedecodeStatistics();
    totals.idle+=s.idle;totals.spare+=s.spare;totals.unfenced+=s.unfenced;totals.fenced+=s.fenced;totals.spareReleases+=s.spareReleases;
    destroyGxTextures();
    gxTexturePinnedReleaseHook=nullptr;
    if(!allocations.empty())fail("no leak: storage left after destroyGxTextures",allocations.begin()->first);
    for(auto& [data,a]:allocations)std::free(data);
    allocations.clear();bindings={};
}

// Number of changes the checksum missed: one bit in one word, and the same bit
// in two words, over every word and pair of a 16x16 RGB565 image's texels.
unsigned long long checksumCases;
unsigned checksumMisses(){
    state=12345;
    std::vector<u8> source=bti(4,16);
    gx::Texture texture{1,source,std::span<const u8>(source).subspan(32),16,16,4,0,0,0,0};
    std::uint64_t base{},now{};
    if(!gxTextureSourceSum(texture,base))return 1;
    unsigned misses=0;const unsigned words=unsigned(source.size()-32)/4;
    auto flip=[&](unsigned word,unsigned bit){source[32+4*word+bit/8]^=u8(1u<<(bit%8));};
    for(unsigned bit=0;bit<32;++bit)for(unsigned first=0;first<words;++first)for(unsigned second=first;second<words;++second){
        flip(first,bit);if(second!=first)flip(second,bit);
        ++checksumCases;
        if(!gxTextureSourceSum(texture,now)||now==base){
            if(++misses<=3)std::printf("COUNTEREXAMPLE checksum: bit %u changed in texel words %u and %u leaves the sum %016llx\n",bit,first,second,(unsigned long long)now);
        }
        flip(first,bit);if(second!=first)flip(second,bit);
    }
    return misses;
}
}

int main(int argc,char** argv){
    unsigned seeds=3000,steps=600,first=1;
    for(int n=1;n<argc;++n){
        const std::string a=argv[n];
        if(a=="--lying-completion")lyingCompletion=true;
        else if(a=="--frame-without-completion")frameWithoutCompletion=true;
        else if(a=="--lazy-service-image")lazyServiceImage=true;
        else if(a=="--trace")trace=true;
        else if(a.rfind("--seed=",0)==0)first=unsigned(std::strtoul(a.c_str()+7,nullptr,10)),seeds=first;
        else if(a.rfind("--seeds=",0)==0)seeds=unsigned(std::strtoul(a.c_str()+8,nullptr,10));
        else if(a.rfind("--steps=",0)==0)steps=unsigned(std::strtoul(a.c_str()+8,nullptr,10));
    }
    const unsigned misses=checksumMisses();
    std::printf("source-checksum: %llu changes (one bit in one word, the same bit in two words), %u missed\n",checksumCases,misses);
    unsigned long long bad=misses;unsigned failing=0;
    for(std::uint32_t seed=first;seed<=seeds;++seed){
        run={seed,0,0};session(steps);
        bad+=run.bad;failing+=run.bad!=0;
    }
    std::printf("texture-cache-lifetime: %u seeds x %u steps, %llu draws (%llu queued reads, %llu content checks), %llu replays (%llu refused by the retired log), "
                "%llu completions (%llu timed out), %llu frames, %llu storages freed, %llu releases (%llu refused), %llu pressure releases, "
                "%llu moves to VRAM, %llu captures; re-decodes idle=%llu spare=%llu unfenced=%llu fenced=%llu, %llu spares released; %llu counterexamples in %u seeds%s\n",
                seeds,steps,totals.draws,totals.reads,totals.contentChecks,totals.replays,totals.replayRefusals,totals.completions,totals.timedOut,
                totals.frames,totals.frees,totals.releases,totals.releaseRefusals,totals.pressure,totals.vram,totals.commits,
                totals.idle,totals.spare,totals.unfenced,totals.fenced,totals.spareReleases,bad,failing,
                lyingCompletion?" (mutant: lying completion)":frameWithoutCompletion?" (mutant: frame begin without completion)":
                lazyServiceImage?" (negative control: service image made at the first repoint, the start-up before P53)":"");
    return bad?1:0;
}
