#pragma once
#include "gx_resident_cull.hpp"
#include <cstring>

namespace dusk::native::gx::foliage_lod {
using resident_cull::Uniform;
using resident_cull::Runs;
using Point=std::array<float,3>;
inline Point position(const void* records,unsigned vertex) {
    Point p;
    std::memcpy(p.data(),static_cast<const std::byte*>(records)+32*vertex,12);
    return p;
}
// A baked card has radius <=480 around its pivot. Even its closest tip
// remains at full scale inside the 2000-unit protected neighborhood.
inline float scale(const Uniform* rows,const Point& p) {
    float d2=0;
    for(unsigned j=0;j<3;++j) {
        const auto& r=rows[j];
        const float x=r[0]*p[0]+r[1]*p[1]+r[2]*p[2]+r[3];
        d2+=x*x;
    }
    if (!(d2>2500.f*2500.f) || !std::isfinite(d2)) return 1;
    if (d2>=4100.f*4100.f) return 0;
    const float t=(4100.f-std::sqrt(d2))/1600.f;
    return t*t*(3-2*t);
}

// Visit contiguous ranges in authored draw order. Both the recipe and the
// frustum result are sorted; a cull boundary may bisect a card.
template<class Visit>
void walk(const Runs& visible,std::span<const std::uint16_t> recipe,Visit visit) {
    unsigned f=0;
    for(unsigned r=0;r<visible.size;++r) {
        unsigned i=visible.ranges[r].first;
        const unsigned end=i+visible.ranges[r].count;
        while(i<end) {
            while(f<recipe.size() && 3u*(recipe[f]+recipe[f+1])<=i) f+=3;
            const bool card=f<recipe.size() && recipe[f]*3u<=i;
            const unsigned next=std::min(end,card?3u*(recipe[f]+recipe[f+1]):
                                                    f<recipe.size()?3u*recipe[f]:end);
            visit(i,next,card?int(f/3):-1);
            i=next;
        }
    }
}
inline void shrink(void* dst,const void* src,std::span<const std::uint16_t> ids,const Point& pivot,float s) {
    for(auto v:ids) {
        auto p=position(src,v);
        for(unsigned j=0;j<3;++j) p[j]=pivot[j]+s*(p[j]-pivot[j]);
        std::memcpy(static_cast<std::byte*>(dst)+32*v,p.data(),12);
    }
}
}
