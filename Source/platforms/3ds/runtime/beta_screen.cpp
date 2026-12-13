#include "beta_screen.hpp"
#include "title_screen.hpp"
#include "title_prompt.hpp"
#include "companion_game.hpp"
#include <3ds.h>
#include <zstd.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// Lower screen of the release build: the crest picture (Tools/3ds/make_lower_screen_art.py).
// Boot logos and health warning: black. Title: the picture 15 % darker with a breathing
// "Press any button" in the game's own font. File select and play: 45 % darker.
// The picture fades with the upper screen (title_screen.hpp, lowerScreenFade).
extern const unsigned char lower_screen[];
extern const unsigned int lower_screen_size;
extern "C" void OSReport(const char*,...);
namespace dusk::native {
namespace {
constexpr int W=320,H=240;
constexpr int titleBrightness=217,playBrightness=140; // of 255: 15 % and 45 % darker
u16* background=nullptr;  // libc heap, kept for the whole run (150 KiB)
bool enabled=true;
enum class Mode{black,title,play};
Mode shown=Mode::black;
int shownLevel=-1;
u64 lastPrompt=0,titleStart=0;
int progress=-1;
// The prompt mask and its soft shadow, centred on the screen.
u8* promptText=nullptr;
u8* promptShadow=nullptr;
int promptX=0,promptY=0,promptW=0,promptH=0;
unsigned promptVersion=0;

u16 pack(int r,int g,int b){return ((r>>3)<<11)|((g>>2)<<5)|(b>>3);}
u16 mix(u16 a,u16 b,int opacity){
    const int t=255-opacity;
    return ((((a>>11)*t+(b>>11)*opacity)/255)<<11)|
           (((((a>>5)&63)*t+((b>>5)&63)*opacity)/255)<<5)|
           (((a&31)*t+(b&31)*opacity)/255);
}
u16 scale(u16 p,int level){
    return ((((p>>11)*level)>>8)<<11)|(((((p>>5)&63)*level)>>8)<<5)|(((p&31)*level)>>8);
}
u16* framebuffer(){return reinterpret_cast<u16*>(gfxGetFramebuffer(GFX_BOTTOM,GFX_LEFT,nullptr,nullptr));}
// The lower framebuffer is 240x320, rotated: column x holds screen rows bottom to top.
u16& at(u16* fb,int x,int y){return fb[x*H+(H-1-y)];}

// Compress contrast around the crest's own mean, before applying the normal
// fade. The small top-to-bottom light gradient has zero mean. Keep this
// separate from the text and the in-game dashboard.
struct TitleTone {
    int red, green, blue;
    void measure(const u16* image) {
        unsigned r=0,g=0,b=0;
        for(int i=0;i<W*H;++i){
            r+=image[i]>>11;
            g+=(image[i]>>5)&63;
            b+=image[i]&31;
        }
        red=int(r*96/(W*H));
        green=int(g*96/(W*H));
        blue=int(b*96/(W*H));
    }
    u16 apply(u16 p,int y) const {
        // 5/8 contrast. One 5-bit step of lift at the top, reversed at the base.
        const int ramp=(H-1-2*y)*256/(H-1);
        const int r=((p>>11)*160+red+ramp+128)>>8;
        const int g=(((p>>5)&63)*160+green+2*ramp+128)>>8;
        const int b=((p&31)*160+blue+ramp+128)>>8;
        return u16((std::clamp(r,0,31)<<11)|(std::clamp(g,0,63)<<5)|std::clamp(b,0,31));
    }
} titleTone;

// Takes a new prompt from the title actor: centres it and grows a soft shadow under it.
void takePrompt(){
    const TitlePrompt p=titlePrompt();
    if(!p.mask||p.version==promptVersion)return;
    if(p.width<=0||p.height<=0||p.width>1024||p.height>H-2*title_prompt::pad)return;
    const int w=title_prompt::widthFor(p.width)+2*title_prompt::pad;
    const int h=title_prompt::heightFor(p.width,p.height)+2*title_prompt::pad;
    auto* ink=static_cast<u8*>(std::calloc(w*h,1));
    auto* shadow=static_cast<u8*>(std::calloc(w*h,1));
    if(!ink||!shadow){std::free(ink);std::free(shadow);return;}
    title_prompt::render(p.mask,p.width,p.height,ink,shadow);
    std::free(promptText);std::free(promptShadow);
    promptText=ink;promptShadow=shadow;promptVersion=p.version;
    shownLevel=-1;  // clear the old band even if the replacement is narrower
    promptW=w;promptH=h;promptX=(W-w)/2;promptY=(H-h)/2;
}
// The menu retains the title artwork, but never the prompt.
int promptOpacity(){
    if(!titleStart)return 0;
    return title_prompt::opacity(double(svcGetSystemTick()-titleStart)/SYSCLOCK_ARM11);
}
void paintRows(u16* fb,int y0,int y1,int level,int prompt){
    const u16 ink=pack(255,252,241);
    for(int x=0;x<W;++x)for(int y=y0;y<y1;++y){
        const u16 raw=background[y*W+x];
        u16 p=scale(titleTone.apply(raw,y),level);
        const int px=x-promptX,py=y-promptY;
        if(prompt>0&&promptText&&px>=0&&py>=0&&px<promptW&&py<promptH){
            if(const int a=promptShadow[py*promptW+px])p=mix(p,0,a*prompt/255);
            if(const int a=promptText[py*promptW+px])p=mix(p,ink,a*prompt/255);
        }
        at(fb,x,y)=p;
    }
}
void paintProgress(u16* fb){
    if(progress<0)return;
    const int x1=20+280*progress/100;
    for(int x=20;x<300;++x)for(int y=228;y<232;++y)at(fb,x,y)=x<x1?pack(233,206,142):pack(40,36,30);
}
int levelFor(Mode mode){
    if(mode==Mode::black)return 0;
    const int base=mode==Mode::title?titleBrightness:playBrightness;
    return base*(255-lowerScreenFade())/255;
}
void paint(Mode mode,int level){
    u16* fb=framebuffer();
    if(!fb)return;
    if(!background||level==0)std::memset(fb,0,W*H*2);
    else paintRows(fb,0,H,level,mode==Mode::title?promptOpacity()*level/titleBrightness:0);
    paintProgress(fb);
    GSPGPU_FlushDataCache(fb,W*H*2);
}
}

bool betaScreenEnabled(){return enabled;}
void startBetaScreen(){
    if(auto* flag=std::fopen("sdmc:/3ds/DuskLight/dev-console.txt","rb")){std::fclose(flag);enabled=false;return;}
    paint(Mode::black,0);
    auto* unpacked=static_cast<u16*>(std::malloc(W*H*2));
    if(!unpacked||ZSTD_decompress(unpacked,W*H*2,lower_screen,lower_screen_size)!=W*H*2){
        std::free(unpacked);
        OSReport("Lower screen: art unavailable, screen stays black\n");
        return;
    }
    background=unpacked;
    titleTone.measure(background);
    OSReport("Lower screen: crest ready (title %d%%, play %d%%)\n",titleBrightness*100/255,playBrightness*100/255);
}
void updateBetaScreen(float,int){
    if(!background)return;
    // While the companion owns the lower screen it paints it; the crest comes
    // back (repainted in full) as soon as it lets go.
    if(dusk::companion::companionOwnsLowerScreen()){shownLevel=-1;return;}
    takePrompt();
    // Black until the title starts; afterwards the crest stays, darker after the title.
    const Mode wanted=titleScreenActive()?Mode::title:shown==Mode::black?Mode::black:Mode::play;
    const int level=levelFor(wanted);
    const u64 now=svcGetSystemTick();
    if(wanted!=Mode::title)titleStart=0;
    else if(!titleStart&&level>0)titleStart=now;
    if(wanted!=shown||level!=shownLevel){
        shown=wanted;shownLevel=level;paint(shown,level);lastPrompt=now;
        return;
    }
    // On a steady title only the prompt band changes.
    if(shown==Mode::title&&level>0&&promptText&&now-lastPrompt>=SYSCLOCK_ARM11/20){
        const int opacity=promptOpacity();
        if(!opacity)return;
        if(u16* fb=framebuffer()){
            paintRows(fb,promptY,promptY+promptH,level,opacity*level/titleBrightness);
            GSPGPU_FlushDataCache(fb,W*H*2);
        }
        lastPrompt=now;
    }
}
void touchBetaScreen(unsigned,unsigned,bool){
    if(shown==Mode::title)titleScreenTapped();
}
void betaDumpProgress(std::uint64_t done,std::uint64_t total){
    progress=total?int(std::min<std::uint64_t>(100,done*100/total)):0;
    paint(shown,std::max(shownLevel,0));
}
void betaDumpFinished(bool){
    progress=-1;paint(shown,std::max(shownLevel,0));
}
}
