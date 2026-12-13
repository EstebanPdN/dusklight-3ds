#pragma once

// One number for the vertices of a draw whose bytes are equal.
//
// A GX strip that was drawn alone keeps one PICA vertex per strip vertex, and
// two primitives that were merged share a vertex only where they named the
// same GX indices. Two vertices with different numbers and the same record
// are computed twice by the PICA (vertex_store.hpp keeps vertices by number).
//
// weld() rewrites an index list so that every vertex is named by the first
// vertex of the list that has the same `stride` bytes. The vertex buffer is
// not touched and no vertex moves: the triangles are the same triangles of
// the same values, some of them now told to share what they repeated.
// Only for records whose every byte is an input of the vertex program or is
// always written the same (the compact rigid records are value-initialised).
#include <cstdint>
#include <cstring>

namespace dusk::native::vertex_weld {
inline constexpr unsigned places = 8192; // a power of two; three quarters of it are used at most
struct Scratch { std::uint16_t first[places]; }; // 0xffff: free

// `out` may be `in`. Returns the distinct vertices the list names afterwards.
// A list with more distinct vertices than the table takes keeps the rest of
// its indices as they are (they count as distinct).
inline unsigned weld(const void* vertices, unsigned stride, const std::uint16_t* in, std::uint16_t* out, unsigned indices, Scratch& scratch) {
    std::memset(scratch.first, 0xff, sizeof(scratch.first));
    const auto* base = static_cast<const unsigned char*>(vertices);
    unsigned distinct = 0;
    for (unsigned i = 0; i < indices; ++i) {
        const std::uint16_t vertex = in[i];
        const unsigned char* bytes = base + std::size_t(vertex) * stride;
        std::uint32_t hash = 2166136261u;
        for (unsigned b = 0; b < stride; ++b) hash = (hash ^ bytes[b]) * 16777619u;
        std::uint16_t named = vertex;
        // 0xffff marks a free place, so that one vertex number is never entered.
        if (vertex != 0xffff && distinct < places * 3 / 4) {
            for (unsigned at = (hash ^ (hash >> 15)) & (places - 1);; at = (at + 1) & (places - 1)) {
                const std::uint16_t held = scratch.first[at];
                if (held == 0xffff) { scratch.first[at] = vertex; ++distinct; break; }
                if (held == vertex || !std::memcmp(base + std::size_t(held) * stride, bytes, stride)) { named = held; break; }
            }
        } else {
            // Not entered: counted once per index (an upper bound).
            ++distinct;
        }
        out[i] = named;
    }
    return distinct;
}
}
