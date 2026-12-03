#pragma once
#include <cstdint>

namespace dusk::native::retainedDraw {
// Set at renderer initialization. Only the drawing side changes the counts.
inline bool verify{};
inline bool compiled=true; // retained-key-only.txt selects ordinary replanning for controlled comparisons
inline std::uint64_t baseHits{},baseBuilds{},translatedMisses{},translationSamples{};
inline std::uint64_t compared{},different{},issued{};
}
