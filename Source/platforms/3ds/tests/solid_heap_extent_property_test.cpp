// Property test of the live extent texture retention takes in a solid heap
// (JKRSolidHeap::getRemainingUsedSize, the call JUTTexture::load and the GX
// array check make; protocol item P23, I-MEM-7). Built with the real JKR heaps
// by Tools/3ds/test_texture_retention.py.
//
// Random sequences from fixed seeds of head and tail allocations (sizes 1-300,
// alignments 4-64), freeTail, freeAll and adjustSize on a solid heap, with an
// independent model of the live blocks (head sizes rounded as allocFromHead
// documents). After every step, at every block's first, middle and last byte,
// one past it, the gap and outside the heap, the answer r must be:
//   complete  a pointer into a live block gets r covering the rest of it;
//   sound     [p, p + r) lies in the heap and never touches the free gap
//             between the head and the tail (storage the next allocation
//             may hand to someone else);
//   refused   a pointer into the gap or outside the heap gets -1.
// A failure prints COUNTEREXAMPLE with its seed and step.
#include "JSystem/JKernel/JKRExpHeap.h"
#include "JSystem/JKernel/JKRSolidHeap.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

void dusk_test_arena_size(size_t size);

namespace {
std::uint32_t state = 1;
std::uint32_t next() { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state; }
using Address = std::uintptr_t;
struct Block { Address at; std::uint32_t bytes; };
struct Model {
    Address start{}, end{}, head{}, tail{};   // head: end of the padded head blocks; tail: lowest tail block
    std::vector<Block> heads, tails;
};
constexpr std::uint32_t padded(std::uint32_t size) {
    const std::uint32_t at_least = size < 4 ? 4 : size;
    return (at_least + sizeof(void*) - 1) & ~std::uint32_t(sizeof(void*) - 1);
}
struct Run { std::uint32_t seed; unsigned step{}; unsigned long long queries{}, bad{}; };
void fail(Run& r, const char* what, long long offset, long long got, long long want) {
    if (++r.bad <= 6)
        std::printf("COUNTEREXAMPLE seed=%u step=%u %s at heap offset %lld: answer %lld (%s %lld)\n", r.seed, r.step, what, offset, got,
                    *what == 'c' ? "needs at least" : "limit", want);
}
void query(Run& r, JKRSolidHeap* heap, const Model& m, Address p) {
    ++r.queries;
    const long long got = heap->getRemainingUsedSize(reinterpret_cast<const void*>(p));
    const long long offset = static_cast<long long>(p) - static_cast<long long>(m.start);
    for (const auto* list : {&m.heads, &m.tails})
        for (const auto& b : *list)
            if (p >= b.at && p < b.at + b.bytes && got < static_cast<long long>(b.at + b.bytes - p))
                fail(r, "cut: a live block is not covered", offset, got, static_cast<long long>(b.at + b.bytes - p));
    if (got < 0) return;
    const Address last = p + Address(got);
    if (p < m.start || last > m.end) fail(r, "sound: the extent leaves the heap", offset, got, static_cast<long long>(m.end - p));
    if (p < m.tail && last > m.head) fail(r, "sound: the extent reaches free storage", offset, got,
                                          static_cast<long long>(p < m.head ? m.head - p : 0));
    if (p >= m.head && p < m.tail) fail(r, "refused: a free pointer was given an extent", offset, got, -1);
}
void askAll(Run& r, JKRSolidHeap* heap, const Model& m) {
    for (const auto* list : {&m.heads, &m.tails})
        for (const auto& b : *list)
            for (Address p : {b.at, b.at + b.bytes / 2, b.at + b.bytes - 1, b.at + b.bytes}) query(r, heap, m, p);
    for (Address p : {m.start, m.head, m.head + 1, m.tail - 1, m.tail, m.end - 1, m.end, m.end + 64, m.start - 1}) query(r, heap, m, p);
    if (m.tail > m.head) query(r, heap, m, m.head + next() % (m.tail - m.head));
}
}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 400, steps = 80;
    dusk_test_arena_size(256 * 1024);
    auto* root = JKRExpHeap::createRoot(1, false);
    if (!root) { std::printf("COUNTEREXAMPLE setup: no root heap\n"); return 1; }
    unsigned long long queries = 0, bad = 0, allocations = 0;
    unsigned failing = 0;
    for (std::uint32_t seed = 1; seed <= seeds; ++seed) {
        Run r{seed};
        state = seed * 2654435761u; if (!state) state = 1;
        auto* heap = JKRSolidHeap::create(2048 + next() % 4096, root, false);
        if (!heap) { std::printf("COUNTEREXAMPLE seed=%u: heap not created\n", seed); return 1; }
        Model m;
        m.start = reinterpret_cast<Address>(heap->getStartAddr());
        m.end = m.tail = reinterpret_cast<Address>(heap->getEndAddr());
        m.head = m.start;
        for (r.step = 1; r.step <= steps && r.bad < 6; ++r.step) {
            const unsigned op = next() % 100;
            const std::uint32_t size = 1 + next() % 300;
            const int align = 4 << (next() % 5);
            if (op < 45) {
                if (auto* p = heap->alloc(size, align)) {
                    const auto at = reinterpret_cast<Address>(p);
                    m.heads.push_back({at, size});
                    m.head = at + padded(size);
                    ++allocations;
                }
            } else if (op < 80) {
                if (auto* p = heap->alloc(size, -align)) {
                    const auto at = reinterpret_cast<Address>(p);
                    m.tails.push_back({at, size});
                    m.tail = at;
                    ++allocations;
                }
            } else if (op < 88) {
                heap->freeTail();
                m.tails.clear();
                m.tail = m.end;
            } else if (op < 93) {
                heap->freeAll();
                m.heads.clear();
                m.tails.clear();
                m.head = m.start;
                m.tail = m.end;
            } else if (m.tails.empty() && op < 96) {
                // mDoExt_adjustSolidHeap: the heap shrinks to its head blocks
                // (32-byte steps); what remains is all used.
                if (heap->adjustSize() >= 0) {
                    m.end = reinterpret_cast<Address>(heap->getEndAddr());
                    m.head = m.tail = m.end;
                }
            }
            askAll(r, heap, m);
        }
        queries += r.queries; bad += r.bad; failing += r.bad != 0;
        heap->destroy();
    }
    std::printf("solid-heap-extent: %u seeds x %u steps, %llu allocations, %llu pointers asked, %llu counterexamples in %u seeds\n",
                seeds, steps, allocations, queries, bad, failing);
    return bad ? 1 : 0;
}
