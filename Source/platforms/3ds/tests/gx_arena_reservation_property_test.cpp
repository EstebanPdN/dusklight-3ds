// I-MEM-10 (CL Alpha 9, protocol P23): a draw decoded into the geometry arena
// returns the part of its reservation it did not fill.
//
// The arena is the real one (runtime/gx_gpu_geometry.cpp, GpuGeometryArena),
// the class gx_geometry_pica.cpp reserves every transient draw from; the
// draw adapter calls shrinkGxGeometry (= shrinkPending) when it filled fewer
// vertices or indices than it reserved (gx_command_draw.cpp; SD switch
// arena-shrink-off.txt keeps whole reservations).
//
// Properties, against an independent layout reference (vertex stream at the
// cursor rounded up to 16 bytes, index stream at the vertex end rounded up to
// 16 bytes, 60-byte GpuVertex, 2-byte indices):
// - A1 after reserve(V,I), shrinkPending(v,i) and commit, the cursor is exactly
//   the end of the (v,i) layout: the reservation gave back end(V,I)-end(v,i)
//   bytes, and the next reservation starts right after the kept part;
// - A2 the kept vertex prefix and index prefix keep their values (the index
//   stream moves down to its smaller aligned start);
// - A3 a refused shrink changes nothing: cursor, the pending batch, every byte;
// - A4 a cancelled reservation gives everything back (cursor unchanged);
// - A5 shrinking never grows: a request for more than was reserved is refused.
// Exhaustive over V 3..40, I 3..60 (multiples of 3), every v <= V and i <= I
// that the shrink admits, and the 8 cursor positions modulo 16 a committed
// draw can leave; then random sequences
// of reserve/shrink/commit/cancel over a real-sized arena.
// Negative control (--keep-whole): commit without the shrink, as with
// arena-shrink-off.txt or before Alpha 9; A1 must fail.
// usage: gx-arena-reservation-property-test [sequences] [--keep-whole]
#include "../runtime/gx_gpu_geometry.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace dusk::native::gx;

namespace {
struct Random {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return n ? unsigned(next() % n) : 0; }
};

bool keepWhole = false;
unsigned long long failures = 0, cases = 0, refusedShrinks = 0, returnedBytes = 0, sequenceOperations = 0;

void fail(const char* what, unsigned long long seed, std::size_t a, std::size_t b, std::size_t c, std::size_t d) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE %s seed=%llu values=%zu %zu %zu %zu\n", what, seed, a, b, c, d);
}
std::size_t align16(std::size_t x) { return (x + 15) & ~std::size_t(15); }
// Independent reference of the arena layout.
std::size_t layoutEnd(std::size_t cursor, std::size_t vertices, std::size_t indices) {
    const std::size_t start = align16(cursor);
    return align16(start + vertices * sizeof(GpuVertex)) + indices * sizeof(std::uint16_t);
}

struct Arena {
    std::vector<std::byte> memory;
    std::byte* base{};
    GpuGeometryArena arena;
    explicit Arena(std::size_t bytes) : memory(bytes + 16) {
        base = memory.data() + ((16 - reinterpret_cast<std::uintptr_t>(memory.data()) % 16) % 16);
        if (!arena.attach({base, bytes}) || !arena.begin()) { std::puts("arena setup failed"); std::exit(1); }
    }
};

void fill(GpuGeometryBatch& b, Random& r, std::size_t vertexLimit) {
    for (auto& v : b.vertices) std::memset(&v, int(r.below(256)), sizeof(v));
    for (auto& i : b.indices) i = std::uint16_t(r.below(unsigned(vertexLimit)));
}

// One reserve -> (shrink) -> commit/cancel step on `a`, checked against the reference.
void step(Arena& a, Random& r, unsigned long long seed, std::size_t V, std::size_t I, std::size_t v, std::size_t i, bool cancel) {
    const std::size_t before = a.arena.used();
    GpuGeometryBatch b;
    if (!a.arena.reserve(V, I, b)) return;  // no room: nothing to check
    ++cases;
    if (reinterpret_cast<std::byte*>(b.vertices.data()) != a.base + align16(before))
        fail("A1 reservation does not start at the rounded cursor", seed, before, V, I, 0);
    // The draw writes only indices below the vertices it keeps (it fills fewer).
    fill(b, r, v);
    const std::vector<std::byte> vertexPrefix(reinterpret_cast<std::byte*>(b.vertices.data()),
                                              reinterpret_cast<std::byte*>(b.vertices.data()) + v * sizeof(GpuVertex));
    const std::vector<std::uint16_t> indexPrefix(b.indices.begin(), b.indices.begin() + std::ptrdiff_t(i));
    if (cancel) {
        if (!a.arena.cancel(b)) fail("A4 cancel refused", seed, before, V, I, 0);
        if (a.arena.used() != before) fail("A4 cancel moved the cursor", seed, before, a.arena.used(), V, I);
        return;
    }
    if (!keepWhole) {
        // A3: a refused shrink (more than reserved, or not a triangle count) changes nothing.
        // Everything a shrink could touch: the committed bytes and the reservation.
        const std::vector<std::byte> all(a.base, a.base + layoutEnd(before, V, I));
        GpuGeometryBatch copy = b;
        const std::size_t badV = V + 1 + r.below(4), badI = r.below(2) ? I + 3 : (i > 3 ? i - 1 : 4);
        if (a.arena.shrinkPending(copy, badV, i) || a.arena.shrinkPending(copy, v, badI)) {
            fail("A5 shrink to more than reserved (or a non-triangle count) accepted", seed, V, I, badV, badI);
            return;
        }
        ++refusedShrinks;
        if (copy.vertices.data() != b.vertices.data() || copy.indices.data() != b.indices.data() || copy.ticket != b.ticket ||
            a.arena.used() != before || std::memcmp(all.data(), a.base, all.size()) != 0)
            fail("A3 a refused shrink changed the arena", seed, V, I, v, i);
        if (!a.arena.shrinkPending(b, v, i)) { fail("A1 an admissible shrink was refused", seed, V, I, v, i); return; }
    }
    if (!a.arena.commit(b)) { fail("A1 commit refused", seed, V, I, v, i); return; }
    const std::size_t expected = layoutEnd(before, v, i);
    if (a.arena.used() != expected) fail("A1 the cursor is not the end of the kept part", seed, before, a.arena.used(), expected, V * 1000 + v);
    if (!keepWhole) returnedBytes += layoutEnd(before, V, I) - expected;
    if (std::memcmp(vertexPrefix.data(), b.vertices.data(), vertexPrefix.size()) != 0)
        fail("A2 the kept vertex prefix changed", seed, V, I, v, i);
    if (b.vertices.size() != (keepWhole ? V : v) || b.indices.size() != (keepWhole ? I : i))
        fail("A2 the batch does not hold the kept counts", seed, b.vertices.size(), b.indices.size(), v, i);
    for (std::size_t n = 0; n < i; ++n)
        if (b.indices[n] != indexPrefix[n]) { fail("A2 a kept index changed", seed, n, b.indices[n], indexPrefix[n], i); break; }
    if (!keepWhole && reinterpret_cast<std::byte*>(b.indices.data()) != a.base + align16(align16(before) + v * sizeof(GpuVertex)))
        fail("A1 the kept indices are not at the smaller aligned start", seed, before, v, i, 0);
}
}  // namespace

int main(int argc, char** argv) {
    unsigned sequences = 200;
    for (int n = 1; n < argc; ++n) {
        if (!std::strcmp(argv[n], "--keep-whole")) keepWhole = true;
        else sequences = unsigned(std::strtoul(argv[n], nullptr, 10));
    }
    // Exhaustive small domain: every (V,I,v,i) after each of the 8 cursor
    // positions modulo 16 a committed draw can leave (cursors are even: a
    // pad of 3 vertices and k = 0, 3, ..., 21 indices ends at 192 + 2k).
    unsigned long long exhaustive = 0;
    Random r{0x9e3779b97f4a7c15ull};
    for (std::size_t pad = 0; pad <= 21; pad += 3)
        for (std::size_t V = 3; V <= 40; ++V)
            for (std::size_t I = 3; I <= 60; I += 3) {
                Arena a(64 * 1024);
                for (std::size_t v = 3; v <= V; ++v)
                    for (std::size_t i = 3; i <= I; i += 3) {
                        if (!a.arena.end() || !a.arena.begin()) { std::puts("arena restart failed"); return 1; }
                        GpuGeometryBatch first;
                        if (pad && (!a.arena.reserve(3, pad, first) || !a.arena.commit(first))) { std::puts("pad failed"); return 1; }
                        const unsigned long long seed = ((pad * 64 + V) * 64 + I) * 4096 + v * 64 + i;
                        step(a, r, seed, V, I, v, i, false);
                        ++exhaustive;
                    }
            }
    // Random sequences over a real-sized arena (the game's is 1.5 MiB; here 256 KiB fills and restarts).
    for (unsigned sequence = 1; sequence <= sequences; ++sequence) {
        Random local{sequence * 0xd1b54a32d192ed03ull + 7};
        Arena a(256 * 1024);
        for (unsigned op = 0; op < 400; ++op) {
            ++sequenceOperations;
            const std::size_t V = 3 + local.below(local.below(8) ? 200 : 4000);
            const std::size_t I = 3 * (1 + local.below(local.below(8) ? 200 : 2000));
            const std::size_t v = 3 + local.below(unsigned(V - 2));
            const std::size_t i = 3 * (1 + local.below(unsigned(I / 3)));
            const std::size_t before = a.arena.used();
            GpuGeometryBatch probe;
            if (!a.arena.reserve(V, I, probe)) {  // full: restart, as a GPU-fenced reclaim does
                if (!a.arena.end() || !a.arena.begin()) { std::puts("arena restart failed"); return 1; }
                continue;
            }
            a.arena.cancel(probe);
            if (a.arena.used() != before) fail("A4 cancel moved the cursor", sequence, before, a.arena.used(), V, I);
            step(a, local, 1000000ull + sequence * 1000ull + op, V, I, v, i, local.below(10) == 0);
        }
    }
    std::printf("arena reservations: %llu exhaustive cases (V 3-40, I 3-60, every kept v,i, 8 cursor positions mod 16), %u sequences (%llu operations), "
                "%llu reservations checked, %llu refused shrinks unchanged, %llu bytes given back, %llu counterexamples%s\n",
                exhaustive, sequences, sequenceOperations, cases, refusedShrinks, returnedBytes, failures,
                keepWhole ? " (negative control: whole reservations kept)" : "");
    return failures ? 1 : 0;
}
