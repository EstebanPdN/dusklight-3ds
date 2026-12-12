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
// - A skinned shape (a merged skin list, runtime/gx_skin_palette.hpp) takes
//   its palette from the bank's skin palette words in every draw, as today's
//   replay places it (placeSkinPalette below: the first matrix, the compact
//   restart, gx::placeReusedSkinPalette under the list's merged header, the
//   record origin folded in double precision as finishCompactRigidUniforms
//   folds it into the skin rows). Those XF words are outside the state key
//   and the state epoch: they are read again for every draw, never kept.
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
#include "gx_raster_plan.hpp"
#include "gx_resident_cull.hpp"
#include "gx_rigid_vertex.hpp"
#include "gx_skin_palette.hpp"
#include "gx_state.hpp"
#include "gx_target_extent.hpp"
#include "pica_blocks.hpp"
#include "pica_indexed_packet.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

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
    state,     // a register part of the state key moved (checkPart says which)
    target,    // the render target's extent moved
    selectors, // the matrix index registers (or their validity) moved
    geometry,  // the resident vertices or indices were filled again (cache epochs)
    record,    // today's record of the shape is gone, another or no longer accepted (today's path would not replay it)
    textures,  // a texture register word, a TLUT load, the storage or (images gone) the registration moved
    switches,  // the switches the words were made under changed
    texgen,    // a texture or post matrix a texgen reads moved
    rows,      // the model rows: another colour structure, or the planner would refuse them
    fog,       // the fog rows: the planner would refuse them
    palette,   // the palette placement refused or laid the rows out differently
    konst,     // the TEV colours moved and could not be planned again
    program,   // today's draw runs another vertex program (a variant or the general one) than the one captured
    fade,      // a faded draw (blend constant): today's path, no capture (temporary)
    levels,    // levels of detail chosen for this shape: today's path, no capture (temporary)
    room,      // no room in the command buffer, or the context cannot take the words
    resting,   // this shape keeps missing: today's path for a while
    skin,      // a skinned shape: the bank's skin palette is refused (another list's, no header, a matrix word invalid) or not the captured entry count
    count
};
inline constexpr const char* missNames[unsigned(Miss::count)]{
    "new","epoch","state","tgt","mtx","geom","rec","tex","switch","texgen","rows","fog","pal","konst","prog","fade","lod","room","rest","skin"};
// A miss for what this picture draws, not for what the shape is (a fade, a
// level of detail): checked before anything else, it arms no capture and does
// not count towards the rest rule (a fade of a few pictures must not leave
// the shape on today's path for long).
inline bool temporary(Miss why){return why==Miss::fade||why==Miss::levels;}
// Why a capture was not kept (counted; the shape stays on today's path).
enum class Refusal : std::uint8_t {
    kind,     // a record kind the prepared draws do not take (split, projected, paired, warped...)
    single,   // the single-texture program (hard rule 1: stays on today's path)
    batches,  // a list of several batches
    span,     // no unbroken capture (the list was submitted or split during the draw)
    size,     // too many words
    layout,   // the uniform rows are not all float32 data of the capture
    kick,     // the capture's indexed draws are not the runs a native draw would send
    palette,  // the palette placement does not give the rows sent
    rows,     // the model or fog rows do not give the rows sent
    textures, // a texture is not immutable or not in the cache
    texgen,   // a texgen reads a position matrix slot or another unplannable row
    konst,    // the TEV constant colours of the words are not the plan's
    pool,     // no slot or no room in the pool
    path,     // today's path did not reach its submit (key miss, list interpreted, refused plan)
    passing,  // a fade or a level of detail at the submit (temporary)
    units,    // a texture unit the material does not use holds an image of another renderer (gx_pica.cpp beginBlockCapture)
    culled,   // the resident cull left the whole list out: no words to keep this picture
    count
};
inline constexpr const char* refusalNames[unsigned(Refusal::count)]{
    "kind","single","batch","span","size","layout","kick","pal","rows","tex","texgen","konst","pool","path","passing","units","culled"};
// A refusal that follows from what the shape is (its record, material or
// textures), not from this picture: the shape rests for restStructural
// pictures at once. The others depend on the picture (the command buffer,
// the pool, the route today's path took, a fade, another renderer's binding,
// the camera).
inline bool structural(Refusal why){
    return why!=Refusal::span&&why!=Refusal::pool&&why!=Refusal::path&&why!=Refusal::passing&&why!=Refusal::units&&why!=Refusal::culled;
}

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
    // farLights (gx_rigid_vertex.hpp): the far ones among the light rows
    // (their rows already moved behind the others): the words' loop counts
    // and b1 hold for this split only.
    unsigned farLights{};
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

// ---- the skin palette of a skinned shape ----
// The palette of a merged skin list as today's replay places it
// (gx_command_draw.cpp nativeReplay with rec.skinEntries): the plan's palette
// facts reset as blocks::placePalette resets them, the first matrix at
// `position` and the compact restart (their success decides as today's does;
// with one entry rows 3-5 keep the first matrix's normal rows), the recorded
// order (none for a merged list), gx::placeReusedSkinPalette of `generation`
// under `header` (skin::headerOf of the list, null when it has none: today's
// path passes the same), the entry count it placed must be `entries`, the
// recorded offsets (all -1 after a skin placement) must be the plan's, then
// the record origin folded into every placed row exactly as
// finishCompactRigidUniforms folds it (double precision, all or nothing).
// False: today's replay refuses this bank (its group fallback draws the list)
// or would lay the palette out differently.
// `why`: 0 the first matrix or the recorded order, 1 the skin palette (the
// bank's words, the header, the rows), 2 another entry count, 3 the offsets,
// 4 the origin fold.
bool placeSkinPalette(const gx::CommandRegisters& r,unsigned position,const blocks::PaletteShape& shape,std::uint32_t generation,
                      const skin::MergedHeader* header,unsigned entries,gx::RigidVertexPlan& plan,unsigned* why=nullptr);

// ---- the TEV constant colours ----
// Where a capture holds the constant colours of the six combiner stages
// (registers 0x0c3, 0x0cb, 0x0d3, 0x0db, 0x0f3, 0x0fb) and of the combiner
// buffer (0x0fd): word indices, -1 when the capture does not write one.
struct KonstPlaces { std::array<std::int16_t,7> at{-1,-1,-1,-1,-1,-1,-1}; };
// False when a register is written twice, through a byte mask, or past the
// indices a KonstPlaces holds, and when `words` are not whole commands (a
// command cut short, or a word left over after the last one).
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

// ---- the indexed draws ----
// pica_indexed::words with the index buffer word and the count: `address`
// is (physical address of the indices - vertex buffer base) | 0x80000000.
void writeKick(std::uint32_t* out,std::uint32_t address,std::uint32_t count);
// The index buffer word of a run that starts `first` indices into a list of
// 16-bit indices whose own word is `address` (what C3D_DrawElements computes
// for indices + first: the physical address grows by two bytes an index).
constexpr std::uint32_t runAddress(std::uint32_t address,std::uint32_t first){return address+2u*first;}
// The indexed draws of a native draw: one per run of `runs`, or one of the
// whole list (`count` indices) when `runs` is null; kickWords(...) words.
inline unsigned kickWords(const gx::resident_cull::Runs* runs){return (runs?runs->size:1u)*pica_indexed::count;}
unsigned writeKicks(std::uint32_t* out,std::uint32_t address,std::uint32_t count,const gx::resident_cull::Runs* runs);
// A capture's words: whole commands (parameter, header, more parameters,
// padded to an even count), the state, then one or more indexed draws and
// nothing else. Returns the state's length (the index of the first draw) and
// `kicks` the number of draws; -1 when the words are not whole commands,
// hold no draw, or hold anything but draws after the first one.
int splitCapture(std::span<const std::uint32_t> words,unsigned& kicks);
// The draw `n` of a split capture: its index buffer word and index count.
inline std::uint32_t kickAddress(std::span<const std::uint32_t> words,unsigned state,unsigned n){
    return words[state+n*pica_indexed::count+pica_indexed::addressWord];
}
inline std::uint32_t kickCount(std::span<const std::uint32_t> words,unsigned state,unsigned n){
    return words[state+n*pica_indexed::count+pica_indexed::countWord];
}
// Verify mode: the native draw's words against the words today's path sent
// for the same shape under a capture. `nativeCulled`/`todayCulled`: the cull
// left the whole list out (nothing sent). `available`: a capture was made
// (today's path reached its submit in one unbroken run); without one there
// is nothing to compare (`unavailable`). Any word today's path sent that the
// native draw would not send, or the reverse, is `different`, the draws
// included.
enum class Verdict : std::uint8_t {equal,different,unavailable};
Verdict compareVerify(std::span<const std::uint32_t> native,bool nativeCulled,bool available,
                      std::span<const std::uint32_t> today,bool todayCulled);

// ---- the texture registers a draw samples through ----
// The BP words resolveCommandTexture (gx_texture_commands.cpp) reads for one
// map, at the map's offset: mode (0x80), lod (0x84), image attributes (0x88),
// the two cache regions (0x8c, 0x90), the image token (0x94) and the TLUT
// select (0x98), with their validity. The record key's texture part is a
// 32-bit hash of the bank's texture words (gx_commands.cpp): equal hashes do
// not prove equal words, these do. Equal words name the same image and
// sampler while the token's registration lives: a token is never given to
// another image (gx_state.cpp registerTexture counts handles up).
struct TextureWords {
    std::array<std::array<std::uint32_t,7>,3> words{};
    std::array<std::uint8_t,3> valid{},map{};
    std::uint8_t count{};
};
void takeTextureWords(const gx::CommandRegisters& r,const std::array<std::uint8_t,3>& maps,unsigned count,TextureWords& out);
bool sameTextureWords(const gx::CommandRegisters& r,const TextureWords& kept);
// The TLUT load resolveCommandTexture takes for a paletted image of `colors`
// entries on `map` (gx_texture_commands.cpp: the first load with entries at
// the select's offset and enough of them decides; none while the loads
// overflowed): its token, 0 for none. A draw takes the same token as the
// capture or misses; that token's image must be immutable (a copy image's
// palette is rewritten in place, gx_copy_execution.cpp), so the resolver's
// palette match (texturePaletteMatches) holds while it is registered. Loads
// the resolver does not take may change freely.
std::uint32_t selectedTlut(const gx::CommandRegisters& r,unsigned map,unsigned colors);
// The sampling decision bindGxTexture takes for each of the material's own
// units (worldMips: whether generated levels may be read, and the alpha
// threshold they are made under): gx_world_mips.hpp worldMipUse of the
// unit's coordinate in a static-list draw, as nativeReplay passes it, one
// word per unit (0 past `originalTextures`). It reads registers the trimmed
// record key and the texture words do not hold (the indirect stage words
// 0x10-0x1f, the alpha compare, the depth and blend modes, an affine
// position texgen's matrix): a prepared draw is used only under the same
// decision.
using MipUses=std::array<std::uint32_t,3>;
MipUses mipUses(const gx::CommandRegisters& r,const gx::PicaMaterialPlan& material,unsigned originalTextures);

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
// What moved first when sameTexgenInputs is false (the report names texgen
// misses by it): a texture matrix row (XF below 0x400, an animated texture
// matrix), a post matrix row (0x500-0x5ff), the texgen or post-texgen words
// (0x1040-0x1057) or a validity bit alone; changedNothing when nothing moved.
enum TexgenChange : unsigned {changedMatrix,changedPost,changedWords,changedValidity,changedNothing,texgenChangeKinds};
TexgenChange texgenChange(const gx::CommandRegisters& r,const TexgenInputs& plan,const std::uint32_t* kept);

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
    // Today's record the words were captured from (gx_command_draw.cpp
    // NativeShapeRecord): the lookup must still find this one and accept it.
    const void* record{};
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
    // `programLights`: the light loop count of the capture's plan (the
    // vertex variant key reads it).
    // `programVariant`: the vertex variant program the capture ran (0: the
    // general program); the draw binds it and is made only while today's
    // draw would run the same one.
    ColorShape color{};std::uint8_t required{},lights{},farLights{},programLights{},programVariant{};
    bool fogPrimaryAlpha{},fogPrimaryRed{},fogUnit{},fogEnabled{};
    // Texgen inputs (their snapshot follows the state words).
    TexgenInputs texgen{};
    // Textures: the cache slot and storage of each unit, touched per draw;
    // the material's own units (the rest is the fog ramp of fogRampFunction).
    // Every draw compares the sampled maps' register words (TextureWords),
    // the TLUT load a paletted image takes (selectedTlut) and the sampling
    // decision (mipUses) exactly; when the registration serial moved, the
    // images are looked up again by token without side effects
    // (gx_command_draw.cpp linkTexturesHold): handle, pixels and cache slot
    // as captured, the palettes still registered and immutable.
    std::uint8_t textureUnits{},originalTextures{},fogRampFunction{};
    TextureWords textureWords{};
    std::array<gx::TextureHandle,3> textureHandles{};
    std::array<const void*,3> texturePixels{};
    std::array<std::int16_t,3> textureSlots{-1,-1,-1};
    std::array<const void*,3> textureData{};
    MipUses mipUses{};
    // Paletted units: the TLUT token the resolver takes and the image's
    // colour count (0: not paletted).
    std::array<std::uint32_t,3> paletteTokens{};std::array<std::uint16_t,3> paletteColors{};
    // TEV constant colours: their places, the values the copies get, the
    // colour registers those were planned from, and the plans whose structure
    // a new plan must keep (refreshNativeConstants's checks).
    KonstPlaces konst{};bool konstPatchable{};
    std::array<std::uint32_t,7> konstNow{};LiveColors colors{};
    gx::PicaMaterialPlan material{},colorMaterial{};
    // The band's upper alpha (RasterPlan::alphaBandUpper, 0-254): a value,
    // not a flag (appendAlphaBand plans the band's constant from it).
    bool alphaBand{},alphaInterval{};std::uint8_t alphaBandUpper{};
    // Facts of the record its counters need (countReplayedFallback, the
    // static cache's palette replays).
    bool alphaRelaxed{},compactPalette{};
    // A skinned shape (NativeShapeRecord::skinEntries): the palette entries
    // its record places from the bank's skin palette (placeSkinPalette); 0:
    // a rigid shape (blocks::placePalette).
    std::uint8_t skinEntries{};
    // Rest rule (M1's directGaveUp): three misses in a row rest the shape.
    std::uint8_t missStreak{};std::uint32_t restUntil{},lastPicture{};
};
static_assert(alignof(Prepared)<=8);
static_assert(std::is_same_v<decltype(Prepared::alphaBandUpper),decltype(gx::RasterPlan::alphaBandUpper)>);
struct Statistics {
    std::uint64_t seen{},drawn{},culled{},captures{},recaptures{},wordsCopied{},rowsMade{},fogMade{},konstPlanned{};
    std::array<std::uint64_t,unsigned(Miss::count)> misses{};
    std::array<std::uint64_t,unsigned(Refusal::count)> refusals{};
    // Verify: compares made, their verdicts, and the coverage of the equal
    // ones (both drew: nonempty; both culled whole; nonempty with more than
    // one run) and of the different ones (by words, or a whole cull on one
    // side only).
    std::uint64_t checked{},equal{},different{},verifySkipped{};
    std::uint64_t equalDrawn{},equalCulled{},equalRuns{},differentWords{},differentCull{};
    // Store: captures written over their slot's words, slots of a tape made
    // again taken back, slots taken from another shape, pools emptied whole.
    std::uint64_t recycles{},evictions{},clears{},orphans{};
    // Draws whose words were already in the command buffer when something
    // failed (never expected: counted, the draw is lost for this picture).
    std::uint64_t surprises{};
    // Textures resolved again after the registration serial moved and found
    // to be the same images in the same storage (the words were kept).
    std::uint64_t textureProofs{};
    // Skinned shapes (merged skin lists): seen, drawn or culled from their
    // prepared words, and verify compares of them found equal.
    std::uint64_t skinSeen{},skinDrawn{},equalSkinned{};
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
    // A slot for a capture of this shape: the one its word names; else one
    // of the same list and generation not drawn in this picture or the one
    // before (left by a tape made again: its shapes start from word 0, and
    // the old slot would hold its words until evicted); else a free one;
    // else, when `evict`, the one used longest ago (not in `picture`). A slot
    // taken for another shape gets a new serial; its storage is kept.
    Prepared* claim(std::uint32_t word,const void* list,std::uint32_t listBytes,std::uint32_t generation,std::uint32_t picture,
                    bool evict=true);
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
void patchCopy(std::uint32_t* copy,const std::uint32_t* kept,const Prepared& p,const gx::RigidVertexPlan& plan,const std::array<std::uint32_t,7>& konst);
constexpr unsigned maxStateWords=2048;
// ---- the checks of a native draw (linkPicaDraw) ----
// Today's record of the shape as today's lookup finds it (nativeFind with
// the state key's parts): which, its batches, kept whole or not, and
// sameRecordInputs.
struct RecordFacts {
    const void* record{};unsigned batchCount{};bool partial{},sameInputs{};
};
// The live facts a prepared draw is compared with, asked in the checks'
// order (a fact is only paid for when the checks before it passed).
// gx_command_draw.cpp answers from the live state, the host tests from
// their own.
class Live {
public:
    virtual bool materialEpoch(std::uint32_t& epoch)=0;   // tape::materialEpoch
    virtual std::uint32_t cacheEpoch()=0;                  // the compact cache's
    virtual std::uint32_t indexEpoch()=0;                  // residentIndexEpoch
    virtual std::uint32_t storageSerial()=0;               // gxTextureStorageSerial
    virtual std::uint64_t registrationSerial()=0;          // gx::textureRegistrationSerial
    // The images again by token after the registration serial moved
    // (linkTexturesHold; true keeps p.registration up to date).
    virtual bool texturesHold(Prepared& p)=0;
    virtual std::uint32_t switches()=0;                    // linkSwitches
    virtual std::uint32_t mipBias()=0;                     // linkMipBias
    virtual const gx::TargetExtent& extent()=0;            // gx::currentTargetExtent
    virtual bool recordStore()=0;                          // features More::recordStore
    // The state key's parts (nativeStateKey of p's generation and list) and
    // today's record under that key.
    virtual RecordFacts record(const Prepared& p,std::array<std::uint32_t,6>& parts)=0;
    // The model rows for the live projection and colour registers; null
    // where the planner refuses (linkModelRows).
    virtual const ModelRows* modelRows(std::uint8_t required)=0;
    // This draw's vertex fog plan (no fog when vertex fog is off); null
    // where the planner refuses.
    virtual const gx::VertexFogPlan* fog()=0;
    virtual const FogRows* fogRows(const gx::VertexFogPlan& fog,bool primaryAlpha,bool primaryRed)=0;  // linkFogRows
    // The TEV colours planned again (planLinkKonst: sets p.konstNow and
    // p.colors); false where that refuses.
    virtual bool planKonst(Prepared& p,const gx::VertexFogPlan& fog)=0;
    // The vertex program today's draw of these rows would run
    // (linkPicaVariant: 0 the general program, else a variant).
    virtual unsigned variant(const gx::RigidVertexPlan& plan,unsigned lights)=0;
    // A skinned shape: the merged header of its list (skin::headerOf of
    // p.list and p.generation, as nativeReplay asks it), null when none.
    virtual const skin::MergedHeader* skinHeader(const Prepared& p)=0;
protected:
    ~Live()=default;
};
// The checks of a native draw after the store lookup and the rest rule
// (linkPicaDraw), in order: the material epoch, the cache epochs, the
// textures (storage, register words, selected TLUTs, the images when the
// registration moved, the mip sampling decision), the switches and mip
// bias, the target and matrix selectors, the state key's parts, today's
// record, the texgen inputs (`kept`: the prepared state words, the texgen
// snapshot behind them), then the rows: model, fog, the fog ramp's curve,
// the TEV colours, the palette (a skinned shape's from the bank's skin
// palette: Miss::skin where that is refused, Miss::palette where it lays the
// rows out differently) and the draw's rows, and the program.
// Miss::count when every check passed: `plan` then holds this draw's rows
// and p.konstNow its TEV colours.
// `part`: on a Miss::state, the first part of the state key that moved (the
// order of nativeStateKey: bp, texture, cp, xf, matrix, target).
Miss check(Prepared& p,const gx::CommandRegisters& r,const std::uint32_t* kept,Live& live,gx::RigidVertexPlan& plan,unsigned* part=nullptr);
// The cache keys of the rows linkPicaDraw keeps between draws. Model rows:
// equal inputs (the colour registers, the projection, the required
// channels, the lit-alpha switch) give equal rows.
struct ModelKey {
    ColorInputs inputs{};std::array<float,16> projection{};
    std::uint8_t required{};bool litAlpha{};
};
void takeModelKey(const gx::CommandRegisters& r,std::uint8_t required,const std::array<float,16>& projection,bool litAlpha,ModelKey& out);
bool sameModelKey(const gx::CommandRegisters& r,std::uint8_t required,const std::array<float,16>& projection,bool litAlpha,const ModelKey& kept);
// Fog rows: the target's logical width, the constant ramp switch, whether
// the fog was planned (vertex fog on), the fog unit and the primary flags
// (the rows also follow the fog plan, by its own serial).
std::uint32_t fogRowsKey(unsigned logicalWidth,bool constantRamp,bool planned,bool fogUnit,bool primaryRed,bool primaryAlpha);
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
// captures, work and store, 3 refused captures, 4 timing, 5 verify), each
// under 253 characters with a buffer of that size, whatever the counts
// (counts in at most six characters: 12345, 123k, 12M...). `pictures`:
// pictures counted; `time`: the average microseconds of the timed shapes by
// outcome and how many were timed (one shape in 32, at a phase that moves
// every picture, from linkPicaDraw's start to its end): drawn from the
// prepared words, left out whole by the cull, left to today's path (the
// checks only; today's draw is not part of it).
struct Timing {
    std::array<double,3> micro{};          // drawn, culled, missed; 0 when none was timed
    std::array<std::uint64_t,3> shapes{};
};
constexpr unsigned reportLines=6;
// Verify's verdict over a whole run: "DIFFERENT" when any compare differed,
// "NO COVERAGE" when no nonempty draw was compared equal, "PARTIAL" when
// fewer than nine in ten of the compares asked for could be made
// (verifyCoverage: made / (made + unavailable)), else "PASS".
const char* verifyVerdict(const Statistics& s);
double verifyCoverage(const Statistics& s);
int formatReport(char* out,std::size_t size,unsigned line,Mode mode,const Statistics& s,const Store& store,double pictures,const Timing& time);
}
