#pragma once
#include <cstdint>
namespace dusk::native::gx {
struct Texture; // gx_state.hpp
// Return false if no command stream is selected. Otherwise validate and update
// the same register bank used by J3D lists, or fail explicitly through OSPanic.
bool commandProjection(const float* matrix,unsigned type);
bool commandViewport(float x,float y,float width,float height,float nearZ,float farZ);
bool commandPositionMatrix(const float* matrix,std::uint32_t id);
bool commandNormalMatrix(const float* matrix,std::uint32_t id);
bool commandTextureMatrix(const float* matrix,std::uint32_t id,unsigned type);
bool commandCurrentMatrix(std::uint32_t id);
bool commandScissor(std::uint32_t x,std::uint32_t y,std::uint32_t width,std::uint32_t height);
bool commandBlend(unsigned mode,unsigned source,unsigned destination,unsigned logic);
bool commandDepth(unsigned enabled,unsigned compare,unsigned write);
bool commandAlpha(unsigned compare0,std::uint8_t ref0,unsigned op,unsigned compare1,std::uint8_t ref1);
bool commandCull(unsigned mode);
bool commandZLocation(unsigned beforeTexture);
bool commandLineWidth(std::uint8_t width,unsigned offsets);
// Typed resource objects are shared by both draw paths. Finish earlier stream
// bytes before changing object/map lifetimes; this does not emulate BP pointers.
void finishCommandBoundary(const char* call);
void commandTextureBinding(unsigned unit);
// The same, with textureBinding(unit) already asked by the caller (`bound`
// its answer, `texture` the binding): nothing between the two changes it.
void commandTextureBinding(unsigned unit,const Texture& texture,bool bound);
// The native Link (link_native.hpp): GXLoadTexObj(object,unit) without the
// stream. The object becomes the unit's binding (loadTextureObject, as the
// call does), and `writes` gets the five BP writes commandTextureBinding
// gives the stream, in its order, as register/value pairs. False, with the
// binding made and nothing written, for what those five writes do not cover:
// a texture that is not available, a palette texture (three more writes), a
// filter GX does not have. The caller then makes the real call.
bool directTextureBinding(void* object,unsigned unit,std::uint32_t writes[10]);
// Game policy (see CommandDrawContext::skipUnsupportedDraws): a texture object
// whose image this port never retained leaves its unit without an image, so
// the draws that sample it are left out and counted instead of ending the game.
inline bool commandSkipUnavailableTextures{};
}
