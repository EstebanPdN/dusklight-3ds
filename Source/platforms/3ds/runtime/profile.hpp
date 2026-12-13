#pragma once
// Function profiler for the console (CMake option DUSK_PROFILE, off in every
// build that is played). The build compiles the game with -pg; each profiled
// thread keeps a shadow stack of the functions it is in (profile_hooks.S) and
// a sampler thread on core 3 reads those stacks five thousand times a second.
// One file per test case goes to the test output folder:
// profile-<case>.txt, read by Build/alpha33-host/profile_report.py.
namespace dusk::native::profile {
#if defined(DUSK_PROFILE)
// From the thread to profile, once. The first call also starts the sampler.
void startThread(const char* name);
// Before a C++ exception leaves the current thread's frames: gives every
// frame its own return address back and ends the profile of this thread.
void beforeUnwind() noexcept;
#else
inline void startThread(const char*){}
inline void beforeUnwind() noexcept{}
#endif
}
