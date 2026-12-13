// I-LOAD-3: the zelda.lod reader thread of runtime/model_lod.cpp, compiled
// unchanged on the host with model_lod_store.cpp, load_build_stubs/ (J3D
// model data, <3ds.h>) and a real std::thread as the reader.
//
// A synthetic zelda.lod is written in a temporary directory (the store's
// "sdmc:/3ds/DuskLight/zelda.lod" is then a relative path). The FS read on
// the reader thread sleeps a random 0-1.5 ms and fails for every seventh
// record. Random stages and pictures from fixed seeds play the game thread:
// frameBegin, then find() on a random part of the stage's models, sometimes
// twice in one picture. Checked:
//   async (default):
//   - no record is read on the game thread (FSFILE_Read only on the reader);
//   - the first find of a model in a stage is null: it is drawn whole;
//   - a model without a record, or whose read failed, stays null in the stage;
//   - a non-null result is the record of that model (shapes, levels, lists,
//     batches, level indices) and stays the same pointer for the stage;
//   - the levels of the picture before a stage change are still readable
//     after frameBegin(true) (AddressSanitizer: no early free);
//   - every model with a good record gets its levels while it is drawn
//     (bounded: 3000 pictures), also after 300 pictures unseen;
//   - observed, not a failure: a model switching from null to its levels
//     between two finds of one picture (the draft property "switches only at
//     a picture boundary" does not hold: the switch happens at the first find
//     after the read is in, which can be mid-picture).
//   sync (argument "sync", lod-read-sync.txt on the card):
//   - no reader thread and no FS-service read; the first find returns the levels.
#include "../runtime/model_lod.hpp"
#include "../runtime/model_lod_store.hpp"
#include "JSystem/J3DGraphAnimator/J3DModelData.h"
#include <3ds.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// ---- <3ds.h> stand-ins ----
namespace {
std::thread::id gameThread;
std::atomic<unsigned> readsOnGame{0}, readsOnReader{0}, threadsCreated{0}, failedReads{0};
// Leaked on purpose: the detached reader may still read them while the process ends.
auto* handles = new std::map<Handle, std::FILE*>;
auto* handleLock = new std::mutex;
auto* badOffsets = new std::set<u64>;
struct Event { std::mutex lock; std::condition_variable wake; bool signalled = false; };
}
FS_Path fsMakePath(FS_PathType type, const void* path) {
    return {type, u32(path ? std::strlen(static_cast<const char*>(path)) + 1 : 0), path};
}
Result FSUSER_OpenFileDirectly(Handle* out, FS_ArchiveID, FS_Path, FS_Path path, u32 flags, u32) {
    if (flags != FS_OPEN_READ) return -1;
    std::FILE* file = std::fopen(("sdmc:" + std::string(static_cast<const char*>(path.data))).c_str(), "rb");
    if (!file) return -1;
    std::lock_guard guard(*handleLock);
    *out = Handle(handles->size() + 1);
    (*handles)[*out] = file;
    return 0;
}
Result FSFILE_Read(Handle handle, u32* got, u64 offset, void* buffer, u32 size) {
    if (std::this_thread::get_id() == gameThread) ++readsOnGame; else ++readsOnReader;
    thread_local std::uint64_t s = 0x2545f4914f6cdd1dull;
    s ^= s << 13; s ^= s >> 7; s ^= s << 17;
    std::this_thread::sleep_for(std::chrono::microseconds(s % 1500));
    if (badOffsets->count(offset)) { ++failedReads; return -1; }
    std::FILE* file;
    { std::lock_guard guard(*handleLock); file = handles->at(handle); }
    const ssize_t n = pread(fileno(file), buffer, size, off_t(offset));
    if (n < 0) return -1;
    *got = u32(n);
    return 0;
}
Result FSFILE_Write(Handle, u32*, u64, const void*, u32, u32) { return -1; }
Result FSFILE_GetSize(Handle, u64*) { return -1; }
Result FSFILE_SetSize(Handle, u64) { return -1; }
Result FSFILE_Close(Handle handle) {
    std::lock_guard guard(*handleLock);
    std::fclose(handles->at(handle));
    handles->erase(handle);
    return 0;
}
void LightEvent_Init(LightEvent* event, ResetType) { event->impl = new Event; }
void LightEvent_Wait(LightEvent* event) {
    auto* e = static_cast<Event*>(event->impl);
    std::unique_lock lock(e->lock);
    e->wake.wait(lock, [&] { return e->signalled; });
    e->signalled = false; // one-shot
}
void LightEvent_Signal(LightEvent* event) {
    auto* e = static_cast<Event*>(event->impl);
    { std::lock_guard lock(e->lock); e->signalled = true; }
    e->wake.notify_one();
}
Thread threadCreate(ThreadFunc entry, void* arg, std::size_t, int, int, bool detached) {
    ++threadsCreated;
    std::thread thread(entry, arg);
    if (detached) thread.detach(); else std::abort();
    return reinterpret_cast<Thread>(std::uintptr_t(1));
}
Result svcGetThreadPriority(s32* out, Handle) { *out = 0x30; return 0; }
u64 svcGetSystemTick() {
    return u64(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
extern "C" void OSReport(const char*, ...) {}

// ---- the test ----
namespace {
using namespace dusk::native;
namespace lod = dusk::native::model_lod;
int failures = 0;
std::uint64_t seed = 0;
void fail(const char* what, const std::string& detail) {
    if (failures++ < 20) std::printf("COUNTEREXAMPLE lod reader %s: %s seed=%llu\n", what, detail.c_str(),
                                     static_cast<unsigned long long>(seed));
}
struct Rng {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return unsigned(next() % n); }
};
void putLe(std::vector<u8>& o, std::uint64_t v, unsigned bytes) { for (unsigned i = 0; i < bytes; ++i) o.push_back(u8(v >> (8 * i))); }

// What a model's record says, to compare a found Model with.
struct BatchPlan { u16 vertices; u32 full; std::array<std::vector<u16>, model_lod::levels> level; };
struct ShapePlan { unsigned levels; std::vector<BatchPlan> batch; }; // one batch per group when levelled
struct TestModel {
    J3DModelData data;
    std::vector<std::unique_ptr<J3DShape>> shapes;
    std::vector<std::unique_ptr<J3DShapeDraw>> draws;
    std::vector<ShapePlan> plan;
    enum Kind { good, missing, bad } kind = good;
    std::uint64_t key = 0;
    std::vector<u8> record;
    u64 offset = 0;
};
u32 generation = 0;

std::unique_ptr<TestModel> makeModel(Rng& rng) {
    auto m = std::make_unique<TestModel>();
    m->data.vertexData.mNativeGeneration = ++generation;
    const unsigned shapes = 1 + rng.below(3);
    for (unsigned s = 0; s < shapes; ++s) {
        auto shape = std::make_unique<J3DShape>();
        const unsigned groups = 1 + rng.below(2);
        ShapePlan plan{s == 0 ? 1 + rng.below(3) : rng.below(4), {}};
        for (unsigned g = 0; g < groups; ++g) {
            auto draw = std::make_unique<J3DShapeDraw>();
            draw->list.resize(32 + rng.below(64));
            for (auto& b : draw->list) b = u8(rng.next());
            shape->draws.push_back(draw.get());
            m->draws.push_back(std::move(draw));
            if (plan.levels) {
                BatchPlan b{u16(4 + rng.below(60)), 3 * (1 + rng.below(40)), {}};
                for (unsigned l = 0; l < plan.levels; ++l) {
                    const unsigned count = 3 * rng.below(b.full / 3 + 1);
                    for (unsigned k = 0; k < count; ++k) b.level[l].push_back(u16(rng.below(b.vertices)));
                }
                plan.batch.push_back(b);
            }
        }
        m->data.shapes.push_back(shape.get());
        m->shapes.push_back(std::move(shape));
        m->plan.push_back(plan);
    }
    // The key exactly as model_lod.cpp computes it (keyOf).
    std::uint64_t key = modelLodKeySeed;
    for (auto* shape : m->data.shapes)
        for (auto* draw : shape->draws)
            key = modelLodCombine(key, modelLodListHash(draw->getDisplayList(), draw->getDisplayListSize()), draw->getDisplayListSize());
    m->key = key;
    // Format 1 record (model_lod_store.hpp).
    unsigned groups = 0, batches = 0, words = 0;
    for (std::size_t s = 0; s < m->plan.size(); ++s) {
        groups += unsigned(m->shapes[s]->draws.size());
        for (auto& b : m->plan[s].batch) { ++batches; for (auto& l : b.level) words += unsigned(l.size()); }
    }
    auto& r = m->record;
    putLe(r, modelLodRecordMagic, 4); putLe(r, m->plan.size(), 2); putLe(r, groups, 2); putLe(r, batches, 4); putLe(r, words, 4);
    unsigned firstGroup = 0;
    for (std::size_t s = 0; s < m->plan.size(); ++s) {
        putLe(r, firstGroup, 2); putLe(r, m->shapes[s]->draws.size(), 1); putLe(r, m->plan[s].levels, 1);
        for (unsigned l = 0; l < model_lod::levels; ++l) {
            const float e = l < m->plan[s].levels ? 0.25f * float(l + 1) : 0.0f;
            u32 v; std::memcpy(&v, &e, 4); putLe(r, v, 4);
        }
        firstGroup += unsigned(m->shapes[s]->draws.size());
    }
    unsigned firstBatch = 0;
    for (std::size_t s = 0; s < m->plan.size(); ++s)
        for (std::size_t g = 0; g < m->shapes[s]->draws.size(); ++g) {
            auto* draw = m->shapes[s]->draws[g];
            putLe(r, modelLodListHash(draw->getDisplayList(), draw->getDisplayListSize()), 8);
            putLe(r, draw->getDisplayListSize(), 4);
            const bool levelled = m->plan[s].levels != 0;
            putLe(r, levelled ? firstBatch : firstBatch, 2); putLe(r, levelled ? 1 : 0, 2);
            firstBatch += levelled;
        }
    for (auto& shape : m->plan)
        for (auto& b : shape.batch) {
            putLe(r, b.vertices, 2); putLe(r, 0, 2); putLe(r, b.full, 4); putLe(r, 0x5eed, 4);
            for (unsigned l = 0; l < model_lod::levels; ++l) putLe(r, b.level[l].size(), 4);
        }
    for (auto& shape : m->plan)
        for (auto& b : shape.batch)
            for (auto& l : b.level) for (auto i : l) putLe(r, i, 2);
    const unsigned roll = rng.below(10);
    m->kind = roll < 2 ? TestModel::missing : TestModel::good;
    return m;
}

// The store around the records of every model that has one (keys sorted).
void writeStore(std::vector<TestModel*> models) {
    models.erase(std::remove_if(models.begin(), models.end(), [](auto* m) { return m->kind == TestModel::missing; }), models.end());
    std::sort(models.begin(), models.end(), [](auto* a, auto* b) { return a->key < b->key; });
    std::vector<u8> out(modelLodHeaderBytes, 0);
    const std::size_t indexAt = out.size();
    out.resize(indexAt + models.size() * modelLodIndexBytes);
    const std::size_t dataAt = out.size();
    u32 largest = 0;
    for (std::size_t n = 0; n < models.size(); ++n) {
        while (out.size() % 4) out.push_back(0);
        auto* m = models[n];
        const u64 offset = out.size() - dataAt;
        m->offset = out.size();
        out.insert(out.end(), m->record.begin(), m->record.end());
        std::vector<u8> e;
        putLe(e, m->key, 8); putLe(e, 1, 4); putLe(e, 64, 4); putLe(e, offset, 4); putLe(e, m->record.size(), 4);
        std::copy(e.begin(), e.end(), out.begin() + std::ptrdiff_t(indexAt + n * modelLodIndexBytes));
        largest = std::max<u32>(largest, u32(m->record.size()));
        if (n % 7 == 3) { m->kind = TestModel::bad; badOffsets->insert(m->offset); }
    }
    while (out.size() % 4) out.push_back(0);
    const u64 fileBytes = out.size() + modelLodTrailerBytes;
    std::vector<u8> h(modelLodMagic, modelLodMagic + 8);
    putLe(h, 1, 4); putLe(h, modelLodBatchRule, 4); putLe(h, models.size(), 4); putLe(h, largest, 4);
    putLe(h, modelLodHeaderBytes, 8); putLe(h, dataAt, 8); putLe(h, fileBytes, 8); putLe(h, 0, 8);
    putLe(h, modelLodCrc32(0, out.data() + indexAt, models.size() * modelLodIndexBytes), 4); putLe(h, 0, 4);
    const auto crc = modelLodCrc32(0, h.data(), h.size());
    for (int i = 0; i < 4; ++i) h[60 + i] = u8(crc >> (8 * i));
    std::copy(h.begin(), h.end(), out.begin());
    std::vector<u8> t(modelLodTrailerMagic, modelLodTrailerMagic + 8);
    putLe(t, 1, 4); putLe(t, 0, 4); putLe(t, fileBytes, 8);
    t.resize(modelLodTrailerBytes, 0);
    const auto tcrc = modelLodCrc32(0, t.data(), t.size());
    for (int i = 0; i < 4; ++i) t[60 + i] = u8(tcrc >> (8 * i));
    out.insert(out.end(), t.begin(), t.end());
    std::FILE* file = std::fopen("sdmc:/3ds/DuskLight/zelda.lod", "wb");
    if (!file || std::fwrite(out.data(), 1, out.size(), file) != out.size()) { std::printf("cannot write the store\n"); std::exit(2); }
    std::fclose(file);
}

// A found Model against the model's record; reads every field (ASan: the block is live).
bool matches(const TestModel& m, const lod::Model* found, std::string& why) {
    if (found->shapes != m.plan.size()) { why = "shape count"; return false; }
    for (std::size_t s = 0; s < m.plan.size(); ++s) {
        const auto& shape = found->shape[s];
        const auto& plan = m.plan[s];
        if (shape.levels != plan.levels) { why = "levels of shape " + std::to_string(s); return false; }
        if (!plan.levels) { if (shape.group) { why = "group of a shape without levels"; return false; } continue; }
        if (shape.groups != m.shapes[s]->draws.size()) { why = "group count"; return false; }
        for (unsigned g = 0; g < shape.groups; ++g) {
            const auto& group = shape.group[g];
            const auto* draw = m.shapes[s]->draws[g];
            if (group.list != draw->getDisplayList() || group.listBytes != draw->getDisplayListSize() || group.batches != 1) {
                why = "group list";
                return false;
            }
            const auto& batch = group.batch[0];
            const auto& b = plan.batch[g];
            if (batch.vertexCount != b.vertices || batch.fullIndices != b.full) { why = "batch"; return false; }
            for (unsigned l = 0; l < model_lod::levels; ++l) {
                if (batch.count[l] != b.level[l].size()) { why = "level count"; return false; }
                for (unsigned k = 0; k < batch.count[l]; ++k)
                    if (batch.source[l][k] != b.level[l][k]) { why = "level index"; return false; }
            }
        }
    }
    return true;
}

unsigned midPictureSwitches = 0, pictures = 0, finds = 0, levelsFound = 0;

void runAsync(Rng& rng) {
    // Stages: their own models plus a few that stay loaded across stages (same model data).
    std::vector<std::unique_ptr<TestModel>> all;
    std::vector<std::vector<TestModel*>> stages(5);
    std::vector<TestModel*> resident;
    for (unsigned n = 0; n < 12; ++n) { all.push_back(makeModel(rng)); resident.push_back(all.back().get()); }
    for (auto& stage : stages) {
        stage = resident;
        const unsigned count = 60 + rng.below(60);
        for (unsigned n = 0; n < count; ++n) { all.push_back(makeModel(rng)); stage.push_back(all.back().get()); }
    }
    std::vector<TestModel*> everything;
    for (auto& m : all) everything.push_back(m.get());
    writeStore(everything);
    lod::open();
    if (!lod::available()) { fail("store", "not opened"); return; }
    if (threadsCreated != 1) fail("reader thread", std::to_string(threadsCreated.load()) + " threads");
    std::vector<const lod::Model*> previous; // pointers found in the picture before
    std::vector<const TestModel*> previousOwner;
    for (std::size_t stageIndex = 0; stageIndex < stages.size(); ++stageIndex) {
        auto& stage = stages[stageIndex];
        std::map<const TestModel*, const lod::Model*> held; // non-null result in this stage
        std::set<const TestModel*> seen;
        // A part of the stage is left unseen for 301-400 pictures after its first sight.
        std::set<const TestModel*> hidden;
        for (auto* m : stage) if (rng.below(6) == 0) hidden.insert(m);
        const unsigned hideFrom = 2, hideFor = 301 + rng.below(100);
        const unsigned randomPictures = hideFor + 40 + rng.below(80);
        for (unsigned picture = 0;; ++picture) {
            const bool settle = picture >= randomPictures;
            if (settle && picture > randomPictures + 3000) {
                for (auto* m : stage)
                    if (m->kind == TestModel::good && !held.count(m))
                        fail("levels never arrive", "model generation " + std::to_string(m->data.vertexData.mNativeGeneration));
                break;
            }
            lod::frameBegin(picture == 0 && stageIndex > 0);
            ++pictures;
            // The packets of the picture before still point at its levels.
            std::string why;
            for (std::size_t n = 0; n < previous.size(); ++n)
                if (!matches(*previousOwner[n], previous[n], why)) fail("levels of the picture before changed", why);
            previous.clear();
            previousOwner.clear();
            bool allIn = true, sleptThisPicture = false;
            for (auto* m : stage) {
                const bool hiddenNow = hidden.count(m) && picture >= hideFrom && picture < hideFrom + hideFor;
                if (hiddenNow || (!settle && rng.below(2))) { allIn = allIn && (m->kind != TestModel::good || held.count(m)); continue; }
                const unsigned looks = rng.below(4) == 0 ? 2 : 1;
                const lod::Model* first = nullptr;
                // At most one slow second look a picture (each sleeps 2 ms).
                const bool slowPicture = looks == 2 && !sleptThisPicture && m->kind == TestModel::good && seen.count(m) && !held.count(m) && rng.below(16) == 0;
                sleptThisPicture = sleptThisPicture || slowPicture;
                for (unsigned look = 0; look < looks; ++look) {
                    // A second instance of the model drawn later in a long picture.
                    if (look && slowPicture) std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    const lod::Model* found = lod::find(&m->data);
                    ++finds;
                    const bool firstSight = !seen.count(m);
                    seen.insert(m);
                    if (firstSight && found) fail("first sight in a stage is not drawn whole", std::to_string(m->kind));
                    if (found && m->kind != TestModel::good) fail("levels without a good record", std::to_string(m->kind));
                    if (found && !matches(*m, found, why)) fail("levels are not the model's record", why);
                    auto it = held.find(m);
                    if (it != held.end() && found != it->second) fail("levels changed within a stage", "null or another block");
                    if (found && it == held.end()) { held[m] = found; ++levelsFound; }
                    if (look == 0) first = found;
                    else if (!first && found) ++midPictureSwitches;
                    if (found) { previous.push_back(found); previousOwner.push_back(m); }
                }
                allIn = allIn && (m->kind != TestModel::good || held.count(m));
            }
            if (settle && allIn) break;
            if (settle || picture % 8 == 0) std::this_thread::sleep_for(std::chrono::microseconds(settle ? 1000 : 200));
        }
    }
    if (readsOnGame) fail("record read on the game thread", std::to_string(readsOnGame.load()));
    if (!readsOnReader) fail("reader thread", "never read");
}

void runSync(Rng& rng) {
    std::vector<std::unique_ptr<TestModel>> all;
    std::vector<TestModel*> everything;
    for (unsigned n = 0; n < 80; ++n) { all.push_back(makeModel(rng)); everything.push_back(all.back().get()); }
    writeStore(everything);
    lod::open();
    if (threadsCreated) fail("sync mode started a reader thread", std::to_string(threadsCreated.load()));
    for (unsigned picture = 0; picture < 4; ++picture) {
        lod::frameBegin(false);
        ++pictures;
        for (auto& m : all) {
            const lod::Model* found = lod::find(&m->data);
            ++finds;
            std::string why;
            // The sync read goes through the store's FILE (no FS-service read, no
            // failure injected there): every model with a record has its levels at once.
            if ((m->kind != TestModel::missing) != (found != nullptr)) fail("sync first find", std::to_string(m->kind));
            if (found && !matches(*m, found, why)) fail("sync levels are not the model's record", why);
            levelsFound += picture == 0 && found;
        }
    }
    if (readsOnGame || readsOnReader) fail("sync mode read through the FS service", std::to_string(readsOnGame + readsOnReader));
}
}

int main(int argc, char** argv) {
    const bool sync = argc > 1 && !std::strcmp(argv[1], "sync");
    seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1;
    gameThread = std::this_thread::get_id();
    char work[] = "/tmp/load-build-lod-XXXXXX";
    if (!mkdtemp(work) || chdir(work) || mkdir("sdmc:", 0700) || mkdir("sdmc:/3ds", 0700) || mkdir("sdmc:/3ds/DuskLight", 0700)) {
        std::printf("cannot make the card directory\n");
        return 2;
    }
    if (sync) { std::FILE* f = std::fopen("sdmc:/3ds/DuskLight/lod-read-sync.txt", "wb"); std::fclose(f); }
    Rng rng{seed * 0x9e3779b97f4a7c15ull + 7};
    if (sync) runSync(rng); else runAsync(rng);
    std::printf("lod reader %s: %s: seed %llu, %u pictures, %u finds, %u models got their levels, %u reads on the reader thread, "
                "%u on the game thread, %u failed reads injected, %lu asked again (queue full), %lu not collected in 300 pictures, "
                "%u null-to-levels switches inside a picture (observed, allowed), %d counterexamples\n",
                sync ? "sync" : "async", failures ? "FAIL" : "pass", static_cast<unsigned long long>(seed), pictures, finds, levelsFound,
                readsOnReader.load(), readsOnGame.load(), failedReads.load(), static_cast<unsigned long>(lod::counters().queueFull),
                static_cast<unsigned long>(lod::counters().uncollected), midPictureSwitches, failures);
    std::fflush(stdout);
    // The detached reader is still waiting: end without running destructors under it.
    std::_Exit(failures ? 1 : 0);
}
