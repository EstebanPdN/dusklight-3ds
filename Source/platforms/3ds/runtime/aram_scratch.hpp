#pragma once

#include <atomic>
#include <cstdint>

namespace dusk::native::aram_scratch {
// The game thread selects the path between pictures. A loader can finish the
// transfer it already selected while the next picture changes the switch.
inline std::atomic_bool enabled{};
inline std::atomic<std::uint32_t> stackTransfers{}, reusedDecodes{};
enum class Release : unsigned { other, synchronousCommand, decoder };
inline thread_local Release release{};
}
