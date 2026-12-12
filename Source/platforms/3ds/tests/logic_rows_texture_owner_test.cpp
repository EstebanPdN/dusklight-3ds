// White-box property test of the texture-record owner chains (runtime/texture_resources.cpp,
// I-LOGIC-24 in docs/INVARIANTS.md: "texture records are chained by owner (O(1) release)").
//
// The production file is compiled into this test (#include of the .cpp) so its internal tables
// can be read. Over random sequences of retains, owner releases, range releases and collections
// from fixed seeds it checks after every step:
// - every record that holds an owner is on the chain of its owner's bucket, and every chain ends
//   (no cycle, no index out of range);
// - releaseTextureResources(owner) marks exactly the records a walk of all 2,048 records would
//   (owner equal, not yet released) and changes no other record.
// Stubs: OS exclusion and thread identity, GPU completion and texture deletion (as in
// texture_resources_test.cpp).
#include "../runtime/texture_resources.cpp"

#include <cstdio>
#include <mutex>
#include <vector>

namespace {
std::recursive_mutex mutex;
thread_local bool interrupts = true;
thread_local OSThread thread{};
OSThread* renderThread{};
}  // namespace
extern "C" {
OSThread* OSGetCurrentThread() { return &thread; }
BOOL OSDisableInterrupts() {
    const auto previous = interrupts;
    if (previous) {
        mutex.lock();
        interrupts = false;
    }
    return previous;
}
BOOL OSRestoreInterrupts(BOOL enabled) {
    const auto previous = interrupts;
    if (enabled && !interrupts) {
        interrupts = true;
        mutex.unlock();
    }
    return previous;
}
void OSReport(const char*, ...) {}
}
namespace dusk::native {
OSThread* platformGpuOwner() { return renderThread; }
GpuCompletion platformCompleteGpu(std::uint64_t) { return GpuCompletion::complete; }
bool releaseGxTexture(gx::TextureHandle) { return true; }

namespace {
int failures = 0;
unsigned long long steps, releases, releasedRecords, rangeCalls, collects, retained, refused, maxLive;

void fail(const char* what, std::uint64_t seed, unsigned step, long long a, long long b) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE I-LOGIC-24 %s seed=%llu step=%u values=%lld %lld\n", what, (unsigned long long)seed, step, a, b);
}

struct Random {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return unsigned(next() % n); }
};

// Every owned record is on its bucket's chain; chains end.
void checkChains(std::uint64_t seed, unsigned step) {
    std::vector<unsigned char> onChain(borrowers.size(), 0);
    for (std::size_t b = 0; b < ownerHeads.size(); ++b) {
        unsigned walked = 0;
        for (auto at = ownerHeads[b]; at; at = ownerNext[at - 1]) {
            if (at > borrowers.size()) {
                fail("chain index out of range", seed, step, at, long(b));
                return;
            }
            if (++walked > borrowers.size()) {
                fail("chain does not end", seed, step, long(b), walked);
                return;
            }
            const auto& record = borrowers[at - 1];
            if (record.owner && ownerBucket(record.owner) == b) onChain[at - 1] = 1;
        }
    }
    unsigned live = 0;
    for (std::size_t i = 0; i < borrowers.size(); ++i)
        if (borrowers[i].owner) {
            ++live;
            if (!onChain[i]) fail("owned record missing from its owner's chain", seed, step, long(i), 0);
        }
    maxLive = std::max<unsigned long long>(maxLive, live);
}

void crowdedTable() {
    static unsigned char owners[borrowers.size() + 1];
    std::array<std::uint8_t, 128> pixels{};
    auto hold = [&](unsigned i) { return retainRawTextureResource(&owners[i], pixels, 8, 8, 5); };
    const unsigned n = borrowers.size();
    for (unsigned i = 0; i < n; ++i) {
        if (!hold(i)) fail("early refusal", 0, i, n, 0);
    }
    checkChains(0, n);
    if (hold(n) || !hold(n - 1) || !hold(0)) fail("full table lookup", 0, n, 0, 0);
    releaseTextureResources(&owners[1]);
    releaseTextureResources(&owners[n - 2]);
    if (!collectTextureResources() || !hold(n) || !hold(1) || hold(n - 2))
        fail("reuse holes after collection", 0, n, 0, 0);
    if (borrowers[1].owner != &owners[n] || borrowers[n - 2].owner != &owners[1])
        fail("first free record order", 0, n, 0, 0);
    checkChains(0, n + 1);
    for (auto& owner : owners) releaseTextureResources(&owner);
    if (!collectTextureResources() || textureResourceBytes()) fail("full table cleanup", 0, n, 0, 0);
}

void sequence(std::uint64_t seed) {
    Random random{seed * 0x9E3779B97F4A7C15ull + 2424};
    // 96 owners packed so that several share a bucket; 40 distinct 8x8 RGB5A3 images.
    static unsigned char owners[96 * 8192];
    static std::vector<std::vector<std::uint8_t>> images;
    if (images.empty())
        for (unsigned i = 0; i < 40; ++i) images.emplace_back(128, std::uint8_t(i * 7 + 1));
    auto owner = [&](unsigned i) -> const void* { return owners + (i % 8) * 8 + (i / 8) * 8192; };
    for (unsigned step = 0; step < 1500; ++step) {
        const unsigned op = random.below(100);
        if (op < 70) {
            const bool ok = retainRawTextureResource(owner(random.below(96)), images[random.below(40)], 8, 8, 5);
            ok ? ++retained : ++refused;
        } else if (op < 88) {
            const void* who = owner(random.below(96));
            std::vector<bool> expected(borrowers.size()), before(borrowers.size());
            for (std::size_t i = 0; i < borrowers.size(); ++i) {
                before[i] = borrowers[i].released;
                expected[i] = borrowers[i].released || (borrowers[i].owner == who && !borrowers[i].released);
            }
            releaseTextureResources(who);
            ++releases;
            for (std::size_t i = 0; i < borrowers.size(); ++i) {
                if (borrowers[i].released != expected[i]) fail("release differs from a walk of all records", seed, step, long(i), expected[i]);
                releasedRecords += borrowers[i].released && !before[i];
            }
        } else if (op < 93) {
            const unsigned a = random.below(96), b = a + random.below(8);
            releaseTextureResourcesInRange(owner(a), static_cast<const unsigned char*>(owner(std::min(b, 95u))) + 1);
            ++rangeCalls;
        } else {
            if (!collectTextureResources()) fail("collection refused on the render owner", seed, step, 0, 0);
            ++collects;
        }
        ++steps;
        checkChains(seed, step);
    }
    // leave the tables empty for the next seed
    for (unsigned i = 0; i < 96; ++i) releaseTextureResources(owner(i));
    collectTextureResources();
    if (textureResourceBytes() != 0) fail("bytes left after releasing every owner", seed, 0, long(textureResourceBytes()), 0);
}
}  // namespace
}  // namespace dusk::native

int main(int argc, char** argv) {
    using namespace dusk::native;
    renderThread = &thread;
    crowdedTable();
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 60;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) sequence(seed);
    std::printf("I-LOGIC-24 texture owner chains: %llu steps (%llu retains kept, %llu refused, %llu owner releases of %llu records, "
                "%llu range releases, %llu collections, up to %llu live records), %d counterexamples\n",
                steps, retained, refused, releases, releasedRecords, rangeCalls, collects, maxLive, failures);
    return failures ? 1 : 0;
}
