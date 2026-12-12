#include "../runtime/gx_state.hpp"
#include <array>
#include <cassert>
#include <cstdio>
#include <limits>
namespace gx=dusk::native::gx;
int main(){
    static std::array<std::array<std::uint8_t,64>,1024> images{};
    static std::array<std::array<std::uint8_t,64>,2048> objects{};
    std::array<gx::TextureHandle,1024> handles{};
    for(unsigned i=0;i<images.size();++i){
        auto& b=images[i];b[3]=8;b[5]=8;b[20]=1;b[21]=1;b[24]=1;b[31]=32;b[32]=i;
        assert(gx::registerTexture(b,handles[i]));
    }
    auto init=[&](unsigned n,unsigned image){
        gx::initTextureObject(objects[n].data(),images[image].data()+32,8,8,0,0,0,0,false,0);
    };
    for(unsigned n=0;n<objects.size();++n)init(n,n%images.size());
    gx::Texture actual;
    unsigned checks=0;
    // Full tables exceed both hint capacities; odd strides permute all entries.
    for(unsigned pass=0;pass<8;++pass)for(unsigned i=0;i<objects.size();++i){
        const unsigned n=(i*701+pass*107)%objects.size(),image=n%images.size();
        init(n,image);
        std::uint32_t token{};
        assert(gx::textureCommandToken(images[image].data()+32,token)&&token==(0x800000|handles[image]));
        assert(gx::queryTextureObject(objects[n].data(),actual));
        assert(actual.handle==handles[image]&&actual.image.data()==images[image].data()+32);
        assert(gx::textureFromCommandToken(0x800000|handles[image],actual));
        assert(actual.handle==handles[image]&&actual.bti.data()==images[image].data());
        gx::loadTextureObject(objects[n].data(),pass);
        assert(gx::textureBinding(pass,actual)&&actual.handle==handles[image]);
        ++checks;
    }
    // Destroyed-address hints, slot reuse, and stale binding generations.
    for(unsigned n=0;n<objects.size();n+=3){
        gx::loadTextureObject(objects[n].data(),0);
        gx::destroyTextureObject(objects[n].data());
        assert(!gx::queryTextureObject(objects[n].data(),actual));
        assert(!gx::textureBinding(0,actual));
        init(n,(n+17)%images.size());
        assert(!gx::textureBinding(0,actual));
        assert(gx::queryTextureObject(objects[n].data(),actual));
        assert(actual.handle==handles[(n+17)%images.size()]);++checks;
    }
    // Retired handles must fail even when their former slots are live again.
    for(unsigned i=0;i<images.size();i+=2){
        const auto stale=handles[i];assert(gx::unregisterTexture(stale));
        assert(!gx::textureFromCommandToken(0x800000|stale,actual));
        assert(gx::registerTexture(images[i],handles[i])&&handles[i]!=stale);
        assert(!gx::textureFromCommandToken(0x800000|stale,actual));
        assert(gx::textureFromCommandToken(0x800000|handles[i],actual));
        assert(actual.bti.data()==images[i].data());++checks;
    }
    gx::resetState();
    for(unsigned i=0;i<images.size();++i){
        assert(gx::textureFromCommandToken(0x800000|handles[i],actual));
        assert(actual.bti.data()==images[i].data());
    }
    for(auto& o:objects)gx::destroyTextureObject(o.data());
    // Destroyed objects free their slots for other addresses: a stage change
    // destroys whole models, and the next stage's objects live elsewhere.
    // The slots leaked until the table refused every new object (a model in
    // the eighth zone of a random test had none of its textures).
    {
        static std::array<std::array<std::uint8_t,64>,4096> fresh{};
        for(unsigned n=0;n<fresh.size();++n){
            gx::initTextureObject(fresh[n].data(),images[n%images.size()].data()+32,8,8,0,0,0,0,false,0);
            assert(gx::queryTextureObject(fresh[n].data(),actual));++checks;
        }
        for(auto& o:fresh)gx::destroyTextureObject(o.data());
    }
    for(auto h:handles)assert(gx::unregisterTexture(h));
    // A later registration can introduce an earlier first match for an image
    // identity previously known only as an alias. A hint must not change the
    // registry's established ordering in that case.
    gx::TextureHandle a,b,c;
    assert(gx::registerTexture(images[0],a));
    assert(gx::registerTexture(images[1],b));
    assert(gx::aliasTextureImage(b,images[2].data()+32));
    auto tokenMatches=[&](gx::TextureHandle expected){std::uint32_t token{};
        const bool found=gx::textureCommandToken(images[2].data()+32,token);
        assert(found==bool(expected));assert(token==(expected?0x800000|expected:0));
    };
    tokenMatches(b);
    init(0,2);assert(gx::queryTextureObject(objects[0].data(),actual)&&actual.handle==b);
    assert(gx::unregisterTexture(a));
    assert(gx::registerTexture(images[2],c));
    tokenMatches(c);
    init(0,2);assert(gx::queryTextureObject(objects[0].data(),actual)&&actual.handle==c);
    assert(gx::unregisterTexture(c));
    tokenMatches(b);
    init(0,2);assert(gx::queryTextureObject(objects[0].data(),actual)&&actual.handle==b);
    assert(gx::aliasTextureImage(b,images[3].data()+32));
    tokenMatches(0);
    init(0,2);assert(gx::queryTextureObject(objects[0].data(),actual)&&!actual.handle);
    init(0,3);assert(gx::queryTextureObject(objects[0].data(),actual)&&actual.handle==b);
    gx::initTextureObject(objects[0].data(),images[3].data()+32,4,8,0,0,0,0,false,0);
    assert(gx::queryTextureObject(objects[0].data(),actual)&&!actual.handle&&actual.width==4);
    gx::destroyTextureObject(objects[0].data());assert(gx::unregisterTexture(b));
    assert(!gx::queryTextureObject(nullptr,actual));
    assert(!gx::textureFromCommandToken(0x800000,actual));
    // Populate objects before their images exist. Move the alias, rebind
    // some of its old users to a second handle, and reclaim nonadjacent
    // records. The live image and the currently bound handle can differ.
    {
        auto check=[&](unsigned i,gx::TextureHandle handle){
            gx::TextureObjectFields f;
            assert(gx::textureObjectFields(objects[i].data(),f));
            assert(f.texture.handle==handle&&f.supported==bool(handle));
            assert(f.texture.image.empty()==!handle&&f.texture.bti.empty()==!handle);
            assert(f.texture.wrapS==1&&f.texture.wrapT==2&&f.texture.lodBias==.5f);
            ++checks;
        };
        auto prepare=[&](unsigned i,unsigned image){
            auto* object=objects[i].data();
            gx::initTextureObject(object,images[image].data()+32,8,8,0,1,2,0,false);
            gx::setTextureObjectLod(object,1,1,0,0,.5f,0,0,0);
        };
        for(unsigned i=0;i<objects.size();++i)prepare(i,2);
        assert(gx::registerTexture(images[0],a)&&gx::aliasTextureImage(a,images[2].data()+32));
        for(unsigned i=0;i<objects.size();++i)check(i,a);
        assert(gx::aliasTextureImage(a,images[3].data()+32));
        for(unsigned i=1;i<objects.size();i+=2)prepare(i,3);
        for(unsigned i=0;i<objects.size();i+=5)objects[i].fill(0);
        gx::textureObjectStorageLive=[](const void*){return true;};
        assert(gx::reclaimTextureObjects()==(objects.size()+4)/5);
        gx::textureObjectStorageLive=nullptr;
        for(unsigned i=0;i<objects.size();i+=5)prepare(i,2+(i&1));
        assert(gx::registerTexture(images[1],b)&&gx::aliasTextureImage(b,images[2].data()+32));
        for(unsigned i=0;i<objects.size();++i)check(i,(i&1)?a:b);
        assert(gx::unregisterTexture(a));
        for(unsigned i=0;i<objects.size();++i)check(i,(i&1)?0:b);
        assert(gx::aliasTextureImage(b,images[3].data()+32));
        for(unsigned i=0;i<objects.size();++i)check(i,b);
        assert(gx::unregisterTexture(b));
        for(unsigned i=0;i<objects.size();++i){check(i,0);gx::destroyTextureObject(objects[i].data());}
    }
    // The lookup indexes are kept up to date by every change (they are read
    // by two threads, so no lookup may rebuild them). Random registrations,
    // releases and aliases, with identities that two registrations share:
    // every answer must be the one a walk of the table gives.
    {
        constexpr unsigned pool=240;
        std::array<gx::TextureHandle,pool> live{};
        std::uint32_t seed=0x1234567u;
        auto next=[&]{seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed;};
        auto identity=[&](unsigned n){return static_cast<const void*>(images[n].data()+32);};
        auto walk=[&](const void* wanted)->gx::TextureHandle{
            for(std::size_t slot=0;slot<gx::textureRegistrationCapacity();++slot){
                gx::Texture t;
                if(gx::registeredTextureAt(slot,t)&&(t.image.data()==wanted||gx::textureAliasImage(t.handle)==wanted))return t.handle;
            }
            return 0;
        };
        auto check=[&](unsigned n){
            std::uint32_t token{};const auto expected=walk(identity(n));
            const bool found=gx::textureCommandToken(identity(n),token);
            assert(found==bool(expected)&&token==(expected?0x800000|std::uint32_t(expected):0));
            if(live[n]){assert(gx::textureFromCommandToken(0x800000|std::uint32_t(live[n]),actual)&&actual.bti.data()==images[n].data());}
            ++checks;
        };
        std::array<gx::TextureHandle,64> retired{};unsigned retiredCount=0;
        for(unsigned step=0;step<6000;++step){
            const unsigned n=next()%pool,kind=next()%8;
            if(!live[n]){assert(gx::registerTexture(images[n],live[n]));}
            else if(kind<3){retired[retiredCount++%retired.size()]=live[n];assert(gx::unregisterTexture(live[n]));live[n]=0;}
            else if(kind<6){
                // May be refused (another registration has the identity): the
                // answers must stay those of the table either way.
                (void)gx::aliasTextureImage(live[n],identity(next()%pool));
            }
            if(step%97==0)gx::compactTextureRegistry();
            check(n);for(unsigned k=0;k<12;++k)check(next()%pool);
            if(step%500==0)for(unsigned k=0;k<pool;++k)check(k);
            for(const auto handle:retired)if(handle)assert(!gx::textureFromCommandToken(0x800000|std::uint32_t(handle),actual));
        }
        for(unsigned k=0;k<pool;++k){check(k);if(live[k])assert(gx::unregisterTexture(live[k]));}
        gx::compactTextureRegistry();
        for(unsigned k=0;k<pool;++k){std::uint32_t token{};assert(!gx::textureCommandToken(identity(k),token));}
    }
    // Forward-only fixture reaches the production token boundary without
    // millions of registrations. Reinitializations cross the old shared limit.
    constexpr gx::TextureHandle lastId=0x7fffff;
    assert(gx::advanceTextureIdentityCountersForTest(lastId-1,lastId-8));
    assert(!gx::advanceTextureIdentityCountersForTest(lastId-2,lastId-8));
    for(unsigned n=0;n<32;++n){init(0,0);gx::destroyTextureObject(objects[0].data());}
    gx::TextureHandle edgeImage{},edgePalette{};
    assert(gx::registerTexture(images[0],edgeImage)&&edgeImage==lastId-1);
    std::array<std::uint8_t,96> indexed{};
    indexed[0]=8;indexed[3]=indexed[5]=8;indexed[8]=1;indexed[9]=1;
    indexed[11]=16;indexed[15]=64;indexed[20]=indexed[21]=1;indexed[24]=1;indexed[31]=32;
    assert(gx::registerTexture(indexed,edgePalette)&&edgePalette==lastId);
    std::uint32_t imageToken{},paletteToken{};
    assert(gx::textureCommandToken(images[0].data()+32,imageToken)&&imageToken==0xfffffe);
    assert(gx::paletteCommandToken(indexed.data()+64,paletteToken)&&paletteToken==0xffffff);
    assert(gx::textureFromCommandToken(imageToken,actual)&&actual.handle==edgeImage);
    assert(gx::textureFromCommandToken(paletteToken,actual)&&actual.handle==edgePalette);
    gx::initTlutObject(objects[1].data(),indexed.data()+64,1,16);
    gx::loadTlutObject(objects[1].data(),0);
    gx::initTextureObject(objects[0].data(),indexed.data()+32,8,8,8,0,0,0,true,0);
    gx::loadTextureObject(objects[0].data(),0);
    assert(gx::textureBinding(0,actual)&&actual.handle==edgePalette);
    // Reinitializing the same address invalidates the old binding generation.
    gx::initTextureObject(objects[0].data(),indexed.data()+32,8,8,8,0,0,0,true,0);
    assert(!gx::textureBinding(0,actual));
    gx::loadTextureObject(objects[0].data(),0);assert(gx::textureBinding(0,actual));
    assert(gx::unregisterTexture(edgePalette));
    assert(!gx::textureBinding(0,actual)&&!gx::textureFromCommandToken(paletteToken,actual));
    gx::resetState();
    gx::TextureHandle refused=123;
    assert(!gx::registerTexture(indexed,refused)&&!refused);
    assert(!gx::textureCommandToken(indexed.data()+32,paletteToken)&&!paletteToken);
    assert(!gx::paletteCommandToken(indexed.data()+64,paletteToken)&&!paletteToken);
    assert(gx::textureFromCommandToken(imageToken,actual)&&actual.handle==edgeImage);
    // The independent 64-bit generation counter also fails closed on wrap.
    assert(gx::advanceTextureIdentityCountersForTest(lastId+1,std::numeric_limits<std::uint64_t>::max()));
    init(0,0);gx::loadTextureObject(objects[0].data(),0);assert(gx::textureBinding(0,actual));
    init(0,0);assert(!gx::queryTextureObject(objects[0].data(),actual)&&!gx::textureBinding(0,actual));
    assert(gx::textureFromCommandToken(imageToken,actual)&&actual.handle==edgeImage);
    assert(gx::unregisterTexture(edgeImage));
    // Free slots/reset do not recycle stale image or TLUT display-list IDs.
    assert(!gx::registerTexture(images[1],refused)&&!refused);
    assert(!gx::textureFromCommandToken(imageToken,actual));
    assert(!gx::textureFromCommandToken(0xffffff,actual));
    for(std::size_t i=0;i<gx::textureRegistrationCapacity();++i)assert(!gx::registeredTextureAt(i,actual));
    gx::destroyTextureObject(objects[0].data());
    std::puts("PASS separate object generations and 23-bit image/TLUT boundary: atomic exhaustion, stale display-list IDs, bindings and slot reuse");
    std::printf("GX live lookup hints: %u collision/reuse/lifetime checks, full 1024/2048 tables passed\n",checks);
}
