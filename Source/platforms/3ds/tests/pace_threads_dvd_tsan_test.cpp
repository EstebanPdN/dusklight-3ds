// I-THR-17 (docs/INVARIANTS.md): the DVD command completion protocol under
// ThreadSanitizer. Built three times by Tools/3ds/test_pace_threads.py:
//   PT_VARIANT_SHIPPED            the macros and sync() copied verbatim from
//                                 m_Do_dvd_thread.cpp/.h (pace_threads_dvd.inc):
//                                 must run without a report;
//   PT_VARIANT_FENCE_PLAIN_STORE  the form up to 2026-12-03 (a release fence,
//                                 then a plain store of mIsDone): reported;
//   PT_VARIANT_READ_AFTER_PUBLISH the result read after completion was
//                                 published, as every execute() did up to
//                                 2026-12-03: reported (the game thread may
//                                 already have destroyed the command).
// The DVD thread executes commands that write a payload and their result; the
// game thread polls sync(), reads the payload and destroys the command at once,
// as the game's phase handlers do (destroy() after sync()).
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

typedef std::int32_t s32;
#include "pace_threads_dvd.inc"

#if defined(PT_VARIANT_FENCE_PLAIN_STORE)
#undef DUSK_DVD_COMPLETE
#undef DUSK_DVD_COMPLETE_RETURN
#define DUSK_DVD_COMPLETE() (__atomic_thread_fence(__ATOMIC_RELEASE), mIsDone = true)
#define DUSK_DVD_COMPLETE_RETURN(value) do { const s32 duskResult = (value); DUSK_DVD_COMPLETE(); return duskResult; } while (0)
#elif defined(PT_VARIANT_READ_AFTER_PUBLISH)
#undef DUSK_DVD_COMPLETE_RETURN
#define DUSK_DVD_COMPLETE_RETURN(value) do { DUSK_DVD_COMPLETE(); return (value); } while (0)
#endif

struct Command {
    bool mIsDone = false;
    int payload[16]{};
    void* mResult = nullptr;
    PT_DVD_SYNC
    s32 execute() {
        for (int i = 0; i < 16; ++i) payload[i] = i * 7;
        mResult = payload;
        DUSK_DVD_COMPLETE_RETURN(mResult != nullptr);
    }
};

int main(int argc, char** argv) {
    const unsigned count = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 2000;
    std::atomic<Command*> slot{nullptr};
    std::atomic<bool> stop{false};
    unsigned failed = 0;
    std::thread dvd([&] {
        while (!stop.load(std::memory_order_acquire)) {
            Command* c = slot.exchange(nullptr, std::memory_order_acq_rel);
            if (!c) { std::this_thread::yield(); continue; }
            if (c->execute() != 1) ++failed;  // cb(): the result after execute()
        }
    });
    unsigned long long sum = 0;
    for (unsigned n = 0; n < count; ++n) {
        auto* c = new Command;
        slot.store(c, std::memory_order_release);  // mDoDvdThd_param_c::addition (mutex in the game)
        while (!c->sync()) std::this_thread::yield();
        for (int i = 0; i < 16; ++i) sum += unsigned(c->payload[i]);
        delete c;  // destroy()
    }
    stop.store(true, std::memory_order_release);
    dvd.join();
    std::printf("I-THR-17 DVD completion: %u commands, payload sum %llu, failed results %u\n", count, sum, failed);
    return 0;
}
