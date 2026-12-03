#pragma once
#include "perf_features.hpp"

namespace dusk::native::kept {
// Set at boot before either painter starts. Each part can be disabled separately
// in kept.txt when timing it against the same frames.
inline bool floorEnabled = true, notesEnabled = true, verify = false;
void configureKeptWork();
}
