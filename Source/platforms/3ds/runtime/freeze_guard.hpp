#pragma once
namespace dusk::native {
// Watchdog on another core for a game thread that stops advancing
// (freeze_guard_ctru.cpp). Start before the frame loop, stop after it.
void freezeGuardStart();
void freezeGuardStop();
// The frame loop's stage, read with the process and section crumbs.
// `exiting`: the shutdown after the frame loop (freezeGuardExitBegin).
enum class FreezeLoopStage : unsigned { outside, loopStart, input, execute, afterExecute, exiting };
void freezeGuardStage(FreezeLoopStage stage);
// The game's exit begins (game thread, first thing after the frame loop). In
// a forge.test run it arms the last resort: if the process has not ended
// 50 s later, it goes back to the receiver with kernel calls only (P65).
void freezeGuardExitBegin();
// forge.test runs only: appends "<ms since guard start> <step>" to /3ds/forge.test/out/exit-steps.txt
// through the FS service (flushed, no C library), so the last exit step reached survives a frozen
// console and a power cycle (L2, the 211 and 251 exit freezes). About 27 ms per call on the SD.
void freezeGuardExitStep(const char* step);
// A shutdown that cannot finish (containShutdownFailure): in a forge.test
// run the last resort leaves for the receiver now; returns (after at most
// 15 s) only when there is no last resort, so the caller ends as before.
void freezeGuardLeaveNow(const char* reason);
// forge.test heartbeat close order. A stuck game: arm the reboot at once. A healthy game: the
// frame loop ends (freezeGuardCloseRequested), the game shuts its hardware down, then main gives
// freezeGuardClosedReason to ft_abort; the reboot stays armed in case that shutdown stops. Never
// returns while the game is healthy.
void freezeGuardCloseOrder(const char* reason);
bool freezeGuardCloseRequested();
// The close order's reason once given, else null.
const char* freezeGuardClosedReason();
// Planted stall for the console check of P65 (SD switch stall-test.txt,
// docs/DIAGNOSTICS.md); off by default, one load and compare per call.
enum class FreezeStallSite : unsigned { none, game, loader, exit };
void freezeGuardStallPoint(FreezeStallSite site);
}
