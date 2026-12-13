// Host check of runtime/vertex_order.hpp (no console needed):
//   c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined vertex_order_test.cpp -o t && ./t
#include "../runtime/vertex_order.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

namespace {
using namespace dusk::native;
std::uint32_t seen[2048];
vertex_order::Scratch scratch;
void expect(bool ok, const char* what) {
    if (!ok) { std::printf("FAILED: %s\n", what); std::exit(1); }
}
using List = std::vector<std::uint16_t>;
// The same triangles, each with its indices in their order.
bool sameTriangles(const List& a, const List& b) {
    if (a.size() != b.size()) return false;
    std::vector<std::array<std::uint16_t, 3>> x, y;
    for (std::size_t i = 0; i + 2 < a.size(); i += 3) { x.push_back({a[i], a[i + 1], a[i + 2]}); y.push_back({b[i], b[i + 1], b[i + 2]}); }
    std::sort(x.begin(), x.end());
    std::sort(y.begin(), y.end());
    for (std::size_t i = a.size() - a.size() % 3; i < a.size(); ++i) if (a[i] != b[i]) return false;
    return x == y;
}
List ordered(const List& in) {
    List out(in.size() + 2, 0xbeef); // two guard words after the list
    vertex_order::order(in.data(), out.data(), unsigned(in.size()), scratch);
    expect(out[in.size()] == 0xbeef && out[in.size() + 1] == 0xbeef, "wrote past the list");
    out.resize(in.size());
    expect(sameTriangles(in, out), "not the same triangles");
    return out;
}
vertex_store::Count misses(const List& list) { return vertex_store::count(list.data(), unsigned(list.size()), seen); }
// A W x H grid of quads drawn as GX would: one strip a row (or `strip` quads
// a strip), expanded to triangles; vertices shared between rows or not.
List grid(unsigned w, unsigned h, bool shared, unsigned strip = 0, unsigned base = 0) {
    List out;
    unsigned next = base;
    for (unsigned r = 0; r < h; ++r)
        for (unsigned c0 = 0; c0 < w; c0 += strip ? strip : w) {
            const unsigned len = strip ? std::min(strip, w - c0) : w;
            List s;
            for (unsigned c = c0; c <= c0 + len; ++c) {
                if (shared) { s.push_back(std::uint16_t(base + r * (w + 1) + c)); s.push_back(std::uint16_t(base + (r + 1) * (w + 1) + c)); }
                else { s.push_back(std::uint16_t(next++)); s.push_back(std::uint16_t(next++)); }
            }
            for (unsigned i = 2; i < s.size(); ++i) {
                if (i & 1) { out.push_back(s[i - 1]); out.push_back(s[i - 2]); out.push_back(s[i]); }
                else { out.push_back(s[i - 2]); out.push_back(s[i - 1]); out.push_back(s[i]); }
            }
        }
    return out;
}
}

int main() {
    expect(ordered({}).empty(), "empty list");
    expect(ordered({5, 6, 7}) == List({5, 6, 7}), "one triangle");
    expect(ordered({0, 1, 2, 2, 1, 3, 7}).back() == 7, "a remainder stays at the end");
    // Rows that share their vertices: every vertex was computed almost twice, the order brings that under 1.4 times.
    for (const auto& [w, h] : {std::pair{16u, 16u}, {32u, 32u}, {60u, 60u}}) {
        const List in = grid(w, h, true, 0, 30000);
        const auto before = misses(in), after = misses(ordered(in));
        expect(before.distinct == after.distinct, "distinct vertices changed");
        expect(before.misses24 >= 18 * before.distinct / 10 || w <= 16, "the input is not the case meant");
        expect(after.misses24 * 10 <= before.distinct * 14, "shared rows: a store of 24");
        expect(after.misses31 * 10 <= before.distinct * 14, "shared rows: a store of 31");
    }
    // The same mesh in any order of its triangles ends as well.
    {
        const List in = grid(32, 32, true);
        std::mt19937 rng(1);
        std::vector<unsigned> triangle(in.size() / 3);
        for (unsigned i = 0; i < triangle.size(); ++i) triangle[i] = i;
        std::shuffle(triangle.begin(), triangle.end(), rng);
        List soup;
        for (const unsigned t : triangle) for (unsigned k = 0; k < 3; ++k) soup.push_back(in[3 * t + k]);
        expect(misses(ordered(soup)).misses24 * 10 <= misses(in).distinct * 14, "shuffled mesh");
    }
    // Nothing shared: nothing to gain, nothing lost.
    {
        const List in = grid(32, 32, false, 4);
        expect(misses(ordered(in)).misses24 == misses(in).misses24, "unshared strips");
    }
    // Vertex numbers all over 16 bits, degenerate triangles, more triangles and vertices than one window holds.
    {
        std::mt19937 rng(7);
        List wide;
        for (unsigned i = 0; i < 3000; ++i) wide.push_back(std::uint16_t(rng()));
        ordered(wide);
        List flat(600, 9);
        ordered(flat);
        List star; // one vertex in more triangles than a byte counts
        for (unsigned i = 0; i < 400; ++i) { star.push_back(100); star.push_back(std::uint16_t(101 + i)); star.push_back(std::uint16_t(102 + i)); }
        ordered(star);
        const List big = grid(90, 90, true); // 16,200 triangles, 8,281 vertices
        const auto before = misses(big), after = misses(ordered(big));
        expect(after.misses24 < before.misses24 * 8 / 10, "a list of several windows");
    }
    std::puts("vertex_order_test: ok");
}
