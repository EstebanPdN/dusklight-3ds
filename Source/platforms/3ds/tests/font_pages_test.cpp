#include "../runtime/font_pages.hpp"
#include "../runtime/gx_state.hpp"
#include "../runtime/gpu_sync.hpp"
#include "../runtime/texture_gx.hpp"
#include <dolphin/os.h>
#include <array>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <stdexcept>
#include <vector>
namespace {OSThread record{};bool renderOwner=true;unsigned completions{},releases{};}
extern "C" OSThread* OSGetCurrentThread(){return &record;}
namespace dusk::native {
OSThread* platformGpuOwner(){return renderOwner?&record:nullptr;}
GpuCompletion platformCompleteGpu(std::uint64_t){++completions;return renderOwner?GpuCompletion::complete:GpuCompletion::wrongThread;}
bool releaseGxTexture(gx::TextureHandle){++releases;return true;}
}
using namespace dusk::native;
void put32(std::vector<std::uint8_t>& b,unsigned at,unsigned v){for(unsigned i=0;i<4;++i)b[at+i]=v>>(24-i*8);}
int main(){
    std::vector<std::uint8_t> gly(96);
    put32(gly,0,0x474c5931);put32(gly,4,gly.size());put32(gly,16,32);
    gly[27]=gly[29]=8;gly[23]=gly[25]=1;
    std::fill(gly.begin()+32,gly.begin()+64,0x7f);std::fill(gly.begin()+64,gly.end(),0x24);
    int fontA{},fontB{};std::array<unsigned char,64> object{};
    gx::initTextureObject(object.data(),gly.data()+32,8,8,0,0,0,0,false);
    gx::setTextureObjectLod(object.data(),1,1,0,0,0,0,0,0);
    assert(registerFontPage(&fontA,gly,0));assert(fontPageBytes()==64);
    assert(registerFontPage(&fontA,gly,0)&&fontPageBytes()==64);
    assert(registerFontPage(&fontB,gly,0)&&fontPageBytes()==64);
    gx::loadTextureObject(object.data(),0);gx::Texture texture{};
    assert(gx::textureBinding(0,texture)&&texture.width==8&&texture.height==8&&texture.immutablePixels);
    std::uint32_t token{};assert(gx::textureCommandToken(gly.data()+32,token));
    NativeTexturePlan plan{};assert(inspectNativeTexture(texture.bti,plan));
    std::vector<std::uint8_t> pixels(plan.outputBytes);assert(decodeNativeTexture(texture.bti,plan,pixels));
    assert(pixels[0]==0x77&&pixels[1]==0xff);
    assert(registerFontPage(&fontA,gly,1)&&fontPageBytes()==128);
    assert(!registerFontPage(&fontA,gly,2));
    assert(releaseFontPages(&fontA)&&fontPageBytes()==64&&releases==1);
    assert(gx::textureFromCommandToken(token,texture));
    renderOwner=false;assert(!releaseFontPages(&fontB)&&fontPageBytes()==64);
    renderOwner=true;assert(releaseFontPages(&fontB)&&fontPageBytes()==0&&releases==2);
    assert(!gx::textureFromCommandToken(token,texture));assert(!gx::textureBinding(0,texture));
    gx::destroyTextureObject(object.data());
    auto malformed=gly;put32(malformed,16,31);assert(!registerFontPage(&fontA,malformed,0));
    malformed=gly;put32(malformed,4,128);assert(!registerFontPage(&fontA,malformed,0));
    malformed=gly;malformed[21]=8;assert(!registerFontPage(&fontA,malformed,0));
    // Distinct edge intensities catch nearest-page bleed and incorrect GX tile strides.
    constexpr unsigned side = FontAtlas::pageSize, sheetBytes = side * side / 2;
    std::vector<std::uint8_t> sheets(32 + 9 * sheetBytes);
    put32(sheets, 0, 0x474c5931); put32(sheets, 4, sheets.size()); put32(sheets, 16, sheetBytes);
    sheets[13] = sheets[15] = 24; sheets[23] = sheets[25] = 5;
    sheets[27] = sheets[29] = side;
    for (unsigned i = 32; i < sheets.size(); ++i) sheets[i] = (i ^ (i >> 3) ^ (i >> 11)) & 255;
    auto* atlas = static_cast<std::uint8_t*>(registerFontAtlas(&fontA, sheets));
    assert(atlas && registerFontAtlas(&fontB, sheets) == atlas);
    assert(registerFontAtlas(&fontA, sheets) == atlas && fontPageBytes() == 131104);
    auto sample = [](const std::uint8_t* data, unsigned width, unsigned x, unsigned y) {
        const auto tile = (y / 8) * (width / 8) + x / 8;
        const auto byte = data[tile * 32 + (y % 8) * 4 + (x % 8) / 2];
        return (byte >> ((x % 2) ? 0 : 4)) & 15;
    };
    for (unsigned page = 0; page < 9; ++page) {
        for (int y = -8; y < 136; ++y) for (int x = -8; x < 136; ++x) {
            const auto* source = sheets.data() + 32 + page * sheetBytes;
            assert(sample(source, side, std::clamp(x, 0, 127), std::clamp(y, 0, 127)) ==
                   sample(atlas, FontAtlas::size, FontAtlas::pageX(page) + x, FontAtlas::pageY(page) + y));
        }
    }
    assert(gx::textureCommandToken(atlas, token));
    assert(releaseFontPages(&fontA) && gx::textureFromCommandToken(token, texture));
    assert(releaseFontPages(&fontB) && !gx::textureFromCommandToken(token, texture));
    assert(!registerFontAtlas(&fontA, gly) && fontPageBytes() == 0);
    sheets[23] = 6;
    assert(!registerFontAtlas(&fontA, sheets) && fontPageBytes() == 0);
    std::printf("Validated original page alias, tiled pixels, shared owners, bounds and completed-GPU release (%u completions)\n",completions);
}
