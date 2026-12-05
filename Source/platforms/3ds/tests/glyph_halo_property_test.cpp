// Property test (protocol item P17 a): the text glow ("halo") prepared per
// line gives the glow prepared per letter, for random text.
//
// d_msg_scrn_talk.cpp and d_msg_scrn_item.cpp draw one halo per letter with
// dMsgScrnLight_c::drawGlyph. Per letter (GlyphPass::standalone, the
// original) every letter runs setup2D (S), the halo screen's pane tree (T)
// and J2DScreen::draw's closing state (E). Per line (canGroupGlyphs: the
// retail layout) the caller's S stands for the run, each letter but the last
// draws only its pane tree (continueRun) and the last letter draws the whole
// screen (finishRun: T and E). Both streams start from the same random state
// a 3D scene leaves, run the caller's S, then their letters, through the real
// native typed GX setters (as material_memo_test.cpp). At each letter's quad
// (GXBegin in J2DPictureEx::drawTexCoord) and at the end of the line, the
// two register banks (CP, BP, XF, valid bits, TEV colour banks, matrix index,
// TLUTs, BP mask, state key hashes) must be equal.
//
// Random per run: the material of the halo picture (channels, sources, TEV
// stages, swap tables, alpha compare, blend, dither, cull modes of the three
// panes), whether the material memo (nativeMaterialSetGX) and colours apart
// (liveColours) draw the per-line stream; per letter: TEV, konst and material
// colours (black/white of its colour type, colour animation), an added TEV
// stage (setBlackWhite), position matrix, alpha (0: alpha cull, drawSelf
// returns before setGX) and whether the pane's alpha reaches the material
// colour (mIsInfluencedAlpha).
//
// Limits: the J2D call order is copied from J2DGrafContext.cpp (setup2D),
// J2DScreen.cpp (draw, drawSelf), J2DPane.cpp (draw), J2DPictureEx.cpp
// (drawSelf, drawTexCoord) and J2DMatBlock.cpp (through the memo test's
// mirror), not compiled from them; texture loads are modelled at the register
// level; the retained-screen replay of a standalone halo (nativeScreenTapeBegin)
// is not run (it is checked by the screen tape's own verify mode).
#include "../runtime/gx_stream.hpp"
#include "../runtime/gx_compact_cache.hpp"
#include <dolphin/gx.h>
#include <dolphin/os.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
using namespace dusk::native::gx;
extern "C" void OSPanic(const char*,int,const char* message,...){throw std::runtime_error(message);}
extern "C" void DCFlushRange(void*,u32){}
thread_local dusk::native::gx::StaticGeometryHint dusk::native::gx::staticGeometryHint{};
namespace {
struct Random {
    std::uint64_t s;
    explicit Random(std::uint64_t seed):s(seed*0x9e3779b97f4a7c15ull+1){if(!s)s=1;}
    std::uint64_t next(){s^=s<<13;s^=s>>7;s^=s<<17;return s;}
    unsigned below(unsigned n){return unsigned(next()%n);}
    bool chance(unsigned percent){return below(100)<percent;}
    u8 byte(){return u8(next());}
};
unsigned failures=0;
// features::Id::glowLineEnd (d_msg_scrn_talk.cpp, d_msg_scrn_item.cpp): the
// last letter of a run is drawn standalone (setup2D, its tree, the close).
// Off ("finishrun" argument): the earlier finishRun, which skips setup2D.
bool lastStandalone=true;
void fail(const char* what,std::uint64_t seed,unsigned step,long long a,long long b){
    if(++failures<=20)std::printf("COUNTEREXAMPLE %s seed=%llu step=%u values=%lld %lld\n",what,
                                  static_cast<unsigned long long>(seed),step,a,b);
}
void check(bool ok){if(!ok)throw std::runtime_error("command stream refused a write");}

// The material mirror of material_memo_test.cpp (J2DMaterial::setGX's blocks).
struct Stage {u8 color[4],alpha[4],cop,cscale,creg,aop,ascale,areg,ras,tex,coord,map,channel,kc,ka;};
struct Material {
    GXColor matColor[2];u8 chans,matSrc[4],cull;
    u8 texGens,genType[8],genSrc[8],genMtx[8],texMtx,sourced;
    u8 textures,stages;Stage stage[4];GXColorS10 tevColor[4];GXColor kColor[4];u8 swap[4][4];
    u8 comp0,ref0,alphaOp,comp1,ref1,blendType,blendSrc,blendDst,logic,dither;
};
CommandStream& current(){auto* s=commandStream();if(!s)throw std::runtime_error("no stream");return *s;}
bool coloursApart=false;
void colorAndTexGen(const Material& m){
    if(!coloursApart)for(int i=0;i<2;++i)GXSetChanMatColor(GXChannelID(GX_COLOR0A0+i),m.matColor[i]);
    GXSetNumChans(m.chans);
    const GXChannelID mapping[4]{GX_COLOR0,GX_ALPHA0,GX_COLOR1,GX_ALPHA1};
    for(int i=0;i<m.chans*2;++i)GXSetChanCtrl(mapping[i],GX_DISABLE,GX_SRC_REG,GXColorSrc(m.matSrc[i]),GX_LIGHT_NULL,GX_DF_NONE,GX_AF_NONE);
    GXSetCullMode(GXCullMode(m.cull));
    GXSetNumTexGens(m.texGens);
    for(int i=0;i<m.texGens;++i)GXSetTexCoordGen(GXTexCoordID(i),GXTexGenType(m.genType[i]),GXTexGenSrc(m.genSrc[i]),m.genMtx[i]);
    if(m.texMtx){static const float matrix[3][4]{{1,0,0,0.25f},{0,1,0,0.5f},{0,0,1,0}};GXLoadTexMtxImm(matrix,GX_TEXMTX0,GX_MTX2x4);}
}
void textures(const Material& m){
    auto& s=current();
    for(unsigned unit=0;unit<m.textures;++unit){
        const unsigned offset=(unit/4)*32+unit%4;
        check(s.writeBp(0xfe,0xffffff)&&s.writeBp(u8(0x80+offset),0x11+unit)&&s.writeBp(u8(0x84+offset),0)&&
              s.writeBp(u8(0x88+offset),0x3ff|(0xffu<<10)|(unit<<20))&&s.writeBp(u8(0x94+offset),0x1000+unit));
    }
}
void tevAndPe(const Material& m){
    for(int i=0;i<m.stages;++i){const auto& t=m.stage[i];GXSetTevOrder(GXTevStageID(i),GXTexCoordID(t.coord),GXTexMapID(t.map),GXChannelID(t.channel));}
    if(!coloursApart)for(int i=0;i<4;++i)GXSetTevColorS10(i!=3?GXTevRegID(i+1):GX_TEVPREV,m.tevColor[i]);
    GXSetNumTevStages(m.stages);
    for(int i=0;i<m.stages;++i){
        const auto& t=m.stage[i];const auto id=GXTevStageID(i);
        GXSetTevColorIn(id,GXTevColorArg(t.color[0]),GXTevColorArg(t.color[1]),GXTevColorArg(t.color[2]),GXTevColorArg(t.color[3]));
        GXSetTevAlphaIn(id,GXTevAlphaArg(t.alpha[0]),GXTevAlphaArg(t.alpha[1]),GXTevAlphaArg(t.alpha[2]),GXTevAlphaArg(t.alpha[3]));
        GXSetTevColorOp(id,GXTevOp(t.cop),GX_TB_ZERO,GXTevScale(t.cscale),GX_TRUE,GXTevRegID(t.creg));
        GXSetTevAlphaOp(id,GXTevOp(t.aop),GX_TB_ZERO,GXTevScale(t.ascale),GX_TRUE,GXTevRegID(t.areg));
        GXSetTevKColorSel(id,GXTevKColorSel(t.kc));GXSetTevKAlphaSel(id,GXTevKAlphaSel(t.ka));
    }
    if(!coloursApart)for(int i=0;i<4;++i)GXSetTevKColor(GXTevKColorID(i),m.kColor[i]);
    for(int i=0;i<m.stages;++i)GXSetTevSwapMode(GXTevStageID(i),GXTevSwapSel(m.stage[i].ras),GXTevSwapSel(m.stage[i].tex));
    for(int i=0;i<4;++i)GXSetTevSwapModeTable(GXTevSwapSel(i),GXTevColorChan(m.swap[i][0]),GXTevColorChan(m.swap[i][1]),
                                              GXTevColorChan(m.swap[i][2]),GXTevColorChan(m.swap[i][3]));
    for(int i=0;i<m.stages;++i)GXSetTevIndirect(GXTevStageID(i),GX_INDTEXSTAGE0,GX_ITF_8,GX_ITB_NONE,GX_ITM_OFF,GX_ITW_OFF,GX_ITW_OFF,GX_FALSE,GX_FALSE,GX_ITBA_OFF);
    GXSetAlphaCompare(GXCompare(m.comp0),m.ref0,GXAlphaOp(m.alphaOp),GXCompare(m.comp1),m.ref1);
    GXSetBlendMode(GXBlendMode(m.blendType),GXBlendFactor(m.blendSrc),GXBlendFactor(m.blendDst),GXLogicOp(m.logic));
    GXSetDither(GXBool(m.dither));
}
void original(const Material& m){const bool apart=coloursApart;coloursApart=false;colorAndTexGen(m);textures(m);tevAndPe(m);coloursApart=apart;}
void issueColours(const Material& m){
    for(int i=0;i<2;++i)GXSetChanMatColor(GXChannelID(GX_COLOR0A0+i),m.matColor[i]);
    for(int i=0;i<4;++i)GXSetTevColorS10(i!=3?GXTevRegID(i+1):GX_TEVPREV,m.tevColor[i]);
    for(int i=0;i<4;++i)GXSetTevKColor(GXTevKColorID(i),m.kColor[i]);
}
// nativeMaterialSetGX (J2DMaterial.cpp) as material_memo_test.cpp drives it.
void memoized(const Material& m,const void* identity){
    auto& s=current();check(s.finish());
    if(materialMemoGivenUp(identity)){original(m);return;}
    MaterialMemoSum sum;materialMemoChecksum(sum,&identity,sizeof(identity));
    const bool apart=coloursApart;
    if(apart){
        Material key=m;std::memset(key.matColor,0,sizeof(key.matColor));std::memset(key.tevColor,0,sizeof(key.tevColor));
        std::memset(key.kColor,0,sizeof(key.kColor));
        const u32 word=0x4c495645;materialMemoChecksum(sum,&word,sizeof(word));materialMemoChecksum(sum,&key,sizeof(key));
    }else materialMemoChecksum(sum,&m,sizeof(m));
    const auto ticket=materialMemoLookup(s.registers(),identity,sum,m.stages,m.texGens,apart);
    if(ticket.action==MaterialMemoAction::replay){materialMemoReplay(ticket,0);textures(m);materialMemoReplay(ticket,1);if(apart)issueColours(m);}
    else if(ticket.action==MaterialMemoAction::record){
        colorAndTexGen(m);materialMemoSplit();textures(m);tevAndPe(m);(void)materialMemoFinish(ticket);if(apart)issueColours(m);
    }else original(m);
}

// J2DGrafContext::setup2D.
void setup2D(const float (&port)[3][4],u8 lineWidth){
    GXSetNumIndStages(0);
    for(int i=0;i<GX_MAX_TEVSTAGE;i++)GXSetTevDirect(GXTevStageID(i));
    GXSetZCompLoc(GX_FALSE);
    GXSetAlphaCompare(GX_GREATER,0,GX_AOP_OR,GX_GREATER,0);
    GXSetZMode(GX_FALSE,GX_LEQUAL,GX_FALSE);
    GXSetTevOp(GX_TEVSTAGE0,GX_PASSCLR);
    GXSetNumChans(1);
    GXSetNumTevStages(1);
    GXSetNumTexGens(0);
    GXSetTevOrder(GX_TEVSTAGE0,GX_TEXCOORD_NULL,GX_TEXMAP_NULL,GX_COLOR0A0);
    GXSetCullMode(GX_CULL_NONE);
    GXLoadPosMtxImm(port,0);
    static const float identity[3][4]{{1,0,0,0},{0,1,0,0},{0,0,1,0}};
    GXLoadTexMtxImm(identity,GX_IDENTITY,GX_MTX3x4);
    GXSetChanCtrl(GX_COLOR0A0,GX_FALSE,GX_SRC_REG,GX_SRC_VTX,GX_LIGHT_NULL,GX_DF_NONE,GX_AF_NONE);
    GXSetChanCtrl(GX_COLOR1A1,GX_FALSE,GX_SRC_REG,GX_SRC_REG,GX_LIGHT_NULL,GX_DF_NONE,GX_AF_NONE);
    GXSetCurrentMtx(0);
    GXSetTexCoordGen(GX_TEXCOORD0,GX_TG_MTX2x4,GX_TG_TEX0,GX_IDENTITY);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_POS,GX_CLR_RGBA,GX_RGBA4,0);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_CLR0,GX_CLR_RGBA,GX_RGBA8,0);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_TEX0,GX_CLR_RGBA,GX_RGBX8,0xf);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_TEX1,GX_CLR_RGBA,GX_RGBX8,0xf);
    GXSetLineWidth(lineWidth,GX_TO_ZERO);
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS,GX_DIRECT);
    GXSetVtxDesc(GX_VA_CLR0,GX_DIRECT);
    GXSetVtxDesc(GX_VA_TEX0,GX_NONE);
}
// J2DScreen::draw after the pane tree (mScissor off: no scissor restore).
void screenClose(){
    GXSetNumIndStages(0);
    for(int i=0;i<0x10;i++)GXSetTevDirect(GXTevStageID(i));
    GXSetNumTevStages(1);
    GXSetTevOp(GX_TEVSTAGE0,GX_PASSCLR);
    GXSetTevOrder(GX_TEVSTAGE0,GX_TEXCOORD_NULL,GX_TEXMAP_NULL,GX_COLOR0A0);
    GXSetVtxDesc(GX_VA_TEX0,GX_NONE);
    GXSetCullMode(GX_CULL_NONE);
    GXSetNumTexGens(0);
    GXSetChanCtrl(GX_COLOR0A0,GX_DISABLE,GX_SRC_REG,GX_SRC_VTX,GX_LIGHT_NULL,GX_DF_NONE,GX_AF_NONE);
    for(int i=0;i<4;i++)GXSetTevSwapModeTable(GXTevSwapSel(i),GX_CH_RED,GX_CH_GREEN,GX_CH_BLUE,GX_CH_ALPHA);
}
struct Halo {u8 screenCull,rootCull,pictureCull;Material material;bool influenced;};
struct Glyph {Material material;float matrix[3][4];u8 alpha;};
// The pane tree of the halo screen (J2DPane::draw of the screen, its root
// pane and its picture; the screen's own drawSelf draws nothing at alpha 0,
// a plain pane has none), split at the picture's quad.
enum class Half {toQuad,afterQuad};
void paneTree(const Halo& halo,const Glyph& g,Half half,bool memo){
    if(half==Half::toQuad){
        GXSetCullMode(GXCullMode(halo.screenCull));
        GXSetCullMode(GXCullMode(halo.rootCull));
        GXSetCullMode(GXCullMode(halo.pictureCull));
        if(g.alpha==0)return; // checkAlphaCull: no setGX, no quad
        if(memo)memoized(g.material,&halo.material);else original(g.material);
        GXClearVtxDesc();GXSetVtxDesc(GX_VA_POS,GX_DIRECT);GXSetVtxDesc(GX_VA_CLR0,GX_DIRECT);GXSetVtxDesc(GX_VA_TEX0,GX_DIRECT);
        GXLoadPosMtxImm(g.matrix,0);
        // ALPHA0's material source: the vertex colours carry the alpha; a
        // register source takes the pane's alpha when it is influenced.
        if(g.material.matSrc[1]!=GX_SRC_VTX&&halo.influenced)GXSetChanMatColor(GX_ALPHA0,GXColor{0,0,0,g.alpha});
        GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_POS,GX_CLR_RGBA,GX_F32,0);
        GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_TEX0,GX_CLR_RGBA,GX_RGBA4,8);
        return;
    }
    if(g.alpha==0)return;
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_TEX0,GX_CLR_RGBA,GX_RGBX8,0xf);
    GXSetVtxAttrFmt(GX_VTXFMT0,GX_VA_POS,GX_CLR_RGBA,GX_RGBA4,0);
}
// What a 3D scene and the message window leave before the text: random.
void scene(Random& r){
    const unsigned writes=r.below(24);
    for(unsigned n=0;n<writes;++n){
        switch(r.below(16)){
        case 0:GXSetNumTevStages(u8(1+r.below(4)));break;
        case 1:GXSetTevColor(GXTevRegID(r.below(4)),GXColor{r.byte(),r.byte(),r.byte(),r.byte()});break;
        case 2:GXSetBlendMode(GXBlendMode(r.below(3)),GXBlendFactor(r.below(8)),GXBlendFactor(r.below(8)),GXLogicOp(r.below(16)));break;
        case 3:GXSetChanMatColor(GXChannelID(GX_COLOR0A0+r.below(2)),GXColor{r.byte(),r.byte(),r.byte(),r.byte()});break;
        case 4:GXSetNumTexGens(u8(r.below(3)));break;
        case 5:GXSetTexCoordGen(GXTexCoordID(r.below(2)),GX_TG_MTX2x4,GXTexGenSrc(GX_TG_TEX0+r.below(2)),GX_TEXMTX0+3*r.below(3));break;
        case 6:GXSetTevSwapModeTable(GXTevSwapSel(r.below(4)),GXTevColorChan(r.below(4)),GXTevColorChan(r.below(4)),GXTevColorChan(r.below(4)),GXTevColorChan(r.below(4)));break;
        case 7:GXSetChanCtrl(GXChannelID(r.below(2)?GX_COLOR1A1:GX_COLOR0A0),GXBool(r.below(2)),GXColorSrc(r.below(2)),GXColorSrc(r.below(2)),GX_LIGHT_NULL,GX_DF_NONE,GX_AF_NONE);break;
        case 8:GXSetCullMode(GXCullMode(r.below(4)));break;
        case 9:GXSetZMode(GXBool(r.below(2)),GXCompare(r.below(8)),GXBool(r.below(2)));break;
        case 10:GXSetTevKColor(GXTevKColorID(r.below(4)),GXColor{r.byte(),r.byte(),r.byte(),r.byte()});break;
        case 11:GXSetNumIndStages(u8(r.below(2)));break;
        case 12:GXSetTevKColorSel(GXTevStageID(r.below(4)),GXTevKColorSel(r.below(8)));break;
        case 13:GXSetDither(GXBool(r.below(2)));break;
        case 14:GXSetTevSwapMode(GXTevStageID(r.below(4)),GXTevSwapSel(r.below(4)),GXTevSwapSel(r.below(4)));break;
        default:GXSetVtxDesc(GX_VA_TEX1,r.below(2)?GX_DIRECT:GX_NONE);break;
        }
    }
}
bool same(const CommandProcessor& a,const CommandProcessor& b,unsigned& where){
    const auto& x=a.registers();const auto& y=b.registers();
    where=0;
    for(unsigned i=0;i<256;++i)if(x.bp[i]!=y.bp[i]||x.bpValid[i]!=y.bpValid[i]){where=0x10000+i;return false;}
    for(unsigned i=0;i<256;++i)if(x.cp[i]!=y.cp[i]||x.cpValid[i]!=y.cpValid[i]){where=0x20000+i;return false;}
    for(unsigned i=0;i<x.xf.size();++i)if(x.xf[i]!=y.xf[i]||x.xfValid[i]!=y.xfValid[i]){where=0x30000+i;return false;}
    if(x.tevColor!=y.tevColor||x.tevColorValid!=y.tevColorValid){where=0x40000;return false;}
    if(x.matrixIndex!=y.matrixIndex||x.matrixIndexValid!=y.matrixIndexValid){where=0x50000;return false;}
    for(unsigned i=0;i<x.tluts.size();++i)
        if(x.tluts[i].token!=y.tluts[i].token||x.tluts[i].offset!=y.tluts[i].offset||x.tluts[i].entries!=y.tluts[i].entries){where=0x60000+i;return false;}
    if(x.tlutOverflow!=y.tlutOverflow||x.bpMask!=y.bpMask){where=0x70000;return false;}
    if(x.stateHash.bp!=y.stateHash.bp||x.stateHash.texture!=y.stateHash.texture||x.stateHash.cp!=y.stateHash.cp||x.stateHash.xf!=y.stateHash.xf){
        where=0x80000;return false;}
    return true;
}
Stage modulate(Random& r){
    Stage t{{GX_CC_ZERO,GX_CC_TEXC,GX_CC_RASC,GX_CC_ZERO},{GX_CA_ZERO,GX_CA_TEXA,GX_CA_RASA,GX_CA_ZERO},
            GX_TEV_ADD,GX_CS_SCALE_1,GX_TEVPREV,GX_TEV_ADD,GX_CS_SCALE_1,GX_TEVPREV,GX_TEV_SWAP0,GX_TEV_SWAP0,
            GX_TEXCOORD0,GX_TEXMAP0,GX_COLOR0A0,GX_TEV_KCSEL_1,GX_TEV_KASEL_1};
    if(r.chance(40)){t.color[0]=GX_CC_C0;t.color[1]=GX_CC_C1;t.color[2]=GX_CC_TEXC;t.color[3]=GX_CC_ZERO;}
    if(r.chance(30)){t.kc=u8(GX_TEV_KCSEL_K0+r.below(4));t.ka=u8(GX_TEV_KASEL_K0_A+r.below(4));}
    t.ras=u8(r.below(4));t.tex=u8(r.below(4));
    return t;
}
Halo randomHalo(Random& r){
    Halo h{};
    h.screenCull=u8(r.below(4));h.rootCull=u8(r.below(4));h.pictureCull=u8(r.below(4));h.influenced=r.chance(70);
    Material& m=h.material;
    m.chans=u8(1+r.below(2));for(auto& s:m.matSrc)s=u8(r.below(2));m.cull=u8(r.below(4));
    m.texGens=u8(1+r.below(2));
    for(int i=0;i<m.texGens;++i){m.genType[i]=GX_TG_MTX2x4;m.genSrc[i]=u8(GX_TG_TEX0+i);m.genMtx[i]=GX_IDENTITY;}
    m.textures=1;m.stages=u8(1+r.below(2));
    for(int i=0;i<4;++i)m.stage[i]=modulate(r);
    for(int i=0;i<4;++i)for(int c=0;c<4;++c)m.swap[i][c]=u8(r.chance(80)?c:r.below(4));
    m.comp0=u8(r.below(8));m.ref0=r.byte();m.alphaOp=u8(r.below(4));m.comp1=u8(r.below(8));m.ref1=r.byte();
    m.blendType=u8(r.below(2));m.blendSrc=u8(r.below(8));m.blendDst=u8(r.below(8));m.logic=GX_LO_NOOP;m.dither=u8(r.below(2));
    return h;
}
Glyph randomGlyph(Random& r,const Halo& h){
    Glyph g{};g.material=h.material;
    // Black and white of the colour type (TEV C0/C1), the colour animation
    // (konst and material colours) and setBlackWhite's added stage.
    const auto s10=[&r]{return s16(int(r.below(2048))-1024);};
    for(auto& c:g.material.tevColor){c.r=s10();c.g=s10();c.b=s10();c.a=s10();}
    for(auto& c:g.material.kColor)c=GXColor{r.byte(),r.byte(),r.byte(),r.byte()};
    for(auto& c:g.material.matColor)c=GXColor{r.byte(),r.byte(),r.byte(),r.byte()};
    if(r.chance(30)&&g.material.stages<4)++g.material.stages;
    for(auto& row:g.matrix)for(auto& v:row)v=float(int(r.below(2000))-1000)/8.0f;
    g.alpha=r.chance(10)?0:u8(1+r.below(255));
    return g;
}
}

int main(int argc,char** argv){
    const unsigned seeds=argc>1?unsigned(std::strtoul(argv[1],nullptr,10)):300;
    if(argc>2&&!std::strcmp(argv[2],"finishrun"))lastStandalone=false;
    CommandMemory memory;
    std::uint64_t letters=0,quads=0,lines=0,memoLines=0;
    for(std::uint64_t seed=1;seed<=seeds;++seed){
        // A fresh pair of banks for each seed: a counterexample stays its own.
        CommandProcessor letterProcessor(memory),lineProcessor(memory);
        std::array<u8,256> letterScratch{},lineScratch{};
        CommandStream letterStream(letterProcessor,letterScratch),lineStream(lineProcessor,lineScratch);
        Random r(seed);
        const Halo halo=randomHalo(r);
        const bool memo=r.chance(50);coloursApart=memo&&r.chance(50);
        float port[3][4];for(auto& row:port)for(auto& v:row)v=float(int(r.below(200))-100);
        const u8 lineWidth=u8(6+r.below(10));
        const unsigned runs=1+r.below(4);
        unsigned step=0;
        try{
            for(unsigned run=0;run<runs;++run){
                // The same scene before the text in both.
                const std::uint64_t sceneSeed=r.next();
                Random a(sceneSeed),b(sceneSeed);
                check(setCommandStream(&letterStream));scene(a);
                check(setCommandStream(&lineStream));scene(b);
                const unsigned count=1+r.below(40);
                ++lines;memoLines+=memo;
                // The caller's setup2D (d_msg_scrn_talk.cpp) before the run.
                check(setCommandStream(&letterStream));setup2D(port,lineWidth);
                check(setCommandStream(&lineStream));setup2D(port,lineWidth);
                for(unsigned i=0;i<count;++i,++step){
                    const Glyph g=randomGlyph(r,halo);
                    const bool last=i+1==count;
                    // Per letter: setup2D, the pane tree, the screen's close.
                    check(setCommandStream(&letterStream));setup2D(port,lineWidth);paneTree(halo,g,Half::toQuad,false);
                    // Per line: the pane tree only (continueRun); the last
                    // letter standalone (or finishRun: the tree, no setup2D).
                    check(setCommandStream(&lineStream));
                    if(last&&lastStandalone)setup2D(port,lineWidth);
                    paneTree(halo,g,Half::toQuad,memo);
                    check(letterStream.finish()&&lineStream.finish());
                    unsigned where=0;
                    if(g.alpha&&!same(letterProcessor,lineProcessor,where))fail("letter's quad drawn with other GX state",seed,step,where,i);
                    quads+=g.alpha!=0;
                    check(setCommandStream(&letterStream));paneTree(halo,g,Half::afterQuad,false);screenClose();
                    check(setCommandStream(&lineStream));paneTree(halo,g,Half::afterQuad,memo);if(last)screenClose();
                    ++letters;
                }
                check(letterStream.finish()&&lineStream.finish());
                unsigned where=0;
                if(!same(letterProcessor,lineProcessor,where))fail("line ends with other GX state",seed,step,where,count);
            }
        }catch(const std::exception& error){fail(error.what(),seed,step,0,0);}
        check(setCommandStream(nullptr));
    }
    std::printf("glyph halo property (%s): seeds=%u lines=%llu (memo %llu) letters=%llu quads=%llu failures=%u\n",lastStandalone?"last letter standalone":"finishRun",seeds,
                static_cast<unsigned long long>(lines),static_cast<unsigned long long>(memoLines),
                static_cast<unsigned long long>(letters),static_cast<unsigned long long>(quads),failures);
    return failures?1:0;
}
