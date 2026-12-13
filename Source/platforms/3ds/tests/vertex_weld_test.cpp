// Host check of runtime/vertex_weld.hpp (no console needed):
//   c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined vertex_weld_test.cpp -o t && ./t
#include "../runtime/vertex_weld.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using dusk::native::vertex_weld::weld;
dusk::native::vertex_weld::Scratch scratch;
void expect(bool ok, const char* what) {
    if (!ok) { std::printf("FAILED: %s\n", what); std::exit(1); }
}
using Record = std::array<unsigned char, 32>;
Record record(unsigned value) {
    Record r{};
    for (unsigned b = 0; b < 4; ++b) r[5 + b] = static_cast<unsigned char>(value >> (8 * b));
    return r;
}
}

int main() {
    // Two strips over the same four values: vertices 0..3 and 4..7 hold equal records pairwise.
    std::vector<Record> vertices;
    for (unsigned i = 0; i < 8; ++i) vertices.push_back(record(i % 4));
    const std::vector<std::uint16_t> in{0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7};
    std::vector<std::uint16_t> out(in.size());
    unsigned distinct = weld(vertices.data(), 32, in.data(), out.data(), unsigned(in.size()), scratch);
    expect(distinct == 4, "four distinct records");
    expect(out == std::vector<std::uint16_t>({0, 1, 2, 2, 1, 3, 0, 1, 2, 2, 1, 3}), "the first vertex of each record names it");
    // Every index still names a vertex with the bytes it had.
    for (std::size_t i = 0; i < in.size(); ++i) expect(vertices[in[i]] == vertices[out[i]], "a welded index changed its record");
    // In place, and nothing equal: nothing changes.
    for (unsigned i = 0; i < 8; ++i) vertices[i] = record(i);
    out = in;
    distinct = weld(vertices.data(), 32, out.data(), out.data(), unsigned(out.size()), scratch);
    expect(distinct == 8 && out == in, "distinct records stay");
    // One byte of difference anywhere in the record keeps two vertices apart.
    vertices[4] = vertices[0];
    vertices[4][31] ^= 1;
    distinct = weld(vertices.data(), 32, in.data(), out.data(), unsigned(in.size()), scratch);
    expect(distinct == 8 && out == in, "the last byte counts");
    // More distinct vertices than the table takes: the rest pass as they are, each index counted.
    std::vector<Record> many;
    std::vector<std::uint16_t> all;
    for (unsigned i = 0; i < 7000; ++i) { many.push_back(record(i)); all.push_back(std::uint16_t(i)); }
    for (unsigned i = 0; i < 7000; ++i) all.push_back(std::uint16_t(i)); // every vertex a second time
    out.assign(all.size(), 0);
    distinct = weld(many.data(), 32, all.data(), out.data(), unsigned(all.size()), scratch);
    expect(out == all, "a full table changes nothing");
    expect(distinct >= 7000, "a full table never counts fewer than there are");
    // The highest vertex number is left alone.
    std::vector<Record> top(65536, record(7));
    const std::vector<std::uint16_t> high{65535, 65534, 65535, 3};
    out.assign(high.size(), 0);
    weld(top.data(), 32, high.data(), out.data(), unsigned(high.size()), scratch);
    expect(out == std::vector<std::uint16_t>({65535, 65534, 65535, 65534}), "vertex 65535 is never entered");
    std::puts("vertex_weld_test: ok");
}
