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

// The 2026-12 console sweep's lowest sampled Zelda free was 10,620,332
// bytes. The full 2 MiB reduction lands in this heap, leaving about 8 MiB
// sampled free. The default split still leaves at least 16 MiB in System.
inline constexpr std::uint32_t gameArenaBytes = 38 * MiB;

// The libc heap: the game arena, the 16 MiB ARAM stand-in, and every native
// allocation (8.5 MB at zone 102; the break peaked 28.7 MB above the arena).
// libctru carves the main thread's stack (__stacksize__) from its start.
// Shrink the reservation with the arena to preserve headroom for native
// allocations outside it, including the fixed ARAM stand-in.
inline constexpr std::uint32_t libcHeapBytes = 74 * MiB;

// GPU-visible memory: textures, vertex pools, command lists, frame copies.
// The tightest budget: the sweep's info.txt recorded as little as 886,752
// bytes free, and world texture levels are refused under 1.5 MB free.
// 20 MiB until Alpha 26; the 2 MiB added are
// the 2 MiB by which the static geometry pool below grew.
inline constexpr std::uint32_t linearHeapBytes = 22 * MiB;

// Decoded vertices of unmodified models, bound by the GPU where they lie
// (linear memory). Full means: empty it and decode the scene again.
// 4 MiB until 2026-12-09: the console peak over 55 zone reports was 2.08 MB
// with no reset, so 3 MiB keeps 30 % free and gives 1 MiB back to linear.
inline constexpr std::uint32_t staticGeometryBytes = 3 * MiB;

inline constexpr std::uint32_t mainStackBytes = 256 * 1024;

static_assert(gameArenaBytes + 16 * MiB + mainStackBytes < libcHeapBytes);
}
