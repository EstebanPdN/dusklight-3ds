#pragma once
#ifdef __3DS__
#include <3ds/gpu/enums.h>
#else
#include <citro3d.h>
#endif

namespace dusk::native {
// Both emitters run inside the same command parser, signature filter and
// watchdog. The guard can reissue a draw while isolating a signature.
using IndexedDrawEmitter=void (*)(GPU_Primitive_t,int,int,const void*);
void guardedDrawElements(GPU_Primitive_t,int,int,const void*,IndexedDrawEmitter);
}
