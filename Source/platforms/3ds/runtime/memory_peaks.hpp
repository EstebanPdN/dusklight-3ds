#pragma once

#include <cstdint>
#include <cstdio>

// How close each memory budget of the application region came to its end
// since the start: the lowest free figure of every allocator that has a fixed
// size. docs/3ds/MEMORY_BUDGET.md is written from these lines.
namespace dusk::native::memory_peaks {

// Lowest and highest value seen. One writer: the frame loop reads everything
// between two pictures.
struct Lowest {
    std::uint32_t lowest{UINT32_MAX};
    void note(std::uint32_t value) { if (value < lowest) lowest = value; }
    std::uint32_t value() const { return lowest; }
};
struct Highest {
    std::uint32_t highest{};
    void note(std::uint32_t value) { if (value > highest) highest = value; }
};

// The frame loop, between two pictures: every 30 pictures, or every picture
// with the SD switch memory-peaks.txt (an audit run: reading every free list
// takes time, so its pictures are not for timing).
//
// The game's heaps are read between pictures on purpose. An actor is built in
// a heap that first takes the whole largest free block and gives back what it
// did not use before the call returns: read at an allocation, every heap of
// the game would show nothing free. What that idiom does write is counted by
// the never-written figures instead.
void sample();
void setEveryPicture(bool on);
bool everyPicture();
// The "[memory peaks]" lines of a zone report and of a dump, followed by the
// "[memory census]" lines (writeCensus).
void write(std::FILE* file);
// Who holds the libc and linear memory now, and the ARAM stand-in's use by
// heap (memory_census_ctru.cpp; Tools/3ds/memory_census.py reads it).
void writeCensus(std::FILE* file);
// While set, write() leaves the census out: the benchmark capture's [state]
// goes into a fixed 32 KiB buffer and must not stall on the heap scan.
void skipCensus(bool on);
// Log the sampled low-water marks for every heap.
void log();
}
