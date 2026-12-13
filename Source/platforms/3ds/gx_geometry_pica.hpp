#pragma once
#include <cstdint>
#include "runtime/gx_gpu_geometry.hpp"
#include "runtime/gx_alpha_interval.hpp"
namespace dusk::native::gx { class StaticCompactCache; struct RigidVertexPlan; namespace resident_cull { struct Runs; } }
namespace dusk::native {
// Immutable GPU meshes: upload once, retain until destroyGxGeometry after GPU drain.
// Handles are process-lifetime slots, never recycled; total storage is bounded.
bool uploadStaticGxGeometry(const gx::GpuGeometryBatch&,unsigned& handle);
bool submitStaticGxGeometry(unsigned handle);
std::size_t staticGxGeometryBytes();
bool initializeGxGeometry();
void destroyGxGeometry(); // Only after C3D_Fini / completed GPU work.
// Successful blocking C3D_FrameBegin must precede begin. End precedes
// C3D_FrameEnd. Empty capture frames do not open the geometry arena.
bool beginGxGeometryFrame();
bool endGxGeometryFrame();
// Flush newly committed arena bytes before every GPU queue submission. Pending
// CPU reservations are excluded until commit; successful flushes alone advance
// the watermark. No draw reads the arena before this publication boundary.
bool flushGxGeometry();
// For a list Citro3D submits by itself (GX_ProcessCommandList wrap): the list
// is always sent (dropping it would leave the frame waiting for its P3D
// interrupt), so the flush is tried twice and every list sent with geometry
// still unflushed is counted (K-CACHE-1, tests/gx_cache_rule_property_test.cpp).
bool flushGxGeometryForList();
unsigned unflushedGxLists();
bool flushPendingGxGeometry();
// Console A/B switch: publish arena bytes with the kernel cache flush instead
// of a GSP request (same range, no IPC round trip). Off until hardware confirms it.
void setGxGeometryKernelFlush(bool enabled);
bool reserveGxGeometry(std::size_t vertices,std::size_t indices,gx::GpuGeometryBatch&);
// HUD tape (runtime/hud_tape.cpp). Between the two calls every reservation
// comes from a second buffer that frame begins do not reset. end returns
// false when the recording cannot be kept: the buffer overflowed (the rest of
// the pass used the frame arena), a flush failed or a draw left a reservation.
bool beginGxTapeGeometry();
bool endGxTapeGeometry();
// Alpha 26: the HUD tape's vertex memory (null before its first recording).
const void* gxTapeGeometryMemory(std::size_t& bytes);
// hudchange verify (hud_tape_ctru.cpp): the bytes the last recording took.
std::size_t gxTapeGeometryLastUsed();
// Retained 2D screens (runtime/screen_tape.hpp). A third buffer that frame
// begins do not reset, shared by every kept recording. A recording either
// takes the bytes after the last one (at = gxScreenGeometryAppend) or writes
// over a region an earlier recording of the same owner had (at, capacity),
// which must not be in any command list still to be run. begin is false when
// nothing is left or another recording is open; end returns false like
// endGxTapeGeometry and gives where the recording's bytes start and how many
// they are (appended bytes stay taken either way: commands of this frame
// refer to them). recycle starts the buffer again: only when no command list
// refers to it (frame begin) and every recording was dropped.
inline constexpr std::size_t gxScreenGeometryAppend=~std::size_t(0);
bool beginGxScreenGeometry(std::size_t at=gxScreenGeometryAppend,std::size_t capacity=0);
bool endGxScreenGeometry(std::size_t& at,std::size_t& bytes);
void recycleGxScreenGeometry();
// Alpha 25: the retained screens' geometry buffer (null before its first
// use). A recording whose draws read buffers only there does not depend on
// the resident pools (runtime/screen_tape_scan.hpp).
const void* gxScreenGeometryMemory(std::size_t& bytes);
std::size_t gxScreenGeometryUsed();
std::size_t gxScreenGeometryCapacity();
// The frame arena starts again from its beginning at each frame and when it
// is reclaimed within a frame. The caster diagnostics count how often a
// retained draw survives one of those restarts.
std::uint32_t gxGeometryArenaGeneration();
// Give transient caster inputs frame lifetime. Resident inputs are borrowed.
// Retained bytes are published before the atlas draws and recycled only at
// the next GPU-fenced frame begin.
bool retainGxCasterGeometry(const void*& vertices,std::size_t availableVertexBytes,
                            const std::uint16_t*& indices,unsigned indexCount);
bool publishGxCasterGeometry();
// The next draw sends its attribute layout and vertex buffers through
// Citro3D's getters again (complete re-send), as at frame begin. Between two
// such points a layout or buffer equal to Citro3D's copy is not sent again.
void invalidateGxGeometryBindings();
// What the draws sent: complete attribute layouts and buffer blocks, layouts
// and buffers left as they were, and buffer changes sent as the first buffer's
// three registers only. Cumulative.
struct GxBindingStatistics {std::uint64_t layoutsSent{},layoutsKept{},buffersSent{},buffersKept{},buffersFirstOnly{};};
GxBindingStatistics gxBindingStatistics();
bool cancelGxGeometry(const gx::GpuGeometryBatch&);
// Pending CPU-only layout change; never flushes, commits or waits.
bool shrinkGxGeometry(gx::GpuGeometryBatch&,std::size_t vertices,std::size_t indices,bool externalVertices=false);
// Caller binds shader, transform uniform, raster/material/texture state first.
// The shared GX shader consumes position4/color4/three independent UV2 streams.
// Success invalidates mutable batch access. No per-draw allocation or CPU copy.
// clipSpace: the positions are clip coordinates (the hardware clip guard
// applies); false for layouts a rigid shader transforms on the GPU.
bool submitGxGeometry(const gx::GpuGeometryBatch&,bool clipSpace=true);
// Two equal-size vertex halves share indices. The callback sets material/fog
// state per triangle, without changing attribute/buffer bindings or geometry.
// All bytes commit before any callback can flush the queue.
bool submitGxTrianglePairs(const gx::GpuGeometryBatch&,bool (*beforePass)(bool fog,void*),void*);
// A base and additive contribution use the two vertex halves. An optional
// third pass reuses the contribution half to apply fog after saturation.
// Mesh mode additionally reserves a second index span for reverse triangle order.
bool submitGxTrianglePasses(const gx::GpuGeometryBatch&,bool applyFog,bool mesh,
                            bool (*beforePass)(unsigned pass,void*),void*);
bool submitGxMeshPair(const gx::GpuGeometryBatch&,bool (*beforePass)(bool fog,void*),void*);
// Same immutable vertices for both disjoint alpha tests, interleaved per
// triangle to retain blending/depth order. Callback may only change draw state.
bool submitGxTriangleAlphaPairs(const gx::GpuGeometryBatch&,bool (*beforePass)(bool second,void*),void*);
// The same two alpha tests as whole-mesh passes (all triangles with the first,
// then all with the second): two draws. Only for blends whose result does not
// depend on the order of the fragments (see picaAlphaUnionMesh).
bool submitGxAlphaUnionMesh(const gx::GpuGeometryBatch&,bool (*beforePass)(bool second,void*),void*);
// Four passes per immutable triangle, committed before the first callback.
// All address/geometry checks precede commit. Failure after commit is fatal.
bool submitGxTriangleAlphaInterval(const gx::GpuGeometryBatch&,bool (*beforePass)(gx::AlphaIntervalPass,void*),void*);
// An optional persistent index subset changes the draw, leaving the original arena reservation intact.
bool submitGxCompactRigidGeometry(const gx::GpuGeometryBatch&,const void* resident=nullptr,bool multiTexture=false,bool wide=false,
                                  std::span<const std::uint16_t> selected={});
bool submitGxCompactFogGeometry(const gx::GpuGeometryBatch&,const gx::RigidVertexPlan&,unsigned& indexCount);
void redrawGxGeometry(std::span<const std::uint16_t>);
// Native engine resident draws: persistent vertices/indices, no frame arena.
bool drawResidentRigid(const void* vertices,const std::uint16_t* indices,unsigned indexCount,bool multiTexture,bool retained=false);
#if defined(__3DS__)
// Attempts a smaller equivalent strip for an immutable, resident range.
// False leaves the caller's original triangle draw available.
bool drawResidentRigidStrip(const void* vertices,const std::uint16_t* indices,unsigned indexCount,bool multiTexture);
void reportResidentRigidStrips();
#endif
// The index buffer word C3D_DrawElements writes for `indices` under the
// buffer context the last draw set ((physical address - base) | 1 << 31, 16-bit
// indices). False without one (the host, an address below the base).
bool gxIndexBufferWord(const void* indices,std::uint32_t& word);
// Optional index-only copy into the current frame arena. Capacity failure
// leaves the ordinary resident draw available and never waits for the GPU.
const std::uint16_t* stageGxIndexRuns(std::span<const std::uint16_t> source,const gx::resident_cull::Runs& runs);
bool stageFoliageGeometry(const void*& sceneVertices,const std::uint16_t*& sceneIndices,unsigned& sceneCount,
                          unsigned vertices,const std::uint16_t* full,const gx::resident_cull::Runs& visible,
                          std::span<const std::uint16_t> recipe,const std::array<float,4>* rows);
const std::uint16_t* allocateResidentIndices(const std::uint16_t* source,unsigned count);
std::uint32_t residentIndexEpoch();
bool residentIndexRange(const std::uint16_t* indices,unsigned count);
// The list a resident draw sends for `indices` when the order of its
// triangles is free (perf_features.hpp vertexOrder): its twin, the same
// triangles ordered for the PICA's vertex store, made at the first call and
// kept until the resident pool is emptied; or `indices` itself (a list outside
// the pool, under 16 triangles, no fewer misses, no room, or first seen in a
// picture that has spent its 3 ms of ordering: asked again at the next draw,
// so whoever keys on the list's pointer sees the plain one first and the twin
// later). The thread that draws.
const std::uint16_t* orderedResidentIndices(const std::uint16_t* indices,unsigned count);
// One line of what the twins did since the start: lists seen, twins kept, their
// misses of a store of 24 before and after, draws sent with a twin.
void reportOrderedResidentIndices();
// The resident index pool: the most it held since the start, and its size
// ([memory peaks] resident_index_peak; ram_cuts.hpp indices).
void residentIndexUsage(std::size_t& peakBytes,std::size_t& capacityBytes);
// Attach a GPU-readable linear pool to the native static geometry cache.
bool attachResidentStaticGeometry(gx::StaticCompactCache&,std::size_t bytes);
const char* gxGeometryFailure();
std::size_t gxGeometryBytes();
}
