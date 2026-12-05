#pragma once
// The GPU guard's session record (gpu_canary_ctru.cpp; docs/INVARIANTS.md
// I-THR-20): one fixed-size SD slot that says how the last start ended. Two
// kinds of writer share it:
// - the SD writer thread writes the periodic "running" record
//   (writeRunning, kicked every 60 pictures by gpuCanaryFrameEnd);
// - a final record (finish): a fatal error or exception, a GPU hang, the
//   clean "ended" at shutdown, on whatever thread ends the session.
//
// Rank, which never goes down: running < final. The first final record
// claims the session; a later one (a hang record after a fatal error, the
// clean "ended" after either) is dropped, so it can never relabel the first.
//
// A final record waits for a running write in flight, but only for
// finalWaitTries x 1 ms: the writer may be the faulting thread, so an
// unbounded wait could hang the fatal path. When an SD write outlasts that
// wait (one FS call of 302 ms or more, P22 counterexample), the running record
// lands after the final one; the writer then sees the published final record
// after its own write and writes it again, so the final record is always the
// last one to land. Tested with this code by
// tests/pace_threads_property_test.cpp (Tools/3ds/test_pace_threads.py).
//
// Io: tryLock()/lock()/unlock() of the session lock, sleepMs() (1 ms), and
// write(text) (one durable slot write).
#include <atomic>
#include <cstddef>

namespace dusk::native::session_record {

constexpr unsigned finalWaitTries = 300;  // x 1 ms
constexpr std::size_t textBytes = 256;

template <class Io>
class Records {
public:
    constexpr Records() = default;
    explicit Records(const Io& io) : io_(io) {}

    // True once a final record has claimed the session.
    bool isFinal() const { return final_.load(std::memory_order_acquire); }

    // A final record. False (nothing written) when another final record
    // claimed the session first.
    bool finish(const char* record) {
        if (final_.exchange(true, std::memory_order_acq_rel)) {
            return false;
        }
        std::size_t n = 0;
        for (; record != nullptr && record[n] != 0 && n + 1 < textBytes; ++n) {
            text_[n] = record[n];
        }
        text_[n] = 0;
        // Published before the wait: a writer whose write is still in flight
        // when the wait gives up finds it after its write.
        ready_.store(true, std::memory_order_release);
        bool locked = false;
        for (unsigned k = 0; k < finalWaitTries && !(locked = io_.tryLock()); ++k) {
            io_.sleepMs();
        }
        io_.write(text_);
        if (locked) {
            io_.unlock();
        }
        return true;
    }

    // The SD writer thread: the pending "running" record, unless the session
    // is final; then the final record again if it was published during the
    // write (its own write may have landed first).
    void writeRunning(char* pending) {
        io_.lock();
        if (pending[0] != 0 && !isFinal()) {
            io_.write(pending);
            if (ready_.load(std::memory_order_acquire)) {
                io_.write(text_);
            }
        }
        pending[0] = 0;
        io_.unlock();
    }

private:
    Io io_{};
    std::atomic<bool> final_{false};
    std::atomic<bool> ready_{false};
    char text_[textBytes]{};
};

}  // namespace dusk::native::session_record
