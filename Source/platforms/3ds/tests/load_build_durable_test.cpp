// I-LOAD-11: runtime/durable_file_ctru.cpp against an in-memory FS service.
//
// Built with load_build_stubs/3ds.h, which declares the FS service and
// nothing of GSP or the GPU: the file compiling and linking here is the
// proof that it calls neither (Tools/3ds/test_load_build.py also lists the
// undefined symbols of its devkitARM object). Random operations from fixed
// seeds, with failures injected into every FS call, check:
//   - every FSFILE_Write carries FS_WRITE_FLUSH, at consecutive offsets;
//   - a slot write is exactly one FS call (that write, the slot's size at 0);
//   - a log append is one write per 256 KiB piece and nothing else;
//   - replace and append are open, size, the writes, close: the handle is
//     closed on every path, failures included;
//   - what is on the "card" is what a reference model says;
//   - no state is shared: four threads at once on their own files (the
//     runner builds this file with ThreadSanitizer too).
#include "../runtime/durable_file.hpp"
#include <3ds.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
struct Call { const char* what; Handle handle; u64 offset; u32 size; u32 flags; };
struct Fs {
    std::mutex lock;
    std::map<std::string, std::vector<u8>> files;
    std::map<Handle, std::string> open;
    Handle next = 1;
} fs;
// Per thread: the calls made, and the failure injection (call number that fails, a short write).
thread_local std::vector<Call> calls;
thread_local int failAt = -1;
thread_local bool failShort = false;
bool injected() {
    const int n = int(calls.size()) - 1;
    return n == failAt;
}
}

FS_Path fsMakePath(FS_PathType type, const void* path) {
    return {type, u32(path ? std::strlen(static_cast<const char*>(path)) + 1 : 0), path};
}
Result FSUSER_OpenFileDirectly(Handle* out, FS_ArchiveID archive, FS_Path, FS_Path path, u32 flags, u32) {
    calls.push_back({"open", 0, 0, 0, flags});
    if (injected() || archive != ARCHIVE_SDMC || path.type != PATH_ASCII) return -1;
    std::lock_guard guard(fs.lock);
    const std::string name(static_cast<const char*>(path.data));
    auto it = fs.files.find(name);
    if (it == fs.files.end()) {
        if (!(flags & FS_OPEN_CREATE)) return -2;
        fs.files[name] = {};
    }
    *out = fs.next++;
    fs.open[*out] = name;
    calls.back().handle = *out;
    return 0;
}
Result FSFILE_Read(Handle handle, u32* got, u64 offset, void* buffer, u32 size) {
    calls.push_back({"read", handle, offset, size, 0});
    if (injected()) return -1;
    std::lock_guard guard(fs.lock);
    const auto& data = fs.files.at(fs.open.at(handle));
    const u64 n = offset >= data.size() ? 0 : std::min<u64>(size, data.size() - offset);
    if (n) std::memcpy(buffer, data.data() + offset, n);
    *got = u32(n);
    return 0;
}
Result FSFILE_Write(Handle handle, u32* written, u64 offset, const void* buffer, u32 size, u32 flags) {
    calls.push_back({"write", handle, offset, size, flags});
    const bool fail = injected();
    if (fail && !failShort) return -1;
    std::lock_guard guard(fs.lock);
    auto& data = fs.files.at(fs.open.at(handle));
    const u32 n = fail ? size / 2 : size;
    if (data.size() < offset + n) data.resize(offset + n);
    std::memcpy(data.data() + offset, buffer, n);
    *written = n;
    return 0;
}
Result FSFILE_GetSize(Handle handle, u64* size) {
    calls.push_back({"getsize", handle, 0, 0, 0});
    if (injected()) return -1;
    std::lock_guard guard(fs.lock);
    *size = fs.files.at(fs.open.at(handle)).size();
    return 0;
}
Result FSFILE_SetSize(Handle handle, u64 size) {
    calls.push_back({"setsize", handle, size, 0, 0});
    if (injected()) return -1;
    std::lock_guard guard(fs.lock);
    fs.files.at(fs.open.at(handle)).resize(size);
    return 0;
}
Result FSFILE_Close(Handle handle) {
    calls.push_back({"close", handle, 0, 0, 0});
    std::lock_guard guard(fs.lock);
    fs.open.erase(handle);
    return 0;
}

namespace {
using namespace dusk::native;
std::atomic<int> failures{0};
std::atomic<unsigned long> cases{0}, writes{0};
std::mutex printLock;
struct Rng {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return unsigned(next() % n); }
};
void fail(std::uint64_t seed, unsigned step, const char* what, const std::string& detail) {
    std::lock_guard guard(printLock);
    if (failures++ < 20) std::printf("COUNTEREXAMPLE durable %s: %s seed=%llu step=%u\n", what, detail.c_str(),
                                     static_cast<unsigned long long>(seed), step);
}
std::vector<u8> bytesOf(Rng& rng, std::size_t n) {
    std::vector<u8> v(n);
    for (auto& b : v) b = u8('a' + rng.below(26));
    return v;
}
std::vector<u8> fileOf(const std::string& path) {
    std::lock_guard guard(fs.lock);
    auto it = fs.files.find(path);
    return it == fs.files.end() ? std::vector<u8>{} : it->second;
}
bool fileExists(const std::string& path) {
    std::lock_guard guard(fs.lock);
    return fs.files.count(path) != 0;
}
std::size_t openHandles(const std::string& path) {
    std::lock_guard guard(fs.lock);
    return std::size_t(std::count_if(fs.open.begin(), fs.open.end(), [&](auto& e) { return e.second == path; }));
}
constexpr std::size_t piece = 256 * 1024;
std::size_t pieces(std::size_t n) { return (n + piece - 1) / piece; }
std::size_t sizeOf(Rng& rng) {
    switch (rng.below(8)) {
    case 0: return 0;
    case 1: return piece * (1 + rng.below(2)) + rng.below(3) - 1; // around a piece boundary
    case 2: return 2000 + rng.below(4000);
    default: return rng.below(300);
    }
}
// Checks the writes made by one call: every one flushed, offsets consecutive from `at`.
bool writesFlushed(std::uint64_t seed, unsigned step, u64 at) {
    bool ok = true;
    for (const auto& c : calls) {
        if (std::strcmp(c.what, "write")) continue;
        ++writes;
        if (c.flags != FS_WRITE_FLUSH) { fail(seed, step, "write flags", "flags=" + std::to_string(c.flags)); ok = false; }
        if (c.offset != at) { fail(seed, step, "write offset", std::to_string(c.offset) + " != " + std::to_string(at)); ok = false; }
        if (c.size > piece) { fail(seed, step, "write size", std::to_string(c.size)); ok = false; }
        at += c.size;
    }
    return ok;
}
unsigned count(const char* what) {
    return unsigned(std::count_if(calls.begin(), calls.end(), [&](const Call& c) { return !std::strcmp(c.what, what); }));
}

void run(std::uint64_t seed, unsigned steps, unsigned thread) {
    Rng rng{seed * 0x9e3779b97f4a7c15ull + 1};
    const std::string base = "/3ds/DuskLight/t" + std::to_string(thread) + "-";
    // Reference model of this thread's files (what the card should hold).
    std::map<std::string, std::vector<u8>> model;
    DurableLog log{};
    std::string logPath = base + "log.txt";
    DurableSlot slot{};
    std::string slotPath;
    for (unsigned step = 0; step < steps; ++step) {
        ++cases;
        calls.clear();
        // One in four operations has one FS call fail (a short write or an error).
        failAt = rng.below(4) == 0 ? int(rng.below(6)) : -1;
        failShort = rng.below(2) == 0;
        const std::string path = base + std::to_string(rng.below(3)) + ".txt";
        switch (rng.below(7)) {
        case 0: case 1: { // replace / append
            const bool replace = rng.below(2) == 0;
            const auto data = bytesOf(rng, sizeOf(rng));
            const bool existed = fileExists(path);
            const auto before = fileOf(path);
            const bool ok = replace ? durableReplace(path.c_str(), data.data(), data.size())
                                    : durableAppend(path.c_str(), data.data(), data.size());
            const bool injectedFailure = failAt >= 0 && failAt < int(calls.size()) && std::strcmp(calls[failAt].what, "close");
            if (ok == injectedFailure) fail(seed, step, replace ? "replace result" : "append result",
                                            std::string(ok ? "true" : "false") + " with a failed call " + std::to_string(failAt));
            if (count("open") != 1 || (count("write") != pieces(data.size()) && ok))
                fail(seed, step, "call count", std::to_string(count("open")) + " opens " + std::to_string(count("write")) + " writes for " +
                                                 std::to_string(data.size()) + " bytes");
            if (openHandles(path)) fail(seed, step, "handle left open", path);
            if (calls.size() > 1 && std::strcmp(calls.back().what, "close")) fail(seed, step, "last call", calls.back().what);
            writesFlushed(seed, step, replace ? 0 : before.size());
            if (ok) {
                auto expect = replace ? std::vector<u8>{} : before;
                expect.insert(expect.end(), data.begin(), data.end());
                if (fileOf(path) != expect) fail(seed, step, "content", path);
            } else if (!existed && calls.size() == 1 && fileExists(path)) {
                fail(seed, step, "refused open created the file", path);
            }
            break;
        }
        case 2: { // read text
            char out[96];
            const std::size_t capacity = 1 + rng.below(sizeof(out) - 1);
            const bool exists = fileExists(path);
            const auto data = fileOf(path);
            const bool ok = durableReadText(path.c_str(), out, capacity);
            if (std::strlen(out) >= capacity) fail(seed, step, "read text bound", std::to_string(capacity));
            if (count("write")) fail(seed, step, "read text wrote", path);
            if (openHandles(path)) fail(seed, step, "handle left open", path);
            if (ok) {
                const std::size_t n = std::min(data.size(), capacity - 1);
                if (std::memcmp(out, data.data(), n) || out[n]) fail(seed, step, "read text content", path);
            } else if (out[0]) fail(seed, step, "read text failure leaves text", path);
            if (!exists && ok) fail(seed, step, "read text of a missing file", path);
            break;
        }
        case 3: { // log open
            calls.clear();
            failAt = -1;
            if (durableLogOpen(log, logPath.c_str())) model[logPath] = {};
            else fail(seed, step, "log open", logPath);
            break;
        }
        case 4: { // log append
            if (!log.open) break;
            const auto data = bytesOf(rng, sizeOf(rng));
            const u64 offset = log.offset;
            const bool ok = durableLogAppend(log, data.data(), data.size());
            if (count("open") || count("close") || count("getsize") || count("setsize"))
                fail(seed, step, "log append made a call that is no write", std::to_string(calls.size()) + " calls");
            if (ok && count("write") != pieces(data.size())) fail(seed, step, "log append writes", std::to_string(count("write")));
            writesFlushed(seed, step, offset);
            // The card: what it held, the data written over it from `offset`
            // (after a failed append the next one rewrites from the same offset).
            auto& m = model[logPath];
            if (ok) {
                if (log.offset != offset + data.size()) fail(seed, step, "log offset", std::to_string(log.offset));
                if (m.size() < offset + data.size()) m.resize(offset + data.size());
                std::copy(data.begin(), data.end(), m.begin() + std::ptrdiff_t(offset));
                if (fileOf(logPath) != m) fail(seed, step, "log content", logPath);
            } else {
                if (log.offset != offset) fail(seed, step, "log offset after a failure", std::to_string(log.offset));
                m = fileOf(logPath);
            }
            break;
        }
        case 5: { // slot open
            calls.clear();
            failAt = -1;
            const std::uint32_t bytes = rng.below(8) == 0 ? (rng.below(2) ? 0u : 1025u + rng.below(100)) : 1 + rng.below(1024);
            slotPath = base + "slot" + std::to_string(rng.below(2)) + ".txt";
            const bool ok = durableSlotOpen(slot, slotPath.c_str(), bytes);
            const bool valid = bytes && bytes <= 1024;
            if (ok != valid) fail(seed, step, "slot open", std::to_string(bytes) + " bytes");
            if (!valid && !calls.empty()) fail(seed, step, "slot open of a bad size made FS calls", std::to_string(bytes));
            if (ok && fileOf(slotPath).size() != bytes) fail(seed, step, "slot size", std::to_string(fileOf(slotPath).size()));
            if (ok) model[slotPath] = fileOf(slotPath);
            break;
        }
        case 6: { // slot write
            const auto text = bytesOf(rng, rng.below(4) == 0 ? 1000 + rng.below(200) : rng.below(300));
            const std::string string(text.begin(), text.end());
            const bool ok = durableSlotWrite(slot, string.c_str());
            if (!slot.open) {
                if (ok || !calls.empty()) fail(seed, step, "write of a closed slot", std::to_string(calls.size()) + " calls");
                break;
            }
            if (calls.size() != 1) fail(seed, step, "slot write is one FS call", std::to_string(calls.size()) + " calls");
            else if (std::strcmp(calls[0].what, "write") || calls[0].size != slot.bytes || calls[0].offset)
                fail(seed, step, "slot write call", std::string(calls[0].what) + " size " + std::to_string(calls[0].size));
            writesFlushed(seed, step, 0);
            const bool injectedFailure = failAt == 0;
            if (ok == injectedFailure) fail(seed, step, "slot write result", ok ? "true" : "false");
            if (ok) {
                std::vector<u8> expect(slot.bytes, '\n');
                std::memcpy(expect.data(), text.data(), std::min<std::size_t>(text.size(), slot.bytes - 1));
                if (fileOf(slotPath) != expect) fail(seed, step, "slot content", slotPath);
            }
            break;
        }
        }
    }
}
}

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::atoi(argv[1])) : 40;
    for (unsigned seed = 1; seed <= seeds; ++seed) {
        std::vector<std::thread> threads;
        for (unsigned t = 0; t < 4; ++t) threads.emplace_back(run, std::uint64_t(seed) * 16 + t, 120, seed * 16 + t);
        for (auto& t : threads) t.join();
    }
    std::printf("durable file: %s: %lu operations on 4 threads x %u seeds, %lu FS writes all with FS_WRITE_FLUSH, "
                "slot writes one FS call, no GSP or GPU declaration available, %d counterexamples\n",
                failures ? "FAIL" : "pass", cases.load(), seeds, writes.load(), failures.load());
    return failures ? 1 : 0;
}
