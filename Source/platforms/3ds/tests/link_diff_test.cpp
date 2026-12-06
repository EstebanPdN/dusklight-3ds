// The native Link's kept diff (libs/JSystem/src/J3DGraphBase/J3DNativeLinkDiff.h):
// lists written through linkdiff::write against a double-buffered model of
// J3DDisplayListObj must equal, byte for byte and in size, the lists the
// original code writes into its own pair of buffers, through random value
// changes, original-path writes, remade lists and evicted records. Then the
// checks must catch planted faults: a wrong byte left in a kept part, a part
// whose writer reads a value its inputs leave out, a light set whose serial
// is reused for other contents. Last, a model whose materials share one
// shape packet (one pair of buffers): records kept per material packet over
// it go wrong (the control), and J3DNativeLinkDiff.h ownersDistinct keeps
// such a model on the original path, byte for byte, over pictures of
// alternating values.
#include "../../../libs/JSystem/src/J3DGraphBase/J3DNativeLinkDiff.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <utility>
#include <vector>

namespace linkdiff = dusk::native::linkdiff;

namespace {

constexpr unsigned capacity = 1024;

// The values a model material's three parts are written from.
struct Material {
    std::uint8_t tev[40];      // TEV colours
    bool fog;                  // the fog part is written
    std::uint8_t fogInfo[44];  // fog values
    unsigned texMatrices;      // texgen part: texture matrices (never kept)
    std::uint8_t matrix[48];
    std::uint8_t ambient[8];
    unsigned lights;           // lights present
    std::uint8_t light[8][52];
    // A value the head's writer reads but the inputs below leave out
    // (only the planted fault uses it).
    std::uint8_t hidden;
    bool readsHidden;
};

void writeBytes(std::vector<std::uint8_t>& out, unsigned& at, const void* data, unsigned size) {
    assert(at + size <= out.size());
    std::memcpy(out.data() + at, data, size);
    at += size;
}

// The original code's bytes for one part, written at `at`.
void writePart(const Material& m, linkdiff::Part part, std::vector<std::uint8_t>& out, unsigned& at) {
    const std::uint8_t header[3] = {0x61, std::uint8_t(part), 0x10};
    writeBytes(out, at, header, sizeof(header));
    if (part == linkdiff::head) {
        writeBytes(out, at, m.tev, sizeof(m.tev));
        if (m.fog)
            writeBytes(out, at, m.fogInfo, sizeof(m.fogInfo));
        if (m.readsHidden)
            writeBytes(out, at, &m.hidden, 1);
    } else if (part == linkdiff::texgen) {
        for (unsigned i = 0; i < m.texMatrices; ++i)
            writeBytes(out, at, m.matrix, sizeof(m.matrix));
    } else {
        writeBytes(out, at, m.ambient, sizeof(m.ambient));
        for (unsigned i = 0; i < m.lights; ++i)
            writeBytes(out, at, m.light[i], sizeof(m.light[i]));
    }
}

// J3DDisplayListObj's pair of buffers: beginDL swaps, endDL pads to 32.
struct Lists {
    std::vector<std::uint8_t> buffer[2]{std::vector<std::uint8_t>(capacity), std::vector<std::uint8_t>(capacity)};
    unsigned current = 0, size = 0;
    void swap() { current ^= 1; }
    std::vector<std::uint8_t>& now() { return buffer[current]; }
    void pad(unsigned& at) {
        while (at % 32 != 0)
            now()[at++] = 0;
        size = at;
    }
};

// The original: every part written every time.
void original(Lists& lists, const Material& m) {
    lists.swap();
    unsigned at = 0;
    for (unsigned p = 0; p < linkdiff::parts; ++p)
        writePart(m, linkdiff::Part(p), lists.now(), at);
    lists.pad(at);
}

// linkdiff::write's List over a Lists pair.
struct Writer {
    Lists& lists;
    const Material& m;
    unsigned at = 0;
    const void* begin() {
        lists.swap();
        at = 0;
        return lists.now().data();
    }
    std::uint32_t offset() const { return at; }
    void setOffset(std::uint32_t offset) { at = offset; }
    void write(linkdiff::Part part) { writePart(m, part, lists.now(), at); }
    void end() { lists.pad(at); }
};

// What linkDiffInputs does for this material: the values each part reads.
void inputsOf(const Material& m, std::uint64_t lightSerial, linkdiff::Inputs (&in)[linkdiff::parts]) {
    for (unsigned p = 0; p < linkdiff::parts; ++p)
        in[p].clear(linkdiff::Part(p));
    in[linkdiff::head].add(m.tev);
    in[linkdiff::head].add(m.fog);
    if (m.fog)
        in[linkdiff::head].add(m.fogInfo);
    if (m.texMatrices != 0)
        in[linkdiff::texgen].refuse();
    in[linkdiff::colour].add(m.ambient);
    in[linkdiff::colour].add(m.lights);
    in[linkdiff::colour].add(lightSerial);
}

using Sets = linkdiff::LightSets<8, 52, 4>;

// A model as J3DModel::diff sees it: material packets, each with the index
// of its first shape packet (createMatPacket's mpInitShapePacket), the shape
// packets' pairs of buffers, a record per material packet (mNativeDiff), and
// the model's verdict (mNativeDiffOwners: 0 not looked at, 1 distinct, 2
// shared).
struct Model {
    std::vector<unsigned> shapeOf;
    std::vector<Lists> shapes;
    std::vector<linkdiff::Record> records;
    unsigned owners = 0;
    explicit Model(std::vector<unsigned> shapeOfMaterial, unsigned shapeCount)
        : shapeOf(std::move(shapeOfMaterial)), shapes(shapeCount), records(shapeOf.size()) {}
};

// J3DModel::diff through J3DNativeLinkDiffEnter (J3DMaterial.cpp): an
// admitted model's materials write through their records; a model refused
// (two material packets on one shape packet, or a reference picture) takes
// J3D's own diff, whose J3DMatPacket::beginDiff forgets each record.
// `checkOwners` false is the code before the check (the control). Returns
// true when the model was admitted.
bool diffKept(Model& model, const std::vector<Material>& materials, bool referencePicture, bool checkOwners,
              linkdiff::Counters& counters) {
    if (checkOwners && model.owners == 0) {
        unsigned first = 0, second = 0;
        model.owners = linkdiff::ownersDistinct(
                           unsigned(model.shapeOf.size()),
                           [&model](unsigned i) -> const void* { return &model.shapes[model.shapeOf[i]]; }, first,
                           second)
                           ? 1
                           : 2;
    }
    const bool admitted = !referencePicture && (!checkOwners || model.owners == 1);
    if (!admitted) {
        counters.shared += !referencePicture;
        counters.reference += referencePicture;
    }
    for (unsigned i = 0; i < model.shapeOf.size(); ++i) {
        Lists& lists = model.shapes[model.shapeOf[i]];
        if (!admitted) {
            model.records[i].forget();
            original(lists, materials[i]);
            continue;
        }
        linkdiff::Inputs in[linkdiff::parts];
        inputsOf(materials[i], 0, in);
        Writer writer{lists, materials[i]};
        linkdiff::write(model.records[i], in, writer, counters);
    }
    return admitted;
}

// The original J3DModel::diff into the reference model's buffers.
void diffOriginal(Model& model, const std::vector<Material>& materials) {
    for (unsigned i = 0; i < model.shapeOf.size(); ++i)
        original(model.shapes[model.shapeOf[i]], materials[i]);
}

// Pictures of a model: material i's TEV colours alternate with a period of
// i + 1 pictures (`alternate` false: constant, each material its own). Every
// `referenceEvery`-th picture is a reference picture (0: none). Returns the
// number of pictures after which a shape packet's current list (the one
// callDL draws: size and bytes) differs from the original's; `whole` also
// compares both buffers of each pair, past the lists' ends too.
struct Pictures {
    unsigned pictures = 0, different = 0, firstDifferent = 0, admitted = 0;
    linkdiff::Counters counters;
};
Pictures pictures(const std::vector<unsigned>& shapeOf, unsigned shapeCount, unsigned count, bool alternate,
                  unsigned referenceEvery, bool checkOwners, bool whole) {
    Model kept(shapeOf, shapeCount), reference(shapeOf, shapeCount);
    std::vector<Material> materials(shapeOf.size());
    for (unsigned i = 0; i < materials.size(); ++i) {
        Material& m = materials[i];
        m = Material{};
        for (unsigned b = 0; b < sizeof(m.tev); ++b)
            m.tev[b] = std::uint8_t(0x10 * (i + 1) + b);
        m.fog = false;
        m.lights = 2;
        for (unsigned l = 0; l < 8; ++l)
            for (unsigned b = 0; b < 52; ++b)
                m.light[l][b] = std::uint8_t(l * 52 + b);
    }
    Pictures result;
    for (unsigned picture = 1; picture <= count; ++picture) {
        if (alternate) {
            for (unsigned i = 0; i < materials.size(); ++i)
                materials[i].tev[0] = std::uint8_t(0x10 * (i + 1) + ((picture / (i + 1)) % 2 != 0 ? 0x80 : 0));
        }
        const bool referencePicture = referenceEvery != 0 && picture % referenceEvery == 0;
        result.admitted += diffKept(kept, materials, referencePicture, checkOwners, result.counters);
        diffOriginal(reference, materials);
        ++result.pictures;
        bool same = true;
        for (unsigned s = 0; s < shapeCount; ++s) {
            Lists& a = kept.shapes[s];
            Lists& b = reference.shapes[s];
            same = same && a.current == b.current && a.size == b.size &&
                   std::memcmp(a.now().data(), b.now().data(), a.size) == 0;
            if (whole)
                same = same && a.buffer[0] == b.buffer[0] && a.buffer[1] == b.buffer[1];
        }
        if (!same) {
            ++result.different;
            if (result.firstDifferent == 0)
                result.firstDifferent = picture;
        }
    }
    return result;
}

std::uint64_t serialOf(Sets& sets, const Material& m) {
    const void* info[8]{};
    for (unsigned i = 0; i < m.lights; ++i)
        info[i] = m.light[i];
    return sets.serialOf(info, m.lights);
}

struct Run {
    unsigned lists = 0, compared = 0, different = 0;
    linkdiff::Counters counters;
    char first[160]{};
};

// One model: kept lists against original lists. `mutate` changes the
// material before each list; returns the number of different lists.
template <class Mutate>
Run run(std::mt19937& random, unsigned count, Mutate mutate, bool plantByte, bool readsHidden, bool wholeBuffer) {
    Material m{};
    for (auto& b : m.tev)
        b = std::uint8_t(random());
    m.fog = true;
    for (auto& b : m.fogInfo)
        b = std::uint8_t(random());
    m.lights = 7;
    for (auto& light : m.light)
        for (auto& b : light)
            b = std::uint8_t(random());
    m.readsHidden = readsHidden;
    Lists kept, reference;
    linkdiff::Record record;
    Sets sets;
    Run result;
    // serial -> contents, to prove equal serials are equal contents.
    std::map<std::uint64_t, std::vector<std::uint8_t>> seen;
    bool planted = false;
    for (unsigned i = 0; i < count; ++i) {
        mutate(random, m, i, kept, record);
        const std::uint64_t serial = serialOf(sets, m);
        std::vector<std::uint8_t> contents(m.lights * 52);
        for (unsigned l = 0; l < m.lights; ++l)
            std::memcpy(contents.data() + 52 * l, m.light[l], 52);
        auto [where, fresh] = seen.emplace(serial, contents);
        assert(fresh || where->second == contents);
        linkdiff::Inputs in[linkdiff::parts];
        inputsOf(m, serial, in);
        Writer writer{kept, m};
        const unsigned keptParts = linkdiff::write(record, in, writer, result.counters);
        original(reference, m);
        ++result.lists;
        ++result.compared;
        const bool equal = kept.size == reference.size &&
                           std::memcmp(kept.now().data(), reference.now().data(), kept.size) == 0;
        // The whole buffer, past the list's end too: the same memory, where
        // both pairs have the same history of writes.
        assert(!wholeBuffer || kept.now() == reference.now());
        char text[sizeof(result.first)];
        const bool described = linkdiff::describe(text, sizeof(text), &record, record.slot[record.current], keptParts,
                                                  kept.size, reference.size, kept.now().data(), reference.now().data());
        assert(described == !equal);
        if (!equal) {
            ++result.different;
            if (result.first[0] == 0)
                std::memcpy(result.first, text, sizeof(text));
        }
        // Planted fault 1: a wrong byte in a kept head, as if something else
        // wrote the buffer behind the record's back.
        if (plantByte && !planted && i > 20 && result.counters.kept[linkdiff::head] > 4) {
            kept.now()[5] ^= 0x40;  // inside the head (after its 3-byte header)
            planted = true;
        }
    }
    return result;
}

}  // namespace

int main() {
    std::mt19937 random(0x1E5D1FF);
    // 1. Random value changes on a quiet model: most parts are kept, none
    //    differs.
    {
        auto mutate = [](std::mt19937& r, Material& m, unsigned, Lists&, linkdiff::Record&) {
            const unsigned roll = r() % 100;
            if (roll < 10)
                m.tev[r() % sizeof(m.tev)] ^= std::uint8_t(1 + r() % 255);
            else if (roll < 14)
                m.fog = !m.fog;  // the head changes size: the parts after it move
            else if (roll < 20)
                m.fogInfo[r() % sizeof(m.fogInfo)] ^= 0x01;
            else if (roll < 24)
                m.texMatrices = r() % 3;  // the texgen part, written every time while it has matrices
            else if (roll < 34)
                m.light[r() % 8][r() % 52] ^= 0x80;  // a light moves (light 7 is not read)
            else if (roll < 37)
                m.lights = 5 + r() % 3;  // the colour part changes size
            else if (roll < 40)
                m.ambient[r() % 8] ^= 0x10;
        };
        const Run r = run(random, 20000, mutate, false, false, true);
        std::printf("random changes: lists %u, kept head %llu texgen %llu colour %llu, written head %llu texgen %llu colour %llu, all kept %llu, different %u\n",
                    r.lists, (unsigned long long)r.counters.kept[0], (unsigned long long)r.counters.kept[1],
                    (unsigned long long)r.counters.kept[2], (unsigned long long)r.counters.written[0],
                    (unsigned long long)r.counters.written[1], (unsigned long long)r.counters.written[2],
                    (unsigned long long)r.counters.whole, r.different);
        assert(r.different == 0);
        assert(r.counters.kept[linkdiff::head] > r.lists / 4 && r.counters.kept[linkdiff::colour] > r.lists / 4);
        assert(r.counters.written[linkdiff::head] > 0 && r.counters.written[linkdiff::colour] > 0);
    }
    // 2. The original path writes the lists in between (J3DMatPacket::beginDiff
    //    forgets the record), the lists are made again (new buffers), or the
    //    record is taken by another packet: still none differs.
    {
        auto mutate = [](std::mt19937& r, Material& m, unsigned, Lists& lists, linkdiff::Record& record) {
            const unsigned roll = r() % 100;
            if (roll < 5) {
                // The original diff: a swap and every part written, the
                // record forgotten as beginDiff does.
                original(lists, m);
                record.forget();
            } else if (roll < 8) {
                // single_To_Double or a new model at another address: new
                // buffers holding other bytes.
                for (auto& buffer : lists.buffer) {
                    std::vector<std::uint8_t> fresh(capacity);
                    for (auto& b : fresh)
                        b = std::uint8_t(r());
                    buffer.swap(fresh);
                }
            } else if (roll < 10) {
                record.forget();  // evicted and taken again
            } else if (roll < 20) {
                m.tev[r() % sizeof(m.tev)] ^= 0x04;
            } else if (roll < 26) {
                m.fog = !m.fog;
            } else if (roll < 34) {
                m.light[r() % 7][r() % 52] ^= 0x02;
            }
        };
        // The pairs' histories differ here (extra swaps, new buffers): lists
        // are compared, not whole buffers.
        const Run r = run(random, 20000, mutate, false, false, false);
        std::printf("original writes, new buffers, forgotten records: lists %u, kept head %llu colour %llu, different %u\n",
                    r.lists, (unsigned long long)r.counters.kept[0], (unsigned long long)r.counters.kept[2], r.different);
        assert(r.different == 0);
    }
    // 3. Planted wrong byte in a kept part: the compare must see it at once.
    {
        auto mutate = [](std::mt19937& r, Material& m, unsigned, Lists&, linkdiff::Record&) {
            if (r() % 10 == 0)
                m.ambient[r() % 8] ^= 0x08;
        };
        const Run r = run(random, 200, mutate, true, false, false);
        std::printf("planted byte: different %u, first: %s\n", r.different, r.first);
        // The byte lies in a head that was kept: the line says so.
        assert(r.different > 0 && std::strstr(r.first, "(head, kept)") != nullptr);
    }
    // 4. Planted missing input: the head's writer reads a value its inputs
    //    leave out. The compare must catch the first change of that value.
    {
        auto mutate = [](std::mt19937& r, Material& m, unsigned i, Lists&, linkdiff::Record&) {
            if (i % 37 == 36)
                m.hidden = std::uint8_t(m.hidden + 1 + r() % 3);
        };
        const Run r = run(random, 400, mutate, false, true, false);
        std::printf("planted missing input: different %u, first: %s\n", r.different, r.first);
        assert(r.different > 0 && std::strstr(r.first, "(head, kept)") != nullptr);
    }
    // 5. Light sets: equal serials are equal contents; contents that come
    //    back may keep their serial; more lights than a set holds give 0.
    {
        Sets sets;
        std::uint8_t a[8][52]{}, b[8][52]{};
        b[3][10] = 1;
        const void* infoA[8], *infoB[8];
        for (unsigned i = 0; i < 8; ++i) {
            infoA[i] = a[i];
            infoB[i] = b[i];
        }
        const std::uint64_t sa = sets.serialOf(infoA, 7), sb = sets.serialOf(infoB, 7);
        assert(sa != 0 && sb != 0 && sa != sb);
        assert(sets.serialOf(infoA, 7) == sa);
        infoA[1] = nullptr;  // a light slot without a light
        const std::uint64_t sn = sets.serialOf(infoA, 7);
        assert(sn != sa && sn != sb);
        assert(sets.serialOf(infoA, 9) == 0);
        // Planted reuse: an entry whose contents change behind its serial
        // must not be found for the new contents.
        a[0][0] = 0x55;
        infoA[1] = a[1];
        const std::uint64_t changed = sets.serialOf(infoA, 7);
        assert(changed != sa);
        std::printf("light sets: lookups %llu, inserted %llu\n", (unsigned long long)sets.lookups,
                    (unsigned long long)sets.inserted);
    }
    // 6. One shape packet, several material packets (J3DJointTree::makeHierarchy
    //    lets one shape follow two materials).
    {
        // The check: the first pair that shares, a null owner, distinct owners.
        const int shapes[4] = {};
        unsigned first = 9, second = 9;
        const unsigned same[3] = {0, 0, 0}, apart[3] = {0, 1, 2}, late[4] = {2, 0, 1, 0};
        auto ownerIn = [&shapes](const unsigned* of) {
            return [&shapes, of](unsigned i) -> const void* { return &shapes[of[i]]; };
        };
        assert(!linkdiff::ownersDistinct(3, ownerIn(same), first, second) && first == 0 && second == 1);
        assert(linkdiff::ownersDistinct(3, ownerIn(apart), first, second));
        assert(!linkdiff::ownersDistinct(4, ownerIn(late), first, second) && first == 1 && second == 3);
        assert(linkdiff::ownersDistinct(0, ownerIn(same), first, second));
        static const int one = 1;
        assert(!linkdiff::ownersDistinct(2, [](unsigned i) -> const void* { return i == 1 ? nullptr : &one; }, first,
                                         second) &&
               first == 1 && second == 1);
        // The control: three materials with their own constant TEV colours on
        // one shape packet, records kept per material packet (the code before
        // the check). The third picture finds each buffer described by a
        // record of the material that wrote it two writes ago: all three
        // keep, and the drawn list is the second material's, where the
        // original's is the third's.
        const std::vector<unsigned> shared = {0, 0, 0};
        const Pictures control = pictures(shared, 1, 3, false, 0, false, false);
        std::printf("one shape packet, three materials, records per material without the check: different after "
                    "picture %u (%u of %u pictures)\n",
                    control.firstDifferent, control.different, control.pictures);
        assert(control.firstDifferent == 3);
        const Pictures controlAlternating = pictures(shared, 1, 60, true, 0, false, false);
        assert(controlAlternating.different > 0);
        // With the check the model is never admitted: J3D's own diff writes
        // it, byte for byte and buffer for buffer, constant values or not,
        // with reference pictures between.
        for (const bool alternate : {false, true}) {
            const Pictures p = pictures(shared, 1, 60, alternate, 7, true, true);
            assert(p.different == 0 && p.admitted == 0 && p.counters.lists == 0);
            assert(p.counters.shared + p.counters.reference == 60 && p.counters.reference == 8);
        }
        // A model where only two of four materials share: refused as a whole.
        const std::vector<unsigned> some = {0, 1, 2, 1};
        const Pictures mixed = pictures(some, 3, 60, true, 0, true, true);
        assert(mixed.different == 0 && mixed.admitted == 0 && mixed.counters.shared == 60);
        // Distinct shape packets: admitted (reference pictures aside), parts
        // kept, every list still the original's.
        const std::vector<unsigned> distinct = {0, 1, 2};
        const Pictures own = pictures(distinct, 3, 60, true, 7, true, true);
        std::printf("three materials on their own shape packets, alternating colours, a reference picture in seven: "
                    "admitted %u of %u pictures, kept head %llu written head %llu, different %u\n",
                    own.admitted, own.pictures, (unsigned long long)own.counters.kept[linkdiff::head],
                    (unsigned long long)own.counters.written[linkdiff::head], own.different);
        assert(own.different == 0 && own.admitted == 52 && own.counters.reference == 8);
        assert(own.counters.kept[linkdiff::head] > 0 && own.counters.written[linkdiff::head] > 0);
    }
    std::printf("link diff test: pass\n");
    return 0;
}
