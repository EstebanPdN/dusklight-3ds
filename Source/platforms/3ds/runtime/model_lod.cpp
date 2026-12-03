#include "model_lod.hpp"
#include "model_lod_store.hpp"
#include "JSystem/J3DGraphAnimator/J3DModelData.h"
#include "JSystem/J3DGraphBase/J3DShape.h"
#include "JSystem/J3DGraphBase/J3DShapeDraw.h"
#include "JSystem/J3DGraphBase/J3DVertex.h"
#include <atomic>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <3ds.h>
#include "../../../include/d/d_native_lod.h"

extern "C" void OSReport(const char*, ...);

namespace dusk::native::model_lod {
namespace {
// What one model's levels cost in memory is one block: the runtime structs
// followed by the record as read (the level indices point into it).
struct Held {
    Held* next;
    std::size_t bytes;
};
ModelLodStore store;
bool opened = false;
Held* current = nullptr;   // levels of the models of this stage
Held* retired = nullptr;   // levels of the stage before, freed at the next boundary
Counters count;
// Generation of a model data -> its levels, or absent, or a read in flight
// (request: its index in the reader's table). Open addressing, the
// generation is never 0 and never reused (J3DVertexData).
struct Slot { std::uint32_t generation; const Model* model; std::int16_t request; };
constexpr unsigned slotCount = 2048, probeLimit = 32;
Slot slots[slotCount];
unsigned slotsUsed = 0;
const Model* const absent = reinterpret_cast<const Model*>(1);
const Model* const pending = reinterpret_cast<const Model*>(2); // the reader has the record's read
const Model* const unknown = reinterpret_cast<const Model*>(3); // asked again at the next sight
// Level data a stage may hold (main heap, not linear memory).
constexpr std::size_t heldLimit = 3u << 20;

void freeList(Held*& list) {
    while (list) {
        Held* next = list->next;
        count.heldBytes -= list->bytes;
        std::free(list);
        list = next;
    }
}
Slot* remember(std::uint32_t generation, const Model* model, int request = -1) {
    unsigned slot = (generation * 2654435761u) % slotCount;
    for (unsigned n = 0; n < probeLimit; ++n, slot = (slot + 1) % slotCount)
        if (!slots[slot].generation) {
            slots[slot] = {generation, model, std::int16_t(request)};
            ++slotsUsed;
            return &slots[slot];
        }
    ++count.full; // no slot: asked again next time (bounded by the probe)
    return nullptr;
}
std::uint64_t ticksToMicroseconds(std::uint64_t ticks) { return ticks * 1000000ull / SYSCLOCK_ARM11; }

// Records are read by a thread of their own (Alpha 25). Read in the picture
// that first showed its model, a record stalled that picture: the console's
// Alpha 24 run read 1,649 records in 79.3 s of game-thread time (48 ms each;
// his play before it 6 to 55 ms by size: dumps/alpha24 "Native model levels"
// log lines), each time a room opened or the camera turned to models not
// seen yet in that stage. The game thread now only finds the record in the
// index (in memory) and parses it once read; the model is drawn whole, as
// without levels, for the few pictures the read takes. The reader is below
// the game thread's priority on the same core: its SD call waits in the FS
// service, not on the CPU. sdmc:/3ds/DuskLight/lod-read-sync.txt keeps the
// read in the picture as before (also used when the thread cannot start).
namespace reader {
enum : std::uint8_t { idle, queued, done };
struct Request {
    std::atomic<std::uint8_t> state{idle};
    // Written by the game thread before `queued`, read by the reader after.
    std::uint64_t offset{};
    std::uint32_t bytes{};
    std::uint8_t* buffer{};
    // Written by the reader before `done`, read by the game thread after.
    bool ok{};
    std::uint64_t ticks{};
    // Game thread only.
    ModelLodEntry entry{};
    std::uint32_t generation{};
    unsigned slot{};       // its slot, while `orphan` is false
    bool orphan{};         // its slot was cleared: freed once read
    std::uint32_t since{}; // picture it was asked in
};
constexpr unsigned requestCount = 32;
Request requests[requestCount];
// Record bytes being read (game thread): a room that opens on many models
// asks for them over a few pictures rather than taking the main heap at once.
constexpr std::size_t inFlightLimit = 512u << 10;
std::size_t inFlight = 0;
// A read not collected in this many pictures (its model was not drawn
// again) gives its request back; the model asks again at its next sight.
constexpr std::uint32_t uncollectedPictures = 300;
LightEvent kick;
Handle file{};
bool on = false;
std::uint32_t picture = 0;
void main(void*) {
    for (;;) {
        LightEvent_Wait(&kick);
        for (auto& r : requests) {
            if (r.state.load(std::memory_order_acquire) != queued) continue;
            const std::uint64_t start = svcGetSystemTick();
            u32 got = 0;
            r.ok = R_SUCCEEDED(FSFILE_Read(file, &got, r.offset, r.buffer, r.bytes)) && got == r.bytes;
            r.ticks = svcGetSystemTick() - start;
            r.state.store(done, std::memory_order_release);
        }
    }
}
void start() {
    if (std::FILE* sync = std::fopen("sdmc:/3ds/DuskLight/lod-read-sync.txt", "rb")) {
        std::fclose(sync);
        OSReport("Native model levels: records read in the picture that needs them (lod-read-sync.txt)\n");
        return;
    }
    if (R_FAILED(FSUSER_OpenFileDirectly(&file, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""),
                                         fsMakePath(PATH_ASCII, "/3ds/DuskLight/zelda.lod"), FS_OPEN_READ, 0))) {
        OSReport("Native model levels: reader file refused, records read in the picture that needs them\n");
        return;
    }
    LightEvent_Init(&kick, RESET_ONESHOT);
    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    // Detached: it only ever waits for work or in the FS service; the process
    // ends it. Its handle is not libc's FILE, so no libc lock is held there.
    on = threadCreate(main, nullptr, 8 * 1024, priority + 2 < 0x3f ? priority + 2 : 0x3f, -2, true) != nullptr;
    if (!on) FSFILE_Close(file);
    OSReport(on ? "Native model levels: records read by their own thread\n"
                : "Native model levels: reader thread refused, records read in the picture that needs them\n");
}
}

// The record key of a model: its display lists, in shape and group order.
bool keyOf(J3DModelData* data, std::uint64_t& key) {
    const unsigned shapes = data->getShapeNum();
    if (!shapes) return false;
    key = modelLodKeySeed;
    for (unsigned s = 0; s < shapes; ++s) {
        J3DShape* shape = data->getShapeNodePointer(u16(s));
        if (!shape) return false;
        for (unsigned g = 0; g < shape->getMtxGroupNum(); ++g) {
            J3DShapeDraw* draw = shape->getShapeDraw(u16(g));
            if (!draw || !draw->getDisplayList()) return false;
            key = modelLodCombine(key, modelLodListHash(draw->getDisplayList(), draw->getDisplayListSize()), draw->getDisplayListSize());
        }
    }
    return true;
}
const Model* build(J3DModelData* data, const ModelLodEntry& entry, const std::uint8_t* raw);
// Models looked up in this stage that have no record (what is still left
// out of levels and joins): their key, the process that drew them
// (d_native_lod.h drawOwnerName) and shape count, for the log.
struct Missing { std::uint64_t key; std::int16_t owner; std::uint16_t shapes; };
constexpr unsigned missingKept = 64;
Missing missing[missingKept];
unsigned missingCount = 0, missingLogged = 0;
std::uint32_t stageFound = 0, stageMissing = 0;
void noteMissing(J3DModelData* data, std::uint64_t key) {
    ++stageMissing;
    if (missingCount < missingKept)
        missing[missingCount++] = {key, dNativeLod::drawOwnerName, std::uint16_t(data->getShapeNum())};
}

// Reads (in the calling picture) and checks the record of `data`; null when
// there is none for it.
const Model* load(J3DModelData* data) {
    std::uint64_t key;
    if (!keyOf(data, key)) return nullptr;
    ModelLodEntry entry;
    if (!store.find(key, entry)) { ++count.missing; noteMissing(data, key); return nullptr; }
    if (count.heldBytes + entry.bytes > heldLimit) { ++count.full; return nullptr; }
    const std::uint64_t start = svcGetSystemTick();
    std::unique_ptr<std::uint8_t[]> raw(new (std::nothrow) std::uint8_t[entry.bytes]);
    if (!raw || !store.read(entry, raw.get(), entry.bytes)) { ++count.readFailures; return nullptr; }
    count.readMicroseconds += ticksToMicroseconds(svcGetSystemTick() - start);
    count.pictureMicroseconds += ticksToMicroseconds(svcGetSystemTick() - start);
    return build(data, entry, raw.get());
}
// Checks a record read for `data` and builds its levels.
const Model* build(J3DModelData* data, const ModelLodEntry& entry, const std::uint8_t* raw) {
    const unsigned shapes = data->getShapeNum();
    ++count.reads;
    count.readBytes += entry.bytes;
    ModelLodRecord record;
    if (!record.parse({raw, entry.bytes}, store.formatVersion()) || record.shapes() != shapes) { ++count.mismatched; return nullptr; }
    const std::size_t bytes = sizeof(Held) + sizeof(Model) + sizeof(Shape) * record.shapes() + sizeof(Group) * record.groups() +
                              sizeof(Batch) * record.batches() + entry.bytes + 16;
    auto* block = static_cast<std::uint8_t*>(std::malloc(bytes));
    if (!block) { ++count.full; return nullptr; }
    auto* held = new (block) Held{nullptr, bytes};
    auto* model = new (block + sizeof(Held)) Model{};
    auto* shapeArray = reinterpret_cast<Shape*>(block + sizeof(Held) + sizeof(Model));
    auto* groupArray = reinterpret_cast<Group*>(shapeArray + record.shapes());
    auto* batchArray = reinterpret_cast<Batch*>(groupArray + record.groups());
    auto* bytesCopy = reinterpret_cast<std::uint8_t*>(batchArray + record.batches());
    bytesCopy += (16 - (reinterpret_cast<std::uintptr_t>(bytesCopy) & 15)) & 15;
    std::memcpy(bytesCopy, raw, entry.bytes);
    // Views into the copy: parse it again where it now lives.
    if (!record.parse({bytesCopy, entry.bytes}, store.formatVersion())) { std::free(block); ++count.mismatched; return nullptr; }
    model->shapes = std::uint16_t(shapes);
    model->shape = shapeArray;
    bool usable = false, allListsSame = true;
    for (unsigned s = 0; s < shapes; ++s) {
        const auto sv = record.shape(s);
        J3DShape* shape = data->getShapeNodePointer(u16(s));
        auto& out = *new (&shapeArray[s]) Shape{};
        if (sv.groups != shape->getMtxGroupNum()) { std::free(block); ++count.mismatched; return nullptr; }
        // Every list must be the recorded one, or the shape is drawn whole.
        bool same = true;
        for (unsigned g = 0; g < sv.groups && same; ++g) {
            const auto gv = record.group(sv.firstGroup + g);
            J3DShapeDraw* draw = shape->getShapeDraw(u16(g));
            same = gv.listBytes == draw->getDisplayListSize() &&
                   gv.listHash == modelLodListHash(draw->getDisplayList(), draw->getDisplayListSize());
        }
        if (!same) { ++count.mismatched; allListsSame = false; continue; }
        if (!sv.levels) continue;
        out.levels = sv.levels;
        out.protectedRim = sv.protectedRim;
        out.foliage = sv.foliage;
        out.error = sv.error;
        out.groups = sv.groups;
        out.group = &groupArray[sv.firstGroup];
        for (unsigned g = 0; g < sv.groups; ++g) {
            const auto gv = record.group(sv.firstGroup + g);
            J3DShapeDraw* draw = shape->getShapeDraw(u16(g));
            auto& group = *new (&groupArray[sv.firstGroup + g]) Group{};
            group.list = draw->getDisplayList();
            group.listBytes = gv.listBytes;
            group.batches = gv.batches;
            group.batch = &batchArray[gv.firstBatch];
            for (unsigned b = 0; b < gv.batches; ++b) {
                const auto bv = record.batch(gv.firstBatch + b);
                auto& batch = *new (&batchArray[gv.firstBatch + b]) Batch{};
                batch.vertexCount = bv.vertexCount;
                batch.fullIndices = bv.fullIndices;
                batch.fullHash = bv.fullHash;
                batch.foliage = sv.foliage;
                for (unsigned l = 0; l < levels; ++l) { batch.source[l] = bv.indices[l]; batch.count[l] = bv.count[l]; }
            }
        }
        usable = true;
    }
    // Join classes only for the model they were made for: every list the
    // recorded one and the same number of materials.
    if (allListsSame && record.materials() && record.materials() == data->getMaterialNum()) {
        model->materials = std::uint16_t(record.materials());
        model->joinClass = record.joinClassBytes();
        usable = true;
        bool classes = false;
        for (unsigned m = 0; m < record.materials() && !classes; ++m) classes = record.joinClass(m) != modelLodJoinNone;
        count.joinModels += classes;
    }
    if (!usable) { std::free(block); return nullptr; }
    held->next = current;
    current = held;
    count.heldBytes += bytes;
    ++count.models;
    ++stageFound;
    return model;
}
}

Counters& counters() { return count; }
namespace {
JoinCounters joins;
}
JoinCounters& joinCounters() { return joins; }

void open() {
    const auto status = store.open("sdmc:/3ds/DuskLight/zelda.lod");
    opened = status == ModelLodStore::Status::ready;
    OSReport("Native model levels: %s%s (sdmc:/3ds/DuskLight/zelda.lod, %lu models, index %lu KiB; made by Tools/3ds/model_lod.py)\n",
             ModelLodStore::statusText(status), opened ? "" : ": every model is drawn whole",
             static_cast<unsigned long>(store.models()), static_cast<unsigned long>(store.indexBytes() / 1024));
    if (opened) reader::start();
}
bool available() { return opened; }
bool joinAvailable() { return opened && store.formatVersion() >= 2; }

// The game thread's side of a read on the reader thread.
namespace {
// Collects a finished read for the model of slot `s` (or leaves it pending).
const Model* collect(Slot& s, J3DModelData* data) {
    reader::Request& r = reader::requests[s.request];
    if (r.state.load(std::memory_order_acquire) != reader::done) return nullptr;
    const std::uint64_t start = svcGetSystemTick();
    count.readMicroseconds += ticksToMicroseconds(r.ticks);
    const Model* model = nullptr;
    if (!r.ok) ++count.readFailures;
    else if (count.heldBytes + r.entry.bytes > heldLimit) ++count.full;
    else model = build(data, r.entry, r.buffer);
    delete[] r.buffer;
    r.buffer = nullptr;
    reader::inFlight -= r.bytes;
    r.state.store(reader::idle, std::memory_order_relaxed);
    s.model = model ? model : absent;
    s.request = -1;
    count.parseMicroseconds += ticksToMicroseconds(svcGetSystemTick() - start);
    return model;
}
// Finds the record of a model not seen yet and gives its read to the reader;
// false when it has to be asked again at the next sight (every request in
// use, the in-flight bytes at their limit, no memory for the record).
bool request(J3DModelData* data, std::uint32_t generation, Slot* known) {
    std::uint64_t key;
    ModelLodEntry entry;
    if (!keyOf(data, key)) {
        noteMissing(data, 0);
        if (known) known->model = absent; else remember(generation, absent);
        return true;
    }
    if (!store.find(key, entry)) {
        ++count.missing;
        noteMissing(data, key);
        if (known) known->model = absent; else remember(generation, absent);
        return true;
    }
    if (count.heldBytes + entry.bytes > heldLimit) {
        ++count.full;
        if (known) known->model = absent; else remember(generation, absent);
        return true;
    }
    unsigned index = 0;
    while (index < reader::requestCount && reader::requests[index].state.load(std::memory_order_acquire) != reader::idle) ++index;
    if (index == reader::requestCount || (reader::inFlight && reader::inFlight + entry.bytes > reader::inFlightLimit)) {
        ++count.queueFull;
        return false;
    }
    auto* buffer = new (std::nothrow) std::uint8_t[entry.bytes];
    if (!buffer) { ++count.readFailures; return false; }
    Slot* slot = known ? known : remember(generation, pending, int(index));
    if (!slot) { delete[] buffer; return false; }
    slot->model = pending;
    slot->request = std::int16_t(index);
    reader::Request& r = reader::requests[index];
    r.offset = entry.offset;
    r.bytes = entry.bytes;
    r.buffer = buffer;
    r.entry = entry;
    r.generation = generation;
    r.slot = unsigned(slot - slots);
    r.orphan = false;
    r.since = reader::picture;
    reader::inFlight += entry.bytes;
    r.state.store(reader::queued, std::memory_order_release);
    LightEvent_Signal(&reader::kick);
    ++count.queued;
    return true;
}
}

const Model* find(J3DModelData* data) {
    if (!opened || !data) return nullptr;
    const std::uint32_t generation = data->getVertexData().mNativeGeneration;
    if (!generation) return nullptr;
    unsigned slot = (generation * 2654435761u) % slotCount;
    Slot* known = nullptr;
    for (unsigned n = 0; n < probeLimit; ++n, slot = (slot + 1) % slotCount) {
        if (slots[slot].generation == generation) { known = &slots[slot]; break; }
        if (!slots[slot].generation) break;
    }
    if (known && known->model == pending) return collect(*known, data);
    if (known && known->model != unknown) return known->model == absent ? nullptr : known->model;
    if (reader::on) {
        const std::uint64_t start = svcGetSystemTick();
        request(data, generation, known);
        count.parseMicroseconds += ticksToMicroseconds(svcGetSystemTick() - start);
        return nullptr;
    }
    const Model* model = load(data);
    if (known) known->model = model ? model : absent;
    else remember(generation, model ? model : absent);
    return model;
}

void reportStage(const char* when);
void frameBegin(bool stageChanged) {
    if (stageChanged) reportStage("ended");
    freeList(retired);
    ++reader::picture;
    if (reader::on) {
        for (auto& r : reader::requests) {
            if (r.state.load(std::memory_order_acquire) != reader::done) continue;
            const bool late = reader::picture - r.since > reader::uncollectedPictures;
            if (!r.orphan && !late) continue;
            // A read nobody will collect: its model was not drawn again
            // (asked again at its next sight) or its slot is gone.
            if (!r.orphan) { slots[r.slot].model = unknown; slots[r.slot].request = -1; }
            delete[] r.buffer;
            r.buffer = nullptr;
            reader::inFlight -= r.bytes;
            r.state.store(reader::idle, std::memory_order_relaxed);
            ++count.uncollected;
        }
    }
    if (!stageChanged && slotsUsed < slotCount * 3 / 4) return;
    // Everything found so far is looked up again from now on; what the
    // packets entered last still point at is freed at the next boundary.
    retired = current;
    current = nullptr;
    std::memset(slots, 0, sizeof(slots));
    slotsUsed = 0;
    for (auto& r : reader::requests)
        if (r.state.load(std::memory_order_acquire) != reader::idle) r.orphan = true;
}

// Models of the stage with and without a record, and the keys of those
// without that were not logged yet (eight a line: one OSReport line is cut
// at the log's line length).
void reportStage(const char* when) {
    if (opened && (stageFound || stageMissing)) {
        OSReport("Native model levels, stage %s: models looked up %lu, with a record %lu, without %lu\n", when,
                 static_cast<unsigned long>(stageFound + stageMissing), static_cast<unsigned long>(stageFound),
                 static_cast<unsigned long>(stageMissing));
        while (missingLogged < missingCount) {
            char line[256];
            int at = std::snprintf(line, sizeof(line), "Native model levels, without a record (key owner shapes):");
            for (unsigned n = 0; n < 6 && missingLogged < missingCount; ++n, ++missingLogged) {
                const Missing& m = missing[missingLogged];
                at += std::snprintf(line + at, sizeof(line) - std::size_t(at), " %016llx %d %u", static_cast<unsigned long long>(m.key),
                                    int(m.owner), unsigned(m.shapes));
            }
            OSReport("%s\n", line);
        }
    }
    if (when[0] == 'e') stageFound = stageMissing = missingCount = missingLogged = 0;
}
void report() {
    if (!opened) return;
    reportStage("so far");
    const DrawCounters d = takeDrawCounters();
    Counters& c = count;
    // Two lines: one OSReport line is cut at the log's line length.
    OSReport("Native model levels: models %lu (records missing %lu, lists changed %lu, read %lu: %lu KiB in %lu ms, failed %lu, "
             "table/heap full %lu), held %lu KiB\n",
             static_cast<unsigned long>(c.models), static_cast<unsigned long>(c.missing), static_cast<unsigned long>(c.mismatched),
             static_cast<unsigned long>(c.reads), static_cast<unsigned long>(c.readBytes / 1024),
             static_cast<unsigned long>(c.readMicroseconds / 1000), static_cast<unsigned long>(c.readFailures),
             static_cast<unsigned long>(c.full), static_cast<unsigned long>(c.heldBytes / 1024));
    // Where the reads ran: in pictures (the game thread waited for the SD)
    // or on the reader thread (the game thread only looked up and parsed).
    OSReport("Native model levels, reads: %s; game thread waited %lu ms for the SD and spent %lu ms finding and parsing; "
             "queued %lu, asked again later %lu, not collected %lu\n",
             reader::on ? "reader thread" : "in the picture", static_cast<unsigned long>(c.pictureMicroseconds / 1000),
             static_cast<unsigned long>(c.parseMicroseconds / 1000), static_cast<unsigned long>(c.queued),
             static_cast<unsigned long>(c.queueFull), static_cast<unsigned long>(c.uncollected));
    OSReport("Native model levels, last pictures: shapes seen %lu reduced %lu (level 0/1/2/3: %lu/%lu/%lu/%lu), shadow shapes %lu "
             "reduced %lu; batches %lu reduced %lu shadow %lu refused batch %lu pool %lu; indices saved %llu shadow %llu\n",
             static_cast<unsigned long>(c.shapesSeen), static_cast<unsigned long>(c.shapesReduced),
             static_cast<unsigned long>(c.levelChoices[0]), static_cast<unsigned long>(c.levelChoices[1]),
             static_cast<unsigned long>(c.levelChoices[2]), static_cast<unsigned long>(c.levelChoices[3]),
             static_cast<unsigned long>(c.shadowShapes), static_cast<unsigned long>(c.shadowReduced),
             static_cast<unsigned long>(d.batches), static_cast<unsigned long>(d.reduced), static_cast<unsigned long>(d.shadowReduced),
             static_cast<unsigned long>(d.refusedBatch), static_cast<unsigned long>(d.refusedPool),
             static_cast<unsigned long long>(d.indicesSaved), static_cast<unsigned long long>(d.shadowIndicesSaved));
    // Format 2 only: a format 1 store logs exactly what it logged before.
    if (store.formatVersion() >= 2) {
        OSReport("Native packet join, last pictures: models with classes %lu, packets joined %lu (%lu of another instance), refused "
                 "material %lu shape %lu; next packet of the same model without a record %lu, of another class %lu\n",
                 static_cast<unsigned long>(c.joinModels), static_cast<unsigned long>(joins.joined),
                 static_cast<unsigned long>(joins.instances),
                 static_cast<unsigned long>(joins.refusedMaterial), static_cast<unsigned long>(joins.refusedShape),
                 static_cast<unsigned long>(joins.sameModelNoRecord), static_cast<unsigned long>(joins.sameModelOtherClass));
        joins = {};
    }
    c.shapesSeen = c.shapesReduced = c.shadowShapes = c.shadowReduced = 0;
    for (auto& v : c.levelChoices) v = 0;
}
}
