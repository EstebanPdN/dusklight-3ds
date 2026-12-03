#pragma once
// Decoded files of the player's animation archive (AlAnm.arc, mounted in the
// emulated ARAM), kept by file index (d_a_player.cpp daPy_anmHeap_c::loadData,
// logic.txt anmcache).
//
// Link and Midna load an animation file into a fixed buffer each time they
// change an animation. All 1,038 files of the archive are Yaz0-compressed;
// a read is the ARAM chunk reads (1 KiB each, a message round trip to the
// ARAM thread with two allocations and frees from the system heap) and the
// decode. Every one of those frees, met while the second-core worker still
// draws the last picture, hands the worker's remaining shapes to the game
// thread (syncGxOverlap(1)): Alpha 25 measured about 6.4 ms per load in the
// emulator for files of 3.8 KiB on average (story 081: 5.1 ms per picture).
//
// What a read writes depends only on the archive's file and the buffer's
// size: the decoder writes the file's first bytes, in order, into the start
// of the buffer and stops at the buffer's size (rounded down to 32), and the
// read returns that count. The archive never changes once mounted. So a
// later read of the same file into a buffer of the same size gets the same
// bytes copied from here, and the rest of the buffer stays as it was either
// way.
//
// The arena is one block taken once (its tables included: the cache costs
// no static memory beyond a few pointers); records follow each other in it as a
// ring (the oldest goes first when a new one needs its place), so nothing
// is freed to a game heap while the game runs. A file asked for while its
// record is among the oldest quarter moves to the newest place, so the
// files a fight keeps asking for stay while one-off loads pass through.
#include <cstdint>
#include <cstring>

namespace dusk::native {

class AnmFileCache {
public:
    static constexpr unsigned maxFiles = 2048;   // AlAnm.arc has 1,059 entries
    static constexpr unsigned maxRecords = 1024;
    static constexpr std::uint32_t align = 32;

    struct Counters {
        std::uint32_t hits, misses, kept, evicted, refused, moved;
    };

    // Bytes of the arena the two tables take before the records.
    static constexpr std::uint32_t tableBytes() {
        return (std::uint32_t(sizeof(Entry) * maxFiles + sizeof(Record) * maxRecords) + align - 1) & ~(align - 1);
    }
    // `arena` 32-byte aligned; false when it is too small for the tables and
    // eight records of the largest size it keeps.
    bool attach(std::uint8_t* arena, std::uint32_t bytes) {
        if (arena == nullptr || bytes < tableBytes() + 64 * 1024) {
            return false;
        }
        entries_ = reinterpret_cast<Entry*>(arena);
        records_ = reinterpret_cast<Record*>(arena + sizeof(Entry) * maxFiles);
        arena_ = arena + tableBytes();
        bytes_ = (bytes - tableBytes()) & ~(align - 1);
        clear();
        return true;
    }
    bool attached() const { return arena_ != nullptr; }
    std::uint32_t capacity() const { return bytes_; }
    std::uint32_t usedBytes() const { return used_; }
    unsigned records() const { return count_; }
    Counters& counters() { return counters_; }

    void clear() {
        if (entries_ != nullptr) {
            for (unsigned i = 0; i < maxFiles; i++) entries_[i] = Entry{};
        }
        front_ = count_ = 0;
        tail_ = used_ = 0;
    }

    // The bytes a read of file `index` into a buffer of `bufferSize` bytes
    // wrote, if they are kept; `size` gets their count.
    const std::uint8_t* find(unsigned index, std::uint32_t bufferSize, std::uint32_t* size) {
        if (index < maxFiles && arena_ != nullptr) {
            Entry& e = entries_[index];
            if (e.valid && e.bufferSize == bufferSize) {
                counters_.hits++;
                *size = e.size;
                if (count_ > 4 && e.serial - records_[front_].serial < count_ / 4) {
                    refresh(index);
                }
                return arena_ + entries_[index].offset;
            }
        }
        counters_.misses++;
        return nullptr;
    }

    // Keep what such a read wrote. False: not kept (no arena, an index out of
    // range, or a file larger than an eighth of the arena).
    bool keep(unsigned index, std::uint32_t bufferSize, const void* bytes, std::uint32_t size) {
        const std::uint32_t stride = (size + align - 1) & ~(align - 1);
        if (arena_ == nullptr || index >= maxFiles || size == 0 || stride > bytes_ / 8) {
            counters_.refused++;
            return false;
        }
        Entry& old = entries_[index];
        old.valid = false;  // its record stays in the ring until its turn comes
        std::uint32_t at;
        if (!reserve(stride, &at)) {
            counters_.refused++;
            return false;
        }
        if (count_ == maxRecords) evictOldest();
        std::memcpy(arena_ + at, bytes, size);
        place(index, at, stride, size, bufferSize);
        counters_.kept++;
        return true;
    }

private:
    struct Entry {
        std::uint32_t offset, size, bufferSize, serial;
        bool valid;
    };
    struct Record {
        std::uint32_t offset, stride, serial;
        std::uint16_t index;
    };

    void place(unsigned index, std::uint32_t at, std::uint32_t stride, std::uint32_t size, std::uint32_t bufferSize) {
        records_[(front_ + count_) % maxRecords] = Record{at, stride, serial_, std::uint16_t(index)};
        count_++;
        tail_ = at + stride;
        used_ += stride;
        entries_[index] = Entry{at, size, bufferSize, serial_, true};
        serial_++;
    }

    // The record of a kept file moves to the newest place. reserve() only
    // changes the bookkeeping (it may evict this very record), so the bytes
    // are still where they were; memmove copes with the two spans meeting.
    void refresh(unsigned index) {
        const Entry e = entries_[index];
        const std::uint32_t stride = (e.size + align - 1) & ~(align - 1);
        entries_[index].valid = false;
        std::uint32_t at;
        if (!reserve(stride, &at)) return;
        if (count_ == maxRecords) evictOldest();
        std::memmove(arena_ + at, arena_ + e.offset, e.size);
        place(index, at, stride, e.size, e.bufferSize);
        counters_.moved++;
    }

    // A free span of `stride` bytes after the newest record (or at the
    // arena's start when the end is too short), evicting the oldest records
    // until it is free.
    bool reserve(std::uint32_t stride, std::uint32_t* at) {
        if (stride > bytes_) return false;
        for (;;) {
            if (count_ == 0) {
                front_ = 0;
                tail_ = 0;
                *at = 0;
                return true;
            }
            const std::uint32_t oldest = records_[front_].offset;
            if (tail_ > oldest) {
                // Records occupy [oldest, tail): free after them and before them.
                if (bytes_ - tail_ >= stride) {
                    *at = tail_;
                    return true;
                }
                if (oldest >= stride) {
                    *at = 0;
                    return true;
                }
            } else if (oldest - tail_ >= stride) {
                // Wrapped: records at [oldest, end) and [0, tail).
                *at = tail_;
                return true;
            }
            evictOldest();
        }
    }

    void evictOldest() {
        const Record& r = records_[front_];
        Entry& e = entries_[r.index];
        if (e.valid && e.offset == r.offset) {
            e.valid = false;
        }
        used_ -= r.stride;
        front_ = (front_ + 1) % maxRecords;
        count_--;
        counters_.evicted++;
    }

    std::uint8_t* arena_ = nullptr;
    std::uint32_t bytes_ = 0, tail_ = 0, used_ = 0, serial_ = 0;
    unsigned front_ = 0, count_ = 0;
    Entry* entries_ = nullptr;
    Record* records_ = nullptr;
    Counters counters_{};
};

}  // namespace dusk::native
