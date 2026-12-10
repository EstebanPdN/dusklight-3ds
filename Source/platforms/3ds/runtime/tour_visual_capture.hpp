#pragma once

#include "clock.hpp"
#include <array>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <new>

namespace dusk::native {
enum class TourVisualReason : unsigned { none = 0, entry = 1, periodic = 2, evidence = 4, exit = 8 };

// Real elapsed time still advances in cutscenes and under slow rendering.
// A late frame consumes one deadline. There is no catch-up burst.
class TourVisualSchedule {
public:
    static constexpr auto interval = 10 * nativeTickFrequency;

    void enter() { entryPending = true; }
    TourVisualReason sample(std::uint64_t tick, bool visible) {
        if (entryPending) {
            if (!visible) return TourVisualReason::none;
            entryPending = false;
            last = tick;
            return TourVisualReason::entry;
        }
        if (tick - last < interval) return TourVisualReason::none;
        last = tick;
        return TourVisualReason::periodic;
    }

private:
    std::uint64_t last{};
    bool entryPending{true};
};

// Single render producer and single SD consumer. The consumer's current
// write occupies a slot until its files close. Only a full queue needs to wait.
// The two pictures are allocated at the first capture and kept: a session
// without tour visuals does not carry their 860 KiB in the load image.
// reserve() and reserveWhenAvailable() answer nullptr when there is no memory.
template<class Picture>
class TourVisualQueue {
public:
    static constexpr unsigned capacity = 2;

    TourVisualQueue() = default;
    TourVisualQueue(const TourVisualQueue&) = delete;
    TourVisualQueue& operator=(const TourVisualQueue&) = delete;
    ~TourVisualQueue() {
        if (auto* p = pictures.load(std::memory_order_relaxed)) {
            for (unsigned i = 0; i < capacity; ++i) std::destroy_at(&p[i]);
            std::free(p);
        }
    }
    Picture* reserve() {
        auto* p = storage();
        if (!p) return nullptr;
        const auto tail = written.load(std::memory_order_relaxed);
        if (tail - read.load(std::memory_order_acquire) == capacity) return nullptr;
        return &p[tail % capacity];
    }
    template<class Wait>
    Picture* reserveWhenAvailable(Wait wait) {
        if (!storage()) return nullptr;
        while (true) {
            if (auto* picture = reserve()) return picture;
            wait();
        }
    }
    void publish() { written.fetch_add(1, std::memory_order_release); }
    template<class Write, class Released>
    void drain(Write write, Released released) {
        for (unsigned i = 0; i < capacity; ++i) {
            const auto head = read.load(std::memory_order_relaxed);
            if (head == written.load(std::memory_order_acquire)) return;
            // Published after the storage existed: the acquire above sees it.
            write(pictures.load(std::memory_order_relaxed)[head % capacity]);
            read.store(head + 1, std::memory_order_release);
            released();
        }
    }
    std::size_t storageBytes() const { return pictures.load(std::memory_order_relaxed) ? sizeof(Picture) * capacity : 0; }

private:
    // The producer's thread only allocates; the consumer reads the pointer
    // after an acquire of `written`.
    Picture* storage() {
        if (auto* p = pictures.load(std::memory_order_relaxed)) return p;
        auto* p = static_cast<Picture*>(std::malloc(sizeof(Picture) * capacity));
        if (!p) return nullptr;
        for (unsigned i = 0; i < capacity; ++i) ::new (&p[i]) Picture{};
        pictures.store(p, std::memory_order_release);
        return p;
    }
    std::atomic<Picture*> pictures{};
    std::atomic<unsigned> written{}, read{};
};

// Increment at both edges so a write entirely between two submissions is
// visible as well as a write spanning either or both submissions.
class CaptureWriterActivity {
public:
    void transition() { epoch.fetch_add(1, std::memory_order_acq_rel); }
    bool sinceLastSubmission() {
        const auto current = epoch.load(std::memory_order_acquire);
        const bool overlap = current != previous || (current & 1);
        previous = current;
        return overlap;
    }

private:
    std::atomic<unsigned> epoch{};
    unsigned previous{}; // render owner only
};
}
