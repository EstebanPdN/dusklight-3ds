#include <JSystem/JAudio2/JASCriticalSection.h>
#include <cstdint>
namespace dusk::native {
std::uint64_t gxProfileTick();
}

namespace {
struct AudioLock {
    OSMutex mutex;
    AudioLock() { OSInitMutex(&mutex); }
};
OSMutex* audioMutex() {
    // Same process-wide recursive exclusion as the desktop JAS adapter.
    // The native OS mutex uses libctru primitives and retains thread ownership.
    static AudioLock lock;
    return &lock.mutex;
}
}
// Census (d_native_logic.h secAudioLock, package logic 2026-12-03): while the
// game thread runs mDoAud_Execute on a timed picture it sets the flag of its
// own thread, and a lock it could not take at once is timed here.
thread_local bool duskAudioLockTimed;
unsigned long long duskAudioLockWaitTicks;
unsigned duskAudioLockWaits;
JASCriticalSection::JASCriticalSection() {
    if (duskAudioLockTimed && !OSTryLockMutex(audioMutex())) {
        const unsigned long long start = dusk::native::gxProfileTick();
        OSLockMutex(audioMutex());
        duskAudioLockWaitTicks += dusk::native::gxProfileTick() - start;
        duskAudioLockWaits++;
        return;
    }
    if (!duskAudioLockTimed) OSLockMutex(audioMutex());
}
JASCriticalSection::~JASCriticalSection() { OSUnlockMutex(audioMutex()); }
