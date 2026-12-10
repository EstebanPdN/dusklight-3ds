#pragma once
// Memory cuts chosen at boot: sdmc:/3ds/DuskLight/ram-cuts.txt, read once
// before the pools they size exist. Each sizes a fixed pool to its measured
// peak + 30 % instead of the size it had. Absent file or "none": every pool as
// before (the default, until a console run proves the cut). Words: "all",
// "none", or name=0|1 ("indices=1"). [memory peaks] ram_cuts= names the cuts
// on and each pool's peak line proves it held.
//
// indices: the resident index pool (gx_geometry_pica.cpp) 512 KiB of linear
//   memory instead of 1 MiB. Its use at a stage change was at most 277,472
//   bytes in 345 forge.test runs (log lines "resident indices cleared"); a
//   zone's own peak is [memory peaks] resident_index_peak. Full means the
//   pool starts again at the next picture (records made again), never a
//   crash.
// aramtail: reserve the last 1.5 MiB of logical ARAM only on its first write.
//   Audio addresses stay in the contiguous prefix; ARQ transfers can still
//   address the entire 16 MiB. The console's zone reports reached 14,880,768
//   bytes, below the split at 15,204,352 bytes.
// gxring: reserve 640 KiB for GX worker records instead of 1 MiB. The smaller
//   trial's console peak was 444,516 B in Palace of Twilight room 0. A full
//   ring still follows the worker's existing partial drain path.
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace dusk::native::ramcuts {
enum class Cut : unsigned { indices, aramTail, gxRing, count };
inline constexpr const char* names[unsigned(Cut::count)]{"indices", "aramtail", "gxring"};
inline std::array<bool, unsigned(Cut::count)> chosen{};
inline bool on(Cut cut) { return chosen[unsigned(cut)]; }
// The words of a file: returns how many were not understood (left as they were).
inline int parse(std::string_view text) {
    int refused = 0;
    while (!text.empty()) {
        const auto start = text.find_first_not_of(" \t\r\n");
        if (start == std::string_view::npos) break;
        text.remove_prefix(start);
        const auto end = text.find_first_of(" \t\r\n");
        const auto word = text.substr(0, end);
        text.remove_prefix(end == std::string_view::npos ? text.size() : end);
        if (word == "all" || word == "none") { chosen.fill(word == "all"); continue; }
        const auto equals = word.find('=');
        bool known = false;
        if (equals != std::string_view::npos && equals + 2 == word.size() && (word.back() == '0' || word.back() == '1'))
            for (unsigned n = 0; n < unsigned(Cut::count); ++n)
                if (word.substr(0, equals) == names[n]) { chosen[n] = word.back() == '1'; known = true; }
        refused += !known;
    }
    return refused;
}
// "indices=1 ..." for the log and the report.
inline const char* text() {
    static char out[16 * unsigned(Cut::count) + 8];
    std::size_t at = 0;
    out[0] = 0;
    for (unsigned n = 0; n < unsigned(Cut::count); ++n) {
        const int wrote = std::snprintf(out + at, sizeof(out) - at, "%s%s=%d", n ? " " : "", names[n], int(chosen[n]));
        if (wrote < 0 || std::size_t(wrote) >= sizeof(out) - at) break;
        at += std::size_t(wrote);
    }
    return out;
}
}
