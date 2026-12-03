#pragma once
namespace dusk::native {
// Watchdog on another core for a game thread that stops advancing
// (freeze_guard_ctru.cpp). Start before the frame loop, stop after it.
void freezeGuardStart();
void freezeGuardStop();
// The frame loop's stage, read with the process and section crumbs.
enum class FreezeLoopStage : unsigned { outside, loopStart, input, execute, afterExecute };
void freezeGuardStage(FreezeLoopStage stage);
}
