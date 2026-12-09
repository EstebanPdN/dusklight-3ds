#pragma once
// The freeze guard's last resort (P65, 2026-12-04): the deadlines and texts
// shared by the console (freeze_guard_ctru.cpp) and the host model
// (tests/freeze_last_resort_property_test.cpp).
//
// A stalled forge.test run must always end in the receiver. The guard's
// report (freeze.txt, then ft_abort or aptExit) is the first attempt; it
// takes locks a deadlocked thread may hold (newlib's stdio, sfp and malloc
// locks, the log lock, libctru's APT lock and its event-thread join). The
// last resort is a pre-created thread armed with a deadline: when the report
// begins (25 s), when the exit begins (50 s), at the forge.test job's time
// limit (+30 s) or at once (a shutdown failure). When a deadline passes it
// leaves with kernel and service IPC calls only.
//
// Everything here is plain code: 32-bit __atomic builtins (ldrex/strex on the
// ARM11, no library call, no lock) and loops over bytes. It is called from
// threads that may be stuck elsewhere, so it must never call anything
// (Tools/3ds/check_freeze_last_resort.py refuses any call in this file).
#include <cstddef>
#include <cstdint>

namespace dusk::native::last_resort {
enum Cause : unsigned { causeReport, causeExit, causeJobTimeout, causeNow, causeCount };
inline constexpr std::size_t textBytes = 192;
// The forge.test result line: "<run> fail <detail>\n", detail at most 190
// bytes (as the port's own record()).
inline constexpr std::size_t detailBytes = 190;

struct Plan {
    // A cause is armed once: the first arm claims it, writes its text, then
    // publishes the deadline (release). The text never changes after that.
    std::uint32_t claimed[causeCount]{};
    // Milliseconds since the plan's start, plus 1; 0 = not armed.
    std::uint32_t due[causeCount]{};
    char text[causeCount][textBytes]{};
};

// Appends `text` at `at` (always terminated); returns the new length.
inline std::size_t put(char* out, std::size_t at, std::size_t capacity, const char* text) {
    if (!capacity) return 0;
    if (at >= capacity) at = capacity - 1;
    while (text && *text && at + 1 < capacity) out[at++] = *text++;
    out[at] = 0;
    return at;
}
inline std::size_t putUnsigned(char* out, std::size_t at, std::size_t capacity, std::uint32_t value) {
    char digits[12];
    std::size_t n = 0;
    do { digits[n++] = char('0' + value % 10); value /= 10; } while (value && n < sizeof(digits));
    char text[12];
    for (std::size_t i = 0; i < n; ++i) text[i] = digits[n - 1 - i];
    text[n] = 0;
    return put(out, at, capacity, text);
}

// Arms `cause` to expire `afterMs` after `nowMs`. Returns true when this call
// armed it (the caller then wakes the last-resort thread); false when it was
// armed before (its first deadline and text stay).
inline bool arm(Plan& plan, unsigned cause, std::uint32_t nowMs, std::uint32_t afterMs, const char* text) {
    if (cause >= causeCount) return false;
    std::uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&plan.claimed[cause], &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return false;
    put(plan.text[cause], 0, textBytes, text);
    std::uint32_t due = nowMs + afterMs + 1;
    if (!due) due = 1;
    __atomic_store_n(&plan.due[cause], due, __ATOMIC_RELEASE);
    return true;
}
// The earliest armed deadline (milliseconds + 1) and its cause; 0 when
// nothing is armed.
inline std::uint32_t earliest(const Plan& plan, unsigned& cause) {
    std::uint32_t best = 0;
    for (unsigned c = 0; c < causeCount; ++c) {
        const std::uint32_t due = __atomic_load_n(&plan.due[c], __ATOMIC_ACQUIRE);
        if (due && (!best || due < best)) { best = due; cause = c; }
    }
    return best;
}
inline bool expired(std::uint32_t due, std::uint32_t nowMs) { return due && nowMs + 1 >= due; }
// True when the mark (milliseconds + 1, 0 = none) is more than `limitMs` older than `nowMs`.
// Another core may write a mark newer than the reader's clock (the writer read its time later):
// that mark is fresh, never 4 billion ms old. The plain `now - (mark - 1) > limit` wrapped there
// and the core-1 sentinel reset the console within seconds of a healthy picture (L2, 2026-12-05).
inline bool staleFor(std::uint32_t mark, std::uint32_t nowMs, std::uint32_t limitMs) {
    return mark && nowMs + 1 >= mark && nowMs + 1 - mark > limitMs;
}
// True when the previous wake (milliseconds + 1, 0 = none yet) is more than `limitMs` before
// `nowMs`: the thread, and with it the whole process, was held (Luma's menu, a debugger).
inline bool heldAfter(std::uint32_t previousWake, std::uint32_t nowMs, std::uint32_t limitMs) {
    return staleFor(previousWake, nowMs, limitMs);
}
// Milliseconds left until `due` (0 when it passed).
inline std::uint32_t remaining(std::uint32_t due, std::uint32_t nowMs) { return expired(due, nowMs) ? 0 : due - 1 - nowMs; }
// "<run> fail <text>\n" into out (terminated); returns its length.
inline std::size_t resultLine(char* out, std::size_t capacity, const char* run, const char* text) {
    std::size_t at = put(out, 0, capacity, run);
    at = put(out, at, capacity, " fail ");
    std::size_t n = 0;
    while (text && text[n] && n < detailBytes && at + 2 < capacity) { out[at++] = text[n] == '\n' ? ' ' : text[n]; ++n; }
    if (at + 1 < capacity) out[at++] = '\n';
    out[at < capacity ? at : capacity - 1] = 0;
    return at;
}
}
