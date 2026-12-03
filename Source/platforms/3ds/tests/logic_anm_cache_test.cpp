// Host test of the animation file cache (runtime/logic_anm_cache.hpp,
// logic.txt anmcache): a kept file comes back byte for byte for the same
// index and buffer size only, the ring keeps the newest records within its
// arena, and a model of the reads (random indices and sizes, as a stream of
// animation changes) never returns bytes that differ from the file.
#include "../runtime/logic_anm_cache.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using dusk::native::AnmFileCache;

namespace {

// The content a read of file `index` would write (a deterministic pattern).
std::vector<std::uint8_t> file(unsigned index, std::uint32_t size) {
    std::vector<std::uint8_t> bytes(size);
    std::uint32_t x = index * 2654435761u + 12345u;
    for (auto& b : bytes) {
        x = x * 1103515245u + 12345u;
        b = std::uint8_t(x >> 16);
    }
    return bytes;
}

std::uint32_t sizeOf(unsigned index) { return 128 + (index * 7919u) % 9000u; }

constexpr std::uint32_t kTables = AnmFileCache::tableBytes();

void testHitAndKey() {
    alignas(32) static std::uint8_t arena[kTables + 64 * 1024];
    static AnmFileCache cache;
    assert(!cache.attach(arena, kTables + 1024));  // too small: refused
    assert(cache.attach(arena, sizeof(arena)));
    std::uint32_t size = 0;
    assert(cache.find(5, 0x1000, &size) == nullptr);
    const auto f = file(5, 1000);
    assert(cache.keep(5, 0x1000, f.data(), 1000));
    const std::uint8_t* got = cache.find(5, 0x1000, &size);
    assert(got != nullptr && size == 1000 && std::memcmp(got, f.data(), 1000) == 0);
    // Another buffer size is another read (the decoder stops at the buffer).
    assert(cache.find(5, 0x800, &size) == nullptr);
    assert(cache.find(6, 0x1000, &size) == nullptr);
    // Too large for the arena's eighth: refused, nothing kept.
    const auto big = file(7, 9000);
    assert(!cache.keep(7, 0x4000, big.data(), 9000));
    assert(cache.find(7, 0x4000, &size) == nullptr);
    // The tables sit in the arena, before the records.
    assert(cache.capacity() == 64 * 1024);
    assert(cache.counters().hits == 1 && cache.counters().kept == 1 && cache.counters().refused == 1);
    // Out of range indices are never kept.
    assert(!cache.keep(AnmFileCache::maxFiles, 0x1000, f.data(), 1000));
}

void testRingEviction() {
    alignas(32) static std::uint8_t arena[kTables + 64 * 1024];
    static AnmFileCache cache;
    assert(cache.attach(arena, sizeof(arena)));
    // 8 KiB records: 8 fit; the ninth evicts the first.
    for (unsigned i = 0; i < 8; i++) {
        const auto f = file(i, 8192);
        assert(cache.keep(i, 0x4000, f.data(), 8192));
    }
    assert(cache.records() == 8 && cache.usedBytes() == 64 * 1024);
    std::uint32_t size;
    const auto f8 = file(8, 8192);
    assert(cache.keep(8, 0x4000, f8.data(), 8192));
    assert(cache.find(0, 0x4000, &size) == nullptr);
    for (unsigned i = 1; i <= 8; i++) {
        const std::uint8_t* got = cache.find(i, 0x4000, &size);
        const auto f = file(i, 8192);
        assert(got != nullptr && size == 8192 && std::memcmp(got, f.data(), 8192) == 0);
    }
    // A record that does not fit at the end wraps to the start and evicts
    // what it covers, oldest first.
    const auto f9 = file(9, 7600);
    assert(cache.keep(9, 0x4000, f9.data(), 7600));
    assert(cache.find(9, 0x4000, &size) != nullptr && size == 7600);
    // Keeping a file again replaces its entry; the old record is garbage
    // that its eviction must not invalidate the new entry with.
    const auto f2 = file(2, 8192);
    assert(cache.keep(2, 0x4000, f2.data(), 8192));
    for (unsigned i = 10; i < 20; i++) {
        const auto f = file(i, 4096);
        cache.keep(i, 0x4000, f.data(), 4096);
    }
    for (unsigned i = 0; i < 20; i++) {
        std::uint32_t n = 0;
        if (const std::uint8_t* got = cache.find(i, 0x4000, &n)) {
            const auto f = file(i, n);
            assert(std::memcmp(got, f.data(), n) == 0);
        }
    }
}

void testModel() {
    alignas(32) static std::uint8_t arena[kTables + 512 * 1024];
    static AnmFileCache cache;
    assert(cache.attach(arena, sizeof(arena)));
    std::uint32_t rng = 77;
    unsigned hits = 0, reads = 0;
    for (unsigned step = 0; step < 200000; step++) {
        rng = rng * 1664525u + 1013904223u;
        // A working set of ~60 files most of the time, the whole archive sometimes.
        const unsigned index = (rng >> 8) % 100 < 90 ? (rng >> 16) % 60 : (rng >> 12) % 1059;
        const std::uint32_t bufferSize = (index % 3 == 0) ? 0x3800 : 0x1000;
        std::uint32_t size = sizeOf(index);
        if (size > bufferSize) size = bufferSize;
        const auto want = file(index, size);
        std::uint32_t got = 0;
        reads++;
        if (const std::uint8_t* bytes = cache.find(index, bufferSize, &got)) {
            hits++;
            assert(got == size && std::memcmp(bytes, want.data(), size) == 0);
        } else {
            cache.keep(index, bufferSize, want.data(), size);
        }
        assert(cache.usedBytes() <= cache.capacity());
    }
    std::printf("model: reads %u hits %u (%.1f %%), kept %u evicted %u moved %u records %u bytes %u of %u\n", reads, hits,
                100.0 * hits / reads, cache.counters().kept, cache.counters().evicted, cache.counters().moved, cache.records(),
                cache.usedBytes(), cache.capacity());
    assert(hits > reads * 85 / 100);
}

}  // namespace

int main() {
    testHitAndKey();
    testRingEviction();
    testModel();
    std::printf("logic_anm_cache: all checks passed\n");
    return 0;
}
