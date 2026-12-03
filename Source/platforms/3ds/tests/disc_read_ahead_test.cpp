// Host test of runtime/disc_read_ahead.hpp: every read through the windows
// hands out the source's bytes, fails exactly where a plain read of the same
// range fails, and never fills past the end of the file being read.
// With --trace <disc-trace.bin> it replays an emulator session's reads (the
// provider's disc-trace.txt switch) and counts the SD calls and bytes of the
// game's plain reads against the windows, per report interval.
#include "../runtime/disc_read_ahead.hpp"
#include <cassert>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using dusk::native::DiscReadAhead;

namespace {
struct Rng {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    std::uint64_t below(std::uint64_t n) { return n ? next() % n : 0; }
};

struct Source {
    std::vector<unsigned char> bytes;
    std::uint64_t badBegin = 0, badEnd = 0;   // a fill touching [badBegin, badEnd) fails
    std::uint64_t limit = 0;                  // the file end of the read in progress
    std::uint64_t calls = 0, fetched = 0;
    static bool fill(void* context, std::uint64_t offset, void* output, std::size_t size) {
        auto& s = *static_cast<Source*>(context);
        ++s.calls; s.fetched += size;
        assert(offset + size <= s.limit && "a fill crossed the end of the file being read");
        if (offset + size > s.bytes.size()) return false;
        if (offset < s.badEnd && offset + size > s.badBegin) return false;
        std::memcpy(output, s.bytes.data() + offset, size);
        return true;
    }
};

struct File { std::uint64_t start, bytes, next; };

std::size_t pickSize(Rng& rng, std::uint64_t left) {
    std::size_t n;
    switch (rng.below(8)) {
    case 0: n = 32; break;                                // archive and stream headers
    case 1: n = 1 + rng.below(1024); break;
    case 2: case 3: n = 8192; break;                      // the ARAM transfer buffer
    case 4: n = 16384 - 32 * rng.below(4); break;         // the Yaz0 source buffer
    case 5: n = 0x2760 * 2 + 32; break;                   // a stream block, two channels
    case 6: n = 1 + rng.below(300 * 1024); break;         // whole small files
    default: n = 1 + rng.below(1500 * 1024); break;       // whole archives
    }
    return n < left ? n : static_cast<std::size_t>(left);
}

void randomReads(unsigned windows, std::size_t window, std::size_t first, std::uint64_t seed, unsigned reads) {
    Rng rng{seed};
    Source source;
    source.bytes.resize(24u << 20);
    for (auto& b : source.bytes) b = static_cast<unsigned char>(rng.next());
    std::vector<File> files;
    for (std::uint64_t at = 0x440; at < source.bytes.size();) {
        std::uint64_t bytes = 1 + rng.below(rng.below(4) ? 96 * 1024 : 2 * 1024 * 1024);
        if (at + bytes > source.bytes.size()) bytes = source.bytes.size() - at;
        files.push_back({at, bytes, 0});
        at += bytes + 32 * rng.below(64);
    }
    std::vector<unsigned char> storage(std::size_t(windows) * window);
    DiscReadAhead ahead;
    assert(ahead.configure(storage.data(), storage.size(), windows, window, first));
    std::vector<unsigned char> output(2u << 20);
    unsigned failed = 0, rescued = 0;
    for (unsigned i = 0; i < reads; ++i) {
        // A few files at once, as the DVD, ARAM, audio and game threads read.
        auto& f = files[rng.below(rng.below(4) ? 6 : files.size())];
        std::uint64_t offset;
        const auto kind = rng.below(10);
        if (kind < 6 && f.next < f.bytes) offset = f.next;
        else if (kind < 7) offset = 0;
        else offset = rng.below(f.bytes);
        const auto size = pickSize(rng, f.bytes - offset);
        source.limit = f.start + f.bytes;
        // Sometimes a stretch of the card fails: the windows must fail the same reads.
        if (rng.below(50) == 0) {
            source.badBegin = f.start + rng.below(f.bytes);
            source.badEnd = source.badBegin + 1 + rng.below(64 * 1024);
        } else source.badBegin = source.badEnd = 0;
        const bool expected = !(f.start + offset < source.badEnd && f.start + offset + size > source.badBegin);
        std::memset(output.data(), 0xa5, size);
        const bool got = ahead.read(f.start + offset, output.data(), size, source.limit, Source::fill, &source);
        // A read that the windows already hold succeeds even while that stretch
        // of the card fails (the same bytes, read earlier); a read a plain read
        // completes must never fail.
        assert((got || !expected) && "the windows failed a read that a plain read completes");
        if (!got) ++failed; else if (!expected) ++rescued;
        if (got) {
            assert(!std::memcmp(output.data(), source.bytes.data() + f.start + offset, size) && "different bytes");
            f.next = offset + size;
        }
    }
    const auto& st = ahead.stats();
    assert(st.reads.get() == reads);
    assert(failed > 0 && "the failing stretches were never hit");
    std::printf("PASS random reads: %u windows x %zu KiB (first %zu KiB), %u reads, %" PRIu64 " source calls, %u served from memory, "
                "%u failed as a plain read, %u served from a window over a failing stretch\n",
                windows, window / 1024, first / 1024, reads, source.calls, st.fromMemory.get(), failed, rescued);
}

void sequentialStream() {
    // A 1 MiB archive read in 8 KiB steps: 128 plain calls, a handful here.
    Source source;
    source.bytes.resize(4u << 20);
    for (std::size_t i = 0; i < source.bytes.size(); ++i) source.bytes[i] = static_cast<unsigned char>(i * 7 + (i >> 9));
    std::vector<unsigned char> storage(4 * 128 * 1024);
    DiscReadAhead ahead;
    assert(ahead.configure(storage.data(), storage.size(), 4, 128 * 1024, 32 * 1024));
    const std::uint64_t start = 0x10000, bytes = 1u << 20;
    source.limit = start + bytes;
    unsigned char block[8192];
    for (std::uint64_t at = 0; at < bytes; at += sizeof(block)) {
        assert(ahead.read(start + at, block, sizeof(block), source.limit, Source::fill, &source));
        assert(!std::memcmp(block, source.bytes.data() + start + at, sizeof(block)));
    }
    assert(source.calls <= 11 && source.fetched == bytes);
    // A second stream in between keeps its own window: the first one is not refetched.
    const auto before = source.calls;
    source.limit = 0x300000 + 65536;
    assert(ahead.read(0x300000, block, 32, source.limit, Source::fill, &source));
    source.limit = start + bytes;
    assert(ahead.read(start + bytes - 8192, block, 8192, source.limit, Source::fill, &source));
    assert(source.calls == before + 1);
    // Off: every read is one plain call.
    DiscReadAhead off;
    Source plain = source; plain.calls = 0;
    assert(off.read(start, block, 32, plain.limit, Source::fill, &plain) && plain.calls == 1);
    std::printf("PASS sequential stream: 128 reads of 8 KiB in %" PRIu64 " source calls, no byte fetched twice\n", before);
}

void refusedConfigurations() {
    unsigned char storage[4096];
    DiscReadAhead ahead;
    assert(!ahead.configure(nullptr, 4096, 1, 4096, 4096));
    assert(!ahead.configure(storage, 4096, 2, 4096, 4096));
    assert(!ahead.configure(storage, 4096, 1, 4096, 8192));
    assert(!ahead.configure(storage, 4096, DiscReadAhead::maxWindows + 1, 1, 1));
    assert(!ahead.enabled());
    assert(ahead.configure(storage, 4096, 1, 4096, 1024) && ahead.enabled());
    std::puts("PASS configuration: refused shapes leave the windows off");
}

// --trace: the provider's records (disc-trace.bin), replayed.
struct Record {
    std::uint32_t milliseconds, interval, caller, thread, entry, fileStart, fileBytes, offset, bytes, checksum;
    std::uint16_t sourceCalls; std::uint8_t gameThread, flags;
};
static_assert(sizeof(Record) == 44);

// newlib's fread over libctru's SD file with its default 1 KiB buffer and a
// seek before every read: n - 1024 bytes straight into the caller, then a
// 1 KiB refill, per 256 KiB piece (Disc::readPhysical); one call up to 1 KiB.
std::uint64_t bufferedFsCalls(std::uint64_t bytes) {
    std::uint64_t calls = 0;
    for (std::uint64_t done = 0; done < bytes;) {
        const auto n = bytes - done < 262144 ? bytes - done : 262144;
        calls += n > 1024 ? 2 : 1;
        done += n;
    }
    return calls;
}
std::uint64_t unbufferedFsCalls(std::uint64_t bytes) { return (bytes + 262143) / 262144; }

int replay(const char* path, int argc, char** argv) {
    auto* in = std::fopen(path, "rb");
    if (!in) { std::fprintf(stderr, "cannot open %s\n", path); return 2; }
    char magic[8]; std::uint32_t size = 0;
    if (std::fread(magic, 1, 8, in) != 8 || std::memcmp(magic, "DLDTRC01", 8) || std::fread(&size, 4, 1, in) != 1 ||
        size != sizeof(Record)) { std::fprintf(stderr, "not a disc trace\n"); return 2; }
    std::vector<Record> records;
    Record r;
    while (std::fread(&r, sizeof(r), 1, in) == 1) records.push_back(r);
    std::fclose(in);
    struct Config { unsigned windows, windowKiB, firstKiB; };
    std::vector<Config> configs;
    unsigned gap = 0;
    for (int i = 0; i < argc; ++i) {
        Config c{};
        if (std::sscanf(argv[i], "%u,%u,%u", &c.windows, &c.windowKiB, &c.firstKiB) == 3) configs.push_back(c);
        else std::sscanf(argv[i], "gap=%u", &gap);
    }
    // gap=MS: group the reads into bursts parted by pauses longer than MS
    // (zone loads) instead of by report interval.
    if (gap) {
        std::uint32_t burst = 0;
        for (std::size_t i = 0; i < records.size(); ++i) {
            if (i && records[i].milliseconds - records[i - 1].milliseconds > gap) ++burst;
            records[i].interval = burst;
        }
    }
    if (configs.empty()) configs = {{4, 128, 32}, {4, 64, 16}, {4, 256, 32}, {2, 128, 32}, {8, 64, 16}, {4, 128, 128}};
    // Plain: one Disc call per read (as recorded by a session with the windows off).
    struct Totals { std::uint64_t reads = 0, bytes = 0, discCalls = 0, fsCalls = 0, fetched = 0; };
    std::map<std::uint32_t, Totals> plain;
    for (const auto& x : records) {
        auto& t = plain[x.interval];
        ++t.reads; t.bytes += x.bytes; ++t.discCalls; t.fsCalls += bufferedFsCalls(x.bytes); t.fetched += x.bytes;
    }
    std::printf("records %zu\nconfig interval reads KiB disc_calls fs_calls fetched_KiB\n", records.size());
    for (const auto& [scene, t] : plain)
        std::printf("plain %u %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n", scene, t.reads, t.bytes / 1024,
                    t.discCalls, t.fsCalls, t.fetched / 1024);
    for (const auto& c : configs) {
        std::vector<unsigned char> storage(std::size_t(c.windows) * c.windowKiB * 1024);
        DiscReadAhead ahead;
        if (!ahead.configure(storage.data(), storage.size(), c.windows, std::size_t(c.windowKiB) * 1024,
                             std::size_t(c.firstKiB) * 1024)) { std::fprintf(stderr, "refused %u,%u,%u\n", c.windows, c.windowKiB, c.firstKiB); continue; }
        struct Counting { std::map<std::uint32_t, Totals>* totals; std::uint32_t scene; } counting{nullptr, 0};
        std::map<std::uint32_t, Totals> on;
        counting.totals = &on;
        auto fill = [](void* context, std::uint64_t, void*, std::size_t n) {
            auto& k = *static_cast<Counting*>(context);
            auto& t = (*k.totals)[k.scene];
            ++t.discCalls; t.fsCalls += unbufferedFsCalls(n); t.fetched += n;
            return true;
        };
        std::vector<unsigned char> scratch;
        for (const auto& x : records) {
            if (scratch.size() < x.bytes) scratch.resize(x.bytes);
            counting.scene = x.interval;
            auto& t = on[x.interval];
            ++t.reads; t.bytes += x.bytes;
            ahead.read(std::uint64_t(x.fileStart) + x.offset, scratch.data(), x.bytes,
                       std::uint64_t(x.fileStart) + x.fileBytes, fill, &counting);
        }
        for (const auto& [scene, t] : on)
            std::printf("%u,%u,%u %u %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n", c.windows, c.windowKiB,
                        c.firstKiB, scene, t.reads, t.bytes / 1024, t.discCalls, t.fsCalls, t.fetched / 1024);
    }
    return 0;
}
}

int main(int argc, char** argv) {
    if (argc >= 3 && !std::strcmp(argv[1], "--trace")) return replay(argv[2], argc - 3, argv + 3);
    refusedConfigurations();
    sequentialStream();
    randomReads(4, 128 * 1024, 32 * 1024, 0x9e3779b97f4a7c15ull, 60000);
    randomReads(1, 4096, 4096, 0x1234567ull, 40000);
    randomReads(2, 64 * 1024, 4096, 0xdeadbeefull, 40000);
    randomReads(8, 256 * 1024, 16 * 1024, 0xc0ffeeull, 40000);
    std::puts("PASS disc read-ahead");
    return 0;
}
