#pragma once
// A host model of the collision world the reuse rules watch (d_bg_s.cpp):
// 256 slots, each version taken from one clock when its object changes
// (Regist, Release, Move, flags), the end of the used slots kept as
// cBgS::Regist and duskBgShrinkEnd keep it, and a root box per object (or
// none: a KCol room or an object that overrides a query touches every
// column). Shared by collision_reuse_property_test.cpp and
// shadow_reuse_property_test.cpp.
#include "../runtime/collision_reuse.hpp"

#include <cstdint>
#include <cstring>

namespace model {

struct Random {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return unsigned(next() % n); }
    float uniform(float lo, float hi) { return lo + (hi - lo) * float(next() % 1000001u) / 1000000.0f; }
};

struct Box {
    float minX, maxX, minZ, maxZ;
};

struct Object {
    bool used;
    bool everywhere;  // no root box: touches every column
    Box box;
    std::uint32_t payload;  // whatever else a query reads (flags, vertices)
    std::uint32_t serial;   // the object's identity (its dBgW_Base address), new at each Regist
    // What the wall scan's gate reads (dBgS::WallCorrect, P34), taken from the high payload bits
    // so that a change of the low bit leaves the scan alone: priority, actor id, move-BG and lock.
    int priority() const { return int((payload >> 20) % 3u); }
    std::uint32_t actor() const { return (payload >> 24) & 63u; }
    bool moveBg() const { return (payload >> 30) & 1u; }
    bool lock() const { return (payload >> 31) & 1u; }
    bool operator==(const Object& o) const {
        if (used != o.used) return false;
        if (!used) return true;
        return everywhere == o.everywhere && payload == o.payload && serial == o.serial && box.minX == o.box.minX &&
               box.maxX == o.box.maxX && box.minZ == o.box.minZ && box.maxZ == o.box.maxZ;
    }
};

struct World {
    Object obj[256]{};
    std::uint32_t versions[256]{};
    std::uint32_t clock = 1;
    int chkEnd = 0;
    int setCounter = 0;
    std::uint32_t serials = 0;

    void bump(int i) { versions[i] = dusk::native::collision_reuse::nextVersion(clock, versions, 256); }

    // dBgS_NativeTouchMask / dBgS_NativeUnchanged: in use and the root box meets the column.
    bool touches(int i, const Box& c) const {
        const Object& o = obj[i];
        if (!o.used) return false;
        if (o.everywhere) return true;
        return !(o.box.maxX < c.minX || o.box.minX > c.maxX || o.box.maxZ < c.minZ || o.box.minZ > c.maxZ);
    }

    static Box randomBox(Random& r, float extent) {
        const float x = r.uniform(-extent, extent), z = r.uniform(-extent, extent);
        const float w = r.uniform(20.0f, 900.0f), d = r.uniform(20.0f, 900.0f);
        return {x, x + w, z, z + d};
    }

    // cBgS::Regist: the first free slot from the set counter.
    int regist(Random& r, float extent) {
        int i = setCounter;
        do {
            if (!obj[i].used) {
                obj[i].used = true;
                obj[i].everywhere = r.below(16) == 0;
                obj[i].box = randomBox(r, extent);
                obj[i].payload = std::uint32_t(r.next());
                obj[i].serial = ++serials;
                if (i + 1 > chkEnd) chkEnd = i + 1;
                bump(i);
                setCounter = (i + 1) & 255;
                return i;
            }
            i = (i + 1) & 255;
        } while (i != setCounter);
        return -1;
    }

    // cBgS::Release: bumped, released, the end shrunk.
    void release(int i) {
        bump(i);
        obj[i].used = false;
        while (chkEnd > 0 && !obj[chkEnd - 1].used) chkEnd--;
    }

    int randomUsed(Random& r) const {
        if (chkEnd == 0) return -1;
        for (int tries = 0; tries < 8; ++tries) {
            const int i = int(r.below(unsigned(chkEnd)));
            if (obj[i].used) return i;
        }
        return -1;
    }

    // One random change of the world (what the game's setters note).
    void mutate(Random& r, float extent) {
        const unsigned kind = r.below(10);
        if (kind < 2 || chkEnd == 0) {
            regist(r, extent);
            return;
        }
        const int i = randomUsed(r);
        if (i < 0) return;
        if (kind < 4) {
            release(i);
        } else if (kind < 7) {
            // Move: a small step or a jump.
            const float step = r.below(2) ? r.uniform(-30.0f, 30.0f) : r.uniform(-900.0f, 900.0f);
            obj[i].box.minX += step;
            obj[i].box.maxX += step;
            obj[i].box.minZ -= step * 0.5f;
            obj[i].box.maxZ -= step * 0.5f;
            bump(i);
        } else {
            obj[i].payload = std::uint32_t(r.next());
            bump(i);
        }
    }

    void populate(Random& r, int count, float extent) {
        for (int k = 0; k < count; ++k) regist(r, extent);
    }

    // The wall scan's gate for an acch of actor myActor (sameChk: it skips its own actor's objects;
    // moveBgOnly: only unlocked moving objects).
    bool scanVisits(int priority, int j, std::uint32_t myActor, bool sameChk, bool moveBgOnly) const {
        const Object& o = obj[j];
        return o.used && o.priority() == priority && !(sameChk && o.actor() == myActor) &&
               (!moveBgOnly || (o.moveBg() && !o.lock()));
    }

    // The oracle: the scan as dBgS::WallCorrect runs it, priority 0, 1, 2, slots ascending, the
    // last visit kept (SetNowActorInfo); -1 when none.
    int lastScanned(std::uint32_t myActor, bool sameChk, bool moveBgOnly) const {
        int last = -1;
        for (int priority = 0; priority < 3; ++priority)
            for (int j = 0; j < 256; ++j)
                if (scanVisits(priority, j, myActor, sameChk, moveBgOnly)) last = j;
        return last;
    }

    // The production lastVisited over the game's kind of ranges (here [0, chkEnd) per priority,
    // a superset of the used slots as l_wallRange is).
    int lastScannedFast(std::uint32_t myActor, bool sameChk, bool moveBgOnly) const {
        struct Range {
            unsigned begin, end;
        };
        const Range ranges[3] = {{0, unsigned(chkEnd)}, {0, unsigned(chkEnd)}, {0, unsigned(chkEnd)}};
        return dusk::native::collision_reuse::lastVisited(
            ranges, [&](int priority, int j) { return scanVisits(priority, j, myActor, sameChk, moveBgOnly); });
    }

    // What a query inside the column reads: every object that could answer it.
    std::uint64_t read(const Box& c, std::uint64_t h) const {
        for (int i = 0; i < 256; ++i) {
            if (!touches(i, c)) continue;
            const Object& o = obj[i];
            h = (h ^ std::uint64_t(i)) * 1099511628211ull;
            h = (h ^ o.payload) * 1099511628211ull;
            std::uint32_t bits[4];
            std::memcpy(bits, &o.box, sizeof(bits));
            for (std::uint32_t b : bits) h = (h ^ b) * 1099511628211ull;
            h = (h ^ (o.everywhere ? 7u : 3u)) * 1099511628211ull;
        }
        return h;
    }
};

}  // namespace model
