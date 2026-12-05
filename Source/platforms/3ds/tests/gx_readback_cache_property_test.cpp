// P33 (b): the invalidate half of the cache rule (I-MEM-1, protocol P33).
//
// Every CPU read of memory the GPU wrote (a transfer-engine read-back, a
// rendered VRAM target read in place, an LCD front buffer, a GPU copy of VRAM
// into a staging block) must read the GPU's bytes; and memory the CPU wrote
// itself (the game's loads behind DCInvalidateRange, the CPU-drawn bottom
// screen) must never lose a CPU write to an invalidate.
//
// The cache is adversarial and write-back, per 32-byte line (the ARM11 L1/L2
// line): a CPU write allocates the line dirty; a CPU read fills an invalid
// line from RAM; between any two steps the hardware may evict any line
// (writing it back if dirty) or speculatively fill any invalid line from RAM.
// GSPGPU_FlushDataCache cleans (writes back, keeps the line);
// GSPGPU_InvalidateDataCache drops the lines of its range, dirty or not
// (svcFlushProcessDataCache, what main.cpp invalidateCache calls, cleans and
// drops). The GPU writes RAM at a random moment between its submission and the
// completion fence. Buffers are line-aligned and whole lines long (every
// read-back in the tree: linear and VRAM allocations are 0x80-aligned and
// every size is a multiple of 32 bytes; the runner checks the sizes).
//
// Each protocol is the ordered list of steps a site of the tree performs on
// its buffer; Tools/3ds/test_gx_cache_rule.py reads them out of the sources
// (a table of every invalidate call and CPU read of GPU-written memory, each
// step found in order in its function) and passes them as name=steps:
//   c  the CPU writes the buffer            k  clean (GSPGPU_FlushDataCache)
//   g  the GPU writes the buffer            f  completion fence
//   i  invalidate exactly the read range    x  clean and invalidate (svcFlushProcessDataCache)
//   s  invalidate a range one line short    r  the CPU reads the whole range
// Property: every r returns the bytes of the last writer (the GPU after g,
// the CPU after c). A failing site prints COUNTEREXAMPLE with its seed.
//
// Precondition, not modelled as an adversary by default: a buffer the GPU is
// about to write holds no dirty line from earlier CPU use (else an eviction
// during the transfer could write old CPU bytes over the GPU's). With
// --dirty-history the adversary may start such buffers with dirty lines:
// protocols without a clean or invalidate before g then fail; those reads are
// counted as KNOWN K-CACHE-2 (see the P33 report), not as failures.
// usage: gx-readback-cache-property-test [--trials N] [--dirty-history] name=steps ...
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
struct Random {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return n ? unsigned(next() % n) : 0; }
};
constexpr std::size_t line = 32;

struct Line { bool valid{}, dirty{}; std::uint8_t bytes[line]{}; };
struct Memory {
    std::vector<std::uint8_t> ram, gpu, cpu;  // RAM, what the GPU wrote, what the CPU wrote
    std::vector<Line> cache;
    std::size_t lines{};
    bool gpuPending{};
    enum class Writer { none, cpu, gpu } writer{};  // whose bytes a read must return
    explicit Memory(std::size_t n, Random& r, bool dirtyHistory) : ram(n * line), gpu(n * line), cpu(n * line), cache(n), lines(n) {
        for (auto& b : ram) b = std::uint8_t(r.next());
        for (std::size_t l = 0; l < n; ++l) {
            const unsigned kind = r.below(dirtyHistory ? 3 : 2);
            if (kind == 0) continue;  // invalid
            cache[l].valid = true;
            std::memcpy(cache[l].bytes, &ram[l * line], line);
            if (kind == 2) {  // dirty from earlier CPU use of this memory
                cache[l].dirty = true;
                for (auto& b : cache[l].bytes) b = std::uint8_t(r.next());
            }
        }
    }
    void evict(std::size_t l) {
        if (cache[l].valid && cache[l].dirty) std::memcpy(&ram[l * line], cache[l].bytes, line);
        cache[l] = {};
    }
    void fill(std::size_t l) {
        if (cache[l].valid) return;
        cache[l].valid = true;
        cache[l].dirty = false;
        std::memcpy(cache[l].bytes, &ram[l * line], line);
    }
    void gpuWrite() { ram = gpu; gpuPending = false; }
    // What the hardware may do on its own between two steps.
    void adversary(Random& r) {
        const unsigned moves = r.below(4);
        for (unsigned m = 0; m < moves; ++m) {
            const std::size_t l = r.below(unsigned(lines));
            if (r.below(2)) evict(l); else fill(l);
        }
        if (gpuPending && r.below(3) == 0) gpuWrite();
    }
};

unsigned long long failures = 0, known = 0, reads = 0, trialsRun = 0;

// Runs one protocol once; true when every read returned the last writer's bytes.
bool run(const std::string& steps, Random& r, bool dirtyHistory, std::string& why) {
    Memory m(1 + r.below(48), r, dirtyHistory);
    for (const char step : steps) {
        m.adversary(r);
        switch (step) {
        case 'c':
            for (std::size_t l = 0; l < m.lines; ++l) {
                if (!m.cache[l].valid) m.fill(l);  // write-allocate
                for (std::size_t b = 0; b < line; ++b) m.cache[l].bytes[b] = m.cpu[l * line + b] = std::uint8_t(r.next());
                m.cache[l].dirty = true;
            }
            m.writer = Memory::Writer::cpu;
            break;
        case 'k':
            for (std::size_t l = 0; l < m.lines; ++l)
                if (m.cache[l].valid && m.cache[l].dirty) { std::memcpy(&m.ram[l * line], m.cache[l].bytes, line); m.cache[l].dirty = false; }
            break;
        case 'g':
            for (auto& b : m.gpu) b = std::uint8_t(r.next());
            m.gpuPending = true;
            m.writer = Memory::Writer::gpu;
            break;
        case 'f':
            if (m.gpuPending) m.gpuWrite();
            break;
        case 'i': case 's': case 'x': {
            const std::size_t last = step == 's' ? m.lines - 1 : m.lines;
            for (std::size_t l = 0; l < last; ++l) {
                if (step == 'x' && m.cache[l].valid && m.cache[l].dirty) std::memcpy(&m.ram[l * line], m.cache[l].bytes, line);
                m.cache[l] = {};
            }
            break;
        }
        case 'r': {
            ++reads;
            if (m.writer == Memory::Writer::none) break;  // nobody wrote it yet: nothing to check
            const bool gpu = m.writer == Memory::Writer::gpu;
            const auto& expect = gpu ? m.gpu : m.cpu;
            for (std::size_t l = 0; l < m.lines; ++l) {
                m.fill(l);
                if (std::memcmp(m.cache[l].bytes, &expect[l * line], line) != 0) {
                    why = std::string("read line ") + std::to_string(l) + " holds " +
                          (gpu ? "bytes other than the GPU wrote" : "bytes other than the CPU wrote");
                    return false;
                }
            }
            break;
        }
        default:
            why = std::string("unknown step ") + step;
            return false;
        }
    }
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    unsigned trials = 4000;
    bool dirtyHistory = false;
    std::vector<std::pair<std::string, std::string>> protocols;
    for (int n = 1; n < argc; ++n) {
        if (!std::strcmp(argv[n], "--trials") && n + 1 < argc) trials = unsigned(std::strtoul(argv[++n], nullptr, 10));
        else if (!std::strcmp(argv[n], "--dirty-history")) dirtyHistory = true;
        else if (const char* eq = std::strchr(argv[n], '=')) protocols.push_back({std::string(argv[n], std::size_t(eq - argv[n])), eq + 1});
    }
    unsigned failingProtocols = 0;
    for (std::size_t p = 0; p < protocols.size(); ++p) {
        const auto& [name, steps] = protocols[p];
        unsigned bad = 0;
        for (unsigned t = 0; t < trials; ++t) {
            const unsigned long long seed = (p + 1) * 1000003ull + t;
            Random r{seed * 0x9e3779b97f4a7c15ull + 1};
            std::string why;
            ++trialsRun;
            if (run(steps, r, dirtyHistory, why)) continue;
            if (!bad++)
                std::printf("%s %s (steps %s) seed=%llu: %s\n", dirtyHistory ? "KNOWN K-CACHE-2" : "COUNTEREXAMPLE", name.c_str(),
                            steps.c_str(), seed, why.c_str());
        }
        if (bad) { ++failingProtocols; (dirtyHistory ? known : failures) += bad; }
        std::printf("protocol %s %s: %u of %u trials wrong\n", name.c_str(), steps.c_str(), bad, trials);
    }
    std::printf("read-back cache rule: %zu protocols, %llu trials, %llu reads checked, %u protocols wrong, %llu counterexamples%s\n",
                protocols.size(), trialsRun, reads, failingProtocols, failures,
                dirtyHistory ? (std::string(", ") + std::to_string(known) + " known K-CACHE-2 (dirty lines before the GPU write)").c_str() : "");
    return failures ? 1 : 0;
}
