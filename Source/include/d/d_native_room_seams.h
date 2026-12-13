#pragma once
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace dNativeRoom {
// Static room meshes have separate records for a material or UV boundary.
// Positions a fraction of a millimetre apart can quantize to different PICA
// coordinates, exposing the sky between the two faces. Keep the original
// indices and all other attributes. Only copy positions to an original,
// unmodified representative, so a chain of neighbours cannot grow the gap.
inline unsigned closeSeams(void* xyz, unsigned count) {
    constexpr float tolerance = 1.0f / 16.0f;  // world units (cm)
    if (!xyz || count < 2 || count > 65535) return 0;
    unsigned capacity = 256;
    while (capacity < count) capacity *= 2;
    auto* heads = static_cast<std::uint16_t*>(std::calloc(capacity + count, sizeof(std::uint16_t)));
    if (!heads) return 0;
    auto* next = heads + capacity;
    auto* data = static_cast<unsigned char*>(xyz);
    const auto bucket = [capacity](unsigned x, unsigned y, unsigned z) {
        const unsigned h = x * 73856093u ^ y * 19349663u ^ z * 83492791u;
        return (h ^ (h >> 16)) & (capacity - 1);
    };
    unsigned changed = 0;
    for (unsigned i = 0; i < count; ++i) {
        float p[3];
        auto* dst = data + i * sizeof(p);
        std::memcpy(p, dst, sizeof(p));
        if (!(std::abs(p[0]) < 1.e6f && std::abs(p[1]) < 1.e6f && std::abs(p[2]) < 1.e6f)) continue;
        int lo[3], hi[3];
        for (int j = 0; j < 3; ++j) {
            lo[j] = int(std::floor(p[j] - tolerance));
            hi[j] = int(std::floor(p[j] + tolerance));
        }
        bool found = false;
        for (int x = lo[0]; x <= hi[0] && !found; ++x)
        for (int y = lo[1]; y <= hi[1] && !found; ++y)
        for (int z = lo[2]; z <= hi[2] && !found; ++z) {
            for (unsigned at = heads[bucket(x,y,z)]; at; at = next[at-1]) {
                float q[3];
                std::memcpy(q, data + (at-1) * sizeof(q), sizeof(q));
                const float dx = p[0]-q[0], dy = p[1]-q[1], dz = p[2]-q[2];
                if (dx*dx + dy*dy + dz*dz > tolerance*tolerance) continue;
                if (std::memcmp(dst,q,sizeof(q))) {
                    std::memcpy(dst,q,sizeof(q));
                    ++changed;
                }
                found = true;
                break;
            }
        }
        if (!found) {
            auto& head = heads[bucket(int(std::floor(p[0])),int(std::floor(p[1])),int(std::floor(p[2])))];
            next[i] = head;
            head = std::uint16_t(i+1);
        }
    }
    std::free(heads);
    return changed;
}
}  // namespace dNativeRoom
