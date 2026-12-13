// Host regression for the software lower-screen painter. Link lower_canvas,
// companion_view, companion_collect and companion_map.
#include "../runtime/companion_pages.hpp"
#include "../runtime/companion_view.hpp"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace dusk::companion;
using namespace dusk::companion::layout;
static std::vector<std::uint32_t> screen() {
    return {lower::pixels(), lower::pixels() + 320*240};
}
int main() {
    assert(lower::canvasReady());
    static std::uint8_t texture[48*48*4];
    for (unsigned i=0; i<sizeof texture; ++i) texture[i] = std::uint8_t(i*47 + i/113);
    static const lower::Image image{48,48,texture};
    auto& a=assets();
    a.cell=a.heartBase=image;
    a.icon=[](int) { return &image; };
    Snapshot s;
    s.ui.page=Page::items;
    s.clusterVisible=true;
    for (bool bound : {false,true}) {
        for (auto& b:s.button) b.bound=bound;
        drawDashboard(s);
        const auto frame=screen();
        // Compare the filled discs, including the rim. No glyphs in this fixture.
        for (int y=-20;y<=20;y++) for(int x=-20;x<=20;x++) {
            if (x*x+y*y>400) continue;
            const int at=(98+y)*320+294+x;
            assert(frame[at]==frame[at+58*320]);
        }
        const auto center=frame[98*320+294];
        assert((center>>16)<90 && (center&255)<80);
        assert((frame[98*320+274]>>16)>(bound?140u:75u));
    }
    const auto before=screen();
    int passes=0;
    bool more;
    do {
        lower::beginImageWarm();
        lower::setClip(WX0,WY0,WX1,WY1);
        drawCollectionPage(s);
        lower::clearClip();
        more=lower::endImageWarm();
        assert(screen()==before);
        assert(++passes<48);
    } while(more);
    assert(passes>1 && drawDashboard(s)==0);
    s.ui.page=Page::collection;
    drawDashboard(s);
    const auto warmed=screen();
    assert(warmed!=before);
    // Force a cold repaint after a published image is retired.
    lower::Image old{1,1,static_cast<std::uint8_t*>(std::malloc(4))};
    lower::freeImage(old);
    drawDashboard(s);
    assert(screen()==warmed);
    // An image cached under a narrow logical clip must expand correctly.
    lower::setScale(1);
    lower::clearClip();
    lower::clear(lower::rgba(0,0,0));
    lower::setClip(60,30,70,70);
    lower::drawImage(image,30,30,100,70);
    const auto narrow=screen();
    lower::clearClip();
    lower::drawImage(image,30,30,100,70);
    const auto full=screen();
    assert(full[40*320+39]!=narrow[40*320+39]);
    std::printf("Panel: matching rims, %d warm passes, cold and warm pixels equal.\n",passes);
}
