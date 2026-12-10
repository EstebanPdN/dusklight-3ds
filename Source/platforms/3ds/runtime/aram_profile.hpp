#pragma once

#include <cstdint>

namespace dusk::native::aram {
struct PageStats {
    std::uint32_t zeroBytes{}, lastNonzeroPageEnd{}, committedBytes{};
};

// Inspect whole logical pages in the range. An uncommitted page reads as zero.
PageStats pageStats(std::uint32_t offset, std::uint32_t length);
}
