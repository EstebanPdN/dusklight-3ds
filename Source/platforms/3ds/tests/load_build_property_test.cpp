// I-BUILD-9 and I-BUILD-7: runtime/perf_features.hpp, host property test.
//
// I-BUILD-9: the improvements rejected on the console or not proven exact
// or cheaper (paint2, pictape, lightonce, statekeep, recordprobe and, since
// P45, hudchange) ship off, and "all" (or "on") never turns them on; only
// their own name does.
//   - the defaults of the six are off, and the header's leftByAll is exactly
//     these six (a switch added to or dropped from it is a decision);
//   - "all" and "on" from each of the 64 start states of the six leave the
//     six as they were and turn every other improvement on (staged cleared);
//   - random features.txt texts from fixed seeds (names, name=0/1, all, on,
//     none, off, unknown and malformed words, long words, every separator)
//     give exactly what an independent model of the documented grammar
//     gives: chosen, staged and the refused count;
//   - from the shipped defaults, a text without "<name>=1" for one of the
//     six never turns that one on; "hudchange=1" alone turns it on.
// Negative control (Tools/3ds/test_load_build.py): the header before P45,
// whose "all" turned hudchange on, must fail this test.
// I-BUILD-7: names holds one distinct, non-empty name per Id: the header's
// static_assert (namesComplete) is checked again here at run time, and
// Tools/3ds/test_load_build.py compiles copies of the header with a name
// left out, duplicated and emptied, which must fail to compile.
#include "../runtime/perf_features.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace {
namespace f = dusk::native::features;
using f::Id;
constexpr unsigned count = unsigned(Id::count);
const Id experimental[] = {Id::secondPainter, Id::pictureTape, Id::replayLighting, Id::targetState, Id::recordProbe,
                           Id::hudChange};
const char* experimentalNames[] = {"paint2", "pictape", "lightonce", "statekeep", "recordprobe", "hudchange"};
constexpr unsigned kExperimental = sizeof(experimental) / sizeof(experimental[0]);
int failures = 0;
unsigned long cases = 0;
void fail(const char* what, const std::string& detail, std::uint64_t seed) {
    if (failures++ < 20)
        std::printf("COUNTEREXAMPLE features %s: %s seed=%llu\n", what, detail.c_str(), static_cast<unsigned long long>(seed));
}
struct Rng {
    std::uint64_t s;
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return unsigned(next() % n); }
};
bool isExperimental(unsigned n) {
    for (const Id id : experimental) if (unsigned(id) == n) return true;
    return false;
}

// The documented grammar, written apart from parse(): words split on space,
// tab, CR, LF and ';', cut to 31 characters; "none"/"off" clear every
// improvement; "all"/"on" set every one but the six and clear `staged`;
// "<name>=0" / "<name>=1" set that one (=1 also clears its staged bit); any
// other word is refused.
struct Model {
    std::array<bool, count> chosen{};
    f::Mask staged = 0;
    int refused = 0;
    void apply(const std::string& text) {
        std::vector<std::string> words;
        std::string word;
        for (char c : text + " ") {
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ';') {
                if (!word.empty()) words.push_back(word.substr(0, 31));
                word.clear();
            } else word += c;
        }
        for (const auto& w : words) {
            if (w == "none" || w == "off") { chosen.fill(false); continue; }
            if (w == "all" || w == "on") {
                for (unsigned n = 0; n < count; ++n) if (!isExperimental(n)) chosen[n] = true;
                staged = 0;
                continue;
            }
            const auto eq = w.find('=');
            bool known = false;
            if (eq != std::string::npos && eq + 2 == w.size() && (w[eq + 1] == '0' || w[eq + 1] == '1')) {
                const std::string name = w.substr(0, eq);
                for (unsigned n = 0; n < count; ++n)
                    if (name == f::names[n]) {
                        known = true;
                        chosen[n] = w[eq + 1] == '1';
                        if (chosen[n]) staged &= ~(f::Mask{1} << n);
                    }
            }
            refused += !known;
        }
    }
};

std::string randomWord(Rng& rng) {
    switch (rng.below(12)) {
    case 0: return rng.below(2) ? "all" : "on";
    case 1: return rng.below(2) ? "none" : "off";
    case 2: return experimentalNames[rng.below(kExperimental)] + std::string(rng.below(3) ? "=0" : "=1");
    case 3: return f::names[rng.below(count)];                                  // a name without a value: refused
    case 4: return f::names[rng.below(count)] + std::string("=") + char('0' + rng.below(3)); // =2 refused
    case 5: return f::names[rng.below(count)] + std::string("=1x");
    case 6: { std::string w(28 + rng.below(12), 'x'); return w + "=1"; }        // long words are cut
    case 7: return std::string(f::names[rng.below(count)]).substr(0, 2) + "=1"; // a prefix is no name
    case 8: return "=1";
    default: return f::names[rng.below(count)] + std::string(rng.below(2) ? "=1" : "=0");
    }
}
std::string separator(Rng& rng) {
    static const char* s[] = {" ", "\t", "\r\n", ";", "  ", " ;\n"};
    return s[rng.below(6)];
}

void checkNames() {
    std::set<std::string> seen;
    for (unsigned n = 0; n < count; ++n) {
        if (!f::names[n] || !f::names[n][0]) { fail("name missing", std::to_string(n), 0); continue; }
        if (!seen.insert(f::names[n]).second) fail("name duplicated", f::names[n], 0);
        if (f::maskOf(f::names[n]) != f::Mask{1} << n) fail("maskOf", f::names[n], 0);
        // A name parses as itself only: no name is the prefix "x=" of a word for another.
        if (std::strchr(f::names[n], '=') || std::strchr(f::names[n], ' ') || std::strchr(f::names[n], ';'))
            fail("name with a separator", f::names[n], 0);
        if (std::strlen(f::names[n]) + 2 > 31) fail("name too long for a 31-character word", f::names[n], 0);
    }
    for (unsigned n = 0; n < kExperimental; ++n)
        if (std::strcmp(f::names[unsigned(experimental[n])], experimentalNames[n]))
            fail("experimental name", f::names[unsigned(experimental[n])], 0);
    // The header's set is this one.
    for (unsigned n = 0; n < count; ++n)
        if (f::isLeftByAll(Id(n)) != isExperimental(n)) fail("leftByAll differs from the six", f::names[n], 0);
    if (!f::namesComplete) fail("namesComplete", "false", 0);
    if (f::textBytes < 16 * count + 16) fail("textBytes", std::to_string(f::textBytes), 0);
}
}

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::atoi(argv[1])) : 20000;
    const auto shipped = f::chosen;
    const auto shippedStaged = f::staged;
    checkNames();
    // Defaults.
    for (unsigned n = 0; n < kExperimental; ++n)
        if (shipped[unsigned(experimental[n])]) fail("experimental improvement ships on", experimentalNames[n], 0);
    // "all" and "on" from every start state of the six.
    for (unsigned word = 0; word < 2; ++word)
        for (unsigned state = 0; state < (1u << kExperimental); ++state) {
            ++cases;
            f::chosen = shipped;
            f::chosen.fill(false);
            for (unsigned n = 0; n < kExperimental; ++n) f::chosen[unsigned(experimental[n])] = state >> n & 1u;
            f::staged = ~f::Mask{0};
            const int refused = f::parse(word ? "on" : "all");
            for (unsigned n = 0; n < count; ++n) {
                const bool expect = isExperimental(n) ? f::chosen[n] : true;
                if (isExperimental(n)) {
                    for (unsigned e = 0; e < kExperimental; ++e)
                        if (unsigned(experimental[e]) == n && f::chosen[n] != bool(state >> e & 1u))
                            fail("all changed an experimental improvement", f::names[n], state);
                } else if (f::chosen[n] != expect) fail("all left an improvement off", f::names[n], state);
            }
            if (refused || f::staged) fail("all", "refused or staged", state);
        }
    // Random texts against the model, from the shipped state.
    for (unsigned seed = 1; seed <= seeds; ++seed) {
        Rng rng{seed * 0x9e3779b97f4a7c15ull};
        std::string text;
        const unsigned words = rng.below(12);
        if (rng.below(3) == 0) text += separator(rng);
        for (unsigned w = 0; w < words; ++w) text += randomWord(rng) + separator(rng);
        if (rng.below(2) && !text.empty()) text.pop_back(); // no trailing separator
        Model model;
        model.chosen = shipped;
        model.staged = rng.below(2) ? shippedStaged : f::Mask(rng.next());
        f::chosen = shipped;
        f::staged = model.staged;
        model.apply(text);
        const int refused = f::parse(text.c_str());
        ++cases;
        if (refused != model.refused) fail("refused count", "\"" + text + "\" " + std::to_string(refused), seed);
        if (f::chosen != model.chosen) fail("chosen", "\"" + text + "\"", seed);
        if (f::staged != model.staged) fail("staged", "\"" + text + "\"", seed);
        for (unsigned e = 0; e < kExperimental; ++e) {
            const unsigned n = unsigned(experimental[e]);
            const bool named = text.find(std::string(experimentalNames[e]) + "=1") != std::string::npos;
            if (f::chosen[n] && !named) fail("experimental on without its name", "\"" + text + "\"", seed);
        }
    }
    // Named explicitly, hudchange is on: alone, after "all", and "all" after it keeps it on.
    for (const char* text : {"hudchange=1", "all hudchange=1", "hudchange=1 all", "none hudchange=1"}) {
        ++cases;
        f::chosen = shipped;
        if (f::parse(text) || !f::chosen[unsigned(Id::hudChange)]) fail("hudchange named", text, 0);
    }
    f::chosen = shipped;
    f::staged = shippedStaged;
    std::printf("features parse: %s: %lu cases (%u all/on start states, %u random texts against the grammar model, "
                "4 named hudchange texts), %u names distinct and non-empty, the %u improvements \"all\" leaves "
                "(leftByAll, hudchange included) ship off, %d counterexamples\n",
                failures ? "FAIL" : "pass", cases, 2u << kExperimental, seeds, count, kExperimental, failures);
    return failures ? 1 : 0;
}
