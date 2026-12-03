// Host test of runtime/screen_tape_scan.hpp: the images and buffers a
// recorded command run reads, in Citro3D's command format.
#include "../runtime/screen_tape_scan.hpp"
#include <cassert>
#include <cstdio>
#include <vector>
using namespace dusk::native;
namespace {
struct Run {
    std::vector<std::uint32_t> words;
    // As GPUCMD_Add: the first parameter, the header, the rest, padded.
    void add(std::uint32_t reg,std::vector<std::uint32_t> params,bool consecutive=false,std::uint32_t mask=0xf){
        words.push_back(params[0]);
        words.push_back(reg|(mask<<16)|(std::uint32_t(params.size()-1)<<20)|(consecutive?0x80000000u:0));
        for(std::size_t n=1;n<params.size();++n)words.push_back(params[n]);
        if(words.size()&1)words.push_back(0);
    }
    TapeReferences scan()const{return scanTapeReferences(words.data(),std::uint32_t(words.size()));}
};
constexpr std::uint32_t vram=0x18000000u;
// C3D_TexBind of unit 0: border, size, parameters, level range, address, as one consecutive write.
void bindUnit0(Run& r,std::uint32_t address){r.add(0x081,{0,0x00400040,0x2200,0,address>>3},true);r.add(0x08e,{0});}
// Citro3D's buffer binding: base, then format low/high and buffer 0 (offset, two words).
void buffers(Run& r,std::uint32_t offset){r.add(0x200,{vram>>3});r.add(0x201,{0x11,0x20000000,offset,0x543210,0x10000000},true);}
}
int main(){
    // A group can begin outside a relevant range and enter it. Exercise both
    // addressing modes, cut groups, masks, and the longest encodable span.
    const TapeRegion region{vram, vram + 0x10000};
    for (const bool consecutive : {false, true})
    for (unsigned reg = 0; reg <= 0x300; ++reg)
    for (const unsigned length : {1u, 2u, 9u, 256u}) {
        Run r;
        buffers(r, 0x40);
        std::vector<std::uint32_t> values(length);
        for (unsigned i = 0; i < length; ++i) values[i] = (reg << 16) + i * 128;
        r.add(reg, values, consecutive, (reg & 1) ? 0xf : 3);
        r.add(tapeRegDrawElements, {1});
        for (const auto cut : {0u, 1u, 4u}) {
            const auto n = std::uint32_t(r.words.size()) - cut;
            assert(scanTapeReferences(r.words.data(), n, &region, 1) ==
                   scanTapeReferences<true>(r.words.data(), n, &region, 1));
        }
    }
    std::puts("PASS HUD filtered/full reference scans: register ranges, consecutive groups, partial writes and truncation");
    {   // Two units and one image twice: their two bits; an indexed draw.
        Run r;bindUnit0(r,0x18200000);r.add(0x095,{0x18300000u>>3});bindUnit0(r,0x18200000);
        buffers(r,0x00100000);r.add(0x227,{0x80000000u|0x00100400});r.add(0x22f,{1});
        const auto s=r.scan();
        assert(s.imagesComplete&&s.buffersComplete&&s.imageWrites==3);
        assert(s.imageMask==(tapeImageBit(0x18200000)|tapeImageBit(0x18300000)));
        assert(s.draws==1&&s.lowestBuffer==vram+0x00100000&&s.highestBuffer==vram+0x00100400);
    }
    {   // An array draw reads no index buffer, whatever the index register holds.
        Run r;buffers(r,0x40);r.add(0x227,{0x80000000u|0x0f000000});r.add(0x22e,{1});
        const auto s=r.scan();
        assert(s.buffersComplete&&s.draws==1&&s.lowestBuffer==vram+0x40&&s.highestBuffer==vram+0x40);
    }
    {   // A buffer offset with no base in the run cannot be placed.
        Run r;r.add(0x201,{0x11,0,0x40,0,0},true);r.add(0x227,{0x80000000u});r.add(0x22f,{1});
        const auto s=r.scan();
        assert(!s.buffersComplete&&s.imagesComplete);
    }
    {   // An indexed draw with no index configuration in the run.
        Run r;buffers(r,0x40);r.add(0x22f,{1});
        assert(!r.scan().buffersComplete);
    }
    {   // A draw before any buffer binding reads what an earlier list bound.
        Run r;r.add(0x22e,{1});
        const auto s=r.scan();
        assert(!s.buffersComplete&&s.draws==1);
    }
    {   // Address registers written in part, cube faces, other command buffers.
        Run partial;partial.add(0x085,{0x18200000u>>3},false,0x3);assert(!partial.scan().imagesComplete&&partial.scan().buffersComplete);
        Run partialBase;partialBase.add(0x200,{vram>>3},false,0x1);partialBase.add(0x22e,{1});assert(!partialBase.scan().buffersComplete);
        // Alpha 26: a cube face's address is listed (a 2D texture does not
        // read it; the list only grows stricter).
        Run cube;cube.add(0x086,{0x18200000u>>3});
        assert(cube.scan().imagesComplete&&cube.scan().images.mayRead(0x18200000)&&!cube.scan().images.mayRead(0x18300000));
        Run jump;jump.add(0x23a,{0x18000000u>>3});assert(!jump.scan().imagesComplete&&!jump.scan().buffersComplete);
    }
    {   // A HUD run binds dozens of images: every one is in the mask.
        Run r;std::uint64_t expected=0;
        for(std::uint32_t n=0;n<90;++n){const std::uint32_t at=0x18200000u+n*0x800;r.add(0x095,{at>>3});expected|=tapeImageBit(at);}
        const auto s=r.scan();
        assert(s.imagesComplete&&s.imageWrites==90&&s.imageMask==expected);
        // More distinct images than the list holds: the mask answers.
        assert(!s.images.listed);
        for(std::uint32_t n=0;n<90;++n)assert(s.images.mayRead(0x18200000u+n*0x800));
    }
    {   // Alpha 26: the listed addresses answer exactly. An address that
        // shares a mask bit with a listed one is not "read".
        Run r;r.add(0x085,{0x18200000u>>3});r.add(0x095,{0x18400000u>>3});
        const auto s=r.scan();
        assert(s.images.listed&&s.images.count==2&&s.images.mayRead(0x18200000)&&s.images.mayRead(0x18400000));
        std::uint32_t twin=0;
        for(std::uint32_t at=0x18200080u;at<0x18a00000u&&!twin;at+=0x80)
            if(tapeImageBit(at)==tapeImageBit(0x18200000u)&&at!=0x18400000u)twin=at;
        assert(twin&&!s.images.mayRead(twin)&&(s.imageMask&tapeImageBit(twin)));
        // The same address bound twice is listed once.
        Run again;again.add(0x085,{0x18200000u>>3});again.add(0x085,{0x18200000u>>3});
        assert(again.scan().images.count==1&&again.scan().imageWrites==2);
    }
    {   // Alpha 26: every buffer start inside the named regions.
        const std::uint32_t vram=0x18000000;
        Run r;r.add(0x200,{vram>>3});r.add(0x203,{0x100});r.add(0x227,{0x200});r.add(0x22f,{1});
        const TapeRegion inside[1]{{vram,vram+0x1000}},outside[1]{{vram,vram+0x180}};
        assert(r.scan().buffersComplete&&!r.scan().buffersInRegions);
        assert(scanTapeReferences(r.words.data(),std::uint32_t(r.words.size()),inside,1).buffersInRegions);
        assert(!scanTapeReferences(r.words.data(),std::uint32_t(r.words.size()),outside,1).buffersInRegions);
    }
    {   // A run cut inside a command.
        Run r;bindUnit0(r,0x18200000);r.words.resize(4);
        const auto s=r.scan();
        assert(!s.imagesComplete&&!s.buffersComplete);
    }
    {   // Registers next to the address ones are not addresses.
        Run r;r.add(0x084,{0x18200000u>>3});r.add(0x096,{0x18200000u>>3});r.add(0x204,{0x12345678});r.add(0x226,{1});
        const auto s=r.scan();
        assert(s.imagesComplete&&s.buffersComplete&&s.imageMask==0&&s.draws==0);
    }
    std::puts("screen_tape_scan_test: 9 groups passed");
    return 0;
}
