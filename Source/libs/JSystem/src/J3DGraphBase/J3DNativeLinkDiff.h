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
// - nothing else writes these buffers: J3DMatPacket::beginDiff, the original
//   path, forgets a record; a new packet starts without one; a model two of
//   whose material packets share their first shape packet, the owner of the
//   buffers, is not admitted (ownersDistinct);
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
constexpr const char* partNames[parts] = {"head", "texgen", "colour"};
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
    // The slot the latest write() used: its parts lay out the list just
    // written (describe).
    std::uint8_t current{};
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

// One report's counts (J3DMaterial.cpp): lists written through here, those
// whose parts were all kept, parts kept and written; lists the original path
// wrote over a record (J3DMatPacket::beginDiff); the player's models left to
// J3D's own diff, in a reference picture (features::reference,
// manualReference) or because two of their material packets share a shape
// packet (ownersDistinct); records taken over from another packet.
struct Counters {
    std::uint64_t lists{}, whole{}, kept[parts]{}, written[parts]{};
    std::uint64_t original{}, reference{}, shared{}, evicted{};
};
// Verify mode's totals since the start, never reset: lists compared with
// the original's, equal, different, not compared (no scratch buffer), and
// the first difference (describe).
struct Verify {
    std::uint64_t checked{}, equal{}, different{}, skipped{};
    char first[160]{};
};

// One list as J3DMaterial::diff writes it, with `List` the caller's J3D
// calls: begin() (beginDL: swap and start; returns the buffer now current),
// offset(), setOffset(o), write(part) (J3D's block code for that part),
// end() (endDL). Returns the parts kept (bit p for part p); the slot used is
// record.slot[record.current].
template <class List>
unsigned write(Record& record, const Inputs (&inputs)[parts], List& list, Counters& counters) {
    const void* buffer = list.begin();
    Slot& s = record.slotFor(buffer);
    record.current = static_cast<std::uint8_t>(&s - record.slot);
    ++counters.lists;
    unsigned keptParts = 0;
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
            keptParts |= 1u << p;
            continue;
        }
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
    counters.whole += keptParts == (1u << parts) - 1u;
    return keptParts;
}

// The buffers a material's list is written into belong to its first shape
// packet (J3DMatPacket::mpInitShapePacket's J3DDisplayListObj), the records
// to the material packets. J3DJointTree::makeHierarchy gives a material the
// shape that follows it in the model's hierarchy, and nothing stops one shape
// from following two materials; J3DModel::createMatPacket then gives both
// packets the same shape packet. Their diffs write the same pair of buffers
// in turn, and each record would describe what its own material wrote last,
// not what the buffer holds. Such a model is not admitted: J3D's own diff
// writes it. True when the `count` owners `ownerOf(i)` are distinct and none
// is null; otherwise false with the first pair that shares one in `first` <
// `second` (equal: owner `first` is null). Looked at once per model.
template <class OwnerOf>
bool ownersDistinct(unsigned count, OwnerOf ownerOf, unsigned& first, unsigned& second) {
    for (unsigned i = 0; i < count; ++i) {
        const void* const owner = ownerOf(i);
        if (owner == nullptr) {
            first = second = i;
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            if (ownerOf(j) == owner) {
                first = j;
                second = i;
                return false;
            }
        }
    }
    return true;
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

// The first difference between a kept list and the original one, as text in
// `text`: the byte, the part of the kept list it lies in (by `slot`, the one
// write() just used) and whether write() kept that part (`keptParts`, its
// result) or wrote it, and the two bytes (100: past that list's end). False
// when the lists are equal.
inline bool describe(char* text, std::size_t size, const void* packet, const Slot& slot, unsigned keptParts,
                     std::uint32_t keptSize, std::uint32_t originalSize, const std::uint8_t* kept,
                     const std::uint8_t* original) {
    const std::uint32_t n = keptSize < originalSize ? keptSize : originalSize;
    std::uint32_t at = 0;
    while (at < n && kept[at] == original[at])
        ++at;
    if (at == n && keptSize == originalSize)
        return false;
    const char* part = "padding";
    const char* how = "";
    for (unsigned p = 0; p < parts; ++p) {
        if (at >= slot.start[p] && at < slot.end[p]) {
            part = partNames[p];
            how = (keptParts >> p & 1u) != 0 ? ", kept" : ", written";
            break;
        }
    }
    const unsigned a = at < keptSize ? kept[at] : 0x100u, b = at < originalSize ? original[at] : 0x100u;
    std::snprintf(text, size, "packet %p size %lu/%lu byte %lu (%s%s): kept %03x original %03x", packet,
                  static_cast<unsigned long>(keptSize), static_cast<unsigned long>(originalSize),
                  static_cast<unsigned long>(at), part, how, a, b);
    return true;
}

}  // namespace dusk::native::linkdiff
