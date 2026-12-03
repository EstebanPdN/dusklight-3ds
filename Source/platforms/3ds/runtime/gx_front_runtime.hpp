#pragma once
// The second painter in the running game (gx_front.hpp has the ring and the
// run protocol; this is its thread, its switch and its place in the
// painter).
#include "gx_front.hpp"
#include <cstddef>
#include <cstdint>

namespace dusk::native {
// SD switch gx-front.txt, read once at start (gx_front_ctru.cpp):
//   no file   as the improvement `paint2` is chosen (perf_features.hpp, where
//             Alpha 25 leaves it out: it does not pay; or features.txt): the
//             thread on core 3, unless this build learned to leave it off
//             (gx-front-learned.txt, as the worker's gx-worker-learned.txt);
//   `0`       off;
//   `w`       the front thread on core 3, `2` on core 2 beside the worker
//             (both choose `paint2` for the session);
//   `d`       no thread: the game thread writes each run and makes its calls
//             itself at the run's end (proves the records, no gain);
//   `v` after one of them: verify (gx_front_ctru.cpp: every front-end entry
//             the game thread makes during a run is counted, and a hash of
//             what the worker queue receives in each picture is logged).
// Starts the front after the worker (it needs the worker's queue in worker
// mode: a run hands the front end to a thread that queues shapes). `stream`
// is the game thread's command stream. False: not started (reason logged).
bool startGxFront(void* stream);
void stopGxFront();
// The front thread runs (a run hands the front end over to it), and the
// choice of this start for the log and the measurements.
bool gxFrontRunning();
const char* gxFrontMode();
// One log line every 300 pictures while the front is on, and at `always`.
void reportGxFront(bool always);
// The automatic test's zone report.
void describeGxFront(char* text,std::size_t size);
// Verify mode: the hash of the records the worker queue took in the picture
// just closed (gx_worker.hpp Queue::pushHash), for the same-frame A/B.
void gxFrontPictureEnd();
}
// J3DMatPacket::draw, before its first GX call: a run starts here when the
// switch, the front thread and the painter allow it (gx_command_draw.cpp).
extern "C" void duskFrontPacket(const void* packet);
// J3DDrawBuffer, before each packet of a list: an open run ends before a
// packet that is not a J3D material packet (its class's table differs).
extern "C" void duskFrontNextPacket(const void* packet);
// J3DDrawBuffer, around the walk of a draw list: runs start only inside it,
// and its end ends the open run.
extern "C" void duskFrontListBegin(void);
extern "C" void duskFrontListEnd(void);
