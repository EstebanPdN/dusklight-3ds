#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace dusk::native::gx {
// Preserve the order and winding of every non-degenerate triangle. Start a
// new run by repeating endpoints so the joining triangles have zero area.
// Returns zero if the destination cannot hold the strip.
inline std::size_t buildOrderedStrip(std::span<const std::uint16_t> triangles,std::span<std::uint16_t> output){
    if(triangles.size()%3)return 0;
    std::size_t used=0;
    for(std::size_t at=0;at<triangles.size();at+=3){
        const std::array tri{triangles[at],triangles[at+1],triangles[at+2]};
        if(tri[0]==tri[1]||tri[1]==tri[2]||tri[2]==tri[0])continue;
        unsigned next=3;
        if(used>=2){
            auto a=output[used-2],b=output[used-1];
            if(used&1)std::swap(a,b);
            for(unsigned k=0;k<3;++k)
                if(tri[k]==a&&tri[(k+1)%3]==b){next=(k+2)%3;break;}
        }
        if(next<3){
            if(used==output.size())return 0;
            output[used++]=tri[next];
            continue;
        }
        const std::size_t bridge=used?2+(used&1):0;
        if(output.size()-used<3+bridge)return 0;
        if(bridge){
            const auto end=output[used-1];
            output[used++]=end;
            output[used++]=tri[0];
            if(used&1)output[used++]=tri[0];
        }
        for(auto i:tri)output[used++]=i;
    }
    return used;
}
}
