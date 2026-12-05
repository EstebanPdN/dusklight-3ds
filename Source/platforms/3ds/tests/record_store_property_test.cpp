// Property test of the stored records of recstore (features.txt `recstore`,
// C3b of batch 1203; gx_command_draw.cpp NativeShapeRecord::splitRuns and
// ::partial, I-PICA-39). Run by Tools/3ds/test_record_store.py.
//
// The real gx_command_draw.cpp is compiled into this file, with the host
// stubs of gx_command_draw_test.cpp (its own main renamed): the GPU submits
// are captured as the multi-texture upload sees them (uniform rows, light
// and matrix counts, raster and material plans, vertex records, triangles).
// Every picture draws the list twice from the same registers: once fresh
// (no static hint: no record is read or made) and once as production does
// (the worker adapter: a record hit replays, a miss draws the list and
// records). Over random scenes, matrices and pool states:
// - RS-1 split records: a lit draw of 6-8 lights and 8-10 matrices that
//   does not fit one palette (drawPaletteSplit) is recorded run by run;
//   pictures then toggle each matrix's normal rows between proportional to
//   its position rows (3 palette rows) and not (6 rows) and move matrices
//   and lights. Every production submit equals the fresh one, word for word,
//   in order (a refused split draws fresh), and hits do happen.
// - RS-2 without the switch the same split lists are never replayed (the
//   lists previously refused are now stored).
// - RS-3 partial lists: a list whose middle batch never becomes resident
//   (its records are over a quarter of a 4 KiB pool) keeps its other
//   batches (NativeShapeRecord::partial) and replays them batch by batch,
//   equal to the fresh list; without the switch the list is drawn fresh
//   every picture.
// - RS-4 retained-verify.txt on: split samples are compared and none differs.
// Negative controls (`--control N`, each must report a counterexample):
// 1 run 0 does not check the later runs (built with DUSK_RECSTORE_CONTROL=1):
//   a run refused after run 0 drew leaves the picture without it;
// 2 the last run of every split record loses its last triangle after it is
//   recorded (the checker sees a wrong stored record).
#include <dolphin/os.h>
#include "../gx_command_draw.cpp"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wreturn-type"
#define main commandDrawFixtureMain
#include "gx_command_draw_test.cpp"
#undef main
#pragma clang diagnostic pop
#include <cstdlib>
#include <map>
#include <random>
#include <string>

namespace {
using Rng=std::mt19937;
float uniform(Rng& rng,float low,float high){return std::uniform_real_distribution<float>(low,high)(rng);}
unsigned below(Rng& rng,unsigned n){return std::uniform_int_distribution<unsigned>(0,n-1)(rng);}

// One submit as the GPU receives it: rows, plans, the 32-byte record each
// index reads, the indices.
struct Submit {
    RigidCapture rows;std::vector<std::byte> records;std::vector<u16> indices;bool replayed{};
};
std::vector<Submit> submits(const std::vector<RigidCapture>& rigid,const std::vector<NativeCapture>& native){
    std::vector<Submit> out;
    for(const auto& c:rigid){
        Submit s{c,{},c.indices,false};
        const auto* base=c.resident?static_cast<const std::byte*>(c.resident):c.records.data();
        assert(c.recordBytes==sizeof(CompactRigidVertexMT));
        for(auto index:c.indices){
            assert(c.resident||(index+1u)*sizeof(CompactRigidVertexMT)<=c.records.size());
            s.records.insert(s.records.end(),base+index*sizeof(CompactRigidVertexMT),base+(index+1)*sizeof(CompactRigidVertexMT));
        }
        out.push_back(std::move(s));
    }
    for(const auto& n:native){
        Submit s{n.rows,{},{n.indices,n.indices+n.indexCount},true};
        const auto* base=static_cast<const std::byte*>(n.vertices);
        for(auto index:s.indices)s.records.insert(s.records.end(),base+index*sizeof(CompactRigidVertexMT),base+(index+1)*sizeof(CompactRigidVertexMT));
        out.push_back(std::move(s));
    }
    std::sort(out.begin(),out.end(),[](const Submit& a,const Submit& b){return a.rows.order<b.rows.order;});
    return out;
}
// Null when production submitted exactly what the fresh draw submitted.
const char* difference(const std::vector<Submit>& fresh,const std::vector<Submit>& production){
    if(fresh.size()!=production.size())return "submit count";
    for(std::size_t n=0;n<fresh.size();++n){
        const auto& a=fresh[n];const auto& b=production[n];
        if(a.rows.rows.size()!=b.rows.rows.size()||
           std::memcmp(a.rows.rows.data(),b.rows.rows.data(),a.rows.rows.size()*sizeof(a.rows.rows[0])))return "uniform rows";
        if(a.rows.lights!=b.rows.lights||a.rows.matrices!=b.rows.matrices)return "light or matrix count";
        if(!dusk::native::sameRaster(a.rows.raster,b.rows.raster))return "raster plan";
        if(!sameMaterialPlan(a.rows.material,b.rows.material))return "material plan";
        if(a.indices!=b.indices)return "triangles";
        if(a.records!=b.records)return "vertex records";
    }
    return nullptr;
}

struct Fixture {
    CommandMemory& memory;CommandProcessor& processor;CommandStream& stream;
    StaticCompactCache& splitPool;StaticCompactCache& partialPool;
};
Fixture* fixture;
CommandDrawContext* drawContext;

// A lit, single-texture draw whose matrices may overflow one palette.
struct Scene {
    unsigned lights{};std::array<std::array<float,12>,10> position{};std::array<std::array<float,9>,10> normal{};
    std::array<bool,10> shared{};std::array<float,10> scale{};std::array<std::array<float,3>,8> light{};
};
void loadScene(const Scene& s){
    auto& stream=fixture->stream;
    GXSetChanCtrl(GX_COLOR0,GX_TRUE,GX_SRC_REG,GX_SRC_REG,GXLightID((1u<<s.lights)-1),GX_DF_CLAMP,GX_AF_SPOT);
    GXLightObj lamp;
    for(unsigned l=0;l<s.lights;++l){
        GXInitLightPos(&lamp,s.light[l][0],s.light[l][1],s.light[l][2]);GXInitLightDir(&lamp,.03f*l,-.2f,1);
        GXInitLightColor(&lamp,{u8(10+l*12),u8(70+l*17),u8(170-l*13),255});
        GXInitLightAttn(&lamp,.9f,.2f,.1f,1,.001f,.00001f);GXLoadLightObjImm(&lamp,GXLightID(1u<<l));
    }
    for(unsigned slot=0;slot<10;++slot){
        float nrm[12]{};
        for(unsigned r=0;r<3;++r)for(unsigned c=0;c<3;++c)
            nrm[4*r+c]=s.shared[slot]?s.scale[slot]*s.position[slot][4*r+c]:s.normal[slot][3*r+c];
        GXLoadPosMtxImm(s.position[slot].data(),GX_PNMTX0+slot*3);GXLoadNrmMtxImm(nrm,GX_PNMTX0+slot*3);
    }
    assert(stream.finish());
}
void randomMatrix(Rng& rng,Scene& s,unsigned slot){
    for(unsigned r=0;r<3;++r)for(unsigned c=0;c<3;++c)s.position[slot][4*r+c]=(r==c?1.f:0.f)+uniform(rng,-.3f,.3f);
    s.position[slot][3]=uniform(rng,-40,40);s.position[slot][7]=uniform(rng,-30,30);s.position[slot][11]=uniform(rng,-160,-90);
    for(auto& v:s.normal[slot])v=uniform(rng,-1,1);
    s.scale[slot]=uniform(rng,.5f,2);
}
Scene randomScene(Rng& rng){
    Scene s;s.lights=6+below(rng,3);
    for(unsigned slot=0;slot<10;++slot){randomMatrix(rng,s,slot);s.shared[slot]=below(rng,5)==0;}
    for(auto& l:s.light)l={uniform(rng,-200,200),uniform(rng,-100,100),uniform(rng,50,200)};
    return s;
}
// One picture's change: normal rows toggled between proportional and not,
// matrices moved, lights moved.
void advance(Rng& rng,Scene& s){
    for(unsigned slot=0;slot<10;++slot){
        if(below(rng,12)==0)s.shared[slot]=!s.shared[slot];
        s.position[slot][3]+=uniform(rng,-2,2);s.position[slot][11]+=uniform(rng,-2,2);
        if(below(rng,40)==0)randomMatrix(rng,s,slot);
    }
    for(auto& l:s.light)l[0]+=uniform(rng,-5,5);
}
// A static shape as J3D draws it: matrix indices in the list, position,
// normal and texture coordinate indexed (the static pool keeps only such
// records), the arrays native-endian.
struct Shape {std::vector<u8> list;std::vector<float> position,normal,uv;};
void vertex(Rng& rng,Shape& s,unsigned selector){
    const unsigned index=unsigned(s.position.size()/3);
    s.list.push_back(u8(selector));
    for(unsigned k=0;k<3;++k){s.list.push_back(u8(index>>8));s.list.push_back(u8(index));}
    s.position.insert(s.position.end(),{uniform(rng,-20,20),uniform(rng,-20,20),uniform(rng,-5,5)});
    s.normal.insert(s.normal.end(),{uniform(rng,-1,1),uniform(rng,-1,1),1});
    s.uv.insert(s.uv.end(),{uniform(rng,0,1),uniform(rng,0,1)});
}
// The shape's arrays registered as command memory while it draws.
struct Registered {
    std::array<MemoryHandle,3> handles{};
    explicit Registered(const Shape& s){
        unsigned n=0;
        for(const auto* v:{&s.position,&s.normal,&s.uv})
            assert(fixture->memory.add({reinterpret_cast<const u8*>(v->data()),v->size()*sizeof(float)},handles[n++]));
    }
    ~Registered(){for(auto h:handles)assert(fixture->memory.remove(h));}
};
void bindShape(const Shape& s){
    auto& processor=fixture->processor;
    assert(processor.bindArray(0,s.position.data(),u32(s.position.size()*4),12,true));
    assert(processor.bindArray(1,s.normal.data(),u32(s.normal.size()*4),12,true));
    assert(processor.bindArray(4,s.uv.data(),u32(s.uv.size()*4),8,true));
}
// Triangles over `matrices` of the ten slots: most name one matrix, some two or three.
Shape splitShape(Rng& rng){
    std::array<unsigned,10> slots{0,1,2,3,4,5,6,7,8,9};std::shuffle(slots.begin(),slots.end(),rng);
    const unsigned matrices=8+below(rng,3),triangles=6+below(rng,7);
    Shape s;s.list={u8(GX_TRIANGLES),0,u8(3*triangles)};
    for(unsigned t=0;t<triangles;++t){
        const unsigned main=slots[t<matrices?t:below(rng,matrices)];
        for(unsigned k=0;k<3;++k)vertex(rng,s,3*(below(rng,3)==0?slots[below(rng,matrices)]:main));
    }
    return s;
}
// Three batches; the middle one has more records than a quarter of the pool.
Shape partialShape(Rng& rng){
    Shape s;
    for(unsigned triangles:{2u,12u,3u}){
        s.list.insert(s.list.end(),{u8(GX_TRIANGLES),0,u8(3*triangles)});
        for(unsigned v=0;v<3*triangles;++v)vertex(rng,s,0);
        s.list.push_back(0); // NOP: the batches stay apart
    }
    return s;
}

struct Totals {
    unsigned pictures{},compared{},replayedSubmits{},freshSubmits{},splitPictures{},maxRuns{},splitVerified{};
    std::string counterexample;
};
// One picture: the fresh reference, then production; their submits compared.
void picture(const std::vector<u8>& list,std::uint32_t generation,StaticCompactCache& pool,Totals& t,int control){
    auto& processor=fixture->processor;
    pool.frameBegin();
    std::vector<RigidCapture> fresh;std::vector<NativeCapture> none;
    rigidCaptures=&fresh;nativeCaptures=&none;
    assert(arena.end()&&arena.begin());
    duskNativeStaticGeometry(0,nullptr);
    if(!processor.execute(list)){
        std::printf("fresh draw failed: command error %u, draw failure %s\n",unsigned(processor.error()),drawContext?drawContext->failure:"?");
        std::abort();
    }
    assert(none.empty());
    std::vector<RigidCapture> drawn;std::vector<NativeCapture> replayed;
    rigidCaptures=&drawn;nativeCaptures=&replayed;
    assert(arena.end()&&arena.begin());
    gxworker::QueuedShape queued{list.data(),unsigned(list.size()),generation};
    const auto same=retainedVerify.same;
    nativeWorkerAdapter().draw(queued,processor.registers(),processor.arrayBindings(),currentTargetExtent);
    rigidCaptures=nullptr;nativeCaptures=nullptr;
    const auto a=submits(fresh,{}),b=submits(drawn,replayed);
    ++t.pictures;++t.compared;t.replayedSubmits+=unsigned(replayed.size());t.freshSubmits+=unsigned(drawn.size());
    if(a.size()>1){++t.splitPictures;t.maxRuns=std::max(t.maxRuns,unsigned(a.size()));t.splitVerified+=unsigned(retainedVerify.same-same);}
    if(const char* why=difference(a,b);why&&t.counterexample.empty())
        t.counterexample=std::string(why)+" (picture "+std::to_string(t.pictures)+", fresh "+std::to_string(a.size())+
                         " submits, production "+std::to_string(b.size())+", "+std::to_string(replayed.size())+" replayed)";
    // Control 2: every split record's last run loses its last triangle.
    static std::map<const void*,bool> cut;
    if(control==2)for(auto& rec:nativeShapes)
        if(rec.valid&&rec.splitRuns&&rec.splitRun==rec.splitRuns-1u&&rec.indexCount>3&&!cut[rec.indices]){cut[rec.indices]=true;rec.indexCount-=3;}
}
void setStore(bool on){features::moreChosen[unsigned(features::More::recordStore)]=on;}
std::uint64_t splitRecords(){std::uint64_t n=0;for(const auto& rec:nativeShapes)n+=rec.valid&&rec.splitRuns;return n;}

Totals splitProperty(unsigned seed,unsigned scenes,unsigned pictures,bool store,int control){
    Rng rng(seed);Totals t;
    setStore(store);setStaticCompactCache(&fixture->splitPool);
    for(unsigned n=0;n<scenes;++n){
        auto scene=randomScene(rng);
        const auto shape=splitShape(rng);const Registered registered{shape};
        const std::uint32_t generation=1000+seed*1000+n;
        for(unsigned p=0;p<pictures;++p){loadScene(scene);bindShape(shape);picture(shape.list,generation,fixture->splitPool,t,control);advance(rng,scene);}
    }
    return t;
}
Totals partialProperty(unsigned seed,unsigned lists,unsigned pictures,bool store){
    Rng rng(seed);Totals t;
    setStore(store);setStaticCompactCache(&fixture->partialPool);
    Scene scene=randomScene(rng);scene.lights=1;
    for(unsigned n=0;n<lists;++n){
        const auto shape=partialShape(rng);const Registered registered{shape};
        const std::uint32_t generation=500000+seed*1000+n;
        for(unsigned p=0;p<pictures;++p){loadScene(scene);bindShape(shape);picture(shape.list,generation,fixture->partialPool,t,0);advance(rng,scene);}
    }
    return t;
}
}

int main(int argc,char** argv){
    int control=0;unsigned seed=1203;
    for(int i=1;i+1<argc;i+=2){
        if(!std::strcmp(argv[i],"--control"))control=std::atoi(argv[i+1]);
        else if(!std::strcmp(argv[i],"--seed"))seed=unsigned(std::strtoul(argv[i+1],nullptr,10));
    }
    if(control==1&&DUSK_RECSTORE_CONTROL!=1){std::puts("control 1 needs a build with DUSK_RECSTORE_CONTROL=1");return 2;}
    assert(arena.attach(storage)&&arena.begin());
    std::array<u8,96> image{};image[0]=1;image[3]=image[5]=8;image[24]=1;image[31]=32;TextureHandle handle{};GXTexObj object;
    assert(registerTexture(image,handle));
    CommandMemory memory;CommandProcessor processor(memory);u8 scratch[256];CommandStream stream(processor,scratch);assert(setCommandStream(&stream));
    GXInitTexObj(&object,image.data()+32,8,8,GX_TF_I8,GX_CLAMP,GX_CLAMP,GX_FALSE);GXLoadTexObj(&object,GX_TEXMAP0);
    // The raster words gx_command_draw_test.cpp's main starts from.
    assert(stream.finish()&&stream.writeBp(0x41,processor.registers().bp[0x41]|24));
    for(unsigned reg:{0x42u,0xf1u,0xf5u})assert(stream.writeBp(reg,0));
    alignas(32) static u8 commands[1024];GDLObj gd;GDInitGDLObj(&gd,commands,sizeof(commands));GDSetCurrent(&gd);
    GDSetGenMode2(1,1,1,0,GX_CULL_NONE);
    for(unsigned i=0;i<4;++i)GDSetTevSwapModeTable(static_cast<GXTevSwapSel>(i),GX_CH_RED,GX_CH_GREEN,GX_CH_BLUE,GX_CH_ALPHA);
    GDSetTevDirect(GX_TEVSTAGE0);
    const auto gdBytes=GDGetCurrOffset();GDSetCurrent(nullptr);assert(processor.execute({commands,gdBytes}));
    const float projection[]{.5f,0,.05f,0,0,.7f,-.1f,0,0,0,-1.01f,-10,0,0,-1,0};
    GXSetProjection(projection,GX_PERSPECTIVE);GXSetViewport(0,0,400,240,0,1);GXSetScissor(0,0,400,240);
    GXSetCullMode(GX_CULL_NONE);GXSetBlendMode(GX_BM_NONE,GX_BL_ONE,GX_BL_ZERO,GX_LO_COPY);
    GXSetZMode(GX_TRUE,GX_LEQUAL,GX_TRUE);GXSetZCompLoc(GX_TRUE);GXSetAlphaCompare(GX_ALWAYS,0,GX_AOP_AND,GX_ALWAYS,0);
    GXSetNumChans(1);
    GXSetChanCtrl(GX_ALPHA0,GX_FALSE,GX_SRC_REG,GX_SRC_REG,GX_LIGHT_NULL,GX_DF_NONE,GX_AF_NONE);
    GXSetChanMatColor(GX_COLOR0A0,{180,160,140,255});GXSetChanAmbColor(GX_COLOR0A0,{30,40,50,255});
    GXSetNumTexGens(1);GXSetTexCoordGen2(GX_TEXCOORD0,GX_TG_MTX2x4,GX_TG_TEX0,GX_IDENTITY,GX_FALSE,GX_PTIDENTITY);
    GXSetNumTevStages(1);GXSetTevOrder(GX_TEVSTAGE0,GX_TEXCOORD0,GX_TEXMAP0,GX_COLOR0A0);GXSetTevOp(GX_TEVSTAGE0,GX_MODULATE);
    GXClearVtxDesc();GXSetVtxDesc(GX_VA_PNMTXIDX,GX_DIRECT);GXSetVtxDesc(GX_VA_POS,GX_INDEX16);GXSetVtxDesc(GX_VA_NRM,GX_INDEX16);GXSetVtxDesc(GX_VA_TEX0,GX_INDEX16);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_POS,GX_POS_XYZ,GX_F32,0);GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_NRM,GX_NRM_XYZ,GX_F32,0);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_TEX0,GX_TEX_ST,GX_F32,0);
    GXSetCurrentMtx(GX_PNMTX0);
    assert(stream.finish()&&stream.writeBp(0xf1,0)&&stream.finish());
    static std::array<std::uint8_t,256*1024> splitBytes;static std::array<std::uint8_t,4096> partialBytes;
    static StaticCompactCache splitPool,partialPool;
    assert(splitPool.attach(splitBytes,true,[](void*,std::size_t){})&&partialPool.attach(partialBytes,true,[](void*,std::size_t){}));
    Fixture f{memory,processor,stream,splitPool,partialPool};fixture=&f;nativeReplayFixture=true;
    CommandDrawContext context;context.allowRigidGpu=true;drawContext=&context;
    processor.setSink([](const CommandDraw& draw,void* data){return drawGxCommand(draw,data);},&context);
    CommandProcessor listProcessor(memory);listProcessor.setSink(drawGxCommand,&context);setNativeListProcessor(&listProcessor);
    setImmediateDrawRecords(false);setPaletteSplit(true);
    constexpr unsigned scenes=300,pictures=10;
    int failures=0;
    if(control){
        // A negative control must find a counterexample.
        const auto t=splitProperty(seed,scenes,pictures,true,control);
        std::printf("control %d: %u pictures, %u replayed submits: %s\n",control,t.pictures,t.replayedSubmits,
                    t.counterexample.empty()?"no counterexample (control FAILED)":("counterexample: "+t.counterexample).c_str());
        return t.counterexample.empty()?1:0;
    }
    // RS-2 first (no records of the switch exist yet), then RS-1.
    const auto before=recStore;
    const auto off=splitProperty(seed,scenes,pictures,false,0);
    const auto offRecords=splitRecords();
    const auto on=splitProperty(seed,scenes,pictures,true,0);
    const auto after=recStore;
    std::printf("RS-1 split records: %u pictures (%u drawn as a palette split, up to %u runs), %u submits replayed, %u drawn; "
                "split recorded=%llu replayed=%llu refused=%llu lost=%llu: %s\n",
                on.pictures,on.splitPictures,on.maxRuns,on.replayedSubmits,on.freshSubmits,
                (unsigned long long)(after.splitRecorded-before.splitRecorded),(unsigned long long)(after.splitReplayed-before.splitReplayed),
                (unsigned long long)(after.splitRefused-before.splitRefused),(unsigned long long)(after.splitLost-before.splitLost),
                on.counterexample.empty()?"every submit equal to the fresh draw":on.counterexample.c_str());
    if(!on.counterexample.empty()||after.splitReplayed==before.splitReplayed||after.splitLost!=before.splitLost||!on.splitPictures)++failures;
    std::printf("RS-2 without the switch: %u pictures, %u submits replayed, %llu split records stored: %s\n",
                off.pictures,off.replayedSubmits,(unsigned long long)offRecords,
                off.counterexample.empty()?"every submit equal to the fresh draw":off.counterexample.c_str());
    if(!off.counterexample.empty()||offRecords||off.splitPictures!=on.splitPictures||off.replayedSubmits>=on.replayedSubmits)++failures;
    // RS-3 partial lists.
    const auto partialBefore=recStore;
    const auto partialOff=partialProperty(seed,40,6,false);
    const auto partialOn=partialProperty(seed,40,6,true);
    std::printf("RS-3 partial lists: with the switch %u of %u submits replayed (kept=%llu, lists=%llu), without %u: %s\n",
                partialOn.replayedSubmits,partialOn.replayedSubmits+partialOn.freshSubmits,
                (unsigned long long)(recStore.partialKept-partialBefore.partialKept),(unsigned long long)(recStore.partialLists-partialBefore.partialLists),
                partialOff.replayedSubmits,
                partialOn.counterexample.empty()&&partialOff.counterexample.empty()?"every submit equal to the fresh list":
                (partialOn.counterexample+partialOff.counterexample).c_str());
    if(!partialOn.counterexample.empty()||!partialOff.counterexample.empty()||partialOff.replayedSubmits||!partialOn.replayedSubmits)++failures;
    // RS-4 retained-verify.txt.
    auto& v=retainedVerify;
    v.kept=new RetainedProbe[2];v.now=v.kept+1;v.on=true;
    const auto verifyBefore=v;
    const auto verified=splitProperty(seed+1,4*scenes,pictures,true,0);
    std::printf("RS-4 retained-verify: %u pictures, samples %llu, same %llu (%u of a palette split), different %llu, refused %llu%s%s: %s\n",
                verified.pictures,(unsigned long long)(v.forced-verifyBefore.forced),(unsigned long long)(v.same-verifyBefore.same),verified.splitVerified,
                (unsigned long long)(v.different-verifyBefore.different),(unsigned long long)(v.refused-verifyBefore.refused),
                v.firstDifference?", first difference ":"",v.firstDifference?v.firstDifference:"",
                verified.counterexample.empty()?"every submit equal to the fresh draw":verified.counterexample.c_str());
    if(!verified.counterexample.empty()||v.different!=verifyBefore.different||!verified.splitVerified)++failures;
    v.on=false;
    setNativeListProcessor(nullptr);processor.setSink(nullptr);setStaticCompactCache(nullptr);nativeReplayFixture=false;
    assert(setCommandStream(nullptr));
    std::puts(failures?"FAIL recstore property":"PASS recstore property");
    return failures?1:0;
}
