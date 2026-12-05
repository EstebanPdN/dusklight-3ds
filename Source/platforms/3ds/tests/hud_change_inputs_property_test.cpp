// I-HUD-17 (docs/INVARIANTS.md; paint analysis C5, protocol J29): under hudchange
// a keyed replay, and every recording verify mode makes in its place, gives what
// a fresh recording of the HUD pass gives.
//
// Console counterexample (b1203f-verify, New 3DS, hud-change.txt verify):
// case 90 checks=547 mismatches=188 late=77, case 82 185/176/80, case 112
// 382/226/80. Every mismatch was a recording under an equal key whose words
// differed from the key's recording ("picture 158 recorded against the key's
// recording of picture 157"); the late checks were recordings refused (span,
// dropped) that never published a sum.
//
// The model. A HUD pass reads, besides the bytes its draws collect (pane cells,
// the 2D list's entries and the cells they point to), what the key holds as
// words, objects and the ambient sum, and things the key before C5 left out:
//  - bank:          GX bank words no pane sets (TEV colours, BP 0xe0-0xed, XF
//                   channel colours), outside the GX mode words (live: pixels);
//  - registrations: a texture registered again moves the address its bind
//                   writes (words only);
//  - blend:         the HUD tape's whole-state prologue carries the blend
//                   constant the last faded actor left (words only; P19 for
//                   the HUD tape);
//  - p19:           the multi-texture route's normal rows from the 3D scene's
//                   normal matrix, and the retained screens' prologue constant
//                   (words only; fixed by P19 in the tree, the verify build
//                   predates it);
//  - list:          the 2D list beyond its first 16 entries (live);
//  - globals:       the message tuning table, the message kind, the screen
//                   extent (live);
//  - frameClock:    a picture whose frame clock stood still keys a draw whose
//                   animations only stood still with it (live);
//  - plainScreens:  the retained screens inside the pass replay, record or
//                   draw plainly by their own history (words only);
//  - ledger:        refused recordings and checks of tapes no longer held
//                   (verify bookkeeping: late).
// The subject runs the real hudchange::Core, gxModeSum, surroundingsSum and
// resolveCheck (runtime/hud_change.hpp) and the real gx::screenBankKey
// (runtime/gx_commands.cpp) on a gx::CommandRegisters bank; the fixed key is
// every C5 input, the old key none. The reference draws the pass in every
// picture on its own copy of the world.
//
// Checked, fixed key (every seed, replay mode and verify mode):
//  - every keyed replay shows the reference's picture and skips no change of
//    the world;
//  - verify: every compared recording has the words of the key's recording,
//    no check is late;
//  - liveness: keyed replays happen, also in stretches where only the 3D
//    scene moves (matrix memory, normal matrix, blend constant).
// Negative controls: the old key gives mismatches, late checks and stale
// pictures; and the fixed key without any one input fails (each input is
// needed in the model).
#include "../runtime/gx_commands.hpp"
#include "../runtime/hud_change.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <stdexcept>

// gx_commands.cpp's display-list helpers (linked for gx::screenBankKey).
extern "C" void OSPanic(const char*, int, const char* message, ...) { throw std::runtime_error(message); }
extern "C" void DCFlushRange(void*, u32) {}

namespace {
using namespace dusk::native;
using namespace dusk::native::hudchange;

enum Fix : unsigned {
    fixBank = 1u << 0, fixRegistrations = 1u << 1, fixBlend = 1u << 2, fixP19 = 1u << 3, fixList = 1u << 4,
    fixGlobals = 1u << 5, fixFrameClock = 1u << 6, fixPlainScreens = 1u << 7, fixLedger = 1u << 8, fixCount = 9,
    fixAll = (1u << fixCount) - 1,
};
const char* const fixNames[fixCount] = {"bank", "registrations", "blend", "p19", "list", "globals", "frameClock", "plainScreens", "ledger"};

struct Random {
    std::uint64_t s;
    explicit Random(std::uint64_t seed) : s(seed * 0x9e3779b97f4a7c15ull + 7) { if (!s) s = 1; }
    std::uint64_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    unsigned below(unsigned n) { return unsigned(next() % n); }
    bool chance(unsigned percent) { return below(100) < percent; }
};

struct Fnv {
    std::uint64_t h = 0xcbf29ce484222325ull;
    void bytes(const void* data, std::size_t n) {
        const auto* b = static_cast<const std::uint8_t*>(data);
        for (std::size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 0x100000001b3ull; }
    }
    void word(std::uint64_t w) { bytes(&w, sizeof(w)); }
};

constexpr unsigned cells = 48, cellBytes = 32, poolEntries = 40, maxEntries = 24, textures = 4, screens = 3, globalBytes = 32;
// Bank words no pane sets and the GX modes leave out (gx::screenBankKey holds them).
struct BankWord { unsigned kind, index; };  // kind 0 BP, 1 XF, 2 TEV colour latch
constexpr unsigned bankPool = 14 + 4 + 16;
BankWord bankWord(unsigned n) {
    if (n < 14) return {0, 0xe0 + n};
    if (n < 18) return {1, 0x100a + (n - 14)};
    return {2, n - 18};
}
// GX mode words (gxModeSum holds them).
constexpr unsigned modeRegs[] = {0x00, 0x20, 0x21, 0x40, 0x41, 0x42, 0x43, 0x59, 0xf3};

struct Entry { alignas(4) std::uint8_t bytes[16]; };
struct World {
    alignas(16) std::uint8_t cell[cells][cellBytes];
    std::uint32_t words[4];
    alignas(16) std::uint8_t keyedGlobal[globalBytes];  // item info, meter info, tuning: keyed before C5
    alignas(16) std::uint8_t newGlobal[globalBytes];    // message tuning, kind, screen extent: C5
    std::uint32_t frames;                              // the frame clock (0: stood still)
    gx::CommandRegisters bank;
    std::uint32_t blendConstant, normalRows;           // Citro3D context left by the 3D scene
    std::uint64_t registrationSerial;
    std::uint32_t generation[textures];
    Entry pool[poolEntries];
    std::uint32_t listCount, list[maxEntries];         // the 2D list: indices into pool
};
struct Pane { unsigned cell, screen, bank, texture; bool animated, readsBank, readsNew, readsKeyed, textured, multiTexture; };
struct Hud { std::vector<Pane> panes; };
// A retained screen's own tape (the subject's): its last recording.
struct ScreenHistory { bool alive{}; std::uint64_t fingerprint{}, words{}; unsigned rest{}; };

std::uint32_t bankValue(const gx::CommandRegisters& r, unsigned n) {
    const BankWord w = bankWord(n);
    if (w.kind == 0) return r.bpValid[w.index] ? r.bp[w.index] : 0xa5000000u | w.index;
    if (w.kind == 1) return r.xfValid[w.index] ? r.xf[w.index] : 0x5a000000u | w.index;
    return r.tevColorValid[w.index] ? r.tevColor[w.index / 8][w.index % 8] : 0x7e000000u | w.index;
}

struct Output { std::uint64_t words, picture; };
// The pass. words: the command words it sends (the verify sum); picture: what
// reaches the screen. history: the subject's retained screens (null: the
// reference, whose words are not compared).
Output draw(const Hud& hud, World& w, unsigned fixes, bool plainScreens, ScreenHistory* history, Core* core) {
    Fnv words, picture;
    // The HUD tape's prologue: the whole effect group.
    words.word(fixes & fixBlend ? 0 : w.blendConstant);
    for (const unsigned reg : modeRegs) { words.word(w.bank.bp[reg]); picture.word(w.bank.bp[reg]); }
    for (unsigned s = 0; s < screens; ++s) {
        Fnv content, seen;  // the screen's words, and its fingerprint (what its measure mixes)
        for (unsigned j = 0; j < hud.panes.size(); ++j) {
            const Pane& p = hud.panes[j];
            if (p.screen != s || !((w.words[0] >> (j & 31)) & 1u)) continue;
            std::uint8_t* c = w.cell[p.cell];
            if (core) core->collect(c, cellBytes);
            content.word(j); content.bytes(c, cellBytes); seen.word(j); seen.bytes(c, cellBytes);
            picture.word(j); picture.bytes(c, cellBytes);
            if (p.readsBank) { const auto v = bankValue(w.bank, p.bank); content.word(v); picture.word(v); }
            if (p.readsKeyed) { content.bytes(w.keyedGlobal, globalBytes); picture.bytes(w.keyedGlobal, globalBytes); }
            if (p.readsNew) { content.bytes(w.newGlobal, globalBytes); picture.bytes(w.newGlobal, globalBytes); }
            if (p.textured) {
                // The bind's address (words) and the image (pixels: the same image).
                content.word(w.generation[p.texture]); seen.word(w.generation[p.texture]); picture.word(0x7e40 + p.texture);
            }
            // Multi-texture route: normal rows (before P19 from the 3D scene's normal matrix).
            if (p.multiTexture) content.word(fixes & fixP19 ? 0 : w.normalRows);
            // A draw-time animation advances by the frame clock.
            if (p.animated && (c[2] & 0x80u)) c[3] = std::uint8_t(c[3] + w.frames);
            c[4] = c[5];  // an idempotent write (a pure draw)
        }
        // The screen's own tape decides how its words are sent.
        unsigned path = 2;  // 0 record, 1 replay, 2 plain
        if (history && !plainScreens) {
            ScreenHistory& h = history[s];
            if (h.alive && h.fingerprint == seen.h) path = 1;
            else if (h.rest) { --h.rest; path = 2; }
            else { path = 0; h.alive = true; h.fingerprint = seen.h; h.words = content.h; }
        }
        if (path == 0) { words.word(0x5ec0); words.word(fixes & fixP19 ? 0 : w.blendConstant); words.word(content.h); }
        else if (path == 1) { words.word(0x5ec1); words.word(history[s].words); words.word(0x5ec3); }
        else { words.word(0x5ec2); words.word(content.h); }
    }
    // The 2D list's entries (each a heap block naming a cell).
    for (unsigned k = 0; k < w.listCount; ++k) {
        Entry& e = w.pool[w.list[k]];
        std::uint8_t* c = w.cell[e.bytes[0] % cells];
        if (core) { core->collect(e.bytes, sizeof(e.bytes)); core->collect(c, cellBytes); }
        words.bytes(e.bytes, sizeof(e.bytes)); words.bytes(c, cellBytes);
        picture.bytes(e.bytes, sizeof(e.bytes)); picture.bytes(c, cellBytes);
    }
    return {words.h, picture.h};
}

// The key's inputs (m_Do_graphic.cpp nativeHudChangeBegin, hud_tape_ctru.cpp ambientSum).
struct KeyInputs {
    std::uint32_t words[64]; unsigned wordCount;
    HudChangeRegion objects[4]; unsigned objectCount;
};
Inputs keyInputs(World& w, unsigned fixes, KeyInputs& k) {
    unsigned n = 0;
    for (const auto v : w.words) k.words[n++] = v;
    k.words[n++] = w.listCount;
    for (unsigned i = 0; i < w.listCount && i < 16; ++i) {
        k.words[n++] = w.list[i];
        std::uint32_t first; std::memcpy(&first, w.pool[w.list[i]].bytes, 4); k.words[n++] = first;
    }
    if (fixes & fixFrameClock) k.words[n++] = w.frames > 0;
    k.wordCount = n;
    unsigned o = 0;
    k.objects[o++] = {w.keyedGlobal, globalBytes};
    if (fixes & fixGlobals) k.objects[o++] = {w.newGlobal, globalBytes};
    if ((fixes & fixList) && w.listCount) k.objects[o++] = {w.list, std::uint32_t(w.listCount * sizeof(w.list[0]))};
    k.objectCount = o;
    std::uint64_t ambient = gxModeSum(w.bank);
    if (fixes & (fixBank | fixRegistrations))
        ambient = surroundingsSum({ambient, fixes & fixBank ? gx::screenBankKey(w.bank) : 0,
                                   fixes & fixRegistrations ? w.registrationSerial : 0});
    return {k.words, k.wordCount, k.objects, k.objectCount, ambient};
}

enum Stretch { idle, scene, light, heavy };
void update(Random& r, World& w, Stretch s, const Hud& hud) {
    // The frame clock: varies every picture, stands still now and then.
    w.frames = r.chance(4) ? 0 : 1 + r.below(3);
    const unsigned changes = s == idle ? 0 : s == scene ? 1 + r.below(3) : s == light ? (r.chance(20) ? 1 : 0) : 1 + r.below(4);
    for (unsigned n = 0; n < changes; ++n) {
        const unsigned what = s == scene ? 9 + r.below(3) : r.below(15);
        switch (what) {
        case 0: case 1: {
            const unsigned c = r.chance(70) && !hud.panes.empty() ? hud.panes[r.below(unsigned(hud.panes.size()))].cell : r.below(cells);
            w.cell[c][r.below(cellBytes)] = std::uint8_t(r.next());
            break;
        }
        case 2: w.words[r.below(4)] ^= 1u << r.below(32); break;
        case 3: w.keyedGlobal[r.below(globalBytes)] = std::uint8_t(r.next()); break;
        case 4: w.newGlobal[r.below(globalBytes)] = std::uint8_t(r.next()); break;
        case 5: {
            const BankWord b = bankWord(r.below(bankPool));
            const auto v = std::uint32_t(r.next());
            if (b.kind == 0) { w.bank.bp[b.index] = v; w.bank.bpValid.set(b.index); }
            else if (b.kind == 1) { w.bank.xf[b.index] = v; w.bank.xfValid.set(b.index); }
            else { w.bank.tevColor[b.index / 8][b.index % 8] = v; w.bank.tevColorValid.set(b.index); }
            break;
        }
        case 6: { const unsigned reg = modeRegs[r.below(sizeof(modeRegs) / sizeof(modeRegs[0]))];
                  w.bank.bp[reg] = std::uint32_t(r.next()) & 0xffffff; w.bank.bpValid.set(reg); break; }
        case 7: { const unsigned t = r.below(textures); ++w.generation[t]; ++w.registrationSerial; break; }
        case 8:
            if (r.chance(50) && w.listCount) w.list[r.below(w.listCount)] = r.below(poolEntries);
            else if (r.chance(50)) w.pool[r.below(poolEntries)].bytes[r.below(16)] = std::uint8_t(r.next());
            else w.listCount = 1 + r.below(maxEntries);
            break;
        // The 3D scene: matrix memory (no 2D draw reads it), its normal matrix, a faded actor.
        case 9: { const unsigned at = r.chance(50) ? r.below(0x78) : 0x400 + r.below(0x5a);
                  w.bank.xf[at] = std::uint32_t(r.next()); w.bank.xfValid.set(at); break; }
        case 10: w.normalRows = std::uint32_t(r.next()); break;
        case 11: w.blendConstant = std::uint32_t(r.next()) << 24; break;
        default: break;  // nothing this time
        }
    }
}

struct Totals {
    std::uint64_t pictures{}, keyed{}, recordings{}, stale{}, staleWorld{}, checks{}, mismatches{}, late{}, notKept{}, notHeld{},
        sceneOnly{}, sceneReplays{};
};

// One run: replay mode (keyed replays against the reference) or verify mode.
void run(std::uint64_t seed, unsigned fixes, bool verify, Totals& t) {
    Random r(seed);
    Hud hud;
    const unsigned paneCount = 2 + r.below(20);
    const bool anyAnimated = r.chance(50);
    for (unsigned j = 0; j < paneCount; ++j) {
        Pane p{};
        p.cell = r.below(cells); p.screen = r.below(screens); p.bank = r.below(bankPool); p.texture = r.below(textures);
        p.animated = anyAnimated && r.chance(25); p.readsBank = r.chance(40); p.readsNew = r.chance(25); p.readsKeyed = r.chance(30);
        p.textured = r.chance(50); p.multiTexture = r.chance(50);
        hud.panes.push_back(p);
    }
    static World subject, reference;
    subject = World{};
    for (auto& c : subject.cell) for (auto& b : c) b = std::uint8_t(r.next());
    for (auto& v : subject.words) v = std::uint32_t(r.next());
    subject.words[0] |= 0xffu;
    for (auto& b : subject.keyedGlobal) b = std::uint8_t(r.next());
    for (auto& b : subject.newGlobal) b = std::uint8_t(r.next());
    for (auto& e : subject.pool) for (auto& b : e.bytes) b = std::uint8_t(r.next());
    for (unsigned reg = 0; reg < 256; ++reg) if (r.chance(50)) { subject.bank.bp[reg] = std::uint32_t(r.next()) & 0xffffff; subject.bank.bpValid.set(reg); }
    for (unsigned n = 0; n < bankPool; ++n) if (r.chance(70)) {
        const BankWord b = bankWord(n);
        if (b.kind == 1) { subject.bank.xf[b.index] = std::uint32_t(r.next()); subject.bank.xfValid.set(b.index); }
        if (b.kind == 2) { subject.bank.tevColor[b.index / 8][b.index % 8] = std::uint32_t(r.next()); subject.bank.tevColorValid.set(b.index); }
    }
    subject.listCount = 1 + r.below(maxEntries);
    for (auto& e : subject.list) e = r.below(poolEntries);
    subject.registrationSerial = 1; subject.frames = 1;
    reference = subject;

    std::vector<HudChangeRegion> a(4096), b(4096);
    Core core; core.attach(a.data(), b.data(), 4096);
    ScreenHistory history[screens]{};
    struct Tape { bool valid{}; std::uint32_t picture{}; Output out{}; } tape;
    std::map<std::uint32_t, RecordingNote> published;  // verify sums by picture (hud_tape_ctru.cpp recordingSums)
    struct Pending { std::uint32_t now, key; };
    std::vector<Pending> pending;
    const bool refusals = r.chance(50), drops = r.chance(40), sceneStretches = r.chance(60);
    const unsigned refresh = r.chance(30) ? 0 : 40 + r.below(160);
    Stretch stretch = idle;
    KeyInputs k;
    for (std::uint32_t picture = 1; picture <= 240; ++picture) {
        if (r.chance(8)) stretch = Stretch(r.below(4));
        if (stretch == scene && !sceneStretches) stretch = idle;
        update(r, subject, stretch, hud);
        // The reference: this picture's world, drawn. The subject's world equals it
        // here (after a skipped draw that changed the world it is counted and
        // resynchronised below).
        reference = subject;
        const Output truth = draw(hud, reference, fixes, true, nullptr, nullptr);
        ++t.pictures;
        if (drops && r.chance(5)) tape.valid = false;  // a kept tape dropped (pools, storage, target)
        const Inputs in = keyInputs(subject, fixes, k);
        const Decision d = core.begin(in, refresh, verify);
        const bool sceneOnly = stretch == scene;
        t.sceneOnly += sceneOnly;
        if (d.tape == 2 && tape.valid && tape.picture == d.keyPicture) {
            // A keyed replay: the tape's picture; the draw is skipped.
            ++t.keyed;
            t.sceneReplays += sceneOnly;
            core.end(2);
            if (tape.out.picture != truth.picture) ++t.stale;
            if (std::memcmp(subject.cell, reference.cell, sizeof(subject.cell))) ++t.staleWorld;
            std::memcpy(subject.cell, reference.cell, sizeof(subject.cell));  // resynchronise
            continue;
        }
        // Drawn and recorded (a keyed replay whose tape is gone records too).
        const bool plain = verify && (fixes & fixPlainScreens);
        bool held = tape.valid && tape.picture == d.keyPicture;
        if (!(fixes & fixLedger)) held = true;  // before C5: every verify recording queued a check
        core.startCollecting(picture);
        const Output out = draw(hud, subject, fixes, plain, history, &core);
        (void)core.end(1);
        ++t.recordings;
        if (out.picture != truth.picture) ++t.stale;
        std::memcpy(reference.cell, subject.cell, sizeof(subject.cell));
        const bool refused = refusals && r.chance(15);
        tape.valid = !refused; tape.picture = picture; tape.out = out;
        if (refused) { if (fixes & fixLedger) published[picture] = {true, false, 0}; }
        else published[picture] = {true, true, std::uint32_t(out.words) ^ std::uint32_t(out.words >> 32)};
        if (d.cause == Cause::verify) {
            if (!held) ++t.notHeld;
            else pending.push_back({picture, d.keyPicture});
        }
        // checkPending (next picture's begin in the console; the drawing side has published by then).
        std::vector<Pending> keep;
        for (const auto& p : pending) {
            auto note = [&](std::uint32_t at) { auto it = published.find(at); return it == published.end() ? RecordingNote{} : it->second; };
            switch (resolveCheck(note(p.now), note(p.key), picture - p.now)) {
            case Check::equal: ++t.checks; break;
            case Check::mismatch: ++t.checks; ++t.mismatches; break;
            case Check::notKept: ++t.notKept; break;
            case Check::late: ++t.late; break;
            case Check::waiting: keep.push_back(p); break;
            }
        }
        pending.swap(keep);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 2000;
    int status = 0;
    auto line = [](const char* name, const Totals& r, const Totals& v) {
        std::printf("%s: replay mode %llu pictures, %llu keyed replays (%llu of %llu pictures where only the 3D scene moved), "
                    "%llu stale pictures, %llu skipped changes; verify mode %llu checks, %llu mismatches, %llu late, "
                    "%llu not kept, %llu key tape not held\n",
                    name, (unsigned long long)r.pictures, (unsigned long long)r.keyed, (unsigned long long)r.sceneReplays,
                    (unsigned long long)r.sceneOnly, (unsigned long long)r.stale, (unsigned long long)r.staleWorld,
                    (unsigned long long)v.checks, (unsigned long long)v.mismatches, (unsigned long long)v.late,
                    (unsigned long long)v.notKept, (unsigned long long)v.notHeld);
    };
    auto runAll = [&](unsigned fixes, Totals& replay, Totals& verify) {
        for (unsigned s = 1; s <= seeds; ++s) { run(s, fixes, false, replay); run(s, fixes, true, verify); }
    };
    Totals fixedReplay, fixedVerify;
    runAll(fixAll, fixedReplay, fixedVerify);
    line("I-HUD-17 fixed key", fixedReplay, fixedVerify);
    if (fixedReplay.stale || fixedReplay.staleWorld || fixedVerify.mismatches || fixedVerify.late || fixedVerify.stale) {
        std::printf("COUNTEREXAMPLE I-HUD-17 the fixed key is not exact\n");
        status = 1;
    }
    if (!fixedReplay.keyed || !fixedVerify.checks || !fixedReplay.sceneReplays) {
        std::printf("COUNTEREXAMPLE I-HUD-17 liveness: no keyed replay or no verify check\n");
        status = 1;
    }
    Totals oldReplay, oldVerify;
    runAll(0, oldReplay, oldVerify);
    line("I-HUD-17 negative control, key before C5", oldReplay, oldVerify);
    if (!oldVerify.mismatches || !oldVerify.late || !oldReplay.stale) {
        std::printf("COUNTEREXAMPLE I-HUD-17 negative control: the key before C5 must give mismatches, late checks and stale pictures\n");
        status = 1;
    }
    std::string ablations;
    unsigned caught = 0;
    for (unsigned f = 0; f < fixCount; ++f) {
        Totals replay, verify;
        runAll(fixAll & ~(1u << f), replay, verify);
        const std::uint64_t failures = replay.stale + replay.staleWorld + verify.mismatches + verify.late;
        char text[160];
        std::snprintf(text, sizeof(text), "%s%s %llu stale/%llu mismatches/%llu late", ablations.empty() ? "" : "; ", fixNames[f],
                      (unsigned long long)(replay.stale + replay.staleWorld), (unsigned long long)verify.mismatches,
                      (unsigned long long)verify.late);
        ablations += text;
        if (failures) ++caught;
        else { std::printf("COUNTEREXAMPLE I-HUD-17 ablation: the key without %s passed (the model must need it)\n", fixNames[f]); status = 1; }
    }
    std::printf("I-HUD-17 ablations (the fixed key without one input): %s\n", ablations.c_str());
    std::printf("I-HUD-17 summary: %u seeds, fixed key %llu keyed replays and %llu verify checks with 0 stale and 0 mismatches; "
                "key before C5 %llu mismatches, %llu late, %llu stale pictures; %u of %u ablations fail\n",
                seeds, (unsigned long long)fixedReplay.keyed, (unsigned long long)fixedVerify.checks,
                (unsigned long long)oldVerify.mismatches, (unsigned long long)oldVerify.late,
                (unsigned long long)(oldReplay.stale + oldReplay.staleWorld), caught, unsigned(fixCount));
    return status;
}
