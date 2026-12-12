// Property tests of the collision reuse of dBgS_Acch::CrrPos (logic.txt crrskip and crrall,
// d_bg_s_acch.cpp; the rules in runtime/collision_reuse.hpp, which the game calls).
//
// The change (perf-changes.log 2026-12-02, crrall with two stored calls per acch): a CrrPos whose
// input image is byte-identical to one of the acch's last two calls, while no collision object of
// its XZ column changed since (d_bg_s.cpp slot versions), gets the stored output instead of the
// queries. Properties (Docs/3ds/INVARIANTS.md, item P10):
// - I-CRR-1 a served correction equals the one the call would compute now, for every
//   byte-identical input (checked against a model CrrPos that reads every object of its column);
// - I-CRR-2 a hit never comes from a slot whose input differs from the call's;
// - I-CRR-3 the two slots of an acch never hold the same input while both are valid;
// - I-CRR-4 a hit only when no object that touched the stored column then, or touches it now, has
//   changed in any way since the stored call (world snapshots);
// - I-CRR-5 the two slots do their job: an acch alternating between two inputs in a still world is
//   served from its third call on; three inputs in turn are never served; a change outside the
//   column does not refuse a hit.
// The model CrrPos is the game's control flow transliterated around the production helpers
// (findEntry, pickSlot, storeSlot, columnMask, columnUnchanged): nested CrrPos calls (ride
// callbacks), world changes during a call, the verify path (a hit that is computed and stored
// again) and table takeovers are all generated.
//
// Counterexample I-CRR-W, fixed 2026-12-03: the collision clock is a u32; after 2^32 changes a
// version wrapped below the clock of a stored call and a changed object was taken as unchanged, so a
// stale correction was served (1,740 stale hits in 30 wrap cases). Now the clock restarts before the
// top (collision_reuse::nextVersion) and the wrap cases, which start the clock just below the
// restart, must serve no stale entry like every other case.
//
// Counterexample I-CRR-S, fixed 2026-12-04 (P34; seen by the crrall sampled verify in the emulator:
// Forest Temple NPC_KS 540, E_MK 581, Castle Town NPC_CHAT 1077, m_bg_index stored 00, real 0d):
// the wall scan of CrrPos (dBgS::WallCorrect/WallCorrectSort) calls SetNowActorInfo for every slot
// it visits, before the box test that keeps the query in the column, so the output's m_bg_index,
// field_0x7c and field_0x80 are those of the last slot visited anywhere in the world. A slot
// registered, released or re-prioritised outside the column changed them while every slot of the
// column kept its version. The model CrrPos now writes that mark (forward scan oracle) and the
// stored call keeps the mark of collision_reuse::lastVisited (d_bg_s.cpp dBgS_NativeWallScanMark);
// a hit needs the same mark. The old key (column only) runs as the negative control and must serve
// stale corrections.
#include "../runtime/collision_reuse.hpp"
#include "collision_world_model.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace cr = dusk::native::collision_reuse;
using model::Box;
using model::Random;
using model::World;

namespace {

// The input image (SkipImage): byte-compared. It carries the acch's own identity, as the real
// image carries the acch's pointers (position, actor), so two acchs never share an input.
struct Input {
    std::uint32_t key;
    std::int16_t posX, posZ, oldX, oldZ;
    std::uint8_t wallR;
    std::uint8_t state;
    std::uint8_t flags;    // bit 0 FLAG_WALL_NONE, bit 1 FLAG_MOVE_BG_ONLY, bit 2 same-actor check
    std::uint8_t bgIndex;  // m_bg_index (and field_0x7c/0x80) left by the previous call
};
static_assert(sizeof(Input) == 16, "no padding bytes in the compared image");

struct Output {
    std::int16_t posX, posZ;
    std::int16_t scanSlot;     // m_bg_index after the call
    std::uint16_t scanActor;   // field_0x80
    std::uint32_t scanObject;  // field_0x7c
    std::uint32_t spare;
    std::uint64_t result;
};
static_assert(sizeof(Output) == 24, "no padding bytes in the compared image");

// dBgS_NativeScanMark.
struct Mark {
    int slot;
    std::uint32_t object, actor;
    bool operator==(const Mark&) const = default;
};

std::uint32_t actorOf(const Input& in) { return (in.key >> 4) & 63u; }

struct Slot {
    bool valid;
    std::uint32_t clock;
    int end;
    std::uint32_t mask[8];
    Mark scan;
    Input in;
    Output out;
};
struct Entry {
    std::uintptr_t key;
    std::uint32_t revision;
    std::uint8_t newest;
    Slot slot[2];
};
constexpr unsigned kEntries = 64;  // kSkipEntries

int failures = 0;
bool g_control = false;  // the negative control runs: its failures are counted, not reported
unsigned long long controlStale = 0, controlCases = 0, controlScenarioHits = 0;
unsigned long long knownWrapStale = 0, wrapCases = 0;
unsigned long long calls = 0, hits = 0, served = 0, stores = 0, nestedCalls = 0;

void fail(const char* what, std::uint64_t seed, unsigned step, long long a, long long b) {
    if (g_control) return;
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE %s seed=%llu step=%u values=%lld %lld\n", what,
                    static_cast<unsigned long long>(seed), step, a, b);
}

// duskAcchColumn: the old, new and corrected positions widened by twice the widest wall circle + 100.
Box crrColumn(const Input& in, const Output* out) {
    const float margin = 2.0f * float(in.wallR) + 100.0f;
    Box c{float(in.posX), float(in.posX), float(in.posZ), float(in.posZ)};
    const float xs[2] = {float(in.oldX), out ? float(out->posX) : float(in.posX)};
    const float zs[2] = {float(in.oldZ), out ? float(out->posZ) : float(in.posZ)};
    for (int k = 0; k < 2; k++) {
        if (xs[k] < c.minX) c.minX = xs[k];
        if (xs[k] > c.maxX) c.maxX = xs[k];
        if (zs[k] < c.minZ) c.minZ = zs[k];
        if (zs[k] > c.maxZ) c.maxZ = zs[k];
    }
    c.minX -= margin;
    c.maxX += margin;
    c.minZ -= margin;
    c.maxZ += margin;
    return c;
}

// The model CrrPos: a pure function of the input image and of every object whose root box meets
// the column of the input positions (the corrected position only widens the stored column).
Output original(const Input& in, const World& w) {
    std::uint64_t h = 1469598103934665603ull;
    const auto* bytes = reinterpret_cast<const unsigned char*>(&in);
    for (unsigned k = 0; k < sizeof(in); ++k) h = (h ^ bytes[k]) * 1099511628211ull;
    h = w.read(crrColumn(in, nullptr), h);
    Output out{};
    out.posX = std::int16_t(in.posX + int(h % 61) - 30);
    out.posZ = std::int16_t(in.posZ + int((h >> 8) % 61) - 30);
    out.result = h;
    // The wall scan (unless FLAG_WALL_NONE): SetNowActorInfo for every slot it visits, anywhere.
    out.scanSlot = in.bgIndex;
    out.scanActor = 0xffff;
    out.scanObject = 0;
    if (!(in.flags & 1)) {
        const int last = w.lastScanned(actorOf(in), in.flags & 4, in.flags & 2);
        if (last >= 0) {
            out.scanSlot = std::int16_t(last);
            out.scanActor = std::uint16_t(w.obj[last].actor());
            out.scanObject = w.obj[last].serial;
        }
    }
    return out;
}

// d_bg_s.cpp dBgS_NativeWallScanMark, through the production lastVisited.
Mark scanMark(const Input& in, const World& w) {
    Mark m{-1, 0, 0};
    if (in.flags & 1) return m;
    const int last = w.lastScannedFast(actorOf(in), in.flags & 4, in.flags & 2);
    if (last >= 0) m = {last, w.obj[last].serial, w.obj[last].actor()};
    return m;
}

struct Store {
    Entry table[kEntries]{};
    cr::EntryIndex<kEntries> index{};
    // The world when each slot was stored (index: entry x 2 + slot).
    std::vector<model::Object> snapshot = std::vector<model::Object>(kEntries * 2 * 256);
};

struct Run {
    std::uint64_t seed;
    Random rnd;
    World world;
    Store store;
    float extent;
    unsigned mutateDuringCall;  // per 1000 calls
    unsigned nestedPerMille;
    unsigned servePerMille;     // the rest of the hits go the verify way (computed and stored again)
    bool wrap;
    bool control = false;  // the old key: the column only, no wall scan mark
    unsigned step = 0;
    unsigned long long stale = 0;
    // Tracing for the deterministic scenarios.
    bool lastHit = false;

    unsigned home(std::uintptr_t key) const { return unsigned(key >> 4) % kEntries; }

    void checkSlotsDistinct(const Entry& entry) {
        if (entry.slot[0].valid && entry.slot[1].valid &&
            std::memcmp(&entry.slot[0].in, &entry.slot[1].in, sizeof(Input)) == 0)
            fail("I-CRR-3 both slots hold one input", seed, step, entry.slot[0].in.key, 0);
    }

    Output call(std::uintptr_t key, const Input& now, int depth) {
        ++calls;
        Entry* entry = store.index.findEntry(store.table, key, home(key), true);
        const auto revision = ++entry->revision;
        const auto sameInput = [&now](const Slot& s) { return std::memcmp(&s.in, &now, sizeof(Input)) == 0; };
        unsigned comparisons = 0;
        const auto choice = cr::pickSlot(entry->slot, entry->newest, [&](const Slot& s) {
            ++comparisons;
            return sameInput(s);
        });
        const unsigned picked = choice.index;
        Slot* e = &entry->slot[picked];
        const bool matched = choice.matched;
        if (matched != (e->valid && sameInput(*e)) || comparisons > 2)
            fail("slot match disagrees with input", seed, step, picked, comparisons);
        const Mark markNow = scanMark(now, world);
        if (!(now.flags & 1) && markNow.slot != world.lastScanned(actorOf(now), now.flags & 4, now.flags & 2))
            fail("I-CRR-S lastVisited differs from the forward scan", seed, step, markNow.slot, -1);
        bool hit = false;
        if (matched) {
            const Box column = crrColumn(e->in, &e->out);
            int blocker = -1;
            hit = cr::columnUnchanged(world.clock, e->clock, e->mask, e->end, world.chkEnd, world.versions,
                                      [&](int i) { return world.touches(i, column); }, &blocker);
            if (hit && !control && !(e->scan == markNow)) hit = false;  // CrrPos: "wall scan mark changed"
        }
        lastHit = hit;
        if (hit) {
            ++hits;
            if (!matched) fail("I-CRR-2 hit from a slot of another input", seed, step, picked, entry->newest);
            bool staleHit = false;
            const Output fresh = original(now, world);
            if (std::memcmp(&fresh, &e->out, sizeof(Output)) != 0) {
                staleHit = true;
                fail("I-CRR-1 served correction differs from the recomputed one", seed, step,
                         static_cast<long long>(e->out.result & 0x7fffffff), static_cast<long long>(fresh.result & 0x7fffffff));
            }
            // I-CRR-4: every object that touched the stored column then or touches it now is as it was.
            const model::Object* then = &store.snapshot[(std::size_t(entry - store.table) * 2 + picked) * 256];
            const Box column = crrColumn(e->in, &e->out);
            for (int i = 0; i < 256; ++i) {
                const bool touchedThen = (e->mask[i >> 5] >> (i & 31)) & 1u;
                if ((touchedThen || world.touches(i, column)) && !(world.obj[i] == then[i])) {
                    staleHit = true;
                    fail("I-CRR-4 hit while an object of the column changed", seed, step, i, touchedThen);
                    break;
                }
            }
            stale += staleHit;
            if (rnd.below(1000) < servePerMille) {
                ++served;
                return e->out;
            }
        }
        const std::uint32_t clockBefore = world.clock;
        Output out = original(now, world);
        // During the call: a ride callback runs another acch's CrrPos, or the world changes.
        if (depth == 0 && rnd.below(1000) < nestedPerMille) {
            ++nestedCalls;
            const std::uintptr_t other = 0x10000 + 16 * (1 + rnd.below(160));
            Input in{};
            in.key = std::uint32_t(other);
            in.posX = std::int16_t(rnd.below(400)) - 200;
            in.posZ = std::int16_t(rnd.below(400)) - 200;
            in.oldX = in.posX;
            in.oldZ = in.posZ;
            in.wallR = std::uint8_t(rnd.below(60));
            call(other, in, depth + 1);
        }
        if (rnd.below(1000) < mutateDuringCall) world.mutate(rnd, extent);
        if (entry->revision != revision) return out;
        Slot* keep = &entry->slot[cr::storeSlot(matched, picked, entry->newest)];
        keep->valid = world.clock == clockBefore;
        if (keep->valid) {
            ++stores;
            keep->in = now;
            keep->out = out;
            keep->clock = clockBefore;
            keep->scan = markNow;
            const Box column = crrColumn(now, &out);
            cr::columnMask(world.chkEnd, [&](int i) { return world.touches(i, column); }, keep->mask);
            keep->end = world.chkEnd;
            entry->newest = std::uint8_t(keep - entry->slot);
            std::memcpy(&store.snapshot[(std::size_t(entry - store.table) * 2 + std::size_t(keep - entry->slot)) * 256],
                        world.obj, sizeof(world.obj));
        }
        checkSlotsDistinct(*entry);
        return out;
    }
};

// How an acch's input evolves: idle, settling every other tick (E_RB), three states in turn,
// wandering among a few states, walking.
struct Actor {
    std::uintptr_t key;
    unsigned pattern;
    Input states[4];
    unsigned tick;
};

Input makeInput(Random& r, std::uintptr_t key, float extent) {
    Input in{};
    in.key = std::uint32_t(key);
    const int range = int(extent);
    in.posX = std::int16_t(int(r.below(unsigned(2 * range))) - range);
    in.posZ = std::int16_t(int(r.below(unsigned(2 * range))) - range);
    in.oldX = std::int16_t(in.posX + int(r.below(21)) - 10);
    in.oldZ = std::int16_t(in.posZ + int(r.below(21)) - 10);
    in.wallR = std::uint8_t(r.below(80));
    in.state = std::uint8_t(r.below(4));
    in.flags = std::uint8_t((r.below(4) == 0 ? 1 : 0) | (r.below(8) == 0 ? 2 : 0) | (r.below(2) ? 4 : 0));
    in.bgIndex = std::uint8_t(r.below(256));
    return in;
}

Input nextInput(Actor& a, Random& r) {
    const unsigned t = a.tick++;
    switch (a.pattern) {
    case 0: return a.states[0];
    case 1: return a.states[t % 2];
    case 2: return a.states[t % 3];
    case 3: return a.states[r.below(4)];
    default: {
        Input in = a.states[0];
        in.posX = std::int16_t(in.posX + int(t % 40));
        in.oldX = std::int16_t(in.posX - 1);
        return in;
    }
    }
}

void randomCase(std::uint64_t seed, bool wrap, bool control = false) {
    Run run{seed, Random{seed * 0x9E3779B97F4A7C15ull + 7}, World{}, Store{}, 0, 0, 0, 0, wrap, control};
    Random& r = run.rnd;
    run.extent = 600.0f + float(r.below(2400));
    run.mutateDuringCall = r.below(3) == 0 ? 0 : r.below(40);
    run.nestedPerMille = r.below(2) ? 0 : 20 + r.below(80);
    run.servePerMille = r.below(4) == 0 ? 500 : 1000;
    if (wrap) run.world.clock = 0xffffffffu - 40 - r.below(400);
    run.world.populate(r, 10 + int(r.below(180)), run.extent);
    const unsigned actorCount = 4 + r.below(110);  // above 64: the table is taken over
    std::vector<Actor> actors(actorCount);
    for (unsigned k = 0; k < actorCount; ++k) {
        Actor& a = actors[k];
        // Keys spread as heap pointers are; some share a home entry.
        a.key = 0x10000 + 16 * (1 + (r.below(3) == 0 ? r.below(8) * 64 + k : k * 7 + r.below(5)));
        a.pattern = r.below(5);
        for (Input& s : a.states) s = makeInput(r, a.key, run.extent);
        a.tick = 0;
    }
    const unsigned mutatePerMille = r.below(4) == 0 ? 0 : r.below(300);
    for (run.step = 0; run.step < 2500; ++run.step) {
        if (r.below(1000) < mutatePerMille) run.world.mutate(r, run.extent);
        Actor& a = actors[r.below(actorCount)];
        const Input in = nextInput(a, r);
        run.call(a.key, in, 0);
    }
    if (control) {
        ++controlCases;
        controlStale += run.stale;
    } else if (wrap) {
        ++wrapCases;
        knownWrapStale += run.stale;
    }
}

// I-CRR-5: exact hit patterns of one acch in a still world.
// scanChange: '!' registers an object far outside the column whose priority-2 slot the wall scan
// visits last (P34). control: the old key; the scenario then counts the hits it would serve.
void scenario(const char* name, const char* pattern, const char* expected, bool changeInColumn, bool changeOutside,
              bool scanChange = false, bool control = false) {
    Run run{0, Random{12345}, World{}, Store{}, 1000.0f, 0, 0, 1000, false, control};
    Random& r = run.rnd;
    run.world.populate(r, 60, 1000.0f);
    // One object far from everything the acch reads.
    const int far = run.world.regist(r, 1000.0f);
    run.world.obj[far].everywhere = false;
    run.world.obj[far].box = {30000.0f, 30100.0f, 30000.0f, 30100.0f};
    Input states[3];
    for (int k = 0; k < 3; ++k) {
        states[k] = Input{};
        states[k].key = 0x10010;
        states[k].posX = std::int16_t(100 * k);
        states[k].posZ = 50;
        states[k].oldX = states[k].posX;
        states[k].oldZ = 50;
        states[k].wallR = 30;
        states[k].state = std::uint8_t(k);
    }
    // An object under the acch whatever its state.
    const int under = run.world.regist(r, 1000.0f);
    run.world.obj[under].everywhere = false;
    run.world.obj[under].box = {-500.0f, 800.0f, -500.0f, 600.0f};
    for (unsigned i = 0; pattern[i]; ++i) {
        if (pattern[i] == '!') {
            if (changeInColumn) {
                run.world.obj[under].payload ^= 1;
                run.world.bump(under);
            }
            if (changeOutside) {
                run.world.obj[far].payload ^= 1;
                run.world.bump(far);
            }
            if (scanChange) {
                const int added = run.world.regist(r, 1000.0f);
                run.world.obj[added].everywhere = false;
                run.world.obj[added].box = {-40000.0f, -39900.0f, -40000.0f, -39900.0f};
                run.world.obj[added].payload = (2u << 20) | (63u << 24);  // priority 2, another actor
            }
            continue;
        }
        run.step = i;
        run.call(0x10010, states[pattern[i] - 'A'], 0);
        const char want = expected[i];
        if (control) {
            controlScenarioHits += run.lastHit && want != 'h';
            continue;
        }
        if ((want == 'h') != run.lastHit) fail(name, 0, i, run.lastHit, want == 'h');
    }
}

// Replace a full old room with actors sharing a single hash bucket.
// Each actor must keep both of its correction slots across later frames.
void crowdedRoom() {
    Entry table[kEntries]{};
    cr::EntryIndex<kEntries> index;
    for (unsigned room = 0; room < 8; ++room) {
        const unsigned home = room % 2;
        for (unsigned i = 0; i < kEntries; ++i) {
            const auto key = std::uintptr_t(1 + i + kEntries * room);
            if (index.findEntry(table, key, home, false)) fail("unexpected hit", room, i, key, 0);
            auto* e = index.findEntry(table, key, home, true);
            if (e->slot[0].valid || e->slot[1].valid) fail("stale slot", room, i, key, 0);
            e->slot[0].valid = e->slot[1].valid = true;
        }
        for (unsigned i = 0; i < kEntries; ++i) {
            const auto key = std::uintptr_t(1 + i + kEntries * room);
            auto* e = index.findEntry(table, key, home, false);
            if (!e || !e->slot[0].valid || !e->slot[1].valid) fail("crowded room miss", room, i, key, 0);
        }
    }
}

// A frame visits the actors in the same order on every tick. With a
// fixed eviction stride this misses on every call starting at 65 actors.
void overCapacity() {
    for (unsigned extra : {1u, 2u, 4u, 8u, 16u}) {
        Entry table[kEntries]{};
        cr::EntryIndex<kEntries> index;
        const unsigned actors = kEntries + extra;
        unsigned reused = 0;
        for (unsigned tick = 0; tick < 200; ++tick) {
            for (unsigned actor = 0; actor < actors; ++actor) {
                const auto key = std::uintptr_t(actor + 1);
                auto* e = index.findEntry(table, key, actor % 7, true);
                if (e->key != key || (e->slot[0].valid && e->slot[0].in.key != key))
                    fail("actor lookup", tick, actor, e->key, key);
                if (tick >= 10 && e->slot[0].valid) ++reused;
                e->slot[0].in.key = key;
                e->slot[0].valid = true;
            }
        }
        if (100 * reused < (extra <= 2 ? 80u : 30u) * 190 * actors)
            fail("cyclic eviction", actors, 0, reused, 190 * actors);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 300;
    crowdedRoom();
    overCapacity();
    unsigned cases = 6;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        randomCase(seed, false);
        ++cases;
        if (seed % 10 == 0) {
            randomCase(seed, true);
            ++cases;
        }
    }
    // pattern letters are inputs, '!' a change; expected: h hit, m miss (one per letter position).
    scenario("I-CRR-5 idle", "AAAAAA", "mhhhhh", false, false);
    scenario("I-CRR-5 two states in turn", "ABABABAB", "mmhhhhhh", false, false);
    scenario("I-CRR-5 three states in turn", "ABCABCABC", "mmmmmmmmm", false, false);
    scenario("I-CRR-5 change in the column", "ABAB!ABABA", "mmhh mmhhh", true, false);
    scenario("I-CRR-5 change outside the column", "ABAB!ABAB", "mmhh hhhh", false, true);
    scenario("I-CRR-S registration outside the column, visited last by the wall scan", "ABAB!ABAB", "mmhh mmhh",
             false, false, true);
    cases += 6;
    // Negative control: the old key (column versions only) must serve stale corrections.
    const unsigned long long checked[5] = {calls, hits, served, stores, nestedCalls};
    g_control = true;
    for (std::uint64_t seed = 1; seed <= (seeds + 2) / 3; ++seed) randomCase(seed, false, true);
    scenario("I-CRR-S old key", "ABAB!ABAB", "mmhh mmhh", false, false, true, true);
    g_control = false;
    if (controlStale == 0 || controlScenarioHits == 0) {
        ++failures;
        std::printf("COUNTEREXAMPLE I-CRR-S negative control: the old key served no stale correction "
                    "(%llu random, %llu scenario)\n", controlStale, controlScenarioHits);
    }
    std::printf("collision reuse properties: %u cases (%llu calls, %llu hits, %llu served, %llu stores, %llu nested), "
                "%d counterexamples; clock restart (I-CRR-W): %llu stale hits in %llu restart cases; wall scan mark "
                "(I-CRR-S): negative control (old key, column only) %llu stale hits in %llu cases and %llu in the "
                "scenario\n",
                cases, checked[0], checked[1], checked[2], checked[3], checked[4], failures, knownWrapStale, wrapCases, controlStale,
                controlCases, controlScenarioHits);
    return failures ? 1 : 0;
}
