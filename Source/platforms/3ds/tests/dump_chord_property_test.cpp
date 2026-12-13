// Property test of the full-dump chord and the pad it takes from the game
// (runtime/application_dump.hpp/.cpp: Trigger, dumpChordKeys, dumpInputSuppressed;
// the loop of updateApplicationDumpInput in application_dump_ctru.cpp; P11).
//
// Bug it covers (commit 1e40a6e): the trigger suppressed every pad input as soon
// as L and R were held together, before A joined the chord. With L-Targeting
// set to Hold, pressing R for the shield attack while holding L zeroed all
// buttons. The game's pad reads zero while dumpInputSuppressed(...) is true
// (pad_native.cpp, PADRead), so "L+R reach the game" means "not suppressed".
//
// Properties:
// - P11-a while L+R+A are never held together, the game is never suppressed,
//   whatever L, R, A and the other buttons do (random sequences of 32-bit pads,
//   and every chord-bit sequence up to length 7 by exhaustion);
// - P11-b public builds (DUMP bar): the chord never suppresses and never fires,
//   for any sequence, L+R+A included;
// - P11-c developer builds: the trigger equals an independent reference: it
//   suppresses from the picture the full chord (or a running dump) appears until
//   a picture with no chord button held and no dump; it fires once per press,
//   only after a full release (a chord held from boot never fires). Exhaustive
//   over every (chord bits, busy) sequence up to length 5 and every chord-bit
//   sequence up to length 7;
// - P11-d buttons outside L, R and A never change the trigger's decisions (after a
//   dump the pad comes back only when every key is released: resumeBlocked);
// - P11-e after a dump ends, the first picture with no key held gives the pad back.
// The pre-fix trigger (copied below) must fail P11-a: the test proves it would
// have caught the bug.
//
// What it does not cover: the dump itself, the DUMP bar touch path, and the
// developer console's own ownership of the pad (devConsoleOwnsPad).
#include "../runtime/application_dump.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace dusk::native::appdump;

namespace {

constexpr std::uint32_t A = 1u << 0, R = 1u << 8, L = 1u << 9;
static_assert(chord == (A | R | L));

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

int failures = 0;
void fail(const char* what, std::uint64_t seed, unsigned step, unsigned long long a, unsigned long long b) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE %s seed=%llu step=%u values=0x%llx 0x%llx\n", what,
                    static_cast<unsigned long long>(seed), step, a, b);
}

// The trigger before 1e40a6e (application_dump.cpp at its parent commit).
class PreFixTrigger {
    bool ready_{}, timing_{}, suppress_{};
public:
    bool update(std::uint32_t keys, bool busy) {
        const auto held = keys & chord;
        if ((held & (R | L)) == (R | L)) suppress_ = true;
        if (!held && !busy) { ready_ = true; timing_ = suppress_ = false; return false; }
        if (busy) { ready_ = timing_ = false; suppress_ = true; return false; }
        if (held == chord) {
            suppress_ = true;
            if (ready_) { ready_ = false; timing_ = false; return true; }
        }
        return false;
    }
    bool suppress() const { return suppress_; }
};

// The pad loop of application_dump_ctru.cpp around the trigger, with a dump
// lifecycle model: a fired chord requests a dump, which starts some pictures
// later (trigger.update(chord,0,true)), runs, and ends with resumeBlocked.
struct PadLoop {
    Trigger trigger;
    bool publicBar{}, requested{}, active{}, resumeBlocked{};
    unsigned startIn{}, runFor{};
    bool fired{};
    // Returns true when the game receives the pad this picture.
    bool picture(std::uint32_t held, Random& random) {
        if (requested && !startIn--) {  // the dump starts (writer side)
            requested = false;
            trigger.update(chord, 0, true);
            active = true;
            runFor = 1 + random.below(4);
        } else if (active && !runFor--) {  // it ends
            resumeBlocked = true;
            active = false;
        }
        // updateApplicationDumpInput
        if (!held) resumeBlocked = false;
        fired = trigger.update(dumpChordKeys(held, publicBar), 0, active);
        if (fired) { requested = true; startIn = random.below(3); }
        return !dumpInputSuppressed(trigger.suppress(), requested, active, resumeBlocked);
    }
};

// Independent reference of the trigger over the whole history (no state machine).
struct Event { std::uint32_t masked; bool busy; };
bool referenceSuppress(const std::vector<Event>& h) {
    for (std::size_t i = h.size(); i-- > 0;) {
        const auto& e = h[i];
        if (!e.masked && !e.busy) return false;  // a release clears
        if (e.busy || e.masked == chord) return true;  // a dump or the full chord sets
    }
    return false;
}
// Fired at the last picture: full chord, no dump, and since the last fire or
// dump there was a picture with nothing held.
bool referenceFire(const std::vector<Event>& h, const std::vector<bool>& fires) {
    const auto& last = h.back();
    if (last.busy || last.masked != chord) return false;
    for (std::size_t i = h.size() - 1; i-- > 0;) {
        if (fires[i] || h[i].busy) return false;
        if (!h[i].masked) return true;
    }
    return false;  // boot: never released yet
}

unsigned long long exhaustiveNodes = 0;
// DFS over every sequence; the trigger is copied along the prefix tree.
void exhaustive(const Trigger& t, std::vector<Event>& h, std::vector<bool>& fires, unsigned depth, bool withBusy) {
    if (!depth) return;
    for (unsigned code = 0; code < (withBusy ? 16u : 8u); ++code) {
        const std::uint32_t masked = (code & 1 ? A : 0) | (code & 2 ? R : 0) | (code & 4 ? L : 0);
        const bool busy = code & 8;
        Trigger next = t;
        h.push_back({masked, busy});
        const bool fire = next.update(masked, 0, busy);
        const bool refFire = referenceFire(h, fires);
        fires.push_back(fire);
        ++exhaustiveNodes;
        if (fire != refFire) fail("P11-c fire differs from the reference", 0, unsigned(h.size()), masked, busy);
        if (next.suppress() != referenceSuppress(h)) fail("P11-c suppress differs from the reference", 0, unsigned(h.size()), masked, busy);
        bool chordSeen = false;
        for (const auto& e : h) chordSeen |= e.masked == chord || e.busy;
        if (!chordSeen && next.suppress()) fail("P11-a suppressed without the full chord (exhaustive)", 0, unsigned(h.size()), masked, busy);
        exhaustive(next, h, fires, depth - 1, withBusy);
        h.pop_back();
        fires.pop_back();
    }
}

// Pads for play: L+R very often (Hold targeting and the shield), A, other buttons.
std::uint32_t playPad(Random& random, bool allowChord) {
    std::uint32_t keys = std::uint32_t(random.next()) & ~chord;
    if (random.below(4) == 0) keys = 0;
    switch (random.below(6)) {
    case 0: case 1: keys |= L | R; break;  // targeting + shield attack
    case 2: keys |= L; break;
    case 3: keys |= R; break;
    case 4: keys |= A | (random.below(2) ? L : R); break;
    default: break;
    }
    if (!allowChord && (keys & chord) == chord) keys &= ~A;
    if (allowChord && random.below(16) == 0) keys |= chord;
    return keys;
}

}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 300;
    constexpr unsigned steps = 3000;
    unsigned long long pictures = 0, lrPictures = 0;
    unsigned preFixCaught = 0;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        // P11-a: never the full chord, developer build.
        {
            Random random{seed * 2654435761u + 1};
            PadLoop loop{};
            PreFixTrigger old{};
            bool oldFailed = false;
            for (unsigned step = 0; step < steps; ++step, ++pictures) {
                const auto keys = playPad(random, false);
                if ((keys & (L | R)) == (L | R)) ++lrPictures;
                if (!loop.picture(keys, random)) fail("P11-a pad taken without L+R+A", seed, step, keys, 0);
                old.update(keys, false);
                oldFailed |= old.suppress();
            }
            preFixCaught += oldFailed;
        }
        // P11-b: public build, any sequence (the full chord included).
        {
            Random random{seed * 0x9e3779b97f4a7c15ull + 2};
            PadLoop loop{};
            loop.publicBar = true;
            for (unsigned step = 0; step < steps; ++step, ++pictures) {
                const auto keys = playPad(random, true);
                if (!loop.picture(keys, random) || loop.fired) fail("P11-b public build took the pad", seed, step, keys, 0);
            }
        }
        // P11-c/d/e: developer build with the chord; reference and projection.
        {
            Random random{seed * 0xd1b54a32d192ed03ull + 3}, lifecycle{seed}, lifecycle2{seed};
            PadLoop loop{}, projected{};
            Trigger alone{};
            std::vector<Event> history;
            std::vector<bool> fires;
            for (unsigned step = 0; step < steps; ++step, ++pictures) {
                const auto keys = playPad(random, true);
                const bool given = loop.picture(keys, lifecycle);
                // Projection: only the chord bits, the same lifecycle randomness.
                // The trigger's decisions only: resumeBlocked waits for every key to be
                // released after a dump (any button), by design.
                projected.picture(keys & chord, lifecycle2);
                if (loop.trigger.suppress() != projected.trigger.suppress() || loop.fired != projected.fired)
                    fail("P11-d other buttons changed the trigger", seed, step, keys, keys & chord);
                if (!keys && !loop.requested && !loop.active && !given) fail("P11-e pad not given back with nothing held", seed, step, keys, 0);
                // The trigger alone against the reference, with random dumps running.
                const bool busy = random.below(12) == 0;
                history.push_back({keys & chord, busy});
                const bool fire = alone.update(keys, step, busy);
                if (fire != referenceFire(history, fires)) fail("P11-c fire differs from the reference", seed, step, keys, busy);
                fires.push_back(fire);
                if (alone.suppress() != referenceSuppress(history)) fail("P11-c suppress differs from the reference", seed, step, keys, busy);
            }
        }
    }
    // Exhaustive: every chord-bit sequence up to 7 pictures without a dump, and
    // every (chord bits, busy) sequence up to 5 pictures.
    {
        std::vector<Event> h;
        std::vector<bool> fires;
        exhaustive(Trigger{}, h, fires, 7, false);
        exhaustive(Trigger{}, h, fires, 5, true);
    }
    if (!preFixCaught) fail("pre-fix trigger not caught: the property is too weak", 0, 0, 0, 0);
    std::printf("dump chord properties: %u seeds x 3 sequences, %llu pictures (%llu with L+R held), %llu exhaustive prefixes, pre-fix trigger caught in %u/%u sequences, %d counterexamples\n",
                seeds, pictures, lrPictures, exhaustiveNodes, preFixCaught, seeds, failures);
    return failures ? 1 : 0;
}
