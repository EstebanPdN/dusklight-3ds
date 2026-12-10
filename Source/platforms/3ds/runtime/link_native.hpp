#pragma once
// The native Link, milestone 1 (Build/pica/NATIVE-LINK-M1.md; perf_features.hpp
// `linknative`): a material packet of the player actor's models that has a
// packet tape is not walked through J3D and GX on the game thread.
//
// A packet tape (packet_tape.hpp) compares the NOTES of a packet's GX calls
// with what it kept. Until now the only way to get those notes was to run
// the packet's J3D code with the stream capturing: every texture load, list
// call, array binding, matrix load and shape went through its GX entry point,
// the stream's hooks and the capture. Here the same notes are written straight
// from J3D's data (J3DPacket.cpp J3DMatPacket::drawNativeLink, J3DShape.cpp
// nativeLinkDrawFast, J3DShapeMtx.cpp nativeLinkLoad): no GX call, no stream.
// The tape then treats them as it treats a capture's: references to what it
// kept, this picture's values in the record, one record for the packet, both
// register banks through the tape's own rules. Nothing downstream is new code.
//
// Exact by construction where it can be, proven where it cannot:
// - a tape is only ever made from a real walk, and it keeps the shape of that
//   walk's notes (which calls, which registers, how many words: the "form").
//   Direct notes of another form are a miss, whatever their values;
// - any difference the tape's comparison finds is a miss, as for a capture;
// - a miss, a case the direct notes do not cover, and a refusal all take the
//   captured walk in the same picture, from the J3D state the packet began
//   with: the picture is the walk's;
// - verify mode (link-native.txt `v`): the direct notes are built and kept,
//   nothing is shipped, the captured walk runs, and the two sets of notes,
//   the two record bodies and the two J3D states must be equal.
#include <cstdint>
#include <cstring>

namespace dusk::native::linknative {
// The capture's operations (gx_stream.hpp PacketOp; packet_tape.cpp asserts
// that the numbers are the same).
enum Op:std::uint32_t {opBp=1,opCp=3,opXf=4,opList=5,opBind=7,opDiff=10,opShape=11};
inline constexpr std::uint32_t formSeed = 0x811C9DC5u;
inline std::uint32_t formStep(std::uint32_t hash,std::uint32_t header,std::uint32_t detail){
    return (((hash^header)*16777619u)^detail)*16777619u;
}
inline std::uint32_t finishForm(std::uint32_t hash){return hash?hash:1;}
// Why a packet did not go the direct way (the periodic report names them).
enum class Fallback:std::uint8_t {
    none,
    // The packet or one of its shapes, from J3D's data.
    packetData,   // no material list, no shape, a model of another owner in the chain, over 1024 shapes
    instances,    // an instance batch (J3DNativeInstances.h)
    farSheen,     // the far sheen level of detail (GX calls of its own)
    cpuArrays,    // CPU skinning, or vertex arrays the CPU rewrote (generation 0)
    shapeData,    // no vertex setup or vertex data, a group without list, a shape without matrix
    pipeline,     // a CPU pipeline, NBT, the model's LOD flag
    differedMatrix, // texture matrices loaded with every position matrix (J3DDifferedTexMtx)
    matrixType,   // a shape matrix type the direct writer does not cover (billboards, the plain types)
    skinMerge,    // the skin palette merges this shape's groups (J3DNativeSkinPalette.h)
    texture,      // a texture the direct notes do not cover (a palette, an empty or unavailable one)
    notesFull,    // the notes did not fit
    count
};
inline constexpr const char* fallbackNames[unsigned(Fallback::count)]{
    "none","packet","instances","sheen","cpu arrays","shape","pipeline","differed matrix","matrix type","skin merge","texture","notes full"};

// The notes of one packet, in the capture's format: `op | words << 8`, then
// the operation's own words (gx_stream.hpp). Written by the game thread only.
struct Notes {
    std::uint32_t* words{};std::uint32_t capacity{},used{},ops{},shapes{};
    std::uint32_t formHash{formSeed};
    bool full{},trackForm{};
    std::uint32_t* take(std::uint32_t op,std::uint32_t count,std::uint32_t detail=0){
        if(capacity-used<count){full=true;return nullptr;}
        std::uint32_t* const at=words+used;
        const auto header=op|(count<<8);
        at[0]=header;used+=count;++ops;
        if(trackForm)formHash=formStep(formHash,header,detail);
        return at;
    }
    static void pointer(std::uint32_t* at,const void* value){
        const auto bits=std::uint64_t(reinterpret_cast<std::uintptr_t>(value));
        at[0]=std::uint32_t(bits);at[1]=std::uint32_t(bits>>32);
    }
    // CommandStream::writeBp, writeCp, writeXf, call and bindArray while a
    // tape's capture is open, each as the capture notes it.
    void bp(std::uint32_t reg,std::uint32_t value){if(auto* at=take(opBp,3,reg)){at[1]=reg;at[2]=value;}}
    void cp(std::uint32_t reg,std::uint32_t value){if(auto* at=take(opCp,3,reg)){at[1]=reg;at[2]=value;}}
    void xf(std::uint32_t address,const std::uint32_t* values,std::uint32_t count){
        if(auto* at=take(opXf,3+count,address)){at[1]=address;at[2]=count;std::memcpy(at+3,values,count*4);}
    }
    void list(const void* data,std::uint32_t size,bool differential){
        if(auto* at=take(differential?opDiff:opList,4,size)){pointer(at+1,data);at[3]=size;}
    }
    void bind(std::uint32_t slot,const void* data,std::uint32_t size,std::uint32_t stride,bool little){
        const auto binding=slot|(stride<<8)|(std::uint32_t(little)<<16);
        if(auto* at=take(opBind,5,binding)){at[1]=binding;pointer(at+2,data);at[4]=size;}
    }
    // tape::captureShape: the shape as it would be queued (gx_worker.hpp
    // QueuedShape, whole; its size is a multiple of four bytes).
    void shape(const void* queued,std::uint32_t bytes){
        if(auto* at=take(opShape,1+bytes/4)){std::memcpy(at+1,queued,bytes);++shapes;}
    }
};

enum class Mode:std::uint8_t {off,on,verify};
// What the end of a packet's direct notes came to.
enum class End:std::uint8_t {
    walk,        // a miss or a refusal: the caller puts J3D's state back and takes the captured walk
    shipped,     // the packet is done: its record is queued and both banks have it (or will, by the tape's rules)
    kept,        // verify mode: the notes are kept; the caller puts J3D's state back and takes the captured walk
    tapeVerify   // the tapes' own verify mode (packet-tape.txt v): the record ran on the scratch bank; the caller
                 // puts J3D's state back, runs the original code uncaptured and calls tape::verified()
};
}
