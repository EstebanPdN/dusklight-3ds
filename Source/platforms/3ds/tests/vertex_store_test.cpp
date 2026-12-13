// Host check of runtime/vertex_store.hpp (no console needed):
//   c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined vertex_store_test.cpp -o t && ./t
#include "../runtime/vertex_store.hpp"
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using dusk::native::vertex_store::count;
std::uint32_t seen[2048];
void expect(bool ok, const char* what) {
    if (!ok) { std::printf("FAILED: %s\n", what); std::exit(1); }
}
bool clean() { for (auto word : seen) if (word) return false; return true; }
}

int main() {
    // Nothing drawn.
    auto c = count(static_cast<const std::uint16_t*>(nullptr), 0, seen);
    expect(!c.misses24 && !c.misses31 && !c.distinct && clean(), "empty draw");
    // One triangle repeated: three misses, the rest hit.
    std::vector<std::uint16_t> index;
    for (unsigned i = 0; i < 300; ++i) index.push_back(std::uint16_t(i % 3));
    c = count(index.data(), unsigned(index.size()), seen);
    expect(c.misses24 == 3 && c.misses31 == 3 && c.distinct == 3 && clean(), "one triangle repeated");
    // A ring of 24 fits both stores, a ring of 31 only the larger, a ring of 32 neither
    // (as the console's probes ring24 and ring32 behave).
    for (const unsigned ring : {16u, 24u, 31u, 32u, 64u}) {
        index.clear();
        for (unsigned i = 0; i < 6 * ring; ++i) index.push_back(std::uint16_t(1000 + i % ring));
        c = count(index.data(), unsigned(index.size()), seen);
        expect(c.distinct == ring && clean(), "ring: distinct vertices");
        expect(c.misses24 == (ring <= 24 ? ring : 6 * ring), "ring: store of 24");
        expect(c.misses31 == (ring <= 31 ? ring : 6 * ring), "ring: store of 31");
    }
    // The oldest arrival leaves, used lately or not: 0..23, then 24 pushes 0 out, then 0 misses.
    index.clear();
    for (unsigned i = 0; i < 24; ++i) index.push_back(std::uint16_t(i));
    index.push_back(0); // hit
    index.push_back(24); // miss, 0 leaves the store of 24
    index.push_back(0); // miss there, 1 leaves
    index.push_back(2); // hit
    c = count(index.data(), unsigned(index.size()), seen);
    expect(c.misses24 == 26 && c.misses31 == 25 && c.distinct == 25 && clean(), "oldest arrival leaves");
    // 8-bit indices and the highest 16-bit vertex.
    const std::uint8_t bytes[]{5, 6, 7, 7, 6, 255};
    c = count(bytes, 6, seen);
    expect(c.misses24 == 4 && c.distinct == 4 && clean(), "8-bit indices");
    const std::uint16_t edge[]{65535, 0, 65535};
    c = count(edge, 3, seen);
    expect(c.misses24 == 2 && c.distinct == 2 && clean(), "vertex 65535");
    std::puts("vertex_store_test: ok");
}
