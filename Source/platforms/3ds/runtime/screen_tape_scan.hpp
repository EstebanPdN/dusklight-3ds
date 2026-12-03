#pragma once
#include <cstdint>
// Alpha 25: what a recorded PICA command run (a retained 2D screen,
// screen_tape_ctru.cpp) makes the GPU read from memory: the images of its
// texture units and the vertex and index buffers of its draws. A kept
// recording was dropped whenever any texture anywhere was retired, moved to
// VRAM or lost its spare storage, and whenever the resident index pool or the
// compact vertex cache of the 3D scene started again: in Faron Woods room 1
// (emulator) 1,247 of 1,281 HUD recordings followed such a drop, and every
// drop made the screen be drawn and recorded again. A recording whose words
// read none of the storages such an event freed, and buffers only in the
// retained screens' own geometry buffer, is still exact after it.
//
// The run is Citro3D's command format: a parameter word, then a header
// (register in bits 0-15, byte mask in 16-19, count of further parameters in
// 20-27, consecutive registers in 31), the further parameters, padded to an
// even count of words.
namespace dusk::native {
// One bit of a recording's image mask per physical image address (images
// start on 128-byte boundaries). Two addresses may share a bit: a mask only
// ever says "may read it", never "does not".
inline std::uint64_t tapeImageBit(std::uint32_t physical){return std::uint64_t(1)<<(((physical>>7)*0x9e3779b1u)>>26);}
// Alpha 26: the distinct image addresses themselves, up to this many. With
// the mask alone, a storage freed anywhere refused a recording whose images
// shared one of its 64 bits (a HUD screen binds 10 to 20 images: one event in
// four to six), and a refused queued replay left that screen out of its
// picture.
inline constexpr unsigned tapeImageListSize=32;
struct TapeImageList {
    std::uint64_t mask{};
    std::uint32_t at[tapeImageListSize]{};
    unsigned count{};
    bool listed{true}; // false: more distinct images than the list holds (the mask answers)
    bool operator==(const TapeImageList&) const = default;
    void add(std::uint32_t physical){
        mask|=tapeImageBit(physical);
        for(unsigned n=0;n<count;++n)if(at[n]==physical)return;
        if(count<tapeImageListSize)at[count++]=physical;else listed=false;
    }
    // The texture cache slot of each listed image when it was noted (-1: none),
    // for the replays to count as uses (gx_texture_pica.hpp gxTextureTouchSlot).
    std::int16_t slot[tapeImageListSize]{};
    const void* data[tapeImageListSize]{};
    // The words may read the image that starts at this physical address.
    bool mayRead(std::uint32_t physical)const{
        if(!(mask&tapeImageBit(physical)))return false;
        if(!listed)return true;
        for(unsigned n=0;n<count;++n)if(at[n]==physical)return true;
        return false;
    }
};
struct TapeReferences {
    // The images bound to units 0-2 (tapeImageBit of each address), and the
    // same addresses listed.
    std::uint64_t imageMask{};
    TapeImageList images{};
    unsigned imageWrites{};
    // False: a partial write of an address register, a jump to another
    // command buffer, or a command cut off at the end of the run (bits of
    // unknownWhy: 1, 2, 4). Alpha 26: a cube face address is listed as an
    // image the run may read (a 2D texture does not read it; listing it only
    // makes the check stricter).
    bool imagesComplete{true};
    unsigned unknownWhy{};
    // Physical byte addresses where the vertex and index buffers the draws
    // read start (the draws reserve them in one block: start addresses tell
    // the block).
    std::uint32_t lowestBuffer{0xffffffffu},highestBuffer{};
    unsigned draws{};
    // Alpha 26: every buffer start lies in one of the regions the caller
    // named (scanTapeReferences' last arguments); true with none named only
    // when there is no draw.
    bool buffersInRegions{true};
    // False: a draw whose buffers were bound before the run, a partial write
    // of a buffer register, a jump to another command buffer, a command cut
    // off at the end of the run.
    bool buffersComplete{true};
    bool operator==(const TapeReferences&) const = default;
};
inline constexpr std::uint32_t tapeRegTexture0=0x085,tapeRegTexture0Faces=0x086,tapeRegTexture0FacesEnd=0x08b,tapeRegTexture1=0x095,
    tapeRegTexture2=0x09d,tapeRegBufferBase=0x200,tapeRegBuffer0Offset=0x203,tapeRegBufferOffsetsEnd=0x203+3*12,
    tapeRegIndexConfig=0x227,tapeRegDrawArrays=0x22e,tapeRegDrawElements=0x22f,tapeRegCommandBuffers=0x238,tapeRegCommandBuffersEnd=0x23e;
// A physical address range [first, end) the buffers may lie in.
struct TapeRegion {std::uint32_t first{},end{};};
template<bool skipUnrelated = false>
inline TapeReferences scanTapeReferences(const std::uint32_t* run,std::uint32_t count,const TapeRegion* regions=nullptr,unsigned regionCount=0){
    TapeReferences out;
    bool baseKnown=false,indexKnown=false;
    std::uint32_t base=0,index=0,offsetsWritten=0;
    std::uint32_t offsets[12]{};
    auto buffer=[&](std::uint32_t offset){
        const std::uint32_t address=base+offset;
        if(address<out.lowestBuffer)out.lowestBuffer=address;
        if(address>out.highestBuffer)out.highestBuffer=address;
        bool inside=false;
        for(unsigned n=0;n<regionCount&&!inside;++n)inside=address>=regions[n].first&&address<regions[n].end;
        if(!inside)out.buffersInRegions=false;
    };
    auto draw=[&](bool elements){
        ++out.draws;
        // Buffers bound before the run: read from outside what it holds.
        if(!offsetsWritten||!baseKnown||(elements&&!indexKnown)){out.buffersComplete=out.buffersInRegions=false;return;}
        for(unsigned n=0;n<12;++n)if(offsetsWritten>>n&1u)buffer(offsets[n]);
        if(elements)buffer(index&0x0fffffffu);
    };
    auto write=[&](std::uint32_t reg,std::uint32_t value,bool whole){
        const bool image=reg==tapeRegTexture0||reg==tapeRegTexture1||reg==tapeRegTexture2;
        const bool offset=reg>=tapeRegBuffer0Offset&&reg<tapeRegBufferOffsetsEnd&&(reg-tapeRegBuffer0Offset)%3==0;
        const bool face=reg>=tapeRegTexture0Faces&&reg<tapeRegTexture0FacesEnd;
        if(image||face){
            if(!whole){out.imagesComplete=false;out.unknownWhy|=1;return;}
            out.imageMask|=tapeImageBit(value<<3);out.images.add(value<<3);++out.imageWrites;
        }
        else if(reg==tapeRegBufferBase||reg==tapeRegIndexConfig||offset){
            if(!whole){out.buffersComplete=false;return;}
            if(reg==tapeRegBufferBase){base=value<<3;baseKnown=true;}
            else if(reg==tapeRegIndexConfig){index=value;indexKnown=true;}
            else{const unsigned n=(reg-tapeRegBuffer0Offset)/3;offsets[n]=value&0x0fffffffu;offsetsWritten|=1u<<n;}
        }
        else if(reg==tapeRegDrawArrays)draw(false);
        else if(reg==tapeRegDrawElements)draw(true);
        else if(reg>=tapeRegCommandBuffers&&reg<tapeRegCommandBuffersEnd){out.imagesComplete=out.buffersComplete=false;out.unknownWhy|=2;}
    };
    std::uint32_t i=0;
    while(i+1<count){
        const std::uint32_t header=run[i+1];
        const std::uint32_t reg=header&0xffffu,extra=(header>>20)&0xffu;
        const bool whole=((header>>16)&0xfu)==0xfu,consecutive=header>>31;
        const std::uint32_t span=(2+extra+1)&~1u;
        if(span>count-i)break;
        if constexpr (skipUnrelated) {
            // Only the texture-address and geometry/command-buffer ranges can
            // affect the result. A consecutive group can start below either range.
            const auto last = consecutive ? reg + extra : reg;
            if (last < tapeRegTexture0 || (reg > tapeRegTexture2 && last < tapeRegBufferBase) ||
                reg >= tapeRegCommandBuffersEnd) {
                i += span;
                continue;
            }
        }
        write(reg,run[i],whole);
        for(std::uint32_t p=1;p<=extra;++p)write(consecutive?reg+p:reg,run[i+1+p],whole);
        i+=span;
    }
    if(i!=count){out.imagesComplete=out.buffersComplete=false;out.unknownWhy|=4;}
    return out;
}
}
