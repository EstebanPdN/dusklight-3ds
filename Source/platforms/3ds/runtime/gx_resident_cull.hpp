#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>

namespace dusk::native::gx::resident_cull {

inline constexpr unsigned coarseIndices = 64 * 3;
inline constexpr unsigned fineIndices = 16 * 3;
inline constexpr unsigned minFineIndices = 4 * coarseIndices;
inline constexpr unsigned minMultiIndices = coarseIndices;
inline constexpr unsigned maxRuns = 64;
inline constexpr unsigned orderedIndices = 8 * 3;
inline constexpr unsigned minOrderedIndices = 4 * coarseIndices;
inline constexpr unsigned maxOrderedRuns = 8;
inline constexpr unsigned minOrderedGap = 96;
inline constexpr unsigned orderedBoxCapacity = 24 * 1024;

using Uniform = std::array<float, 4>;

struct Box {
    float center[3], extent[3];
};

// A box can only be outside if its centre is outside. Compute the support
// radius and rounding allowance only for planes that can reject it.
inline bool coarseOutside(const float (&plane)[4], const Box& box) {
    const float x = plane[0] * box.center[0];
    const float y = plane[1] * box.center[1];
    const float z = plane[2] * box.center[2];
    const float center = x + y + z + plane[3];
    if (center <= 0.f) return false;
    const float reach = std::fabs(plane[0]) * box.extent[0] +
                        std::fabs(plane[1]) * box.extent[1] +
                        std::fabs(plane[2]) * box.extent[2];
    const float scale = std::fabs(x) + std::fabs(y) + std::fabs(z) + std::fabs(plane[3]) + reach;
    return center - reach > scale * (1.f / 1024.f);
}

struct MatrixBox {
    Box box;
    unsigned row;
};

// Bound both shader dot products well inside the PICA float24 exponent
// range. Fail open on positions and uniforms outside this domain.
inline constexpr float inputLimit = 0x1p18f;

struct Bounds {
    float low[3]{inputLimit, inputLimit, inputLimit};
    float high[3]{-inputLimit, -inputLimit, -inputLimit};

    bool add(const float (&position)[3]) {
        for (unsigned i = 0; i < 3; ++i) {
            if (!(std::fabs(position[i]) <= inputLimit)) return false;
            low[i] = std::min(low[i], position[i]);
            high[i] = std::max(high[i], position[i]);
        }
        return true;
    }

    void include(const Bounds& other) {
        for (unsigned i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], other.low[i]);
            high[i] = std::max(high[i], other.high[i]);
        }
    }

    Box box() const {
        Box result;
        for (unsigned i = 0; i < 3; ++i) {
            result.center[i] = 0.5f * (high[i] + low[i]);
            result.extent[i] = 0.5f * (high[i] - low[i]);
        }
        return result;
    }
};

inline constexpr unsigned orderedBoxCount(unsigned count) {
    return count / orderedIndices + unsigned(count % orderedIndices != 0);
}

template<class Position>
bool buildOrderedBounds(std::span<const std::uint16_t> indices, Position position,
                        std::span<Bounds> detail, Box& whole) {
    if (indices.size() < minOrderedIndices || indices.size() % 3 ||
        detail.size() != orderedBoxCount(indices.size()) || detail.size() > orderedBoxCapacity) return false;
    Bounds list;
    for (unsigned b = 0; b < detail.size(); ++b) {
        Bounds bounds;
        for (const auto index : indices.subspan(b * orderedIndices, std::min<std::size_t>(
                 orderedIndices, indices.size() - b * orderedIndices))) {
            float xyz[3];
            position(index, xyz);
            if (!bounds.add(xyz)) return false;
        }
        detail[b] = bounds;
        list.include(bounds);
    }
    whole = list.box();
    return true;
}

struct Plane {
    Uniform coeff, magnitude;
};
using Planes = std::array<Plane, 5>;
inline constexpr unsigned sidePlanes = 0xf;
inline constexpr unsigned allPlanes = 0x1f;

inline bool makePlanes(std::span<const Uniform> uniforms, unsigned row, unsigned mask, Planes& planes) {
    if (uniforms.size() < 10 || row > uniforms.size() - 3) return false;
    const auto matrices = uniforms.subspan(row, 3);
    const auto projection = uniforms.subspan(6, 4);
    for (const auto inputs : {matrices, projection})
        for (const auto& vector : inputs)
            for (float value : vector)
                if (!(std::fabs(value) <= inputLimit)) return false;

    // The rigid shaders compute eye = M * position, then clip = P * eye.
    // Keep the absolute terms of both products before cancellation, including
    // the subtraction of w for a side plane. Clip z is used only when unclamped.
    Plane clip[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        if (i == 2 && !(mask & 0x10)) continue;
        clip[i].coeff[3] = projection[i][3];
        clip[i].magnitude[3] = std::fabs(projection[i][3]);
        for (unsigned j = 0; j < 4; ++j)
            for (unsigned k = 0; k < 3; ++k) {
                const float value = projection[i][k] * matrices[k][j];
                clip[i].coeff[j] += value;
                clip[i].magnitude[j] += std::fabs(value);
            }
    }
    for (unsigned i = 0; i < 4; ++i) {
        const float sign = i % 2 == 0 ? 1.f : -1.f;
        for (unsigned j = 0; j < 4; ++j) {
            planes[i].coeff[j] = sign * clip[i / 2].coeff[j] - clip[3].coeff[j];
            planes[i].magnitude[j] = clip[i / 2].magnitude[j] + clip[3].magnitude[j];
        }
    }
    if (mask & 0x10) planes[4] = clip[2];
    return true;
}

// Interleaved runs can revisit a bone after a different bone or a mixed
// triangle. All runs of this draw see the same projection and palette.
template<unsigned Rows, unsigned Matrices>
struct DrawPlaneCache {
    static_assert(Matrices <= 254);
    std::array<std::uint8_t, Rows> slots{};
    std::array<Planes, Matrices> planes;
    unsigned count{}, reused{};

    const Planes* find(std::span<const Uniform> uniforms, unsigned row, unsigned mask) {
        if (row >= Rows) return nullptr;
        auto& slot = slots[row];
        if (slot > 1) {
            ++reused;
            return &planes[slot - 2];
        }
        if (slot == 1 || count == Matrices) return nullptr;
        if (!makePlanes(uniforms, row, mask, planes[count])) {
            slot = 1;
            return nullptr;
        }
        slot = count + 2;
        return &planes[count++];
    }
};

struct Classification {
    unsigned outside{}, crossing{};
};

template<bool FindCrossings = false>
inline Classification classify(const Planes& planes, const Box& box, unsigned mask) {
    Classification result;
    const float x = std::fabs(box.center[0]) + box.extent[0];
    const float y = std::fabs(box.center[1]) + box.extent[1];
    const float z = std::fabs(box.center[2]) + box.extent[2];
    for (unsigned q = 0; q < planes.size(); ++q) {
        const unsigned bit = 1u << q;
        if (!(mask & bit)) continue;
        const auto& [c, m] = planes[q];
        const float center = c[0] * box.center[0] + c[1] * box.center[1] + c[2] * box.center[2] + c[3];
        const float reach = std::fabs(c[0]) * box.extent[0] + std::fabs(c[1]) * box.extent[1] + std::fabs(c[2]) * box.extent[2];
        // Allow for float24 input and dot-product rounding, box rounding and
        // clip-plane subtraction. The absolute floor covers tiny flushes
        // magnified by the bounded transforms.
        const float margin = (m[0] * x + m[1] * y + m[2] * z + m[3]) * (1.f / 1024.f) + 1.e-4f;
        if (center - reach > margin) result.outside |= bit;
        else if constexpr (FindCrossings) {
            if (!(center + reach < -margin)) result.crossing |= bit;
        }
    }
    return result;
}

inline bool outsidePalette(std::span<const Uniform> uniforms, std::span<const MatrixBox> boxes, unsigned mask) {
    if (boxes.empty()) return false;
    // A triangle can join vertices from different matrices. All rows must
    // exclude their vertices on one common plane to leave the list out.
    for (const auto& [box, row] : boxes) {
        Planes planes;
        if (!makePlanes(uniforms, row, mask, planes)) return false;
        mask = classify(planes, box, mask).outside;
        if (!mask) return false;
    }
    return true;
}

struct Run {
    std::uint32_t first, count;
};

struct Runs {
    Run ranges[maxRuns];
    unsigned size{}, indices{};

    bool add(unsigned first, unsigned end, unsigned maxGap = 0) {
        if (size != 0) {
            auto& last = ranges[size - 1];
            const unsigned previousEnd = last.first + last.count;
            if (first - previousEnd <= maxGap) {
                indices += end - previousEnd;
                last.count = end - last.first;
                return true;
            }
        }
        if (size == maxRuns) return false;
        ranges[size++] = {first, end - first};
        indices += end - first;
        return true;
    }
};

// A constant error bound from the whole list makes each child test a
// single support-point dot product. It bounds the original float24 margin
// of every sub-box, including transforms with cancelling terms.
struct SupportPlane {
    Uniform coeff;
    float threshold;
    unsigned corner[3];

    bool outside(const Bounds& bounds) const {
        const float* endpoints[]{bounds.low, bounds.high};
        return coeff[0] * endpoints[corner[0]][0] + coeff[1] * endpoints[corner[1]][1] +
               coeff[2] * endpoints[corner[2]][2] + coeff[3] > threshold;
    }
};

inline SupportPlane supportPlane(const Plane& plane, const Box& list) {
    const auto& [c, m] = plane;
    const float margin = (m[0] * (std::fabs(list.center[0]) + list.extent[0]) +
                          m[1] * (std::fabs(list.center[1]) + list.extent[1]) +
                          m[2] * (std::fabs(list.center[2]) + list.extent[2]) + m[3]) * (1.f / 1024.f) + 1.e-4f;
    return {c, margin, {unsigned(c[0] < 0), unsigned(c[1] < 0), unsigned(c[2] < 0)}};
}

// Keep the longest gaps in the original sequence; any overflow is drawn
// between adjacent runs. A hard run limit can never drop visible geometry.
class OrderedRuns {
public:
    void keep(unsigned first, unsigned end) {
        if (!end_) {
            first_ = first;
        } else if (first - end_ >= minOrderedGap) {
            // Ties keep the earlier gap. The last slot also admits a new
            // candidate so comparisons never have to read an empty range.
            const Run gap{end_, first - end_};
            const auto last = gaps_.begin() + used_;
            const auto at = std::find_if(gaps_.begin(), last, [&](const Run& existing) {
                return existing.count < gap.count;
            });
            if (at != gaps_.end()) {
                if (last != gaps_.end()) ++used_;
                std::move_backward(at, gaps_.begin() + used_ - 1, gaps_.begin() + used_);
                *at = gap;
            }
        }
        end_ = end;
    }

    void finish(Runs& output) {
        if (!end_) return;
        const auto last = gaps_.begin() + used_;
        std::sort(gaps_.begin(), last, [](const Run& a, const Run& b) { return a.first < b.first; });
        for (auto at = gaps_.begin(); at != last; ++at) {
            output.add(first_, at->first);
            first_ = at->first + at->count;
        }
        output.add(first_, end_);
    }

private:
    std::array<Run, maxOrderedRuns - 1> gaps_;
    unsigned used_{}, first_{}, end_{};
};

// Some animated models pack multiple rigid joints into one index list.
// Preserve stream order and leave triangles that span joints untouched.
inline constexpr unsigned mixedRows = ~0u;
struct PaletteRun {
    MatrixBox bound;
    unsigned end;
};

// A repeated list uses the same clip decision if its position transforms and
// projection agree bit for bit. Lighting and TEV rows do not enter the test.
struct PaletteClipInputs {
    std::array<std::uint8_t,94> rows;
    std::array<Uniform,94> values;
    unsigned count{};

    void save(std::span<const PaletteRun> runs,const std::array<Uniform,94>& uniforms) {
        std::array<bool,94> used{};
        for(unsigned n=6;n<10;++n) used[n]=true;
        for(const auto& run:runs){
            const auto row=run.bound.row;
            if(row+std::uint64_t(3)<=used.size())
                for(unsigned n=row;n<row+3;++n) used[n]=true;
        }
        count=0;
        for(unsigned n=0;n<used.size();++n) if(used[n]){
            rows[count]=n;
            values[count++]=uniforms[n];
        }
    }

    bool matches(const std::array<Uniform,94>& uniforms) const {
        for(unsigned n=0;n<count;++n)
            if(std::memcmp(&values[n],&uniforms[rows[n]],sizeof(Uniform)))return false;
        return count!=0;
    }
};

template<class Vertex>
unsigned buildPaletteRuns(std::span<const std::uint16_t> indices, Vertex vertex,
                          std::span<PaletteRun> output) {
    if (indices.empty() || indices.size() % 3) return 0;
    Bounds bounds;
    unsigned used = 0, row = mixedRows, first = 0;
    for (unsigned i = 0; i < indices.size(); i += 3) {
        float positions[3][3];
        const unsigned a = vertex(indices[i], positions[0]);
        const unsigned b = vertex(indices[i + 1], positions[1]);
        const unsigned c = vertex(indices[i + 2], positions[2]);
        const unsigned next = a == b && b == c ? a : mixedRows;
        if (i && (next != row || i - first == coarseIndices)) {
            if (used == output.size()) return 0;
            output[used++] = {{bounds.box(), row}, i};
            bounds = {};
            first = i;
        }
        row = next;
        if (row != mixedRows)
            for (const auto& position : positions)
                if (!bounds.add(position)) return 0;
    }
    if (used == output.size()) return 0;
    output[used++] = {{bounds.box(), row}, unsigned(indices.size())};
    return used;
}

inline bool orderedRuns(const Planes& planes, unsigned mask, const Box& list, std::span<const Box> coarse,
                        std::span<const Bounds> detail, unsigned count, Runs& output, Runs* exact = nullptr) {
    if (count < minOrderedIndices || count % 3 ||
        coarse.size() != (count + coarseIndices - 1) / coarseIndices ||
        detail.size() != orderedBoxCount(count)) return false;
    const auto whole = classify<true>(planes, list, mask);
    if (whole.outside) return true;
    mask = whole.crossing;
    if (!mask) {
        if (exact) exact->add(0, count);
        return output.add(0, count);
    }
    std::array<SupportPlane, std::tuple_size_v<Planes>> support;
    for (unsigned q = 0; q < planes.size(); ++q)
        if (mask & (1u << q)) support[q] = supportPlane(planes[q], list);
    OrderedRuns selected;
    const auto keep = [&](unsigned first, unsigned end) {
        selected.keep(first, end);
        if (exact && !exact->add(first, end)) {
            exact->size = exact->indices = 0;
            exact = nullptr;
        }
    };
    for (unsigned b = 0; b < coarse.size(); ++b) {
        const unsigned first = b * coarseIndices;
        const unsigned end = std::min(first + coarseIndices, count);
        const auto block = classify<true>(planes, coarse[b], mask);
        if (block.outside) continue;
        if (!block.crossing) {
            keep(first, end);
            continue;
        }
        for (unsigned k = first; k < end; k += orderedIndices) {
            const auto& bounds = detail[k / orderedIndices];
            unsigned remaining = block.crossing;
            while (remaining) {
                const unsigned q = __builtin_ctz(remaining);
                if (support[q].outside(bounds)) break;
                remaining &= remaining - 1;
            }
            if (!remaining) keep(k, std::min(k + orderedIndices, end));
        }
    }
    selected.finish(output);
    return true;
}

// Fine boxes have the same triangle order and boundaries as the coarse
// boxes. Leave small gaps in a run and only pay for an extra draw if it
// saves at least one coarse block's worth of submitted indices.
inline bool refine(const Planes& planes, unsigned mask, const Box& list, std::span<const Box> coarse,
                   std::span<const MatrixBox> fine, unsigned count, Runs& output) {
    if (coarse.size() != (count + coarseIndices - 1) / coarseIndices ||
        fine.size() != (count + fineIndices - 1) / fineIndices) return false;
    const auto whole = classify<true>(planes, list, mask);
    if (whole.outside) return true;
    mask = whole.crossing;
    if (!mask) return output.add(0, count);
    Runs reduced;
    bool split = true;
    for (unsigned b = 0; b < coarse.size(); ++b) {
        const unsigned first = b * coarseIndices;
        const unsigned end = std::min(first + coarseIndices, count);
        const auto visible = classify<true>(planes, coarse[b], mask);
        if (visible.outside) continue;
        if (!output.add(first, end)) return false;
        if (!split) continue;
        if (!visible.crossing) {
            split = reduced.add(first, end, 2 * fineIndices);
            continue;
        }
        for (unsigned k = first; split && k < end; k += fineIndices) {
            if (!classify(planes, fine[k / fineIndices].box, visible.crossing).outside)
                split = reduced.add(k, std::min(k + fineIndices, end), 2 * fineIndices);
        }
    }
    const unsigned extra = reduced.size > output.size ? reduced.size - output.size : 0;
    if (split && reduced.indices <= output.indices && output.indices - reduced.indices >= extra * coarseIndices) {
        std::copy_n(reduced.ranges, reduced.size, output.ranges);
        output.size = reduced.size;
        output.indices = reduced.indices;
    }
    return true;
}

}
