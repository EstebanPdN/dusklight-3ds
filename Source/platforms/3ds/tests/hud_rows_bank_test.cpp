// I-HUD-6 (docs/INVARIANTS.md): what a retained-screen replay leaves in the register bank,
// against what a fresh draw of the same screen leaves there.
//
// A screen recording keeps the bank words its draw changed (CommandProcessor::collectChanges,
// screen_tape_ctru.cpp) and a replay applies them (applyChanges). A replay is decided on the
// screen's fingerprint, which does not hold the bank words the panes write, so the bank before a
// replay (P2) may differ from the bank before its recording (P1). The test runs the real
// CommandProcessor (gx_commands.cpp) three times over random banks and random screens (lists of
// BP whole and masked writes, CP writes and XF writes, the way the typed GX setters write them):
//   recording: P1, the screen, collectChanges(P1)
//   fresh:     P2, the screen                    -> F
//   replay:    P2, applyChanges(recorded words)  -> R
// and checks, for every word of the bank (CP, BP, XF, TEV colour latches, matrix index):
//   1. P1 == P2 (the whole bank): R == F, state hash included (a replay is exact);
//   2. locality: a word equal (value and valid bit) in P1 and P2 is equal in R and F;
//   3. every word where R != F is one of three known kinds, nothing else:
//      a. same value: the screen wrote the word with the value it held in P1, so the recording
//         did not list it, and P2 holds another value (the gap screen_tape.hpp:29-32 documents);
//      b. other bits: the screen wrote part of the word (a masked BP write, or a typed setter's
//         read-modify-write), the word changed, and the replay stores the whole word, so the
//         bits the screen did not write come from P1, not P2 (not documented before 2026-12-03);
//      c. matrix index: collectChanges always lists a valid matrix index, so a replay restores
//         the recording's index even when the screen never set it.
// Kinds a-c are what the old rule (a replay found on the fingerprint alone, untracked bank words)
// leaves; they are printed and counted, and since P42 they are its negative control (it must still
// show them). Any other difference fails.
//
// P42 (2026-12-04, screen_tape_ctru.cpp): a recording is kept under screenBankKey(P1) and found only
// when screenBankKey(P2) is equal; the recording tracks the XF words its draw wrote
// (trackXfWrites, the second half of the screen inside a nested set handed on to the outer one as
// stopXfTracking does) and collectChanges lists them even when they kept their value. Checked here:
//   4. keyed rule: equal keys -> R == F on every word and the state hash (exact), including banks
//      that differ in the XF matrix memory (outside the key: equal keys, other banks);
//   5. equal banks -> equal keys; the tracked set holds every XF word the screen wrote;
//   6. negative controls, each must show differences: the old rule; the key without tracking
//      (same-value XF memory words); tracking without the key (kinds a-c outside XF memory).
#include "../runtime/gx_commands.hpp"
#include "../runtime/gx_compact_cache.hpp"
#include <array>
#include <bitset>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

using namespace dusk::native::gx;
extern "C" void OSPanic(const char*, int, const char* message, ...) { throw std::runtime_error(message); }
extern "C" void DCFlushRange(void*, u32) {}
thread_local dusk::native::gx::StaticGeometryHint dusk::native::gx::staticGeometryHint{};

namespace {
struct Random {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return unsigned(next() % n); }
    u32 word() { return u32(next() >> 11); }
};

// Registers a 2D screen's setters write; no copy, TLUT load, mask register or EFB trigger.
std::vector<u8> bpRegisters() {
    std::vector<u8> r;
    for (unsigned reg = 0x00; reg <= 0x43; ++reg) r.push_back(u8(reg));
    r.push_back(0x64);
    for (unsigned reg = 0x80; reg <= 0xbb; ++reg) r.push_back(u8(reg));
    for (unsigned reg = 0xc0; reg <= 0xe7; ++reg) r.push_back(u8(reg));
    for (unsigned reg = 0xf3; reg <= 0xfd; ++reg) r.push_back(u8(reg));
    return r;
}
std::vector<u8> cpRegisters() {
    std::vector<u8> r{0x30, 0x40, 0x50, 0x60};
    for (unsigned reg = 0x70; reg < 0x78; ++reg) r.push_back(u8(reg));
    for (unsigned reg = 0x80; reg < 0x88; ++reg) r.push_back(u8(reg));
    for (unsigned reg = 0x90; reg < 0x98; ++reg) r.push_back(u8(reg));
    return r;
}
const std::vector<u8> bpSet = bpRegisters(), cpSet = cpRegisters();

struct Op {
    // xfSetter: one XF register through gx_lighting_commands.cpp's xf(), which skips a write of the
    // value the bank holds (so trackXfWrites does not see it; the key holds every XF register).
    enum Kind { bp, bpMasked, cp, cpModify, xf, xfSetter } kind;
    u16 reg;
    u32 mask, value;
    unsigned count;  // xf
    std::array<u32, 4> values;
};

// A narrow value pool makes "the value it already had" frequent, as in real screens.
u32 pick(Random& r, unsigned narrow) { return narrow ? r.below(narrow) * 0x010101u : r.word(); }

// A change of the XF matrix memory only (the words the key leaves out).
Op randomMatrixOp(Random& r, unsigned narrow) {
    Op op{};
    op.kind = Op::xf; op.count = 1 + r.below(4);
    static const u16 bases[] = {0x0000, 0x0078, 0x0600};
    op.reg = u16(bases[r.below(3)] + r.below(4));
    for (unsigned i = 0; i < op.count; ++i) op.values[i] = pick(r, narrow);
    return op;
}

Op randomOp(Random& r, unsigned narrow) {
    Op op{};
    switch (r.below(11)) {
    case 0: case 1: case 2:
        op.kind = Op::bp; op.reg = bpSet[r.below(unsigned(bpSet.size()))]; op.value = pick(r, narrow) & 0xffffff; break;
    case 3: case 4: case 5: {
        op.kind = Op::bpMasked; op.reg = bpSet[r.below(unsigned(bpSet.size()))];
        static const u32 masks[] = {0xf, 0x70, 0x3c00, 0xc000, 0x70000, 0xfff, 0xfff000, 0xff, 0xff00, 0x3ff, 0xffc00};
        op.mask = masks[r.below(sizeof masks / sizeof masks[0])]; op.value = pick(r, narrow) & 0xffffff; break;}
    case 6:
        op.kind = Op::cp; op.reg = cpSet[r.below(unsigned(cpSet.size()))]; op.value = pick(r, narrow); break;
    case 7: {
        // GXSetVtxAttrFmt and the matrix index setters: read the CP word, change a field, write it whole.
        op.kind = Op::cpModify; op.reg = cpSet[r.below(unsigned(cpSet.size()))];
        static const u32 masks[] = {0x1ff, 0x1fe00, 0x3fc0000, 0x3f, 0xfc0};
        op.mask = masks[r.below(sizeof masks / sizeof masks[0])]; op.value = pick(r, narrow); break;}
    case 8: {
        op.kind = Op::xfSetter; op.count = 1;
        static const u16 regs[] = {0x1009, 0x100a, 0x100b, 0x100c, 0x100d, 0x100e, 0x100f, 0x1018, 0x1019, 0x103f, 0x1040, 0x1041, 0x1050, 0x1051};
        op.reg = regs[r.below(sizeof regs / sizeof regs[0])]; op.values[0] = pick(r, narrow); break;}
    default: {
        op.kind = Op::xf; op.count = 1 + r.below(4);
        static const u16 bases[] = {0x1009, 0x100a, 0x100c, 0x100e, 0x1018, 0x103f, 0x1040, 0x1050, 0x0000, 0x0078, 0x0600};
        op.reg = u16(bases[r.below(sizeof bases / sizeof bases[0])] + r.below(4));
        for (unsigned i = 0; i < op.count; ++i) op.values[i] = pick(r, narrow);
        break;}
    }
    return op;
}

bool run(CommandProcessor& p, const Op& op) {
    switch (op.kind) {
    case Op::bp: return p.writeBp(u8(op.reg), op.value);
    case Op::bpMasked: return p.writeBpMasked(u8(op.reg), op.mask, op.value);
    case Op::cp: return p.writeCp(u8(op.reg), op.value);
    case Op::cpModify: {
        const auto& r = p.registers();
        const u32 previous = r.cpValid[op.reg] ? r.cp[op.reg] : 0;
        return p.writeCp(u8(op.reg), (previous & ~op.mask) | (op.value & op.mask));}
    case Op::xf: return p.writeXf(op.reg, {op.values.data(), op.count});
    case Op::xfSetter: {
        const auto& r = p.registers();
        if (r.xfValid[op.reg] && r.xf[op.reg] == op.values[0]) return true;
        return p.writeXf(op.reg, {op.values.data(), 1});}
    }
    return false;
}

// Bits of each word the screen writes (whole words for CP and XF, the mask for a masked BP).
struct Written {
    std::array<u32, 256> cp{}, bp{};
    std::vector<u32> xf = std::vector<u32>(0x1058, 0);
    std::array<bool, 2> matrixIndex{};
};

int failures = 0;
std::uint64_t cases = 0, refused = 0, exactCases = 0, differingCases = 0;
// P42: replays under an equal key (over another bank: matrix memory only), refused by the key,
// and the negative controls.
std::uint64_t keyedReplays = 0, keyedOverOtherBank = 0, keyRefusals = 0, keyOnlyDiffers = 0, trackOnlyDiffers = 0;
std::uint64_t kindSame = 0, kindOtherBits = 0, kindMatrixIndex = 0, wordsCompared = 0;

void fail(const char* what, std::uint64_t seed, unsigned index, long long a, long long b) {
    if (++failures <= 20)
        std::printf("COUNTEREXAMPLE I-HUD-6 %s seed=%llu word=%u values=%lld %lld\n", what,
                    static_cast<unsigned long long>(seed), index, a, b);
}
void known(const char* kind, std::uint64_t seed, const char* family, unsigned index, u32 p1, u32 p2, u32 fresh, u32 replay) {
    static unsigned printed = 0;
    if (++printed <= 6)
        std::printf("KNOWN I-HUD-6 %s seed=%llu %s[0x%x] before recording=0x%08x before replay=0x%08x fresh=0x%08x replay=0x%08x\n",
                    kind, static_cast<unsigned long long>(seed), family, index, p1, p2, fresh, replay);
}

struct WordView {
    u32 value;
    bool valid;
    bool operator==(const WordView&) const = default;
};
WordView cpWord(const CommandRegisters& r, unsigned i) { return {r.cpValid[i] ? r.cp[i] : 0, bool(r.cpValid[i])}; }
WordView bpWord(const CommandRegisters& r, unsigned i) { return {r.bpValid[i] ? r.bp[i] : 0, bool(r.bpValid[i])}; }
WordView xfWord(const CommandRegisters& r, unsigned i) { return {r.xfValid[i] ? r.xf[i] : 0, bool(r.xfValid[i])}; }
WordView latchWord(const CommandRegisters& r, unsigned i) { return {r.tevColorValid[i] ? r.tevColor[i / 8][i % 8] : 0, bool(r.tevColorValid[i])}; }
WordView indexWord(const CommandRegisters& r, unsigned i) { return {r.matrixIndexValid[i] ? r.matrixIndex[i] : 0, bool(r.matrixIndexValid[i])}; }

// Compares one family of words; classifies each difference.
template <class View>
void compare(const char* family, unsigned count, View view, const CommandRegisters& p1, const CommandRegisters& p2,
             const CommandRegisters& after1, const CommandRegisters& fresh, const CommandRegisters& replay,
             const std::vector<BankWord>& recorded, BankWord::Kind recordedKind, const u32* writtenBits,
             const bool* writtenFlags, int familyKind, std::uint64_t seed, bool& differed) {
    // familyKind: 0 a plain word, 1 a TEV colour latch (writtenFlags: its slot's raw word was
    // written, in either bank: the latch it loads follows the merged bank bit), 2 the matrix index.
    for (unsigned i = 0; i < count; ++i) {
        ++wordsCompared;
        const WordView a = view(p1, i), b = view(p2, i), f = view(fresh, i), q = view(replay, i);
        if (f == q) continue;
        differed = true;
        // Locality: the words a value is made from were not equal before the recording and before
        // the replay. A plain word is made from itself; a latch also from its slot's raw E0-E7
        // word (bank bit and the bits a masked write keeps); the matrix index from CP 0x30/0x40
        // and XF 0x1018/0x1019 (the family written last sets it).
        bool sourcesEqual = a == b;
        if (familyKind == 1) sourcesEqual = sourcesEqual && bpWord(p1, 0xe0 + i % 8) == bpWord(p2, 0xe0 + i % 8);
        if (familyKind == 2) sourcesEqual = sourcesEqual && cpWord(p1, i ? 0x40 : 0x30) == cpWord(p2, i ? 0x40 : 0x30) &&
                                            xfWord(p1, 0x1018 + i) == xfWord(p2, 0x1018 + i);
        if (sourcesEqual) { fail(familyKind == 1 ? "locality (latch)" : familyKind == 2 ? "locality (matrix index)" : "locality", seed, i, f.value, q.value); continue; }
        bool listed = false;
        for (const auto& w : recorded) if (w.kind == recordedKind && w.index == i) listed = true;
        const u32 bits = writtenBits ? writtenBits[i] : (writtenFlags && writtenFlags[i] ? 0xffffffffu : 0);
        const WordView after = view(after1, i);
        if (familyKind == 2) {
            // Listed whenever valid: the recording's index, whole, whatever the screen set of it.
            ++kindMatrixIndex; known("matrix-index", seed, family, i, a.value, b.value, f.value, q.value);
        } else if (familyKind == 1 && bits) {
            // A raw E0-E7 word written in part takes the bank bit and the other bits from the bank
            // before it: the latch loaded and its value follow P1 at the recording, P2 now.
            ++kindOtherBits; known("other-bits (latch)", seed, family, i, a.value, b.value, f.value, q.value);
        } else if (bits && !listed && after == a) {
            ++kindSame; known("same-value", seed, family, i, a.value, b.value, f.value, q.value);
        } else if (bits && listed && q.valid && f.valid && ((q.value ^ f.value) & bits) == 0 && ((q.value ^ a.value) & ~bits) == 0) {
            ++kindOtherBits; known("other-bits", seed, family, i, a.value, b.value, f.value, q.value);
        } else {
            fail(family, seed, i, f.value, q.value);
        }
    }
}

// Every word and the state hash; the first difference in `where`.
bool sameBank(const CommandRegisters& a, const CommandRegisters& b, const char*& where, unsigned& index) {
    for (unsigned i = 0; i < 256; ++i) if (!(cpWord(a, i) == cpWord(b, i))) { where = "cp"; index = i; return false; }
    for (unsigned i = 0; i < 256; ++i) if (!(bpWord(a, i) == bpWord(b, i))) { where = "bp"; index = i; return false; }
    for (unsigned i = 0; i < 0x1058; ++i) if (!(xfWord(a, i) == xfWord(b, i))) { where = "xf"; index = i; return false; }
    for (unsigned i = 0; i < 16; ++i) if (!(latchWord(a, i) == latchWord(b, i))) { where = "tevColor"; index = i; return false; }
    for (unsigned i = 0; i < 2; ++i) if (!(indexWord(a, i) == indexWord(b, i))) { where = "matrixIndex"; index = i; return false; }
    if (a.stateHash.bp != b.stateHash.bp || a.stateHash.cp != b.stateHash.cp || a.stateHash.xf != b.stateHash.xf ||
        a.stateHash.texture != b.stateHash.texture) { where = "state hash"; index = 0; return false; }
    return true;
}

void oneCase(std::uint64_t seed, CommandProcessor& rec, CommandProcessor& fresh, CommandProcessor& rep, CommandProcessor& trk) {
    Random r{seed * 0x9e3779b97f4a7c15ull + 7};
    const unsigned narrow = r.below(3) ? 4 + r.below(12) : 0;
    std::vector<Op> base, change, screen;
    for (unsigned n = 40 + r.below(200); n; --n) base.push_back(randomOp(r, narrow));
    // 0, 1: equal banks; 2: the matrix memory only; 3: one family at the key's edges (built after the
    // base, from its words); else any words.
    const unsigned changeKind = r.below(7);
    const unsigned family = r.below(6);
    if (changeKind == 2) for (unsigned n = 1 + r.below(8); n; --n) change.push_back(randomMatrixOp(r, narrow));
    else if (changeKind > 3) for (unsigned n = 1 + r.below(30); n; --n) change.push_back(randomOp(r, narrow));
    for (unsigned n = 1 + r.below(60); n; --n) screen.push_back(randomOp(r, narrow));
    if (changeKind == 3 && (family == 3 || family == 5))
        // Both latches of every TEV colour slot loaded (the narrow values never set the bank bit).
        for (unsigned slot = 0; slot < 8; ++slot) for (const u32 bank : {0x800000u, 0u}) {
            Op load{}; load.kind = Op::bp; load.reg = u16(0xe0 + slot); load.value = bank | (pick(r, narrow) & 0x7fffff); base.push_back(load);
        }
    for (auto* p : {&rec, &fresh, &rep, &trk}) p->reset();
    for (const auto& op : base) for (auto* p : {&rec, &fresh, &rep, &trk}) if (!run(*p, op)) { fail("a base write was refused", seed, op.reg, 0, 0); return; }
    if (changeKind == 3) {
        // Banks that differ only where the state hash does not look (screenBankKey mixes these
        // directly; a key without one of them finds recordings over another bank).
        const auto& b = fresh.registers();
        Op op{};
        // An extra screen write that reads what the change touched, at a random place.
        auto screenWrite = [&](const Op& w) { screen.insert(screen.begin() + r.below(unsigned(screen.size()) + 1), w); };
        switch (family) {
        case 0: {
            // A CP matrix index word; half the time the index put back from XF (the CP word alone differs).
            const unsigned slot = r.below(2);
            op.kind = r.below(2) ? Op::cp : Op::cpModify; op.reg = slot ? 0x40 : 0x30; op.mask = 0x3f; op.value = pick(r, narrow); change.push_back(op);
            if (r.below(2) && b.matrixIndexValid[slot] && b.xfValid[0x1018 + slot] && b.matrixIndex[slot] == b.xf[0x1018 + slot]) {
                Op back{}; back.kind = Op::xf; back.count = 1; back.reg = u16(0x1018 + slot); back.values[0] = b.xf[back.reg]; change.push_back(back);
            }
            Op modify = op; modify.kind = Op::cpModify; modify.mask = 0xfc0; modify.value = pick(r, narrow); screenWrite(modify);
            break;}
        case 1: op.kind = r.below(2) ? Op::bp : Op::bpMasked; op.reg = u16(0xe0 + r.below(8)); op.mask = 0x7ff; op.value = pick(r, narrow) & 0xffffff; change.push_back(op); break;
        case 2: {
            static const u16 regs[] = {0x100a, 0x100b, 0x100c, 0x100d, 0x1018, 0x1019, 0x1009, 0x100e, 0x103f, 0x1040, 0x1050};
            op.kind = Op::xf; op.count = 1; op.reg = regs[r.below(sizeof regs / sizeof regs[0])]; op.values[0] = pick(r, narrow); change.push_back(op);
            // The setter then writes the value the recording's bank held: skipped there.
            Op set = op; set.kind = Op::xfSetter; set.values[0] = b.xfValid[op.reg] ? b.xf[op.reg] : pick(r, narrow); screenWrite(set); break;}
        case 3: {
            // The other latch of a TEV colour slot, its raw word put back as it was.
            const unsigned slot = r.below(8);
            const u32 raw = b.bpValid[0xe0 + slot] ? b.bp[0xe0 + slot] : 0;
            op.kind = Op::bp; op.reg = u16(0xe0 + slot); op.value = ((raw ^ 0x800000) & 0xf00000) | (pick(r, narrow) & 0x0fffff); change.push_back(op);
            op.value = raw; change.push_back(op);
            // The screen loads the recording's value of that latch.
            const unsigned other = ((raw >> 23) & 1) ^ 1;
            if (b.tevColorValid[other * 8 + slot]) { Op load = op; load.value = b.tevColor[other][slot]; screenWrite(load); }
            break;}
        case 5: {
            // The raw word of a TEV colour slot from its other latch, both latches as they were;
            // the screen then writes part of the raw word.
            const unsigned slot = r.below(8);
            const u32 raw = b.bpValid[0xe0 + slot] ? b.bp[0xe0 + slot] : 0;
            const unsigned other = ((raw >> 23) & 1) ^ 1;
            if (!b.tevColorValid[other * 8 + slot]) break;
            op.kind = Op::bp; op.reg = u16(0xe0 + slot); op.value = b.tevColor[other][slot]; change.push_back(op);
            Op part{}; part.kind = Op::bpMasked; part.reg = op.reg; part.mask = 0xff; part.value = pick(r, narrow) & 0xff; screenWrite(part);
            break;}
        default: {
            // The matrix index from the other family: a source word written again with its value.
            const unsigned slot = r.below(2);
            if (r.below(2) && b.cpValid[slot ? 0x40 : 0x30]) { op.kind = Op::cp; op.reg = slot ? 0x40 : 0x30; op.value = b.cp[op.reg]; }
            else { op.kind = Op::xf; op.count = 1; op.reg = u16(0x1018 + slot); op.values[0] = b.xfValid[op.reg] ? b.xf[op.reg] : 0; }
            change.push_back(op); break;}
        }
    }
    // Written by the screen (xfRun: an XF run, which the recording must track).
    Written written;
    std::vector<bool> xfRun(0x1058, false);
    for (const auto& op : screen) {
        switch (op.kind) {
        case Op::bp: written.bp[op.reg] |= 0xffffff; break;
        case Op::bpMasked: written.bp[op.reg] |= op.mask; break;
        case Op::cp: written.cp[op.reg] = 0xffffffff; break;
        case Op::cpModify: written.cp[op.reg] |= op.mask; break;
        case Op::xf: for (unsigned i = 0; i < op.count; ++i) { written.xf[op.reg + i] = 0xffffffff; xfRun[op.reg + i] = true; } break;
        case Op::xfSetter: written.xf[op.reg] = 0xffffffff; break;
        }
        if (op.kind == Op::cp || op.kind == Op::cpModify) { if (op.reg == 0x30) written.matrixIndex[0] = true; if (op.reg == 0x40) written.matrixIndex[1] = true; }
        if (op.kind == Op::xf || op.kind == Op::xfSetter) for (unsigned i = 0; i < op.count; ++i) { if (op.reg + i == 0x1018) written.matrixIndex[0] = true; if (op.reg + i == 0x1019) written.matrixIndex[1] = true; }
    }
    for (const auto& op : change) for (auto* p : {&fresh, &rep, &trk}) if (!run(*p, op)) { fail("a change write was refused", seed, op.reg, 0, 0); return; }
    auto runScreen = [&](CommandProcessor& p, std::size_t first, std::size_t last) {
        for (std::size_t n = first; n < last; ++n) if (!run(p, screen[n])) return false;
        return true;
    };
    const CommandRegisters p1 = rec.registers(), p2 = fresh.registers();
    const bool keysEqual = screenBankKey(p1) == screenBankKey(p2);
    // The recording tracks its XF writes; half the time its second half is a nested recording
    // (a screen inside the HUD pass) whose set is handed on to the outer one at its end.
    std::bitset<0x1058> outer, inner;
    const std::size_t split = r.below(2) ? r.below(unsigned(screen.size()) + 1) : screen.size();
    (void)rec.trackXfWrites(&outer);
    if (!runScreen(rec, 0, split)) { fail("a screen write was refused (recording)", seed, 0, 0, 0); return; }
    auto* previous = rec.trackXfWrites(&inner);
    if (previous != &outer) { fail("trackXfWrites did not return the set in use", seed, 0, 0, 0); return; }
    if (!runScreen(rec, split, screen.size())) { fail("a screen write was refused (recording)", seed, 0, 0, 0); return; }
    (void)rec.trackXfWrites(previous, false);
    outer |= inner;
    (void)rec.trackXfWrites(nullptr);
    for (unsigned i = 0; i < 0x1058; ++i)
        if (xfRun[i] && !outer[i]) { fail("an XF word the screen wrote is not in the tracked set", seed, i, 0, 0); return; }
    std::vector<BankWord> words(8192), tracked(8192);
    bool ok = false, trackedOk = false;
    const unsigned count = rec.collectChanges(p1, {words.data(), words.size()}, ok);
    const unsigned trackedCount = rec.collectChanges(p1, {tracked.data(), tracked.size()}, trackedOk, &outer);
    ++cases;
    if (!ok || !trackedOk) { ++refused; return; }
    words.resize(count);
    tracked.resize(trackedCount);
    if (!runScreen(fresh, 0, screen.size())) { fail("a screen write was refused (fresh)", seed, 0, 0, 0); return; }
    if (!rep.applyChanges({words.data(), words.size()})) { fail("applyChanges refused the recorded words", seed, count, 0, 0); return; }
    if (!trk.applyChanges({tracked.data(), tracked.size()})) { fail("applyChanges refused the tracked words", seed, trackedCount, 0, 0); return; }
    {
        const char* where = "";
        unsigned at = 0;
        const char* oldWhere = "";
        unsigned oldAt = 0;
        const bool trackedExact = sameBank(trk.registers(), fresh.registers(), where, at);
        const bool oldExact = sameBank(rep.registers(), fresh.registers(), oldWhere, oldAt);
        if (keysEqual) {
            ++keyedReplays;
            if (!trackedExact) {
                char what[96];
                std::snprintf(what, sizeof what, "P42 keyed replay not exact (%s)", where);
                fail(what, seed, at, 0, 0);
            }
            if (!oldExact) ++keyOnlyDiffers;
        } else {
            ++keyRefusals;
            if (!trackedExact) ++trackOnlyDiffers;
        }
    }
    const auto& a1 = rec.registers();
    const auto& f = fresh.registers();
    const auto& q = rep.registers();
    bool differed = false;
    std::array<bool, 16> latch{};
    for (unsigned i = 0; i < 16; ++i) latch[i] = written.bp[0xe0 + i % 8] != 0;
    std::array<bool, 2> index = written.matrixIndex;
    compare("cp", 256, cpWord, p1, p2, a1, f, q, words, BankWord::cp, written.cp.data(), nullptr, 0, seed, differed);
    compare("bp", 256, bpWord, p1, p2, a1, f, q, words, BankWord::bp, written.bp.data(), nullptr, 0, seed, differed);
    compare("xf", 0x1058, xfWord, p1, p2, a1, f, q, words, BankWord::xf, written.xf.data(), nullptr, 0, seed, differed);
    compare("tevColor", 16, latchWord, p1, p2, a1, f, q, words, BankWord::tevColor, nullptr, latch.data(), 1, seed, differed);
    compare("matrixIndex", 2, indexWord, p1, p2, a1, f, q, words, BankWord::matrixIndex, nullptr, index.data(), 2, seed, differed);
    const bool sameBefore = std::memcmp(&p1.cp, &p2.cp, sizeof p1.cp) == 0 && std::memcmp(&p1.bp, &p2.bp, sizeof p1.bp) == 0 &&
                            p1.xf == p2.xf && p1.cpValid == p2.cpValid && p1.bpValid == p2.bpValid && p1.xfValid == p2.xfValid &&
                            p1.tevColor == p2.tevColor && p1.tevColorValid == p2.tevColorValid && p1.matrixIndex == p2.matrixIndex &&
                            p1.matrixIndexValid == p2.matrixIndexValid;
    if (sameBefore) {
        ++exactCases;
        if (differed) fail("equal banks before, different after (replay not exact)", seed, 0, 0, 0);
        if (!keysEqual) fail("P42 equal banks before, different keys", seed, 0, 0, 0);
    } else if (keysEqual) {
        ++keyedOverOtherBank;
    }
    if (!differed) {
        // Equal words: the order-free state hash must agree too (applyChanges keeps it).
        if (f.stateHash.bp != q.stateHash.bp || f.stateHash.cp != q.stateHash.cp || f.stateHash.xf != q.stateHash.xf ||
            f.stateHash.texture != q.stateHash.texture)
            fail("equal words, different state hash", seed, 0, f.stateHash.bp, q.stateHash.bp);
    } else {
        ++differingCases;
    }
}
}  // namespace

int main(int argc, char** argv) {
    const unsigned seeds = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 4000;
    auto memory = std::make_unique<CommandMemory>();
    auto rec = std::make_unique<CommandProcessor>(*memory);
    auto fresh = std::make_unique<CommandProcessor>(*memory);
    auto rep = std::make_unique<CommandProcessor>(*memory);
    auto trk = std::make_unique<CommandProcessor>(*memory);
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) oneCase(seed, *rec, *fresh, *rep, *trk);
    if (exactCases == 0 || kindSame == 0 || kindOtherBits == 0 || keyedOverOtherBank == 0 || keyOnlyDiffers == 0 ||
        trackOnlyDiffers == 0 || keyRefusals == 0) {
        std::printf("COUNTEREXAMPLE I-HUD-6 the generator did not reach every case kind (exact %llu, same %llu, other bits %llu, "
                    "keyed over another bank %llu, key without tracking %llu, tracking without key %llu, key refusals %llu)\n",
                    static_cast<unsigned long long>(exactCases), static_cast<unsigned long long>(kindSame),
                    static_cast<unsigned long long>(kindOtherBits), static_cast<unsigned long long>(keyedOverOtherBank),
                    static_cast<unsigned long long>(keyOnlyDiffers), static_cast<unsigned long long>(trackOnlyDiffers),
                    static_cast<unsigned long long>(keyRefusals));
        ++failures;
    }
    std::printf("I-HUD-6 screen bank: %llu screens (%llu refused by collectChanges), %llu words compared; P42 keyed rule: %llu "
                "replays under an equal key (%llu over another bank) all exact, %llu found no recording under their key; "
                "negative controls: old rule %llu replays leave another bank (same value %llu, other bits %llu, matrix index "
                "%llu), key without XF tracking %llu, XF tracking without key %llu; %d unexplained\n",
                static_cast<unsigned long long>(cases), static_cast<unsigned long long>(refused),
                static_cast<unsigned long long>(wordsCompared), static_cast<unsigned long long>(keyedReplays),
                static_cast<unsigned long long>(keyedOverOtherBank), static_cast<unsigned long long>(keyRefusals),
                static_cast<unsigned long long>(differingCases), static_cast<unsigned long long>(kindSame),
                static_cast<unsigned long long>(kindOtherBits), static_cast<unsigned long long>(kindMatrixIndex),
                static_cast<unsigned long long>(keyOnlyDiffers), static_cast<unsigned long long>(trackOnlyDiffers), failures);
    return failures ? 1 : 0;
}
