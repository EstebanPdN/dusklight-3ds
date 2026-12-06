// Exhaustive occupancy masks for J3D's ten skin slots, through the production
// batching helper (with every bind, and without the repeated ones), the real
// GX processor and the worker's bank-delta decoder.
// The small model/math fixture supplies diagonal transforms and singular data.
//
// The native Link's matrix writer (J3DNativeLinkMatrices.h) is checked here
// too: for both matrix types it covers it must make the walk's bindings and
// XF loads, call for call and word for word, with the memo of matrix products
// it shares with the walk's helper, while both tables, the scale flags and the
// view change in place.
#include "../runtime/gx_bank_delta.hpp"
#include "../runtime/gx_compact_cache.hpp"
#include <dolphin/gx/GXCommandList.h>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <vector>

using namespace dusk::native::gx;

extern "C" void OSPanic(const char*, int, const char* message, ...) { throw std::runtime_error(message); }
extern "C" void DCFlushRange(void*, u32) {}
thread_local StaticGeometryHint dusk::native::gx::staticGeometryHint{};

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
    std::exit(1); \
} } while (false)

using Mtx = float[3][4];
using Mtx33 = float[3][3];
using MtxP = float (*)[4];
struct BigIndex {
    u8 bytes[2];
    operator u16() const {return u16(bytes[0])*256+bytes[1];}
};
#define BE(T) BigIndex
struct J3DModelData {
    unsigned getDrawMtxIndex(u16 i) const {return i/2;}
    unsigned getDrawMtxFlag(u16 i) const {return i%2;}
    unsigned getWEvlpMtxNum() const {return 8;}
    unsigned getJointNum() const {return 16;}
};
static CommandProcessor* processor;
static unsigned xfCalls,binds,concats;
// While set: every binding of the matrix array and every XF load, in order.
static std::vector<u32>* calls;
static void noteBind(std::vector<u32>& log,const void* table,unsigned count){
    const auto bits=std::uint64_t(reinterpret_cast<std::uintptr_t>(table));
    log.insert(log.end(),{0xffffffffu,u32(bits),u32(bits>>32),u32(count)});
}
static void noteXf(std::vector<u32>& log,u16 address,const u32* value,u32 count){
    log.insert(log.end(),{u32(address),count});log.insert(log.end(),value,value+count);
}
static struct {
    Mtx* bound{};
    void setModelDrawMtx(Mtx* table,unsigned size) {
        bound=table;++binds;
        if(calls)noteBind(*calls,table,size);
        CHECK(processor->bindArray(12,table,size*sizeof(Mtx),sizeof(Mtx),true));
    }
    Mtx& getModelDrawMtx(unsigned index) {return bound[index];}
} j3dSys;
void GXNativeLoadXf(u16 address,const u32* value,u32 count){
    ++xfCalls;if(calls)noteXf(*calls,address,value,count);
    CHECK(processor->writeXf(address,{value,count}));
}
void MTXConcat(MtxP a,MtxP b,MtxP dest){
    ++concats;
    for(int i=0;i<3;++i) for(int j=0;j<4;++j)
        dest[i][j]=a[i][0]*b[0][j]+a[i][1]*b[1][j]+a[i][2]*b[2][j]+(j==3?a[i][3]:0);
}
// The branch fixture supplies diagonal matrices and includes singular inputs.
void J3DPSCalcInverseTranspose(MtxP mtx, Mtx33& dst) {
    if(mtx[0][0]*mtx[1][1]*mtx[2][2]==0)return;
    for(int i=0;i<3;++i)dst[i][i]=1.f/mtx[i][i];
}
struct J3DDifferedTexMtx {
    static inline bool postOnly;
    static void load(const Mtx position) {
        if(postOnly){
            static const u32 post[12]={1,2,3,4,5,6,7,8,9,10,11,12};
            GXNativeLoadXf(0x500,post,12);
            return;
        }
        // Model both destination banks in loadExecute, with a slot-dependent
        // value so keeping a different bone would fail the comparison.
        u32 words[12];
        std::memcpy(words, position, sizeof(words));
        GXNativeLoadXf(4 * GX_TEXMTX0, words, 8);
        GXNativeLoadXf(0x500, words, 12);
    }
};
#include "../../../libs/JSystem/src/J3DGraphBase/J3DNativeSkinMatrixRuns.h"
#include "../../../libs/JSystem/src/J3DGraphBase/J3DNativeLinkMatrices.h"

void reference(const BigIndex* indices,int slots,const u8* scale,MtxP base,const J3DModelData& model,MtxP const (&tables)[2],SkinTextureLoads textures){
    for(int i=0;i<slots;++i){
        const u16 index=indices[i];if(index==0xffff)continue;
        const unsigned table=model.getDrawMtxFlag(index),draw=model.getDrawMtxIndex(index);
        j3dSys.setModelDrawMtx(reinterpret_cast<Mtx*>(tables[table]),table?8:16);
        Mtx position;MTXConcat(base,j3dSys.getModelDrawMtx(draw),position);
        if(textures.differed)J3DDifferedTexMtx::load(position);
        u32 pos[12];std::memcpy(pos,position,sizeof(pos));
        GXNativeLoadXf(12*i,pos,12);
        Mtx33 normal{};
        if(scale[draw]==1){for(int r=0;r<3;++r)for(int c=0;c<3;++c)normal[r][c]=position[r][c];}
        else J3DPSCalcInverseTranspose(position,normal);
        if(textures.normalToTexture){
            u32 texture[12]{};
            for(int row=0;row<3;++row)
                std::memcpy(texture+4*row,normal[row],3*sizeof(u32));
            GXNativeLoadXf(4*GX_TEXMTX0+12*i,texture,12);
        }
        u32 nrm[9];std::memcpy(nrm,normal,sizeof(nrm));
        GXNativeLoadXf(0x400+9*i,nrm,9);
    }
}
// The direct writer's output as the same log (the game's writes a packet's
// notes: J3DShapeMtx.cpp LinkNoteOut).
struct LinkRecordOut {
    std::vector<u32>& log;
    void bind(MtxP table,unsigned count){noteBind(log,table,count);}
    void xf(u16 address,const u32* words,u32 count){noteXf(log,address,words,count);}
    void differed(MtxP){CHECK(false);}
};
struct LinkMatrixCounts {unsigned groups,single,runs,slotBySlot,words,walkProducts,directProducts,planted;};
// J3DShapeMtxConcatView::load ('SMCV') and J3DShapeMtxMultiConcatView::load
// ('SMMC') on pipeline 0 without NBT, the LOD flag or differed texture
// matrices: `reference` is the per-slot code, loadSkinMatrixRuns the helper
// the walk takes for more than one slot while the runs are on.
LinkMatrixCounts linkMatrices(CommandProcessor& walk,Mtx* joints,Mtx* weights,Mtx& base,u8* scale,const J3DModelData& model,MtxP const (&tables)[2]){
    LinkMatrixCounts n{};
    std::uint32_t seed=0x1234567u;
    const auto pick=[&](unsigned below){seed=seed*1664525u+1013904223u;return unsigned((std::uint64_t(seed>>8)*below)>>24);};
    std::vector<u32> walked,direct;
    processor=&walk;j3dSys.bound=nullptr;
    for(unsigned round=0;round<60000;++round){
        // Both tables, the scale flags and the view change in place, as the
        // game's do between two packets, and sometimes not at all.
        if(pick(3)==0){const unsigned j=pick(8);joints[j][pick(3)][3]+=0.25f;if(pick(2))joints[j][pick(3)][pick(3)]+=0.5f;}
        if(pick(4)==0){const unsigned j=pick(8);weights[j][pick(3)][pick(4)]+=0.125f;}
        if(pick(5)==0)scale[pick(8)]^=1;
        if(pick(16)==0)base[pick(3)][3]+=0.125f;
        if(pick(64)==0)base[pick(3)][pick(3)]+=1.f;
        const bool one=pick(4)==0,runs=pick(4)!=0,repeat=pick(2)!=0,normalToTexture=pick(3)==0;
        const int slots=one?1:1+int(pick(10));
        BigIndex indices[10];
        for(int i=0;i<10;++i)indices[i]=!one&&pick(4)==0?BigIndex{{255,255}}:BigIndex{{0,u8(pick(16))}};
        const SkinTextureLoads textures{false,normalToTexture,false};
        const LinkMatrixInputs in{scale,base,&model,{tables[0],tables[1]},repeat,normalToTexture,runs};
        const bool helper=!one&&slots>1&&runs;
        const auto theWalk=[&]{
            walked.clear();calls=&walked;concats=0;
            if(helper)loadSkinMatrixRuns(indices,slots,scale,base,model,tables,repeat,textures);
            else reference(indices,slots,scale,base,model,tables,textures);
            calls=nullptr;n.walkProducts+=concats;
        };
        const auto theDirect=[&]{
            direct.clear();concats=0;
            LinkRecordOut out{direct};
            if(one)linkLoadConcatView(out,indices[0],in);
            else linkLoadMultiConcatView(out,indices,slots,in);
            n.directProducts+=concats;
        };
        // Either order: the memo of products is shared with the walk's helper.
        if(pick(2)){theDirect();theWalk();}else{theWalk();theDirect();}
        if(walked!=direct){
            std::size_t at=0;
            while(at<walked.size()&&at<direct.size()&&walked[at]==direct[at])++at;
            std::fprintf(stderr,"native Link matrices, round %u (%s, %d slots, runs %d, binds %d, normal to texture %d): word %zu of %zu/%zu, walk %08x direct %08x\n",
                round,one?"SMCV":"SMMC",slots,int(runs),int(repeat),int(normalToTexture),at,walked.size(),direct.size(),
                at<walked.size()?walked[at]:0u,at<direct.size()?direct[at]:0u);
        }
        CHECK(walked==direct);
        ++n.groups;n.words+=unsigned(direct.size());
        if(one)++n.single;else if(helper)++n.runs;else ++n.slotBySlot;
        // Negative control: one wrong bit in one matrix word is a difference.
        if(round%1000==0&&direct.size()>8){
            std::vector<u32> wrong=direct;
            wrong[wrong.size()-1-pick(8)]^=0x00010000u;
            CHECK(wrong!=walked);++n.planted;
        }
    }
    CHECK(n.single>1000&&n.runs>1000&&n.slotBySlot>1000&&n.planted>0);
    CHECK(n.directProducts<n.walkProducts);
    return n;
}
int main(){
    static Mtx joints[16]{},weights[8]{},base{{2,0,0,7},{0,3,0,-0.0f},{0,0,5,11}};
    for(unsigned i=0;i<16;++i)for(unsigned j=0;j<3;++j){
        joints[i][j][j]=float(i+j);
        if(i<8)weights[i][j][j]=float(i+j+4);
    }
    MtxP tables[2]{joints[0],weights[0]};
    u8 scale[16]{};
    for(unsigned i=0;i<16;++i)scale[i]=i%2;
    J3DModelData model;
    static CommandMemory memory;
    MemoryHandle handle;
    CHECK(memory.add({reinterpret_cast<const u8*>(joints),sizeof(joints)},handle));
    CHECK(memory.add({reinterpret_cast<const u8*>(weights),sizeof(weights)},handle));
    // Both modes of the helper: every bind as J3D makes it, and a repeated
    // bind of the table already bound left out (features::packetPaint).
    unsigned referenceProducts=0,reusedProducts=0;
    unsigned oldCalls=0,newCalls=0,oldWords=0,newWords=0,repeatedBinds=0,onceBinds=0;
    for(const auto textures:{SkinTextureLoads{false,false},SkinTextureLoads{false,true},
                             SkinTextureLoads{true,false},SkinTextureLoads{true,true},
                             SkinTextureLoads{true,false,true},SkinTextureLoads{true,true,true}})
    for(const bool repeat:{true,false}){
    J3DDifferedTexMtx::postOnly=textures.postMatrices;
    static CommandProcessor plainA(memory),fastA(memory),plainB(memory),fastB(memory);
    CommandProcessor& plain=repeat?plainA:plainB;CommandProcessor& fast=repeat?fastA:fastB;
    static u32 oldLog[512],newLog[512],tail[bankTailRunCapacity];
    plain.attachBankLog(oldLog);fast.attachBankLog(newLog);
    static CommandRegisters mirrorA,mirrorB;
    CommandRegisters& mirror=repeat?mirrorA:mirrorB;
    j3dSys.bound=nullptr; // each mode starts on fresh processors
    BigIndex groups[1024][10];
    for(unsigned m=0;m<1024;++m){
        for(unsigned i=0;i<10;++i)groups[m][i]=m>>i&1?BigIndex{{0,u8((i+m)%16)}}:BigIndex{{255,255}};
        for(int size=2;size<=10;++size){
            // Animate both source tables and the camera in place; keep the
            // neighbouring groups on one pose, as the paint traversal does.
            if(!(m%8) && size==2){
                joints[1][0][3]+=0.25f;weights[1][1][2]+=0.125f;
                scale[1]^=1;
            }
            if(!(m%32) && size==2)base[2][3]+=0.125f;
            processor=&plain;xfCalls=0;concats=0;plain.restartBankLog();
            reference(groups[m],size,scale,base,model,tables,textures);referenceProducts+=concats;oldCalls+=xfCalls;oldWords+=plain.bankStores().used;
            const auto before=j3dSys.bound;
            processor=&fast;xfCalls=0;concats=0;fast.restartBankLog();binds=0;
            loadSkinMatrixRuns(groups[m],size,scale,base,model,tables,repeat,textures);reusedProducts+=concats;newCalls+=xfCalls;newWords+=fast.bankStores().used;
            (repeat?repeatedBinds:onceBinds)+=binds;
            CHECK(before==j3dSys.bound);
            const auto difference=firstBankDifference(plain.registers(),fast.registers());
            if(difference!=bank_layout::words)
                std::fprintf(stderr,"mode %u mask %u slots %d word %zu (state epoch %zu): %u vs %u\n",
                    unsigned(textures.differed)*2+textures.normalToTexture,m,size,difference,offsetof(CommandRegisters,stateEpoch)/4,
                    bankWordsOf(plain.registers())[difference],bankWordsOf(fast.registers())[difference]);
            CHECK(difference==bank_layout::words);
            // Read through the final binding on both processors. Unlike a
            // raw comparison of private Binding objects this ignores padding.
            if (before) {
                CHECK(plain.loadIndexed(GX_LOAD_INDX_A, 0, 0xb080));
                CHECK(fast.loadIndexed(GX_LOAD_INDX_A, 0, 0xb080));
                CHECK(firstBankDifference(plain.registers(), fast.registers()) == bank_layout::words);
            }
            const auto& log=fast.bankStores();
            CHECK(applyBankDelta(mirror,newLog,log.used));
            CHECK(applyBankDelta(mirror,tail,copyBankTail(fast.registers(),log.grewValid,tail)));
            CHECK(firstBankDifference(mirror,fast.registers())==bank_layout::words);
        }
    }
    }
    CHECK(onceBinds<repeatedBinds);
    CHECK(reusedProducts < referenceProducts);
    static CommandProcessor linkWalk(memory);
    const LinkMatrixCounts link=linkMatrices(linkWalk,joints,weights,base,scale,model,tables);
    std::printf("View × joint products %u -> %u with animated source, scale and camera\n",referenceProducts,reusedProducts);
    std::printf("12 x 9216 palette cases: exact full banks, bindings and worker deltas. XF calls %u -> %u; bank-log words %u -> %u; "
                "matrix array binds %u, %u without the repeated ones\n",oldCalls,newCalls,oldWords,newWords,repeatedBinds,onceBinds);
    std::printf("Native Link matrix writer: %u groups (%u single, %u in runs, %u slot by slot), %u words of bindings and XF loads equal to the walk's "
                "call for call; products %u -> %u; %u planted wrong words caught\n",
                link.groups,link.single,link.runs,link.slotBySlot,link.words,link.walkProducts,link.directProducts,link.planted);
}
