#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dusk::native {

// Set at start while the disc reads ahead (disc-readahead-off.txt clears it):
// the other read-only SD files (zelda.lod) are then read unbuffered too, one
// FS call per read instead of a direct call plus a 1 KiB stdio refill.
inline bool unbufferedSdReads{};

// Serves the game's small reads of a read-only source from a few windows that
// are filled by large reads. On the console an SD read is charged per call far
// more than per byte (Alpha 21: 44,315 reads of 11 KiB took 1,540 s; the fit
// over its 201 log windows gives about 19-27 ms per call and no measurable cost
// per KiB), and the game reads in 8 and 16 KiB steps (the ARAM transfer buffer
// and the Yaz0 source buffer, m_Do_machine.cpp), each step one SD call.
//
// Every byte handed out is a copy of the source's bytes at that offset: the
// source never changes while the windows live (forget() when it does). A fill
// never passes `limit`, the end of the file being read, so a window holds only
// bytes of that file. A fill that fails costs nothing but the attempt: the
// asked range is then read alone, so a read fails only where a plain read of
// the same range would. Not thread-safe: the owner serializes every call.
class DiscReadAhead {
public:
    using Fill = bool (*)(void* context, std::uint64_t offset, void* output, std::size_t size);
    static constexpr unsigned maxWindows = 8;
    // One writer (the reader that holds the owner's lock); the log reads the
    // counters from another thread and reports differences, so they wrap.
    struct Counter {
        std::atomic<std::uint32_t> value{};
        void add(std::uint64_t n) {
            value.store(value.load(std::memory_order_relaxed) + static_cast<std::uint32_t>(n), std::memory_order_relaxed);
        }
        std::uint32_t get() const { return value.load(std::memory_order_relaxed); }
    };
    struct Stats {
        Counter reads, readBytes;
        Counter fromMemory, partly;   // reads served whole / in part from a window filled earlier
        Counter fills, fillBytes;     // source calls that filled a window
        Counter direct, directBytes;  // source calls straight into the caller's memory
        Counter fallbacks;            // fills that failed, then the asked range read alone
    };

    // storage holds windows * windowBytes bytes and outlives every read. A
    // stream that keeps reading where its window ends gets twice the bytes at
    // each refill, from firstBytes up to windowBytes: a reader that jumps about
    // pays at most firstBytes it did not ask for, a sequential one few calls.
    bool configure(unsigned char* storage, std::size_t storageBytes, unsigned windows,
                   std::size_t window, std::size_t first) {
        count = 0;
        if (!storage || !windows || windows > maxWindows || !window || !first || first > window ||
            storageBytes / window < windows) return false;
        for (unsigned i = 0; i < windows; ++i) windowList[i] = Window{storage + std::size_t(i) * window};
        count = windows; windowBytes = window; firstBytes = first;
        return true;
    }
    bool enabled() const { return count != 0; }
    unsigned windows() const { return count; }
    std::size_t windowSize() const { return windowBytes; }
    std::size_t firstSize() const { return firstBytes; }
    const Stats& stats() const { return counters; }
    void forget() { for (unsigned i = 0; i < count; ++i) windowList[i].used = 0; }

    // Copies [offset, offset + size) into output. limit is the end of the file
    // the range belongs to (offset + size <= limit).
    bool read(std::uint64_t offset, void* output, std::size_t size, std::uint64_t limit, Fill fill, void* context) {
        if (!size) return true;
        if (!output || !fill) return false;
        if (!count) return fill(context, offset, output, size);
        if (limit < offset + size) limit = offset + size;
        counters.reads.add(1); counters.readBytes.add(size);
        auto* dst = static_cast<unsigned char*>(output);
        std::uint64_t at = offset;
        std::size_t left = size;
        bool early = false;  // bytes from a window this read did not fill itself
        bool called = false; // this read made a source call
        while (left) {
            if (Window* w = holding(at)) {
                const auto inWindow = static_cast<std::size_t>(w->start + w->used - at);
                const auto n = inWindow < left ? inWindow : left;
                std::memcpy(dst, w->data + (at - w->start), n);
                w->age = ++clock;
                at += n; dst += n; left -= n;
                if (!called) early = true;
                continue;
            }
            if (left >= windowBytes || at + left == limit) {
                // A large read is one call whatever it is copied into, and a
                // read that ends at its file's end has nothing to read ahead:
                // a copy through a window would only add the memcpy.
                if (early) counters.partly.add(1);
                counters.direct.add(1); counters.directBytes.add(left);
                return fill(context, at, dst, left);
            }
            Window* w = following(at);
            std::size_t ahead = firstBytes;
            if (w) ahead = w->ramp * 2 < windowBytes ? w->ramp * 2 : windowBytes;
            else w = oldest();
            if (ahead < firstBytes) ahead = firstBytes;
            if (ahead < left) ahead = left;
            if (ahead > windowBytes) ahead = windowBytes;
            if (ahead > limit - at) ahead = static_cast<std::size_t>(limit - at);
            w->used = 0;
            called = true;
            if (!fill(context, at, w->data, ahead)) {
                counters.fallbacks.add(1);
                if (early) counters.partly.add(1);
                return fill(context, at, dst, left);
            }
            counters.fills.add(1); counters.fillBytes.add(ahead);
            w->start = at; w->used = ahead; w->ramp = ahead;
        }
        if (!called) counters.fromMemory.add(1);
        else if (early) counters.partly.add(1);
        return true;
    }

private:
    struct Window {
        unsigned char* data{};
        std::uint64_t start{};
        std::size_t used{}, ramp{};
        std::uint32_t age{};
    };
    Window windowList[maxWindows]{};
    unsigned count{};
    std::size_t windowBytes{}, firstBytes{};
    std::uint32_t clock{};
    Stats counters{};

    Window* holding(std::uint64_t at) {
        for (unsigned i = 0; i < count; ++i) {
            auto& w = windowList[i];
            if (w.used && at >= w.start && at - w.start < w.used) return &w;
        }
        return nullptr;
    }
    // The window this read continues: the same stream, so it keeps its window
    // and the other readers' windows survive.
    Window* following(std::uint64_t at) {
        for (unsigned i = 0; i < count; ++i)
            if (windowList[i].used && windowList[i].start + windowList[i].used == at) return &windowList[i];
        return nullptr;
    }
    Window* oldest() {
        Window* best = &windowList[0];
        for (unsigned i = 0; i < count; ++i) {
            if (!windowList[i].used) return &windowList[i];
            if (windowList[i].age < best->age) best = &windowList[i];
        }
        return best;
    }
};

}
