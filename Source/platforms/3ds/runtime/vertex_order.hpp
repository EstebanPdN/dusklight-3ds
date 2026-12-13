#pragma once

// An order of a draw's triangles that misses the PICA's vertex store less.
//
// The GPU keeps the vertices it computed lately by index (vertex_store.hpp):
// an index whose vertex is still kept costs a quarter of one that runs the
// vertex program again. The triangle lists of the game come from GX strips
// and fans expanded in their order: a vertex shared by two strips is computed
// once per strip, so a mesh drawn in rows computes every vertex twice.
//
// order() permutes whole triangles only: every triangle keeps its three
// indices in their order (same winding, same first vertex) and no vertex is
// renumbered, so the same triangles are drawn from the same vertices. The
// picture can only differ where two triangles of ONE draw cover a pixel at
// the same depth, or blend over each other: the caller must not order a draw
// whose result depends on the order of its triangles.
//
// The method is the greedy one of T. Forsyth's "Linear-Speed Vertex Cache
// Optimisation" (2006): the next triangle is the one whose vertices score
// highest, a vertex scoring by how lately it was used (it is probably still
// kept) and by how few triangles still need it (finish a vertex before it is
// lost). When no triangle touches a lately used vertex, the next one of the
// list in its own order is taken, so the walk stays in the neighbourhood the
// list was in. Time is linear in the triangles.
//
// Lists longer than `maxTriangles` or naming a wider range of vertices than
// `maxVertices` are ordered in windows of triangles that fit (a window that
// alone names a wider range is copied as it is).
#include "vertex_store.hpp"
#include <cstdint>
#include <cstring>

namespace dusk::native::vertex_order {
inline constexpr unsigned maxTriangles = 4096, maxVertices = 4096;
// How many lately used vertices are scored: what the store holds at least
// (vertex_store.hpp).
inline constexpr unsigned modelPlaces = 24;

// Work memory of order(): 48 KiB. One caller at a time.
struct Scratch {
    std::uint16_t first[maxVertices + 1];      // where a vertex's triangles start in `around`
    std::uint16_t around[3 * maxTriangles];    // triangles by vertex
    std::uint16_t score[maxVertices];          // a vertex's score now
    std::uint8_t live[maxVertices];            // triangles that still need the vertex (saturates)
    std::uint8_t done[maxTriangles];
};

namespace detail {
// Scores in 1/256: position among the lately used (the last triangle's three
// vertices score a little less than the next places, so that the walk does
// not turn on the spot), and the bonus of a vertex few triangles still need.
inline std::uint16_t placeScore(unsigned place) {
    if (place < 3) return 192; // 0.75
    // (1 - (place - 3) / (modelPlaces - 3)) ^ 1.5
    static constexpr std::uint16_t power[modelPlaces - 2]{256, 238, 220, 203, 186, 170, 155, 139, 125, 111, 97, 84, 72, 60, 49, 39, 30, 21, 14, 8, 3, 0};
    return place < modelPlaces ? power[place - 3] : 0;
}
inline std::uint16_t liveScore(unsigned live) {
    // 2 * live ^ -0.5
    static constexpr std::uint16_t bonus[17]{0, 512, 362, 296, 256, 229, 209, 194, 181, 171, 162, 154, 148, 142, 137, 132, 128};
    return live < 17 ? bonus[live] : 120;
}
template<typename Emit> void window(const std::uint16_t* in, unsigned triangles, unsigned lowest, unsigned vertices, Scratch& s, Emit&& emit) {
    std::memset(s.first, 0, (vertices + 1) * sizeof(s.first[0]));
    std::memset(s.live, 0, vertices);
    std::memset(s.done, 0, triangles);
    // Triangles by vertex. A triangle naming a vertex twice is listed twice under it: harmless.
    for (unsigned i = 0; i < 3 * triangles; ++i) ++s.first[in[i] - lowest + 1];
    for (unsigned v = 0; v < vertices; ++v) {
        const unsigned count = s.first[v + 1];
        s.live[v] = std::uint8_t(count > 255 ? 255 : count);
        s.first[v + 1] = std::uint16_t(s.first[v] + count);
    }
    // A running cursor per vertex fills its triangles in the list's order (`score` is the cursor here).
    for (unsigned v = 0; v < vertices; ++v) s.score[v] = s.first[v];
    for (unsigned t = 0; t < triangles; ++t)
        for (unsigned k = 0; k < 3; ++k) { const unsigned v = in[3 * t + k] - lowest; s.around[s.score[v]++] = std::uint16_t(t); }
    for (unsigned v = 0; v < vertices; ++v) s.score[v] = liveScore(s.live[v]);
    std::uint16_t lately[modelPlaces + 3];
    unsigned latelyCount = 0, cursor = 0;
    auto triangleScore = [&](unsigned t) {
        return unsigned(s.score[in[3 * t] - lowest]) + s.score[in[3 * t + 1] - lowest] + s.score[in[3 * t + 2] - lowest];
    };
    int best = -1;
    unsigned bestScore = 0;
    for (unsigned placed = 0; placed < triangles; ++placed) {
        if (best < 0) {
            while (s.done[cursor]) ++cursor;
            best = int(cursor);
        }
        const unsigned t = unsigned(best);
        s.done[t] = 1;
        emit(in + 3 * t);
        // The triangle's vertices move to the front of the lately used; the others move back.
        std::uint16_t next[modelPlaces + 3];
        unsigned nextCount = 0;
        for (unsigned k = 0; k < 3; ++k) {
            const std::uint16_t v = std::uint16_t(in[3 * t + k] - lowest);
            if (s.live[v] && s.live[v] != 255) --s.live[v];
            bool again = false;
            for (unsigned n = 0; n < nextCount; ++n) again |= next[n] == v;
            if (!again) next[nextCount++] = v;
        }
        for (unsigned n = 0; n < latelyCount; ++n) {
            const std::uint16_t v = lately[n];
            bool used = false;
            for (unsigned k = 0; k < 3 && k < nextCount; ++k) used |= next[k] == v;
            if (!used) next[nextCount++] = v;
        }
        // Score the vertices again, those that fell off the end too, and find
        // the best triangle around the ones still in.
        best = -1;
        bestScore = 0;
        for (unsigned n = 0; n < nextCount; ++n) {
            const std::uint16_t v = next[n];
            const bool in_ = n < modelPlaces;
            s.score[v] = std::uint16_t(s.live[v] ? liveScore(s.live[v]) + (in_ ? placeScore(n) : 0) : 0);
        }
        latelyCount = nextCount < modelPlaces ? nextCount : modelPlaces;
        std::memcpy(lately, next, latelyCount * sizeof(lately[0]));
        for (unsigned n = 0; n < latelyCount; ++n) {
            const std::uint16_t v = lately[n];
            for (unsigned a = s.first[v]; a < s.first[v + 1]; ++a) {
                const unsigned other = s.around[a];
                if (s.done[other]) continue;
                const unsigned value = triangleScore(other);
                if (value > bestScore) { bestScore = value; best = int(other); }
            }
        }
    }
}
}

// `out` takes `indices` values; `in` and `out` must not overlap. A remainder
// that is not a whole triangle is copied as it is.
inline void order(const std::uint16_t* in, std::uint16_t* out, unsigned indices, Scratch& scratch) {
    const unsigned triangles = indices / 3;
    for (unsigned first = 0; first < triangles;) {
        // The longest window from here that fits the scratch.
        unsigned lowest = 65535, highest = 0, count = 0;
        while (first + count < triangles && count < maxTriangles) {
            const std::uint16_t* t = in + 3 * (first + count);
            unsigned low = lowest, high = highest;
            for (unsigned k = 0; k < 3; ++k) { if (t[k] < low) low = t[k]; if (t[k] > high) high = t[k]; }
            if (high - low >= maxVertices) break;
            lowest = low; highest = high; ++count;
        }
        if (!count) {
            // One triangle wider than the scratch: as it is.
            std::memcpy(out, in + 3 * first, 3 * sizeof(*out)); out += 3; ++first;
            continue;
        }
        detail::window(in + 3 * first, count, lowest, highest - lowest + 1, scratch,
                       [&](const std::uint16_t* triangle) { std::memcpy(out, triangle, 3 * sizeof(*out)); out += 3; });
        first += count;
    }
    for (unsigned i = 3 * triangles; i < indices; ++i) *out++ = in[i];
}
}
