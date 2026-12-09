#include "title_screen.hpp"
#include <cstdlib>
#include <cstring>
namespace dusk::native {
namespace {
bool active{}, tapped{};
std::uint8_t* prompt{};
int promptW{}, promptH{};
unsigned promptVersion{};
int fade{255};
}
void setTitleScreenActive(bool on){active=on;tapped=false;}
bool titleScreenActive(){return active;}
void titleScreenTapped(){if(active)tapped=true;}
bool takeTitleScreenTap(){const bool was=tapped;tapped=false;return was;}
void setTitlePrompt(const std::uint8_t* mask,int width,int height){
    const std::size_t bytes=std::size_t(width)*height;
    auto* copy=static_cast<std::uint8_t*>(std::malloc(bytes));
    if(!copy)return;
    std::memcpy(copy,mask,bytes);
    std::free(prompt);
    prompt=copy;promptW=width;promptH=height;++promptVersion;
}
TitlePrompt titlePrompt(){return {prompt,promptW,promptH,promptVersion};}
void setLowerScreenFade(int darkness){fade=darkness<0?0:darkness>255?255:darkness;}
int lowerScreenFade(){return fade;}
}
