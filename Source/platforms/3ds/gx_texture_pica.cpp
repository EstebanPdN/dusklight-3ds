#include "runtime/retained_draw.hpp"
#include "runtime/gx_state_serial.hpp"
#include "runtime/screen_tape.hpp"
#include "runtime/copy_lifecycle_probe.hpp"
#include "runtime/gx_copy_pixels.hpp"
#include "runtime/fused_color.hpp"
#include "gx_texture_pica.hpp"
#include "../../include/helpers/native_mist_batch.h"
#include "runtime/texture_gx.hpp"
#include "runtime/gpu_sync.hpp"
#include "runtime/gx_profile.hpp"
#include "runtime/gx_texture_commands.hpp"
#include "runtime/clock.hpp"
#include "runtime/perf_features.hpp"
#include "runtime/gx_world_mip_bias.hpp"
#include "runtime/world_mip_budget.hpp"
#include "runtime/tour_load_cost.hpp" // harnessCounters (host builds too)
#if defined(__3DS__)
#include "runtime/tape_context.hpp"
#endif
#include <3ds/types.h>
#include <3ds/result.h>
extern "C" {
#include <3ds/services/gspgpu.h>
#include <3ds/allocator/linear.h>
}
extern "C" OSThread* OSGetCurrentThread();
#include <3ds/gpu/enums.h>
extern "C" {
#include <c3d/texture.h>
}
#include <dolphin/os.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <utility>

namespace dusk::native {
bool fusedColorCopyEnabled{};
namespace {
// An immutable, resident image can use the sampler compiled for its last
// request even when a different unit/shape used it in between pictures.
// This is owned and cleared with its cache slot. The storage serial also
// covers a move to VRAM and changes of capture attachment.
struct KeptSampler {
    C3D_Tex desc{};
    std::uint32_t storage{},sampling{};
    float bias{},scaleU{},scaleV{};
};
struct CachedTexture { gx::TextureHandle handle; C3D_Tex texture; NativeTexturePlan extent; bool dirty{},immutable{},gpuResident{};
    // In VRAM and rendered by the PICA itself (see gpuCaptureVramTexture):
    // never decoded from CPU bytes and never evicted for linear memory.
    bool vram{};
    bool worldVram{}; // Immutable world image, still owned and evicted by the cache.
    KeptSampler sampler{};
    // Alpha 26 image pins (gxTexturePinStorage): bit 0 the storage in
    // service, bit 1 the spare storage (they swap with swapToSpare).
    std::uint8_t pins{};
    void* captureAttachment{}; // borrowed VRAM pixels, same native layout
    std::uint64_t used{};std::uint32_t frame{}; // frame of the last bind
    bool worldUse{}; // bound by a world-model use (worldMips) at least once
    std::uint8_t otherWhy{}; // diagnostics: why its latest use was not a world use (GxWorldMipUse::why, 7: none given)
    // Checksum of the source bytes of the last decode (mutable images only).
    // The per-frame global invalidation marks every game-written image dirty;
    // an unchanged source keeps its decoded pixels instead of a new decode
    // and GPU cache flush. Cleared whenever the GPU copy stops mirroring the
    // CPU bytes (explicit image invalidation, GPU capture, fused copy).
    bool summed{};std::uint64_t sourceSum{};
    // Ping-pong storage of a dynamic image (see redecodeTarget): the same
    // descriptor at another address. Frame of the last bind of that storage,
    // fence epoch when it left service, and the last frame it was needed.
    C3D_Tex spare{};std::uint32_t spareFrame{},spareEpoch{},spareNeeded{};
    // Frames of the latest changed re-decode and of one in an earlier frame.
    std::uint32_t redecodeFrame{},earlierRedecodeFrame{};bool redecoded{},redecodedEarlier{}; };
// 256 slots since Alpha 12 (128 before). With the byte budget far from full,
// the slot count was what forced evictions, each a whole-GPU wait (console
// Alpha 11: 3,153 waits, 12.2 s; D_MN09A r50 168 per 300 pictures).
std::array<CachedTexture,256> cache{};
unsigned cacheSlots=64;
bool rgb565Reference{};
// 16-bit storage for immutable images that hold the same picture in it
// (texture_gx.hpp compact); SD switch texture-compact-off.txt keeps RGBA8.
bool compactTextures{true};
std::uint32_t (*worldVramFree)(){};
WorldTextureUpload worldUpload{};
std::array<NativeTextureFingerprint,64> halfAllowlist{};
std::size_t halfAllowlistSize{};
auto activeCache(){return std::span(cache.data(),cacheSlots);}
// Handle -> slot hint: draws look textures up by handle every frame; a verified
// hint avoids scanning every slot (a stale hint only falls back to the scan).
std::array<std::uint8_t,256> slotHint{};
CachedTexture* findCached(gx::TextureHandle handle){
    const unsigned key=unsigned(handle^(handle>>8)^(handle>>32))&255u;
    const unsigned hint=slotHint[key];
    if(hint<cacheSlots&&cache[hint].handle==handle)return &cache[hint];
    for(unsigned n=0;n<cacheSlots;++n)if(cache[n].handle==handle){slotHint[key]=std::uint8_t(n);return &cache[n];}
    return nullptr;
}
// Citro3D retains texture pointers until draw submission. Independent stable
// metadata prevents a later unit's filter from changing an earlier unit using
// the same pixel allocation. These snapshots never own/delete GPU memory.
std::array<C3D_Tex,3> samplers{};
// Last descriptor bound per unit. C3D_TexBind makes Citro3D re-send the unit and
// clear the PICA texture cache, so an identical re-bind is skipped. Any write
// into texture memory (decode, refresh) bumps contentSerial and forces a bind.
struct UnitBind {C3D_Tex desc;unsigned serial;bool valid;};
std::array<UnitBind,3> unitBinds{};
C3D_Tex mistPaletteTexture{};
unsigned contentSerial=1;
std::uint64_t bindSkips,bindApplies;
// How a changed re-decode kept its CPU write away from pixels queued draws
// may still read (redecodeTarget).
enum class RedecodePath:std::uint8_t{none,unfenced,idle,spare,fenced};
const char* redecodePathName(RedecodePath path){
    switch(path){
    case RedecodePath::unfenced:return "unfenced";
    case RedecodePath::idle:return "idle";
    case RedecodePath::spare:return "spare";
    case RedecodePath::fenced:return "fenced";
    default:return "none";
    }
}
// Diagnostic: the most recent decodes (what is re-decoded every frame).
struct DecodeEvent{std::uint64_t handle;unsigned w,h,fmt,bytes;bool dirty;std::uint64_t ticks;RedecodePath path;};
std::array<DecodeEvent,8> recentDecodes{};unsigned recentDecodeNext;
void noteDecode(const gx::Texture& input,const NativeTexturePlan& e,bool dirty,std::uint64_t ticks,RedecodePath path=RedecodePath::none){
    recentDecodes[recentDecodeNext++&7]={input.handle,input.width,input.height,input.format,unsigned(e.outputBytes),dirty,ticks,path};
    if(harnessCountersOn){
        harnessCounters.texDecodes.fetch_add(1,std::memory_order_relaxed);
        harnessCounters.texDecodeTicks.fetch_add(ticks,std::memory_order_relaxed);
    }
}
std::uint64_t dirtyUnchanged;
// Set by every image invalidation. Draws queued before it may still read an
// image's pixels (GX syncs no longer wait: gx_gpu_sync.cpp). Cleared by every
// queue completion of this file (completeGpu): a later draw reads an image
// only after binding it, and that bind re-decodes a dirty image first.
bool decodeFence;
// The Alpha 6 rule waited at the first changed re-decode after every
// invalidation, eviction waits or not. Mirrored only to report the waits
// avoided against it.
bool alpha6Fence;
// Successful queue completions requested by this file. Spare storage that left
// service at an older epoch has no queued reader any more.
std::uint32_t fenceEpoch;
GxTextureRedecodeStatistics redecodes{};
GxTextureRedecodeStatistics reportedRedecodes{};std::uint32_t reportedFrame{};
// Ping-pong policy: only an image with a changed re-decode in an earlier frame
// of the last spareHistoryFrames gets a second storage (the minimap's indexed
// capture is re-decoded every frame). At most spareLimit of them and
// spareByteLimit in all, inside the cache budget; a spare not needed for
// spareKeepFrames goes back once idle.
constexpr std::uint32_t spareHistoryFrames=60,spareKeepFrames=120;
constexpr unsigned spareLimit=4;
constexpr std::size_t spareByteLimit=1024*1024;
std::uint64_t linearEvictions; // images released because the linear heap refused an allocation
// worldMips memory. Generated levels add a third to an image, in the linear
// heap like every cached image (VRAM would need a transfer-engine copy per
// image, and the console's transfer engine is where its GPU stops were). The
// console's Alpha 19 automatic test had 4.5-9.3 MB of linear heap free in its
// 172 zones with no texture eviction; the owner's Alpha 20 village play 2.2
// MB, with 6.1 MB of cached images. Levels are made only while the heap keeps
// mipLinearFloor free after the allocation and the levels of all resident
// images stay under mipByteCap, so that they never make an image or a frame
// copy evict another; an image refused keeps the levels it has.
// The cap was 768 KiB while the improvement was an experiment. The owner's
// Alpha 22 dumps of the spring path (4.5 MB free, 4.0 MB of cached images)
// showed what a world image without levels costs the PICA when it is read
// far away: 2 to 6 ms per screen of area against 0.2 to 0.9 when magnified,
// 14 to 25 ms of a picture. A zone's world images must all get their levels
// where the heap has the room, so the cap is now what the floor leaves. The
// levels of that zone's 54 world images take 0.46 MB (measured in the
// emulator, whose heap matches the console's there). The floor was 3 MB,
// which the village never has (2.2 MB): 1.5 MB keeps more than the largest
// allocation the game makes later (a full-screen copy, 1.1 MB) and lets the
// village's world images have their levels too.
// mipByteCap and mipLinearFloor are world_mip_budget::byteCap (2 MiB) and
// world_mip_budget::linearFloor (1.5 MB), runtime/world_mip_budget.hpp.
// Sampled as the game samples its own chains (1,082 of the disc's 1,112
// authored chains use GX_LIN_MIP_LIN): trilinear, which has no visible line
// where one level gives way to the next. Half a level sharper than the
// game's own chains: the base level alone up to 1.4x minification and in the
// mix up to 2.8x, so near surfaces stay as they were; past that (far terrain
// and foliage, where neighbouring pixels fetch texels far apart) only reduced
// levels are read.
// (setGxWorldMipBias: the SD file texture-levels-bias.txt holds another value
// for a session, written once at startup before the first bind.) The bias a
// bind programs: runtime/gx_world_mip_bias.hpp (I-PICA-19).
float worldMipLodBias=worldMipDefaultBias;
// With `mipsharp` (perf_features.hpp) half a level more: fine detail of the
// size of a texel or two (the carved lettering of a sign) stays readable at
// the distances where -0.5 averaged it into the background.
// 2026-12-02: 0 (was -0.5). On the New 3DS the extra half level cost GPU
// fill in the heaviest views (Forest Temple: 44 -> 39.5, 45 -> 40, 46 -> 40.8 ms
// with it off) and the console screenshots look the same.
// (worldMipSharpBias: runtime/gx_world_mip_bias.hpp.)
GxWorldMipStatistics mipStats{};
unsigned springTerrainMinified{};
// Header, palette and texels: exactly the bytes the decoder reads. Two sums,
// each over every other word: any one changed word changes its sum for
// certain (a rotation, an xor, then a multiplication by an odd number: each
// step a bijection), and a word costs half of what it did when both sums took
// every word (the images an invalidation marks are summed again in every
// picture: 1.1 ms of the Alpha 9 profile of Ordon Village). The rotation
// (free on ARM: an operand of the eor) brings the top bits down: with only
// xor and multiply, a change reaches no lower bit, and the same top bit
// changed in two words of one sum cancelled, so the image was not decoded
// again (P23, tests/texture_cache_lifetime_property_test.cpp). The value
// never leaves the session.
std::uint64_t sourceChecksum(const gx::Texture& input,const NativeTexturePlan& plan){
    std::uint32_t a=2166136261u,b=0x9e3779b9u;
    auto mix=[](std::uint32_t sum,std::uint32_t w,std::uint32_t odd){return (((sum<<13)|(sum>>19))^w)*odd;};
    auto run=[&](std::span<const std::uint8_t> bytes){
        std::size_t i=0;const auto* at=bytes.data();
        auto word=[&](std::size_t offset){std::uint32_t w;std::memcpy(&w,at+offset,4);return w;};
        for(;i+16<=bytes.size();i+=16){
            a=mix(a,word(i),16777619u);b=mix(b,word(i+4),0x9e3779b1u);
            a=mix(a,word(i+8),16777619u);b=mix(b,word(i+12),0x9e3779b1u);
        }
        for(;i+4<=bytes.size();i+=4){a=mix(a,word(i),16777619u);std::swap(a,b);}
        for(;i<bytes.size();++i){a=mix(a,at[i],16777619u);std::swap(a,b);}
        // The tail above swaps the sums: mix its length so that an odd and
        // an even number of swaps cannot stand for each other.
        a=mix(a,std::uint32_t(bytes.size()),16777619u);
    };
    run(input.bti.first(std::min<std::size_t>(32,input.bti.size())));
    if(plan.paletteEntries&&plan.paletteOffset<=input.bti.size()&&std::size_t(plan.paletteEntries)*2<=input.bti.size()-plan.paletteOffset)
        run(input.bti.subspan(plan.paletteOffset,std::size_t(plan.paletteEntries)*2));
    run(input.image);
    return (std::uint64_t(a)<<32)|b;
}
C3D_Tex idleTexture{};
// Alpha 25: the storages each step of gxTextureStorageSerial gave up, for the
// retained screens (gxTextureStorageRetiredSince). An entry written over
// takes its serial to retiredLost: steps up to it may be missing.
struct RetiredStorage {std::uint32_t serial;const void* data;};
std::array<RetiredStorage,256> retiredStorage{};
unsigned retiredNext{};
std::uint32_t retiredLost{};
void noteRetired(const void* data){
    if(!data)return;
    auto& entry=retiredStorage[retiredNext++%retiredStorage.size()];
    if(entry.data&&std::int32_t(entry.serial-retiredLost)>0)retiredLost=entry.serial;
    entry={gxTextureStorageSerial,data};
}
GxTexturePinStatistics pinStats{}; // Alpha 26 image pins (gxTexturePinStorage)
std::array<gx::TextureHandle,4> protectedHandles{};
bool drawScope{};
std::uint64_t clock{};
std::size_t allocated;
std::size_t budget = 4 * 1024 * 1024;
const char* failure = "none";
bool reject(const char* why) { failure = why; return false; }
bool descriptorMatches(const gx::Texture& input,const NativeTexturePlan& plan){
    return plan.gxFormat==input.format&&plan.originalWidth==input.width&&
        plan.originalHeight==input.height&&plan.originalMipCount==input.mipCount;
}
// Texture category policy: images of room/stage scenery models are sampled
// from their authored mip 1 (half size per axis, a quarter of the memory).
// Characters, Link and UI keep full resolution. Keys are texel pointers.
std::array<const void*,2048> sceneryImages{};unsigned sceneryCount{};
unsigned sceneryHome(const void* p){return unsigned((reinterpret_cast<std::uintptr_t>(p)>>5)*2654435761u)&(sceneryImages.size()-1);}
int sceneryPolicy=-1; // SD opt-in until validated: sdmc:/3ds/DuskLight/texture-scenery.txt
// Read when the game names its first scenery image (duskNativeSceneryTexture,
// the background actor on the game thread): a draw never opens a file, and
// draws may run on the second-core worker.
void readSceneryPolicy(){
    if(sceneryPolicy<0){sceneryPolicy=0;if(auto* f=std::fopen("sdmc:/3ds/DuskLight/texture-scenery.txt","rb")){std::fclose(f);sceneryPolicy=1;}}
}
bool sceneryImage(const void* p){
    if(sceneryPolicy<=0||!p||!sceneryCount)return false;
    for(unsigned n=0,h=sceneryHome(p);n<16;++n){const auto* v=sceneryImages[(h+n)&(sceneryImages.size()-1)];if(v==p)return true;if(!v)return false;}
    return false;
}
bool inspectForCache(const gx::Texture& input,NativeTexturePlan& plan){
    // Compact only images the game cannot rewrite: the format follows the
    // content, and a rewritten image would change format under its storage.
    const bool compact=compactTextures&&input.immutablePixels;
    if(!inspectNativeTexture(input.bti,plan,rgb565Reference,false,compact)||!descriptorMatches(input,plan))return false;
    const bool scenery=sceneryImage(input.image.data())||(sceneryCount&&sceneryImage(gx::textureAliasImage(input.handle)));
    if(scenery&&input.immutablePixels){
        NativeTexturePlan reduced;
        if(inspectNativeTexture(input.bti,reduced,rgb565Reference,true,compact)||inspectNativeTextureBoxHalf(input.bti,reduced,rgb565Reference))plan=reduced;
        return true;
    }
    if(!input.immutablePixels||!halfAllowlistSize)return true;
    // Trust immutable registration for clean cache hits, like the existing
    // pixel cache. Revalidate content on explicit invalidation; no old borrowed
    // pointer survives in the cache. Hash only misses/refreshes, never per draw.
    if(const auto* found=findCached(input.handle);found&&!found->dirty&&found->immutable&&descriptorMatches(input,found->extent))
        {const auto& entry=*found;
            if(!entry.extent.sourceMip)return true;
            if(plan.gxFormat==4&&input.bti[1])return false;
            // Full structural inspection above validates the current borrowed
            // view. Rebase its offsets without rescanning/hash-reading pixels;
            // immutable content was proved on upload. Dirty aliases revalidate.
            const auto skipped=plan.sourceBytes-entry.extent.sourceBytes;
            plan.dataOffset+=skipped;plan.sourceBytes-=skipped;
            plan.width=entry.extent.width;plan.height=entry.extent.height;
            plan.paddedWidth=entry.extent.paddedWidth;plan.paddedHeight=entry.extent.paddedHeight;
            plan.outputBytes=entry.extent.outputBytes;plan.mipCount=entry.extent.mipCount;plan.sourceMip=1;
            return true;
        }
    NativeTexturePlan reduced;
    if(!inspectNativeTexture(input.bti,reduced,rgb565Reference,true,compact))return true;
    NativeTextureFingerprint fingerprint;
    if(!nativeTextureFingerprint(input.bti,fingerprint))return false;
    for(std::size_t n=0;n<halfAllowlistSize;++n)if(halfAllowlist[n]==fingerprint){plan=reduced;break;}
    return true;
}
GPU_TEXCOLOR gpuFormat(NativeTextureFormat format) {
    switch(format) {
    case NativeTextureFormat::rgba8: return GPU_RGBA8;
    case NativeTextureFormat::la8: return GPU_LA8;
    case NativeTextureFormat::la4: return GPU_LA4;
    case NativeTextureFormat::rgb565: return GPU_RGB565;
    case NativeTextureFormat::rgba5551: return GPU_RGBA5551;
    }
    return GPU_RGBA8;
}
bool protectedImage(gx::TextureHandle handle){
    for(const auto value:protectedHandles)if(value&&value==handle)return true;
    return false;
}
// Eviction victim. Images the current frame has not used go first, oldest
// first. When every image was used this frame (its set does not fit), evict the
// most recently used one: plain LRU evicts exactly the image the next frame
// needs first and re-decodes the whole set every frame (title shots decoded
// ~9 MB a frame); this way only the part that does not fit is decoded again.
// Alpha 26: an image a 2D recording to be replayed reads (pinned) goes
// only when nothing else can, oldest first (retire counts it).
CachedTexture* evictionCandidate(std::span<CachedTexture* const> taken={},bool linearOnly=false){
    CachedTexture* stale=nullptr;CachedTexture* recent=nullptr;CachedTexture* pinned=nullptr;CachedTexture* held=nullptr;
    const auto heldHook=gxTexturePinHeldHook;
    for(auto& item:activeCache()){
        if(!item.handle||item.vram||(linearOnly&&item.worldVram)||item.captureAttachment||protectedImage(item.handle))continue;
        bool skip=false;for(auto* value:taken)skip|=value==&item;
        if(skip)continue;
        // P38: a storage a queued HUD replay reads goes last (gx_texture_pica.hpp).
        if(item.pins&&heldHook&&(heldHook(item.texture.data)||heldHook(item.spare.data))){if(!held||item.used<held->used)held=&item;continue;}
        if(item.pins){if(!pinned||item.used<pinned->used)pinned=&item;continue;}
        if(item.frame!=gx::textureFrameCounter){if(!stale||item.used<stale->used)stale=&item;}
        else if(!recent||item.used>recent->used)recent=&item;
    }
    return stale?stale:recent?recent:pinned?pinned:held;
}
bool prepareIdleTexture(){
    if(idleTexture.data)return true;
    if(!C3D_TexInitWithParams(&idleTexture,nullptr,{8,8,0,GPU_RGBA8,GPU_TEX_2D,false}))return reject("GX idle texture allocation failed");
    // This fixed service image only replaces retired bindings of unused units.
    // Every consumed original image is protected and must bind its real data.
    std::memset(idleTexture.data,255,256);C3D_TexFlush(&idleTexture);
    C3D_TexSetFilter(&idleTexture,GPU_NEAREST,GPU_NEAREST);
    C3D_TexSetWrap(&idleTexture,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);return true;
}
bool completeGpu(){
    if(platformCompleteGpu(500000000)!=GpuCompletion::complete)return false;
    ++fenceEpoch;decodeFence=false;return true;
}
// Point every unit still holding this storage at the service image before the
// storage is freed, so no later draw of an unused unit can reach it.
bool unbindStorage(const void* data){
    if(!data)return true;
    bool bound=false;for(const auto& sampler:samplers)bound|=sampler.data==data;
    if(!bound)return true;
    if(!prepareIdleTexture())return false;
    for(unsigned unit=0;unit<samplers.size();++unit)if(samplers[unit].data==data){
        samplers[unit]=idleTexture;C3D_TexBind(unit,&samplers[unit]);unitBinds[unit].valid=false;
    }
    ++gxPicaStateSerial;return true;
}
// Every frame begins with the whole GPU queue complete (platformBeginGpuFrame,
// then beginGxGeometryFrame advances textureFrameCounter), so storage last
// bound in an earlier frame has no queued reader. Neither has storage that
// left service before one of this file's completions.
bool spareIdle(const CachedTexture& e){
    return e.spare.data&&(e.spareFrame!=gx::textureFrameCounter||e.spareEpoch!=fenceEpoch);
}
// Alpha 26: a pinned spare stays until the pin goes (gxTexturePinStorage).
bool spareFree(const CachedTexture& e){return spareIdle(e)&&!(e.pins&2);}
bool releaseSpare(CachedTexture& e){
    if(!e.spare.data)return true;
    if(!unbindStorage(e.spare.data))return false;
    const auto bytes=e.extent.outputBytes;
    allocated-=bytes;redecodes.spareBytes-=bytes;--redecodes.spares;++redecodes.spareReleases;
    const void* const freed=e.spare.data;
    C3D_TexDelete(&e.spare);e.spare={};++gxPicaStateSerial;++gxTextureStorageSerial;noteRetired(freed);return true;
}
// Memory pressure: the idle spare needed longest ago goes first, with no wait.
bool releaseIdleSpare(){
    CachedTexture* oldest=nullptr;
    for(auto& item:activeCache())
        if(spareFree(item)&&(!oldest||gx::textureFrameCounter-item.spareNeeded>gx::textureFrameCounter-oldest->spareNeeded))oldest=&item;
    return oldest&&releaseSpare(*oldest);
}
std::size_t storageBytes(const CachedTexture& e){return e.extent.outputBytes*(e.spare.data?2:1);}
// A spare in service left it in this frame and after this file's last
// completion: queued draws may still read it, so only a wait frees it.
std::size_t busySpareBytes(const CachedTexture& e){return e.spare.data&&!spareIdle(e)&&!(e.pins&2)?e.extent.outputBytes:0;}
std::size_t busySpareBytes(){std::size_t total{};for(const auto& item:activeCache())total+=busySpareBytes(item);return total;}
// An eviction wait. spareHeld: spares in service held the memory that was
// missing, and Alpha 6, which had no spares, might not have waited. Such waits
// count with the re-decode waits taken, so the report never overstates the
// waits avoided.
bool evictionFence(bool spareHeld){
    const auto t0=gxProfileTick();
    if(!completeGpu())return false;
    if(spareHeld){++redecodes.spareHeldWaits;redecodes.fenceTicks+=gxProfileTick()-t0;}
    return true;
}
void noteRedecode(CachedTexture& e){
    const auto now=gx::textureFrameCounter;
    if(e.redecoded&&e.redecodeFrame!=now){e.earlierRedecodeFrame=e.redecodeFrame;e.redecodedEarlier=true;}
    e.redecodeFrame=now;e.redecoded=true;
}
// Re-decoded with changed pixels in an earlier frame, recently.
bool dynamicImage(const CachedTexture& e){
    const auto now=gx::textureFrameCounter;
    if(!e.redecoded)return false;
    std::uint32_t earlier;
    if(e.redecodeFrame!=now)earlier=e.redecodeFrame;
    else if(e.redecodedEarlier)earlier=e.earlierRedecodeFrame;
    else return false;
    return now-earlier<=spareHistoryFrames;
}
bool allocateSpare(CachedTexture& e,std::size_t bytes){
    if(e.spare.data||e.immutable||e.vram||!dynamicImage(e))return false;
    if(redecodes.spares>=spareLimit||bytes>spareByteLimit-redecodes.spareBytes||bytes>budget-allocated){++redecodes.spareRefusals;return false;}
    C3D_Tex fresh{};
    if(!C3D_TexInitWithParams(&fresh,nullptr,{e.texture.width,e.texture.height,u8(e.texture.maxLevel),e.texture.fmt,GPU_TEX_2D,false})){
        ++redecodes.spareRefusals;return false;
    }
    if(std::size_t(C3D_TexCalcTotalSize(fresh.size,fresh.maxLevel))!=bytes){C3D_TexDelete(&fresh);++redecodes.spareRefusals;return false;}
    // The current descriptor at the new address: samplers built from either
    // storage are identical except for the pixel address.
    e.spare=e.texture;e.spare.data=fresh.data;
    e.spareFrame=gx::textureFrameCounter-1;e.spareEpoch=fenceEpoch;e.spareNeeded=gx::textureFrameCounter; // never read
    allocated+=bytes;redecodes.spareBytes+=bytes;++redecodes.spares;++redecodes.spareAllocations;return true;
}
// Storage for a changed re-decode. JFWDisplay::preGX invalidates every image
// each frame, and a full GPU wait before each rewrite cost 10-25 ms per frame
// with the dungeon minimap (Alpha 6 console run). In order:
// - unfenced: a completion since the last invalidation (decodeFence clear);
// - idle: the current storage was last bound in an earlier frame;
// - spare: write the image's second storage, idle the same way, or allocate
//   one for a dynamic image (ping-pong); the old storage becomes the spare;
// - fenced: otherwise wait for the GPU once, as before.
// Every path decodes the same pixels; only the address of the storage differs.
bool redecodeTarget(CachedTexture& e,std::size_t bytes,C3D_Tex*& target,RedecodePath& path){
    target=&e.texture;
    if(alpha6Fence){alpha6Fence=false;++redecodes.alpha6Waits;}
    if(!decodeFence){path=RedecodePath::unfenced;return true;}
    if(e.frame!=gx::textureFrameCounter){path=RedecodePath::idle;return true;}
    if(spareIdle(e)||allocateSpare(e,bytes)){target=&e.spare;path=RedecodePath::spare;return true;}
    const auto t0=gxProfileTick();
    if(!completeGpu())return reject("GX texture re-decode GPU completion failed");
    redecodes.fenceTicks+=gxProfileTick()-t0;
    path=RedecodePath::fenced;return true;
}
// After a decode into the spare: it serves, and the old storage waits until
// its queued readers are complete.
void swapToSpare(CachedTexture& e){
    const auto lastBind=e.frame;
    std::swap(e.texture,e.spare);
    e.pins=std::uint8_t((e.pins&1)<<1|(e.pins>>1&1));
    e.spareFrame=lastBind;e.spareEpoch=fenceEpoch;e.spareNeeded=gx::textureFrameCounter;
}
void countRedecode(RedecodePath path){
    switch(path){
    case RedecodePath::unfenced:++redecodes.unfenced;break;
    case RedecodePath::idle:++redecodes.idle;break;
    case RedecodePath::spare:++redecodes.spare;break;
    case RedecodePath::fenced:++redecodes.fenced;break;
    default:break;
    }
}
bool retire(CachedTexture& entry,copyprobe::Reason reason=copyprobe::Reason::evict){
    if(entry.pins){
        ++(reason==copyprobe::Reason::release?pinStats.released:pinStats.forced);
        if(const auto hook=gxTexturePinGiveUpHook)hook(entry.texture.data,entry.spare.data); // P38
    }
    if(entry::active())entry::add(entry::evictions,1);
    ++gxProfileTotals.evictions;++gxPicaStateSerial;++gxTextureStorageSerial;
    noteRetired(entry.texture.data);noteRetired(entry.spare.data);
    if(!unbindStorage(entry.texture.data)||!unbindStorage(entry.spare.data))return false;
    if(copyprobe::enabled)copyprobe::retire(entry.handle,reason);
    if(entry.spare.data){
        allocated-=entry.extent.outputBytes;redecodes.spareBytes-=entry.extent.outputBytes;--redecodes.spares;++redecodes.spareReleases;
        C3D_TexDelete(&entry.spare);
    }
    if(nativeTextureGeneratedMips(entry.extent)){--mipStats.images;mipStats.bytes-=nativeTextureGeneratedBytes(entry.extent);}
    allocated-=entry.extent.outputBytes;C3D_TexDelete(&entry.texture);entry={};return true;
}
// Generated levels for an image entering the cache (worldMips): only for a
// plain world-model use, when the session chose the improvement, inside the
// budget above. Multi-bit alpha needs the draw's alpha test as one threshold
// to keep its coverage (texture_gx.hpp).
bool planWorldMips(const gx::Texture& input,const NativeTexturePlan& plain,GxWorldMipUse use,NativeTexturePlan& levels){
    if(!use.world||!input.immutablePixels||!features::applies(features::Id::worldMips))return false;
    const bool multiBitAlpha=plain.format!=NativeTextureFormat::rgb565&&plain.format!=NativeTextureFormat::rgba5551;
    if(multiBitAlpha&&!use.thresholdKnown){++mipStats.refusedAlpha;return false;}
    levels=plain;
    // refusedShape counts images left with one level; a chain the game
    // authored down to 8x8 has nothing to add and is not a refusal.
    // The levels after the last one this bind reads are made from it.
    if(!planGeneratedMips(levels,use.thresholdKnown?use.reference:0,gxLastLevelRead(input.minFilter,input.maxLod)+1u)){if(plain.mipCount==1)++mipStats.refusedShape;return false;}
    // world_mip_budget.hpp (I-MEM-12): the cap first, then the linear floor.
    switch(world_mip_budget::judge<std::size_t>(mipStats.bytes,nativeTextureGeneratedBytes(levels),levels.outputBytes,budget,allocated,linearSpaceFree())){
    case world_mip_budget::Verdict::cap:++mipStats.refusedCap;return false;
    case world_mip_budget::Verdict::linear:++mipStats.refusedLinear;return false;
    case world_mip_budget::Verdict::fits:break;
    }
    return true;
}
bool makeRoom(std::size_t bytes){
    if(bytes>budget)return reject("GX texture exceeds entire cache budget");
    unsigned free{};for(const auto& item:activeCache())free+=!item.handle;
    // Idle spare storage holds no image of its own: it goes first, unfenced.
    while(bytes>budget-allocated&&releaseIdleSpare()){}
    if(free&&bytes<=budget-allocated)return true;
    if(!drawScope)return reject(free?"GX texture cache budget exceeded":"GX texture cache slots exhausted");
    // Spares in service are freed by the completion below, before any image:
    // images go only for the room they cannot give.
    const auto busy=busySpareBytes();
    std::array<CachedTexture*,std::tuple_size_v<decltype(cache)>> victims{};unsigned count{};std::size_t reclaim=busy;
    while((!free&&!count)||bytes>budget-allocated+reclaim){
        CachedTexture* oldest=evictionCandidate({victims.data(),count});
        if(!oldest)return reject("GX protected draw textures exceed cache capacity");
        victims[count++]=oldest;reclaim+=storageBytes(*oldest)-busySpareBytes(*oldest);
    }
    // Fence before deleting any allocation or changing borrowed sampler data.
    // With no image victim, only spares in service held the room: no wait in
    // Alpha 6.
    if(!evictionFence(free&&!count))return reject("GX texture eviction GPU completion failed");
    bool bound=false;
    for(const auto& sampler:samplers){
        for(unsigned n=0;n<count;++n)bound|=sampler.data==victims[n]->texture.data;
        for(const auto& item:activeCache())bound|=item.spare.data&&sampler.data==item.spare.data;
    }
    if(bound&&!prepareIdleTexture())return false;
    for(unsigned n=0;n<count;++n)if(!retire(*victims[n]))return false;
    // The completion left every spare idle.
    while(bytes>budget-allocated&&releaseIdleSpare()){}
    return bytes<=budget-allocated||reject("GX texture spare release failed");
}
}
void setGxTextureCompact(bool on){compactTextures=on;}
void setWorldTextureVram(std::uint32_t (*spaceFree)(),WorldTextureUpload upload){
    worldVramFree=spaceFree;
    worldUpload=upload;
}
void setGxWorldMipBias(float levels){worldMipLodBias=clampWorldMipBias(levels);}
float gxWorldMipBias(){return features::on(features::More::mipEven)?std::max(worldMipLodBias,0.0f):worldMipLodBias;}
bool configureGxTextureCache(std::size_t bytes,unsigned images,bool rgb565Rgba8Reference,
                             std::span<const NativeTextureFingerprint> halfResolutionAllowlist,bool enableFusedColorCopy){
    if(!bytes||bytes>12*1024*1024||!images||images>cache.size()||allocated||drawScope||idleTexture.data||halfResolutionAllowlist.size()>halfAllowlist.size())
        return reject("GX cache configuration requires empty bounded cache");
    // Validate everything before publishing policy; caller storage may expire.
    halfAllowlist={};std::copy(halfResolutionAllowlist.begin(),halfResolutionAllowlist.end(),halfAllowlist.begin());
    halfAllowlistSize=halfResolutionAllowlist.size();
    budget=bytes;cacheSlots=images;rgb565Reference=rgb565Rgba8Reference;
    fusedColorCopyEnabled=enableFusedColorCopy;return true;
}
// The checksum bindGxTexture keeps of an image the game can rewrite (header,
// palette and texels), taken now.
bool gxTextureStorageRetiredSince(std::uint32_t serial,void (*visit)(const void* data,void* context),void* context){
    if(std::int32_t(retiredLost-serial)>0)return false;
    for(const auto& entry:retiredStorage)if(entry.data&&std::int32_t(entry.serial-serial)>0)visit(entry.data,context);
    return true;
}
unsigned gxTextureSlotCount(){return cacheSlots;}
const void* gxTextureSlotData(unsigned slot){
    return slot<cacheSlots&&cache[slot].handle?cache[slot].texture.data:nullptr;
}
int gxTextureSlotFor(gx::TextureHandle handle,const void*& data){
    const auto* entry=handle?findCached(handle):nullptr;
    if(!entry||!entry->texture.data){data=nullptr;return -1;}
    data=entry->texture.data;
    return int(entry-cache.data());
}
void gxTextureTouchSlot(int slot,const void* data){
    if(slot<0||unsigned(slot)>=cacheSlots||!data)return;
    auto& item=cache[unsigned(slot)];
    if(!item.handle||item.texture.data!=data)return;
    item.used=++clock;item.frame=gx::textureFrameCounter;
}
bool gxTexturePinStorage(int slot,const void* data){
    if(!data)return false;
    auto pin=[&](CachedTexture& item){
        if(!item.handle)return false;
        if(item.texture.data==data)item.pins|=1;
        else if(item.spare.data==data)item.pins|=2;
        else return false;
        ++pinStats.pinned;return true;
    };
    if(slot>=0&&unsigned(slot)<cacheSlots&&pin(cache[unsigned(slot)]))return true;
    for(auto& item:activeCache())if(pin(item))return true;
    ++pinStats.missing;return false;
}
void gxTextureUnpinAll(){for(auto& item:cache)item.pins=0;}
GxTexturePinStatistics gxTexturePinStatistics(){return pinStats;}
bool gxTextureSourceSum(const gx::Texture& input,std::uint64_t& sum){
    NativeTexturePlan plan;
    if(!input.handle||!inspectForCache(input,plan))return false;
    sum=sourceChecksum(input,plan);return true;
}
GxTextureDrawScope::GxTextureDrawScope(std::span<const gx::Texture> textures){
    if(drawScope||textures.size()>protectedHandles.size()){reject("GX texture draw scope invalid/reentrant");return;}
    decltype(protectedHandles) handles{};std::size_t total{};
    for(unsigned n=0;n<textures.size();++n){
        const auto& texture=textures[n];
        if(!texture.handle){reject("GX protected texture descriptor invalid");return;}
        // A clean resident image is bound from its cached extent without
        // re-inspection (bindGxTexture's hit path), so its size is known.
        std::size_t bytes;
        if(const auto* entry=findCached(texture.handle);entry&&!entry->dirty&&entry->immutable==texture.immutablePixels&&descriptorMatches(texture,entry->extent))
            bytes=entry->extent.outputBytes;
        else{NativeTexturePlan plan;if(!inspectForCache(texture,plan)){reject("GX protected texture descriptor invalid");return;}bytes=plan.outputBytes;}
        bool duplicate=false;for(unsigned j=0;j<n;++j)duplicate|=handles[j]==texture.handle;
        if(!duplicate){if(bytes>budget-total){reject("GX draw texture working set exceeds cache budget");return;}total+=bytes;}
        handles[n]=texture.handle;
    }
    protectedHandles=handles;drawScope=true;active=true;
}
GxTextureDrawScope::~GxTextureDrawScope(){if(active){protectedHandles={};drawScope=false;}}
bool GxMistPaletteBinding::bind() {
    if (!unitBinds[1].valid || active) return false;
    if (!mistPaletteTexture.data) {
        // Keep this immutable 4 KiB outside cache eviction. The sampler it
        // borrows can still be live in an earlier GPU command.
        NativeTexturePlan plan;
        if (!inspectNativeTexture(mist::palette, plan) || plan.format != NativeTextureFormat::rgba8 ||
            plan.width != mist::side || plan.height != mist::side || plan.mipCount != 1 ||
            !C3D_TexInitWithParams(&mistPaletteTexture, nullptr,
                {mist::side, mist::side, 0, GPU_RGBA8, GPU_TEX_2D, false})) return false;
        if (!decodeNativeTexture(mist::palette, plan,
                {static_cast<std::uint8_t*>(mistPaletteTexture.data), plan.outputBytes}, true)) {
            C3D_TexDelete(&mistPaletteTexture);
            mistPaletteTexture = {};
            return false;
        }
        C3D_TexFlush(&mistPaletteTexture);
        C3D_TexSetFilter(&mistPaletteTexture, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&mistPaletteTexture, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    }
    C3D_TexBind(1, &mistPaletteTexture);
    active = true;
    return true;
}
GxMistPaletteBinding::~GxMistPaletteBinding() {
    if (active) C3D_TexBind(1, &samplers[1]);
}
// Only move a newly decoded image before its first bind. Copy the native tiled
// bytes, including every mip level, without changing the sampler or format.
static bool placeWorldTexture(C3D_Tex& texture,std::size_t bytes){
    constexpr std::size_t reserve=2560*1024;
    if(!worldVramFree||!worldUpload||bytes<8192||bytes>512*1024||worldVramFree()<reserve+bytes)return false;
    C3D_Tex moved{};
    if(!C3D_TexInitWithParams(&moved,nullptr,{texture.width,texture.height,u8(texture.maxLevel),texture.fmt,GPU_TEX_2D,true}))return false;
    if(C3D_TexCalcTotalSize(moved.size,moved.maxLevel)!=bytes||!worldUpload(moved.data,texture.data,bytes)){
        C3D_TexDelete(&moved);
        return false;
    }
    C3D_TexDelete(&texture);
    texture=moved;
    return true;
}

bool bindGxTexture(const gx::Texture& input, float& scaleU, float& scaleV,unsigned unit,bool projective,GxWorldMipUse mipUse) {
    GxProfileScope profile(GxProfilePart::texture);
    ++gxPicaStateSerial;
    // A retained screen being recorded must not keep a picture of pixels the
    // game can rewrite, unless its fingerprint holds them (runtime/screen_tape.hpp).
    if(!input.immutablePixels)duskScreenTapeVolatileTexture(input.handle);
    if(unit>=samplers.size())return reject("PICA texture unit out of range");
    if(projective&&unit!=0)return reject("PICA projected texture needs unit zero");
    if (!input.handle || input.wrapS>2 || input.wrapT>2 || input.minFilter > 5 || input.magFilter > 1)
        return reject("GX texture sampler unsupported");
    if(!input.mipCount||input.minLod>input.maxLod||input.maxLod>=input.mipCount||!std::isfinite(input.lodBias)||input.lodBias < -4||input.lodBias>=4)return reject("GX texture LOD range invalid");
    // Whole repeating pictures only. Clamp can mean an atlas edge, and
    // authored chains keep the game's sampler limits on this route.
    if(projective)mipUse.world=mipUse.affinePosition&&input.immutablePixels&&
        input.wrapS&&input.wrapT&&input.mipCount==1&&input.minFilter==1&&input.magFilter==1;
    CachedTexture* entry = nullptr;
    if(drawScope&&!protectedImage(input.handle))return reject("GX binding is outside protected draw textures");
    entry=findCached(input.handle);
    // An explicit invalidation needs a new CPU-writable decode target.
    // The GPU may still be sampling the old image in a queued command list.
    if(entry&&entry->worldVram&&entry->dirty){
        if(!completeGpu()||!retire(*entry))return reject("GX world texture refresh failed");
        entry=nullptr;
    }
    auto probeReason=copyprobe::Reason::none;
    if(copyprobe::enabled){
        probeReason=!entry?copyprobe::Reason::miss:entry->dirty?copyprobe::Reason::dirty:copyprobe::Reason::hit;
        copyprobe::bindAttempt(input.handle,probeReason);
    }
    if (!entry) {
        NativeTexturePlan e;
        const bool valid = projective?(inspectNativeTexture(input.bti,e,rgb565Reference)&&descriptorMatches(input,e)):inspectForCache(input,e);
        if (!valid)
            return reject("GX texture descriptor mismatch");
        if(projective&&e.sourceMip)return reject("GX texture half policy forbids projected content");
        if((input.wrapS&&e.width!=e.paddedWidth)||(input.wrapT&&e.height!=e.paddedHeight))return reject("GX repeated padded texture unsupported");
        if(!makeRoom(e.outputBytes))return false;
        for (auto& item : activeCache()) if (!item.handle) { entry = &item; break; }
        if(!entry)return reject("GX texture eviction did not provide a slot");
        // Levels only where they fit as they are: a refused allocation keeps
        // the image's one level, never an eviction for its levels.
        const NativeTexturePlan plain=e;NativeTexturePlan levels;
        const bool tryLevels=planWorldMips(input,e,mipUse,levels);
        bool created=tryLevels&&C3D_TexInitWithParams(&entry->texture,nullptr,
            {u16(levels.paddedWidth),u16(levels.paddedHeight),u8(levels.mipCount-1),gpuFormat(levels.format),GPU_TEX_2D,false});
        if(tryLevels&&!created)++mipStats.refusedAllocation;
        if(created)e=levels;
        const C3D_TexInitParams params{u16(e.paddedWidth),u16(e.paddedHeight),u8(e.mipCount-1),gpuFormat(e.format),GPU_TEX_2D,false};
        if(!created)created=C3D_TexInitWithParams(&entry->texture,nullptr,params);
        // The linear heap can be full or fragmented before the cache budget
        // is: release idle spare storage (no wait), then after one wait the
        // spares it idled and the images used longest ago, and try again.
        while(!created&&releaseIdleSpare())created=C3D_TexInitWithParams(&entry->texture,nullptr,params);
        for(bool fenced=false;!created&&drawScope;){
            CachedTexture* oldest=evictionCandidate({},true);
            const auto busy=busySpareBytes();
            if(!oldest&&(fenced||!busy))break;
            if(!fenced){
                // Spares in service may hold the missing memory: counted.
                if(!evictionFence(busy!=0))break;
                fenced=true;
                while(!created&&releaseIdleSpare())created=C3D_TexInitWithParams(&entry->texture,nullptr,params);
                continue;
            }
            if(!retire(*oldest,copyprobe::Reason::evict))return false;
            ++linearEvictions;
            created=C3D_TexInitWithParams(&entry->texture,nullptr,params);
        }
        if (!created)
            return reject("GX texture GPU allocation failed");
        auto& gpu = entry->texture;
        bool decoded;
        std::uint64_t decodeTicks;
        auto decode=[&]{
        auto bytes = std::span(static_cast<std::uint8_t*>(gpu.data), std::size_t(C3D_TexCalcTotalSize(gpu.size,gpu.maxLevel)));
        {GxProfileScope decoding(GxProfilePart::decode);if(entry::active())entry::add(entry::decodedBytes,e.outputBytes);gxProfileTotals.decodedBytes+=e.outputBytes;const auto t0=gxProfileTick();
        decoded = C3D_TexCalcTotalSize(gpu.size,gpu.maxLevel) == e.outputBytes && decodeNativeTexture(input.bti, e, bytes, true);decodeTicks=gxProfileTick()-t0;}
        };
        decode();
        if(!decoded&&nativeTextureGeneratedMips(e)){
            // Making the levels needs a scratch allocation: refused, the
            // image keeps its one level in storage of its own size.
            ++mipStats.refusedAllocation;C3D_TexDelete(&gpu);e=plain;
            if(!C3D_TexInitWithParams(&gpu,nullptr,{u16(e.paddedWidth),u16(e.paddedHeight),u8(e.mipCount-1),gpuFormat(e.format),GPU_TEX_2D,false}))
                return reject("GX texture GPU allocation failed");
            decode();
        }
        if (!decoded) { C3D_TexDelete(&gpu); return reject("GX texture decode failed"); }
        if(copyprobe::enabled)copyprobe::decode(input.handle,probeReason);
        noteDecode(input,e,false,decodeTicks);
        entry->worldVram=input.immutablePixels&&mipUse.world&&placeWorldTexture(gpu,e.outputBytes);
        if(!entry->worldVram)C3D_TexFlush(&gpu);
        ++contentSerial;
        if(copyprobe::enabled)copyprobe::flushUnknown(input.handle);
        C3D_TexSetWrap(&gpu, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        entry->extent = e;
        entry->handle = input.handle;
        entry->immutable=input.immutablePixels;
        entry->summed=!input.immutablePixels;
        if(entry->summed)entry->sourceSum=sourceChecksum(input,e);
        allocated += e.outputBytes;
        if(nativeTextureGeneratedMips(e)){++mipStats.images;++mipStats.made;mipStats.bytes+=nativeTextureGeneratedBytes(e);mipStats.madeFromRead+=e.mipKept!=0;}
    }
    if(!descriptorMatches(input,entry->extent)||entry->immutable!=input.immutablePixels)
        return reject("GX cached texture descriptor mismatch");
    if(projective&&entry->extent.sourceMip)return reject("GX texture half policy forbids projected content");
    if((input.wrapS&&entry->extent.width!=entry->extent.paddedWidth)||(input.wrapT&&entry->extent.height!=entry->extent.paddedHeight))return reject("GX repeated padded texture unsupported");
    if (entry->vram) entry->dirty = false; // the PICA owns these pixels
    if (entry->dirty) {
        // Borrow the current binding's live resource, never retain/dereference
        // an old archive pointer while invalidating an unused cache entry.
        NativeTexturePlan current;
        // An explicitly invalidated image keeps the levels it was stored with.
        if (!inspectForCache(input,current) ||
            (nativeTextureGeneratedMips(entry->extent)&&!planGeneratedMips(current,entry->extent.mipAlphaReference,entry->extent.mipKept)) ||
            current.outputBytes != entry->extent.outputBytes||
            current.sourceMip!=entry->extent.sourceMip||current.format!=entry->extent.format)
            return reject("GX invalidated texture descriptor mismatch");
        const auto bytes = std::size_t(C3D_TexCalcTotalSize(entry->texture.size, entry->texture.maxLevel));
        const std::uint64_t sum=sourceChecksum(input,current);
        if(entry->summed&&entry->sourceSum==sum&&!copyprobe::enabled)++dirtyUnchanged;
        else{
        if(bytes!=current.outputBytes)return reject("GX invalidated texture decode failed");
        C3D_Tex* target;RedecodePath path;
        if(!redecodeTarget(*entry,bytes,target,path))return false;
        bool decoded;
        std::uint64_t decodeTicks;
        {GxProfileScope decoding(GxProfilePart::decode);if(entry::active())entry::add(entry::decodedBytes,current.outputBytes);gxProfileTotals.decodedBytes+=current.outputBytes;const auto t0=gxProfileTick();
        decoded=decodeNativeTexture(input.bti,current,{static_cast<std::uint8_t*>(target->data),bytes},true);decodeTicks=gxProfileTick()-t0;}
        // A failed decode into the spare leaves the serving storage untouched.
        if (!decoded)
            return reject("GX invalidated texture decode failed");
        if(copyprobe::enabled)copyprobe::decode(input.handle,probeReason);
        noteDecode(input,current,true,decodeTicks,path);
        C3D_TexFlush(target);++contentSerial;
        if(target!=&entry->texture)swapToSpare(*entry);
        countRedecode(path);noteRedecode(*entry);
        if(copyprobe::enabled)copyprobe::flushUnknown(input.handle);
        entry->sourceSum=sum;entry->summed=true;
        }
        entry->dirty = false;
    }
    // A picture may hold the shade switch off while keeping its allocation.
    if(projective&&!features::on(features::Id::affineShadeMips))mipUse.world=false;
    const bool generated=nativeTextureGeneratedMips(entry->extent);
    // Generated levels stand in for the last level this bind reads only if
    // they were made from it or from a level before it.
    const bool continues=nativeTextureLevelsFrom(entry->extent)<=gxLastLevelRead(input.minFilter,input.maxLod);
    if(mipUse.world){
        ++mipStats.worldBinds;entry->worldUse=true;
        if(!generated)++mipStats.residentWithout;else if(!continues)++mipStats.gameLimited;
    }
    if(generated&&!mipUse.world&&features::on(features::Id::worldMips))++mipStats.levelBaseBinds;
    const bool sampleLevels=generated&&mipUse.world&&continues&&features::on(features::Id::worldMips);
    const bool sharp=sampleLevels&&features::on(features::Id::mipSharp);
    // `mipeven`: generated levels at the game's own level of detail (the
    // world bias raised to 0 at most; authored chains are not touched).
    const bool even=sampleLevels&&features::on(features::More::mipEven)&&worldMipLodBias<0.0f&&
        !(entry->extent.originalMipCount>1&&input.minFilter>=2);
    mipStats.evenBinds+=even;
    // The BG actor owns the room. Keep level zero and trilinear filtering;
    // select coarser levels sooner on large, repeating opaque terrain only.
    constexpr unsigned roomModelOwner=0x2dc+1;
    // Small openings in distant foliage flash sky-coloured pixels during
    // camera motion. Filter generated room cutouts one level earlier. A
    // texture reused with a different alpha test needs a distinct sampler.
    const bool cutout=sampleLevels&&gxDrawOwnerNow()==roomModelOwner&&input.immutablePixels&&
        mipUse.thresholdKnown&&mipUse.reference>0&&entry->extent.mipAlphaReference==mipUse.reference&&
        entry->extent.originalMipCount==1;
    const bool springMinify=features::ordonStage==features::OrdonStage::spring&&features::on(features::Id::ordon)&&
        gxDrawOwnerNow()==roomModelOwner&&mipUse.opaqueDepth&&input.immutablePixels&&input.wrapS&&input.wrapT&&
        unsigned(input.width)*input.height>=128u*128u&&(sampleLevels||
            (mipUse.world&&input.minFilter>=2&&input.maxLod>entry->extent.sourceMip));
    // The opaque wood and walls in Diababa's arena sample two diffuse
    // images and a separate I8 transition mask. Keep the mask and authored
    // mip chains intact. The promoted diffuse images need bilinear samples
    // within the selected mip, but can skip sampling a second level.
    const bool diababaDiffuseMip=features::diababaStage&&sampleLevels&&mipUse.opaqueDepth&&
        gxDrawOwnerNow()==roomModelOwner&&input.immutablePixels&&input.format==14&&
        entry->extent.format==NativeTextureFormat::rgb565&&entry->extent.originalMipCount==1;
    if(sampleLevels)++mipStats.sampledBinds;
    springTerrainMinified+=springMinify;
    const bool keep=retainedDraw::compiled&&input.immutablePixels&&!entry->captureAttachment&&features::on(features::Id::retainedShapes);
    const u32 sampling=input.wrapS|(input.wrapT<<2)|(input.minFilter<<4)|(input.magFilter<<7)|
        (u32(input.minLod)<<8)|(u32(input.maxLod)<<16)|(u32(sampleLevels)<<24)|(u32(sharp)<<25)|
        (u32(springMinify)<<26)|(u32(diababaDiffuseMip)<<27)|(u32(even)<<28)|(u32(cutout)<<29);
    auto& kept=entry->sampler;
    C3D_Tex sampler;
    if(keep&&kept.desc.data==entry->texture.data&&kept.storage==gxTextureStorageSerial&&kept.sampling==sampling&&kept.bias==input.lodBias){
        sampler=kept.desc;scaleU=kept.scaleU;scaleV=kept.scaleV;
    }else{
        sampler=entry->texture;
        if(entry->captureAttachment)sampler.data=entry->captureAttachment;
        // Bound in plain 2D mode: the rigid shaders divide a projected coordinate
        // per vertex. The CPU vertex route asks for the PICA projection mode
        // afterwards (setGxTextureProjection) when a draw needs the per-pixel
        // divide.
        (void)projective;
        sampler.param=(sampler.param&~GPU_TEXTURE_MODE(7))|GPU_TEXTURE_MODE(GPU_TEX_2D);
        const bool minLinear=input.minFilter==1||input.minFilter==3||input.minFilter==5;
        C3D_TexSetFilter(&sampler,input.magFilter?GPU_LINEAR:GPU_NEAREST,minLinear?GPU_LINEAR:GPU_NEAREST);
        // worldMips is asked here, at every bind: off (or a reference picture),
        // the same storage is sampled at its base level exactly as before.
        // A chain the game authored and samples through its levels keeps the
        // game's own filter, bias and first level: the levels it reads are
        // read exactly as before and only the end of the chain moves down.
        const bool authoredChain=entry->extent.originalMipCount>1&&input.minFilter>=2;
        if(sampleLevels){
            const unsigned last=entry->extent.mipCount-1u;
            C3D_TexSetFilterMipmap(&sampler,diababaDiffuseMip||(authoredChain&&input.minFilter<4)?GPU_NEAREST:GPU_LINEAR);
            sampler.minLevel=authoredChain?std::uint8_t(std::min<unsigned>(input.minLod,last)):std::uint8_t(0);
            sampler.maxLevel=std::uint8_t(last);
        }else{
            C3D_TexSetFilterMipmap(&sampler,input.minFilter>=4?GPU_LINEAR:GPU_NEAREST);
            const auto base=entry->extent.sourceMip;
            sampler.minLevel=input.minLod>base?input.minLod-base:0;
            sampler.maxLevel=input.minFilter<2?0:input.maxLod>base?input.maxLod-base:0;
            // Halving the GPU dimensions already changes derivative-based lambda by
            // -1. Keep bias unchanged; rebase only explicit min/max LOD by sourceMip.
        }
        C3D_TexSetLodBias(&sampler,worldMipSamplerBias(input.lodBias,sampleLevels,authoredChain,sharp,springMinify,even?0.0f:worldMipLodBias,cutout));
        const GPU_TEXTURE_WRAP_PARAM wraps[]{GPU_CLAMP_TO_EDGE,GPU_REPEAT,GPU_MIRRORED_REPEAT};
        C3D_TexSetWrap(&sampler,wraps[input.wrapS],wraps[input.wrapT]);
        scaleU=float(entry->extent.width)/entry->extent.paddedWidth;
        scaleV=float(entry->extent.height)/entry->extent.paddedHeight;
        if(keep)kept={sampler,gxTextureStorageSerial,sampling,input.lodBias,scaleU,scaleV};
    }
    auto& last=unitBinds[unit];
    if(last.valid&&last.serial==contentSerial&&!std::memcmp(&last.desc,&sampler,sizeof(sampler))){
        ++bindSkips; // identical descriptor already bound to this unit
    }else{
        samplers[unit]=sampler;C3D_TexBind(unit,&samplers[unit]);
        last.desc=sampler;last.serial=contentSerial;last.valid=true;++bindApplies;
    }
    if(copyprobe::enabled)copyprobe::bindSuccess(input.handle,probeReason);
    entry->used=++clock;entry->frame=gx::textureFrameCounter;
    if(!mipUse.world)entry->otherWhy=mipUse.why?mipUse.why:7;
    return true;
}
// Sampling mode of the texture bound to unit 0. In projection mode the PICA
// divides the coordinate by its third component at every pixel: exact for a
// texture mapped in screen space, where a per-vertex divide is wrong across
// any triangle with depth (and leaves the ground near the camera black: every
// build from 2026-11-13 h to 2026-11-14 i did, after the mode was blamed for a
// GPU stop it did not cause). The next bind of unit 0 returns to 2D.
bool setGxTextureProjection(bool projective){
    auto& last=unitBinds[0];
    if(!last.valid)return !projective;
    const u32 mode=GPU_TEXTURE_MODE(projective?GPU_TEX_PROJECTION:GPU_TEX_2D);
    if((last.desc.param&GPU_TEXTURE_MODE(7))==mode)return true;
    last.desc.param=(last.desc.param&~GPU_TEXTURE_MODE(7))|mode;
    samplers[0]=last.desc;C3D_TexBind(0,&samplers[0]);++bindApplies;
    return true;
}
FusedColorCopyResult refreshResidentColorCopy(gx::TextureHandle handle,const ColorCopyPlan& p,
    std::span<const std::byte> pixels,std::span<std::uint8_t> bti){
    using Result=FusedColorCopyResult;
    if(!fusedColorCopyEnabled||drawScope||protectedImage(handle))return Result::skipped;
    CachedTexture* entry=nullptr;
    for(auto& item:activeCache())if(item.handle==handle){entry=&item;break;}
    if(!entry||entry->immutable||bti.size()<32)return Result::skipped;
    gx::Texture input;std::uint32_t token{};NativeTexturePlan plan;
    if(!gx::textureCommandToken(bti.data()+32,token)||!gx::textureFromCommandToken(token,input)||
       input.handle!=handle||input.immutablePixels||input.bti.data()!=bti.data()||input.bti.size()!=bti.size()||
       !inspectForCache(input,plan)||plan!=entry->extent||plan.sourceMip||plan.mipCount!=1||plan.paletteEntries||
       plan.gxFormat>6||plan.gxFormat!=p.format||plan.width!=p.width||plan.height!=p.height||plan.sourceBytes!=p.bytes)
        return Result::skipped;
    auto& gpu=entry->texture;
    const auto bytes=std::size_t(C3D_TexCalcTotalSize(gpu.size,gpu.maxLevel));
    if(!gpu.data||bytes!=plan.outputBytes||gpu.maxLevel||gpu.width!=plan.paddedWidth||
       gpu.height!=plan.paddedHeight||gpu.fmt!=gpuFormat(plan.format))return Result::skipped;
    // Successful platformReadFramebufferColor already drained geometry and the
    // transfer. Recheck the real queue (no wait/new completion ticket) before
    // overwriting any existing allocation. Failure stays fatal at GXCopyTex.
    if(!platformGpuOwner()||platformGpuOwner()!=OSGetCurrentThread()||
       platformQueryGpu()!=GpuCompletion::complete){reject("GX fused copy completion/owner failed");return Result::failed;}
    void* const data=gpu.data;
    {GxProfileScope conversion(GxProfilePart::fusedConvert);
     if(!private_fused::encode(p,pixels,bti,plan,{static_cast<std::uint8_t*>(data),bytes}))return Result::skipped;}
    // Keep exactly the old encode -> per-image invalidate order. The pure
    // kernel completes both stores without callbacks/allocations/late failure.
    if(!invalidateGxTexture(handle)){reject("GX fused copy invalidation failed");return Result::failed;}
    // Fused copies are mutable, so their storage is always linear.
    // This is C3D_TexFlush's exact underlying operation/size, checking BOTH
    // libctru's IPC transport and service Result instead of discarding it.
    {GxProfileScope checkedFlush(GxProfilePart::fusedCheckedFlush);
     if(R_FAILED(GSPGPU_FlushDataCache(data,static_cast<u32>(bytes)))){
        reject("GX fused copy checked cache flush failed");return Result::failed;
     }}
    // No user callback/reentry or owner transfer is supported in this interval.
    // Reacquire current registration/metadata; never publish a saved entry under
    // a replaced ID, changed view, native layout or allocation.
    gx::Texture current;NativeTexturePlan verified;CachedTexture* found=nullptr;
    for(auto& item:activeCache())if(item.handle==handle){found=&item;break;}
    if(found!=entry||entry->immutable||!entry->dirty||entry->extent!=plan||entry->texture.data!=data||
       entry->texture.maxLevel||entry->texture.width!=plan.paddedWidth||entry->texture.height!=plan.paddedHeight||
       entry->texture.fmt!=gpuFormat(plan.format)||
       std::size_t(C3D_TexCalcTotalSize(entry->texture.size,entry->texture.maxLevel))!=bytes||
       !gx::textureFromCommandToken(token,current)||current.handle!=handle||current.immutablePixels||
       current.bti.data()!=bti.data()||current.bti.size()!=bti.size()||
       !inspectForCache(current,verified)||verified!=plan){
        reject("GX fused copy publication metadata changed");return Result::failed;
    }
    entry->dirty=false;entry->summed=false;++contentSerial;++gxPicaStateSerial;
    return Result::published;
}
void observeCopyLifecycleResidency(gx::TextureHandle handle,const ColorCopyPlan& p,bool depth,bool indexed,std::size_t snapshotBytes){
    if(!copyprobe::enabled)return;
    const CachedTexture* found=nullptr;
    for(const auto& item:activeCache())if(item.handle==handle){found=&item;break;}
    auto reason=copyprobe::Reason::eligible;
    if(depth)reason=copyprobe::Reason::depth;
    else if(indexed)reason=copyprobe::Reason::palette;
    else if(!found)reason=copyprobe::Reason::notResident;
    else if(drawScope||protectedImage(handle))reason=copyprobe::Reason::protectedDraw;
    else {const auto& e=found->extent;
        if(!found->texture.data||C3D_TexCalcTotalSize(found->texture.size,found->texture.maxLevel)!=e.outputBytes||found->immutable||e.sourceMip||e.mipCount!=1||e.gxFormat>6||e.gxFormat!=p.format||
           e.width!=p.width||e.height!=p.height||e.sourceBytes!=p.bytes)
            reason=copyprobe::Reason::layout;
    }
    copyprobe::copy(handle,reason,found!=nullptr,found&&found->dirty,
                    found?found->extent.outputBytes:0,snapshotBytes);
}
const char* gxTextureFailure() { return failure; }
}
extern "C" void duskNativeSceneryTexture(const void* image,bool add){
    using namespace dusk::native;
    if(!image)return;
    readSceneryPolicy();
    const unsigned mask=sceneryImages.size()-1;
    for(unsigned n=0,h=sceneryHome(image);n<16;++n){
        auto& slot=sceneryImages[(h+n)&mask];
        if(add&&(!slot||slot==image)){if(!slot)++sceneryCount;slot=image;return;}
        if(!add&&slot==image){
            // Backward-shift deletion keeps every probe chain intact.
            unsigned hole=(h+n)&mask;slot=nullptr;--sceneryCount;
            for(unsigned k=1;k<16;++k){
                const unsigned at=(hole+k)&mask;const void* v=sceneryImages[at];if(!v)break;
                const unsigned home=sceneryHome(v);
                if(((at-home)&mask)>=((at-hole)&mask)){sceneryImages[hole]=v;sceneryImages[at]=nullptr;hole=at;k=0;}
            }
            return;
        }
        if(!slot)return;
    }
}
namespace dusk::native {
void* gpuCaptureTexture(gx::TextureHandle handle,unsigned& width,unsigned& height){
    auto* entry=findCached(handle);
    if(!entry||entry->immutable||drawScope||protectedImage(handle)||entry->extent.format!=NativeTextureFormat::rgba8||
       entry->extent.sourceMip||entry->extent.mipCount!=1||!entry->texture.data)return nullptr;
    width=entry->extent.width;height=entry->extent.height;return &entry->texture;
}
// Moves a GPU-resident capture into VRAM once, so the PICA renders straight
// into the texture its receivers sample. The console's transfer engine never
// finished the per-frame VRAM->linear copy of the shadow image (Alpha 0, run
// 10: TextureCopy job silent for 6 s on the first gameplay frame); this path
// has no copy at all.
void* gpuCaptureVramTexture(gx::TextureHandle handle,unsigned& width,unsigned& height){
    auto* entry=findCached(handle);
    if(!entry||entry->immutable||entry->captureAttachment||drawScope||protectedImage(handle)||entry->extent.format!=NativeTextureFormat::rgba8||
       entry->extent.sourceMip||entry->extent.mipCount!=1||!entry->texture.data||entry->texture.maxLevel)return nullptr;
    // Alpha 26: a pinned storage is not moved (gxTexturePinStorage).
    if(!entry->vram&&entry->pins){++pinStats.movesHeld;return nullptr;}
    if(!entry->vram){
        // The linear copy may still be read by queued draws. A VRAM image is
        // never decoded again, so its spare storage goes too.
        if(!completeGpu()||!releaseSpare(*entry))return nullptr;
        C3D_Tex moved{};
        if(!C3D_TexInitWithParams(&moved,nullptr,{entry->texture.width,entry->texture.height,0,entry->texture.fmt,GPU_TEX_2D,true}))return nullptr;
        bool bound=false;for(const auto& sampler:samplers)bound|=sampler.data==entry->texture.data;
        if(bound&&!prepareIdleTexture()){C3D_TexDelete(&moved);return nullptr;}
        for(unsigned unit=0;unit<samplers.size();++unit)if(samplers[unit].data==entry->texture.data){
            samplers[unit]=idleTexture;C3D_TexBind(unit,&samplers[unit]);unitBinds[unit].valid=false;
        }
        C3D_TexSetWrap(&moved,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
        const void* const linearCopy=entry->texture.data;
        C3D_TexDelete(&entry->texture);entry->texture=moved;
        entry->vram=true;entry->dirty=false;entry->summed=false;++gxPicaStateSerial;++gxTextureStorageSerial;noteRetired(linearCopy);
    }
    width=entry->extent.width;height=entry->extent.height;return &entry->texture;
}
bool gpuCaptureRead(gx::TextureHandle handle,std::span<std::uint8_t> out,unsigned paddedWidth,unsigned paddedHeight){
    auto* entry=findCached(handle);
    if(!entry||entry->texture.width!=paddedWidth||entry->texture.height!=paddedHeight||out.size()>entry->extent.outputBytes)return false;
    auto* pixels=entry->captureAttachment?entry->captureAttachment:entry->texture.data;
    GSPGPU_InvalidateDataCache(pixels,out.size());
    std::memcpy(out.data(),pixels,out.size());return true;
}
const void* gpuCaptureAttachment(gx::TextureHandle handle){
    const auto* entry=handle?findCached(handle):nullptr;
    return entry?entry->captureAttachment:nullptr;
}
void gpuCaptureCommit(gx::TextureHandle handle,void* attachment){
    if(auto* entry=findCached(handle)){
        // Kept PICA blocks and 2D tapes can name a physical texture address.
        if(entry->captureAttachment!=attachment)++gxTextureStorageSerial;
        entry->captureAttachment=attachment;
        entry->dirty=false;entry->gpuResident=true;entry->summed=false;entry->used=++clock;entry->frame=gx::textureFrameCounter;
    }
    ++contentSerial;invalidateGxTextureBindings();
}
void invalidateGxTextureBindings(){for(auto& b:unitBinds)b.valid=false;++gxPicaStateSerial;}
namespace {
// True when every unit from `used` on is empty afterwards (a unit holding
// another renderer's image is left bound: false).
bool detachIdleSamplers(unsigned used,C3D_Tex** units,u32& flags){
    bool changed=false,idle=true;
    for(unsigned unit=used;unit<samplers.size();++unit){
        if(units[unit]!=&samplers[unit]){idle=idle&&!units[unit];continue;}
        units[unit]=nullptr;
        flags|=BIT(23+unit);
        unitBinds[unit].valid=false;
        changed=true;
    }
    if(changed)++gxPicaStateSerial;
    return idle;
}
}
bool pruneUnusedGxTextureUnits(unsigned used){
#if defined(__3DS__)
    if(used>=samplers.size())return true;
    if(!tapeContextUsable())return false;
    // Citro3D 1.7.1 C3D_TexBind stores tex[unit] at 0x118 + unit * 4 and
    // sets C3DiF_Tex(unit). Its public call dereferences null for units 1/2
    // (texture.c: C3D_TexGetType(tex) when unitId > 0), so it is never called
    // with null here. Only detach a slot that can be identified as one of our
    // own samplers.
    auto* units=reinterpret_cast<C3D_Tex**>(reinterpret_cast<std::uintptr_t>(&__C3D_Context)+0x118);
    return detachIdleSamplers(used,units,__C3D_Context.flags);
#else
    (void)used;
    return true;
#endif
}
#if !defined(__3DS__)
bool testPruneUnusedGxTextureUnits(unsigned used,std::array<C3D_Tex*,3>& units,u32& flags){
    return detachIdleSamplers(used,units.data(),flags);
}
#endif
void gxTextureDecodeReport(){
    if(springTerrainMinified){
        OSReport("Native SP104 terrain: %u texture binds with reduced distant sampling\n",springTerrainMinified);
        springTerrainMinified=0;
    }
    for(unsigned n=0;n<recentDecodes.size();++n){const auto& d=recentDecodes[n];
        if(d.handle)OSReport("Native recent decode handle=%llu %ux%u gxfmt=%u picabytes=%u %s %.3f ms%s%s\n",(unsigned long long)d.handle,d.w,d.h,d.fmt,d.bytes,d.dirty?"dirty":"new",
            d.ticks*1000.0/dusk::native::nativeTickFrequency,d.dirty?" via=":"",d.dirty?redecodePathName(d.path):"");}
    recentDecodes={};
    // Since the previous report. Waits taken: changed re-decodes that waited,
    // plus eviction waits while spares in service held the memory (held).
    // Avoided: against the Alpha 6 rule, which waited at the first changed
    // re-decode after each invalidation. Every wait counted here follows its
    // own invalidation and changed re-decode since the previous wait, so
    // taken <= rule; a report boundary can split the pair, hence the clamp.
    // Two lines: the console OSReport keeps 255 characters (bootstrap.cpp).
    const auto now=gxTextureRedecodeStatistics();const auto& was=reportedRedecodes;
    const unsigned frames=gx::textureFrameCounter-reportedFrame;
    const auto fenced=now.fenced-was.fenced,held=now.spareHeldWaits-was.spareHeldWaits,taken=fenced+held;
    const auto rule=now.alpha6Waits-was.alpha6Waits,avoided=rule>taken?rule-taken:0;
    const double perFrame=frames?1.0/frames:0.0;
    using ull=unsigned long long;
    OSReport("Native texture re-decode GPU waits taken=%llu (%.2f ms, held=%llu) avoided=%llu of %llu by the Alpha 6 rule, per frame taken=%.2f avoided=%.2f frames=%u\n",
        ull(taken),(now.fenceTicks-was.fenceTicks)*1000.0/dusk::native::nativeTickFrequency,ull(held),
        ull(avoided),ull(rule),double(taken)*perFrame,double(avoided)*perFrame,frames);
    OSReport("Native texture re-decode paths idle=%llu spare=%llu unfenced=%llu fenced=%llu unchanged=%llu; spares=%u bytes=%lu, allocated=%llu released=%llu refused=%llu\n",
        ull(now.idle-was.idle),ull(now.spare-was.spare),ull(now.unfenced-was.unfenced),ull(fenced),ull(now.unchanged-was.unchanged),
        now.spares,static_cast<unsigned long>(now.spareBytes),ull(now.spareAllocations-was.spareAllocations),
        ull(now.spareReleases-was.spareReleases),ull(now.spareRefusals-was.spareRefusals));
    reportedRedecodes=now;reportedFrame=gx::textureFrameCounter;
    if(worldVramFree){
        unsigned images=0;
        std::size_t bytes=0;
        for(const auto& item:activeCache()){
            if(!item.worldVram)continue;
            ++images;
            bytes+=item.extent.outputBytes;
        }
        OSReport("Native world VRAM: images=%u bytes=%lu free=%lu\n",images,
            static_cast<unsigned long>(bytes),static_cast<unsigned long>(worldVramFree()));
    }
    const auto& m=mipStats;
    OSReport("Native world mips images=%u bytes=%lu made=%llu binds=%llu sampled=%llu base=%llu without=%llu kept=%llu limited=%llu refused shape=%llu alpha=%llu cap=%llu linear=%llu alloc=%llu; linear free=%lu evictions=%llu\n",
        m.images,static_cast<unsigned long>(m.bytes),ull(m.made),ull(m.worldBinds),ull(m.sampledBinds),ull(m.levelBaseBinds),ull(m.residentWithout),ull(m.madeFromRead),ull(m.gameLimited),
        ull(m.refusedShape),ull(m.refusedAlpha),ull(m.refusedCap),ull(m.refusedLinear),ull(m.refusedAllocation),
        static_cast<unsigned long>(linearSpaceFree()),ull(linearEvictions));
    // The world images of the last two pictures: with levels, and without
    // them (what a chain would add, or why none can be made).
    unsigned with{},without{},impossible{};std::size_t withBase{},withLevels{},withoutBase{},wouldAdd{};
    for(const auto& item:activeCache()){
        if(!item.handle||!item.worldUse||gx::textureFrameCounter-item.frame>1)continue;
        const auto& e=item.extent;const std::size_t base=std::size_t(e.paddedWidth)*e.paddedHeight*nativeTextureBytesPerPixel(e.format);
        if(nativeTextureGeneratedMips(e)){++with;withBase+=base;withLevels+=nativeTextureGeneratedBytes(e);continue;}
        if(e.originalMipCount>1||e.sourceMip)continue; // authored levels
        auto chain=e;
        if(!planGeneratedMips(chain,0)){++impossible;continue;}
        ++without;withoutBase+=base;wouldAdd+=nativeTextureGeneratedBytes(chain);
    }
    OSReport("Native world mips last pictures: with levels %u (base %lu B, levels %lu B); without %u (base %lu B, a chain adds %lu B); no chain possible %u\n",
        with,static_cast<unsigned long>(withBase),static_cast<unsigned long>(withLevels),without,static_cast<unsigned long>(withoutBase),
        static_cast<unsigned long>(wouldAdd),impossible);
    // The images of the last two pictures never sampled as world images,
    // with one level and 64x64 or more (the ones a far read can make slow on
    // the PICA): how many by why their draws were not world draws
    // (GxWorldMipUse::why), and the three largest.
    unsigned others[8]{};const CachedTexture* largest[3]{};
    for(const auto& item:activeCache()){
        if(!item.handle||item.worldUse||gx::textureFrameCounter-item.frame>1)continue;
        const auto& e=item.extent;
        if(e.mipCount!=1||e.width*e.height<64u*64u)continue;
        ++others[item.otherWhy&7];
        const CachedTexture* candidate=&item;
        for(auto& slot:largest)if(!slot||slot->extent.width*slot->extent.height<candidate->extent.width*candidate->extent.height)std::swap(slot,candidate);
    }
    char top[96]{};int at=0;
    for(const auto* item:largest)if(item&&at<int(sizeof(top))-24)
        at+=std::snprintf(top+at,sizeof(top)-std::size_t(at)," %ux%u f%u w%u%s",item->extent.width,item->extent.height,
            unsigned(item->extent.format),unsigned(item->otherWhy),item->immutable?"":" mutable");
    OSReport("Native world mips other images last pictures (one level, 64x64 or more) by why: 2D/effects %u projector %u indirect %u cpu %u registers %u texgen %u added %u none %u; largest%s\n",
        others[7],others[1],others[2],others[3],others[4],others[5],others[6],others[0],at?top:" -");
}
GxTextureRedecodeStatistics gxTextureRedecodeStatistics(){auto value=redecodes;value.unchanged=dirtyUnchanged;return value;}
void gxTextureBindStatistics(std::uint64_t& skips,std::uint64_t& applies){skips=bindSkips;applies=bindApplies;}
std::size_t gxTextureBytes() { return allocated; }
std::uint64_t gxTextureLinearEvictions() { return linearEvictions; }
GxWorldMipStatistics gxWorldMipStatistics(){return mipStats;}
bool releaseLeastNeededTexture(bool& fenced){
    if(releaseIdleSpare())return true; // no image lost, no wait
    CachedTexture* victim=evictionCandidate({},true);
    const auto busy=busySpareBytes();
    if(!victim&&(fenced||!busy))return false;
    if(!fenced){
        // Spares in service may hold the missing memory: counted. The wait
        // idles them, and one goes before any image.
        if(!evictionFence(busy!=0))return false;
        fenced=true;
        if(releaseIdleSpare())return true;
        if(!victim)return false;
    }
    if(!retire(*victim,copyprobe::Reason::evict))return false;
    ++linearEvictions;return true;
}
std::size_t gxTextureIdleBytes(){return idleTexture.data?256:0;}
// P53: the service image exists from start-up on; prepareIdleTexture then
// never allocates again before destroyGxTextures.
bool reserveGxTextureServiceImage(){return prepareIdleTexture();}
GxTextureHalfStatus gxTextureHalfStatus(){
    GxTextureHalfStatus result{halfAllowlistSize+sceneryCount};
    for(const auto& item:activeCache())if(item.handle&&item.extent.sourceMip){
        const auto& plan=item.extent;
        // Half admission requires power-of-two extents and sourceMip=1, so
        // the omitted GPU base has no padding. CMPR is decoded to PICA RGBA8:
        // use actual output BPP, never its GX compressed source block size.
        const std::size_t baseBytes=std::size_t(plan.originalWidth)*plan.originalHeight*
            nativeTextureBytesPerPixel(plan.format);
        ++result.residentImages;
        result.residentBytes+=plan.outputBytes;
        result.sameImagesFullBytes+=plan.outputBytes+baseBytes;
    }
    return result;
}
void invalidateGxTextures() {
    ++gxPicaStateSerial;
    if(copyprobe::enabled)copyprobe::globalInvalidate();
    // GPU-resident captures own their pixels on the GPU; the CPU bytes are stale.
    for (auto& item : cache) {
        if (item.handle&&!item.immutable&&!item.gpuResident) item.dirty = true;
        // Each GXInvalidateTexAll (every frame, JFWDisplay::preGX): a spare no
        // longer needed goes back to the budget when no queued draw reads it.
        if(item.spare.data&&gx::textureFrameCounter-item.spareNeeded>spareKeepFrames&&spareFree(item))releaseSpare(item);
    }
    decodeFence = true;alpha6Fence=true;
}
bool invalidateGxTexture(gx::TextureHandle handle){
    ++gxPicaStateSerial;
    if(copyprobe::enabled)copyprobe::imageInvalidate(handle);
    for(auto& item:cache)if(item.handle==handle){
        if(item.vram)return true; // rendered by the PICA, never from CPU bytes
        if(item.captureAttachment){item.captureAttachment=nullptr;++gxTextureStorageSerial;}
        item.dirty=true;item.gpuResident=false;item.summed=false;decodeFence=alpha6Fence=true;return true;
    }
    return true; // A registered image may not have reached a GPU binding yet.
}
bool releaseGxTexture(gx::TextureHandle handle){
    for(auto& item:cache)if(item.handle==handle){
        if(protectedImage(handle))return reject("GX texture release during protected draw");
        // Alpha 26: recordings that read a pinned storage are dropped first.
        if(item.pins)if(const auto hook=gxTexturePinnedReleaseHook){
            if(item.pins&1)hook(item.texture.data);
            if(item.pins&2)hook(item.spare.data);
        }
        // The caller already drained old uses. Repair every retired sampler
        // with a real stable service allocation before deleting this image.
        return retire(item,copyprobe::Reason::release);
    }
    return true;
}
void destroyGxTextures() {
    unitBinds={};bindSkips=bindApplies=0;
    samplers={}; // Caller has finished Citro3D; no future context/draw borrows.
    for (auto& item : cache) {
        if (item.handle) {if(copyprobe::enabled)copyprobe::retire(item.handle,copyprobe::Reason::shutdown);C3D_TexDelete(&item.texture);}
        if (item.spare.data) C3D_TexDelete(&item.spare);
        item = {};
    }
    if(idleTexture.data)C3D_TexDelete(&idleTexture);
    idleTexture={};
    if (mistPaletteTexture.data) C3D_TexDelete(&mistPaletteTexture);
    mistPaletteTexture = {};
    protectedHandles={};drawScope=false;clock=0;
    worldVramFree=nullptr;worldUpload=nullptr;
    allocated = 0;mipStats.images=0;mipStats.bytes=0;redecodes={};alpha6Fence=false;reportedRedecodes={};reportedFrame=gx::textureFrameCounter;dirtyUnchanged=0;
    fusedColorCopyEnabled=false;
    budget=4*1024*1024;cacheSlots=64;rgb565Reference=false;halfAllowlist={};halfAllowlistSize=0;
}
}
