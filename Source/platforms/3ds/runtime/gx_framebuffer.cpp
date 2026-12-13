#include "gx_framebuffer.hpp"
#include "gx_front.hpp"
#include "alpha_interval_target.hpp"
#include "gx_worker_sync.hpp"
#include "../gx_pica.hpp"
#if defined(__3DS__)
#include "bootstrap.hpp"
#endif
#include <array>
#include <cstring>
namespace dusk::native {
namespace {
struct Surface {FramebufferHandle handle{};gx::TargetExtent extent{};};
Surface mainSurface{},*active{};
Surface* sceneSurface=&mainSurface;
Surface* previousDepth=&mainSurface;
#if defined(__3DS__)
Surface reducedSurface{};
// The producer needs the final HUD extent as soon as the composite is
// queued. The GPU owner keeps the world binding through the earlier jobs.
Surface* renderedScene=&mainSurface;
Surface* renderedActive{};
bool reduceScene{},reducedUnavailable{},sceneSelected{};
unsigned sceneCompositesQueued{};
#endif
std::array<Surface,8> surfaces{};
std::size_t usedBytes{};
bool inFrame{};
bool pendingClear{};
std::uint32_t clearColor{},clearDepth{};
constexpr std::size_t budget=4*1024*1024;
// Every function below that changes or clears the target, or asks whether a
// draw is in the middle of its passes (alphaIntervalCopySafe), starts with
// this: the shapes queued for the second-core worker were issued for the
// target as it is, and the answer belongs to the thread that draws them.
void settle(){syncGxWorker();}
bool bind(Surface& s){
    settle();
    if(!alphaIntervalCopySafe()||!s.handle||!s.extent.valid()||!platformBindFramebuffer(s.handle))return false;
    active=&s;gx::currentTargetExtent=s.extent;
#if defined(__3DS__)
    renderedActive=&s;
#endif
    return true;
}
bool beginOffscreen(Surface& s){
    // Clear takes an explicit handle and flushes prior geometry before its
    // fill. Keep the previous active target/extent on either failure, so a
    // failed create cannot leave it paired with the previous raster state.
    return platformClearFramebuffer(s.handle,0,0)&&bind(s);
}
}
bool initializeFramebuffers(FramebufferHandle main,unsigned width,unsigned height){
    if(!alphaIntervalCopySafe()||mainSurface.handle||!main)return false;
    gx::TargetExtent extent{width,height,width,height};
    if(!extent.valid())return false;
    mainSurface={main,extent};return true;
}
namespace {
// The size really changes (or the main surface is not bound): with the GPU on
// this thread. The shared-state audit takes it as a barrier (settle() first).
[[gnu::noinline]] bool configureMainFramebufferSynced(unsigned width,unsigned height){
    settle();
    auto extent=sceneSurface->extent;extent.logicalWidth=width;extent.logicalHeight=height;
    if(!alphaIntervalCopySafe()||!sceneSurface->handle||!extent.valid()||(active&&active!=sceneSurface))return false;
    sceneSurface->extent=extent;if(active==sceneSurface)gx::currentTargetExtent=extent;
    mainSurface.extent.logicalWidth=width;mainSurface.extent.logicalHeight=height;
    return true;
}
}
bool configureMainFramebuffer(unsigned width,unsigned height){
    // Alpha 15: JUTVideo::setRenderMode commits the same mode again at the
    // end of every draw phase (mDoGph_AfterOfDraw -> VIFlush). The same size
    // on the bound main surface changes nothing, so it needs no sync: as one
    // it handed the worker's unfinished picture back to the game thread in
    // every picture (gx-overlap o2, village: 7-63 shapes, up to 25 ms a
    // picture inside the draw phase). The surface and the binding are this
    // thread's own (written only after settle()).
    if(sceneSurface->handle&&sceneSurface->extent.logicalWidth==width&&sceneSurface->extent.logicalHeight==height&&
       (!active||(active==sceneSurface&&!std::memcmp(&gx::currentTargetExtent,&sceneSurface->extent,sizeof(sceneSurface->extent)))))
        return true;
    return configureMainFramebufferSynced(width,height);
}
bool beginFramebufferFrame(){
    if(inFrame||!bind(*previousDepth))return false;
    sceneSurface=previousDepth;
#if defined(__3DS__)
    renderedScene=previousDepth;
    sceneSelected=false;
#endif
    inFrame=true;return true;
}
#if defined(__3DS__)
void requestReducedScene(bool enabled){reduceScene=enabled;}
bool reducedSceneRequested(){return reduceScene&&!reducedUnavailable;}
namespace {
[[gnu::noinline]] bool selectFramebufferSceneSynced(bool eligible){
    settle();
    auto* selected=&mainSurface;
    if(reduceScene&&eligible&&!alphaIntervalTargets.enabled&&!reducedUnavailable){
        if(!reducedSurface.handle){
            if(prepareSceneScaleCopy())reducedSurface.handle=platformCreateFramebuffer(320,192);
            reducedUnavailable=!reducedSurface.handle;
        }
        if(reducedSurface.handle){
            reducedSurface.extent={mainSurface.extent.logicalWidth,mainSurface.extent.logicalHeight,320,192};
            selected=&reducedSurface;
        }
    }
    if(selected!=sceneSurface){
        if(!bind(*selected))return false;
        sceneSurface=selected;
    }
    previousDepth=selected;
    renderedScene=selected;
    sceneSelected=true;
    return true;
}
}
bool selectFramebufferScene(bool eligible){
    if(!eligible&&sceneSurface==&mainSurface){sceneSelected=true;return true;}
    return selectFramebufferSceneSynced(eligible);
}
namespace {
bool compositeOnRenderOwner(){
    if(renderedScene!=&reducedSurface||renderedActive!=renderedScene||
       !compositeSceneScale(renderedScene->handle,mainSurface.handle))return false;
    renderedActive=renderedScene=&mainSurface;
    return true;
}
[[gnu::noinline]] bool compositeSynchronously(){
    settle();
    return compositeOnRenderOwner();
}
}
void runFramebufferSceneComposite(){
    if(!compositeOnRenderOwner())fatal("Native queued scene composition failed");
}
bool composeFramebufferScene(){
    if(sceneSurface==&mainSurface)return true;
    front::claimFrontEnd(front::EndCause::gpu);
    if(!inFrame||active!=sceneSurface)return false;
    const unsigned boundary=0;
    if(queueGxJob(gxJobSceneComposite,&boundary,sizeof(boundary)))++sceneCompositesQueued;
    else if(!compositeSynchronously())return false;
    active=sceneSurface=&mainSurface;
    gx::currentTargetExtent=mainSurface.extent;
    return true;
}
bool lastSceneWasReduced(){return sceneSelected&&previousDepth==&reducedSurface;}
unsigned sceneScaleQueuedPictures(){return sceneCompositesQueued;}
#endif
bool beginFramebufferRender(){
    settle();
    if(!alphaIntervalCopySafe()||!inFrame||active!=sceneSurface)return false;
    if(pendingClear){
        if(!platformClearFramebuffer(sceneSurface->handle,clearColor,clearDepth))return false;
        pendingClear=false;
    }
    return true;
}
bool clearFramebufferForRender(std::uint32_t color,std::uint32_t depth){
    settle();
    if(!alphaIntervalCopySafe()||!inFrame||active!=sceneSurface)return false;
    // JFW explicitly clears the entire main EFB before new drawing. Its latest
    // clear replaces an earlier GXCopyDisp clear; submitting both is redundant.
    pendingClear=true;clearColor=color;clearDepth=depth;
    return beginFramebufferRender();
}
bool endFramebufferFrame(){
    settle();
#if defined(__3DS__)
    if(inFrame&&!sceneSelected&&active==&reducedSurface){
        if(!bind(mainSurface))return false;
        renderedScene=sceneSurface=&mainSurface;
    }
#endif
    if(!alphaIntervalCopySafe()||!inFrame||active!=&mainSurface)return false;
    inFrame=false;active=nullptr;
#if defined(__3DS__)
    renderedActive=nullptr;
#endif
    return true;
}
bool beginOffscreenFramebuffer(unsigned width,unsigned height){
    settle();
    if(!alphaIntervalCopySafe()||!inFrame||!active||!width||!height||width>1024||height>1024)return false;
    for(auto& s:surfaces)if(s.handle&&s.extent.logicalWidth==width&&s.extent.logicalHeight==height)
        return beginOffscreen(s);
    auto extent=gx::TargetExtent{width,height,(width+7)&~7u,(height+7)&~7u};
    const std::size_t bytes=std::size_t(extent.pixelWidth)*extent.pixelHeight*8;
    if(bytes>budget-usedBytes)return false;
    for(auto& s:surfaces)if(!s.handle){
        auto handle=platformCreateFramebuffer(extent.pixelWidth,extent.pixelHeight);
        if(!handle)return false;
        s={handle,extent};usedBytes+=bytes;
        return beginOffscreen(s);
    }
    return false;
}
bool restoreMainFramebuffer(){settle();return alphaIntervalCopySafe()&&inFrame&&active&&active!=sceneSurface&&bind(*sceneSurface);}
// The second painter: the front end is taken back first (gx_front.hpp).
FramebufferHandle activeFramebuffer(){
    dusk::native::front::claimFrontEnd(dusk::native::front::EndCause::claim);
#if defined(__3DS__)
    if(drawingQueuedShape())return renderedActive?renderedActive->handle:nullptr;
#endif
    return inFrame&&active?active->handle:nullptr;
}
FramebufferHandle mainFramebuffer(){
    dusk::native::front::claimFrontEnd(dusk::native::front::EndCause::claim);
#if defined(__3DS__)
    if(drawingQueuedShape())return renderedScene->handle;
#endif
    return sceneSurface->handle;
}
bool deferMainFramebufferClear(std::uint32_t color,std::uint32_t depth){
    settle();
    if(!alphaIntervalCopySafe()||!inFrame||active!=sceneSurface)return false;
    pendingClear=true;clearColor=color;clearDepth=depth;return true;
}
std::size_t offscreenFramebufferBytes(){return usedBytes;}
void releaseFramebufferRecords(){
    alphaIntervalTargets.release();mainSurface={};surfaces={};active=nullptr;inFrame=false;pendingClear=false;usedBytes=0;gx::currentTargetExtent={};
    sceneSurface=previousDepth=&mainSurface;
#if defined(__3DS__)
    renderedActive=nullptr;renderedScene=&mainSurface;
    reducedSurface={};reduceScene=false;reducedUnavailable=false;
    sceneCompositesQueued=0;
#endif
}
bool sampleFramebufferDepthImage(const gx::TargetExtent& extent,std::span<const std::byte> snapshot,
                                 unsigned x,unsigned y,std::uint32_t& out){
    if(!extent.valid()||(extent.pixelWidth&7)||(extent.pixelHeight&7)||
       x>=extent.logicalWidth||y>=extent.logicalHeight||
       snapshot.size()<std::size_t(extent.pixelWidth)*extent.pixelHeight*4)return false;
    const unsigned px=extent.pixelHeight-1-std::uint64_t(y)*extent.pixelHeight/extent.logicalHeight;
    const unsigned py=std::uint64_t(x)*extent.pixelWidth/extent.logicalWidth;
    unsigned morton{};for(unsigned bit=0;bit<3;++bit){morton|=((px>>bit)&1)<<(2*bit);morton|=((py>>bit)&1)<<(2*bit+1);}
    const auto at=(std::size_t(py/8)*(extent.pixelHeight/8)+px/8)*64+morton;
    std::uint32_t value;std::memcpy(&value,snapshot.data()+at*4,4);
    out=0xffffff-(value&0xffffff);return true;
}
}
