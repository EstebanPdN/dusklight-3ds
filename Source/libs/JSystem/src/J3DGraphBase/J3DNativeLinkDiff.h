#pragma once
// The native Link, milestone 1.5 (Build/pica/NATIVE-LINK-M1.md section 10):
// J3DModel::diff of the player's models keeps what it wrote.
//
// J3DMaterial::diff writes a material's differential list into one of the two
// buffers of its first shape packet's J3DDisplayListObj (beginDL swaps them)
// every time the model is drawn, in three parts: the "head" (TEV, indirect
// and PE blocks, then the gen mode), the texgen block, the colour block
// (ambient and material colours, channels, lights). Each part is a function
// of a few values of the material objects. Here, for each buffer, the values
// that produced each part's bytes are kept. When J3D's swap makes a buffer
// current again and the values of a part are still the ones that produced it,
// the part is left as it is (its bytes are the ones the original code would
// write from those values); otherwise J3D's own block code writes it. The
// buffer swap, the padding, the list size and the cache flush are J3D's own
// calls, so every reader (the walk, the tapes' capture, the direct notes, the
// mirror, native packets) finds the same pointer, size and bytes as before.
//
// Exact under three conditions, each held by the caller (J3DMaterial.cpp):
// - a part's values are all its writer reads (parts whose writers read more,
//   texture numbers, TEV stages, texture matrices, are never kept);
// - nothing else writes these buffers (J3DMatPacket::beginDiff, the original
//   path, forgets a record; a new packet starts without one);
// - a part is kept only where it was written: at the same offset, after parts
//   of the same sizes.
// The verify mode (link-native.txt `diffv`) checks it: after every list it
// runs the original diff into a scratch buffer and compares size and bytes.
//
// Game thread only. Header-only so that the host test
// (platforms/3ds/tests/link_diff_test.cpp) drives the same code.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace dusk::native::linkdiff {

enum class Mode : std::uint8_t { off, on, verify };
// The parts of one list, in the order J3DMaterial::diff writes them.
enum Part : unsigned { head, texgen, colour, parts };
constexpr unsigned inputCapacity[parts] = {128, 16, 48};
constexpr unsigned inputOffset[parts] = {0, 128, 144};
constexpr unsigned inputTotal = 192;
static_assert(inputOffset[texgen] == inputOffset[head] + inputCapacity[head]);
static_assert(inputOffset[colour] == inputOffset[texgen] + inputCapacity[texgen]);
static_assert(inputTotal == inputOffset[colour] + inputCapacity[colour]);

// The values one part is written from. `keep` false: this part's writer
// reads more than its values say, it is always written.
struct Inputs {
    alignas(4) std::uint8_t bytes[inputCapacity[head]];
    std::uint16_t used{}, capacity{};
    bool keep{};
    void clear(Part part) {
        used = 0;
        capacity = static_cast<std::uint16_t>(inputCapacity[part]);
        keep = true;
    }
    void refuse() { keep = false; }
    void add(const void* data, unsigned size) {
        if (!keep || used + size > capacity) {
            keep = false;
            return;
        }
        std::memcpy(bytes + used, data, size);
        used = static_cast<std::uint16_t>(used + size);
    }
    template <class T> void add(const T& value) { add(&value, sizeof(T)); }
};

// What one J3D buffer holds: where each part starts and ends and the values
// it was written from.
struct Slot {
    const void* buffer{};
    std::uint32_t start[parts]{}, end[parts]{};
    std::uint16_t used[parts]{};
    bool known[parts]{};
    alignas(4) std::uint8_t values[inputTotal];
    void forget() {
        for (unsigned p = 0; p < parts; ++p)
            known[p] = false;
    }
};

// One material packet's two buffers. `packet` and `list` name the owner; the
// record is found through the packet's own word (J3DDrawPacket::mNativeDiff).
struct Record {
    const void* packet{};
    const void* list{};
    std::uint32_t lastUse{};
    Slot slot[2];
    void forget() {
        slot[0].forget();
        slot[1].forget();
        slot[0].buffer = slot[1].buffer = nullptr;
    }
    // The slot that describes `buffer`, made so when neither does (its parts
    // unknown).
    Slot& slotFor(const void* buffer) {
        if (slot[0].buffer == buffer)
            return slot[0];
        if (slot[1].buffer == buffer)
            return slot[1];
        // A buffer neither slot has seen: the first writes, or the lists
        // were made again. Take a free slot, or start over.
        Slot* s = slot[0].buffer == nullptr ? &slot[0] : slot[1].buffer == nullptr ? &slot[1] : nullptr;
        if (s == nullptr) {
            forget();
            s = &slot[0];
        }
        s->forget();
        s->buffer = buffer;
        return *s;
    }
};

struct Counters {
    std::uint64_t lists{}, whole{}, kept[parts]{}, written[parts]{};
    std::uint64_t original{}, noRecord{}, evicted{};
    std::uint64_t verifyChecked{}, verifyEqual{}, verifyDifferent{}, verifySkipped{};
    char firstDifference[96]{};
};

// One list as J3DMaterial::diff writes it, with `List` the caller's J3D
// calls: begin() (beginDL: swap and start; returns the buffer now current),
// offset(), setOffset(o), write(part) (J3D's block code for that part),
// end() (endDL). Returns true when every part was kept.
template <class List>
bool write(Record& record, const Inputs (&inputs)[parts], List& list, Counters& counters) {
    const void* buffer = list.begin();
    Slot& s = record.slotFor(buffer);
    ++counters.lists;
    bool all = true;
    std::uint32_t at = 0;
    for (unsigned p = 0; p < parts; ++p) {
        const Inputs& in = inputs[p];
        std::uint8_t* values = s.values + inputOffset[p];
        // Kept only where it was written: a part before it of another size
        // moved (or overwrote) it.
        if (s.known[p] && in.keep && s.start[p] == at && s.used[p] == in.used &&
            std::memcmp(values, in.bytes, in.used) == 0) {
            list.setOffset(s.end[p]);
            at = s.end[p];
            ++counters.kept[p];
            continue;
        }
        all = false;
        list.write(static_cast<Part>(p));
        const std::uint32_t end = list.offset();
        s.start[p] = at;
        s.end[p] = end;
        s.known[p] = in.keep && in.used <= inputCapacity[p];
        s.used[p] = in.used;
        if (s.known[p])
            std::memcpy(values, in.bytes, in.used);
        at = end;
        ++counters.written[p];
    }
    list.end();
    counters.whole += all;
    return all;
}

// The contents of the lights a colour part reads, named by serial numbers:
// equal serials, equal contents (a serial is never given twice).
template <unsigned Lights, unsigned InfoBytes, unsigned Entries>
struct LightSets {
    struct Entry {
        std::uint64_t serial{};
        std::uint32_t count{}, present{};
        alignas(4) std::uint8_t info[Lights][InfoBytes];
    };
    Entry entry[Entries]{};
    std::uint64_t nextSerial = 1;
    unsigned nextEntry = 0;
    std::uint64_t lookups{}, inserted{};
    // `info[i]` the bytes of light i, null where the material has no light.
    // 0 when there are more lights than an entry holds.
    std::uint64_t serialOf(const void* const* info, unsigned count) {
        if (count > Lights)
            return 0;
        std::uint32_t present = 0;
        for (unsigned i = 0; i < count; ++i)
            if (info[i] != nullptr)
                present |= 1u << i;
        ++lookups;
        for (unsigned e = 0; e < Entries; ++e) {
            const Entry& x = entry[e];
            if (x.serial == 0 || x.count != count || x.present != present)
                continue;
            unsigned i = 0;
            while (i < count && (info[i] == nullptr || std::memcmp(x.info[i], info[i], InfoBytes) == 0))
                ++i;
            if (i == count)
                return x.serial;
        }
        Entry& x = entry[nextEntry];
        nextEntry = (nextEntry + 1) % Entries;
        x.count = count;
        x.present = present;
        for (unsigned i = 0; i < count; ++i)
            if (info[i] != nullptr)
                std::memcpy(x.info[i], info[i], InfoBytes);
        x.serial = nextSerial++;
        ++inserted;
        return x.serial;
    }
};

// The first difference between a kept list and the original one, as text.
inline void describe(Counters& counters, const void* packet, std::uint32_t keptSize, std::uint32_t originalSize,
                     const std::uint8_t* kept, const std::uint8_t* original) {
    if (counters.firstDifference[0] != 0)
        return;
    const std::uint32_t n = keptSize < originalSize ? keptSize : originalSize;
    std::uint32_t at = 0;
    while (at < n && kept[at] == original[at])
        ++at;
    if (at == n && keptSize == originalSize)
        return;
    const unsigned a = at < keptSize ? kept[at] : 0x100u, b = at < originalSize ? original[at] : 0x100u;
    std::snprintf(counters.firstDifference, sizeof(counters.firstDifference),
                  "packet %p size %lu/%lu byte %lu: kept %03x original %03x", packet, static_cast<unsigned long>(keptSize),
                  static_cast<unsigned long>(originalSize), static_cast<unsigned long>(at), a, b);
}

}  // namespace dusk::native::linkdiff
