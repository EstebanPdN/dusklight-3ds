#include "memory_peaks.hpp"

#include "application_dump_ctru.hpp"
#include "aram_profile.hpp"

#include "../gx_geometry_pica.hpp"
#include "../gx_texture_pica.hpp"
#include "font_pages.hpp"
#include "ram_cuts.hpp"
#include "gx_compact_cache.hpp"
#include "gx_copy_images.hpp"
#include "gx_framebuffer.hpp"
#include "gx_state.hpp"
#include "gx_worker.hpp"
#include "texture_resources.hpp"
#include "JSystem/JKernel/JKRExpHeap.h"
#include "JSystem/JKernel/JKRAram.h"
#include "JSystem/JKernel/JKRAramHeap.h"
#include "JSystem/JAudio2/JASHeapCtrl.h"
#include <dolphin/ar.h>
#include "JSystem/JKernel/JKRHeap.h"
#include "m_Do/m_Do_ext.h"
#include <3ds.h>
#include <dolphin/os.h>
#include <malloc.h>
#include <unistd.h>

extern "C" {
extern char* fake_heap_start; // libctru: the libc heap, after the main stack it carves from the start
extern char* fake_heap_end;
extern u32 __ctru_heap_size, __ctru_linear_heap_size, __stacksize__;
extern unsigned long __malloc_max_sbrked_mem; // newlib: the most the heap ever claimed
extern u8 __start__[], __end__[];
}

namespace dusk::native::memory_peaks {
namespace {
struct Watched {
    const char* name;
    JKRHeap* (*heap)();
    bool leaf; // its pages are its own: "system" and "root" hold the other heaps
    Lowest free, largest;
};
// The game's heaps inside its arena (memory_budget.hpp). The own free bytes
// of "system" and "root" are what was never given to a child heap.
Watched watched[] = {
    {"zelda", +[]() -> JKRHeap* { return mDoExt_getZeldaHeap(); }, true, {}, {}},
    {"game", +[]() -> JKRHeap* { return mDoExt_getGameHeap(); }, true, {}, {}},
    {"archive", +[]() -> JKRHeap* { return mDoExt_getArchiveHeap(); }, true, {}, {}},
    {"j2d", +[]() -> JKRHeap* { return mDoExt_getJ2dHeap(); }, true, {}, {}},
    {"command", +[]() -> JKRHeap* { return mDoExt_getCommandHeap(); }, false, {}, {}},
    {"system", +[]() -> JKRHeap* { return JKRHeap::getSystemHeap(); }, false, {}, {}},
    {"root", +[]() -> JKRHeap* { return JKRHeap::getRootHeap(); }, false, {}, {}},
};
Lowest linearFree, vramFree, aramAudioFree, aramGraphFree;
Lowest applicationFree;
unsigned applicationSamples{},belowThirtyPercent{};
Highest textures, geometry, copies, offscreen, fontPages, textureResources, textureObjects, staticGeometry;
bool eachPicture;
unsigned samples;

std::uint32_t read(Watched& entry, JKRHeap* heap) {
    const auto available=std::uint32_t(heap->getTotalFreeSize());
    entry.free.note(available);
    entry.largest.note(std::uint32_t(heap->getFreeSize()));
    return available;
}
// The arena comes from fresh pages (zeros) and JKernel fills nothing in this
// build, so a page that is still all zeros was never used by anything, the
// take-everything-then-give-back heaps of actor creation included: the size
// less this is the most the heap ever held, to the page. `run`: the longest
// stretch of such pages (what could leave the heap without moving a block).
struct Untouched { std::uint32_t bytes, run; };
Untouched untouched(JKRHeap* heap) {
    constexpr std::uintptr_t page = 4096;
    const auto begin = (reinterpret_cast<std::uintptr_t>(heap->getStartAddr()) + page - 1) & ~(page - 1);
    const auto end = reinterpret_cast<std::uintptr_t>(heap->getEndAddr()) & ~(page - 1);
    std::uint32_t pages = 0, run = 0, longest = 0;
    for (auto at = begin; at < end; at += page) {
        const auto* word = reinterpret_cast<const std::uint32_t*>(at);
        const auto* const last = word + page / sizeof(*word);
        while (word < last && !*word) ++word;
        if (word == last) { ++pages; if (++run > longest) longest = run; }
        else run = 0;
    }
    return {std::uint32_t(pages * page), std::uint32_t(longest * page)};
}
std::uint32_t libcBytes() { return std::uint32_t(fake_heap_end - fake_heap_start); }
// The main thread's stack is the first __stacksize__ bytes of the libc heap
// (libctru moves it there before main); it starts as zeros and grows down.
std::uint32_t stackDeepest() {
    const auto* bottom = reinterpret_cast<const std::uint32_t*>(fake_heap_start - __stacksize__);
    const auto* top = reinterpret_cast<const std::uint32_t*>(fake_heap_start);
    const auto* word = bottom;
    while (word < top && !*word) ++word;
    return std::uint32_t(reinterpret_cast<const char*>(top) - reinterpret_cast<const char*>(word));
}
}

void setEveryPicture(bool on) { eachPicture = on; }
bool everyPicture() { return eachPicture; }

void sample() {
    ++samples;
    const auto linear=linearSpaceFree();
    linearFree.note(linear);
    std::uint32_t audio=0,graph=0,uncommitted=0;
    // The ARAM stand-in (aram.cpp, 16 MiB of the libc heap): the audio heap
    // (JASKernel, 10 MiB) and the graph heap (JKRAram) inside it.
    if (ARCheckInit()) {
        if (auto* heap=JASKernel::getAramHeap()) {
            audio=heap->getTotalFreeSize();
            aramAudioFree.note(audio);
        }
        if (JKRAram::getManager() != nullptr && JKRAram::getAramHeap() != nullptr) {
            graph=JKRAram::getAramHeap()->getTotalFreeSize();
            aramGraphFree.note(graph);
        }
        // A zero-length query reads the allocation counters without scanning pages.
        if(eachPicture)uncommitted=ARGetSize()-aram::pageStats(0,0).committedBytes;
    }
    vramFree.note(vramSpaceFree());
    std::uint32_t arenaFree=0;
    for (auto& entry : watched)
        if (auto* heap = entry.heap()) arenaFree+=read(entry, heap);
    if(eachPicture){
        // JKR free lists exclude child heaps. libc already owns the arena and
        // committed ARAM, so count their unused storage once. VRAM is separate.
        const auto region=osGetMemRegionSize(MEMREGION_APPLICATION);
        const auto used=osGetMemRegionUsed(MEMREGION_APPLICATION);
        const auto inUse=std::uint32_t(mallinfo().uordblks);
        if(region&&used<=region&&inUse<=libcBytes()){
            const std::uint64_t available=std::uint64_t(region-used)+libcBytes()-inUse+
                linear+arenaFree+audio+(graph>uncommitted?graph-uncommitted:0);
            if(available<=region){
                ++applicationSamples;
                applicationFree.note(std::uint32_t(available));
                if(available*10<std::uint64_t(region)*3)++belowThirtyPercent;
            }
        }
    }
    textures.note(std::uint32_t(gxTextureBytes()));
    geometry.note(std::uint32_t(gxGeometryBytes()));
    copies.note(std::uint32_t(copyImageBytes()));
    offscreen.note(std::uint32_t(offscreenFramebufferBytes()));
    fontPages.note(std::uint32_t(fontPageBytes()));
    textureResources.note(std::uint32_t(textureResourceBytes()));
    unsigned used = 0, capacity = 0;
    gx::textureObjectUsage(used, capacity);
    textureObjects.note(used);
    if (const auto* cache = gx::staticCompactCache()) staticGeometry.note(std::uint32_t(cache->bytesUsed()));
}

namespace { bool censusSkipped = false; }

void write(std::FILE* file) {
    sample();
    using ul = unsigned long;
    const auto region = ul(osGetMemRegionSize(MEMREGION_APPLICATION)), used = ul(osGetMemRegionUsed(MEMREGION_APPLICATION));
    const auto unreserved = region >= used ? region - used : 0ul;
    // The packager's rule (Tools/3ds/memory_budget.py): 256 KiB of the region stay free.
    constexpr ul reserve = 256 * 1024;
    std::fprintf(file, "[memory peaks]\npeaks_read=%s (%u samples)\n"
        "region_bytes=%lu\nregion_used=%lu\nregion_free=%lu\nimage_bytes=%lu\nimage_room_keeping_256k=%lu\n",
        eachPicture ? "every picture (SD switch memory-peaks.txt)" : "every 30 pictures",
        samples, region, used, unreserved, ul(__end__ - __start__), unreserved > reserve ? unreserved - reserve : 0ul);
    if (used > region) std::fputs("region_counter_valid=0\n",file);
    const auto heap = mallinfo();
    if(eachPicture)std::fprintf(file,
        "application_free_samples=%u\napplication_free_lowest=%lu\napplication_below_30_percent=%u\n",
        applicationSamples,ul(applicationSamples?applicationFree.value():0),belowThirtyPercent);
    const auto claimedPeak = ul(__malloc_max_sbrked_mem);
    std::fprintf(file, "libc_heap_bytes=%lu\nlibc_claimed_peak=%lu\nlibc_never_claimed=%lu\nlibc_claimed_now=%lu\n"
        "libc_in_use_now=%lu\nlibc_free_chunks_now=%lu\nmain_stack_bytes=%lu\nmain_stack_deepest=%lu\n",
        ul(libcBytes()), claimedPeak, ul(libcBytes()) - claimedPeak, ul(heap.arena), ul(heap.uordblks), ul(heap.fordblks),
        ul(__stacksize__), ul(stackDeepest()));
    std::fprintf(file, "linear_heap_bytes=%lu\nlinear_free_lowest=%lu\nlinear_free_now=%lu\nvram_free_lowest=%lu\n",
        ul(__ctru_linear_heap_size), ul(linearFree.value()), ul(linearSpaceFree()), ul(vramFree.value()));
    for (auto& entry : watched)
        if (auto* live = entry.heap()) {
            std::fprintf(file, "lowest_heap_%s=size %lu free %lu block %lu (now free %lu block %lu)", entry.name,
                ul(live->getHeapSize()), ul(entry.free.value()), ul(entry.largest.value()), ul(live->getTotalFreeSize()),
                ul(live->getFreeSize()));
            if (entry.leaf) {
                const auto never = untouched(live);
                std::fprintf(file, " never_written %lu longest_run %lu", ul(never.bytes), ul(never.run));
            }
            std::fputc('\n', file);
        }
    unsigned objects = 0, objectCapacity = 0;
    gx::textureObjectUsage(objects, objectCapacity);
    const auto* cache = gx::staticCompactCache();
    // Allocated at the first capture (benchmark_capture.hpp, tour_visual_capture.hpp);
    // until branch ramcut they were 1.5 MiB of bss in every session.
    std::fprintf(file, "capture_storage_bytes=%lu\n", ul(captureStorageBytes()));
    {
        std::size_t peak = 0, capacity = 0;
        residentIndexUsage(peak, capacity);
        std::fprintf(file, "ram_cuts=%s\nresident_index_peak=%lu of %lu\n", ramcuts::text(), ul(peak), ul(capacity));
        // The GX worker's record ring (libc, 1 MiB at gx-overlap level 1-2):
        // the most bytes queued at once since the start.
        const auto& queue = gxworker::queue();
        std::fprintf(file, "gx_worker_ring_peak=%lu of %lu\ngx_worker_ring_full=%llu\n",
                     ul(queue.counters().ringPeakWords * 4),ul(std::size_t(queue.capacityWords()) * 4),
                     static_cast<unsigned long long>(queue.counters().ringFull));
    }
    std::fprintf(file, "texture_cache_peak=%lu\ngeometry_peak=%lu\ncopy_images_peak=%lu\noffscreen_peak=%lu\n"
        "font_pages_peak=%lu\ntexture_resources_peak=%lu\ntexture_objects_peak=%lu of %u\nstatic_geometry_peak=%lu of %lu\n",
        ul(textures.highest), ul(geometry.highest), ul(copies.highest), ul(offscreen.highest), ul(fontPages.highest),
        ul(textureResources.highest), ul(textureObjects.highest), objectCapacity, ul(staticGeometry.highest),
        ul(cache ? cache->capacity() : 0));
    // ARAM: the storage is calloc'd and only transfers write it, so a page of
    // zeros was never used (wave data of silence would read as unused too:
    // a lower bound of the use). last_written_end: the end of the highest
    // page with data, what the storage could shrink to without moving a block.
    if (ARCheckInit()) {
        const auto size = ARGetSize();
        const auto storage = aram::pageStats(0, size);
        std::fprintf(file, "aram_bytes=%lu\naram_committed_bytes=%lu\naram_never_written=%lu\naram_last_written_end=%lu\n"
            "aram_tail_commit_offset=%lu\naram_tail_commit_bytes=%lu\n"
            "aram_audio_bytes=%lu\naram_audio_free_lowest=%lu\naram_graph_bytes=%lu\naram_graph_free_lowest=%lu\n",
            ul(size), ul(storage.committedBytes), ul(storage.zeroBytes), ul(storage.lastNonzeroPageEnd),
            ul(storage.tailCommitOffset), ul(storage.tailCommitBytes),
            ul(JASKernel::getAramSize()), ul(aramAudioFree.value()),
            ul(JKRAram::getManager() != nullptr && JKRAram::getAramHeap() != nullptr ? JKRAram::getAramHeap()->mSize : 0),
            ul(aramGraphFree.value()));
    }
    if (!censusSkipped) writeCensus(file);
}

void skipCensus(bool on) { censusSkipped = on; }

void log() {
    using ul = unsigned long;
    const auto region = osGetMemRegionSize(MEMREGION_APPLICATION);
    const auto used = osGetMemRegionUsed(MEMREGION_APPLICATION);
    OSReport("Native memory peaks: samples=%u libc never claimed=%lu linear free=%lu VRAM free=%lu region free=%lu; %s\n",
        samples, ul(libcBytes()) - ul(__malloc_max_sbrked_mem), ul(linearFree.value()), ul(vramFree.value()),
        region >= used ? ul(region - used) : 0ul,
        eachPicture ? "read every picture" : "read every 30 pictures");
    for (const auto& entry : watched)
        if (entry.free.value() != UINT32_MAX)
            OSReport("Native heap low: %s free=%lu largest=%lu bytes\n",
                entry.name, ul(entry.free.value()), ul(entry.largest.value()));
}
}
