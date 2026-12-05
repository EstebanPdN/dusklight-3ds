#pragma once
#include <cstdint>
struct OSThread;
struct OSThreadQueue;
namespace dusk::native {
// Boot-time placement for the DVD, JKR and audio-load workers. Falls back
// to their existing placements if the system core refuses a thread.
void configureLoaderCore();
void restoreLoaderCore();
bool createLoaderThread(const char* role, OSThread* record, void* (*entry)(void*), void* argument,
                        void* stackTop, std::uint32_t size, int priority, std::uint16_t attr, int fallback);
// Original JKR owns its OSThread storage; release the actual finished native
// handle/stack/TLS before freeing that record. Live workers must be cancelled
// and joined first. The implementation belongs to the native platform.
void releaseTerminatedThread(OSThread* thread);
// Atomically test the original pause flag while linking the real wait queue.
// A clear flag returns immediately; a set flag waits for wakeup/cancellation.
void sleepThreadWhile(OSThreadQueue* queue, const bool* paused);
}
