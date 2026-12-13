#pragma once

#if defined(DUSK_GAME_DIAGNOSTICS)
namespace dusk::native {
// The tour selects a group at the completed-picture boundary. J3D reads it
// while building the next picture on the same game thread. The GPU worker
// still consumes the ordinary packets it receives.
struct MirrorDrawProbe {
    unsigned owner{};
    bool omit{};
    unsigned packets{}, shapes{}, mixed{}, omitted{};
};
inline thread_local MirrorDrawProbe mirrorDrawProbe;
}
#endif
