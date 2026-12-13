#pragma once
#include "runtime/gx_state.hpp"
#include "runtime/gx_world_mip_use.hpp"
#include "runtime/texture_gx.hpp"
namespace dusk::native {
// Configure an empty cache before original startup. Hard maximum 12 MiB/256
// images stays inside the existing16 MiB linear heap. Defaults4 MiB/64 for
// diagnostics. No live storage, binding or budget may change through this call.
// Reference mode changes GX RGB565 storage only, for same-binary A/B runs.
// It is accepted only while the cache is empty, like the budget selection.
// Optional fourth argument copies <=64 SHA-256 source identities into the
// empty cache. Empty means off. Each entry must be audited as world-only,
// immutable, normalized-UV, nonprojective content across ALL its uses/aliases;
// immutable opaque pixels alone do not prove this. Projected admitted content
// fails closed before allocation/binding. GX4 or all-mip opaque GX14 only;
// CMPR remains decoded RGBA8. No wildcard or scene/handle policy.
// Before configureGxTextureCache: false keeps RGBA8 for every converted
// format (SD switch texture-compact-off.txt; Alpha 12 default on).
void setGxTextureCompact(bool on);
// The upload callback must finish reading the staging allocation before returning.
using WorldTextureUpload = bool (*)(void* destination,void* source,std::size_t bytes);
void setWorldTextureVram(std::uint32_t (*spaceFree)(),WorldTextureUpload upload);
bool configureGxTextureCache(std::size_t bytes,unsigned images,bool rgb565Rgba8Reference=false,
                             std::span<const NativeTextureFingerprint> halfResolutionAllowlist={},
                             bool enableFusedColorCopy=false);
// A draw protects all of its consumed images before any binding/eviction.
// Pressure may retire unprotected least-recently-used GPU conversions only
// after actual queue completion. Their live CPU resource/token stays intact.
// The second (ping-pong) storage of a dynamic image is released first, with
// no wait once no queued draw can read it.
class GxTextureDrawScope {
    bool active{};
public:
    explicit GxTextureDrawScope(std::span<const gx::Texture> textures);
    ~GxTextureDrawScope();
    explicit operator bool()const{return active;}
    GxTextureDrawScope(const GxTextureDrawScope&)=delete;
    GxTextureDrawScope& operator=(const GxTextureDrawScope&)=delete;
};
// The primary mist borrows unit 1 after binding its ordinary image. Only a
// tracked previous sampler can be restored, so an unknown binding refuses.
class GxMistPaletteBinding {
    bool active{};
public:
    GxMistPaletteBinding() = default;
    ~GxMistPaletteBinding();
    GxMistPaletteBinding(const GxMistPaletteBinding&) = delete;
    GxMistPaletteBinding& operator=(const GxMistPaletteBinding&) = delete;
    bool bind();
};
// An ordered GX invalidation forces reconversion at the next binding.
// Units 0..2 retain separate sampler metadata while sharing cached pixel data.
// The caller supplies the matching shader UV output and handles inactive units.
// GPU-resident EFB capture: the cached RGBA8 texture of a copy image (null when
// not resident/eligible) and the commit that marks it current without a decode.
void* gpuCaptureTexture(gx::TextureHandle,unsigned& width,unsigned& height); // C3D_Tex*
// The same texture, moved once into VRAM so the PICA can render into it.
void* gpuCaptureVramTexture(gx::TextureHandle,unsigned& width,unsigned& height); // C3D_Tex*
// A completed render may borrow a capture surface instead of writing the
// cached allocation. The producer must resolve it before reusing that surface.
const void* gpuCaptureAttachment(gx::TextureHandle);
void gpuCaptureCommit(gx::TextureHandle,void* attachment=nullptr);
// Diagnostic: copy the resident texture bytes (after the GPU finished).
bool gpuCaptureRead(gx::TextureHandle,std::span<std::uint8_t> out,unsigned paddedWidth,unsigned paddedHeight);
// Forget cached unit bindings (frame begin, or any foreign C3D_TexBind).
void invalidateGxTextureBindings();
// Detaches this file's samplers from the units from `used` on (never through
// C3D_TexBind(unit, nullptr), which reads through the null pointer for units
// 1 and 2 in Citro3D 1.7.1). True when those units are all empty afterwards;
// false when one holds another renderer's image or the context layout is not
// the one checked (tape_context.hpp).
bool pruneUnusedGxTextureUnits(unsigned used);
// Profiled report: recent decodes, then two lines since the previous report,
// re-decode GPU waits and re-decode paths/spares (each under the 255-character
// console OSReport limit).
void gxTextureDecodeReport();
// Changed re-decodes since startup, by how the CPU write was kept away from
// pixels that queued draws may still read: a completion since the last
// invalidation (unfenced), storage last bound in an earlier frame (idle), the
// image's second storage (spare, ping-pong), or a full GPU wait (fenced).
// Unchanged sources are skipped with no decode. Spares count in gxTextureBytes.
// alpha6Waits counts the waits the Alpha 6 rule took (the first changed
// re-decode after each invalidation). spareHeldWaits counts eviction waits
// taken while spares in service held the missing memory, which Alpha 6 might
// not have taken. fenceTicks is the time of the fenced and spare-held waits.
struct GxTextureRedecodeStatistics {
    std::uint64_t unfenced{},idle{},spare{},fenced{},unchanged{};
    std::uint64_t alpha6Waits{},spareHeldWaits{},fenceTicks{};
    std::uint64_t spareAllocations{},spareReleases{},spareRefusals{};
    unsigned spares{};std::size_t spareBytes{};
};
GxTextureRedecodeStatistics gxTextureRedecodeStatistics();
void gxTextureBindStatistics(std::uint64_t& skips,std::uint64_t& applies);
// mipUse (worldMips, runtime/perf_features.hpp): a unit of a world-model draw
// may sample generated mip levels (runtime/gx_world_mips.hpp says which).
bool bindGxTexture(const gx::Texture& texture, float& scaleU, float& scaleV,unsigned unit=0,bool projective=false,
                   GxWorldMipUse mipUse={});
// The LOD bias added to the game's own for a chain made here (not for a
// chain the game authored and this code only continued). Once, at startup,
// before any image is bound; -2..2 levels.
void setGxWorldMipBias(float levels);
// The bias set last (Native Link PICA keeps the sampler words bound under it).
float gxWorldMipBias();
// worldMips memory and decisions since start (tour report, measured dump).
struct GxWorldMipStatistics {
    unsigned images{};        // resident images with generated levels
    std::size_t bytes{};      // their generated levels' bytes (linear memory)
    std::uint64_t made{};     // images given levels
    std::uint64_t worldBinds{},sampledBinds{}; // world-use binds; of them sampling generated levels
    // Binds of images that carry generated levels at their base level while
    // the improvement is on: other uses of a world image (rare), or a world
    // draw path that does not pass its use (Alpha 21: the worker's record
    // replays). Compare with sampledBinds.
    std::uint64_t levelBaseBinds{};
    std::uint64_t refusedShape{},refusedAlpha{},refusedCap{},refusedLinear{},refusedAllocation{};
    std::uint64_t residentWithout{}; // world-use binds of an image already stored without levels
    // Images given levels made from the last level the game reads, before
    // the end of its authored chain (texture_gx.hpp mipKept).
    std::uint64_t madeFromRead{};
    // World-use binds of an image with generated levels made from a level
    // after the last one the bind reads (gxLastLevelRead): sampled exactly as
    // the game samples it.
    std::uint64_t gameLimited{};
    // Sampled binds read at the game's own level of detail by `mipeven`
    // (perf_features.hpp More::mipEven) instead of the sharper world bias.
    std::uint64_t evenBinds{};
};
GxWorldMipStatistics gxWorldMipStatistics();
// The checksum the cache keeps of an image the game can rewrite (header,
// palette and texels), taken now. False when the image cannot be inspected.
bool gxTextureSourceSum(const gx::Texture& texture,std::uint64_t& sum);
// Alpha 25, retained screens (runtime/screen_tape_scan.hpp): every storage
// given up by a step of gxTextureStorageSerial after `serial` (a retired
// image and its spare, a released spare, the linear copy of an image moved to
// VRAM). False when the log no longer holds all of them. Thread that draws.
bool gxTextureStorageRetiredSince(std::uint32_t serial,void (*visit)(const void* data,void* context),void* context);
// Alpha 26, retained screens and the HUD tape: a replay sends the words of a
// recording, never bindGxTexture, so the images it reads looked unused to the
// eviction rule (oldest unused first) and went first under memory pressure;
// the replay was then refused and the screen missing from that picture. The
// cache slots and the storage each holds now, and a replay counting as a use
// of a slot's image (nothing when the slot holds other storage since).
// Thread that draws.
unsigned gxTextureSlotCount();
const void* gxTextureSlotData(unsigned slot); // null: empty
void gxTextureTouchSlot(int slot,const void* data);
// Native Link PICA (runtime/link_pica.hpp): the slot of the cache that holds
// `handle` now and its storage (`data`), for gxTextureTouchSlot; -1 and null
// when no slot holds it. Thread that draws.
int gxTextureSlotFor(gx::TextureHandle handle,const void*& data);
// Alpha 26, image pins: a storage read by a 2D recording the game thread may
// queue a replay of in this picture (runtime/screen_tape_ctru.cpp pinImages,
// the HUD tape) is pinned. A pinned storage is not evicted while another one
// can go (counted when one is: `forced`), not released as an idle spare and
// not moved to VRAM; so a queued replay is never refused for it. Pins are set
// by the thread that draws, or at frame begin with the worker idle, and all go
// at the next frame begin. `slot` is a hint (gxTextureTouchSlot). False: no
// storage of the cache at `data` any more.
bool gxTexturePinStorage(int slot,const void* data);
void gxTextureUnpinAll();
struct GxTexturePinStatistics {
    std::uint64_t pinned{},missing{};   // pins set; storages asked for but gone
    std::uint64_t forced{};             // pinned storage evicted: nothing else was left
    std::uint64_t movesHeld{};          // VRAM moves refused for a pin
    std::uint64_t released{};           // pinned storage the game released (releaseGxTexture)
};
GxTexturePinStatistics gxTexturePinStatistics();
// Told, on the thread that owns the GPU, before the storage of an image the
// game releases is freed while pinned: recordings that read it are dropped
// before the game thread decides on their replay (screen_tape_ctru.cpp).
inline void (*gxTexturePinnedReleaseHook)(const void* data)=nullptr;
// P38 (runtime/hud_tape_ctru.cpp): told on the thread that draws whenever a
// pinned storage is given up (evicted, released), with the entry's two
// storages; and asked by the eviction choice whether a pinned storage is one
// a queued HUD replay will read: such storage goes after every other one.
inline void (*gxTexturePinGiveUpHook)(const void* texture,const void* spare)=nullptr;
inline bool (*gxTexturePinHeldHook)(const void* data)=nullptr;
// Unit 0 after bindGxTexture: PICA projection mode (per-pixel divide by the
// third coordinate) or plain 2D. False when no texture is bound to unit 0.
bool setGxTextureProjection(bool projective);
const char* gxTextureFailure();
std::size_t gxTextureBytes(); // Live PICA allocations in the bounded cache.
// Cached images released because the linear heap refused a new image.
std::uint64_t gxTextureLinearEvictions();
// Render owner: release the cached image the current frame needs least (one
// GPU fence first, tracked by the caller's flag). Spare storage goes first: an
// idle one with no wait, one still in service after that fence. False when
// nothing can go.
bool releaseLeastNeededTexture(bool& fenced);
std::size_t gxTextureIdleBytes(); // At most 256 bytes for retired, unused unit bindings.
// Start-up, after configureGxTextureCache (P53): allocates that 256-byte
// service image now, so that no later release, eviction or move to VRAM that
// must repoint a texture unit can fail because the linear heap refuses it
// (a failed release makes collect() fail, which game_startup treats as
// fatal). Kept until destroyGxTextures. False (gxTextureFailure) when the
// heap refuses it here.
bool reserveGxTextureServiceImage();
struct GxTextureHalfStatus {
    std::size_t policyEntries{}, residentImages{}, residentBytes{}, sameImagesFullBytes{};
};
// Render owner only. A bounded metadata scan, with no pixel reads/allocation.
// Full bytes are a counterfactual for exactly these resident images, not a
// measured whole-cache/whole-RAM saving (eviction can change the resident set).
GxTextureHalfStatus gxTextureHalfStatus();
// Render owner only. No pixels are read or changed here; the next binding
// validates its current borrowed view, decodes into GPU storage no queued draw
// reads (or waits for the GPU) and flushes it before that image is sampled.
// Also releases spare storage unused for a while once it is idle.
void invalidateGxTextures();
bool invalidateGxTexture(gx::TextureHandle); // Render owner, after completion.
bool releaseGxTexture(gx::TextureHandle); // Render owner, after completion.
void destroyGxTextures(); // Only after C3D_Fini has drained GPU work.
}

namespace dusk::native {
struct ColorCopyPlan;
// Experimental resident refresh. Only configureGxTextureCache may set the flag;
// it is OFF by default and reset at teardown. No startup I/O/live option parser.
extern bool fusedColorCopyEnabled;
enum class FusedColorCopyResult { skipped, published, failed };
// Internal synchronous GXCopyTex color/nonindexed branch only, after completed
// readback. No pointer/lease escapes. Skipped guarantees neither output changed.
FusedColorCopyResult refreshResidentColorCopy(gx::TextureHandle,const ColorCopyPlan&,
    std::span<const std::byte> completedReadback,std::span<std::uint8_t> ownedBti);
}
