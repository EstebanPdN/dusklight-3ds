#pragma once
// Profile-guided optimization from a console run (CMake option DUSK_PGO).
//
// `generate`: the game's code counts every arc it takes, in memory
// (-fprofile-arcs with -fprofile-info-section: no constructor, no file of
// GCC's own). At the end of the automatic test dump() writes all the counts
// as one stream, pgo.gcfn, into the test's output folder. On the Mac
// `arm-none-eabi-gcov-tool merge-stream pgo.gcfn` turns it into the .gcda
// files beside the objects of the build that counted, and the same build
// folder configured with `use` compiles from them: hot paths laid out in
// line, code that never ran moved out of their way, calls inlined where
// they ran. Never in a build that is played: the counting build is slower
// and takes its counters' memory from the heaps (memory_budget.hpp).
namespace dusk::native::pgo {
#if defined(DUSK_PGO_GENERATE)
// Game thread, once, with the other threads at rest or not: counts they add
// meanwhile are lost, nothing else. False: the file could not be written.
bool dump(const char* directory);
#else
inline bool dump(const char*){return true;}
#endif
}
