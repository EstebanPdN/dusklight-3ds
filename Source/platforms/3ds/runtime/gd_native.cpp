#include <dolphin/gd/GDBase.h>
#include <dolphin/os.h>
#include <cstdint>
#include <limits>

// GD creates CPU-resident command lists. Each native thread owns its current
// builder and callback; no GameCube interrupt/FIFO semantics are simulated here.
extern "C" { thread_local GDLObj* __GDCurrentDL = nullptr; }
// Written once by the game thread when logic.txt is read (d_native_logic.h:
// gdwrite), before the drawing side starts; read by both after that.
extern "C" { unsigned char dusk_native_gd_bytewise = 0; }
extern "C" { unsigned char dusk_native_tls_cache = 0; }
namespace {
thread_local GDOverflowCb overflowCallback = nullptr;
[[noreturn]] void fail(const char* message) { OSPanic(__FILE__, __LINE__, "%s", message); }
u32 available(const GDLObj* dl) {
    if (!dl) fail("GD has no current display list");
    const auto start = reinterpret_cast<std::uintptr_t>(dl->start);
    const auto top = reinterpret_cast<std::uintptr_t>(dl->top);
    const auto ptr = reinterpret_cast<std::uintptr_t>(dl->ptr);
    if (!start || start % 32 || dl->length % 32 ||
        dl->length > std::numeric_limits<std::uintptr_t>::max() - start ||
        top != start + dl->length || ptr < start || ptr > top)
        fail("GD display-list bounds are invalid");
    return static_cast<u32>(top - ptr);
}
[[gnu::noinline]] GDLObj* check(GDLObj* const& current, u32 size) {
    if (size <= available(current)) return current;
    GDOverflowed();
    // The callback may replace the current list, including during a write.
    if (size > available(current)) fail("GD overflow callback did not provide enough storage");
    return current;
}
[[gnu::noinline]] void writeBytewise(const u8* data, u32 count) {
    for (u32 i = 0; i < count; ++i) __GDWrite(data[i]);
}
}
extern "C" {
void GDInitGDLObj(GDLObj* dl, void* start, u32 length) {
    const auto address = reinterpret_cast<std::uintptr_t>(start);
    if (!dl || !address || address % 32 || length % 32 ||
        length > std::numeric_limits<std::uintptr_t>::max() - address)
        fail("GDInitGDLObj requires aligned, bounded storage");
    dl->start = static_cast<u8*>(start);
    dl->length = length;
    dl->ptr = dl->start;
    dl->top = dl->start + length;
}
void GDSetCurrent(GDLObj* dl) {
    if (dl) (void)available(dl);
    __GDCurrentDL = dl;
}
void GDOverflowed() {
    const auto callback = overflowCallback;
    if (!callback) fail("GD display list overflowed");
    callback();
}
void GDNativeCheck(u32 size) {
    check(__GDCurrentDL, size);
}
void GDNativeWriteSlow(GDLObj** current, const u8* data, u32 count) {
    if (!dusk_native_tls_cache || dusk_native_gd_bytewise) {
        writeBytewise(data, count);
        return;
    }
    for (u32 i = 0; i < count; ++i) {
        auto* dl = *current;
        if (!dl || dl->ptr >= dl->top) dl = check(*current, 1);
        *dl->ptr++ = data[i];
    }
}
int GDNativeTryWrite(const u8* data, u32 count) {
    auto* const dl = __GDCurrentDL;
    if (!dl || dl->ptr > dl->top || u32(dl->top - dl->ptr) < count) return 0;
    // The caller builds these fixed-size records on the stack.
    __builtin_memcpy(dl->ptr, data, count);
    dl->ptr += count;
    return 1;
}
void GDPadCurr32() {
    GDLObj*& current = __GDCurrentDL;
    const u32 padding = (32 - (GDNativeGetOffset(current) & 31)) & 31;
    auto* const dl = check(current, padding);
    __builtin_memset(dl->ptr, 0, padding);
    dl->ptr += padding;
}
void GDFlushCurrToMem() {
    (void)available(__GDCurrentDL);
    DCFlushRange(__GDCurrentDL->start, __GDCurrentDL->length);
}
void GDSetOverflowCallback(GDOverflowCb callback) { overflowCallback = callback; }
GDOverflowCb GDGetOverflowCallback() { return overflowCallback; }
u32 GDNativeGetOffset(const GDLObj* dl) {
    const u32 remaining = available(dl);
    return dl->length - remaining;
}
void GDNativeSetOffset(u32 offset) {
    auto* const dl = __GDCurrentDL;
    (void)available(dl);
    if (offset > dl->length) fail("GD patch offset exceeds display-list storage");
    dl->ptr = dl->start + offset;
}
}
