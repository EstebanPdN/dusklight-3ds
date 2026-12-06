#pragma once
// Native Link PICA: milestones 2 and 3 of the native Link renderer
// (Build/pica/NATIVE-LINK-M1.md section 9; switch perf_features.hpp
// More::linkPica, SD file link-pica.txt).
//
// A shape of the player's packets (owner fpcNm_ALINK_e + 1, which his
// equipment carries too) that the worker draws from a packet tape's record is
// drawn from a prepared copy of the PICA words today's path sent for it: no
// record search, plans, texture resolution or Citro3D state per draw (the
// parts of the record key are still made and compared: below).
// - The first time, and after anything the checks below see change, today's
//   path draws the shape under a block capture (gx_pica.cpp
//   beginBlockCapture: every Citro3D group the draw uses is sent whole, the
//   general multi-texture program, the whole index list). Its words without
//   the indexed draw become the shape's prepared draw, in the CPU heap; they
//   are never patched: each draw copies them into the command buffer.
// - A later draw proves the words still right without reading the material:
//   the packet's material epoch (packet_tape.hpp materialEpoch, from core 0's
//   compare of the packet's notes against its tape, which was paid for
//   already), and word for word the register parts of the state key, the
//   matrix selectors and target, the texture registration and storage
//   serials, the texgen matrices, the switches and the resident geometry
//   epochs.
// - The rows that change from picture to picture are made again for the
//   copy: the palette from the live matrices, with the record origin folded
//   in double precision (pica_blocks.hpp placePalette, the arithmetic of
//   finishCompactRigidUniforms); the projection, ambient, material and light
//   rows (ModelRows) and the fog rows (FogRows), once per model and picture,
//   with the planner's arithmetic; the TEV constant colours when the live
//   colour registers moved (planned again as refreshNativeConstants plans
//   them, gx_command_draw.cpp).
// - The copy goes into the command buffer, the rows and colours are written
//   into it, and one indexed draw per run of the resident cull is appended
//   (pica_indexed_packet.hpp: the words Citro3D sends for it).
// Anything not proven is drawn by today's path in the same picture, counted
// by reason (Miss). Verify mode builds the native words, sends nothing, and
// compares them with today's path's words drawn under a capture.
//
// This header and link_pica.cpp are portable (host test:
// Tools/3ds/test_link_pica.py). The Citro3D side is gx_pica.cpp
// (submitLinkPica); the hooks, checks and capture are in gx_command_draw.cpp.
#include "gx_commands.hpp"
#include "gx_fog.hpp"
#include "gx_raster_color.hpp"
#include "gx_rigid_vertex.hpp"
#include "gx_target_extent.hpp"
#include "pica_blocks.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace dusk::native::linkpica {
enum class Mode : std::uint8_t { off, on, verify };
// The session's choice, made by game_startup.cpp before the worker starts
// and read by the worker afterwards (gx_command_draw.cpp configurePicaBlocks).
struct Choice {
    Mode mode{Mode::off};
    bool parse{}; // the GPU guard parses each native draw's words at once
    bool file{};  // link-pica.txt was on the SD card
};
extern Choice chosen;
// SD file link-pica.txt: '0' off, '1' on, 'v' verify (the first of these
// letters); the words `parse` and `noparse` choose the guard's per-draw parse
// (default: on in verify, off in on). Without a mode letter the mode follows
// features.txt linkpica=1 (`featureChosen`). `file`: the file was there.
Choice parseChoice(const char* text,bool file,bool featureChosen);
const char* modeName(Mode mode);

// Why a Link shape was not drawn from its prepared words (today's path drew it).
enum class Miss : std::uint8_t {
    none,      // no prepared draw for this shape yet (today's path drew it under a capture)
    epoch,     // the packet's material epoch moved
    state,     // a register part of the state key, the matrix selectors or the target moved
    geometry,  // the resident vertices or indices were filled again (cache epochs)
    textures,  // the texture registration or storage serial moved
    switches,  // the switches the words were made under changed
    texgen,    // a texture or post matrix a texgen reads moved
    rows,      // the model rows: another colour structure, or the planner would refuse them
    fog,       // the fog rows: the planner would refuse them
    palette,   // the palette placement refused or laid the rows out differently
    konst,     // the TEV colours moved and could not be planned again
    fade,      // a faded draw (blend constant): today's path
    levels,    // levels of detail chosen for this shape
    room,      // no room in the command buffer, or the context cannot take the words
    resting,   // this shape keeps missing: today's path for a while
    count
};
inline constexpr const char* missNames[unsigned(Miss::count)]{
    "new","epoch","state","geom","tex","switch","texgen","rows","fog","pal","konst","fade","lod","room","rest"};
// Why a capture was not kept (counted; the shape stays on today's path).
enum class Refusal : std::uint8_t {
    kind,     // a record kind the prepared draws do not take (skin, split, projected, paired...)
    single,   // the single-texture program (hard rule 1: stays on today's path)
    batches,  // a list of several batches
    span,     // no unbroken capture (the list was submitted or split during the draw)
    size,     // too many words
    layout,   // the uniform rows are not all float32 data of the capture
    kick,     // the capture does not end with the indexed draw of the whole list
    palette,  // the palette placement does not give the rows sent
    rows,     // the model or fog rows do not give the rows sent
    textures, // a texture is not immutable or not in the cache
    texgen,   // a texgen reads a position matrix slot or another unplannable row
    konst,    // the TEV constant colours of the words are not the plan's
    pool,     // no slot or no room in the pool
    path,     // today's path did not reach its submit (key miss, list interpreted, refused plan)
    count
};
inline constexpr const char* refusalNames[unsigned(Refusal::count)]{
    "kind","single","batch","span","size","layout","kick","pal","rows","tex","texgen","konst","pool","path"};
// A refusal that follows from what the shape is (its record, material or
// textures), not from this picture: the shape rests for restStructural
// pictures at once.
inline bool structural(Refusal why){return why!=Refusal::span&&why!=Refusal::pool&&why!=Refusal::path;}

// ---- the rows made again per picture ----
// What decides which colour rows the planner writes and how
// (buildRigidMultiVertex): equal shapes under equal register words give
// equal rows (the checks of reuseBase in gx_command_draw.cpp).
struct ColorShape {
    std::array<std::uint8_t,6> channels{}; // mask, diffuse and attenuation of the RGB, then the alpha channel
    std::uint8_t required{},vertex{},lit{},ambientVertex{};
    bool litAlpha{};
    bool operator==(const ColorShape&)const=default;
};
ColorShape colorShape(const gx::RasterColorPlan& color,bool litAlpha);
// The lit-alpha decision of buildRigidMultiVertex (`litAlphaSwitch`:
// features::Id::litAlpha).
bool litAlphaOf(const gx::RasterColorPlan& color,bool litAlphaSwitch);
// Rows 6-10, the light records from row 19 and the material row 93 of a
// multi-texture plan, and the w of rows 14, 15 and 17, as
// buildRigidMultiVertex and finishCompactRigidUniforms make them from a
// colour plan and the clip projection (reuseBase in gx_command_draw.cpp
// refreshes the same rows of a kept plan).
struct ModelRows {
    std::array<std::array<float,4>,4> projection{};
    std::array<float,4> ambient{},material{};
    std::array<std::array<float,4>,32> lights{};
    float vertexColor{},vertexAlpha{},litFlag{}; // rows 14.w, 15.w, 17.w
    unsigned lightCount{};
    ColorShape shape{};
};
// False where today's planner refuses the draw (a light with a negative
// distance term, a row out of range) or the material colour leaves [0,1].
// `scratch` is working storage.
bool makeModelRows(const gx::RasterColorPlan& color,const std::array<float,16>& projection,bool litAlphaSwitch,
                   gx::RigidVertexPlan& scratch,ModelRows& out);
// The register words planRasterColorChannel reads for channel 0 (XF
// 0x1009-0x1010, and words 3-15 of every light the two control words name),
// with their validity: equal inputs give an equal colour plan.
struct ColorInputs {
    std::array<std::uint32_t,8> controls{};std::uint32_t controlValid{};
    std::uint8_t mask{};
    std::array<std::array<std::uint32_t,13>,8> lights{};std::array<std::uint16_t,8> lightValid{};
};
void takeColorInputs(const gx::CommandRegisters& r,ColorInputs& out);
bool sameColorInputs(const gx::CommandRegisters& r,const ColorInputs& kept);
// Rows 11-18, x, y and z, of a multi-texture plan as buildRigidMultiVertex
// makes them from a vertex fog plan, with the primary-red fog of
// nativeReplay (u[12].z = 2). `fogUnit`: the record has a fog ramp unit.
// `constantFogRamp`: gx::rigidConstantFogRamp.
struct FogRows { std::array<std::array<float,3>,8> rows{}; };
// False where buildRigidMultiVertex refuses the fog (reject 20) or a row
// leaves its range (reject 25).
bool makeFogRows(const gx::VertexFogPlan& fog,bool primaryAlpha,bool primaryRed,bool fogUnit,unsigned logicalWidth,
                 bool constantFogRamp,FogRows& out);
// Puts the model and fog rows into `plan` (rows 6-18, the light records,
// row 93); `fixed` holds the captured rows 11-18, whose w components and the
// unit roles in 13.z/w no writer makes.
void placeRows(gx::RigidVertexPlan& plan,const ModelRows& model,const FogRows& fog,const std::array<std::array<float,4>,8>& fixed);
// The rows a native draw writes into its copy: the palette and every row
// below it, then the material row ([0, uniformCount) and [93, 94)). The unit
// rows of the texgens stay as captured.
blocks::PaletteRows drawRows(const gx::RigidVertexPlan& plan);

// ---- the TEV constant colours ----
// Where a capture holds the constant colours of the six combiner stages
// (registers 0x0c3, 0x0cb, 0x0d3, 0x0db, 0x0f3, 0x0fb) and of the combiner
// buffer (0x0fd): word indices, -1 when the capture does not write one.
struct KonstPlaces { std::array<std::int16_t,7> at{-1,-1,-1,-1,-1,-1,-1}; };
// False when a register is written twice, through a byte mask, or past the
// indices a KonstPlaces holds.
bool findKonstPlaces(std::span<const std::uint32_t> words,KonstPlaces& out);
// The values applyPicaMaterial gives those registers (gx_material_pica.cpp):
// the stages of the plan, then the buffer colour. Stages past the plan's
// count keep Citro3D's initial colour (not written by a patch).
std::array<std::uint32_t,7> konstValues(const gx::PicaMaterialPlan& material);
// Writes the planned stages' colours and the buffer colour into `words`.
// False when a place is missing (nothing written).
bool patchKonst(std::uint32_t* words,const KonstPlaces& places,const std::array<std::uint32_t,7>& values,unsigned stageCount);
// The TEV and fog colour registers of a bank (the dynamic part of a material).
struct LiveColors {
    std::array<std::array<std::uint32_t,8>,2> tev{};
    std::uint32_t tevValid{},fog{};bool fogValid{};
    bool operator==(const LiveColors&)const=default;
};
LiveColors liveColors(const gx::CommandRegisters& r);

// ---- the indexed draw ----
// pica_indexed::words with the index buffer word and the count: `address`
// is (physical address of the indices - vertex buffer base) | 0x80000000.
void writeKick(std::uint32_t* out,std::uint32_t address,std::uint32_t count);
// The index of the indexed draw that ends `words`, if it draws `count`
// indices from `address`; -1 otherwise.
int findKick(std::span<const std::uint32_t> words,std::uint32_t address,std::uint32_t count);

// ---- the texgen inputs ----
// The XF words the unit rows of a capture were made from: each
// coordinate's texgen and post-texgen words, the two rows of the texture
// matrix it selects (a regular 2x4 texgen; 60 is the identity) and the two
// rows of its post matrix (61 is the identity), as buildRigidMultiVertex
// reads them. A projected texgen (3x4) never reaches a capture (refused as
// multiProjected). A position matrix slot (below 30) changes with every
// shape: refused, as keepBase refuses it.
struct TexgenInputs {
    std::array<blocks::Range,12> ranges{};std::uint32_t count{},words{};
};
bool planTexgenInputs(const gx::CommandRegisters& r,std::uint8_t coordinates,TexgenInputs& out);
inline std::uint32_t texgenWords(const TexgenInputs& plan){return plan.words+plan.count;}
// Values then one validity mask per range: `words` + `count` words.
void takeTexgenInputs(const gx::CommandRegisters& r,const TexgenInputs& plan,std::uint32_t* out);
bool sameTexgenInputs(const gx::CommandRegisters& r,const TexgenInputs& plan,const std::uint32_t* kept);

// ---- the prepared draws ----
// Everything a prepared draw was made under and needs. Alignment 4.
struct Prepared {
    // Identity: the queued shape, and the slot's serial (a slot taken by
    // another shape no longer answers to the old shapes' words).
    const void* list{};std::uint32_t listBytes{},generation{},serial{};
    bool valid{};
    // The proof: compared word for word with the live values.
    std::uint32_t epoch{};
    // The parts of the record key (bp, texture, cp, xf, matrix, target) as
    // today's record lookup makes them (gx_command_draw.cpp nativeStateKey
    // with `shape`: the trimmed bp and texture parts while keytrim is on).
    std::array<std::uint32_t,6> parts{};
    std::array<std::uint32_t,2> matrixIndex{};std::uint32_t matrixIndexValid{};
    gx::TargetExtent extent{};
    std::uint64_t registration{};
    std::uint32_t storage{},switches{},mipBias{},cacheEpoch{},indexEpoch{};
    // Geometry: the record's resident vertices and indices.
    const void* vertices{};const std::uint16_t* indices{};
    std::uint32_t indexCount{},vertexCount{},indexAddress{};
    // Words in the store: the state words, then the texgen snapshot.
    std::uint32_t wordsAt{},stateWords{},capacity{};
    blocks::UniformLayout layout{};std::uint16_t uniformBase{};
    // The palette as the record places it, the rows it took and the rows a
    // draw writes (drawRows); 0xff: the first matrix from the matrix index
    // register.
    blocks::PaletteShape palette{};blocks::PaletteRows paletteRows{},rows{};std::uint8_t firstMatrix{0xff};
    // Rows 11-18 as captured (FogRows writes x, y and z).
    std::array<std::array<float,4>,8> fixedRows{};
    // The colour and fog of the capture.
    ColorShape color{};std::uint8_t required{},lights{};
    bool fogPrimaryAlpha{},fogPrimaryRed{},fogUnit{},fogEnabled{};
    // Texgen inputs (their snapshot follows the state words).
    TexgenInputs texgen{};
    // Textures: the cache slot and storage of each unit, touched per draw;
    // the material's own units (the rest is the fog ramp), resolved again
    // when the registration serial moves (gx_command_draw.cpp linkTexturesHold).
    std::uint8_t textureUnits{},originalTextures{};
    std::array<std::int16_t,3> textureSlots{-1,-1,-1};
    std::array<const void*,3> textureData{};
    // TEV constant colours: their places, the values the copies get, the
    // colour registers those were planned from, and the plans whose structure
    // a new plan must keep (refreshNativeConstants's checks).
    KonstPlaces konst{};bool konstPatchable{};
    std::array<std::uint32_t,7> konstNow{};LiveColors colors{};
    gx::PicaMaterialPlan material{},colorMaterial{};
    bool alphaBand{},alphaBandUpper{},alphaInterval{};
    // Facts of the record its counters need (countReplayedFallback, the
    // static cache's palette replays).
    bool alphaRelaxed{},compactPalette{};
    // Rest rule (M1's directGaveUp): three misses in a row rest the shape.
    std::uint8_t missStreak{};std::uint32_t restUntil{},lastPicture{};
};
static_assert(alignof(Prepared)<=8);
struct Statistics {
    std::uint64_t seen{},drawn{},culled{},captures{},recaptures{},wordsCopied{},rowsMade{},fogMade{},konstPlanned{};
    std::array<std::uint64_t,unsigned(Miss::count)> misses{};
    std::array<std::uint64_t,unsigned(Refusal::count)> refusals{};
    std::uint64_t checked{},equal{},different{},verifySkipped{};
    // Store: captures written over their slot's words, slots taken from
    // another shape, pools emptied whole.
    std::uint64_t recycles{},evictions{},clears{};
    // Draws whose words were already in the command buffer when something
    // failed (never expected: counted, the draw is lost for this picture).
    std::uint64_t surprises{};
    // Textures resolved again after the registration serial moved and found
    // to be the same images in the same storage (the words were kept).
    std::uint64_t textureProofs{};
};
// The prepared draws: `slots` entries and a pool of words (CPU heap).
class Store {
public:
    void attach(Prepared* entries,unsigned slots,std::uint32_t* pool,std::uint32_t words);
    bool attached()const{return entries!=nullptr;}
    // The slot the shape's consumer word (packet_tape.hpp shapeWord) names:
    // slot + 1 in the low byte, the slot's serial above. Null: none, or a
    // slot taken by another shape since. The slot may hold no words (valid).
    Prepared* find(std::uint32_t word,const void* list,std::uint32_t listBytes,std::uint32_t generation);
    std::uint32_t wordOf(const Prepared& p)const{return (std::uint32_t(&p-entries)+1u)|((p.serial&0xffffffu)<<8);}
    // A slot for a capture of this shape: the one its word names, else a
    // free one, else the one used longest ago (not in `picture`). A slot
    // taken for another shape gets a new serial and holds no words (a tape
    // made again starts from word 0: its shapes take new slots).
    Prepared* claim(std::uint32_t word,const void* list,std::uint32_t listBytes,std::uint32_t generation,std::uint32_t picture);
    // Room for `count` words in `p`'s storage; its old words go. False:
    // too many words. A full pool is emptied first (every prepared draw goes).
    bool reserve(Prepared& p,std::uint32_t count);
    std::uint32_t* words(const Prepared& p){return pool+p.wordsAt;}
    void drop(Prepared& p){p.valid=false;}
    void clear();
    unsigned kept()const;
    std::uint32_t used()const{return poolUsed;}
    std::uint32_t capacity()const{return poolWords;}
    unsigned slots()const{return count;}
    Statistics stats{};
private:
    Prepared* entries{};unsigned count{};
    std::uint32_t* pool{};std::uint32_t poolWords{},poolUsed{};
};
// Writes a draw's rows (drawRows of `plan`) and, for a material whose
// colours can be patched, its TEV constant colours (`konst`, konstValues)
// into a copy of its prepared state words.
void patchCopy(std::uint32_t* copy,const Prepared& p,const gx::RigidVertexPlan& plan,const std::array<std::uint32_t,7>& konst);
constexpr unsigned maxStateWords=2048;
// ---- the rest rule (M1's directGaveUp) ----
// Three misses in a row (no draw from the words between them) rest the
// shape for this many pictures: today's path draws it, nothing is captured.
// A structural refusal rests it for restStructural pictures at once.
constexpr unsigned restMisses=3,restPictures=30,restStructural=300;
// True while the shape rests. The picture counter may wrap: restUntil is
// set to a picture within 2^31 of the current one (Store::claim sets it to
// the claim's picture, the rest rule to a picture ahead).
inline bool resting(const Prepared& p,std::uint32_t picture){return std::int32_t(p.restUntil-picture)>0;}
// A draw left to today's path (`p` null: the shape has no slot yet). True
// when a capture may prepare the shape again (`capture`); false once this
// miss is the restMisses-th in a row, which rests the shape. A capture does
// not end the run: a shape that misses in every picture rests too.
bool noteMiss(Prepared* p,std::uint32_t picture,bool capture);
// A capture that was not kept: a structural refusal rests the shape at once.
void noteRefusal(Prepared& p,Refusal why,std::uint32_t picture);
// A draw from the prepared words (or a verify compare that found them
// equal) ends the run of misses.
inline void noteDrawn(Prepared& p){p.missStreak=0;}
// Report line `line` (0 draws and store, 1 today's path by reason, 2
// captures, work, verify and store, 3 refused captures), each under 253
// characters with a buffer of that size, whatever the counts (counts in at
// most six characters: 12345, 123k, 12M...). `pictures`: pictures counted;
// `drawMicroseconds`: the timed native draws' average (0 when none was timed).
constexpr unsigned reportLines=4;
int formatReport(char* out,std::size_t size,unsigned line,Mode mode,const Statistics& s,const Store& store,double pictures,double drawMicroseconds);
}
