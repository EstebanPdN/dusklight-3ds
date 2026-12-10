#pragma once

#include <atomic>
#include <cstdint>

namespace dusk::native::aram_scratch {
// The game thread selects the path between pictures. A loader can finish the
// transfer it already selected while the next picture changes the switch.
inline std::atomic_bool enabled{};
inline std::atomic<std::uint32_t> stackTransfers{}, reusedDecodes{}, directTransfers{};
// Producers enqueue under JKRAramPiece's mutex. The ARAM thread decrements
// only after the 3DS CPU copy returns. Zero under that mutex means a direct
// transfer cannot overtake an older asynchronous request.
inline std::atomic<std::uint32_t> pendingTransfers{};
enum class Release : unsigned { other, synchronousCommand, decoder };
inline thread_local Release release{};
}
