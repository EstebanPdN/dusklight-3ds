// Host stand-ins for 3DS runtime symbols that runtime/measured_dump.hpp calls
// and that the host property tests do not define themselves. Linked by
// Tools/3ds/test_pace_threads.py and Tools/3ds/test_harness_rows.py next to
// Source/platforms/3ds/tests/{pace_threads,harness_rows}_property_test.cpp.
//
// duskGxTextureTimesTake (runtime/ctru_gxqueue.c) copies and clears the GPU
// list time sums by texture class. The host has no GPU lists: nothing is
// written, as the tests' own duskGxOwnerTimesTake stand-in writes nothing.
#include <cstdint>

extern "C" void duskGxTextureTimesTake(std::uint32_t*, std::uint16_t*) {}
