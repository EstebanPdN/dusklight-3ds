// Decorrelate the interior cutout cards from the permanent outer silhouette.
// Work in authored space, welding position seams before classifying a card.
#pragma once
#include "model_lod_simplify.hpp"
#include "../../Source/platforms/3ds/runtime/gx_resident_cull.hpp"
#include <numeric>
#include <set>

namespace modellod {
inline std::vector<std::uint16_t> foliageRuns(const Mesh& mesh, const std::vector<std::uint16_t>& indices,
                                              const std::set<Vec3>& seams) {
    using namespace detail;
    std::vector<unsigned> parent(mesh.position.size());
    std::iota(parent.begin(),parent.end(),0);
    auto root=[&](unsigned v) {
        while (v!=parent[v]) v=parent[v]=parent[parent[v]];
        return v;
    };
    std::map<Vec3,unsigned> weld;
    for (unsigned v=0; v<parent.size(); ++v) parent[v]=weld.emplace(mesh.position[v],v).first->second;
    for (unsigned i=0; i<indices.size(); i+=3) {
        unsigned r=root(indices[i]);
        parent[root(indices[i+1])]=r;
        parent[root(indices[i+2])]=r;
    }
    struct Card {std::vector<unsigned> vertices; unsigned pivot{}; bool keep{};};
    std::map<unsigned,Card> cards;
    for (unsigned v=0; v<parent.size(); ++v) cards[root(v)].vertices.push_back(v);
    using Cell=std::array<int,3>;
    std::map<Cell,std::vector<unsigned>> cells;
    for (auto& [id,c] : cards) {
        Vec3 center{};
        for (auto v : c.vertices) {
            for (int k=0;k<3;++k) center[k]+=mesh.position[v][k]/c.vertices.size();
            c.keep |= seams.count(mesh.position[v])!=0;
        }
        auto nearest=[&](unsigned v){auto d=sub(mesh.position[v],center);return dot(d,d);};
        c.pivot=*std::min_element(c.vertices.begin(),c.vertices.end(),[&](auto a,auto b){return nearest(a)<nearest(b);});
        for(auto v:c.vertices) c.keep |= length(sub(mesh.position[v],mesh.position[c.pivot]))>480.;
        Cell cell{};
        for (int k=0;k<3;++k) cell[k]=int(std::floor(center[k]/900.));
        cells[cell].push_back(id);
    }
    // Keep directional support points in 26 directions, plus at least every
    // second interior card in authored order (density and texture variation).
    for (auto& [cell,members] : cells) {
        for(int x=-1;x<=1;++x) for(int y=-1;y<=1;++y) for(int z=-1;z<=1;++z) {
            if (!x&&!y&&!z) continue;
            double best=-1e100;
            unsigned outer=members.front();
            for (auto id : members) for (auto v : cards[id].vertices) {
                const auto& p=mesh.position[v];
                double d=x*p[0]+y*p[1]+z*p[2];
                if (d>best) {best=d;outer=id;}
            }
            cards[outer].keep=true;
        }
        for(unsigned i=0;i<members.size();i+=2) cards[members[i]].keep=true;
    }
    // The pivot must lie inside the smallest runtime culling block touched
    // by the card. The whole morph then stays inside all existing cull boxes.
    constexpr unsigned block=dusk::native::gx::resident_cull::orderedIndices;
    static_assert(dusk::native::gx::resident_cull::fineIndices%block==0 &&
                  dusk::native::gx::resident_cull::coarseIndices%block==0);
    for(unsigned i=0;i<indices.size();i+=block) {
        Vec3 lo=mesh.position[indices[i]], hi=lo;
        const unsigned end=std::min<unsigned>(i+block,indices.size());
        for(unsigned j=i;j<end;++j) for(int k=0;k<3;++k) {
            lo[k]=std::min(lo[k],mesh.position[indices[j]][k]);
            hi[k]=std::max(hi[k],mesh.position[indices[j]][k]);
        }
        for(unsigned j=i;j<end;j+=3) {
            auto& c=cards[root(indices[j])];
            for(int k=0;k<3;++k) c.keep |= mesh.position[c.pivot][k]<lo[k] || mesh.position[c.pivot][k]>hi[k];
        }
    }
    std::vector<std::uint16_t> result;
    for(unsigned i=0;i<indices.size();) {
        const unsigned start=i,id=root(indices[i]);
        while(i<indices.size() && root(indices[i])==id) i+=3;
        if (!cards[id].keep) {
            result.push_back(start/3);result.push_back((i-start)/3);result.push_back(cards[id].pivot);
        }
    }
    return result;
}
}
