// Who holds the memory of the application region at the moment of a report:
// the "[memory census]" lines after "[memory peaks]" (memory_peaks.hpp).
//
// The [memory peaks] figures give each budget's size and lowest free bytes,
// not what the used bytes are. A console run then left ~14 MB of the libc
// heap with no name (2026-12-09 census). This section names them:
//
// - libc: newlib's chunks are walked from the start of its heap to the top
//   chunk under the malloc lock. Every chunk in use of 16 KiB or more is
//   listed with the address of a word that points into it: first in the
//   load image's data and bss (a static owner), then inside another chunk in
//   use (the container is listed too, with its own static owner), then in
//   the game's JKR arena. Tools/3ds/memory_census.py turns the addresses
//   into symbols with the build's ELF and prints the accounting table.
// - linear: a word of the image or of a libc chunk that holds the start of a
//   linear block (libctru's linearGetSize answers for a start only) gives the
//   block and its owner. Blocks known only to libctru's own tree nodes (libc
//   chunks of 32 bytes or less) are listed without an owner.
// - ARAM stand-in (aram.cpp): the pages never written in the audio heap and
//   in the graph heap separately, and each top-level child of the audio heap
//   (the game's sound sections) with its own never-written pages.
//
// Read-only: nothing is allocated or freed (fixed tables below; the lines are
// printed after the malloc lock is released). The scan reads ~30 MB, tens of
// milliseconds at the end of a zone report; census_ms gives the time taken.
#include "memory_peaks.hpp"
#include "gx_worker_sync.hpp"
#include "JSystem/JAudio2/JASHeapCtrl.h"
#include "JSystem/JKernel/JKRAram.h"
#include "JSystem/JKernel/JKRAramHeap.h"
#include "JSystem/JKernel/JKRHeap.h"
#include <3ds.h>
#include <dolphin/ar.h>
#include <malloc.h>
#include <reent.h>
#include <algorithm>
#include <cstdint>

extern "C" {
extern void* __malloc_av_[];     // newlib mallocr.c: av_[2] is the top chunk
extern char* __malloc_sbrk_base; // the first byte newlib took from sbrk, or -1
extern u8 __exidx_end[], __end__[];
extern u32 __ctru_linear_heap, __ctru_linear_heap_size;
}

namespace dusk::native::memory_peaks {
namespace {
using Address = std::uintptr_t;
constexpr std::uint32_t listedBytes = 16 * 1024;
enum Where : std::uint8_t { none, image, chunk, arena };
const char* whereText(std::uint8_t where) {
    switch (where) { case image: return "image"; case chunk: return "chunk"; case arena: return "arena"; default: return "none"; }
}
struct Listed { Address at; std::uint32_t bytes; Address owner, container; std::uint32_t containerBytes; std::uint8_t where; };
struct Container { Address at; std::uint32_t bytes; Address owner; };
struct State {
    Listed chunks[512]; unsigned chunkCount, chunksUnlisted; std::uint64_t unlistedBytes;
    Container containers[96]; unsigned containerCount;
    Listed blocks[384]; unsigned blockCount, blocksUnlisted;
    std::uint64_t inUse, freeBytes, smallBytes; unsigned chunkTotal, smallCount;
    std::uint32_t topBytes; bool broken;
    Address libcLow, libcTop, arenaAt, aramAt;
    std::uint32_t unreadableBytes;
};
State state; // the image scan skips this object: its words are census data

std::uint32_t word(Address at) { return *reinterpret_cast<const std::uint32_t*>(at); }
// The chunk header is 8 bytes before the address malloc returned.
std::uint32_t chunkBytes(Address header) { return word(header + 4) & ~3u; }

// Every chunk between the heap's start and the top chunk; `visit(header,
// bytes, inUse)`. False when a header does not fit (then nothing is trusted).
template<typename Visit> bool walk(Visit&& visit) {
    for (Address at = state.libcLow; at < state.libcTop;) {
        const auto bytes = chunkBytes(at);
        if (bytes < 16 || bytes & 7 || bytes > state.libcTop - at) return false;
        const bool inUse = word(at + bytes + 4) & 1u; // the next chunk's PREV_INUSE
        visit(at, bytes, inUse);
        at += bytes;
    }
    return true;
}
// The listed chunk whose payload holds `value` (chunks[] is in address order).
Listed* listedChunk(Address value) {
    unsigned low = 0, high = state.chunkCount;
    while (low < high) {
        const unsigned mid = (low + high) / 2;
        auto& c = state.chunks[mid];
        if (value < c.at) high = mid;
        else if (value >= c.at + c.bytes - 8) low = mid + 1;
        else return &c;
    }
    return nullptr;
}
Listed* listedBlock(Address value) {
    for (unsigned n = 0; n < state.blockCount; ++n) if (state.blocks[n].at == value) return &state.blocks[n];
    return nullptr;
}
bool inLibc(std::uint32_t value) { return value - state.libcLow < state.libcTop - state.libcLow; }
bool inLinear(std::uint32_t value) { return value - __ctru_linear_heap < __ctru_linear_heap_size; }

template<typename Visit> void scanReadableWords(Address from, Address to, Visit&& visit) {
    const auto skipFrom = reinterpret_cast<Address>(&state), skipTo = skipFrom + sizeof(state);
    for (Address at = (from + 3) & ~Address(3); at < to;) {
        // A live malloc chunk can span a page the kernel has protected. Heap
        // headers alone cannot tell us which parts of its payload can be read.
        MemInfo info{};
        PageInfo page{};
        const auto result = svcQueryMemory(&info, &page, at);
        const auto regionEnd = std::uint64_t(info.base_addr) + info.size;
        if (R_FAILED(result) || info.base_addr > at || regionEnd <= at) {
            state.unreadableBytes += to - at;
            return;
        }
        const auto end = Address(std::min<std::uint64_t>(to, regionEnd));
        if (info.state != MEMSTATE_FREE && (info.perm & MEMPERM_READ)) {
            for (; end - at >= sizeof(std::uint32_t); at += sizeof(std::uint32_t)) {
                if (at < skipFrom || at >= skipTo) visit(at, word(at));
            }
        } else {
            state.unreadableBytes += end - at;
        }
        at = end;
    }
}

// A word that names a linear block start: list the block (16 KiB or more),
// owned by `owner` unless the word lies in one of libctru's tree nodes.
void noteLinear(std::uint32_t value, Address owner, Where where, Address container, std::uint32_t containerBytes) {
    auto* block = listedBlock(value);
    if (!block) {
        const auto bytes = std::uint32_t(linearGetSize(reinterpret_cast<void*>(Address(value))));
        if (bytes < listedBytes) return;
        if (state.blockCount == sizeof(state.blocks) / sizeof(state.blocks[0])) { ++state.blocksUnlisted; return; }
        block = &state.blocks[state.blockCount++];
        *block = {value, bytes, 0, 0, 0, none};
    }
    if (block->where == none && !(where == chunk && containerBytes <= 32))
        *block = {block->at, block->bytes, owner, container, containerBytes, std::uint8_t(where)};
}
// One pass over [from, to): words that point into a listed chunk without an
// owner yet, and (`linear`) words that hold a linear block start.
void scan(Address from, Address to, Where where, Address container, std::uint32_t containerBytes, bool linear) {
    scanReadableWords(from, to, [&](Address at, std::uint32_t value) {
        if (inLibc(value)) {
            if (auto* c = listedChunk(value); c && c->where == none && !(at >= c->at && at < c->at + c->bytes))
                *c = {c->at, c->bytes, at, container, containerBytes, std::uint8_t(where)};
        } else if (linear && inLinear(value)) noteLinear(value, at, where, container, containerBytes);
    });
}
unsigned neverWritten(const std::uint8_t* from, std::uint32_t bytes) {
    unsigned pages = 0;
    for (std::uint32_t at = 0; at + 4096 <= bytes; at += 4096) {
        const auto* w = reinterpret_cast<const std::uint32_t*>(from + at);
        unsigned n = 0;
        while (n < 1024 && !w[n]) ++n;
        pages += n == 1024;
    }
    return pages * 4096u;
}
}

void writeCensus(std::FILE* file) {
    using ul = unsigned long;
    const auto started = svcGetSystemTick();
    // Nothing queued for the second-core worker may allocate linear memory
    // while libctru's block tree is read.
    syncGxWorker();
    state = {};
    if (__malloc_sbrk_base == reinterpret_cast<char*>(-1)) return;
    auto* root = JKRHeap::getRootHeap();
    const auto arenaPointer = root ? reinterpret_cast<Address>(root->getStartAddr()) : 0;
    const auto aramPointer = ARCheckInit() ? reinterpret_cast<Address>(ARGetStorageAddress()) : 0;
    __malloc_lock(_REENT);
    state.libcLow = (reinterpret_cast<Address>(__malloc_sbrk_base) + 7) & ~Address(7);
    state.libcTop = reinterpret_cast<Address>(__malloc_av_[2]);
    state.topBytes = chunkBytes(state.libcTop);
    state.broken = !walk([](Address at, std::uint32_t bytes, bool inUse) {
        ++state.chunkTotal;
        if (!inUse) { state.freeBytes += bytes; return; }
        state.inUse += bytes;
        if (bytes < listedBytes) { state.smallBytes += bytes; ++state.smallCount; return; }
        if (state.chunkCount == sizeof(state.chunks) / sizeof(state.chunks[0])) { ++state.chunksUnlisted; state.unlistedBytes += bytes; return; }
        state.chunks[state.chunkCount++] = {at + 8, bytes, 0, 0, 0, none};
    });
    for (unsigned n = 0; n < state.chunkCount; ++n) {
        const auto& c = state.chunks[n];
        if (arenaPointer - c.at < c.bytes) state.arenaAt = c.at;
        if (aramPointer - c.at < c.bytes) state.aramAt = c.at;
    }
    if (!state.broken) {
        // Static owners, then owners inside other chunks (their payloads; the
        // arena and the ARAM stand-in are not read here), then the arena.
        scan(reinterpret_cast<Address>(__exidx_end), reinterpret_cast<Address>(__end__), image, 0, 0, true);
        walk([](Address at, std::uint32_t bytes, bool inUse) {
            if (!inUse || at + 8 == state.arenaAt || at + 8 == state.aramAt) return;
            scan(at + 8, at + bytes, chunk, at + 8, bytes, true);
        });
        if (state.arenaAt) {
            const auto* c = listedChunk(state.arenaAt);
            if (c) scan(c->at, c->at + c->bytes - 8, arena, 0, 0, false);
        }
        // The containers that are not listed themselves: their static owners.
        for (unsigned n = 0; n < state.chunkCount; ++n) {
            const auto& c = state.chunks[n];
            if (c.where != chunk || listedChunk(c.container)) continue;
            bool known = false;
            for (unsigned k = 0; k < state.containerCount; ++k) known |= state.containers[k].at == c.container;
            if (!known && state.containerCount < sizeof(state.containers) / sizeof(state.containers[0]))
                state.containers[state.containerCount++] = {c.container, c.containerBytes - 8, 0};
        }
        if (state.containerCount) {
            scanReadableWords(reinterpret_cast<Address>(__exidx_end), reinterpret_cast<Address>(__end__),
                [](Address at, std::uint32_t value) {
                    if (!inLibc(value)) return;
                    for (unsigned k = 0; k < state.containerCount; ++k) {
                        auto& c = state.containers[k];
                        if (!c.owner && value - c.at < c.bytes) c.owner = at;
                    }
                });
        }
    }
    __malloc_unlock(_REENT);

    std::fprintf(file, "[memory census]\ncensus_libc=chunks %u in_use %llu free %llu top %lu small_chunks %u small_bytes %llu listed %u unlisted %u unlisted_bytes %llu walk %s arena %08lx aram %08lx\n",
        state.chunkTotal, (unsigned long long)state.inUse, (unsigned long long)state.freeBytes, ul(state.topBytes), state.smallCount,
        (unsigned long long)state.smallBytes, state.chunkCount, state.chunksUnlisted, (unsigned long long)state.unlistedBytes,
        state.broken ? "broken" : "ok", ul(state.arenaAt), ul(state.aramAt));
    for (unsigned n = 0; n < state.chunkCount; ++n) {
        const auto& c = state.chunks[n];
        std::fprintf(file, "census_libc_chunk=%08lx %lu owner %08lx %s", ul(c.at), ul(c.bytes - 8), ul(c.owner), whereText(c.where));
        if (c.where == chunk) std::fprintf(file, " in %08lx %lu", ul(c.container), ul(c.containerBytes - 8));
        std::fputc('\n', file);
    }
    for (unsigned k = 0; k < state.containerCount; ++k)
        std::fprintf(file, "census_libc_container=%08lx %lu owner %08lx %s\n", ul(state.containers[k].at), ul(state.containers[k].bytes),
            ul(state.containers[k].owner), state.containers[k].owner ? "image" : "none");
    std::uint64_t listedLinear = 0;
    for (unsigned n = 0; n < state.blockCount; ++n) listedLinear += state.blocks[n].bytes;
    std::fprintf(file, "census_linear=heap %lu used %lu listed %u listed_bytes %llu unlisted %u\n", ul(__ctru_linear_heap_size),
        ul(__ctru_linear_heap_size - linearSpaceFree()), state.blockCount, (unsigned long long)listedLinear, state.blocksUnlisted);
    for (unsigned n = 0; n < state.blockCount; ++n) {
        const auto& b = state.blocks[n];
        std::fprintf(file, "census_linear_block=%08lx %lu owner %08lx %s", ul(b.at), ul(b.bytes), ul(b.owner), whereText(b.where));
        if (b.where == chunk) std::fprintf(file, " in %08lx %lu", ul(b.container), ul(b.containerBytes - 8));
        std::fputc('\n', file);
    }
    if (ARCheckInit()) {
        const auto* storage = static_cast<const std::uint8_t*>(ARGetStorageAddress());
        const ul size = ARGetSize();
        auto* audio = JASKernel::getAramHeap();
        const ul audioAt = ul(reinterpret_cast<Address>(audio->getBase())), audioBytes = audio->getSize();
        const ul audioNever = audioAt + audioBytes <= size ? neverWritten(storage + audioAt, audioBytes) : 0;
        ul graphAt = 0, graphBytes = 0, graphNever = 0;
        if (JKRAram::getManager() != nullptr && JKRAram::getAramHeap() != nullptr) {
            const auto* graph = JKRAram::getAramHeap();
            graphAt = graph->mHeadAddress; graphBytes = graph->mTailAddress - graph->mHeadAddress;
            if (graphAt + graphBytes <= size) graphNever = neverWritten(storage + graphAt, graphBytes);
        }
        std::fprintf(file, "census_aram=audio_at %lu audio_bytes %lu audio_never_written %lu graph_at %lu graph_bytes %lu graph_never_written %lu\n",
            audioAt, audioBytes, audioNever, graphAt, graphBytes, graphNever);
        // A child's free bytes are what its own children leave; a leaf (a
        // loaded wave archive) has none and reads all free: never_written is
        // the use that counts.
        unsigned listed = 0;
        for (auto* child = audio->getFirstChild(); child != audio->getEndChild() && listed < 48; child = child->getNextChild(), ++listed) {
            auto* heap = child->getObject();
            const ul at = ul(reinterpret_cast<Address>(heap->getBase())), bytes = heap->getSize();
            std::fprintf(file, "census_aram_audio_child=offset %lu bytes %lu children %lu free %lu never_written %lu\n", at, bytes,
                ul(heap->mTree.getNumChildren()), ul(heap->getTotalFreeSize()), at + bytes <= size ? ul(neverWritten(storage + at, bytes)) : 0ul);
        }
    }
    std::fprintf(file, "census_unreadable_bytes=%lu\ncensus_ms=%lu\n", ul(state.unreadableBytes),
        ul((svcGetSystemTick() - started) / (SYSCLOCK_ARM11 / 1000)));
}
}
