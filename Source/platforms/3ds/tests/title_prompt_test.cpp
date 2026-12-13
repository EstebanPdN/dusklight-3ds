#include "../runtime/title_prompt.hpp"
#include <cassert>
#include <vector>

int main() {
    using namespace dusk::native::title_prompt;
    for(int ms=0;ms<=3000;++ms)assert(opacity(ms/1000.0)==0);
    for(int ms=3001;ms<=3650;++ms)assert(opacity(ms/1000.0)>=opacity((ms-1)/1000.0));
    assert(opacity(3.325)==128 && opacity(3.65)==255);
    for(int cycle=0;cycle<10;++cycle) {
        const double t=delay+fadeDuration+period*cycle;
        assert(opacity(t)==255 && opacity(t+period/2)==158);
    }
    for (int sw : {1, 100, 120, 121, 198, 1024}) {
        for (int sh : {1, 16, 24, 236}) {
            const int w=widthFor(sw), h=heightFor(sw,sh), pitch=w+2*pad;
            assert(w<=120 && h>0 && h<=236);
            std::vector<std::uint8_t> source(sw*sh,255), ink(pitch*(h+2*pad)), shadow(ink.size());
            render(source.data(),sw,sh,ink.data(),shadow.data());
            for(int y=0;y<h+2*pad;++y) for(int x=0;x<pitch;++x) {
                assert(ink[y*pitch+x]==(x>=pad&&x<w+pad&&y>=pad&&y<h+pad?255:0));
                assert(shadow[y*pitch+x]<=128);
            }
        }
    }
    // One light texel and one dark per column pair, even when downsampled.
    std::uint8_t stripes[240], ink[124*5]{}, shade[124*5]{};
    for(int i=0;i<240;++i)stripes[i]=i%2?255:0;
    render(stripes,240,1,ink,shade);
    for(int x=2;x<122;++x)assert(ink[2*124+x]==128);
}
