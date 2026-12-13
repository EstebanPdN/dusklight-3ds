#pragma once

// The PICA's store of computed vertices, counted for one draw's indices.
//
// Measured on a New 3DS (forge.test runs 1fe033f5 and 54d0ed80, 2026-12-13,
// GPU probes of gpu_sync_ctru.cpp with no pixel written): a draw whose
// indices walk a ring of 16 or of 24 vertices costs what one triangle
// repeated does; a ring of 32, 48 or 64 costs a vertex program run for every
// index (0.35 to 0.56 us each, against about 0.09 us for an index whose
// vertex is still kept); vertices 0 and 64 in turn are both kept. So the GPU
// keeps the vertices it computed lately, by index, at least 24 and fewer than
// 32 of them, whatever their numbers, and the vertex work of a picture is its
// misses, not its indices.
//
// count() says how many indices of a draw miss a store of 24 and of 31
// vertices that replaces the oldest arrival and starts empty at every draw
// (both are assumptions: a store that kept the latest USED vertex would miss
// less), and how many distinct vertices the draw names, which no order of its
// triangles can go below.
#include <cstdint>

namespace dusk::native::vertex_store {
struct Count { std::uint32_t misses24{}, misses31{}, distinct{}; };

template<unsigned Places> struct Arrivals {
    std::uint16_t place[Places];
    unsigned used{}, next{};
    bool miss(std::uint16_t vertex) {
        for (unsigned i = 0; i < used; ++i) if (place[i] == vertex) return false;
        place[next] = vertex;
        next = (next + 1) % Places;
        if (used < Places) ++used;
        return true;
    }
};

// `seen`: 2048 zero words the caller keeps for this (one bit a vertex); they
// are zero again on return.
template<typename Index> Count count(const Index* index, unsigned indices, std::uint32_t* seen) {
    Count out;
    Arrivals<24> small;
    Arrivals<31> large;
    unsigned lowest = 65535, highest = 0;
    for (unsigned i = 0; i < indices; ++i) {
        const std::uint16_t vertex = index[i];
        if (small.miss(vertex)) ++out.misses24;
        if (large.miss(vertex)) ++out.misses31;
        std::uint32_t& word = seen[vertex >> 5];
        const std::uint32_t bit = 1u << (vertex & 31u);
        if (!(word & bit)) { word |= bit; ++out.distinct; }
        if (vertex < lowest) lowest = vertex;
        if (vertex > highest) highest = vertex;
    }
    for (unsigned w = lowest >> 5; indices && w <= highest >> 5; ++w) seen[w] = 0;
    return out;
}
}
