#pragma once

#include <cstdint>

// The fixed parts of the New 3DS application region (124 MB mode: 130,023,424
// bytes). The kernel hands all of them out before main: load image + libc
// heap + linear heap + header stack + one page. What one part gives up, the
// load image (code, .data, .bss) or another part can take; Tools/3ds/
// memory_budget.py computes the sum from the ELF and the packager refuses an
// image that leaves less than 256 KiB of the region free.
//
// Sized from the automatic test's 110-zone plan (docs/3ds/MEMORY_BUDGET.md
// holds the table; the "[memory peaks]" section of a zone report and of a dump
// gives the same figures for any run).
namespace dusk::native::budget {
inline constexpr std::uint32_t MiB = 1024 * 1024;

// The game's own heaps (JKernel: system/Zelda, archive, J2D, game). 48 MiB
// until Alpha 26, when 26.5 MiB of it had never been written after 102 zones:
// the Zelda heap kept 19.3 MB free of 27.1 MB at its fullest sample and held
// 17.9 MiB in one untouched run. The 8 MiB taken here all come out of the
// Zelda heap; m_Do_machine.cpp needs 16 MiB left in the system heap after it
// moves 8 MiB to the game heap, so 40 MiB is also the least this can be
// without changing that split.
inline constexpr std::uint32_t gameArenaBytes = 40 * MiB;

// The libc heap: the game arena, the 16 MiB ARAM stand-in, and every native
// allocation (8.5 MB at zone 102; the break peaked 28.7 MB above the arena).
// libctru carves the main thread's stack (__stacksize__) from its start.
inline constexpr std::uint32_t libcHeapBytes = 76 * MiB;

// GPU-visible memory: textures, vertex pools, command lists, frame copies.
// The tightest budget: 2.84 MB free at its lowest in the plan (read after
// every picture), and world texture levels are refused under 1.5 MB free, so
// nothing may be taken from it. 20 MiB until Alpha 26; the 2 MiB added are
// the 2 MiB by which the static geometry pool below grew.
inline constexpr std::uint32_t linearHeapBytes = 22 * MiB;

// Decoded vertices of unmodified models, bound by the GPU where they lie
// (linear memory). Full means: empty it and decode the scene again.
inline constexpr std::uint32_t staticGeometryBytes = 4 * MiB;

inline constexpr std::uint32_t mainStackBytes = 256 * 1024;

static_assert(gameArenaBytes + 16 * MiB + mainStackBytes < libcHeapBytes);
}
