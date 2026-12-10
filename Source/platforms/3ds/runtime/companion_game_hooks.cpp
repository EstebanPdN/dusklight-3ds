#include "companion_game_hooks.hpp"
#include "thread_backend.hpp"

namespace dusk::companion {

void gearReloadWait() { dusk::native::platformThreadSleep(1000000); }

}  // namespace dusk::companion
