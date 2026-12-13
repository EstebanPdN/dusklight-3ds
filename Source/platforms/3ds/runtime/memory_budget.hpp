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

// Added to the original J2D heap (500 KiB): cycle 1/2 console reports used
// up to 408 KiB of it (zones 248 and 158), 18 % free; with 128 KiB more the
// same peak leaves 36 % free. The game arena grows by the same bytes, so the
// System/Zelda heap keeps its size (m_Do_machine.cpp). Branch ramcut,
// funded by the 1.84 MB the load image gave up (lazy capture storage).
inline constexpr std::uint32_t j2dExtraBytes = 128 * 1024;

// The 2026-12 console sweep's lowest sampled Zelda free was 10,620,332
// bytes. The full 2 MiB reduction lands in this heap, leaving about 8 MiB
// sampled free. The default split still leaves at least 16 MiB in System.
// Plus the J2D heap's extra bytes above.
inline constexpr std::uint32_t gameArenaBytes = 38 * MiB + j2dExtraBytes;

// The libc heap: the game arena, the 16 MiB ARAM stand-in, and every native
// allocation (8.5 MB at zone 102; the break peaked 28.7 MB above the arena).
// libctru carves the main thread's stack (__stacksize__) from its start.
// Shrink the reservation with the arena to preserve headroom for native
// allocations outside it, including the fixed ARAM stand-in.
// 74 MiB until branch ramcut: 1 MiB more pays the J2D bytes of the arena
// (128 KiB) and the capture storage now allocated at the first capture
// instead of in the load image (benchmark_capture.hpp, up to 1.8 MB, test
// sessions only); cycle 2 console reports had 0.9 MB never claimed at worst
// (zone 175).
// DUSK_PGO=generate (runtime/pgo.hpp, test builds only): the counting build's
// load image is about 8 MiB larger (counters, their tables, longer code); it
// takes 2 MiB here and 6 from the linear heap below, which the rooms of a
// counting run leave free (never claimed 4.5 MB, linear free 14 MB there).
// DUSK_PGO=use: the profile-guided image is about 1.3 MB longer (hot loops
// unrolled and peeled, hot calls inlined); 1 MiB of it comes from here.
#if defined(DUSK_PGO_GENERATE)
inline constexpr std::uint32_t libcHeapBytes = 73 * MiB;
#elif defined(DUSK_PGO_USE)
inline constexpr std::uint32_t libcHeapBytes = 74 * MiB;
#else
inline constexpr std::uint32_t libcHeapBytes = 75 * MiB;
#endif

// GPU-visible memory: textures, vertex pools, command lists, frame copies.
// The tightest budget: the sweep's info.txt recorded as little as 886,752
// bytes free, and world texture levels are refused under 1.5 MB free.
// 20 MiB until Alpha 26; the 2 MiB added are
// the 2 MiB by which the static geometry pool below grew.
// 22 MiB until branch ramcut: console peaks 16,899 KB (cycle 1, zone 321)
// and 16,303 KB (cycle 2, zone 143) left 25-28 % free; 24 MiB leaves 31-34 %.
// Paid by the load image's 1.84 MB (bytes freed, not moved).
#if defined(DUSK_PGO_GENERATE)
inline constexpr std::uint32_t linearHeapBytes = 18 * MiB;
#else
inline constexpr std::uint32_t linearHeapBytes = 24 * MiB;
#endif

// Decoded vertices of unmodified models, bound by the GPU where they lie
// (linear memory). Full means: empty it and decode the scene again.
// 4 MiB until 2026-12-09: the console peak over 55 zone reports was 2.08 MB
// with no reset, so 3 MiB keeps 30 % free and gives 1 MiB back to linear.
inline constexpr std::uint32_t staticGeometryBytes = 3 * MiB;

inline constexpr std::uint32_t mainStackBytes = 256 * 1024;

static_assert(gameArenaBytes + 16 * MiB + mainStackBytes < libcHeapBytes);
}
