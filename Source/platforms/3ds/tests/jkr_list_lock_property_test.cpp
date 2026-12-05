// I-THR-23 (protocol item P61): JKRDvdFile::sDvdList and
// JKRFileLoader::sVolumeList are JSUPtrLists changed by the game thread,
// JASTaskThread and the DVD thread at the same time on the New 3DS (the
// console stopped in JSUPtrList::remove, Faron Woods, 2026-12-04).
//
// The real JSUList.cpp runs here: THREADS threads append (or prepend) and
// remove their own links on one shared list, ROUNDS times, with the order of
// operations drawn from a fixed-seed xorshift. After the threads join, the
// list must be whole: every link the threads still hold is in it, prev/next
// agree, the walk length equals the count and the walk ends at the tail.
//
//   jkr-list-lock-property-test locked SEEDS   -> exit 0, 0 counterexamples
//   jkr-list-lock-property-test unlocked SEEDS -> the negative control: the
//       same work without the lock must break the list (exit 1, or a crash)
#include "JSystem/JSupport/JSUList.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {
constexpr int threads = 3, links = 24, rounds = 4000;
constexpr int links_per_order = 16, order_rounds = 3000;
std::recursive_mutex guard;  // as JKR_VOLUME_LIST_GUARD / DUSK_DVD_LIST

struct Rng {
    unsigned state;
    unsigned next() { state ^= state << 13; state ^= state >> 17; state ^= state << 5; return state; }
};

// Returns an empty string when the list is whole, else what is wrong.
const char* check(JSUPtrList& list, std::vector<std::vector<JSUPtrLink*>>& owned, std::vector<std::vector<bool>>& in) {
    unsigned walked = 0;
    JSUPtrLink* previous = nullptr;
    for (JSUPtrLink* link = list.getFirstLink(); link; link = link->getNext()) {
        if (link->getPrev() != previous) return "prev does not match the walk";
        if (link->getList() != &list) return "a link in the list names another list";
        previous = link;
        if (++walked > unsigned(threads * links)) return "the walk does not end";
    }
    if (previous != list.getLastLink()) return "the walk does not end at the tail";
    if (walked != list.getNumLinks()) return "the count differs from the walk";
    unsigned expected = 0;
    for (int t = 0; t < threads; ++t)
        for (int k = 0; k < links; ++k) {
            const bool member = owned[t][k]->getList() == &list;
            if (member != in[t][k]) return "a link's membership differs from its thread's record";
            expected += in[t][k];
        }
    if (expected != walked) return "links are missing from the walk";
    return "";
}

int run(bool locked, unsigned seed) {
    JSUPtrList list;
    std::vector<std::vector<JSUPtrLink*>> owned(threads);
    std::vector<std::vector<bool>> in(threads, std::vector<bool>(links));
    for (int t = 0; t < threads; ++t)
        for (int k = 0; k < links; ++k) owned[t].push_back(new JSUPtrLink(nullptr));
    std::atomic<int> start{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t)
        pool.emplace_back([&, t] {
            Rng rng{seed * 2654435761u + unsigned(t) * 40503u + 1u};
            ++start;
            while (start.load() < threads) {}
            for (int r = 0; r < rounds; ++r) {
                const int k = int(rng.next() % links);
                auto op = [&] {
                    if (in[t][k]) { list.remove(owned[t][k]); in[t][k] = false; }
                    else { (rng.next() & 1) ? list.append(owned[t][k]) : list.prepend(owned[t][k]); in[t][k] = true; }
                };
                if (locked) { std::lock_guard<std::recursive_mutex> hold(guard); op(); }
                else op();
            }
        });
    for (auto& t : pool) t.join();
    const char* wrong = check(list, owned, in);
    if (*wrong) {
        std::printf("COUNTEREXAMPLE %s seed=%u: %s\n", locked ? "locked" : "unlocked", seed, wrong);
        return 1;
    }
    return 0;
}
}

// Lock order (case 93's hang, 2026-12-04): a heap destroys its loaders with its own lock held
// (JKRExpHeap::do_freeAll -> callAllDisposer -> ~JKRArchive removes the loader from the
// volume list under the list lock): heap lock, then list lock. A global lookup that held the
// list lock while it called a loader (getResource allocates from a heap) took them the other
// way round. "walk-locked" is that old lookup, "walk-snapshot" the fix (copy under the list
// lock, call the loaders without it). Two threads, fixed seeds; a lock not taken within
// 2 s is a deadlock.
int runOrder(bool snapshot, unsigned seed) {
    JSUPtrList list;
    std::timed_mutex heapLock, listLock;
    std::vector<JSUPtrLink*> links;
    for (int k = 0; k < links_per_order; ++k) { links.push_back(new JSUPtrLink(nullptr)); list.append(links.back()); }
    std::atomic<bool> stuck{false};
    auto take = [&](std::timed_mutex& m) {
        if (m.try_lock_for(std::chrono::seconds(2))) return true;
        stuck = true;
        return false;
    };
    std::thread freer([&] {  // heap lock -> list lock (a heap destroying its loaders)
        Rng rng{seed * 7919u + 1u};
        for (int r = 0; r < order_rounds && !stuck; ++r) {
            if (!take(heapLock)) return;
            std::this_thread::yield();
            if (!take(listLock)) { heapLock.unlock(); return; }
            JSUPtrLink* link = links[rng.next() % links.size()];
            if (link->getList()) list.remove(link); else list.prepend(link);
            listLock.unlock();
            heapLock.unlock();
        }
    });
    std::thread walker([&] {  // a global lookup calling each loader, which allocates (heap lock)
        for (int r = 0; r < order_rounds && !stuck; ++r) {
            if (snapshot) {
                JSUPtrLink* copy[links_per_order];
                int n = 0;
                if (!take(listLock)) return;
                for (JSUPtrLink* link = list.getFirstLink(); link && n < links_per_order; link = link->getNext()) copy[n++] = link;
                listLock.unlock();
                for (int i = 0; i < n && !stuck; ++i) { if (!take(heapLock)) return; heapLock.unlock(); }
            } else {
                if (!take(listLock)) return;
                for (JSUPtrLink* link = list.getFirstLink(); link && !stuck; link = link->getNext()) {
                    std::this_thread::yield();
                    if (!take(heapLock)) { listLock.unlock(); return; }
                    heapLock.unlock();
                }
                listLock.unlock();
            }
        }
    });
    freer.join();
    walker.join();
    if (stuck) {
        std::printf("COUNTEREXAMPLE %s seed=%u: deadlock (a lock not taken within 2 s)\n", snapshot ? "walk-snapshot" : "walk-locked", seed);
        return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && (!std::strcmp(argv[1], "walk-snapshot") || !std::strcmp(argv[1], "walk-locked"))) {
        const bool snapshot = !std::strcmp(argv[1], "walk-snapshot");
        const unsigned seeds = argc > 2 ? unsigned(std::atoi(argv[2])) : 20;
        unsigned stuck = 0;
        for (unsigned seed = 1; seed <= seeds; ++seed) {
            stuck += unsigned(runOrder(snapshot, seed));
            if (stuck) break;
        }
        std::printf("JKR list lock order (%s): %u seeds, %d rounds each, %u deadlocks\n", argv[1], seeds, order_rounds, stuck);
        return stuck ? 1 : 0;
    }
    const bool locked = argc > 1 && !std::strcmp(argv[1], "locked");
    const unsigned seeds = argc > 2 ? unsigned(std::atoi(argv[2])) : 200;
    unsigned broken = 0;
    for (unsigned seed = 1; seed <= seeds; ++seed) {
        broken += unsigned(run(locked, seed));
        if (!locked && broken) break;  // the negative control needs one
    }
    std::printf("JKR list lock (%s): %u seeds, %d threads x %d rounds on %d links each, %u broken lists\n",
                locked ? "locked" : "unlocked", seeds, threads, rounds, links, broken);
    return broken ? 1 : 0;
}
