#pragma once

#include "gx_fog.hpp"
#include "gx_gpu_geometry.hpp"
#include "gx_indirect.hpp"
#include "gx_raster_color.hpp"
#include "gx_vertex_transform.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

namespace dusk::native::gx {

// Preserve the CPU alpha-union geometry ABI. The persistent part is limited
// to indexed object-space inputs. The ordinary draw still plans material,
// fog and samplers, owns the texture scope and submits both alpha passes.
class RetainedIndirectMesh {
public:
    struct Vertex {
        std::array<float,3> position;
        std::array<float,2> uv;
        float alpha;
    };
    static constexpr unsigned maxVertices=256;
    enum class Result : std::uint8_t { hit, built, refused };

    Result get(const CommandDraw& draw,std::uint32_t generation,const void* list,unsigned batch,
               std::span<const Vertex>& out){
        out={};
        std::array<float,4> fractions;
        if(!generation||!list||!batch||draw.vertexCount>maxVertices||!draw.vertexCount||
           !format(draw.plan,fractions)||draw.vertices.size()!=draw.vertexCount*packedStride)return Result::refused;
        Entry* entry=nullptr;
        for(auto& candidate:entries){
            if(candidate.generation==generation&&candidate.list==list&&candidate.batch==batch){
                entry=&candidate;break;
            }
        }
        if(entry&&entry->matches(draw,fractions)){
            out={entry->vertices.data(),entry->count};
            return Result::hit;
        }
        if(!entry)entry=&entries[next++%entries.size()];
        entry->generation=0;
        if(!entry->build(draw,fractions))return Result::refused;
        entry->generation=generation;entry->list=list;entry->batch=batch;
        out={entry->vertices.data(),entry->count};
        return Result::built;
    }

private:
    static constexpr std::array<unsigned,4> attrs{GX_VA_POS,GX_VA_NRM,GX_VA_CLR0,GX_VA_TEX0};
    static constexpr std::array<unsigned,4> sizes{6,6,4,4};
    static constexpr unsigned packedStride=8;
    static bool format(const VertexDecodePlan& plan,std::array<float,4>& fractions){
        constexpr std::array<unsigned,4> types{GX_S16,GX_S16,GX_RGBA8,GX_S16};
        constexpr std::array<unsigned,4> components{3,3,1,2};
        if(plan.count!=attrs.size()||plan.stride!=packedStride)return false;
        for(unsigned i=0;i<attrs.size();++i){
            const auto& a=plan.attributes[i];
            if(a.attribute!=attrs[i]||a.offset!=2*i||a.packedSize!=2||a.descriptor!=GX_INDEX16||
               a.type!=types[i]||a.components!=components[i]||a.nbt3||
               a.scalarSize*a.components!=sizes[i]||!(a.scale>0&&a.scale<=1))return false;
            fractions[i]=a.scale;
        }
        return true;
    }

    struct Range {
        std::uint32_t offset;
        std::uint16_t start,bytes;
    };
    struct Source {
        VertexArrayView array;
        unsigned first,end;
    };
    struct Entry {
        const void* list{};
        std::uint32_t generation{};
        unsigned batch{},count{};
        std::array<float,4> fractions;
        std::array<Source,4> sources;
        std::array<Range,256> ranges;
        std::array<u8,maxVertices*packedStride> packed;
        std::array<u8,8192> sourceBytes;
        std::array<Vertex,maxVertices> vertices;

        bool matches(const CommandDraw& draw,const std::array<float,4>& scales)const{
            if(count!=draw.vertexCount||fractions!=scales||
               std::memcmp(packed.data(),draw.vertices.data(),draw.vertices.size()))return false;
            // Re-resolved original arrays, strides and endianness from this
            // list execution. Even a write without an archive generation
            // bump misses if it changes a referenced element.
            for(unsigned field=0;field<attrs.size();++field){
                const auto& expected=sources[field];const auto& actual=draw.arrays[attrs[field]];
                if(expected.array.stride!=actual.stride||expected.array.littleEndian!=actual.littleEndian||
                   expected.array.bytes.data()!=actual.bytes.data()||expected.array.bytes.size()!=actual.bytes.size())return false;
                for(unsigned k=expected.first;k<expected.end;++k){
                    const auto& range=ranges[k];
                    if(std::memcmp(sourceBytes.data()+range.start,actual.bytes.data()+range.offset,range.bytes))return false;
                }
            }
            return true;
        }
        bool build(const CommandDraw& draw,const std::array<float,4>& scales){
            unsigned rangeCount=0,byteCount=0;
            std::array<std::uint16_t,maxVertices> indices;
            for(unsigned field=0;field<attrs.size();++field){
                const auto& array=draw.arrays[attrs[field]];
                if(array.stride>255)return false; // The CP array stride is eight bits.
                for(unsigned i=0;i<draw.vertexCount;++i){
                    const auto* index=draw.vertices.data()+i*packedStride+2*field;
                    indices[i]=(unsigned(index[0])<<8)|index[1];
                }
                std::sort(indices.begin(),indices.begin()+draw.vertexCount);
                auto& source=sources[field];source={array,rangeCount,rangeCount};
                unsigned i=0;
                while(i<draw.vertexCount){
                    const unsigned first=indices[i++]*array.stride;
                    unsigned end=first+sizes[field];
                    while(i<draw.vertexCount&&indices[i]*array.stride<=end+4){
                        end=indices[i++]*array.stride+sizes[field];
                    }
                    const auto bytes=end-first;
                    if(rangeCount==ranges.size()||bytes>sourceBytes.size()-byteCount||end>array.bytes.size())return false;
                    ranges[rangeCount++]={first,std::uint16_t(byteCount),std::uint16_t(bytes)};
                    std::memcpy(sourceBytes.data()+byteCount,array.bytes.data()+first,bytes);
                    byteCount+=bytes;
                }
                source.end=rangeCount;
            }
            for(unsigned i=0;i<draw.vertexCount;++i){
                DecodedVertex decoded;
                if(!draw.vertex(i,decoded))return false;
                auto& v=vertices[i];
                std::copy_n(decoded.position,3,v.position.begin());
                std::copy_n(decoded.texcoord[0],2,v.uv.begin());
                v.alpha=decoded.color[0][3];
            }
            count=draw.vertexCount;fractions=scales;
            std::memcpy(packed.data(),draw.vertices.data(),draw.vertices.size());
            return true;
        }
    };
    std::array<Entry,3> entries;
    unsigned next{};
};

namespace indirect_cpu {
using Row=std::array<float,4>;
using Rows=std::array<Row,3>;

inline bool rowsAt(const CommandRegisters& bank,unsigned at,Rows& rows){
    for(auto& row:rows)for(float& value:row){
        if(!bank.xfValid[at])return false;
        value=std::bit_cast<float>(bank.xf[at++]);
        // All object inputs are signed 16-bit (or scaled down). This bound
        // also proves every intermediate of the old finite checks finite.
        if(!(std::abs(value)<=1e6f))return false;
    }
    return true;
}
inline float rowProduct(const Row& row,const std::array<float,3>& input){
    // transformVertex::product, including its initial +0 and order.
    float out=0;
    for(unsigned k=0;k<3;++k)out+=row[k]*input[k];
    return out+row[3];
}

struct Texgen {
    Rows rows{};
    bool identity{};
    bool prepare(const CommandRegisters& r,unsigned coordinate){
        if(coordinate>=4||!r.matrixIndexValid[0]||!r.xfValid[0x1040+coordinate]||!r.xfValid[0x1050+coordinate])return false;
        const auto gen=r.xf[0x1040+coordinate],post=r.xf[0x1050+coordinate];
        const unsigned matrix=(r.matrixIndex[0]>>(6+6*coordinate))&63,p=post&63;
        // TEX0 into an identity 2x4 matrix, then the original post rows.
        if((gen&0xff2)!=5u*128||(post&0x100)||matrix!=60)return false;
        identity=p==61;
        return identity||(p<=57&&p%3==0&&rowsAt(r,0x500+4*p,rows));
    }
    std::array<float,2> apply(const std::array<float,2>& uv)const{
        if(identity)return uv;
        const std::array<float,3> input{uv[0],uv[1],1};
        return {rowProduct(rows[0],input),rowProduct(rows[1],input)};
    }
};

// Exact base-level bilinear repeat for GX tiled I4. With a finite float
// inside the integer bound, truncation and subtraction give fmod(x,1)
// exactly in double. Power-of-two dimensions give the old repeat indices.
class RepeatI4 {
public:
    bool prepare(const Texture& t){
        if(t.format!=0||!t.immutablePixels||t.wrapS!=1||t.wrapT!=1||t.magFilter!=1||
           !std::has_single_bit(t.width)||!std::has_single_bit(t.height)||t.width<8||t.height<8||
           !validIndirectImage(t)||indirectVertexLod(t)!=0)return false;
        image=t.image.data();width=t.width;height=t.height;
        rowBytes=width*4;
        return true;
    }
    bool sameImage(const RepeatI4& other)const{return image==other.image&&width==other.width&&height==other.height;}
    bool sample(float u,float v,float& result)const{
        if(!(std::abs(u)<65536&&std::abs(v)<65536))return false;
        int ix,iy;float fx,fy;
        split(u,width,ix,fx);split(v,height,iy,fy);
        const unsigned left=unsigned(ix)&(width-1),right=unsigned(ix+1)&(width-1);
        const unsigned top=unsigned(iy)&(height-1),bottom=unsigned(iy+1)&(height-1);
        const float a=texel(left,top),b=texel(right,top),c=texel(left,bottom),d=texel(right,bottom);
        result=(a*(1-fx)+b*fx)*(1-fy)+(c*(1-fx)+d*fx)*fy;
        return true;
    }
private:
    static void split(float value,unsigned size,int& index,float& part){
        double remainder=double(value)-int(value);
        if(remainder<0)remainder+=1;
        const double pixel=remainder*size-.5;
        index=int(pixel);if(pixel<index)--index;
        part=float(pixel-index);
    }
    float texel(unsigned x,unsigned y)const{
        const auto byte=image[(y>>3)*rowBytes+(x>>3)*32+(y&7)*4+(x&7)/2];
        return float(((x&1)?byte&15:byte>>4)*17);
    }
    const u8* image{};
    unsigned width{},height{},rowBytes{};
};

struct DrawPlan {
    Rows modelView;
    std::array<Texgen,4> texgens;
    struct Warp {
        RepeatI4 sampler;
        const VertexIndirectEffect* effect{};
    };
    std::array<Warp,2> warps{};
    bool sharedWarp{};

    bool prepare(const CommandRegisters& r,const PicaMaterialPlan& material,
                 const std::array<const VertexIndirectEffect*,3>& effects,
                 const std::array<float,16>& projection){
        if(!r.matrixIndexValid[0]||material.projectiveTexture0)return false;
        const unsigned position=r.matrixIndex[0]&63;
        if(position>27||position%3||!rowsAt(r,4*position,modelView))return false;
        for(float value:projection)if(!(std::abs(value)<=1e6f))return false;
        for(unsigned unit=0;unit<2;++unit){
            if(!texgens[unit].prepare(r,material.textures[unit].coordinate))return false;
            auto& warp=warps[unit];warp.effect=effects[unit];
            if(warp.effect&&(!texgens[2+unit].prepare(r,warp.effect->coordinate)||!warp.sampler.prepare(warp.effect->source)))return false;
        }
        const auto* a=warps[0].effect;const auto* b=warps[1].effect;
        sharedWarp=a&&b&&a->coordinate==b->coordinate&&a->sourceScale==b->sourceScale&&warps[0].sampler.sameImage(warps[1].sampler);
        return a||b;
    }

    bool emit(std::span<const RetainedIndirectMesh::Vertex> input,std::span<GpuVertex> output,
              const std::array<float,16>& projection,const RasterColorPlan& color,const VertexFogPlan& fog,
              unsigned width,const std::array<Texture,3>& textures,const std::array<std::array<float,2>,3>& scales,
              bool fogInRed)const{
        if(input.size()!=output.size())return false;
        for(unsigned i=0;i<input.size();++i){
            const auto& source=input[i];auto& target=output[i];
            const std::array<float,3> view{
                rowProduct(modelView[0],source.position),rowProduct(modelView[1],source.position),rowProduct(modelView[2],source.position)};
            for(unsigned row=0;row<4;++row){
                float value=projection[row*4+3];
                for(unsigned k=0;k<3;++k)value+=projection[row*4+k]*view[k];
                target.position[row]=value;
            }
            target.color=color.material;target.color[3]=source.alpha;
            target.textureQ=1;
            target.texcoord[2]={};
            float sampled=0;
            for(unsigned unit=0;unit<2;++unit){
                auto uv=texgens[unit].apply(source.uv);
                const auto& warp=warps[unit];
                if(const auto* effect=warp.effect){
                    if(!unit||!sharedWarp){
                        const auto coordinate=texgens[2+unit].apply(source.uv);
                        if(!warp.sampler.sample(coordinate[0]*effect->sourceScale[0],coordinate[1]*effect->sourceScale[1],sampled))return false;
                    }
                    const unsigned dimensions[]{textures[unit].width,textures[unit].height};
                    for(unsigned axis=0;axis<2;++axis){
                        float texel=uv[axis]*effect->baseScale[axis];
                        for(unsigned c=0;c<3;++c)texel+=effect->matrix[axis][c]*(sampled-((effect->bias&(1u<<c))?128.f:0.f));
                        uv[axis]=texel/dimensions[axis];
                        if(!std::isfinite(uv[axis]))return false;
                    }
                }
                target.texcoord[unit]={uv[0]*scales[unit][0],1-uv[1]*scales[unit][1]};
            }
            if(fog.enabled){
                const float factor=evaluateVertexFog(fog,target.position,width,fogInRed);
                if(fogInRed)target.color[0]=factor;
                else target.texcoord[2]={(factor*255+.5f)/256,.5f};
            }
        }
        return true;
    }
};
} // namespace indirect_cpu
} // namespace dusk::native::gx
