#include "font_pages.hpp"
#include "gx_state.hpp"
#include "gpu_sync.hpp"
#include "../gx_texture_pica.hpp"
#include "texture_gx.hpp"
#include <dolphin/os.h>
#include <array>
#include <algorithm>
#include <cstdlib>
#include <cstring>
namespace dusk::native {
namespace {
struct Page {const void* image{};std::uint8_t* bti{};std::size_t bytes{};gx::TextureHandle handle{};unsigned references{};const void* atlasSource{};};
struct Borrower {const void* font{};Page* page{};};
std::array<Page,64> pages{};
std::array<Borrower,128> borrowers{};
std::size_t used{};
constexpr std::size_t budget=2*1024*1024;
unsigned half(const std::uint8_t* p){return (unsigned(p[0])<<8)|p[1];}
std::uint32_t word(const std::uint8_t* p){return (std::uint32_t(p[0])<<24)|(std::uint32_t(p[1])<<16)|(std::uint32_t(p[2])<<8)|p[3];}
bool owner(){return platformGpuOwner()&&platformGpuOwner()==OSGetCurrentThread();}
}
bool registerFontPage(const void* font,std::span<const std::uint8_t> gly1,unsigned page){
    // Alpha 15: the borrower table (this thread's own) is read before the
    // render owner is asked. JUTResFont asks at every page change of a text,
    // about ten times a picture in the village; with the second-core worker
    // on, asking meant drawing everything queued first (gx-overlap o1 run).
    if(!font||gly1.size()<32||word(gly1.data())!=0x474c5931||word(gly1.data()+4)!=gly1.size())return false;
    const auto width=half(gly1.data()+26),height=half(gly1.data()+28),format=half(gly1.data()+20);
    const std::size_t size=word(gly1.data()+16);
    if(!size||!width||!height||width>1024||height>1024||format>6||size>gly1.size()-32||page>=(gly1.size()-32)/size)return false;
    const auto* image=gly1.data()+32+page*size;
    Borrower* borrower=nullptr;
    for(auto& entry:borrowers){
        if(entry.font==font&&entry.page->image==image)return true;
        if(!entry.font&&!borrower)borrower=&entry;
    }
    if(!owner()||!borrower)return false;
    Page* slot=nullptr;
    for(auto& entry:pages){
        if(entry.image==image){
            if(entry.bytes!=size+32||half(entry.bti+2)!=width||half(entry.bti+4)!=height||entry.bti[0]!=format||std::memcmp(entry.bti+32,image,size))return false;
            *borrower={font,&entry};++entry.references;return true;
        }
        if(!entry.image&&!slot)slot=&entry;
    }
    if(!slot||size+32>budget-used)return false;
    auto* bti=static_cast<std::uint8_t*>(std::calloc(1,size+32));if(!bti)return false;
    bti[0]=format;bti[2]=width>>8;bti[3]=width;bti[4]=height>>8;bti[5]=height;
    bti[20]=bti[21]=1;bti[24]=1;bti[31]=32;
    std::memcpy(bti+32,image,size);
    NativeTexturePlan plan;gx::TextureHandle handle{};
    // This owns a private copy, never a mutable cache-font backing page.
    // Replacement retires the handle before its copied bytes are released.
    if(!inspectNativeTexture({bti,size+32},plan)||plan.sourceBytes!=size||!gx::registerTexture({bti,size+32},handle,true)){
        std::free(bti);return false;
    }
    if(!gx::aliasTextureImage(handle,image)){gx::unregisterTexture(handle);std::free(bti);return false;}
    *slot={image,bti,size+32,handle,1};*borrower={font,slot};used+=size+32;return true;
}
namespace {
unsigned i4Offset(unsigned width, unsigned x, unsigned y) {
    return ((y / 8) * (width / 8) + x / 8) * 32 + (y % 8) * 4 + (x % 8) / 2;
}

void packFontPage(std::uint8_t* atlas, const std::uint8_t* page, unsigned slot) {
    const unsigned ox = FontAtlas::pageX(slot), oy = FontAtlas::pageY(slot);
    constexpr int side = FontAtlas::pageSize, guard = FontAtlas::gutter;
    for (int y = -guard; y < side + guard; ++y) {
        const unsigned sy = std::clamp(y, 0, side - 1);
        for (int x = -guard; x < side + guard; x += 8) {
            auto* dst = atlas + i4Offset(FontAtlas::size, ox + x, oy + y);
            if (x >= 0 && x < side) {
                std::memcpy(dst, page + i4Offset(side, x, sy), 4);
            } else {
                const auto edge = page[i4Offset(side, x < 0 ? 0 : side - 1, sy)];
                std::memset(dst, (x < 0 ? edge >> 4 : edge & 15) * 17, 4);
            }
        }
    }
}
}

void* registerFontAtlas(const void* font, std::span<const std::uint8_t> gly1) {
    constexpr unsigned pageBytes = FontAtlas::pageSize * FontAtlas::pageSize / 2;
    constexpr unsigned bytes = 32 + FontAtlas::size * FontAtlas::size / 2;
    const auto* header = gly1.data();
    if (!font || gly1.size() != 32 + 9 * pageBytes ||
        word(header) != 0x474c5931 || word(header + 4) != gly1.size() ||
        word(header + 16) != pageBytes || half(header + 20) != 0 ||
        half(header + 26) != FontAtlas::pageSize || half(header + 28) != FontAtlas::pageSize)
        return nullptr;

    const unsigned cellWidth = half(header + 12), cellHeight = half(header + 14);
    const unsigned columns = half(header + 22), rows = half(header + 24);
    if (!cellWidth || !cellHeight || !columns || !rows ||
        columns * cellWidth > FontAtlas::pageSize || rows * cellHeight > FontAtlas::pageSize)
        return nullptr;

    Borrower* available = nullptr;
    for (auto& entry : borrowers) {
        if (entry.font == font && entry.page->atlasSource == header) return entry.page->bti + 32;
        if (!available && !entry.font) available = &entry;
    }
    if (!available || !owner()) return nullptr;
    Page* slot = nullptr;
    for (auto& page : pages) {
        if (page.atlasSource == header) {
            *available = {font, &page};
            ++page.references;
            return page.bti + 32;
        }
        if (!slot && !page.image) slot = &page;
    }
    if (!slot || bytes > budget - used) return nullptr;
    auto* bti = static_cast<std::uint8_t*>(std::calloc(1, bytes));
    if (!bti) return nullptr;
    bti[2] = bti[4] = FontAtlas::size >> 8;
    bti[20] = bti[21] = bti[24] = 1;
    bti[31] = 32;
    for (unsigned i = 0; i < 9; ++i)
        packFontPage(bti + 32, header + 32 + i * pageBytes, i);
    gx::TextureHandle handle{};
    if (!gx::registerTexture({bti, bytes}, handle, true)) {
        std::free(bti);
        return nullptr;
    }
    if (!gx::aliasTextureImage(handle, bti + 32)) {
        gx::unregisterTexture(handle);
        std::free(bti);
        return nullptr;
    }
    *slot = {bti + 32, bti, bytes, handle, 1, header};
    *available = {font, slot};
    used += bytes;
    return bti + 32;
}
bool releaseFontPages(const void* font){
    bool found=false;for(const auto& borrower:borrowers)found|=borrower.font==font;
    if(!found)return true;
    if(!owner()||platformCompleteGpu(500000000)!=GpuCompletion::complete)return false;
    for(auto& borrower:borrowers)if(borrower.font==font){
        auto& page=*borrower.page;borrower={};
        if(--page.references)continue;
        if(!releaseGxTexture(page.handle))return false;
        if(!gx::unregisterTexture(page.handle))return false;
        used-=page.bytes;std::free(page.bti);page={};
    }
    return true;
}
std::size_t fontPageBytes(){return used;}
}
