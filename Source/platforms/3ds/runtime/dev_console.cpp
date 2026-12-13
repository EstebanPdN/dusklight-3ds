#include "companion_game.hpp"
#include "dev_console.hpp"
#include "beta_screen.hpp"
#include "benchmark_input.hpp"
#include "story_chapter_pad.hpp"
#include "core_probe.hpp"
#include "release.hpp"
#include "build_identity.hpp"
#include "tour_card.hpp"
#include "frame_telemetry.hpp"
#include "gpu_sync.hpp"
#include "gpu_list_capture.hpp"
#include "pgo.hpp"
#include "gpu_canary.hpp"
#include "bootstrap.hpp"
#include "tour_elapsed.hpp"
#include "tour_cadence.hpp"
#include "tour_visual_capture.hpp"
#include "measured_dump.hpp"
#include "model_lod.hpp"
#include "mirror_draw_probe.hpp"
#include "helpers/native_effects.h"
#include "tour_route.hpp"
#include "core_idle.hpp"
#include <3ds.h>
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <malloc.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef DUSK_DUMP_BUILD_ID
#define DUSK_DUMP_BUILD_ID "unavailable"
#endif
// A test build's own tour options (Build/forge-test build.sh writes the file
// into its workspace copy of the tree; the repository has none). They come
// first in the options text, so they win over tour-auto.txt and
// tour-options.txt words of the same name.
#if __has_include("tour_build_options.inc")
#include "tour_build_options.inc"
#endif
#ifndef DUSK_TOUR_BUILD_OPTIONS
#define DUSK_TOUR_BUILD_OPTIONS ""
#endif
extern "C" void OSReport(const char*,...);
// forge.test's device port (device/port.c) supplies the run's frame count:
// the protocol passes the case number there (tour option cases=frames).
// Absent from every other build: the weak reference is then null.
extern "C" unsigned ft_frames(void) __attribute__((weak));
namespace dusk::native {
namespace {
constexpr char tourBinaryHeader[]="build=" DUSK_DUMP_BUILD_ID "\ncompiled=" __DATE__ " " __TIME__ "\n";
constexpr char dataRoot[]="sdmc:/3ds/DuskLight";
#if defined(DUSK_ALPHA32_DIAGNOSTIC)
constexpr char statePath[]="sdmc:/3ds/DuskLight/alpha32-tour-state.txt";
constexpr char firstTourReceipt[]="sdmc:/3ds/DuskLight/alpha32-tour-started.txt";
#else
constexpr char statePath[]="sdmc:/3ds/DuskLight/alpha31-tour-state.txt";
constexpr char firstTourReceipt[]="sdmc:/3ds/DuskLight/alpha31-tour-started.txt";
#endif
constexpr unsigned stageTotal=sizeof(zoneStages)/sizeof(*zoneStages);
constexpr unsigned roomTotal=sizeof(zoneRooms)/sizeof(*zoneRooms);
// libctru console: 40 x 30 cells of 8 px. Never print in the last cell of the
// last row or end a line there: the console would scroll.
#define C_RST "\x1b[0m"
#define C_HDR "\x1b[33;1m"
#define C_DIM "\x1b[37m"
#define C_VAL "\x1b[37;1m"
#define C_OK  "\x1b[32;1m"
#define C_BAD "\x1b[31;1m"
#define C_CYN "\x1b[36;1m"
enum Page {pageStats,pageZones,pageTest};
DevGameHooks hooks;
DevGameStatus last;
int page=pageStats;
bool dirty=true,exitRequested,chordLatched,selectHeld;
std::uint64_t exitArmedUntil,noticeUntil;
char notice[44];
float smoothLoop,smoothExec,smoothTicks;
// Game speed: original 30 Hz ticks run per second of real time, in percent.
int gameSpeedPercent(){return smoothLoop>0?int(smoothTicks*(1000.0f/30.0f)/smoothLoop*100.0f+0.5f):0;}
// ZONES page
constexpr int listRow=6,listRows=20;
int selectedStage,selectedRoom=zoneStages[0].primary,selectedForm,listTop;
unsigned repeatHold;

std::uint64_t seconds(std::uint64_t ticks){return ticks/SYSCLOCK_ARM11;}
void say(const char* text){
    std::snprintf(notice,sizeof(notice),"%s",text);noticeUntil=svcGetSystemTick()+4ull*SYSCLOCK_ARM11;dirty=true;
}
bool directory(const char* path){
    if(!mkdir(path,0777))return true;
    struct stat info{};
    return errno==EEXIST&&!stat(path,&info)&&S_ISDIR(info.st_mode);
}

// ---- automatic test ----
enum TourState {tourIdle,tourWarp,tourLoad,tourSettle,tourRun,tourDump};
enum TourMode {modeMain,modeStages,modeRooms,modeRandom,modeStory,modeEverything,modeTotal};
// The random test: this many zones drawn from every room of every stage, in
// a random order, each in a random state (dev_console only picks the seed;
// game_startup.cpp turns it into clothes, sword, shield, items, hearts and
// time of day). The seed is kept in tour-state.txt, so a restart after a crash
// continues the same plan, and tour-options.txt seed=... replays it.
constexpr unsigned randomZones=94;
constexpr const char* modeNames[]{"main","stages","rooms","random","story","everything"};
// frames: the phase's length in logic ticks (route=ticks, the default), or
// in pictures with route=pictures (the behaviour before 2026-12-03). The
// target phase is longer in game time: harness.targetTicks.
struct Phase {const char* name;unsigned frames;};
// The still and plain phases both hold still, one after the other: still
// with the native effects on, plain with them off (shadows, the world
// particle system, bloom and haze). Their difference is what the effects cost
// in that zone. (The idle phase cannot serve: it runs right after arrival,
// with caches cold.) The plain phase stays out of the zone's overall figures.
// Between them the onecore phase holds still with the second-core worker off
// (gx_worker.hpp): still minus onecore is what the worker gains in that zone
// on the machine the test runs on, which no emulator run can tell. It stays
// out of the overall figures too, and is the still phase again when the
// worker is off anyway.
// The last phase holds still with the detailed profiler on (two sparse reports).
// After it the menu phase opens the game's collection screen (START), holds
// it and closes it: the cost of the game's own 2D menus, which the owner
// reported as the slowest part (Alpha 7). It comes last so that a menu that
// does not close cannot change what the other phases measure.
constexpr Phase phases[]={{"idle",60},{"camera",90},{"walk",150},{"action",120},{"target",60},{"items",120},{"still",60},{"onecore",60},{"plain",60},
    {"profile",62},{"menu",150}};
constexpr unsigned phaseCount=sizeof(phases)/sizeof(*phases),menuPhase=phaseCount-1,profilePhase=phaseCount-2,plainPhase=phaseCount-3,
    oneCorePhase=phaseCount-4,stillPhase=phaseCount-5,actionPhase=3,targetPhase=4;
// The still phase's program (views, sweep, worst view, A/B blocks) tags its
// pictures with telemetry phase numbers past the table's.
enum ProgramTag:unsigned {viewTag=phaseCount,sweepTag,worstTag,abBaseTag,abFlipTag};
// Phases left out of a zone's overall figures (profile frames are flagged).
// The A/B blocks are not the build as it is (state 1), nor ordinary play.
constexpr std::uint32_t apartPhases=(1u<<plainPhase)|(1u<<menuPhase)|(1u<<oneCorePhase)|(1u<<abBaseTag)|(1u<<abFlipTag);
bool menuPhaseOn=true;
// This start draws on the second core (game_startup.cpp tells; devConsoleSecondCoreState).
bool secondCoreOn=true;char secondCoreWhy[24]{};
unsigned workerStrikes=0;int realSpeedMode=-1;
// The probe of the other cores at the end of a test that ran every zone
// (core_probe.hpp); tour-options.txt probe=0 leaves it out.
bool coreProbeOn=true;
bool plainActive;int plainSaved[3];
void setPlain(bool on){
    if(on==plainActive)return;
    plainActive=on;
    using namespace dusk::native_effects;
    if(on){plainSaved[0]=shadows;plainSaved[1]=particles;plainSaved[2]=bloom;shadows=particles=bloom=0;}
    else{shadows=plainSaved[0];particles=plainSaved[1];bloom=plainSaved[2];}
}
// The still phase measures the second-core worker on (and not resting), the
// onecore phase right after it the worker off.
SecondCoreTest secondCoreState=SecondCoreTest::play;
void setSecondCore(SecondCoreTest state){
    if(state==secondCoreState)return;
    secondCoreState=state;
    if(hooks.secondCore)hooks.secondCore(state);
}
struct Entry {std::uint16_t room;std::uint8_t stage,form;};
int roomSurveyPoint(const Entry& entry){
    const auto& room=zoneRooms[entry.room];
    // Ordon's point 2 is by exit 1. The hardware roll route crossed into the
    // ranch before the room was measured. Use the village story spawn for
    // the survey, leaving manual travel and exit traversal intact.
    if(room.room==0&&room.point==2&&!std::strcmp(zoneStages[entry.stage].stage,"F_SP103"))return 22;
    return room.point;
}
Entry entries[roomTotal+stageTotal];
unsigned entryCount;
struct Tour {
    int state{tourIdle},mode{modeEverything},scale{100};
    std::uint32_t seed{};
    bool idleDump{},targetProfile{},fullDumps{},autoExit{},bootWarp{},moved{},died{},restarting{},invalidPosition{},roomRetry{};
    unsigned index{},limit{},phase{},phaseFrame{},waitFrames{},stableFrames{},failures{},finished{},diedPhase{};
    // Pictures of the menu phase the game was paused in (its menu was open).
    unsigned menuPictures{},blockedDoorInputs{};
    // Pictures an arrival event held the room's start, and pictures of the room
    // an event ran in. Alpha 24's console run measured four zones with a message
    // window up (14-19 ms of 2D per picture that the room itself does not cost).
    unsigned arrivalEventPictures{},eventPictures{};
    // The room case's start in logic ticks (P64): the offset of route tick 0
    // in the picture it began inside (0: none, or at a picture's start), and
    // the loop's tick counts of the load's first tick, of arrival (the first
    // of the ticks it held for) and of route tick 0 (report.txt [harness]).
    unsigned routeStart{};
    std::uint32_t loadLogicTick{},arrivalLogicTick{},routeLogicTick{};
    // startTick is this launch's start; elapsedBefore the test time of the
    // launches before a restart (crash or stuck zone), and startedMs the
    // wall clock (osGetTime) of the test's first start. Alpha 6 reset the
    // elapsed time on every restart.
    std::uint64_t startTick{},elapsedBefore{},startedMs{},zoneTick{},loadTicks{},rejected0{},degraded0{};
    std::uint32_t sceneChanges0{};
    unsigned storyFirst{}, forensicBuckets{}, slowRoomDumps{}, lastSlowRoom{};
    TourVisualSchedule visualSchedule;
    struct StoryRun {
        story::Phase phase{story::loading};
        unsigned facts{}, rendered{}, startScene{}, destinationFrames{}, cutsceneFirst{}, cutsceneLast{},
            enemyPeak{}, damageSamples{}, midnaPictures{}, lanternPictures{}, attackPictures{};
        bool cutsceneSeen{}, portalInitiallyOpen{}, portalActivated{}, passedWaypoint{};
        unsigned playableTicks{};
        unsigned lastPortalSample{~0u};
        float startX{}, startZ{}, furthest{};
        story::Change change{};
        story::ChapterEvidence chapterEvidence{};
        story::PortalWarpProof warpProof{};
        char originStage[9]{};
        int originRoom{-1}, originPoint{-1}, originLayer{-1};
        bool originWolf{};
    } storyRun;
    std::size_t logMark{};
    char dir[64]{},zoneDir[112]{};
    // The game's first own scene change request after the zone's travel
    // (during the load too), as logged by game_startup.
    char leftBy[200]{};
} tour;
std::uint64_t elapsedSeconds(){return tour.elapsedBefore+seconds(svcGetSystemTick()-tour.startTick);}
// ---- harness options (2026-12-03) ----
// Tour words read with route::findOption (tour_route.hpp), from the build's
// own options, tour-auto.txt and tour-options.txt, and kept in the
// checkpoint (harness=). Every one is off or as before when absent, except
// route=ticks and reseed=1 (game time and the room's random generator; the
// route=pictures word restores the picture-keyed route of Alpha 31).
//   route=ticks|pictures  phases and inputs counted in logic ticks (default) or pictures
//   reseed=0|1            reseed the random generators when a room case's phases begin (ticks only)
//   tick_scale=150        percent: a phase of the table lasts frames*tick_scale/100 logic ticks
//                         (150: about the pictures the console showed per phase before)
//   views=0..4            the still phase turns the camera to that many absolute headings
//                         (spawn camera + 0/90/180/270 degrees), each held view_ticks
//   view_ticks= turn_ticks=  ticks a view is held (100) / a turn may take at most (240)
//   view_shots=1          a top-screen BMP at the end of each held view
//   sweep=1               one camera turn of 360 degrees timed by 30-degree buckets,
//                         then the slowest heading held as a fifth view ("worst")
//   sweep_ticks=          longest sweep (600 ticks)
//   ab=NAME[,NAME...]     in-run A/B of up to four switches at the end of the still
//                         phase: a features.txt name, logic:NAME (logic.txt), pace:capN or
//                         pace:debtN (tick-pace.txt, needs real speed on), effects,
//                         omitlink, omitmirror or omitroom (Mirror Chamber probes)
//   ab_pictures= ab_blocks=3|5 ab_settle=  pictures per block (60), blocks, pictures
//                         left out of each block after a toggle (2)
//   ab_shots=1            save the settled control and first variant view (10 and 11)
//   target_ticks=         the target phase's length before the tour's scale (300 ticks at the
//                         protocol's scale=250)
//   target_pictures=150   the target phase is then held until it had this many pictures
//                         (measured, any picture rate), at most 900 ticks longer; 0: ticks only
//   action_slots=6        the action phase lasts at least this many 40-tick action slots
//                         (tour_route.hpp actionInput; 0: the table's length only)
//   event_hold=600        a game event inside the camera..items phases pauses the phase's
//                         clock, at most this many ticks per phase (eventHoldOpen, L31b);
//                         0: the event's ticks count as before
//   view_body=0|1|2       view turns first turn Link's body toward the view: 1 the wolf only
//                         (his camera springs back behind him at rest), 2 both forms, 0 never
//   idle_cores=0,2        per-core idle counters (core_idle.hpp): a lowest-priority counting
//                         thread on each listed core (core 1 refused); report.txt [cores]
//   menu_ticks=           the menu phase's length, unscaled (0: the table's)
//   ring=N                the menu phase opens the item wheel N times instead of the
//                         collection screen: D-pad Up or Down, the circle pad turns the
//                         wheel, X or Y sets the item, B closes it (players' wheel freeze)
//   route_log=1           a per-tick route.csv in each room case's folder
//   hero_tunic=1          use the hero's clothes with the usual seeded equipment
//   export=DIR            copies of per-case files (case-NNN-report.txt, -measure.txt,
//                         -route.csv) and, at the end, ab.csv view-results.csv sweep.csv story.csv
//   cases=N[,N...]|frames run these one-based cases in this order in one boot
//                         (frames: forge.test's run frame count names the case)
struct HarnessOptions {
    bool ticks{true},reseed{true},viewShots{},abShots{},sweep{},routeLog{},caseFromFrames{},heroTunic{};
    unsigned views{},viewTicks{100},turnTicks{240},sweepTicks{600},targetTicks{300},menuTicks{},tickScale{150};
    unsigned targetPictures{150},actionSlots{6},viewBody{1},idleCores{},eventHold{600};
    unsigned abPictures{60},abBlocks{3},abSettle{2},abCount{},ring{};
    char ab[4][24]{};
    char exportDir[64]{};
    unsigned cases[32]{},caseCount{};
} harness;
// The public build's console never runs the automatic test (the beta screen
// replaces it): there the words are fixed to Alpha 31's picture route with
// nothing added, and the functions below return at once so the compiler drops
// their code (about 26 KB).
#if defined(DUSK_GAME_DIAGNOSTICS)
constexpr bool harnessBuilt=true;
#else
constexpr bool harnessBuilt=false;
#endif
bool programAsked(){return harnessBuilt&&(harness.views||harness.sweep||harness.abCount);}
// The still phase's program, one step after the other.
enum StillStep:std::uint8_t {stillBase,viewTurn,viewHold,sweepTurn,worstTurn,worstHold,abRun,stillDone};
struct ViewResult {int target{},reached{};float position[3]{};unsigned pictures{},firstFrame{},lastFrame{};double ms{};bool ok{},taken{};};
struct AbResult {
    unsigned sw,block,state,firstFrame,lastFrame,pictures,ticks;
    float seconds,mean,p95,exec,update,paint,draw,gpu,gpuWait,draws,x,y,z,yaw;
};
struct RouteSample {std::uint32_t tick;std::uint16_t phaseTick;std::uint8_t phase,step,flags;std::int16_t linkYaw,cameraYaw;std::uint16_t proc;float x,y,z;};
static_assert(sizeof(RouteSample)==28,"route samples: 8192 of them in one heap block");
constexpr unsigned routeSampleCapacity=8192;
// One room case's run: game time, the spawn headings, the latest tick sample,
// the still program and what each phase achieved.
struct CaseRun {
    std::uint32_t routeTick{},seed{};
    TourTick tick{};
    // held: the phase passed its length without ending (no carry, see stepTour).
    bool haveTick{},spawnKnown{},held{},wasActing{};
    int spawnLinkYaw{},spawnCamYaw{};
    std::uint16_t lastEquip{0xffff};
    route::CameraSteer camera;
    route::BodyTurn body;
    route::Coverage coverage;
    StillStep step{stillBase};
    unsigned stepTicks{},stepPictures{},view{},holdBase{};
    int target{};
    ViewResult views[5];
    route::YawBuckets buckets;
    int sweepTurned{},sweepLastYaw{},worst{-1};
    // The sweep's push, one tick in several when the camera turns faster than
    // 2 degrees a tick: yaw owed and the turn of the last pushed tick.
    int sweepDue{},sweepStep{};
    // The camera did not answer the C-stick (views and sweep left out).
    bool cameraFixed{};
    unsigned abSwitch{},abBlock{},abPicture{},abResults{};
    // A game event inside a route phase (L31b, eventHoldOpen): this picture's
    // ticks that did not move the phase's clock (held, or the rewind of an
    // action slot played again), all such ticks before this picture, whether
    // the last tick was held, the held ticks per phase, the replayed action
    // ticks, the phases whose cap ended a hold, and an event that outlived the
    // cap (not held again until it ends).
    unsigned pictureHeld{},stalled{},holdTicks[phaseCount]{},replayTicks{};
    std::uint32_t holdCapped{};
    bool lastHeld{},holdSpent{};
    // The action phase's plan (tour_route.hpp actionPlan, L31b): its first
    // place (x, z), the planned slot, its plan, the slots planned as a roll
    // back toward that place, and the farthest Link went from it.
    bool actionAnchorSet{};
    float actionAnchor[2]{},actionDrift{};
    unsigned actionPlanSlot{~0u},homePlans{};
    route::ActionPlan actionPlan;
    route::AbBlock block;
    AbResult ab[20];
    bool abFlipped{};
    // features::Mask: 37 improvements; a 32-bit copy lost hudchange, glowend and the
    // other ids from 32 on, and ab= left them out as "no switch" (Beta 03 A1).
    features::Mask abSavedWithout{};unsigned abSavedMoreWithout{};
    std::uint64_t lastSubmit{};
} caseRun;
RouteSample* routeSamples;unsigned routeSampleCount;
// Per-core idle counters (idle_cores=, core_idle.hpp): the room case's wall
// and idle time per phase. Read only when a case begins and when its phase
// changes; nothing per picture, nothing at all without idle_cores=.
coreidle::Book coreBook;
void coreIdleMark(unsigned next){
    if constexpr(!harnessBuilt)return;
    if(!coreBook.open)return;
    std::uint32_t units[coreidle::maxCores];coreidle::read(units);
    coreBook.mark(svcGetSystemTick(),units,next);
}
// The threads start with the test's first room case and run until it ends.
bool coreIdleStarted;
void coreIdleBegin(){
    if constexpr(!harnessBuilt)return;
    coreBook.open=false;
    if(!harness.idleCores)return;
    if(!coreIdleStarted){
        coreIdleStarted=true;
        const unsigned on=coreidle::start(harness.idleCores);
        OSReport("Native test: idle counters asked on cores %x, counting on %x\n",harness.idleCores,on);
    }
    std::uint32_t units[coreidle::maxCores];coreidle::read(units);
    coreBook.begin(svcGetSystemTick(),units,coreidle::running(),0);
}
void coreIdleStop(){
    if constexpr(!harnessBuilt)return;
    coreBook.open=false;
    if(coreIdleStarted)coreidle::stop();
    coreIdleStarted=false;
}
// The settle before a room case's phases: pictures, and the picture its
// length was reached in (arrival_event_pictures counts the pictures after).
struct SettleClock {unsigned pictures{},reachedAt{};} settleClock;
// Defined with the still program: back to the build's state.
void abRestore();
void exportTourFiles();
// ---- test finished ----
// The console is left running the test overnight. When the last zone is done
// the game stands still and the bottom screen says TESTS FINISHED; after
// holdSeconds without a button or a touch the log is written and the console
// is powered off (dev_console.hpp). 0 keeps the old behaviour: the test ends
// and the game goes on.
constexpr unsigned defaultHoldSeconds=15*60;
unsigned holdSeconds=defaultHoldSeconds;
struct Finished {
    bool active{};
    // 0 counting down; 1 the shutdown notification was sent; 2 PTM was asked.
    int powerStage{};
    std::uint64_t untilTick{},stageTick{},elapsed{};
    unsigned zones{},failures{},hold{},shown{~0u};
    std::uint32_t held{~0u};
    char result[28]{},dir[64]{};
} finished;
// died: Link reached zero life (Game Over); moved: the game left the zone's stage.
bool validPlayerPosition(const DevGameStatus& status){
    return std::isfinite(status.position[0]) && std::isfinite(status.position[1]) && std::isfinite(status.position[2]);
}
const char* zoneStatus(const DevGameStatus& status,int requestedRoom){
    if(tour.invalidPosition)return "invalid-player-position";
    if(status.rejected>tour.rejected0)return "render-rejected";
    if(tour.died)return "died";
    if(tour.moved)return "moved";
    if(tour.mode==modeEverything){
        if(!status.playScene || !status.playerReady || status.stageChanging || status.transitionHeld || status.room<0)
            return "room-unavailable";
        if(status.room!=requestedRoom)return "moved";
    }
    return "ok";
}
bool hasStory(int mode){return mode==modeStory||mode==modeEverything;}
// The first pass measures normal cadence. Detailed repeats retain the visual
// evidence, GPU list snapshots and per-feature comparisons of the full tour.
bool cadenceSurvey(){
    if(tour.mode!=modeEverything||tour.fullDumps)return false;
    static const bool detailed=[]{
        struct stat info{};
        return stat("sdmc:/3ds/DuskLight/survey-details.txt",&info)==0;
    }();
    return !detailed;
}
unsigned roomOwnerPhase(){return tour.limit==1 && tour.targetProfile ? targetPhase : profilePhase;}
bool storyZone(unsigned index){return hasStory(tour.mode)&&index<story::stepCount;}
bool randomLoadout(){return tour.mode==modeRandom||(tour.mode==modeEverything&&!storyZone(tour.index));}
unsigned roomIndex(unsigned index){return tour.mode==modeEverything?index-story::stepCount:index;}
unsigned phaseFrames(unsigned phase){
    if(phase==profilePhase)return phases[phase].frames;
    if(phase==menuPhase&&!menuPhaseOn)return 1;
    if(phase==menuPhase&&harness.menuTicks)return harness.menuTicks;
    const unsigned scale=tour.mode==modeEverything?unsigned(tour.scale)*40/100:unsigned(tour.scale);
    const unsigned base=!harness.ticks?phases[phase].frames:phase==targetPhase?harness.targetTicks:
        phases[phase].frames*harness.tickScale/100u;
    const unsigned length=std::max(12u,base*scale/100u);
    // The action phase: whole action slots, at least action_slots of them (L31).
    return harness.ticks&&phase==actionPhase?std::max(length,harness.actionSlots*route::actionSlotTicks):length;
}
// The target phase lasts its ticks and then, with route=ticks, is held until
// it has had target_pictures pictures: measured, whatever the picture rate,
// not estimated from it (L31); at most 900 ticks past its length, and not
// after a death or a move. `pictures`: the phase's pictures including the one
// being made; `frame`: the phase's tick when that picture began. The pad
// (routePhase) and stepTour ask with the same values, so the ticks of the
// picture that passes the length stay in the target phase when it is held.
bool targetHeld(unsigned pictures,unsigned frame){
    return harness.ticks&&pictures<harness.targetPictures&&frame<phaseFrames(targetPhase)+900u&&!tour.died&&!tour.moved;
}
std::uint32_t mix(std::uint32_t value){
    value+=0x9E3779B9u;value=(value^(value>>16))*0x85EBCA6Bu;value=(value^(value>>13))*0xC2B2AE35u;return value^(value>>16);
}
// Seed of a zone's random state: never 0 (0 is the fixed test equipment).
std::uint32_t zoneSeed(unsigned index){const auto value=mix(tour.seed^mix(index+1));return value?value:1;}
// The harness words of an options text (see HarnessOptions).
void readHarnessOptions(const char* text){
    harness=HarnessOptions{};
    if constexpr(!harnessBuilt){harness.ticks=harness.reseed=false;return;}
    char word[200];
    if(route::optionWord(text,"route=",word,sizeof(word)))harness.ticks=std::strcmp(word,"pictures")!=0;
    harness.reseed=harness.ticks&&route::optionNumber(text,"reseed=",1)!=0;
    harness.views=std::min(route::optionNumber(text,"views=",0),4u);
    harness.viewTicks=std::clamp(route::optionNumber(text,"view_ticks=",100),10u,900u);
    harness.turnTicks=std::clamp(route::optionNumber(text,"turn_ticks=",240),20u,900u);
    harness.viewShots=route::optionNumber(text,"view_shots=",0)!=0;
    harness.sweep=route::optionNumber(text,"sweep=",0)!=0;
    harness.sweepTicks=std::clamp(route::optionNumber(text,"sweep_ticks=",600),60u,3000u);
    harness.targetTicks=std::clamp(route::optionNumber(text,"target_ticks=",300),12u,3000u);
    harness.targetPictures=std::min(route::optionNumber(text,"target_pictures=",150),1000u);
    harness.actionSlots=std::min(route::optionNumber(text,"action_slots=",6),24u);
    harness.eventHold=std::min(route::optionNumber(text,"event_hold=",600),3000u);
    harness.viewBody=std::min(route::optionNumber(text,"view_body=",1),2u);
    if(route::optionWord(text,"idle_cores=",word,sizeof(word)))
        for(const char* at=word;*at;++at)if(*at>='0'&&*at<'0'+int(coreidle::maxCores))harness.idleCores|=1u<<(*at-'0');
    harness.tickScale=std::clamp(route::optionNumber(text,"tick_scale=",150),25u,400u);
    harness.menuTicks=std::min(route::optionNumber(text,"menu_ticks=",0),3000u);
    harness.ring=std::min(route::optionNumber(text,"ring=",0),60u);
    harness.routeLog=route::optionNumber(text,"route_log=",0)!=0;
    harness.heroTunic=route::optionNumber(text,"hero_tunic=",0)!=0;
    harness.abPictures=std::clamp(route::optionNumber(text,"ab_pictures=",60),8u,unsigned(route::AbBlock::capacity));
    harness.abBlocks=route::optionNumber(text,"ab_blocks=",3)>=5?5u:3u;
    harness.abSettle=std::min(route::optionNumber(text,"ab_settle=",2),8u);
    harness.abShots=route::optionNumber(text,"ab_shots=",0)!=0;
    if(route::optionWord(text,"ab=",word,sizeof(word))){
        for(char* at=word;*at&&harness.abCount<4;){
            const std::size_t n=std::strcspn(at,",");
            if(n&&n<sizeof(harness.ab[0])){std::memcpy(harness.ab[harness.abCount],at,n);harness.ab[harness.abCount++][n]=0;}
            at+=n;if(*at==',')++at;
        }
    }
    route::optionWord(text,"export=",harness.exportDir,sizeof(harness.exportDir));
    if(route::optionWord(text,"cases=",word,sizeof(word))){
        if(!std::strcmp(word,"frames")){
            harness.caseFromFrames=true;
            if(ft_frames)if(const unsigned n=ft_frames();n>=1&&n<=65535)harness.cases[harness.caseCount++]=n;
        }else harness.caseCount=route::parseCases(word,harness.cases,32);
    }
}
// The same words, canonical: tour.txt and the checkpoint (harness=).
void harnessText(char* out,std::size_t size){
    if constexpr(!harnessBuilt){std::snprintf(out,size,"route=pictures");return;}
    int n=std::snprintf(out,size,"route=%s reseed=%d views=%u view_ticks=%u turn_ticks=%u view_shots=%d sweep=%d sweep_ticks=%u "
        "target_ticks=%u target_pictures=%u action_slots=%u event_hold=%u view_body=%u menu_ticks=%u ring=%u tick_scale=%u route_log=%d ab_pictures=%u ab_blocks=%u ab_settle=%u",
        harness.ticks?"ticks":"pictures",
        int(harness.reseed),harness.views,harness.viewTicks,harness.turnTicks,int(harness.viewShots),int(harness.sweep),harness.sweepTicks,
        harness.targetTicks,harness.targetPictures,harness.actionSlots,harness.eventHold,harness.viewBody,harness.menuTicks,harness.ring,harness.tickScale,int(harness.routeLog),
        harness.abPictures,harness.abBlocks,harness.abSettle);
    const auto add=[&](const char* format,auto... values){
        if(n>=0&&std::size_t(n)<size)n+=std::snprintf(out+n,size-std::size_t(n),format,values...);
    };
    if(harness.heroTunic)add(" hero_tunic=1");
    if(harness.abShots)add(" ab_shots=1");
    for(unsigned i=0;i<harness.abCount;++i)add(i?",%s":" ab=%s",harness.ab[i]);
    if(harness.exportDir[0])add(" export=%s",harness.exportDir);
    for(unsigned i=0;i<harness.caseCount;++i)add(i?",%u":" cases=%u",harness.cases[i]);
    for(unsigned c=0,first=1;c<coreidle::maxCores;++c)if(harness.idleCores>>c&1u){add(first?" idle_cores=%u":",%u",c);first=0;}
}
// The build's options first, then the file's: a word of the build wins
// (number() and findOption take the first).
void prependBuildOptions(char* text,std::size_t capacity){
    constexpr const char* build=DUSK_TOUR_BUILD_OPTIONS;
    const std::size_t length=std::strlen(build);
    if(!length||length+2>=capacity)return;
    const std::size_t kept=std::min(std::strlen(text),capacity-length-2);
    std::memmove(text+length+1,text,kept);text[length+1+kept]=0;
    std::memcpy(text,build,length);text[length]=' ';
}
// The listed case after `index` (zero-based) under cases=, else index+1.
unsigned listedAfter(unsigned index){
    if(!harness.caseCount)return index+1;
    unsigned at=0;
    while(at<harness.caseCount&&harness.cases[at]!=index+1)++at;
    return at+1<harness.caseCount?harness.cases[at+1]-1:~0u;
}
void buildEntries(int mode){
    entryCount=0;
    if(mode==modeStory){entryCount=story::stepCount;return;}
    auto add=[](unsigned stage,unsigned room,unsigned form){entries[entryCount++]={std::uint16_t(room),std::uint8_t(stage),std::uint8_t(form)};};
    if(mode==modeRandom){
        // Every room once, shuffled with the tour's seed; the first zones are
        // the plan. Outdoor stages (F_) are played as the wolf one time in four.
        // The title movie stage (S_MV000) is left out: only the title enters
        // it, and a travel there never happens (the zone waited 70 seconds
        // and ended "moved" in the stage it started from).
        for(unsigned s=0;s<stageTotal;++s)if(std::strcmp(zoneStages[s].stage,"S_MV000"))
            for(unsigned r=0;r<zoneStages[s].roomCount;++r)add(s,zoneStages[s].firstRoom+r,0);
        std::uint32_t state=tour.seed;
        for(unsigned i=entryCount;i>1;--i){state=mix(state);std::swap(entries[i-1],entries[state%i]);}
        entryCount=std::min(entryCount,randomZones);
        for(unsigned i=0;i<entryCount;++i)
            if(zoneStages[entries[i].stage].stage[0]=='F'&&mix(tour.seed^(i*0x2545F491u))%4==0)entries[i].form=1;
        return;
    }
    for(unsigned s=0;s<stageTotal;++s){
        const auto& z=zoneStages[s];
        if(mode==modeMain&&!z.mainTour)continue;
        if(mode==modeEverything&&std::strcmp(z.stage,"S_MV000")==0)continue;
        if(mode==modeRooms||mode==modeEverything)for(unsigned r=0;r<z.roomCount;++r)add(s,z.firstRoom+r,0);
        else add(s,z.firstRoom+z.primary,0);
    }
    // Second pass as the wolf through the main outdoor stages.
    for(unsigned s=0;s<stageTotal;++s)if(zoneStages[s].mainTour&&zoneStages[s].stage[0]=='F')add(s,zoneStages[s].firstRoom+zoneStages[s].primary,1);
    if(mode==modeEverything)entryCount+=story::stepCount;
}
unsigned modeCount(int mode){
    if(mode==modeStory)return story::stepCount;
    if(mode==modeRandom)return std::min(randomZones,roomTotal);
    unsigned count=mode==modeEverything?story::stepCount:0,wolf=0;
    for(unsigned s=0;s<stageTotal;++s){
        const auto& z=zoneStages[s];
        if(z.mainTour&&z.stage[0]=='F')++wolf;
        if(mode==modeMain&&!z.mainTour)continue;
        if(mode==modeEverything&&std::strcmp(z.stage,"S_MV000")==0)continue;
        count+=(mode==modeRooms||mode==modeEverything)?z.roomCount:1;
    }
    return count+wolf;
}
enum ResumePoint {inZone,nextUntested,afterRoomResult};
bool writeState(ResumePoint resume=inZone){
    if(auto* file=std::fopen(statePath,"wb")){
        const int written=std::fprintf(file,"dir=%s\nmode=%d\nnext=%u\nscale=%d\nfull=%d\nautoexit=%d\nlimit=%u\nfailures=%u\nresume=%d\nfinished=%u\nseed=%08lx\n"
            "elapsed=%llu\nstarted_ms=%llu\nhold=%u\nmenu=%d\nprobe=%d\nstory_first=%u\nstory_version=%u\nforensic_buckets=%u\nroom_retry=%d\nslow_room_dumps=%u\nlast_slow_room=%u\ntarget_profile=%d\nidle_dump=%d\n",tour.dir,tour.mode,tour.index,
            tour.scale,int(tour.fullDumps),int(tour.autoExit),tour.limit,tour.failures,int(resume),tour.finished,static_cast<unsigned long>(tour.seed),
            static_cast<unsigned long long>(elapsedSeconds()),static_cast<unsigned long long>(tour.startedMs),holdSeconds,int(menuPhaseOn),
            int(coreProbeOn),tour.storyFirst,story::planVersion,tour.forensicBuckets,int(tour.roomRetry),tour.slowRoomDumps,tour.lastSlowRoom,int(tour.targetProfile),int(tour.idleDump));
        char words[512];harnessText(words,sizeof(words));
        const int more=std::fprintf(file,"harness=%s\n",words);
        if(!std::fclose(file)&&written>=0&&more>=0)return true;
    }
    OSReport("Native test: could not write checkpoint for zone %u\n",tour.index+1);
    return false;
}
std::uint64_t number64(const char* text,const char* key,std::uint64_t fallback);
// A restarted test continues its clock (rule and limit in tour_elapsed.hpp).
void restoreElapsed(const char* text){
    const auto saved=number64(text,"elapsed=",0);
    const auto resumed=resumedElapsed(saved,number64(text,"started_ms=",0),osGetTime());
    tour.elapsedBefore=resumed.seconds;tour.startTick=svcGetSystemTick();tour.startedMs=resumed.startedMs;
    static const char* const sources[3]{"wall clock","capped: the console was stopped or off","saved figure: wall clock not recorded or set back"};
    OSReport("Native test resumed: elapsed %llu s (%s; saved %llu s, wall clock %llu s, limit saved+%llu s)\n",
        static_cast<unsigned long long>(resumed.seconds),sources[resumed.source],static_cast<unsigned long long>(saved),
        static_cast<unsigned long long>(resumed.wallSeconds),static_cast<unsigned long long>(resumeGapLimit));
}
void summaryHeader(){
    char path[128];std::snprintf(path,sizeof(path),"%s/summary.csv",tour.dir);
    if(auto* file=std::fopen(path,"wb")){
        std::fprintf(file,"zone,stage,room,point,form,status,load_s,frames,loop_ms,loop_p50,loop_p95,loop_p99,loop_max,fps,exec_ms,exec_p95,"
            "paint_ms,update_ms,draw_ms,gpu_wait_ms,gpu_tail_ms,audio_ms,draws,over34,over40,over50,rejected,degraded,linear_free_kb,game_free_kb,texture_kb");
        for(unsigned p=0;p<phaseCount;++p)if(p!=profilePhase)std::fprintf(file,",%s_ms",phases[p].name);
        std::fprintf(file,",gpu_busy_ms,gpu_idle_ms");
        // Appended 2026-12-03 (the harness); audio_underruns stays empty (no counter yet).
        if(harnessBuilt)std::fputs(",coverage,walk_distance,actions_done,items_used,target_locked_pictures,menu_opened,worst_yaw,worst_view_ms,"
            "audio_underruns,target_pictures,enemy_seen,views_reached,views_asked,route,case_seed,route_ticks,"
            "target_ticks,core0_busy_pct,core1_busy_pct,core2_busy_pct,core3_busy_pct",file);
        std::fputc('\n',file);std::fclose(file);
    }
}
void summaryFailure(unsigned index,const char* status){
    char path[128];std::snprintf(path,sizeof(path),"%s/summary.csv",tour.dir);
    if(auto* file=std::fopen(path,"ab")){
        if(storyZone(index)){
            const auto& step=story::steps[index];
            std::fprintf(file,"%u,%s,%d,%d,%s,%s\n",index+1,step.start.stage,step.start.room,step.start.point,
                step.wolf?"wolf":"human",status);
        }else{
            const auto& e=entries[roomIndex(index)];
            std::fprintf(file,"%u,%s,%d,%d,%s,%s\n",index+1,zoneStages[e.stage].stage,int(zoneRooms[e.room].room),roomSurveyPoint(e),
                e.form?"wolf":"human",status);
        }
        std::fclose(file);
    }
}
unsigned nextTourNumber(){
    char path[96];std::snprintf(path,sizeof(path),"%s/tour",dataRoot);
    unsigned next=1;
    if(auto* list=opendir(path)){
        while(auto* entry=readdir(list)){
            char* end{};const auto value=std::strtoul(entry->d_name,&end,10);
            if(end!=entry->d_name&&!*end&&value>=next&&value<100000)next=unsigned(value)+1;
        }
        closedir(list);
    }
    return next;
}
// Battery level (0-5) and whether the charger is connected, for tour.txt: an
// overnight run on the battery ends when it is empty, not when the game stops.
void powerLine(std::FILE* out,const char* when){
    u8 level=0,charging=0;bool adapter=false;
    if(R_FAILED(ptmuInit())){std::fprintf(out,"power_%s=unknown\n",when);return;}
    const bool known=R_SUCCEEDED(PTMU_GetBatteryLevel(&level));
    PTMU_GetBatteryChargeState(&charging);PTMU_GetAdapterState(&adapter);
    ptmuExit();
    if(known)std::fprintf(out,"power_%s=battery %u/5, %s, charger %s\n",when,unsigned(level),charging?"charging":"not charging",
        adapter?"connected":"not connected");
    else std::fprintf(out,"power_%s=unknown\n",when);
}
unsigned lastZone(){
    if(harness.caseCount){
        unsigned last=0;for(unsigned i=0;i<harness.caseCount;++i)last=std::max(last,harness.cases[i]);
        return std::min(last,entryCount);
    }
    const unsigned first=hasStory(tour.mode)?tour.storyFirst:0;
    return tour.limit?first+std::min(tour.limit,entryCount-first):entryCount;
}
bool createTour(){
    char path[96];std::snprintf(path,sizeof(path),"%s/tour",dataRoot);
    if(!directory("sdmc:/3ds")||!directory(dataRoot)||!directory(path))return false;
    std::snprintf(tour.dir,sizeof(tour.dir),"%s/tour/%03u",dataRoot,nextTourNumber());
    if(!directory(tour.dir))return false;
    if(hasStory(tour.mode)){
        if(!tour.seed||tour.mode==modeStory)tour.seed=story::seed;
        coreProbeOn=false;
        if(tour.mode==modeStory)menuPhaseOn=false;
    }else if(!tour.seed)tour.seed=mix(std::uint32_t(svcGetSystemTick())^std::uint32_t(osGetTime()));
    buildEntries(tour.mode);
    // cases=: a listed case past the plan is left out; none left, the last case runs.
    if(harness.caseCount){
        unsigned kept=0;
        for(unsigned i=0;i<harness.caseCount;++i)if(harness.cases[i]<=entryCount)harness.cases[kept++]=harness.cases[i];
        if(!kept){OSReport("Native test: no listed case is in the plan (%u cases)\n",entryCount);harness.cases[kept++]=entryCount;}
        harness.caseCount=kept;tour.storyFirst=harness.cases[0]-1;
    }
    tour.storyFirst=std::min(tour.storyFirst,entryCount-1);
    char file[128];std::snprintf(file,sizeof(file),"%s/tour.txt",tour.dir);
    if(auto* out=std::fopen(file,"wb")){
        bool new3ds=false;APT_CheckNew3DS(&new3ds);
        std::fprintf(out,"%smode=%s\nzones=%u\nscale_percent=%d\nfull_dumps=%d\nnew3ds=%d\nfirm=%08lx\nkernel=%08lx\n"
            "application_region=%lu\napplication_used=%lu\nlinear_free=%lu\nvram_free=%lu\n"
            "note=cadence includes every picture and all flags; legacy zone summaries exclude diagnostic pictures\n",
            tourBinaryHeader,modeNames[tour.mode],entryCount,tour.scale,
            int(tour.fullDumps),int(new3ds),static_cast<unsigned long>(osGetFirmVersion()),static_cast<unsigned long>(osGetKernelVersion()),
            static_cast<unsigned long>(osGetMemRegionSize(MEMREGION_APPLICATION)),static_cast<unsigned long>(osGetMemRegionUsed(MEMREGION_APPLICATION)),
            static_cast<unsigned long>(linearSpaceFree()),static_cast<unsigned long>(vramSpaceFree()));
        std::fprintf(out,"seed=%08lx\n",static_cast<unsigned long>(tour.seed));
        {char words[512];harnessText(words,sizeof(words));std::fprintf(out,"harness=%s\nroute_unit=%s\n",words,harness.ticks?"ticks":"pictures");}
        powerLine(out,"at_start");
        std::fprintf(out,"finished_screen=%u s without input, then power off (tour-options.txt hold=)\nmenu_phase=%d\ncore_probe=%d\n",(tour.autoExit?0u:holdSeconds),
            int(menuPhaseOn),int(coreProbeOn));
        // Of this start; every measurement says it again (a restart can change it).
        std::fprintf(out,"second_core=%s%s%s\n",secondCoreOn?"on":"off",secondCoreOn?"":": ",secondCoreOn?"":secondCoreWhy);
        std::fprintf(out,"worker_strikes=%u\nreal_speed=%s\nbuild_code=%s\nrelease=%s\n",workerStrikes,
            realSpeedMode<0?"unknown":realSpeedMode?"on":"off",dusk::native::build_identity::buildCode(),DUSKLIGHT_RELEASE);
        if(tour.limit==1 && tour.idleDump)std::fputs("room_dump_phase=idle\n",out);
        if(cadenceSurvey())std::fprintf(out,"room_scale_factor=0.40\nsurvey=cadence\nautomatic_forensic_dump_cap=0\nroom_owner_profile=%s phase\n",phases[roomOwnerPhase()].name);
        else if(tour.mode==modeEverything)std::fputs("room_scale_factor=0.40\nautomatic_forensic_dump_cap=24\ndistributed_dump_cap=16\nslow_room_dump_cap=8\nslow_room_trigger=12+ capture-free pictures in still or ordinary room play, median >=100 ms or mean GPU busy >=80 ms\n",out);
        if(hasStory(tour.mode)){
            std::fprintf(out,"story_version=%u\nfirst_step=%u\nlast_step=%u\nphases=0:loading 1:play 2:arrival 3:evidence\n",
                story::planVersion,tour.storyFirst+1,std::min(lastZone(),story::stepCount));
        }
        if(tour.mode!=modeStory){
            if(tour.mode==modeEverything)
                std::fprintf(out,"first_case=%u\nlast_case=%u\ngpu_samples=%s\n",tour.storyFirst+1,lastZone(),
                    cadenceSurvey()?"owner profile":"camera,still");
            std::fputs(tour.mode==modeEverything?"room_phases=":"phases=",out);
            for(unsigned p=0;p<phaseCount;++p)std::fprintf(out,"%u:%s:%u ",p,phases[p].name,phaseFrames(p));
            std::fputc('\n',out);
        }
        if(!hasStory(tour.mode)){
            std::fprintf(out,"shots=shot1.bmp at the end of the camera phase; shot3.bmp in the menu phase with the collection screen open; "
                "shot2.bmp and bottom.bmp at the end of the zone (an item from the items phase may still be out)\n"
                "overall=the zone figures leave out the plain, profile and menu phases\n"
                "life=restored to the zone's starting value at every phase start (random test: at least 3 hearts); status=died when Link dies anyway, "
                "and the frames after the death are flagged out of the statistics\n"
                "dumps=numbered in order of capture under /3ds/DuskLight/dumps; their info.txt test_zone= names the zone\n");
        }
        std::fclose(out);
    }
    std::snprintf(file,sizeof(file),"%s/boot-log.txt",tour.dir);
    if(auto* out=std::fopen(file,"wb")){writeNativeLogSince(0,out);std::fclose(out);}
    summaryHeader();
    if(hasStory(tour.mode)){
        std::snprintf(file,sizeof(file),"%s/story.csv",tour.dir);
        if(auto* out=std::fopen(file,"wb")){
            std::fputs("zone,step,result,required,facts,ticks,pictures,movement,cutscene_first,cutscene_last,enemies,damage_samples,midna_pictures,lantern_pictures,attack_pictures,portal_activated,life,rejected,"
                 "from_stage,from_room,to_stage,to_room,to_point,to_layer,exit,final_stage,final_room,final_point,final_layer,origin_scene,final_scene,arrival_pictures,ability_ticks,demo_ticks,timeline_ticks,target_hits,finishing_blow,duel_ending,origin_stage,origin_room,origin_point,origin_layer,origin_form,demo_ended,warp_portal,warp_spawn,warp_confirmed,warp_departure_pictures,playable_ticks\n",out);
            std::fclose(out);
        }else return false;
        std::snprintf(file,sizeof(file),"%s/story-plan.csv",tour.dir);
        if(auto* out=std::fopen(file,"wb")){
            std::fputs("zone,step,checkpoint,stage,room,point,layer,form,ticks,required,to_stage,to_room,to_point,to_layer,exit,chapter_goal,subject,ability,warp_portal,warp_spawn,target_x,target_z,via_x,via_z,intro_end_room\n",out);
            for(unsigned i=tour.storyFirst;i<std::min(lastZone(),story::stepCount);++i){
                const auto& step=story::steps[i];
                const auto& route=step.destination;
                std::fprintf(out,"%u,%s,%u,%s,%d,%d,%d,%s,%u,%u,%s,%d,%d,%d,%d,%s,%s,%u,%d,%d,%.9g,%.9g,",
                    i+1,step.id,unsigned(step.checkpoint),step.start.stage,step.start.room,step.start.point,step.start.layer,
                    step.wolf?"wolf":"human",step.ticks,story::requirements(step),route.stage?route.stage:"",route.room,
                    route.point,route.layer,step.exit,story::chapterGoalName(step.chapter.goal),
                    step.chapter.subject?step.chapter.subject:"",unsigned(step.chapter.ability),step.warpPortal,step.warpSpawn,step.x,step.z);
                if(step.via)std::fprintf(out,"%.9g,%.9g",step.via->x,step.via->z);
                else std::fputc(',',out);
                std::fprintf(out,",%d\n",step.chapter.introEndRoom);
            }
            if(std::fclose(out))return false;
        }else return false;
    }
    // The plan, one line per zone as it starts (kept even if the zone crashes):
    // the seed alone reproduces the zone's random state (tour-options seed=).
    std::snprintf(file,sizeof(file),"%s/zones.csv",tour.dir);
    if(auto* out=std::fopen(file,"wb")){std::fputs("zone,stage,room,point,form,state_seed\n",out);std::fclose(out);}
    tour.roomRetry=false;
    tour.index=0;tour.slowRoomDumps=tour.lastSlowRoom=0;tour.failures=tour.finished=tour.forensicBuckets=0;tour.startTick=svcGetSystemTick();tour.elapsedBefore=0;tour.startedMs=osGetTime();
    useTourCard();
    return true;
}
const Entry& current(){return entries[roomIndex(tour.index)];}
int roomSurveyLayer(const Entry& entry){
    // The fresh save selects the first-day Ilia and Epona event here. The wolf
    // revisit needs the playable spring after Faron Twilight has cleared.
    if(tour.mode==modeEverything && entry.form && zoneRooms[entry.room].room==1 &&
       !std::strcmp(zoneStages[entry.stage].stage,"F_SP104"))return 2;
    return -1;
}
void roomDirectory(char* path,std::size_t size){
    const auto& e=current();
    std::snprintf(path,size,"%s/%03u-%s-r%02d-%c",tour.dir,tour.index+1,zoneStages[e.stage].stage,
        int(zoneRooms[e.room].room),e.form?'w':'h');
}
void planLine(){
    beginTourCadence(tour.dir,tour.index+1,svcGetSystemTick());
    if(tour.roomRetry)return; // this ordinal already has its plan row
    char path[128];std::snprintf(path,sizeof(path),"%s/zones.csv",tour.dir);
    if(auto* file=std::fopen(path,"ab")){
        if(storyZone(tour.index)){
            const auto& step=story::steps[tour.index];
            std::fprintf(file,"%u,%s,%d,%d,%s,%08lx\n",tour.index+1,step.start.stage,step.start.room,step.start.point,
                step.wolf?"wolf":"human",static_cast<unsigned long>(story::seed));
            std::fclose(file);
            return;
        }
        const auto& e=current();
        std::fprintf(file,"%u,%s,%d,%d,%s,%08lx\n",tour.index+1,zoneStages[e.stage].stage,int(zoneRooms[e.room].room),roomSurveyPoint(e),
            e.form?"wolf":"human",static_cast<unsigned long>(randomLoadout()?zoneSeed(tour.index):0));
        std::fclose(file);
    }
}
void beginZone(){
    tour.storyRun={};
    if(storyZone(tour.index))tour.phaseFrame=0;
    planLine();
    setFatalUnattended(true);
    // An A/B block the last case left flipped ends before this zone's load
    // (its route may begin inside a picture, P64: not a picture boundary).
    abRestore();
    tour.routeStart=0;tour.loadLogicTick=tour.arrivalLogicTick=tour.routeLogicTick=0;
    tour.state=tourWarp;tour.waitFrames=tour.stableFrames=0;tour.zoneTick=svcGetSystemTick();
    // Between zones: the SD log is current if this zone hangs or the power goes.
    setFrameTelemetryTag(0,0);writeState();flushNativeLog();dirty=true;
}
bool writeUnfinishedMeasurements();
void endTour(const char* why){
    abRestore();coreIdleStop();
    // The counting build (pgo.hpp): its counts, before anything else can fail.
    pgo::dump(harnessBuilt&&harness.exportDir[0]?harness.exportDir:tour.dir);
    if(!endTourCadence())OSReport("Native test: cadence write failed\n");
    writeUnfinishedMeasurements(); // of a zone the test was stopped in (measured_dump.hpp)
    const auto elapsed=elapsedSeconds();
    // Every zone was run (not stopped by hand, not an emulator run that ends
    // the process): hold the finished screen.
    const bool hold=!std::strncmp(why,"complete",8)&&!tour.autoExit&&holdSeconds;
    char file[128];std::snprintf(file,sizeof(file),"%s/tour.txt",tour.dir);
    if(auto* out=std::fopen(file,"ab")){
        std::fprintf(out,"result=%s\nzones_finished=%u\nfailures=%u\nelapsed_seconds=%llu\n",why,tour.finished,tour.failures,
            static_cast<unsigned long long>(elapsed));
        if(hold)std::fprintf(out,"finished_screen_seconds=%u\n",holdSeconds);
        powerLine(out,"at_end");
        std::fclose(out);
    }
    unlink(statePath);setFatalUnattended(false);
    setPlain(false);setSecondCore(SecondCoreTest::play);
    setFrameTelemetryTag(0,0);tour.state=tourIdle;
    const bool complete=!std::strncmp(why,"complete",8);
    // Before the flushes below: the hold that follows writes the log only
    // when it ends, and a probe that stops the console never.
    if(complete&&hooks.nativeLinkReport)hooks.nativeLinkReport();
    // After the results are written and the test state is gone: a console
    // the probe stops keeps every result and does not start the test again.
    if(complete&&coreProbeOn){
        flushNativeLog();
        if(auto* out=std::fopen(file,"ab")){runCoreProbe(out);std::fclose(out);}
    }
    char text[44];std::snprintf(text,sizeof(text),"Test %s: %u zones, %u failed",why,tour.finished,tour.failures);say(text);
    exportTourFiles();
    if(tour.autoExit)exitRequested=true;
    if(hold){
        finished={};
        finished.active=true;finished.untilTick=svcGetSystemTick()+std::uint64_t(holdSeconds)*SYSCLOCK_ARM11;
        finished.elapsed=elapsed;finished.zones=tour.finished;finished.failures=tour.failures;finished.hold=holdSeconds;
        std::snprintf(finished.result,sizeof(finished.result),"%s",why);
        std::snprintf(finished.dir,sizeof(finished.dir),"%s",tour.dir);
        page=pageTest;dirty=true;
        OSReport("Native test finished (%s): %u zones, %u failed, %llu s; the console powers off after %u s without input\n",why,
            tour.finished,tour.failures,static_cast<unsigned long long>(elapsed),holdSeconds);
        flushNativeLog();
    }
}
// A complete power-off in two steps. First the notification a long press of
// the power button sends (0x203, what Rosalina's "Power off" uses): the HOME
// menu then closes this application through APT, the game loop ends as on any
// exit and the system powers down. If the application is still running ten
// seconds later, PTM is asked directly (the service this application already
// uses for the CPU speed).
bool notifyPowerOff(){
    const Result result=srvPublishToSubscriber(0x203,0);
    OSReport("Native power off: shutdown notification 0x203 %s (result %08lx)\n",R_SUCCEEDED(result)?"sent":"refused",
        static_cast<unsigned long>(result));
    return R_SUCCEEDED(result);
}
bool requestPtmPowerOff(){
    Result result=ptmSysmInit();
    if(R_SUCCEEDED(result)){result=PTMSYSM_ShutdownAsync(0);ptmSysmExit();}
    OSReport("Native power off: PTMSYSM_ShutdownAsync %s (result %08lx)\n",R_SUCCEEDED(result)?"accepted":"refused",
        static_cast<unsigned long>(result));
    return R_SUCCEEDED(result);
}
void finishedLine(const char* format,unsigned value){
    char file[128];std::snprintf(file,sizeof(file),"%s/tour.txt",finished.dir);
    if(auto* out=std::fopen(file,"ab")){std::fprintf(out,format,value);std::fclose(out);}
}
void nextZone(){
    tour.roomRetry=false;
    if(harness.caseCount){
        const unsigned next=listedAfter(tour.index);
        if(next>=entryCount){endTour("complete");return;}
        tour.index=next;beginZone();return;
    }
    ++tour.index;
    if(tour.index>=lastZone()){endTour("complete");return;}
    beginZone();
}
void failZone(const char* status){
    summaryFailure(tour.index,status);++tour.failures;nextZone();
}
void appendStoryResult(unsigned index,const char* result,const DevGameStatus& status);
// A stage that never finishes loading leaves no scene to travel from: record
// it and start the game again in the next zone.
// A warp the scene keeps refusing, in seconds since the zone was asked for,
// as the load after it. It was 900 pictures: the logos and the title run at 60
// pictures a second and load from the SD meanwhile, so a test started at the
// first logo gave up after 15 s on a title that was still loading (Alpha 21
// on the console; the restart then met a loader in the middle of a read).
bool warpWaitedTooLong(){return seconds(svcGetSystemTick()-tour.zoneTick)>=150;}
void restartAfterStuckZone(const char* status){
    if(hooks.stuck)hooks.stuck();
    if(storyZone(tour.index))appendStoryResult(tour.index,status,last);
    summaryFailure(tour.index,status);++tour.failures;++tour.index;
    if(harness.caseCount)tour.index=std::min(listedAfter(tour.index-1),lastZone());
    if(tour.index>=lastZone()){
        // The last zone never loaded: the finished screen holds without a
        // scene behind it; without that screen the game is left.
        endTour("complete");if(!finished.active)exitRequested=true;return;
    }
    tour.roomRetry=false;
    writeState(nextUntested);flushNativeLog();
    if(!endTourCadence())OSReport("Native test: cadence write failed before restart\n");
    tour.restarting=true;tour.state=tourIdle;setFrameTelemetryTag(0,0);
    aptSetChainloaderToSelf();exitRequested=true;
    say("Zone did not load: restarting the game");
}
unsigned number(const char* text,const char* key,unsigned fallback);
int configuredMode(const char* text,int fallback);
std::uint32_t hexNumber(const char* text,const char* key,std::uint32_t fallback);
bool readText(const char* path,char* text,std::size_t capacity);
void startTour(){
    if(tour.state!=tourIdle)return;
    tour.autoExit=false;
    tour.targetProfile=false;
    tour.idleDump=false;
    holdSeconds=defaultHoldSeconds;
    tour.seed=0; // a new plan unless tour-options.txt names a seed
    tour.storyFirst=0;
    // Optional settings for a test started by hand (START+SELECT or the TEST
    // tab): tour-options.txt with mode= scale= limit= full= exit=. The
    // emulator gate uses it to start a short test from the title screen, the
    // way it is started on a console.
    {char text[640];char path[96];std::snprintf(path,sizeof(path),"%s/tour-options.txt",dataRoot);
     const bool file=readText(path,text,sizeof(text));
     if(!file)text[0]=0;
     prependBuildOptions(text,sizeof(text));
     readHarnessOptions(text);
     if(harness.caseCount)tour.mode=modeEverything;
     if(file||text[0]){
        tour.mode=configuredMode(text,tour.mode);tour.scale=std::clamp(int(number(text,"scale=",tour.scale)),10,400);
        tour.storyFirst=number(text,"first=",0);
        tour.limit=number(text,"limit=",tour.limit);tour.fullDumps=number(text,"full=",tour.fullDumps)!=0;
        tour.targetProfile=number(text,"target_profile=",0)!=0;
        tour.idleDump=number(text,"idle_dump=",0)!=0;
        tour.autoExit=number(text,"exit=",tour.autoExit)!=0;tour.seed=hexNumber(text,"seed=",0);
        holdSeconds=std::min(number(text,"hold=",defaultHoldSeconds),24u*60u*60u);
        menuPhaseOn=number(text,"menu=",1)!=0;coreProbeOn=number(text,"probe=",1)!=0;
        if(harness.caseCount)tour.storyFirst=harness.cases[0]-1;
     }}
    if(!createTour()){say("Test: cannot create the tour folder");return;}
    if(hasStory(tour.mode))tour.index=tour.storyFirst;
    page=pageTest;beginZone();
}
// 24-bit BMP of a rotated LCD buffer, written in rows through a stdio buffer.
bool writeBmp(const char* path,gfxScreen_t screen,int width){
    if(platformCompleteGpu(500000000)!=GpuCompletion::complete)return false;
    const auto format=gfxGetScreenFormat(screen);
    if(format!=GSP_BGR8_OES&&format!=GSP_RGB565_OES)return false;
    const int bytes=format==GSP_BGR8_OES?3:2;
    auto* pixels=gfxGetFramebuffer(screen,GFX_LEFT,nullptr,nullptr);
    if(!pixels)return false;
    // The top screen is written by the GPU (display transfer): drop the CPU's
    // lines first. The bottom screen is the CPU's own console: an invalidate
    // would throw away text drawn since its last flush, on the LCD and in the
    // picture (P33); clean it instead.
    if(screen==GFX_TOP)GSPGPU_InvalidateDataCache(pixels,240*width*bytes);
    else GSPGPU_FlushDataCache(pixels,240*width*bytes);
    auto* file=std::fopen(path,"wb");
    if(!file)return false;
    static char buffer[16384];std::setvbuf(file,buffer,_IOFBF,sizeof(buffer));
    const int rowBytes=width*3; // 400 and 320 are multiples of 4: no padding
    unsigned char header[54]{'B','M'};
    auto put=[&](int at,std::uint32_t value){std::memcpy(header+at,&value,4);};
    put(2,54+rowBytes*240);put(10,54);put(14,40);put(18,width);put(22,240);put(26,1|(24u<<16));put(34,rowBytes*240);
    std::fwrite(header,1,sizeof(header),file);
    static unsigned char row[400*3];
    for(int y=0;y<240;++y){ // BMP rows run bottom-up, like the buffer's columns
        for(int x=0;x<width;++x){
            const auto* p=pixels+(x*240+y)*bytes;
            if(bytes==3){row[x*3]=p[0];row[x*3+1]=p[1];row[x*3+2]=p[2];}
            else{const unsigned v=p[0]|p[1]<<8;row[x*3]=(v&31)*255/31;row[x*3+1]=((v>>5)&63)*255/63;row[x*3+2]=(v>>11)*255/31;}
        }
        std::fwrite(row,1,rowBytes,file);
    }
    const bool okay=!std::ferror(file);
    return !std::fclose(file)&&okay;
}
// ---- harness: game-time route, still program, A/B, coverage (tour_route.hpp) ----
// A room case is running its phases or settling into them.
bool roomCaseActive(){return (tour.state==tourSettle||tour.state==tourRun)&&!storyZone(tour.index);}
// The still phase's program has started and not finished.
bool programRunning(){
    return tour.state==tourRun&&!storyZone(tour.index)&&tour.phase==stillPhase&&caseRun.step!=stillBase&&caseRun.step!=stillDone;
}
constexpr int viewTolerance=364; // 2 degrees
const char* stepName(){
    static const char* const views[]{"view0","view1","view2","view3"};
    switch(caseRun.step){
    case viewTurn:case viewHold:return views[std::min(caseRun.view,3u)];
    case sweepTurn:return "sweep";
    case worstTurn:case worstHold:return "worst";
    case abRun:return "ab";
    default:return nullptr;
    }
}
unsigned programTag(){
    switch(caseRun.step){
    case viewTurn:case viewHold:return viewTag;
    case sweepTurn:return sweepTag;
    case worstTurn:case worstHold:return worstTag;
    case abRun:return caseRun.abFlipped?abFlipTag:abBaseTag;
    default:return stillPhase;
    }
}
void tagProgram(){setFrameTelemetryTag(std::uint16_t(tour.index+1),std::uint8_t(programTag()));dirty=true;}
float ticksToMs(std::uint64_t ticks){return float(double(ticks)*1000.0/SYSCLOCK_ARM11);}
// The picture's interval, submission to submission (play-frames interval_ms).
float pictureInterval(const DevGameStatus& status){
    const float ms=caseRun.lastSubmit&&status.submitTick>caseRun.lastSubmit?ticksToMs(status.submitTick-caseRun.lastSubmit):status.loopMs;
    caseRun.lastSubmit=status.submitTick;
    return ms;
}
// When a room case's phases begin: game time from zero, the spawn headings
// (absolute views and walk legs are relative to them), the random generators
// reseeded from the case's seed, the per-tick route log. Between two logic
// ticks, inside a picture too (startRoute, P64): no switch of the build's and
// no SD here (abRestore runs in beginZone, coreIdleBegin in beginCaseFiles).
void beginCaseRun(){
    const auto tick=caseRun.tick;const bool have=caseRun.haveTick;
    caseRun=CaseRun{};
    caseRun.tick=tick;caseRun.haveTick=have;
    caseRun.spawnKnown=have&&tick.valid;
    caseRun.spawnLinkYaw=tick.linkYaw;caseRun.spawnCamYaw=tick.cameraYaw;
    caseRun.coverage.wolf=tick.wolf;caseRun.coverage.menuPhase=menuPhaseOn;
    caseRun.coverage.viewsAsked=harness.views;
    caseRun.seed=zoneSeed(tour.index);
    if(harness.reseed&&hooks.reseed)hooks.reseed(caseRun.seed);
    routeSampleCount=0;
    if(harness.routeLog&&!routeSamples)routeSamples=static_cast<RouteSample*>(std::malloc(sizeof(RouteSample)*routeSampleCapacity));
}
// ---- route time and the room case's own inputs (route=ticks) ----
// The phase and tick a logic tick belongs to: a phase of the route (idle to
// items) whose end falls inside a picture carries its later ticks into the
// next phase, as stepTour counts them; the still phase and those after it
// never carry (holds, measurements, the program).
void routePhase(unsigned& phase,unsigned& tick){
    if(caseRun.held||phase>=stillPhase)return;
    const unsigned length=phaseFrames(phase);
    if(tick<length)return;
    // A target phase held for its pictures does not carry either (targetHeld).
    if(phase==targetPhase&&targetHeld(caseRun.coverage.targetPictures+1,tour.phaseFrame))return;
    tick-=length;++phase;
    tick=std::min(tick,phaseFrames(phase)-1);
}
// ---- a game event inside a route phase (L31b) ----
// Console case 211 (Lakebed Temple, D_MN01 room 3): 25 ticks into the walk a
// camera event of the room (no message window) ran 463 ticks, through the
// rest of the walk, the whole action phase and 23 target ticks; Link stood
// (proc 3) and actions_done was 0. Now the clock of the camera, walk, action,
// target and items phases waits while an event runs: a tick does not move it
// when the tick sample before it or after it shows the event (the event's
// first tick ran before the game said so; the tick after its last one had no
// input), and the pad gives no input while the sample before shows it (a
// message window is still answered as before). Bounded: at most event_hold=
// ticks a phase (default 600), then the phase goes on as before, the report
// names it (event_hold_capped=) and the same event is not held again in a
// later phase. Not after a death or a move. The first free action tick after
// a hold plays its slot again from the start (the rewind counts toward the
// cap): a roll's run-up cut by the event would lose the slot's action.
// Decided per logic tick from the tick samples: the route stays a function of
// game ticks and game state (I-TEST-13, I-TEST-20).
constexpr std::uint32_t eventHoldPhases=(1u<<1)|(1u<<2)|(1u<<actionPhase)|(1u<<targetPhase)|(1u<<5);
bool eventShown(const TourTick& t){return t.valid&&t.eventRunning;}
bool eventHoldOn(unsigned phase){return harnessBuilt&&harness.ticks&&harness.eventHold&&(eventHoldPhases>>phase&1u)&&!tour.died&&!tour.moved;}
// The phase may still wait for an event.
bool eventHoldOpen(unsigned phase){
    const auto& run=caseRun;
    return eventHoldOn(phase)&&!run.holdSpent&&run.holdTicks[phase]+(phase==actionPhase?run.replayTicks:0u)<harness.eventHold;
}
// The pad's side, before the tick (`phase`, `tick`: its route time): true for
// no input. The first free action tick after a hold goes back to its slot's
// start (`rewind` ticks).
bool eventHoldInput(unsigned phase,unsigned& tick,unsigned& rewind){
    rewind=0;
    const auto& run=caseRun;
    if(run.haveTick&&eventShown(run.tick))return eventHoldOpen(phase);
    if(run.lastHeld&&phase==actionPhase&&tick<phaseFrames(actionPhase)/route::actionSlotTicks*route::actionSlotTicks){
        rewind=tick%route::actionSlotTicks;tick-=rewind;
    }
    return false;
}
// The clock's side, after the tick (`after`: its sample, caseRun.tick still the
// one before): the same route time and rewind as the pad, then whether the
// tick moved the clock. Returns true when it did not (held).
bool noteEventHold(unsigned phase,unsigned& tick,const TourTick& after){
    auto& run=caseRun;
    unsigned rewind;
    (void)eventHoldInput(phase,tick,rewind);
    run.pictureHeld+=rewind;run.replayTicks+=rewind;
    const bool event=(run.haveTick&&eventShown(run.tick))||eventShown(after);
    const bool held=event&&eventHoldOpen(phase);
    if(held){++run.pictureHeld;++run.holdTicks[phase];}
    else if(event&&eventHoldOn(phase)&&!run.holdSpent){run.holdSpent=true;run.holdCapped|=1u<<phase;}
    if(!eventShown(after))run.holdSpent=false;
    run.lastHeld=held;
    return held;
}
// The A/B of `effects` holds the plain state in its flipped blocks.
bool effectsFlipped(){
    return caseRun.abFlipped&&caseRun.step==abRun&&caseRun.abSwitch<harness.abCount&&!std::strcmp(harness.ab[caseRun.abSwitch],"effects");
}
// An enemy the target phase turns to: the nearest live one of the room, this
// close (horizontal units; Link walks toward it until lockNear).
constexpr float enemyReach=2000.0f,lockNear=450.0f;
// Once per picture of a room case's phases: the pictures the target phase
// held a lock in (play-frames target_locked has them one by one).
void notePictureCoverage(const DevGameStatus&){
    auto& c=caseRun.coverage;
    if(tour.phase==targetPhase){++c.targetPictures;if(caseRun.haveTick&&caseRun.tick.locked)++c.lockedPictures;}
}
// The target phase, tick by tick: Link turns toward the nearest enemy in
// reach (no L while turning: L held without a target fixes his facing), then
// holds L, walking on while farther than lockNear, released 2 ticks in 24
// while nothing is locked (a press finds a target, holding does not). Locked,
// or with no enemy, the phase's older pattern: L, strafe from half way, B
// cuts and A jumps.
void targetPad(unsigned f,unsigned n,std::uint32_t& keys,std::int16_t& circleX,std::int16_t& circleY){
    const auto& t=caseRun.tick;
    const unsigned percent=f*100/n;
    const auto pulse=[&](unsigned period,unsigned offset){return (f+period-offset)%period<3;};
    if(t.valid&&t.enemy&&t.enemyDistance<enemyReach&&!t.locked&&percent<60){
        const float dx=t.enemyX-t.position[0],dz=t.enemyZ-t.position[2];
        const int toward=route::wrapAngle(int(std::lround(std::atan2(dx,dz)*32768.0/3.14159265358979)));
        const bool facing=std::abs(route::angleError(toward,t.linkYaw))<=route::degreesToAngle(30.0f);
        if(!facing)route::worldStick(toward,t.cameraYaw,70.0f,circleX,circleY);
        else{
            if(f%24>=2)keys|=KEY_L;
            if(t.enemyDistance>lockNear)route::worldStick(toward,t.cameraYaw,110.0f,circleX,circleY);
        }
        return;
    }
    keys|=KEY_L;
    if(t.valid&&!t.locked&&f%24<2)keys&=~KEY_L;
    if(percent>=50)circleX=150;
    if(pulse(16,0))keys|=KEY_B;
    if(pulse(32,8))keys|=KEY_A;
}
// The walk, the action and the target phases along world headings relative
// to Link's heading at the spawn (the camera's own yaw only converts them to
// the stick): the same route whatever the camera did before.
bool harnessMovement(unsigned phase,unsigned f,unsigned n,std::uint32_t& keys,std::int16_t& circleX,std::int16_t& circleY){
    if constexpr(!harnessBuilt)return false;
    auto& run=caseRun;
    const auto& t=run.tick;
    switch(phase){
    case 2:route::worldStick(run.spawnLinkYaw+route::walkLeg(f,n),t.cameraYaw,150.0f,circleX,circleY);return true;
    case actionPhase:{
        // One action per slot (tour_route.hpp actionInput, L31), planned at the
        // slot's first tick from where Link stands (actionPlan, L31b): a roll
        // back toward the phase's first place when he is farther than
        // actionHomeRadius from it. A slot played again is planned again.
        if(!run.actionAnchorSet&&t.valid){run.actionAnchorSet=true;run.actionAnchor[0]=t.position[0];run.actionAnchor[1]=t.position[2];}
        const unsigned slot=f/route::actionSlotTicks;
        if(f%route::actionSlotTicks==0||run.actionPlanSlot!=slot){
            run.actionPlanSlot=slot;
            run.actionPlan=t.valid&&run.actionAnchorSet?route::actionPlan(slot,run.actionAnchor[0]-t.position[0],run.actionAnchor[1]-t.position[2],
                run.spawnLinkYaw):route::scheduledPlan(slot);
            if(run.actionPlan.home&&slot<n/route::actionSlotTicks)++run.homePlans;
        }
        const auto in=route::actionInput(f,n,run.actionPlan);
        if(in.keys&route::actionKeyA)keys|=KEY_A;
        if(in.keys&route::actionKeyB)keys|=KEY_B;
        if(in.keys&route::actionKeyL)keys|=KEY_L;
        if(in.world)route::worldStick(caseRun.spawnLinkYaw+in.heading,t.cameraYaw,in.magnitude,circleX,circleY);
        else{circleX=in.x;circleY=in.y;}
        return true;}
    // Held past its length for its pictures (targetHeld): the pattern again.
    case targetPhase:targetPad(f%n,n,keys,circleX,circleY);return true;
    default:return false;
    }
}
// ---- in-run A/B ----
bool abWasChosen;
#if defined(DUSK_GAME_DIAGNOSTICS)
unsigned mirrorProbeOwner(const char* name){
    if(!std::strcmp(name,"omitlink"))return 0xfd+1; // fpcNm_ALINK_e
    if(!std::strcmp(name,"omitmirror"))return features::mirrorChainOwner;
    if(!std::strcmp(name,"omitroom"))return features::mirrorRoomOwner;
    return 0;
}
#endif
// Sets one switch of ab= to the build's value (false) or the opposite (true).
bool abApply(unsigned sw,bool flipped){
    const char* name=harness.ab[sw];
    caseRun.abFlipped=flipped;
#if defined(DUSK_GAME_DIAGNOSTICS)
    if(const unsigned owner=mirrorProbeOwner(name)){
        mirrorDrawProbe={};
        if(last.room!=4||!last.stage||std::strcmp(last.stage,"F_SP125"))return false;
        mirrorDrawProbe.owner=owner;
        mirrorDrawProbe.omit=flipped;
        return true;
    }
#endif
    if(!std::strcmp(name,"effects")){setPlain(flipped);return true;}
    // GPU cost probes (gpu_sync.hpp platformSetGpuAblation): flipped, the PICA
    // gets no fill, one triangle a draw, both, or vertex 0 for every index. The
    // picture is lost meanwhile.
    if(!std::strcmp(name,"nofill")){platformSetGpuAblation(flipped?1u:0u);return true;}
    if(!std::strcmp(name,"novert")){platformSetGpuAblation(flipped?2u:0u);return true;}
    if(!std::strcmp(name,"bare")){platformSetGpuAblation(flipped?3u:0u);return true;}
    if(!std::strcmp(name,"degen")){platformSetGpuAblation(flipped?4u:0u);return true;}
    if(!std::strcmp(name,"flat")){platformSetGpuAblation(flipped?9u:0u);return true;}
    if(!std::strcmp(name,"tiny")){platformSetGpuAblation(flipped?17u:0u);return true;}
    if(!std::strcmp(name,"cycle")){platformSetGpuAblation(flipped?41u:0u);return true;}
    if(!std::strcmp(name,"notex")){platformSetGpuAblation(flipped?64u:0u);return true;}
    // Distinct vertices under `flat`: the draw's first 16, 24, 32, 48, 64 or
    // 256 vertices over and over (how many computed vertices the PICA keeps:
    // 16 cost nothing and 64 a vertex program each, console run 1fe033f5);
    // `pair64`: vertices 0 and 64 in turn (costly only if the PICA keeps a
    // vertex in the place its index's low bits name). A draw too short for
    // its pattern repeats its first triangle (gpu_sync_ctru.cpp).
    if(!std::strcmp(name,"ring256")){platformSetGpuAblation(flipped?1033u:0u);return true;}
    if(!std::strcmp(name,"ring16")){platformSetGpuAblation(flipped?265u:0u);return true;}
    if(!std::strcmp(name,"ring64")){platformSetGpuAblation(flipped?521u:0u);return true;}
    if(!std::strcmp(name,"ring24")){platformSetGpuAblation(flipped?2057u:0u);return true;}
    if(!std::strcmp(name,"ring32")){platformSetGpuAblation(flipped?4105u:0u);return true;}
    if(!std::strcmp(name,"ring48")){platformSetGpuAblation(flipped?8201u:0u);return true;}
    if(!std::strcmp(name,"pair64")){platformSetGpuAblation(flipped?16393u:0u);return true;}
    // The lower-screen companion: flipped, it is held off (lower screen to the
    // console, the whole HUD back on the top screen with its minimap).
    if(!std::strcmp(name,"companion")){dusk::companion::setCompanionHeldOff(flipped);return true;}
    if(!std::strncmp(name,"logic:",6))return hooks.logicSwitch&&hooks.logicSwitch(name+6,flipped);
    if(!std::strncmp(name,"pace:",5))return hooks.paceSwitch&&hooks.paceSwitch(name+5,flipped);
    // A paint switch of `More` (pktskip, selskin, keytrim, recstore,
    // linknative): held off
    // through moreWithout, as paint-ab.txt's STATS button does.
    if(const unsigned more=features::moreMaskOf(name)){
        if(!abWasChosen)return false;
        features::setMoreWithout(flipped?(caseRun.abSavedMoreWithout|more):caseRun.abSavedMoreWithout);
        return true;
    }
    const features::Mask mask=features::maskOf(name);
    if(!mask)return false;
    // An improvement the session has on is held off through the same mask the
    // measurements use. One it has off is not switched on in the middle of a
    // run (some start threads or tables at boot): its blocks are left out.
    if(!abWasChosen)return false;
    features::setWithout(flipped?(caseRun.abSavedWithout|mask):caseRun.abSavedWithout);
    return true;
}
// The first switch from `sw` on that can be set; abCount when none is left.
// A name that is no switch, or an improvement off in this session, is
// reported once in the log and left out (no ab.csv rows).
void abBeginSwitch(unsigned sw){
    for(;sw<harness.abCount;++sw){
        caseRun.abSwitch=sw;caseRun.abBlock=caseRun.abPicture=0;caseRun.block={};
        const features::Mask mask=features::maskOf(harness.ab[sw]);
        const unsigned more=features::moreMaskOf(harness.ab[sw]);
        unsigned id=0;while(mask&&!(mask>>id&1u))++id;
        unsigned moreId=0;while(more&&!(more>>moreId&1u))++moreId;
        abWasChosen=mask?features::chosen[id]:more?features::moreChosen[moreId]:false;
        caseRun.abSavedWithout=features::without;caseRun.abSavedMoreWithout=features::moreWithout;
        if(abApply(sw,false))return;
        OSReport("Native test A/B: %s is no switch or is off in this session; left out\n",harness.ab[sw]);
    }
    caseRun.abSwitch=harness.abCount;caseRun.abFlipped=false;
#if defined(DUSK_GAME_DIAGNOSTICS)
    mirrorDrawProbe={};
#endif
}
// Back to the build's state (a case that ends or a test that stops in a block).
void abRestore(){
    if constexpr(!harnessBuilt)return;
    if(caseRun.step==abRun&&caseRun.abSwitch<harness.abCount&&caseRun.abFlipped)abApply(caseRun.abSwitch,false);
    caseRun.abFlipped=false;
#if defined(DUSK_GAME_DIAGNOSTICS)
    mirrorDrawProbe={};
#endif
}
void abFinishBlock(){
    auto& run=caseRun;auto& b=run.block;
#if defined(DUSK_GAME_DIAGNOSTICS)
    if(mirrorDrawProbe.owner){
        const auto& p=mirrorDrawProbe;
        OSReport("Native Mirror draw probe: %s block=%u state=%u owner=%u packets=%u shapes=%u mixed=%u omitted=%u\n",
                 harness.ab[run.abSwitch],run.abBlock,route::abState(run.abBlock),p.owner,p.packets,p.shapes,p.mixed,p.omitted);
    }
#endif
    if(run.abResults<sizeof(run.ab)/sizeof(*run.ab)){
        const auto& t=run.tick;
        run.ab[run.abResults++]={run.abSwitch,run.abBlock,route::abState(run.abBlock),b.firstFrame,b.lastFrame,b.pictures,b.ticks,
            float(b.seconds),b.mean(b.intervalSum),b.p95(),b.mean(b.exec),b.mean(b.update),b.mean(b.paint),b.mean(b.draw),
            b.mean(b.gpu),b.mean(b.gpuWait),b.mean(b.draws),t.position[0],t.position[1],t.position[2],route::angleToDegrees(t.cameraYaw)};
    }
    b={};
}
// One picture of the A/B step; false when every switch is done.
void viewShot(unsigned view);
bool abStep(const DevGameStatus& status,float interval){
    auto& run=caseRun;
    if(run.abSwitch>=harness.abCount)return false;
    if(!run.abPicture&&!run.abBlock&&measured::active())return true; // a measurement owns the switches
#if defined(DUSK_GAME_DIAGNOSTICS)
    if(mirrorDrawProbe.owner&&harness.abSettle&&run.abPicture+1==harness.abSettle){
        mirrorDrawProbe.packets=mirrorDrawProbe.shapes=mirrorDrawProbe.mixed=mirrorDrawProbe.omitted=0;
    }
#endif
    if(run.abPicture>=harness.abSettle)
        run.block.add(unsigned(status.frame),interval,status.execMs,status.updateMs,status.paintMs,status.drawMs,status.gpuMs,
                      status.gpuWaitMs,status.draws,status.ticks);
    if(++run.abPicture<harness.abSettle+harness.abPictures)return true;
    abFinishBlock();run.abPicture=0;
    if(harness.abShots&&run.abBlock<=1)viewShot(10+run.abSwitch*2+run.abBlock);
    if(++run.abBlock>=harness.abBlocks){
        abApply(run.abSwitch,false);
        abBeginSwitch(run.abSwitch+1);
        if(run.abSwitch>=harness.abCount)return false;
    }else abApply(run.abSwitch,route::abState(run.abBlock)!=0);
    tagProgram();
    return true;
}
// ---- the still program ----
void viewShot(unsigned view){
    char path[160];
    if(harness.exportDir[0])std::snprintf(path,sizeof(path),"%s/case-%03u-view-%u.bmp",harness.exportDir,tour.index+1,view);
    else std::snprintf(path,sizeof(path),"%s/view-%u.bmp",tour.zoneDir,view);
    writeBmp(path,GFX_TOP,400);flagNextFrameTelemetry(telemetryDiagnosticFrame);
}
// view_body= (L30): the wolf's camera rests behind him, so his body turns
// toward the view first (tour_route.hpp BodyTurn); 2: Link's as well.
bool bodyTurnWanted(){return harness.viewBody==2||(harness.viewBody==1&&caseRun.haveTick&&caseRun.tick.wolf);}
void startTurn(StillStep step,int target){
    caseRun.step=step;caseRun.target=target;caseRun.stepTicks=caseRun.stepPictures=0;caseRun.camera.reset();
    caseRun.body.start(bodyTurnWanted());tagProgram();
}
// After the views (or without them): the sweep, the A/B blocks, the end.
void afterViews(){
    auto& run=caseRun;
    if(harness.sweep&&run.step!=worstHold&&run.step!=sweepTurn){
        run.step=sweepTurn;run.stepTicks=run.stepPictures=0;run.sweepTurned=0;run.sweepLastYaw=run.tick.cameraYaw;tagProgram();return;
    }
    if(harness.abCount){
        run.step=abRun;abBeginSwitch(0);
        if(run.abSwitch<harness.abCount){tagProgram();return;}
    }
    run.step=stillDone;tagProgram();
}
// One picture of the still phase past its own length. True while the
// program holds the phase.
bool stillProgram(const DevGameStatus& status){
    if constexpr(!harnessBuilt)return false;
    auto& run=caseRun;
    const float interval=pictureInterval(status);
    run.stepTicks+=status.ticks;++run.stepPictures;
    switch(run.step){
    case stillBase:
        run.holdBase=tour.phaseFrame;
        if(!programAsked()||!run.spawnKnown){run.step=stillDone;return false;}
        if(harness.views)startTurn(viewTurn,run.spawnCamYaw);
        else afterViews();
        return run.step!=stillDone;
    case viewTurn:case worstTurn:{
        if(run.body.finished()&&run.camera.gaveUp()){
            // Three probes turned nothing: a fixed camera (small interiors).
            OSReport("Native test zone %u: the camera does not answer the C-stick here; views and sweep left out\n",tour.index+1);
            run.cameraFixed=true;run.step=sweepTurn;afterViews();
            return run.step!=stillDone;
        }
        const bool there=route::viewTurnDone(run.camera,run.body,run.target,run.tick.cameraYaw,viewTolerance);
        if(there||run.stepTicks>=harness.turnTicks){
            auto& v=run.views[run.step==worstTurn?4:run.view];
            v={};v.target=run.target;
            run.step=run.step==worstTurn?worstHold:viewHold;run.stepTicks=run.stepPictures=0;
        }
        return true;}
    case viewHold:case worstHold:{
        auto& v=run.views[run.step==worstHold?4:run.view];
        if(!v.pictures)v.firstFrame=unsigned(status.frame);
        v.lastFrame=unsigned(status.frame);++v.pictures;v.ms+=interval;
        if(run.stepTicks<harness.viewTicks)return true;
        const auto& t=run.tick;
        v.reached=t.cameraYaw;v.position[0]=t.position[0];v.position[1]=t.position[1];v.position[2]=t.position[2];
        v.ok=route::viewReached(run.camera,v.target,t.cameraYaw,viewTolerance);v.taken=true;
        if(harness.viewShots)viewShot(run.step==worstHold?4:run.view);
        if(run.step==viewHold){
            run.coverage.viewsReached+=v.ok;
            if(++run.view<harness.views){startTurn(viewTurn,run.spawnCamYaw+int(run.view)*16384);return true;}
        }
        if(run.step==worstHold){run.step=sweepTurn;} // marks the sweep done for afterViews
        afterViews();
        return run.step!=stillDone;}
    case sweepTurn:{
        const int yaw=run.tick.cameraYaw;
        run.sweepTurned+=std::abs(route::wrapAngle(yaw-run.sweepLastYaw));run.sweepLastYaw=yaw;
        run.buckets.add(route::wrapAngle(yaw-run.spawnCamYaw),interval);
        if(run.sweepTurned<route::fullTurn&&run.stepTicks<harness.sweepTicks)return true;
        run.worst=run.buckets.worst(2);
        if(run.worst<0)run.worst=run.buckets.worst(1);
        if(run.worst>=0){startTurn(worstTurn,run.spawnCamYaw+route::YawBuckets::centre(unsigned(run.worst)));return true;}
        afterViews();
        return run.step!=stillDone;}
    case abRun:
        if(abStep(status,interval))return true;
        run.step=stillDone;tagProgram();
        return false;
    case stillDone:return false;
    }
    return false;
}
// The pad while the program holds the still phase: turns steer the camera,
// the sweep turns it at a constant push, everything else stands.
void stillProgramPad(std::int16_t& cstickX,std::int16_t& circleX,std::int16_t& circleY){
    if constexpr(!harnessBuilt)return;
    auto& run=caseRun;
    switch(run.step){
    // The body first when asked (view_body=), then the camera.
    case viewTurn:case worstTurn:
        cstickX=route::viewTurnPad(run.camera,run.body,run.target,run.tick.linkYaw,run.tick.cameraYaw,viewTolerance,circleX,circleY);break;
    // A held view is corrected only when it drifted past twice the band.
    case viewHold:case worstHold:cstickX=route::viewHoldPad(run.camera,run.target,run.tick.cameraYaw,viewTolerance);break;
    // The sweep turns about 2 degrees a tick on average: a camera that turns
    // faster at its smallest push (the game's: about 7.5) is pushed one tick
    // in several (sweepStep: what the last pushed tick turned). The push for
    // 2 degrees a tick comes from the learned response (L30b, stickFor).
    case sweepTurn:{
        const int stick=run.camera.known?run.camera.stickFor(364,1,140):96;
        run.sweepDue+=364;
        const int step=std::max(run.sweepStep,364);
        if(run.sweepDue>=step){run.sweepDue-=step;cstickX=std::int16_t(stick*run.camera.sign);}
        else cstickX=0;
        run.camera.lastStick=cstickX;break;}
    default:break;
    }
}
// ---- outputs of a room case ----
bool appendLine(const char* name,const char* header,const char* line){
    char path[128];std::snprintf(path,sizeof(path),"%s/%s",tour.dir,name);
    struct stat info{};
    const bool fresh=stat(path,&info)!=0;
    auto* file=std::fopen(path,"ab");
    if(!file)return false;
    bool ok=(!fresh||std::fputs(header,file)>=0)&&std::fputs(line,file)>=0;
    return !std::fclose(file)&&ok;
}
// A copy of `source` as `name` in the export folder (export=).
bool exportFile(const char* source,const char* name){
    if(!harnessBuilt||!harness.exportDir[0])return false;
    auto* in=std::fopen(source,"rb");
    if(!in)return false;
    char target[160];std::snprintf(target,sizeof(target),"%s/%s",harness.exportDir,name);
    auto* out=std::fopen(target,"wb");
    // A heap buffer only while copying (16 KB: few SD calls).
    constexpr std::size_t size=16384;
    char* buffer=static_cast<char*>(std::malloc(size));
    bool ok=out!=nullptr&&buffer!=nullptr;
    while(ok){
        const auto n=std::fread(buffer,1,size,in);
        if(!n)break;
        ok=std::fwrite(buffer,1,n,out)==n;
    }
    std::free(buffer);
    std::fclose(in);
    if(out)ok=!std::fclose(out)&&ok;
    return ok;
}
void exportCaseFile(const char* dir,const char* file){
    char source[176],name[64];
    std::snprintf(source,sizeof(source),"%s/%s",dir,file);
    std::snprintf(name,sizeof(name),"case-%03u-%s",tour.index+1,file);
    exportFile(source,name);
}
// The tour's harness files at its end (forge.test moves tour.txt, summary.csv
// and zones.csv itself: never written here, a rename onto them would fail).
void exportTourFiles(){
    if(!harness.exportDir[0])return;
    for(const char* name:{"ab.csv","view-results.csv","sweep.csv","story.csv"}){
        char source[128];std::snprintf(source,sizeof(source),"%s/%s",tour.dir,name);
        exportFile(source,name);
    }
}
// report.txt's [harness] section of a room case.
void reportCaseHarness(std::FILE* report){
    if constexpr(!harnessBuilt)return;
    const auto& run=caseRun;
    char coverage[7];run.coverage.text(coverage);
    {
        std::fprintf(report,"[harness]\nroute=%s\nroute_ticks=%lu\nreseed=%s\ncase_seed=%08lx\nspawn_link_yaw=%.1f\nspawn_camera_yaw=%.1f\n"
            "coverage=%s\nwalk_distance=%.1f\nactions_done=%u\nitems_used=%u\nenemy_seen=%d\ntarget_locked_pictures=%u\ntarget_pictures=%u\n"
            "menu_opened=%u\nviews_reached=%u/%u\ncamera_fixed=%d\n",harness.ticks?"ticks":"pictures",static_cast<unsigned long>(run.routeTick),
            harness.reseed?"yes":"no",static_cast<unsigned long>(run.seed),route::angleToDegrees(run.spawnLinkYaw),
            route::angleToDegrees(run.spawnCamYaw),coverage,run.coverage.walkDistance,run.coverage.actions,run.coverage.items,
            int(run.coverage.enemySeen),run.coverage.lockedPictures,run.coverage.targetPictures,run.coverage.menuState(),
            run.coverage.viewsReached,run.coverage.viewsAsked,int(run.cameraFixed));
        if(run.worst>=0)std::fprintf(report,"worst_yaw=%.0f\nworst_view_ms=%.2f\n",route::angleToDegrees(route::YawBuckets::centre(unsigned(run.worst))),
            run.views[4].pictures?run.views[4].ms/run.views[4].pictures:0.0);
        // The target phase as it ran (L31): its ticks, and the pictures it was held for.
        std::fprintf(report,"target_ticks=%u\ntarget_ticks_asked=%u\ntarget_pictures_asked=%u\naction_ticks=%u\nview_body=%u\n",
            run.coverage.targetTicks,phaseFrames(targetPhase),harness.ticks?harness.targetPictures:0u,phaseFrames(actionPhase),harness.viewBody);
        // Game events inside the route phases (L31b): the ticks each phase's
        // clock waited (event_hold= the cap a phase; 0: off), the action ticks
        // played again after a hold, the phases whose cap ended a hold; and
        // the action phase's plan: slots planned as a roll back toward its
        // first place, the farthest Link went from that place (units).
        if(harness.ticks){
            unsigned total=0;
            for(unsigned p=0;p<phaseCount;++p)total+=run.holdTicks[p];
            std::fprintf(report,"event_hold=%u\nevent_hold_ticks=%u\n",harness.eventHold,total);
            for(unsigned p=0;p<phaseCount;++p)if(eventHoldPhases>>p&1u)std::fprintf(report,"%s_event_hold_ticks=%u\n",phases[p].name,run.holdTicks[p]);
            std::fprintf(report,"action_replayed_ticks=%u\nevent_hold_capped=",run.replayTicks);
            if(!run.holdCapped)std::fputs("none",report);
            for(unsigned p=0,first=1;p<phaseCount;++p)if(run.holdCapped>>p&1u){std::fprintf(report,first?"%s":",%s",phases[p].name);first=0;}
            std::fprintf(report,"\naction_home_slots=%u\naction_drift_max=%.1f\n",run.homePlans,run.actionDrift);
        }
        // The case's start in the loop's logic ticks (P64): the load (warp to
        // arrival) runs in wall time, arrival to route tick 0 is the same at any
        // picture rate (20 ticks held, the settle, an arrival event's ticks).
        if(harness.ticks)std::fprintf(report,"load_logic_ticks=%lu\narrival_logic_tick=%lu\nroute_logic_tick=%lu\nstart_ticks_after_arrival=%lu\n",
            static_cast<unsigned long>(tour.arrivalLogicTick-tour.loadLogicTick),static_cast<unsigned long>(tour.arrivalLogicTick),
            static_cast<unsigned long>(tour.routeLogicTick),static_cast<unsigned long>(tour.routeLogicTick-tour.arrivalLogicTick));
    }
    // Per-core idle counters (idle_cores=, L29): busy percent per phase and
    // over the play phases idle..still.
    if(coreBook.cores){
        std::fprintf(report,"[cores]\nidle_cores_counted=%x\nidle_cores_asked=%x\nidle_gap_us=%.1f\n",coreBook.cores,harness.idleCores,
            coreidle::gapMicroseconds());
        for(unsigned c=0;c<coreidle::maxCores;++c)if(coreBook.cores>>c&1u)
            std::fprintf(report,"core%u_busy_pct=%.1f\n",c,coreBook.busy(c,0,stillPhase));
        for(unsigned p=0;p<phaseCount;++p){
            std::fprintf(report,"%s_seconds=%.3f\n",phases[p].name,double(coreBook.wall[p])/SYSCLOCK_ARM11);
            for(unsigned c=0;c<coreidle::maxCores;++c)if(coreBook.cores>>c&1u)
                std::fprintf(report,"%s_core%u_busy_pct=%.1f\n",phases[p].name,c,coreBook.busy(c,p,p));
        }
    }
}
// The room case's tour files: view-results.csv, sweep.csv, ab.csv (one row per
// view, bucket and block), its route.csv (route_log=1), then the exports.
void writeCaseHarness(const Entry& e){
    if constexpr(!harnessBuilt)return;
    auto& run=caseRun;
    const auto& z=zoneStages[e.stage];const auto& r=zoneRooms[e.room];
    char line[512];
    for(unsigned v=0;v<5;++v){
        const auto& view=run.views[v];
        if(!view.taken)continue;
        std::snprintf(line,sizeof(line),"%u,%s,%d,%s,%u,%.1f,%.1f,%.1f,%d,%.1f,%.1f,%.1f,%u,%.2f,%u,%u,%.1f\n",tour.index+1,z.stage,int(r.room),
            e.form?"wolf":"human",v,route::angleToDegrees(view.target-run.spawnCamYaw),route::angleToDegrees(view.reached-run.spawnCamYaw),
            route::angleToDegrees(route::angleError(view.reached,view.target)),int(view.ok),view.position[0],view.position[1],view.position[2],
            view.pictures,view.pictures?view.ms/view.pictures:0.0,view.firstFrame,view.lastFrame,route::angleToDegrees(run.spawnCamYaw));
        appendLine("view-results.csv","case,stage,room,form,view,target_yaw,reached_yaw,error_deg,reached,x,y,z,pictures,mean_ms,first_frame,last_frame,spawn_camera_yaw\n",line);
    }
    if(harness.sweep)for(unsigned b=0;b<route::YawBuckets::count;++b){
        std::snprintf(line,sizeof(line),"%u,%s,%d,%s,%u,%.0f,%u,%.2f,%d\n",tour.index+1,z.stage,int(r.room),e.form?"wolf":"human",b,
            route::angleToDegrees(route::YawBuckets::centre(b)),run.buckets.pictures[b],run.buckets.mean(b),int(run.worst==int(b)));
        appendLine("sweep.csv","case,stage,room,form,bucket,yaw,pictures,mean_ms,worst\n",line);
    }
    for(unsigned i=0;i<run.abResults;++i){
        const auto& a=run.ab[i];
        std::snprintf(line,sizeof(line),"%u,%s,%d,still,%s,%u,%u,%u,%u,%u,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.1f,%u,%.2f,%.2f,%.2f,%.1f\n",
            tour.index+1,z.stage,int(r.room),harness.ab[a.sw],a.block,a.state,a.firstFrame,a.lastFrame,a.pictures,a.seconds,a.mean,a.p95,
            a.exec,a.update,a.paint,a.draw,a.gpu,a.gpuWait,a.draws,a.ticks,a.x,a.y,a.z,a.yaw);
        appendLine("ab.csv","case,stage,room,phase,switch,block,state,first_frame,last_frame,pictures,seconds,mean_ms,p95_ms,exec_ms,update_ms,"
            "paint_ms,draw_ms,gpu_ms,gpu_wait_ms,draws,ticks,x,y,z,yaw\n",line);
    }
    if(routeSamples&&routeSampleCount){
        char path[176];std::snprintf(path,sizeof(path),"%s/route.csv",tour.zoneDir);
        if(auto* file=std::fopen(path,"wb")){
            // One SD write per 8 KB (about 27 ms per call on the console).
            char* buffer=static_cast<char*>(std::malloc(8192));
            if(buffer)std::setvbuf(file,buffer,_IOFBF,8192);
            std::fputs("tick,phase,phase_tick,step,x,y,z,link_yaw,camera_yaw,locked,menu,event,proc,held\n",file);
            for(unsigned i=0;i<routeSampleCount;++i){
                const auto& q=routeSamples[i];
                std::fprintf(file,"%lu,%s,%u,%u,%.2f,%.2f,%.2f,%.2f,%.2f,%u,%u,%u,%u,%u\n",static_cast<unsigned long>(q.tick),
                    q.phase<phaseCount?phases[q.phase].name:"-",unsigned(q.phaseTick),unsigned(q.step),
                    q.x,q.y,q.z,route::angleToDegrees(q.linkYaw),route::angleToDegrees(q.cameraYaw),unsigned(q.flags&1u),unsigned(q.flags>>1&1u),unsigned(q.flags>>2&1u),unsigned(q.proc),unsigned(q.flags>>3&1u));
            }
            std::fclose(file);
            std::free(buffer);
        }
    }
    exportCaseFile(tour.zoneDir,"report.txt");exportCaseFile(tour.zoneDir,"measure.txt");
    if(routeSamples&&routeSampleCount)exportCaseFile(tour.zoneDir,"route.csv");
}
// summary.csv's trailing harness columns of a finished room case.
void summaryHarnessColumns(std::FILE* file){
    if constexpr(!harnessBuilt)return;
    const auto& run=caseRun;
    char coverage[7];run.coverage.text(coverage);
    double worstMs=run.views[4].pictures?run.views[4].ms/run.views[4].pictures:0.0;
    std::fprintf(file,",%s,%.1f,%u,%u,%u,%u,",coverage,run.coverage.walkDistance,run.coverage.actions,run.coverage.items,
        run.coverage.lockedPictures,run.coverage.menuState());
    if(run.worst>=0)std::fprintf(file,"%.0f,%.2f",route::angleToDegrees(route::YawBuckets::centre(unsigned(run.worst))),worstMs);
    else std::fputs(",",file);
    std::fprintf(file,",,%u,%d,%u,%u,%s,%08lx,%lu",run.coverage.targetPictures,int(run.coverage.enemySeen),run.coverage.viewsReached,
        run.coverage.viewsAsked,harness.ticks?"ticks":"pictures",static_cast<unsigned long>(run.seed),static_cast<unsigned long>(run.routeTick));
    // target_ticks, then the busy percent of cores 0-3 over idle..still (empty: not counted).
    std::fprintf(file,",%u",run.coverage.targetTicks);
    for(unsigned c=0;c<coreidle::maxCores;++c){
        const float busy=coreBook.busy(c,0,stillPhase);
        if(busy>=0)std::fprintf(file,",%.1f",busy);else std::fputc(',',file);
    }
}
void statsLine(std::FILE* file,const char* name,const TelemetryStats& s){
    std::fprintf(file,"[%s]\nframes=%lu\nflagged_frames=%lu\nsaturated=%lu\nloop_mean_ms=%.2f\nloop_p50_ms=%.2f\nloop_p95_ms=%.2f\nloop_p99_ms=%.2f\nloop_max_ms=%.2f\nfps=%.2f\n"
        "exec_mean_ms=%.2f\nexec_p95_ms=%.2f\nexec_max_ms=%.2f\npaint_ms=%.2f\nupdate_ms=%.2f\ndraw_ms=%.2f\npace_ms=%.2f\ngpu_wait_ms=%.2f\ngpu_tail_ms=%.2f\naudio_mix_ms=%.2f\n"
        "draws=%.1f\nframes_over_34ms=%lu\nframes_over_40ms=%lu\nframes_over_50ms=%lu\ngpu_busy_ms=%.2f\ngpu_idle_ms=%.2f\n",name,
        static_cast<unsigned long>(s.frames),static_cast<unsigned long>(s.flagged),static_cast<unsigned long>(s.saturated),
        s.loopMean,s.loopP50,s.loopP95,s.loopP99,s.loopMax,s.loopMean>0?1000.0f/s.loopMean:0.0f,s.execMean,s.execP95,s.execMax,
        s.paint,s.update,s.draw,s.pace,s.gpuWait,s.gpuTail,s.audio,s.draws,
        static_cast<unsigned long>(s.over34),static_cast<unsigned long>(s.over40),static_cast<unsigned long>(s.over50),s.gpuBusy,s.gpuIdle);
}
bool writeZoneMeasurements(const char* dir);
bool finishZone(const DevGameStatus& status){
    const auto& e=current();const auto& z=zoneStages[e.stage];const auto& r=zoneRooms[e.room];
    const std::uint16_t zone=std::uint16_t(tour.index+1);
    const char* result=zoneStatus(status,r.room);
    writeZoneMeasurements(tour.zoneDir);
    char path[160];
    TelemetryStats all{};frameTelemetryStats(zone,-1,all,apartPhases);
    std::snprintf(path,sizeof(path),"%s/report.txt",tour.zoneDir);
    if(auto* file=std::fopen(path,"wb")){
        std::fprintf(file,"zone=%u\nstage=%s\nlabel=%s\nroom=%d\npoint=%d\nform=%s\nstatus=%s\nfinal_stage=%.8s\nfinal_room=%d\nfinal_layer=%d\n"
            "load_seconds=%.2f\nplayer_position=%.1f %.1f %.1f\nrejected_draws_in_zone=%llu\ndegraded_draws_in_zone=%llu\n",
            unsigned(zone),z.stage,z.label,int(r.room),roomSurveyPoint(e),e.form?"wolf":"human",result,status.stage,status.room,status.layer,
            double(tour.loadTicks)/SYSCLOCK_ARM11,status.position[0],status.position[1],status.position[2],
            static_cast<unsigned long long>(status.rejected-tour.rejected0),static_cast<unsigned long long>(status.degraded-tour.degraded0));
        std::fprintf(file,"state_seed=%08lx\nloadout=%s\n",static_cast<unsigned long>(randomLoadout()?zoneSeed(tour.index):0),
            hooks.loadout?hooks.loadout():"unknown");
        std::fprintf(file,"arrival_event_pictures=%u\nevent_pictures_in_zone=%u\n",tour.arrivalEventPictures,tour.eventPictures);
        // Why a zone ended "died" or "moved", without the disc or a dump.
        std::fprintf(file,"life_at_end=%d\ndied_in_phase=%s\nscene_change_in_zone=%s\n",status.life,tour.died?phases[tour.diedPhase].name:"none",
            tour.leftBy[0]?tour.leftBy:"none");
        std::fprintf(file,"menu_pictures_open=%u\nmenu_phase_pictures=%u\nblocked_door_inputs=%u\n",
                     tour.menuPictures,menuPhaseOn?phaseFrames(menuPhase):0u,tour.blockedDoorInputs);
        // The section keeps its Alpha 6 name: the menu phase is left out of it too.
        statsLine(file,"all phases except plain and profile",all);
        for(unsigned p=0;p<phaseCount;++p)if(p!=profilePhase){TelemetryStats part{};frameTelemetryStats(zone,int(p),part);statsLine(file,phases[p].name,part);}
        reportCaseHarness(file);
        const auto heap=mallinfo();
        std::fprintf(file,"[memory]\nlinear_free=%lu\nvram_free=%lu\napplication_used=%lu\nmalloc_used=%lu\nmalloc_free=%lu\n"
            "telemetry_dropped=%lu\ntelemetry_saturated=%lu\n[renderer]\n",
            static_cast<unsigned long>(linearSpaceFree()),static_cast<unsigned long>(vramSpaceFree()),
            static_cast<unsigned long>(osGetMemRegionUsed(MEMREGION_APPLICATION)),static_cast<unsigned long>(heap.uordblks),
            static_cast<unsigned long>(heap.fordblks),static_cast<unsigned long>(frameTelemetryDropped()),
            static_cast<unsigned long>(frameTelemetrySaturated()));
        if(hooks.report)hooks.report(file);
        std::fclose(file);
    }
    std::snprintf(path,sizeof(path),"%s/frames.csv",tour.zoneDir);
    if(auto* file=std::fopen(path,"wb")){
        static char buffer[16384];std::setvbuf(file,buffer,_IOFBF,sizeof(buffer));
        writeFrameTelemetryZone(file,zone);std::fclose(file);
    }
    std::snprintf(path,sizeof(path),"%s/log.txt",tour.zoneDir);
    waitForGpuListCaptureWrite(); // Include this room's sidecar receipt even on a slow card.
    if(auto* file=std::fopen(path,"wb")){writeNativeLogSince(tour.logMark,file);std::fclose(file);}
    // The zone's last picture: after the profile phase (see dev_console.hpp).
    if(tour.mode!=modeEverything){
        std::snprintf(path,sizeof(path),"%s/shot2.bmp",tour.zoneDir);writeBmp(path,GFX_TOP,400);
        std::snprintf(path,sizeof(path),"%s/bottom.bmp",tour.zoneDir);writeBmp(path,GFX_BOTTOM,320);
    }
    std::snprintf(path,sizeof(path),"%s/summary.csv",tour.dir);
    if(auto* file=std::fopen(path,"ab")){
        std::fprintf(file,"%u,%s,%d,%d,%s,%s,%.1f,%lu,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.0f,%lu,%lu,%lu,%llu,%llu,%lu,%lu,%lu",
            unsigned(zone),z.stage,int(r.room),roomSurveyPoint(e),e.form?"wolf":"human",result,double(tour.loadTicks)/SYSCLOCK_ARM11,
            static_cast<unsigned long>(all.frames),all.loopMean,all.loopP50,all.loopP95,all.loopP99,all.loopMax,
            all.loopMean>0?1000.0f/all.loopMean:0.0f,all.execMean,all.execP95,all.paint,all.update,all.draw,all.gpuWait,all.gpuTail,all.audio,
            all.draws,static_cast<unsigned long>(all.over34),static_cast<unsigned long>(all.over40),static_cast<unsigned long>(all.over50),
            static_cast<unsigned long long>(status.rejected-tour.rejected0),static_cast<unsigned long long>(status.degraded-tour.degraded0),
            static_cast<unsigned long>(status.linearFree/1024),static_cast<unsigned long>(status.gameHeapFree/1024),
            static_cast<unsigned long>(status.textureBytes/1024));
        for(unsigned p=0;p<phaseCount;++p)if(p!=profilePhase){TelemetryStats part{};frameTelemetryStats(zone,int(p),part);std::fprintf(file,",%.2f",part.loopMean);}
        std::fprintf(file,",%.2f,%.2f",all.gpuBusy,all.gpuIdle);
        summaryHarnessColumns(file);
        std::fputc('\n',file);std::fclose(file);
    }
    writeCaseHarness(e);
    const bool passed=std::strcmp(result,"ok")==0;
    if(!passed && (tour.mode==modeEverything || std::strcmp(result,"moved")!=0))++tour.failures;
    ++tour.finished;
    return passed;
}
const char* tourStateName();
// The game's first own scene change request of the zone goes to report.txt
// (scene_change_in_zone): a "moved" zone then names its exit and caller.
void noteSceneChange(const DevGameStatus& status){
    if(tour.leftBy[0]||status.sceneChanges==tour.sceneChanges0)return;
    std::snprintf(tour.leftBy,sizeof(tour.leftBy),"%s",status.sceneChange);
    OSReport("Native test zone %u: the game requested a scene change (%s)\n",tour.index+1,tourStateName());
}
void setStoryPhase(story::Phase phase){
    tour.storyRun.phase=phase;
    setFrameTelemetryTag(std::uint16_t(tour.index+1),phase);
    OSReport("Native story step %u %s phase=%s tick=%u\n",tour.index+1,story::steps[tour.index].id,
        story::phaseNames[phase],tour.phaseFrame);
    dirty=true;
}

void appendStoryResult(unsigned index,const char* result,const DevGameStatus& status){
    const auto& step=story::steps[index];
    const auto& run=tour.storyRun;
    const auto& change=run.change;
    const auto& chapter=run.chapterEvidence;
    char path[128];std::snprintf(path,sizeof(path),"%s/story.csv",tour.dir);
    if(auto* file=std::fopen(path,"ab")){
        std::fprintf(file,"%u,%s,%s,%u,%u,%u,%u,%.1f,%u,%u,%u,%u,%u,%u,%u,%u,%d,%llu,%s,%d,%s,%d,%d,%d,%d,%s,%d,%d,%d,%u,%u,%u,%u,%u,%u,%u,%u,%u,%s,%d,%d,%d,%s,%u,%d,%d,%u,%u,%u\n",
            index+1,step.id,result,story::requirements(step),run.facts,tour.phaseFrame,run.rendered,run.furthest,
            run.cutsceneFirst,run.cutsceneLast,run.enemyPeak,run.damageSamples,run.midnaPictures,run.lanternPictures,
            run.attackPictures,unsigned(run.portalActivated),status.life,
            static_cast<unsigned long long>((run.facts&story::origin)?status.rejected-tour.rejected0:0),
            change.fromStage,change.fromRoom,change.toStage,change.toRoom,change.point,change.layer,change.exit,
            status.stage,status.room,status.point,status.layer,unsigned(run.startScene),unsigned(status.playSceneId),run.destinationFrames,
            chapter.abilityTicks,chapter.demoTicks,chapter.timelineTicks,chapter.hits,unsigned(chapter.finishingBlow),unsigned(chapter.duelEnding),
            run.originStage,run.originRoom,run.originPoint,run.originLayer,run.originWolf?"wolf":"human",unsigned(chapter.demoEnded),
            change.warpPortal,change.warpSpawn,unsigned(run.warpProof.confirmed),run.warpProof.departurePictures,run.playableTicks);
        std::fclose(file);
    }
    OSReport("Native story result %u %s %s: facts=%03x required=%03x ticks=%u pictures=%u enemies=%u damage=%u\n",
        index+1,step.id,result,run.facts,story::requirements(step),tour.phaseFrame,run.rendered,run.enemyPeak,run.damageSamples);
}

// A slow view can share its regular dump bucket with a fast room visited
// earlier. Capture the active view while its PICA job buffers still describe it.
void captureSlowRoom(const DevGameStatus& status){
    if(cadenceSurvey())return;
    const unsigned zone=tour.index+1;
    if(tour.mode!=modeEverything || tour.fullDumps || !hooks.fullDump ||
       tour.slowRoomDumps>=8 || tour.lastSlowRoom==zone || tour.moved || tour.died ||
       !status.playScene || status.stageChanging || status.room!=zoneRooms[current().room].room)return;
    TelemetryStats timing{};
    flagNextFrameTelemetry(telemetryDiagnosticFrame);
    constexpr std::uint8_t captureFlags=telemetryDiagnosticFrame|telemetryCaptureOwner|telemetryCaptureWriter|telemetryFullDump;
    const char* window="still";
    if(!frameTelemetryStats(std::uint16_t(zone),stillPhase,timing,0,captureFlags)||timing.frames<12){
        // An asynchronous screenshot can overlap the entire still phase on a
        // slow card. Use uncontaminated ordinary play from this room instead.
        constexpr std::uint32_t afterStill=~((1u<<(stillPhase+1))-1u);
        if(!frameTelemetryStats(std::uint16_t(zone),-1,timing,afterStill,captureFlags)||timing.frames<12)return;
        window="play";
    }
    if(timing.loopP50<100.0f && timing.gpuBusy<80.0f)return;
    const unsigned previousZone=tour.lastSlowRoom;
    ++tour.slowRoomDumps;tour.lastSlowRoom=zone;
    if(!writeState()){
        --tour.slowRoomDumps;tour.lastSlowRoom=previousZone;
        return;
    }
    OSReport("Native slow-room capture zone=%u %s median=%.2f ms GPU busy=%.2f ms pictures=%u\n",
        zone,window,timing.loopP50,timing.gpuBusy,timing.frames);
    hooks.fullDump(false);
}

bool requestZoneFullDump(bool failed){
    if(!hooks.fullDump||cadenceSurvey())return false;
    if(!tour.fullDumps){
        if(tour.mode!=modeEverything||tour.lastSlowRoom==tour.index+1)return false;
        TelemetryStats timing{};
        frameTelemetryStats(std::uint16_t(tour.index+1),-1,timing);
        if(!failed&&timing.loopP95<=50.0f)return false;
        // One automatic RAM/VRAM snapshot per sixteenth of the itinerary.
        // Save the budget before requesting the dump so a reset cannot refill it.
        const unsigned bucket=1u<<(16u*tour.index/entryCount);
        if(tour.forensicBuckets&bucket)return false;
        tour.forensicBuckets|=bucket;
        if(storyZone(tour.index))writeState();
    }
    // With the room result already written, a stop in the dump resumes at
    // its successor and leaves the result and dump evidence intact.
    if(tour.mode==modeEverything&&!storyZone(tour.index))writeState(afterRoomResult);
    hooks.fullDump(false);
    tour.state=tourDump;tour.waitFrames=0;
    return true;
}

void captureTourEvidence(TourVisualReason reason){
    if(cadenceSurvey())return;
    if(tour.mode==modeEverything){
        if(hooks.tourVisualCapture)hooks.tourVisualCapture(reason);
    }else if(hooks.benchmarkCapture){
        hooks.benchmarkCapture();
    }
}

void captureScheduledTourPicture(const DevGameStatus& status){
    if(tour.mode!=modeEverything||!hooks.tourVisualCapture||cadenceSurvey())return;
    const auto reason=tour.visualSchedule.sample(status.submitTick,status.draws&&!status.submittedTransition);
    if(reason!=TourVisualReason::none)hooks.tourVisualCapture(reason);
}

bool finishStoryStep(const DevGameStatus& status,const char* failure=nullptr){
    const auto& step=story::steps[tour.index];
    captureTourEvidence(TourVisualReason::exit);
    const auto rejected=(tour.storyRun.facts&story::origin)?status.rejected-tour.rejected0:0;
    const char* result=failure?failure:story::outcome(step,tour.storyRun.facts,status.life,rejected);
    setStoryPhase(story::evidence);
    appendStoryResult(tour.index,result,status);
    summaryFailure(tour.index,result);
    ++tour.finished;
    if(std::strcmp(result,"pass"))++tour.failures;

    std::snprintf(tour.zoneDir,sizeof(tour.zoneDir),"%s/%03u-%s",tour.dir,tour.index+1,step.id);
    if(directory(tour.zoneDir)){
        writeZoneMeasurements(tour.zoneDir);
        const auto start = svcGetSystemTick();
        char path[160];std::snprintf(path,sizeof(path),"%s/frames.csv",tour.zoneDir);
        const auto zone = std::uint16_t(tour.index + 1);
        const char* csvStatus = "failed";
        if (queueZoneFrameCsv(path,zone)) {
            if (kickNativeSdWriterAsync()) csvStatus = "queued";
            else if (writePendingZoneFrameCsv()) csvStatus = "written";
        } else if (auto* file=std::fopen(path,"wb")) {
            const bool written = writeFrameTelemetryZone(file,zone);
            if (std::fclose(file)==0 && written) csvStatus = "written";
        }
        OSReport("Native story frame CSV zone=%u status=%s render-thread=%.3f ms\n",tour.index+1,
            csvStatus,(svcGetSystemTick()-start)*1000.0/SYSCLOCK_ARM11);
    }
    if(!requestZoneFullDump(std::strcmp(result,"pass")!=0))nextZone();
    return true;
}

bool stepStory(const DevGameStatus& status){
    const auto& step=story::steps[tour.index];
    auto& run=tour.storyRun;
    const story::Place place{status.stage,status.room,status.point,status.layer};
    const bool ready=status.playScene&&status.playerReady&&!status.stageChanging&&!status.transitionHeld;
    const bool playerWarp=step.script==story::Script::warp;

    if(tour.state==tourWarp){
        if(tour.bootWarp||(hooks.warp&&hooks.warp(step.start.stage,step.start.room,step.start.point,step.start.layer,step.wolf,true))){
            tour.bootWarp=false;tour.state=tourLoad;tour.waitFrames=tour.phaseFrame=tour.stableFrames=0;
            tour.sceneChanges0=status.sceneChanges;
            setStoryPhase(story::loading);
        }else{
            ++tour.waitFrames; // the virtual pad presses A by these, to pass the logos
            if(warpWaitedTooLong())restartAfterStuckZone("warp-refused");
        }
        return false;
    }
    if(tour.state==tourDump){
        if(++tour.waitFrames>=3&&!(hooks.fullDumpBusy&&hooks.fullDumpBusy()))nextZone();
        return false;
    }
    if(tour.state==tourLoad){
        ++tour.waitFrames;
        if(ready&&story::matches(step.start,place)&&status.wolf==step.wolf){
            run.facts=story::origin;
            run.startScene=status.playSceneId;
            std::snprintf(run.originStage,sizeof(run.originStage),"%.8s",status.stage);
            run.originRoom=status.room;run.originPoint=status.point;run.originLayer=status.layer;
            run.originWolf=status.wolf;
            run.startX=status.position[0];run.startZ=status.position[2];
            tour.rejected0=status.rejected;
            run.portalInitiallyOpen=status.portalOpen;
            tour.state=tourRun;
            setStoryPhase(story::play);
            tour.visualSchedule.enter();
            captureScheduledTourPicture(status);
        }else if(ready&&++tour.stableFrames>=45){
            return finishStoryStep(status,"checkpoint-mismatch");
        }else if(seconds(svcGetSystemTick()-tour.zoneTick)>=150){
            restartAfterStuckZone("load-timeout");
        }else if(!ready)tour.stableFrames=0;
        return false;
    }

    captureScheduledTourPicture(status);
    if(ready && !validPlayerPosition(status))return finishStoryStep(status,"invalid-player-position");
    tour.phaseFrame+=status.ticks;
    if (status.chapterScene && status.chapterScene == run.startScene) {
        run.chapterEvidence = status.chapterEvidence;
        if (run.chapterEvidence.witnessed(step.chapter.goal)) run.facts |= story::chapterAction;
    }
    if(status.sceneChanges!=tour.sceneChanges0){
        tour.sceneChanges0=status.sceneChanges;
        run.change=status.storyChange;
        if(run.phase==story::arrival || !story::matchesExit(step,run.change) ||
            (playerWarp && !run.warpProof.witnessed()))
            return finishStoryStep(status,"unexpected-transition");
        run.facts|=story::requested;
        setStoryPhase(story::arrival);
        tour.waitFrames=0;
    }
    if(status.life==0)return finishStoryStep(status);
    if(ready&&status.draws>0&&((step.chapter.goal==story::ChapterGoal::legacy&&!playerWarp)||
        (run.phase==story::play&&run.startScene==status.playSceneId&&(!playerWarp||!status.menuOpen)))){
        if(++run.rendered>=3)run.facts|=story::rendered;
    }
    if(run.phase==story::arrival){
        if(ready&&story::matchesArrival(step,place,run.startScene,status.playSceneId)){
            if(status.draws)++run.destinationFrames;
            if(run.destinationFrames>=3&&(!playerWarp||(!status.eventRunning&&status.portalOpen))){
                run.facts|=story::arrived;
                return finishStoryStep(status);
            }
        }else run.destinationFrames=0;
        if(++tour.waitFrames>=480)return finishStoryStep(status,"arrival-timeout");
        return false;
    }
    if(!ready)return tour.phaseFrame>=step.ticks?finishStoryStep(status,"play-timeout"):false;
    const bool inIntroEndRoom = story::inIntroEndRoom(step,place) &&
        run.startScene == status.playSceneId && run.chapterEvidence.demoTicks >= 7;
    if(!story::sameArea(step.start,place) && !inIntroEndRoom)return finishStoryStep(status,"unexpected-room");
    const float distance=std::hypot(status.position[0]-run.startX,status.position[2]-run.startZ);
    if(!status.eventRunning){
        run.playableTicks+=status.ticks;
        if(std::isfinite(distance))run.furthest=std::max(run.furthest,distance);
        if(step.via && std::hypot(status.position[0]-step.via->x,status.position[2]-step.via->z)<42.0f)
            run.passedWaypoint=true;
    }
    if(run.furthest>=80.0f)run.facts|=story::moved;
    if(status.cutsceneCamera&&(step.script!=story::Script::portal||status.draws)){
        if(!run.cutsceneSeen){run.cutsceneSeen=true;run.cutsceneFirst=status.cutsceneFrame;}
        run.cutsceneLast=status.cutsceneFrame;
        if(run.cutsceneLast>run.cutsceneFirst+6 && !(run.facts&story::cutscene)){
            run.facts|=story::cutscene;
            if(status.draws&&(step.script==story::Script::cutscene||step.script==story::Script::portal))
                captureTourEvidence(TourVisualReason::evidence);
        }
    }
    if(tour.limit==1 && step.script==story::Script::portal && !status.eventRunning){
        // Observe the real encounter when a single-case replay misses its switch.
        const unsigned sample=(status.enemyCount<<10) | (status.portalLockCount<<2) |
                              (unsigned(status.portalChargeActive)<<1) | unsigned(status.portalOpen);
        if(sample!=run.lastPortalSample){
            OSReport("Native portal picture=%llu tick=%u live=%u tagged=%u charging=%u open=%u "
                     "link=%.0f,%.0f nearest=%.0f,%.0f distance=%.0f\n",
                     static_cast<unsigned long long>(status.frame),tour.phaseFrame,status.enemyCount,
                     status.portalLockCount,unsigned(status.portalChargeActive),unsigned(status.portalOpen),
                     status.position[0],status.position[2],status.enemyX,status.enemyZ,status.enemyDistance);
            run.lastPortalSample=sample;
        }
    }
    if(status.lanternLit){++run.lanternPictures;run.facts|=story::equipment;}
    if(status.attacked){++run.attackPictures;run.facts|=story::attacked;}
    if(status.midnaVisible){++run.midnaPictures;run.facts|=story::midna;}
    run.enemyPeak=std::max(run.enemyPeak,status.enemyCount);
    if(run.enemyPeak>=2)run.facts|=story::enemies;
    run.damageSamples+=status.damagedEnemies;
    if(run.damageSamples)run.facts|=story::damage;
    if(status.portalOpen&&!run.portalInitiallyOpen){run.portalActivated=true;run.facts|=story::portal;}
    if(playerWarp){
        if(status.playSceneId==run.startScene){
            auto sample=status.portalWarp;
            sample.departing &= status.draws!=0;
            run.warpProof.record(sample);
            if(run.warpProof.witnessed()&&!(run.facts&story::playerWarp)){
                run.facts|=story::playerWarp;
                captureTourEvidence(TourVisualReason::evidence);
            }
        }
        return tour.phaseFrame>=step.ticks?finishStoryStep(status):false;
    }
    if(step.script==story::Script::portal&&!status.eventRunning&&
        (run.facts&story::requirements(step))==story::requirements(step))
        return finishStoryStep(status);
    const bool timedDemo = step.chapter.goal==story::ChapterGoal::event ||
                           step.chapter.goal==story::ChapterGoal::bossIntro;
    if(timedDemo && !run.chapterEvidence.demoEnded){
        // The normal tick budget bounds the search for the authored event.
        // Once it has started, render until it ends (or its authored portal).
        if(run.chapterEvidence.demoTicks && tour.phaseFrame < std::max(step.ticks,7200u))return false;
        if(tour.phaseFrame >= step.ticks)return finishStoryStep(status,"cutscene-incomplete");
    }
    if(step.chapter.introEndRoom >= 0){
        if(inIntroEndRoom && run.chapterEvidence.demoEnded && !status.eventRunning && status.draws)
            ++run.destinationFrames;
        else run.destinationFrames=0;
        if(run.destinationFrames < 3){
            if(tour.phaseFrame >= std::max(step.ticks,7200u))return finishStoryStep(status,"arrival-timeout");
            return false;
        }
    }
    if (story::chapterCanFinishOnEvidence(step,run.facts,run.playableTicks))
        return finishStoryStep(status);
    // Count original interactive ticks for controls. An arrival conversation
    // can own Link for longer than the entire planned walk or item sequence.
    const bool interactive=step.script!=story::Script::cutscene && !timedDemo && step.chapter.goal!=story::ChapterGoal::duel;
    if(interactive && run.playableTicks<step.ticks){
        if(tour.phaseFrame<step.ticks+1800)return false;
        if(step.chapter.goal==story::ChapterGoal::ability)return finishStoryStep(status,"play-timeout");
    }
    return tour.phaseFrame>=step.ticks?finishStoryStep(status):false;
}

// ---- measurements of a zone ----
// Each zone of the test is measured several times while it plays
// (measured_dump.hpp): where each process and each owner's draws spend the
// picture, at different moments of the same zone. The first measurement of a
// zone carries the named sections; the others compare: an ordinary
// measurement, one with improvements of perf_features.hpp off, an ordinary
// one, starting right after each other, the mean of the two neighbours
// cancelling a steady change. One comparison turns every improvement off (the
// reference: what they are worth together in this zone), the other a single
// one, the next in every zone the test enters (what each is worth by itself,
// over the zones it was left out in).
// A room takes them with Link standing: its still phase goes on after its own
// pictures for ordinary, reference, ordinary, and then without one and
// ordinary again for each improvement of roomKnockouts (an ordinary one is
// the neighbour of the two around it). In Alpha 21 they were taken
// while the test walked, fought and opened the item wheel, and on the console
// the measurement without one improvement differed from its neighbours by the
// phase it fell in (124 draws in one zone), not by the improvement.
// A story step is one stretch of scripted play and cannot stand still: its two
// groups of three stay where they fall, to be read over many steps.
// Only the phases that count in a zone's figures are measured (not onecore,
// plain, profile or menu). The measurements wait in
// RAM (an SD write inside the zone would land in its statistics) and are
// written to the zone's measure.txt where the zone writes its own results:
// a room zone has its folder from its arrival, a story step only once it
// ends, so the folder is the one the zone names there, never a remembered one.
// From Alpha 24 a room leaves out, one after the other and each between two
// ordinary measurements, the improvements whose worth only a console's PICA
// can tell and that the work on every zone is planned from: the texture
// levels, the levels of detail, the fade of small things and the finer cull
// (it took one improvement per room in turn before: a table per improvement
// needed hundreds of rooms, and a room never said what its own textures cost).
// Alpha 26 has twelve such improvements and a room's hold has room for four:
// rooms take the three groups in turn (zone number modulo three), so a table
// per improvement comes from a third of the rooms of a run (about 100 of the
// 318 of a whole test). `cull` left the list with its default: it is off
// since the Alpha 24 console run measured it at +0.5 ms a picture. The third
// group is Alpha 26's game-thread work, whose console worth is only estimated.
constexpr const char* roomKnockouts[3][4]{{"mips","lod","fade","shademips"},{"mipsharp","foliage","directcopy","crowd"},
    {"calls","records","join","matcolor"}};
constexpr unsigned measureFirstPictures=20,measureEveryPictures=40,measurePairPictures=2,measureMostPerZone=7,
    // 1 with the sections, ordinary, reference, ordinary, then a knock-out and an ordinary one for each.
    measureMostPerRoom=4+2*unsigned(sizeof(roomKnockouts[0])/sizeof(roomKnockouts[0][0])),
    // The hold, in pictures past the still phase's own: the wait below (90 pictures at 30 FPS), then 12
    // measurements of 15 pictures and the 2 between them, with room to spare. All of a room's
    // measurements wait in measured::pending, which must hold them (it held 7 to 9 of the 12 in the
    // first emulator run and dropped the rest: the knock-outs taken last).
    measureHoldMost=400,
    // Longest wait for an arrival event before a room's phases start, in
    // pictures: a message window is answered every 18 pictures, so a long talk
    // gets about fifty answers; a scene with no window gets the shorter wait.
    arrivalDialogueMost=900,arrivalEventMost=450,
    // Logic ticks of standing before the first of them: what the items phase leaves on the screen is gone
    // within two or three seconds (the 2D pass drew 170 draws more until then, emulator, Goron Mines). No
    // view is ever exactly still (enemies walk up to Link, effects come and go): measure_report.py leaves
    // out a comparison whose two ordinary neighbours did not see the same picture.
    measureSteadyTicks=90;
struct ZoneMeasure {unsigned zone{},taken{},waited{},zones{},stillTicks{};} zoneMeasure; // zone: tour.index+1 of the measurements taken
// The n-th improvement a room leaves out, as a mask: only the ones that apply
// here. 0 past the last.
features::Mask roomKnockout(unsigned n){
    const auto applied=features::appliedMask();
    for(const char* name:roomKnockouts[tour.index%3u])if(const auto mask=features::maskOf(name);mask&applied){if(!n--)return mask;}
    return 0;
}
// The zone writes its results into `dir`: its measurements with them. One
// still running is dropped: kept later, it would be read as the next zone's.
bool writeZoneMeasurements(const char* dir){
    measured::abandon();
    char path[176];std::snprintf(path,sizeof(path),"%s/measure.txt",dir);
    return measured::flush(path);
}
// What a zone left that never wrote its results (the test stopped by hand in
// it, a zone that did not load): kept apart, its labels say where it was.
bool writeUnfinishedMeasurements(){
    measured::abandon();
    zoneMeasure.zone=0; // a test started again counts its first zone from the start
    char path[112];std::snprintf(path,sizeof(path),"%s/measure-unfinished.txt",tour.dir);
    return measured::flush(path);
}
// Pictures left of the phases that count, for a room zone (a story step is
// one stretch of play: no limit).
unsigned measurablePicturesLeft(){
    if(storyZone(tour.index))return ~0u;
    if(tour.phase>stillPhase)return 0;
    unsigned left=phaseFrames(tour.phase)-std::min(phaseFrames(tour.phase),tour.phaseFrame);
    for(unsigned phase=tour.phase+1;phase<=stillPhase;++phase)left+=phaseFrames(phase);
    return left;
}
// The still phase of a room has shown its own pictures and Link stands;
// steady: long enough for the phases before it to have left the screen.
bool roomHold(){return !storyZone(tour.index)&&tour.state==tourRun&&tour.phase==stillPhase&&tour.phaseFrame>=phaseFrames(stillPhase);}
bool roomSteady(){return roomHold()&&zoneMeasure.stillTicks>=measureSteadyTicks;}
// The room's comparison is still to be measured: the still phase goes on. Not
// for ever: a zone whose measurements cannot start (Link died, the game left
// the zone, a menu is open) moves on.
bool roomMeasuresPending(){
    if(cadenceSurvey())return false;
    return roomHold()&&zoneMeasure.zone==tour.index+1&&!tour.died&&!tour.moved&&
        (measured::active()||zoneMeasure.taken<measureMostPerRoom)&&tour.phaseFrame<phaseFrames(stillPhase)+measureHoldMost;
}
// Rooms where the console's PICA stopped in a one-draw picture (measured_dump.hpp,
// oneDrawPictures). Add a room here only with its stop record.
bool oneDrawStopRoom(const char* stage,int room){return !std::strncmp(stage,"F_SP117",8)&&room==3;}
bool oneDrawEverywhere(){
    static int wanted=-1;
    if(wanted<0){struct stat info;wanted=stat("sdmc:/3ds/DuskLight/one-draw-everywhere.txt",&info)==0;}
    return wanted!=0;
}
// Once per completed frame while a test runs. Returns true after SD work.
bool measureZone(const DevGameStatus& status){
    if(zoneMeasure.zone!=tour.index+1){
        // The test is in another zone. The last one wrote its measurements with
        // its results; anything still waiting is of a zone that never did.
        const bool wrote=writeUnfinishedMeasurements();
        zoneMeasure.zone=tour.index+1;zoneMeasure.taken=zoneMeasure.waited=0;++zoneMeasure.zones;
        return wrote;
    }
    zoneMeasure.stillTicks=tour.state==tourRun&&tour.phase==stillPhase?zoneMeasure.stillTicks+status.ticks:0;
    const bool playing=tour.state==tourRun&&status.playScene&&status.playerReady&&!status.stageChanging&&!status.transitionHeld&&!tour.died;
    const bool story=storyZone(tour.index);
    if(!playing||measured::active()||zoneMeasure.taken>=(story?measureMostPerZone:measureMostPerRoom))return false;
    if(programRunning())return false; // the program's views and A/B blocks own the hold
    bool reference;features::Mask one=0;unsigned wait,needed;
    if(cadenceSurvey()){
        if(zoneMeasure.taken || (story ? tour.storyRun.rendered<60 : tour.phase!=roomOwnerPhase()))return false;
        reference=false;wait=2;needed=0;
    }else if(story){
        // Measurements 1 (with the sections), then 2 3 4: ordinary, reference, ordinary,
        // and 5 6 7: ordinary, without one improvement, ordinary.
        const unsigned place=zoneMeasure.taken%3;
        const bool changed=place==2,afterChanged=place==0&&zoneMeasure.taken;
        wait=!zoneMeasure.taken?measureFirstPictures:changed||afterChanged?measurePairPictures:measureEveryPictures;
        // Nothing chosen to leave out: the second group repeats the reference.
        one=changed&&zoneMeasure.taken>3?features::chosenOne(zoneMeasure.zones):0;
        reference=changed&&!one;
        needed=0;
    }else if(!zoneMeasure.taken){
        // 1 (with the sections) while the test plays, or first in the hold when the phases were too short for it.
        if(roomHold()&&!roomSteady())return false;
        wait=roomHold()?measurePairPictures:measureFirstPictures;reference=false;
        needed=roomHold()?0:measured::picturesOf({8,6,2});
    }else{
        // In the hold: 2 3 4 ordinary, reference, ordinary; then without one
        // improvement and ordinary again for each of roomKnockouts (every
        // knock-out has an ordinary neighbour on both sides).
        if(!roomSteady())return false;
        wait=measurePairPictures;reference=zoneMeasure.taken==2;needed=0;
        if(zoneMeasure.taken>=4&&!(zoneMeasure.taken&1u)&&!(one=roomKnockout((zoneMeasure.taken-4)/2))){
            zoneMeasure.taken=measureMostPerRoom; // nothing more to leave out here
            return false;
        }
    }
    if(++zoneMeasure.waited<wait)return false;
    const measured::Plan plan{8,zoneMeasure.taken?0u:6u,2,reference,one};
    if(needed&&measurablePicturesLeft()<needed)return false;
    const auto context=devConsoleZoneCaptureContext();
    char label[160];
    std::snprintf(label,sizeof(label),"zone=%u measurement=%u stage=%.8s room=%d phase=%s picture=%u story=%s",context.loadout.zone,
        zoneMeasure.taken+1,status.stage,status.room,context.phase?context.phase:"-",context.phasePicture,
        context.story.step?context.story.step:"-");
    if(measured::request(plan,label)){++zoneMeasure.taken;zoneMeasure.waited=0;}
    return false;
}

// ---- the room case's start in logic ticks (route=ticks, P64) ----
// Arrival is tested after every logic tick of the load, the settle counts
// ticks, and the route begins with the tick after the one the settle ends on,
// inside a picture too. So the case's first route tick is the same number of
// logic ticks after arrival however ticks group into pictures; a load that
// ends later in wall time moves arrival, not that count. Before (to L32)
// arrival was tested once a picture, held for 20 pictures (20 to 80 ticks),
// and the settle's end tested at the picture's end, 0 to 3 ticks late.
// tour.waitFrames counts the load's and the settle's ticks as tour.phaseFrame
// counts the route's: at a picture's start the ticks the state has run, so
// the picture's tick at offset o is the state's tick waitFrames+o. A state
// entered inside a picture starts at minus the offset of its first tick
// (unsigned wrap); the picture's end adds the picture's ticks.
// A tick's boundary reads the tick sample inside a picture (devConsolePadTick,
// before the next tick's input) and the picture's status at its end (stepTour,
// after the curtain's release). One tick a picture (real-speed-off.txt) has
// picture ends only: the start of before, tick for tick. route=pictures counts
// pictures, one boundary a picture (Alpha 31).
struct CaseView {const char* stage;int room;bool playScene,playerReady,stageChanging,transitionHeld,eventRunning,dialogue;};
CaseView caseView(const DevGameStatus& s){return {s.stage,s.room,s.playScene,s.playerReady,s.stageChanging,s.transitionHeld,s.eventRunning,s.dialogueActive};}
CaseView caseView(const TourTick& t){return {t.stage,t.room,t.playScene,t.playerReady,t.nextStage,t.transitionHeld,t.eventRunning,t.dialogue};}
// A tick of the load or the settle ran; its boundary is still to come.
bool caseTickPending;
bool caseClockActive(){return harness.ticks&&(tour.state==tourLoad||tour.state==tourSettle)&&!storyZone(tour.index);}
// Arrived: the zone's stage runs with its player, no scene change, no curtain,
// in the zone's room (some start points hand Link to another stage: after a
// while a running scene elsewhere counts, reported "moved"); held for 20
// ticks (pictures with route=pictures), not before the load's 20th.
bool loadArrived(const CaseView& v,unsigned count){
    const auto& e=current();const auto& z=zoneStages[e.stage];const auto& r=zoneRooms[e.room];
    const bool there=!std::strncmp(v.stage,z.stage,8);
    const bool arrived=v.playScene&&v.playerReady&&!v.stageChanging&&!v.transitionHeld&&
        (there?v.room==int(r.room)||count>300:count>450);
    tour.stableFrames=arrived&&count>=20?tour.stableFrames+1:0;
    return tour.stableFrames>=20;
}
// route=ticks: the settle and the arrival event's bound in logic ticks, the
// same game time at any speed.
unsigned settleLength(){return std::max(15u,45u*unsigned(tour.scale)/100u)*(harness.ticks?harness.tickScale:100u)/100u;}
// An event that starts on arrival (someone talks, a short scene) is let
// finish first; the virtual pad answers its message windows. Bounded: a
// room whose event never ends is measured as it is and says so.
bool settleDone(const CaseView& v,unsigned count){
    const unsigned settle=settleLength();
    return count>=settle&&!(v.eventRunning&&count<settle+(v.dialogue?arrivalDialogueMost:arrivalEventMost));
}
// `next`: the offset in its picture of the state's first tick (0: a picture's start).
void enterSettle(unsigned next){
    tour.loadTicks=svcGetSystemTick()-tour.zoneTick;tour.state=tourSettle;tour.waitFrames=0u-next;settleClock={};
}
// The route begins with the tick at offset `next` of its picture: game time
// from zero, the case's state, its spawn headings and random generators
// (beginCaseRun), between two logic ticks. Its folder and telemetry follow at
// the picture's end (beginCaseFiles), where stepTour counts the picture's
// route ticks.
void startRoute(unsigned next){
    tour.phase=0;tour.phaseFrame=0u-next;tour.routeStart=next;
    tour.moved=tour.died=tour.invalidPosition=false;tour.diedPhase=0;tour.menuPictures=0;tour.blockedDoorInputs=0;
    tour.logMark=nativeLogPosition();
    if(hooks.refillLife)hooks.refillLife();
    tour.state=tourRun;
    beginCaseRun();
    tour.routeLogicTick=caseRun.tick.logicTick+1;
}
// The boundary after a tick of the load or the settle: `next` is the offset of
// the tick after it in the picture (0: the picture ended and waitFrames has
// its ticks). Returns true when the state moved on.
bool caseClockTick(const CaseView& v,unsigned next){
    const unsigned count=tour.waitFrames+next;
    if(tour.state==tourLoad){
        const bool arrived=loadArrived(v,count);
        if(tour.stableFrames==1)tour.arrivalLogicTick=caseRun.tick.logicTick;
        if(!arrived)return false;
        enterSettle(next);
        return true;
    }
    if(tour.state!=tourSettle||!settleDone(v,count))return false;
    startRoute(next);
    return true;
}
// At the end of the picture a room case's route began in: its folder, the
// counters it is measured from, its telemetry and idle counters.
void beginCaseFiles(const DevGameStatus& status){
    tour.arrivalEventPictures=settleClock.pictures-settleClock.reachedAt-1;tour.eventPictures=0;
    roomDirectory(tour.zoneDir,sizeof(tour.zoneDir));
    directory(tour.zoneDir);
    tour.rejected0=status.rejected;tour.degraded0=status.degraded;
    setFrameTelemetryTag(std::uint16_t(tour.index+1),0);flagNextFrameTelemetry(telemetryDiagnosticFrame);
    dirty=true;
    coreIdleBegin();
    tour.visualSchedule.enter();
}

bool stepTourPicture(const DevGameStatus& status);
// One step per completed frame. Returns true after SD work.
bool stepTour(const DevGameStatus& status){
    if constexpr(!harnessBuilt)return stepTourPicture(status);
    caseTickPending=false; // the picture's last tick: its boundary is this status
    if(tour.state!=tourRun||!tour.routeStart)return stepTourPicture(status);
    // The route began inside this picture (P64): the case's files now, and
    // the picture's route ticks counted as a run picture of that many ticks.
    DevGameStatus run=status;run.ticks=status.ticks-tour.routeStart;
    tour.phaseFrame=tour.routeStart=0;
    ++settleClock.pictures; // the settle's last picture, as when it ends at a picture's end
    beginCaseFiles(status);
    stepTourPicture(run);
    return true;
}
// The step of one picture.
bool stepTourPicture(const DevGameStatus& status){
    if(tour.state==tourIdle)return false;
    const bool measuredWrote=measureZone(status);
    if(storyZone(tour.index))return stepStory(status)||measuredWrote;
    setPlain((tour.state==tourRun&&tour.phase==plainPhase)||effectsFlipped());
    setSecondCore(tour.state!=tourRun?SecondCoreTest::play:tour.phase==oneCorePhase?SecondCoreTest::off:
                  tour.phase==stillPhase?SecondCoreTest::measured:SecondCoreTest::play);
    const auto& e=current();const auto& z=zoneStages[e.stage];const auto& r=zoneRooms[e.room];
    switch(tour.state){
    case tourWarp:
        if(tour.bootWarp||(hooks.warp&&hooks.warp(z.stage,r.room,roomSurveyPoint(e),roomSurveyLayer(e),e.form,true))){
            tour.bootWarp=false;tour.state=tourLoad;tour.waitFrames=tour.stableFrames=0;
            // From here a request by the game itself is the zone's: a start
            // point can hand Link to another stage during the load (zone 92).
            tour.sceneChanges0=status.sceneChanges;tour.leftBy[0]=0;
        }else{
            ++tour.waitFrames;
            if(warpWaitedTooLong())restartAfterStuckZone("warp-refused");
        }
        return false;
    case tourLoad:
        noteSceneChange(status);
        // The picture's last tick (its others had their boundary inside the
        // picture, P64); with route=pictures the picture.
        tour.waitFrames+=harness.ticks?status.ticks:1u;
        if(!caseClockTick(caseView(status),0)&&seconds(svcGetSystemTick()-tour.zoneTick)>=150)restartAfterStuckZone("load-timeout");
        return false;
    case tourSettle:
        ++settleClock.pictures;tour.waitFrames+=harness.ticks?status.ticks:1u;
        if(tour.waitFrames<settleLength())settleClock.reachedAt=settleClock.pictures;
        if(!caseClockTick(caseView(status),0))return false;
        beginCaseFiles(status);
        captureScheduledTourPicture(status);
        return true;
    case tourRun:{
        // The phase's clock: logic ticks with route=ticks (the profile phase
        // counts pictures, its measurement's window), else pictures. A mark
        // of the phase fires in the picture whose ticks reach it. The ticks an
        // event held (and an action slot's rewind) did not move it (L31b).
        const unsigned from=tour.phaseFrame,to=from+(harness.ticks&&tour.phase!=profilePhase?status.ticks-caseRun.pictureHeld:1u);
        caseRun.stalled+=caseRun.pictureHeld;caseRun.pictureHeld=0;
        // Asked with the values the pad saw (routePhase): before this picture is counted.
        const bool targetHold=tour.phase==targetPhase&&targetHeld(caseRun.coverage.targetPictures+1,from);
        const auto at=[&](unsigned mark){return mark>=from&&mark<to;};
        const bool singleIdle = tour.limit==1 && tour.phase==0;
        if(tour.limit==1 && at(1) && (singleIdle || tour.phase==targetPhase)){
            if(hooks.logRoomPose)hooks.logRoomPose(phases[tour.phase].name,status);
            if(singleIdle && tour.idleDump && hooks.fullDump)hooks.fullDump(false);
        }
        captureScheduledTourPicture(status);
        bool wrote=false;
        if(status.eventRunning)++tour.eventPictures;
        if(status.playerReady && !validPlayerPosition(status))tour.invalidPosition=true;
        // The game itself may leave the zone (story events on the empty save).
        // Loading frames are not zone performance: flag them and record the move.
        if(std::strncmp(status.stage,z.stage,8) ||
           (tour.mode==modeEverything && status.playScene && status.playerReady && !status.stageChanging &&
            !status.transitionHeld && status.room>=0 && status.room!=r.room))tour.moved=true;
        noteSceneChange(status);
        if(!status.playScene||status.stageChanging)flagNextFrameTelemetry(telemetryDiagnosticFrame);
        // Death: the rest of the zone measures the Game Over sequence, not the
        // zone (Alpha 6: 12 of 93 zones). Its frames leave the statistics.
        if(!tour.died&&status.playerReady&&status.life==0){
            tour.died=true;tour.diedPhase=tour.phase;
            OSReport("Native test zone %u: Link died in the %s phase; status died, later frames left out of the statistics\n",
                tour.index+1,phases[tour.phase].name);
        }
        if(tour.died)flagNextFrameTelemetry(telemetryDiagnosticFrame);
        notePictureCoverage(status);
        if(tour.phase==menuPhase&&menuPhaseOn){
            if(status.menuOpen)++tour.menuPictures;
            // shot3: the menu, open (45 % of the phase; it closes from 70 %).
            if(at(phaseFrames(menuPhase)*45/100)){
                if(tour.mode==modeEverything)captureTourEvidence(TourVisualReason::evidence);
                else{
                    char path[160];std::snprintf(path,sizeof(path),"%s/shot3.bmp",tour.zoneDir);
                    writeBmp(path,GFX_TOP,400);wrote=true;flagNextFrameTelemetry(telemetryDiagnosticFrame);
                }
            }
        }
        if(tour.mode==modeEverything && !cadenceSurvey() && (tour.phase==1||tour.phase==stillPhase) &&
           at(phaseFrames(tour.phase)/2) && !tour.moved && !tour.died &&
           status.playScene && !status.stageChanging && status.room==int(r.room)){
            // The completed GSP ring retains timings after the game recycles
            // command buffers. Save the words as well for these two views.
            requestGpuListCapture(tour.zoneDir,phases[tour.phase].name,z.stage,r.room);
        }
        if(tour.phase==stillPhase && at(phaseFrames(stillPhase)*3/4))
            captureSlowRoom(status);
        // Development (SD switch gpu-trace.txt): the draws of one picture of
        // the still phase, line by line (gpu_canary.hpp). The game frame is the
        // same in every run of a zone, so two runs can be compared draw by draw.
        // The switch holds `e` for one of the zone's last pictures instead
        // (three before the one shot2.bmp shows).
        {
            static int wanted=-1;
            if(wanted<0){
                char text[4]{};auto* file=std::fopen("sdmc:/3ds/DuskLight/gpu-trace.txt","rb");
                if(file){(void)std::fread(text,1,sizeof(text)-1,file);std::fclose(file);}
                wanted=!file?0:text[0]=='e'?2:1;
            }
            if((wanted==1&&tour.phase==6&&at(phaseFrames(6)/2))||
               (wanted==2&&tour.phase==phaseCount-1&&at(phaseFrames(phaseCount-1)-5)))gpuCanaryTraceNextPicture();
        }
        if(to>=phaseFrames(tour.phase)&&tour.phase+1==phaseCount)
            captureTourEvidence(TourVisualReason::exit);
        // The full dump times several pictures before snapshotting the last GPU lists.
        // Keep the idle input and camera through that burst on a directed run.
        const bool capturingIdle=singleIdle && tour.idleDump && hooks.fullDumpBusy && hooks.fullDumpBusy();
        // A phase held past its length (the idle dump, the still phase's
        // measurements and program) gives no carry: the pad stood or ran the
        // program meanwhile. Otherwise the ticks past the end already ran the
        // next phase's input (devConsoleVirtualPad) and stay counted in it.
        const bool wasHeld=caseRun.held;
        tour.phaseFrame=to;
        bool ended=tour.phaseFrame>=phaseFrames(tour.phase)&&!capturingIdle&&!roomMeasuresPending();
        if(ended&&tour.phase==stillPhase&&stillProgram(status))ended=false;
        if(ended&&targetHold)ended=false;
        caseRun.held=tour.phaseFrame>=phaseFrames(tour.phase)&&!ended;
        if(ended){
            if(tour.phase==1){ // shot1: the view after the camera sweep
                if(tour.mode==modeEverything)captureTourEvidence(TourVisualReason::evidence);
                else{
                    char path[160];std::snprintf(path,sizeof(path),"%s/shot1.bmp",tour.zoneDir);
                    writeBmp(path,GFX_TOP,400);wrote=true;flagNextFrameTelemetry(telemetryDiagnosticFrame);
                }
            }
            const unsigned length=phaseFrames(tour.phase);
            tour.phaseFrame=harness.ticks&&tour.phase<stillPhase&&!wasHeld?tour.phaseFrame-length:0;
            coreIdleMark(tour.phase+1);
            if(++tour.phase==phaseCount){
                setFrameTelemetryTag(0,0);
                const bool passed=finishZone(status);
                if(requestZoneFullDump(!passed))return true;
                nextZone();return true;
            }
            tour.phaseFrame=std::min(tour.phaseFrame,phaseFrames(tour.phase)-1); // a phase is never skipped whole
            // Every phase starts with the zone's starting life (never after a death).
            if(!tour.died&&hooks.refillLife)hooks.refillLife();
            setFrameTelemetryTag(std::uint16_t(tour.index+1),std::uint8_t(tour.phase));dirty=true;
        }
        if(tour.phase==profilePhase)flagNextFrameTelemetry(telemetryDiagnosticFrame);
        return wrote;}
    case tourDump:
        if(++tour.waitFrames>=3&&!(hooks.fullDumpBusy&&hooks.fullDumpBusy())){dirty=true;nextZone();}
        return false;
    }
    return false;
}

// ---- drawing ----
struct Button {int row,col,height,width;};
constexpr Button tabs[4]={{2,1,3,10},{2,11,3,10},{2,21,3,10},{2,31,3,9}};
// TEST page modes, start/stop, then the dump buttons.
constexpr Button testButtons[]={{5,1,2,39},{7,1,2,39},{9,1,2,39},{11,1,2,39},{13,1,2,39},{15,1,2,39},{17,1,2,39},{19,1,2,19}};
constexpr Button dumpButton{19,21,2,19};
constexpr int modeOrder[]{modeEverything,modeStory,modeRandom,modeMain,modeStages,modeRooms};
// STATS page: A/B switch of the rigid shader route for the next start (SD file
// rigid-single-on.txt, see game_startup). The single-texture shader stopped
// the console PICA until 2026-11-14; if its repair does not hold, the GPU
// guard learns it on the first stop and this button reports it. Both routes
// draw the same picture at the same speed in the emulator.
constexpr Button fastButton{25,1,3,39};
// The improvements of perf_features.hpp as chosen, or all off (the reference),
// from the next picture on: for comparing the same view with and without them.
constexpr Button improvementsButton{24,1,1,39}; // one row: the message line owns the last rows
constexpr char fastSwitch[]="sdmc:/3ds/DuskLight/rigid-single-on.txt";
int fastAsked=-1; // unknown until first drawn
bool fastRouteAsked(){
    if(fastAsked<0){auto* file=std::fopen(fastSwitch,"rb");fastAsked=file?1:0;if(file)std::fclose(file);}
    return fastAsked==1;
}
bool hit(const Button& b,int row,int col){return row>=b.row&&row<b.row+b.height&&col>=b.col&&col<b.col+b.width;}
void button(const Button& b,const char* label,int style){
    const char* colors=style==2?"\x1b[42m\x1b[30m":style==1?"\x1b[46m\x1b[30m":"\x1b[44m\x1b[37;1m";
    char line[41];int length=int(std::strlen(label));if(length>b.width)length=b.width;
    for(int r=0;r<b.height;++r){
        std::memset(line,' ',b.width);line[b.width]=0;
        if(r==b.height/2)std::memcpy(line+(b.width-length)/2,label,length);
        std::printf("\x1b[%d;%dH%s%s" C_RST,b.row+r,b.col,colors,line);
    }
}
const char* tourStateName(){
    if(storyZone(tour.index)&&tour.state!=tourIdle)return story::phaseNames[tour.storyRun.phase];
    switch(tour.state){case tourWarp:return "requesting";case tourLoad:return "loading";case tourSettle:return "settling";
    case tourRun:if(const char* step=programRunning()?stepName():nullptr)return step;
        return phases[tour.phase].name;
    case tourDump:return "RAM+VRAM dump";}
    return "idle";
}
void drawStats(){
    const float fps=smoothLoop>0?1000.0f/smoothLoop:0;
    std::printf("\x1b[6;1H" C_HDR " PERFORMANCE" C_RST "\x1b[K");
    std::printf("\x1b[7;1H" C_DIM "  Frame " C_VAL "%5.1f ms %s%5.1f fps" C_DIM "  CPU " C_VAL "%5.1f" C_RST "\x1b[K",smoothLoop,fps>=29?C_OK:fps>=24?C_HDR:C_BAD,fps,smoothExec);
    std::printf("\x1b[8;1H" C_DIM "  Paint " C_VAL "%5.1f" C_DIM " Update " C_VAL "%5.1f" C_DIM " GPUwait " C_VAL "%4.1f" C_RST "\x1b[K",last.paintMs,last.updateMs,last.gpuWaitMs);
    const int speed=gameSpeedPercent();
    std::printf("\x1b[9;1H" C_DIM "  Game speed %s%3d%%" C_DIM "  logic ticks/picture " C_VAL "%.2f" C_RST "\x1b[K",speed>=97?C_OK:speed>=85?C_HDR:C_BAD,speed,smoothTicks);
    std::printf("\x1b[10;1H" C_HDR " SCENE" C_RST "\x1b[K");
    std::printf("\x1b[11;1H" C_DIM "  Stage " C_VAL "%-8.8s" C_DIM " room " C_VAL "%d" C_DIM " layer " C_VAL "%d" C_RST "\x1b[K",last.stage,last.room,last.layer);
    std::printf("\x1b[12;1H" C_DIM "  Draws " C_VAL "%lu" C_DIM "  rejected " C_VAL "%llu" C_RST "\x1b[K",static_cast<unsigned long>(last.draws),static_cast<unsigned long long>(last.rejected));
    std::printf("\x1b[13;1H" C_DIM "  Simplified draws " C_VAL "%llu" C_RST "\x1b[K",static_cast<unsigned long long>(last.degraded));
    std::printf("\x1b[14;1H" C_DIM "  Pos " C_VAL "%.0f %.0f %.0f" C_RST "\x1b[K",last.position[0],last.position[1],last.position[2]);
    if(secondCoreOn)std::printf("\x1b[15;1H" C_DIM "  Second core " C_OK "on" C_RST "\x1b[K");
    else std::printf("\x1b[15;1H" C_BAD "  SECOND CORE OFF: %s" C_RST "\x1b[K",secondCoreWhy);
    // The level-of-detail file is a separate file on the SD (15 MB of index
    // lists made from the game's models, never inside the installed build).
    // Without it `lod` and `shadow` do nothing and only the log said so: the
    // owner's console ran Alpha 21 and 22 without it.
    if(model_lod::available())std::printf("\x1b[19;1H" C_DIM "  Model levels file " C_OK "on" C_RST "\x1b[K");
    else std::printf("\x1b[19;1H" C_BAD "  NO zelda.lod ON SD: lod+shadow off" C_RST "\x1b[K");
    std::printf("\x1b[16;1H" C_HDR " MEMORY" C_RST "\x1b[K");
    std::printf("\x1b[17;1H" C_DIM "  Linear free " C_VAL "%5.1f MB" C_DIM "  Game heap " C_VAL "%5.1f MB" C_RST "\x1b[K",last.linearFree/1048576.0f,last.gameHeapFree/1048576.0f);
    std::printf("\x1b[18;1H" C_DIM "  Textures " C_VAL "%5.1f MB" C_DIM "  Geometry " C_VAL "%lu KB" C_RST "\x1b[K",last.textureBytes/1048576.0f,static_cast<unsigned long>(last.geometryBytes/1024));
    std::printf("\x1b[20;1H" C_HDR " CONTROLS" C_RST "\x1b[K");
    std::printf("\x1b[21;1H" C_CYN "  START+SELECT" C_DIM " automatic test on/off" C_RST "\x1b[K");
    std::printf("\x1b[22;1H" C_CYN "  L+R+A" C_DIM " RAM + VRAM dump (one file)" C_RST "\x1b[K");
    std::printf("\x1b[23;1H" C_CYN "  ZONES" C_DIM " tab: travel to any stage" C_RST "\x1b[K");
    if(gpuCanaryRigidSingleRefused())button(fastButton,"SHADER A/B: single stops this console",1);
    else button(fastButton,fastRouteAsked()?"SHADER A/B: SINGLE at next start":"SHADER A/B: MULTI (touch = single)",fastRouteAsked()?2:0);
    button(improvementsButton,features::manualReference?"IMPROVEMENTS OFF: reference (touch=on)":"IMPROVEMENTS: as chosen (touch = off)",
        features::manualReference?2:0);
}
void drawZones(){
    std::printf("\x1b[5;1H" C_DIM " %u stages, %u rooms" C_RST "\x1b[K",stageTotal,roomTotal);
    for(int n=0;n<listRows;++n){
        const int index=listTop+n;
        if(index>=int(stageTotal)){std::printf("\x1b[%d;1H\x1b[K",listRow+n);continue;}
        const auto& z=zoneStages[index];const bool on=index==selectedStage;
        const int number=on?zoneRooms[z.firstRoom+selectedRoom].room:z.roomCount;
        std::printf("\x1b[%d;1H%s%c%-7.7s %-22.22s %c%02d " C_RST "\x1b[K",listRow+n,on?"\x1b[42m\x1b[30m":(index&1)?"\x1b[40m\x1b[37;1m":"\x1b[40m\x1b[37m",
            on?'>':' ',z.stage,z.label,on?'r':'x',number);
    }
    const auto& z=zoneStages[selectedStage];const auto& r=zoneRooms[z.firstRoom+selectedRoom];
    std::printf("\x1b[26;1H" C_DIM " Room " C_VAL "%d" C_DIM " (%d/%d) point " C_VAL "%d" C_DIM " form " C_VAL "%s" C_RST "\x1b[K",int(r.room),selectedRoom+1,int(z.roomCount),int(r.point),selectedForm?"wolf":"human");
    std::printf("\x1b[27;1H" C_CYN " A" C_DIM " go " C_CYN "<>" C_DIM " room " C_CYN "X" C_DIM " form " C_CYN "L/R" C_DIM " page " C_CYN "B" C_DIM " back" C_RST "\x1b[K");
}
void drawTest(){
    const bool running=tour.state!=tourIdle;
    char label[40];
    static const char* const names[modeTotal]={"MAIN ZONES","ALL STAGES","ALL ROOMS","RANDOM","STORY","TEST EVERYTHING"};
    for(int at=0;at<modeTotal;++at){
        const int mode=modeOrder[at];
        std::snprintf(label,sizeof(label),"%s %s (%u zones)",tour.mode==mode?(running?"RUNNING:":"SELECTED:"):"SELECT:",names[mode],modeCount(mode));
        button(testButtons[at],label,tour.mode==mode?2:0);
    }
    button(testButtons[modeTotal],running?"STOP TEST":"START TEST  (or START+SELECT)",running?1:0);
    button(testButtons[modeTotal+1],tour.fullDumps?"RAM+VRAM/ZONE: ON":"RAM+VRAM/ZONE: OFF",tour.fullDumps?2:0);
    button(dumpButton,"FULL DUMP NOW",0);
    if(running){
        const auto elapsed=elapsedSeconds();
        if(storyZone(tour.index)){
            const auto& step=story::steps[tour.index];
            std::printf("\x1b[22;1H" C_HDR " Story %u/%u " C_VAL "%s r%d" C_RST "\x1b[K",
                tour.index+1,lastZone(),step.start.stage,step.start.room);
            std::printf("\x1b[23;1H" C_DIM " %-26.26s " C_VAL "%s" C_RST "\x1b[K",step.id,tourStateName());
        }else{
            const auto& e=current();const auto& z=zoneStages[e.stage];
            std::printf("\x1b[22;1H" C_HDR " Zone " C_VAL "%u/%u " C_VAL "%s" C_DIM " r%d %s" C_RST "\x1b[K",
                tour.index+1,lastZone(),z.stage,int(zoneRooms[e.room].room),e.form?"wolf":"human");
            std::printf("\x1b[23;1H" C_DIM " %-22.22s " C_VAL "%s" C_RST "\x1b[K",z.label,tourStateName());
        }
        std::printf("\x1b[24;1H" C_DIM " Elapsed " C_VAL "%llu:%02llu" C_DIM "  failed " C_VAL "%u" C_RST "\x1b[K",
            static_cast<unsigned long long>(elapsed/60),static_cast<unsigned long long>(elapsed%60),tour.failures);
        std::printf("\x1b[25;1H" C_DIM " %s  seed " C_VAL "%08lx" C_RST "\x1b[K",tour.dir+std::strlen(dataRoot)+1,static_cast<unsigned long>(tour.seed));
        std::printf("\x1b[26;1H" C_DIM " A" C_VAL " Save diagnostic" C_DIM " (test continues)" C_RST "\x1b[K");
    }else{
        std::printf("\x1b[22;1H" C_DIM " EVERYTHING: story, then all rooms." C_RST "\x1b[K");
        std::printf("\x1b[23;1H" C_DIM " Reports and frame times are saved in" C_RST "\x1b[K");
        std::printf("\x1b[24;1H" C_VAL " /3ds/DuskLight/tour/NNN/" C_RST "\x1b[K");
        if(tour.mode==modeEverything){
            std::printf("\x1b[25;1H" C_DIM " Reopen to retry an interrupted room." C_RST "\x1b[K");
            std::printf("\x1b[26;1H" C_DIM " A second interruption advances it." C_RST "\x1b[K");
        }else{
            std::printf("\x1b[25;1H" C_DIM " Reopen after an interruption to" C_RST "\x1b[K");
            std::printf("\x1b[26;1H" C_DIM " continue at the next zone." C_RST "\x1b[K");
        }
    }
}
// The finished screen: nothing else on the bottom screen.
void drawFinished(bool clear){
    if(clear)std::printf("\x1b[2J");
    const auto now=svcGetSystemTick();
    const unsigned left=now<finished.untilTick?unsigned((finished.untilTick-now)/SYSCLOCK_ARM11):0;
    std::printf("\x1b[1;1H" C_CYN " DUSKLIGHT " DUSKLIGHT_RELEASE_UPPER C_RST "\x1b[K");
    std::printf("\x1b[8;1H" C_OK  "            TESTS FINISHED" C_RST "\x1b[K");
    std::printf("\x1b[11;1H" C_DIM "  Zones run   " C_VAL "%u" C_DIM "   failed " C_VAL "%u" C_RST "\x1b[K",finished.zones,finished.failures);
    std::printf("\x1b[12;1H" C_DIM "  Test time   " C_VAL "%llu:%02llu:%02llu" C_RST "\x1b[K",static_cast<unsigned long long>(finished.elapsed/3600),
        static_cast<unsigned long long>(finished.elapsed/60%60),static_cast<unsigned long long>(finished.elapsed%60));
    std::printf("\x1b[13;1H" C_DIM "  Result      " C_VAL "%-24.24s" C_RST "\x1b[K",finished.result);
    std::printf("\x1b[15;1H" C_DIM "  Files: " C_VAL "%-29.29s" C_RST "\x1b[K",finished.dir+5);
    std::printf("\x1b[19;1H" C_HDR "  The console powers off in " C_VAL "%2u:%02u" C_RST "\x1b[K",left/60,left%60);
    std::printf("\x1b[21;1H" C_CYN "  Press any button or touch the screen" C_RST "\x1b[K");
    std::printf("\x1b[22;1H" C_CYN "  to keep it on." C_RST "\x1b[K");
    std::fflush(stdout);
    if(auto* pixels=gfxGetFramebuffer(GFX_BOTTOM,GFX_LEFT,nullptr,nullptr))GSPGPU_FlushDataCache(pixels,320*240*2);
}
void draw(bool clear){
    if(finished.active){drawFinished(clear);return;}
    if(clear)std::printf("\x1b[2J");
    std::printf("\x1b[1;1H" C_CYN " DUSKLIGHT " DUSKLIGHT_RELEASE_UPPER C_DIM " %-8.8s " C_VAL "%4.1ffps %3d%%" C_RST "\x1b[K",last.stage,smoothLoop>0?1000.0f/smoothLoop:0.0f,gameSpeedPercent());
    button(tabs[0],"STATS",page==pageStats?2:0);button(tabs[1],"ZONES",page==pageZones?2:0);
    button(tabs[2],"TEST",page==pageTest?2:tour.state!=tourIdle?1:0);button(tabs[3],"EXIT",svcGetSystemTick()<exitArmedUntil?1:0);
    if(page==pageZones)drawZones();else if(page==pageTest)drawTest();else drawStats();
    if(svcGetSystemTick()<noticeUntil)std::printf("\x1b[29;1H" C_HDR " %-38.38s" C_RST,notice);
    else std::printf("\x1b[29;1H\x1b[K");
    std::fflush(stdout);
    if(auto* pixels=gfxGetFramebuffer(GFX_BOTTOM,GFX_LEFT,nullptr,nullptr))GSPGPU_FlushDataCache(pixels,320*240*2);
}
void moveSelection(int delta){
    selectedStage=std::clamp(selectedStage+delta,0,int(stageTotal)-1);selectedRoom=zoneStages[selectedStage].primary;
    if(selectedStage<listTop)listTop=selectedStage;
    if(selectedStage>=listTop+listRows)listTop=selectedStage-listRows+1;
    dirty=true;
}
void travel(){
    const auto& z=zoneStages[selectedStage];const auto& r=zoneRooms[z.firstRoom+selectedRoom];
    char text[44];
    if(hooks.warp&&hooks.warp(z.stage,r.room,r.point,-1,selectedForm,false)){
        std::snprintf(text,sizeof(text),"Travelling to %s room %d",z.stage,int(r.room));page=pageStats;
    }else std::snprintf(text,sizeof(text),"Not possible here yet: wait for the title");
    say(text);
}
void touch(int row,int col){
    for(int n=0;n<3;++n)if(hit(tabs[n],row,col)){page=n;dirty=true;return;}
    if(hit(tabs[3],row,col)){
        if(svcGetSystemTick()<exitArmedUntil)exitRequested=true;
        else{exitArmedUntil=svcGetSystemTick()+3ull*SYSCLOCK_ARM11;say("Touch EXIT again to leave the game");}
        return;
    }
    if(page==pageZones&&row>=listRow&&row<listRow+listRows&&tour.state==tourIdle){
        const int index=listTop+row-listRow;
        if(index>=int(stageTotal))return;
        if(index==selectedStage)travel();else{selectedStage=index;selectedRoom=zoneStages[index].primary;dirty=true;}
        return;
    }
    if(page==pageStats&&hit(improvementsButton,row,col)){
        features::setManualReference(!features::manualReference);
        say(features::manualReference?"Reference pictures: improvements off":"Improvements as chosen");
        dirty=true;return;
    }
    if(page==pageStats&&hit(fastButton,row,col)){
        if(gpuCanaryRigidSingleRefused()){say("It stopped the GPU here: kept off");return;}
        if(fastRouteAsked()){std::remove(fastSwitch);fastAsked=0;say("Multi-texture route at next start");}
        else if(auto* file=std::fopen(fastSwitch,"wb")){
            std::fputs("1\n",file);std::fclose(file);fastAsked=1;say("Single-texture route at next start");
        }else say("Could not write to the SD card");
        return;
    }
    if(page==pageTest){
        for(int at=0;at<modeTotal;++at)if(hit(testButtons[at],row,col)&&tour.state==tourIdle){tour.mode=modeOrder[at];dirty=true;}
        if(hit(testButtons[modeTotal],row,col)){if(tour.state==tourIdle)startTour();else endTour("stopped");dirty=true;}
        if(hit(testButtons[modeTotal+1],row,col)){tour.fullDumps=!tour.fullDumps;dirty=true;}
        if(hit(dumpButton,row,col)&&tour.state==tourIdle&&hooks.fullDump){hooks.fullDump(true);dirty=true;}
    }
}
unsigned number(const char* text,const char* key,unsigned fallback){
    const auto* found=std::strstr(text,key);
    return found?unsigned(std::strtoul(found+std::strlen(key),nullptr,10)):fallback;
}
int configuredMode(const char* text,int fallback){
    const auto* value=std::strstr(text,"mode=");
    if(value&&(value[5]<'0'||value[5]>'9')){
        value+=5;
        const std::string_view word(value,std::strcspn(value," \t\r\n"));
        for(int n=0;n<modeTotal;++n)if(word==modeNames[n])return n;
        return fallback;
    }
    return std::clamp(int(number(text,"mode=",fallback)),0,modeTotal-1);
}
std::uint32_t hexNumber(const char* text,const char* key,std::uint32_t fallback){
    const auto* found=std::strstr(text,key);
    return found?std::uint32_t(std::strtoul(found+std::strlen(key),nullptr,16)):fallback;
}
std::uint64_t number64(const char* text,const char* key,std::uint64_t fallback){
    const auto* found=std::strstr(text,key);
    return found?std::uint64_t(std::strtoull(found+std::strlen(key),nullptr,10)):fallback;
}
bool readText(const char* path,char* text,std::size_t capacity){
    auto* file=std::fopen(path,"rb");if(!file)return false;
    const auto count=std::fread(text,1,capacity-1,file);text[count]=0;std::fclose(file);return true;
}
// The second attempt uses the ordinary zone paths. Preserve the first
// attempt's files before reopening them, including an unsealed cadence trace.
bool archiveInterruptedRoom(){
    char archive[96];std::snprintf(archive,sizeof(archive),"%s/%03u-interrupted",tour.dir,tour.index+1);
    if(!directory(archive))return false;
    const auto move=[&](const char* source,const char* name){
        struct stat info{};
        if(stat(source,&info))return errno==ENOENT;
        char target[128];std::snprintf(target,sizeof(target),"%s/%s",archive,name);
        return stat(target,&info)!=0&&errno==ENOENT&&std::rename(source,target)==0;
    };
    char path[128];roomDirectory(path,sizeof(path));
    if(!move(path,"room"))return false;
    std::snprintf(path,sizeof(path),"%s/cadence-%03u.bin",tour.dir,tour.index+1);
    return move(path,"cadence.bin")&&move("sdmc:/3ds/DuskLight/log.txt","log.txt");
}
void resumeBootZone(){
    planLine();
    setFatalUnattended(true);tour.state=tourWarp;tour.bootWarp=true;tour.zoneTick=svcGetSystemTick();page=pageTest;
}
}
void initializeDevConsole(const DevGameHooks& game){
    hooks=game;
    if(betaScreenEnabled())return;
    char text[1024];
    if(readText(statePath,text,sizeof(text))){
        {char words[512]{};
         if(const char* at=route::findOption(text,"harness=")){
             const std::size_t n=std::min(std::strcspn(at,"\r\n"),sizeof(words)-1);std::memcpy(words,at,n);words[n]=0;
         }
         readHarnessOptions(words);}
        useTourCard();
        // Resume the checkpoint with the same itinerary and seed.
        if(const auto* dir=std::strstr(text,"dir=")){
            unsigned n=0;for(dir+=4;*dir&&*dir!='\n'&&*dir!='\r'&&n<sizeof(tour.dir)-1;++dir)tour.dir[n++]=*dir;
            tour.dir[n]=0;
        }
        tour.mode=configuredMode(text,modeStages);tour.scale=std::clamp(int(number(text,"scale=",100)),10,400);
        tour.targetProfile=number(text,"target_profile=",0)!=0;
        tour.idleDump=number(text,"idle_dump=",0)!=0;
        tour.fullDumps=number(text,"full=",0)!=0;tour.autoExit=number(text,"autoexit=",0)!=0;tour.limit=number(text,"limit=",0);
        tour.seed=hexNumber(text,"seed=",0);
        tour.failures=number(text,"failures=",0);
        tour.forensicBuckets=number(text,"forensic_buckets=",0);
        tour.slowRoomDumps=number(text,"slow_room_dumps=",0);tour.lastSlowRoom=number(text,"last_slow_room=",0);
        holdSeconds=std::min(number(text,"hold=",defaultHoldSeconds),24u*60u*60u);menuPhaseOn=number(text,"menu=",1)!=0;coreProbeOn=number(text,"probe=",1)!=0;
        if(hasStory(tour.mode)){
            char path[128];std::snprintf(path,sizeof(path),"%s/tour.txt",tour.dir);
            char header[512];
            if(number(text,"story_version=",1)!=story::planVersion ||
               !readText(path,header,sizeof(header)) || !std::string_view(header).starts_with(tourBinaryHeader)){
                if(auto* file=std::fopen(path,"ab")){
                    std::fputs("result=interrupted by build or story route change\n",file);
                    std::fclose(file);
                }
                unlink(statePath);
                OSReport("Native test: build or route changed, previous results kept\n");
                return;
            }
        }
        const unsigned failed=number(text,"next=",0);
        buildEntries(tour.mode);
        tour.storyFirst=std::min(number(text,"story_first=",0),entryCount-1);
        const unsigned point=number(text,"resume=",inZone);
        if(tour.dir[0]&&failed<lastZone()&&point==afterRoomResult&&tour.mode==modeEverything&&!storyZone(failed)){
            tour.index=harness.caseCount?std::min(listedAfter(failed),lastZone()):failed+1;tour.finished=number(text,"finished=",0);restoreElapsed(text);
            if(tour.index<lastZone()){resumeBootZone();writeState();}
            else endTour("complete after an interrupted dump");
        }else if(tour.dir[0]&&failed<lastZone()&&point==nextUntested){
            // Deliberate restart after a zone that never loaded: continue here.
            char saved[128];std::snprintf(saved,sizeof(saved),"%s/%03u-stuck-log.txt",tour.dir,failed);
            std::rename("sdmc:/3ds/DuskLight/log.txt",saved);
            tour.index=failed;tour.finished=number(text,"finished=",0);restoreElapsed(text);
            resumeBootZone();writeState();
        }else if(tour.dir[0]&&failed<lastZone()){
            // A recorded GPU stop is not retried: the same zone can stop the PICA
            // again, and each stop costs the owner a power cycle (Alpha 21, zone 106).
            const bool gpuStop=gpuCanaryPreviousStartStoppedGpu();
            if(tour.mode==modeEverything&&!storyZone(failed)&&!number(text,"room_retry=",0)&&!gpuStop){
                tour.index=failed;tour.finished=number(text,"finished=",0);restoreElapsed(text);
                if(archiveInterruptedRoom()){
                    tour.roomRetry=true;
                    if(writeState()){
                        OSReport("Native test: retrying interrupted room zone %u once\n",failed+1);
                        resumeBootZone();
                        return;
                    }
                    tour.roomRetry=false;
                }else OSReport("Native test: could not archive interrupted room zone %u\n",failed+1);
            }
            char saved[128];std::snprintf(saved,sizeof(saved),"%s/%03u-crash-log.txt",tour.dir,failed+1);
            std::rename("sdmc:/3ds/DuskLight/log.txt",saved);
            if(storyZone(failed))appendStoryResult(failed,gpuStop?"gpu-stop":"crash-or-reset",{});
            summaryFailure(failed,gpuStop?"gpu-stop":"crash-or-reset");++tour.failures;
            // finished= was written when the crashed zone began; earlier failed
            // zones are not finished ones (the old count assumed none).
            tour.index=harness.caseCount?std::min(listedAfter(failed),lastZone()):failed+1;tour.finished=number(text,"finished=",failed);restoreElapsed(text);
            if(tour.index<lastZone()){
                resumeBootZone();writeState();
            }else{tour.state=tourWarp;endTour("complete after a crash");}
        }else unlink(statePath);
        return;
    }
    char path[96];std::snprintf(path,sizeof(path),"%s/tour-auto.txt",dataRoot);
    const bool configured=readText(path,text,sizeof(text));
    if(configured)prependBuildOptions(text,sizeof(text));
    struct stat receipt{};
    const bool firstSurvey=!configured && stat(firstTourReceipt,&receipt)!=0 && errno==ENOENT;
    if(configured||firstSurvey){
        if(firstSurvey)text[0]='\0';
        // Unattended run (emulator automation): mode= scale= limit= first= exit= full=
        tour.mode=configuredMode(text,firstSurvey?modeEverything:modeStory);tour.scale=std::clamp(int(number(text,"scale=",100)),10,400);
        tour.targetProfile=number(text,"target_profile=",0)!=0;
        tour.idleDump=number(text,"idle_dump=",0)!=0;
        tour.limit=number(text,"limit=",0);tour.autoExit=number(text,"exit=",configured?1:0)!=0;tour.fullDumps=number(text,"full=",0)!=0;
        tour.seed=hexNumber(text,"seed=",0);holdSeconds=std::min(number(text,"hold=",defaultHoldSeconds),24u*60u*60u);
        menuPhaseOn=number(text,"menu=",1)!=0;coreProbeOn=number(text,"probe=",1)!=0;
        tour.storyFirst=number(text,"first=",0);
        readHarnessOptions(text);
        if(harness.caseCount){tour.mode=modeEverything;tour.storyFirst=harness.cases[0]-1;}
        if(createTour()){
            tour.index=tour.storyFirst;
            if(!hasStory(tour.mode))tour.finished=tour.index;
            planLine();
            setFatalUnattended(true);tour.state=tourWarp;tour.bootWarp=true;tour.zoneTick=svcGetSystemTick();page=pageTest;
            if(writeState() && firstSurvey){
                auto* file=std::fopen(firstTourReceipt,"wb");
                bool okay=false;
                if(file){
                    const bool wrote=std::fprintf(file,"tour=%s\n",tour.dir)>0;
                    okay=std::fclose(file)==0 && wrote;
                }
                if(!okay)OSReport("Native survey: could not record first launch\n");
            }
        }
    }
}
void devConsoleWorkerStrikes(unsigned strikes){workerStrikes=strikes;}
void devConsoleRealSpeed(bool on){realSpeedMode=on;}
void devConsoleSecondCoreState(bool on,const char* why){
    secondCoreOn=on;std::snprintf(secondCoreWhy,sizeof(secondCoreWhy),"%s",why?why:"");
}
DevZoneLoadout devConsoleZoneLoadout(){
    if(tour.state==tourIdle||tour.index>=entryCount)return {};
    if(storyZone(tour.index)){
        const auto& step=story::steps[tour.index];
        return {step.wolf,story::seed,tour.index+1,tour.dir,step.checkpoint};
    }
    return {int(current().form),randomLoadout()?zoneSeed(tour.index):0u,tour.index+1,tour.dir};
}
bool devConsoleTourVisualActive(){return tour.mode==modeEverything&&tour.state!=tourIdle&&!cadenceSurvey();}
bool devConsoleTourRunning(){return tour.state!=tourIdle;}
bool devConsoleHeroTunicRequested(){return harnessBuilt&&devConsoleTourRunning()&&harness.heroTunic;}
void labelDevConsoleFrameTelemetry(){
    const bool running=tour.state!=tourIdle;
    const unsigned step=running?tour.index+1:0;
    const bool story=running&&storyZone(tour.index);
    const char* phase=nullptr;
    bool diagnostic=false;
    if(running){
        switch(tour.state){
        case tourWarp: phase="request";break;
        case tourLoad: phase="loading";break;
        case tourSettle: phase="settling";break;
        case tourRun:
            phase=story?story::phaseNames[tour.storyRun.phase]:phases[tour.phase].name;
            diagnostic=!story&&(tour.phase==oneCorePhase||tour.phase==plainPhase||tour.phase==profilePhase);
            // The still phase's program: views, sweep, worst view, A/B blocks
            // (a flipped block is not the build: diagnostic).
            if(!story&&programRunning()){phase=stepName();diagnostic=caseRun.abFlipped;}
            break;
        case tourDump: phase="dump";diagnostic=true;break;
        }
    }
    // Phase names have static storage. Only format on a transition.
    static const char* previous=nullptr;
    static unsigned previousStep=~0u;
    static bool previousStory=false,previousDiagnostic=false;
    if(phase==previous&&step==previousStep&&story==previousStory&&diagnostic==previousDiagnostic)return;
    previous=phase;previousStep=step;previousStory=story;previousDiagnostic=diagnostic;
    char label[24];
    if(phase)std::snprintf(label,sizeof(label),"%s-%s",story?"story":"room",phase);
    setFrameTelemetryActivity(phase?label:"free-play",step,diagnostic);
}
bool requestDevRoomGpuLists(){
    if(tour.state!=tourRun || storyZone(tour.index) || !tour.zoneDir[0])return false;
    const auto& entry=current();
    char label[48];
    std::snprintf(label,sizeof(label),"%s-%03u",phases[tour.phase].name,tour.phaseFrame);
    return requestGpuListCapture(tour.zoneDir,label,zoneStages[entry.stage].stage,zoneRooms[entry.room].room);
}
DevZoneCaptureContext devConsoleZoneCaptureContext(){
    const auto loadout=devConsoleZoneLoadout();
    if(!loadout.zone)return {};
    const auto route=devConsoleStoryContext();
    if(route.definition){
        const auto& start=route.definition->start;
        return {loadout,tourStateName(),start.stage,start.room,start.point,start.layer,
            route,tour.state==tourRun?tour.phaseFrame:tour.waitFrames};
    }
    const auto& entry=current();
    const auto& location=zoneRooms[entry.room];
    return {loadout,tourStateName(),zoneStages[entry.stage].stage,location.room,roomSurveyPoint(entry),roomSurveyLayer(entry),
        route,tour.state==tourRun?tour.phaseFrame:tour.waitFrames};
}
DevStoryContext devConsoleStoryContext(){
    if(!storyZone(tour.index)||tour.state==tourIdle||tour.index>=entryCount)return {};
    const auto& step=story::steps[tour.index];
    return {step.id,story::phaseNames[tour.storyRun.phase],
        tour.storyRun.phase==story::loading?tour.waitFrames:tour.phaseFrame,&step};
}
bool devConsoleBootStage(BootStage& stage){
    if(tour.state!=tourWarp||!tour.bootWarp)return false;
    if(storyZone(tour.index)){
        const auto& start=story::steps[tour.index].start;
        stage={};std::snprintf(stage.name,sizeof(stage.name),"%s",start.stage);
        stage.room=start.room;stage.point=start.point;stage.layer=start.layer;
        return true;
    }
    const auto& e=current();const auto& z=zoneStages[e.stage];const auto& r=zoneRooms[e.room];
    stage={};std::snprintf(stage.name,sizeof(stage.name),"%s",z.stage);
    stage.room=r.room;stage.point=roomSurveyPoint(e);stage.layer=roomSurveyLayer(e);
    return true;
}
void updateDevConsoleInput(std::uint32_t held,std::uint32_t down){
    if(betaScreenEnabled()){
        if(down&KEY_TOUCH){const auto& p=nativeGameInput();touchBetaScreen(p.touchX,p.touchY,true);}
        return;
    }
    if(finished.active){
        // Any button or a touch keeps the console on; the press itself does
        // nothing else (it would otherwise toggle the test or reach the game).
        // Keys held when the screen came up count once they were released
        // (scripted emulator input arrives as held keys only).
        const std::uint32_t pressed=down|(held&~finished.held);
        finished.held=held;
        if(pressed&&!finished.powerStage){
            finished.active=false;chordLatched=true;
            finishedLine("power_off=cancelled by input %u s before it\n",
                unsigned((finished.untilTick>svcGetSystemTick()?finished.untilTick-svcGetSystemTick():0)/SYSCLOCK_ARM11));
            OSReport("Native test finished: input received, the console stays on\n");
            say("Power off cancelled");
        }
        return;
    }
    selectHeld=(held&KEY_SELECT)!=0;
    const bool chord=(held&(KEY_START|KEY_SELECT))==(KEY_START|KEY_SELECT);
    if(chord&&!chordLatched){
        chordLatched=true;
        if(tour.state==tourIdle)startTour();else endTour("stopped");
        dirty=true;
    }
    if(!(held&(KEY_START|KEY_SELECT)))chordLatched=false;
    if((down&KEY_TOUCH)&&!dusk::companion::companionOwnsLowerScreen()){const auto& point=nativeGameInput();touch(point.touchY/8+1,point.touchX/8+1);}
    if(tour.state!=tourIdle||page==pageStats)return;
    if(down&KEY_B){page=pageStats;dirty=true;return;}
    if(page!=pageZones)return;
    // Held D-pad repeats after a short delay.
    const std::uint32_t moves=held&(KEY_DUP|KEY_DDOWN);
    repeatHold=moves?repeatHold+1:0;
    if(moves&&(repeatHold==1||(repeatHold>8&&repeatHold%2==0)))moveSelection(moves&KEY_DUP?-1:1);
    if(down&KEY_L)moveSelection(-listRows);
    if(down&KEY_R)moveSelection(listRows);
    const int rooms=zoneStages[selectedStage].roomCount;
    if(down&KEY_DLEFT){selectedRoom=(selectedRoom+rooms-1)%rooms;dirty=true;}
    if(down&KEY_DRIGHT){selectedRoom=(selectedRoom+1)%rooms;dirty=true;}
    if(down&KEY_X){selectedForm^=1;dirty=true;}
    if(down&KEY_A)travel();
}
bool devConsoleOwnsPad(){return finished.active||tour.state!=tourIdle||page!=pageStats||selectHeld||chordLatched;}
static unsigned padTickOffset{};
static const DevGameStatus* tickChapterStatus{};
void devConsolePadTick(unsigned offset,const DevGameStatus* chapterStatus){
    padTickOffset=offset;
    tickChapterStatus=chapterStatus;
    // The previous tick of a room case's load or settle (P64): its boundary,
    // before this tick's input (the picture's last one is stepTour's).
    if constexpr(harnessBuilt)if(caseTickPending&&offset){caseTickPending=false;caseClockTick(caseView(caseRun.tick),offset);}
}
// ---- the room case's tick samples (game_startup.cpp, after each logic tick) ----
bool devConsoleWantsTourTicks(){return roomCaseActive()||caseClockActive();}
bool devConsoleWantsArrival(){return harnessBuilt&&caseClockActive();}
// The function profiler's label (runtime/profile.hpp): the room case while its
// ordinary phases run (idle to still), 0 in the phases that change the build's
// own behaviour (one core, plain, the section timers, the menu) and outside.
unsigned devConsoleProfileCase(){
    return tour.state==tourRun&&!storyZone(tour.index)&&tour.phase<=stillPhase?tour.index+1:0;
}
bool devConsoleWantsEnemy(){return harness.ticks&&tour.state==tourRun&&!storyZone(tour.index)&&(tour.phase==3||tour.phase==targetPhase);}
void devConsoleTourTick(const TourTick& t){
    auto& run=caseRun;
    // The tick that just ran (padTickOffset is still its index in the picture),
    // and whether an event held it (L31b), decided before run.tick takes this
    // tick's sample: every route tick, as the pad saw it.
    unsigned phase=tour.phase,tick=tour.phaseFrame;
    if(harness.ticks&&phase!=profilePhase){tick+=padTickOffset-caseRun.pictureHeld;routePhase(phase,tick);}
    const bool held=tour.state==tourRun&&noteEventHold(phase,tick,t);
    const TourTick previous=run.tick;const bool had=run.haveTick;
    run.tick=t;run.haveTick=true;
    if(caseClockActive()){caseTickPending=true;if(tour.state==tourLoad&&!tour.loadLogicTick)tour.loadLogicTick=t.logicTick;}
    if(!t.valid)return;
    const bool sweepPushed=run.camera.lastStick!=0;
    run.camera.observe(t.cameraYaw);
    if(run.step==sweepTurn&&sweepPushed&&std::abs(run.camera.rate)>16)run.sweepStep=std::abs(run.camera.rate);
    if(tour.state!=tourRun)return;
    ++run.routeTick;
    // Coverage counts the ticks Link was free in (not held by an event).
    auto& c=run.coverage;
    if(phase==2&&!held&&had&&previous.valid)c.walkDistance+=std::hypot(t.position[0]-previous.position[0],t.position[2]-previous.position[2]);
    if(phase==3&&!held&&t.acting&&!run.wasActing)++c.actions;
    run.wasActing=t.acting;
    if(phase==3&&run.actionAnchorSet)
        run.actionDrift=std::max(run.actionDrift,std::hypot(t.position[0]-run.actionAnchor[0],t.position[2]-run.actionAnchor[1]));
    if(phase==5&&!held&&run.lastEquip!=0xffff&&t.equip!=run.lastEquip)++c.items;
    run.lastEquip=t.equip;
    if(phase==targetPhase&&!held){++c.targetTicks;if(t.enemy&&t.enemyDistance<enemyReach)c.enemySeen=true;}
    if(phase==menuPhase){if(t.menuOpen)c.menuOpened=true;else if(c.menuOpened)c.menuClosed=true;}
    if(routeSamples&&routeSampleCount<routeSampleCapacity)
        routeSamples[routeSampleCount++]={run.routeTick,std::uint16_t(std::min(tick,65535u)),std::uint8_t(phase),std::uint8_t(run.step),
            std::uint8_t((t.locked?1:0)|(t.menuOpen?2:0)|(t.eventRunning?4:0)|(held?8:0)),t.linkYaw,t.cameraYaw,t.proc,t.position[0],t.position[1],t.position[2]};
}
// The test's labels of the picture being submitted (play-frames.csv).
void devConsolePictureTags(HarnessPicture& h){
    if(!roomCaseActive()||tour.state!=tourRun)return;
    const auto& run=caseRun;
    h.routeTick=std::uint16_t(run.routeTick);
    if(run.haveTick)h.flags=std::uint8_t((run.tick.locked?1:0)|(run.tick.dialogue?2:0)|(run.tick.menuOpen?4:0));
    if(run.step==abRun&&run.abSwitch<harness.abCount){h.abBlock=std::int8_t(run.abBlock);h.abState=std::int8_t(route::abState(run.abBlock));}
    if(run.step==viewHold)h.view=std::int8_t(run.view);
    else if(run.step==worstHold)h.view=4;
    else if(run.step==sweepTurn)h.view=5;
}
bool applyRoomProbeMovement(unsigned phase,unsigned step,unsigned length,std::uint32_t& keys,
                            std::int16_t& circleX,std::int16_t& circleY,std::int16_t& cstickX){
    const unsigned percent=step*100/length;
    const auto pulse=[&](unsigned period,unsigned offset){return (step+period-offset)%period<3;};
    switch(phase){
    case 1: cstickX=step<length/2?120:-120;return true;
    case 2:
        if(percent<25)circleY=150;
        else if(percent<50)circleX=-150;
        else if(percent<75)circleX=150;
        else circleY=-150;
        return true;
    case 3:
        if(percent<50){circleY=150;if(pulse(20,6))keys|=KEY_A;}
        else if(pulse(12,0))keys|=KEY_B;
        return true;
    default:return false;
    }
}
void devConsoleVirtualPad(std::uint32_t& keys,std::int16_t& circleX,std::int16_t& circleY,std::int16_t& cstickX,std::int16_t& cstickY){
    keys=0;circleX=circleY=cstickX=cstickY=0;
    // Started on the warning screen or the logos: those scenes wait for A and
    // refuse a warp, and the pad is ignored while the test runs. Press A once
    // a second until the warp is accepted (Alpha 5: zone 1 never started).
    if(tour.state==tourWarp){if(tour.waitFrames%60>=30&&tour.waitFrames%60<33)keys|=KEY_A;return;}
    // A room's message windows are answered wherever they open: on arrival
    // (the room waits for them) and in any phase (an event the test's own
    // inputs started), so that the measurements see the room, not the window.
    const bool roomTicks=harness.ticks&&caseRun.haveTick&&(tour.state==tourSettle||tour.state==tourRun)&&!storyZone(tour.index);
    if((tour.state==tourSettle||tour.state==tourRun)&&!storyZone(tour.index)&&(roomTicks?caseRun.tick.dialogue:last.dialogueActive)){
        // In a route phase the count goes on through the ticks an event held (caseRun.stalled, L31b).
        if(((tour.state==tourSettle?tour.waitFrames:tour.phaseFrame+caseRun.stalled)+(roomTicks?padTickOffset:0))%18==0)keys|=KEY_A;
        return;
    }
    if(tour.state!=tourRun)return;
    if(storyZone(tour.index)){
        if(tour.storyRun.phase!=story::play)return;
        const auto& step=story::steps[tour.index];
        const auto& padStatus=tickChapterStatus?*tickChapterStatus:last;
        const unsigned elapsed=tour.phaseFrame+padTickOffset;
        if(padStatus.eventRunning && step.chapter.goal!=story::ChapterGoal::duel){
            if(padStatus.dialogueActive && elapsed%18==0)keys|=KEY_A;
            return;
        }
        const unsigned tick=(step.chapter.goal==story::ChapterGoal::duel?tour.phaseFrame:tour.storyRun.playableTicks)+padTickOffset;
        if(tick<6)return;
        if(step.script==story::Script::warp){
            if(tour.storyRun.warpProof.confirmed)return;
            using Input=story::WarpInput;
            const auto& warp=last.portalWarp;
            if(warp.input==Input::moveCursor)story::steerMap(warp.cursorDx,warp.cursorDy,circleX,circleY);
            if(elapsed%14==0){
                switch(warp.input){
                case Input::openMap:keys|=KEY_DLEFT;break;
                case Input::showPortals:keys|=KEY_ZL;break;
                case Input::select:
                case Input::confirm:keys|=KEY_A;break;
                case Input::chooseYes:circleY=150;break;
                default:break;
                }
            }
            return;
        }
        if(story::chapterPad(step,padStatus,tick,keys,circleX,circleY,cstickY))return;
        if(step.script==story::Script::cutscene)return;
        if(step.script==story::Script::walk){
            if(tick<48)circleY=125;
            else circleX=105;
        }else if(step.script==story::Script::equipment){
            if(tick==8||tick==75)keys|=KEY_X;
            if(tick>=22&&tick<51)circleY=85;
        }else if(step.script==story::Script::route){
            const auto target=step.via&&!tour.storyRun.passedWaypoint?*step.via:story::RoutePoint{step.x,step.z};
            story::steer(target.x-last.position[0],target.z-last.position[2],
                last.cameraForwardX,last.cameraForwardZ,circleX,circleY);
        }else if(step.script==story::Script::portal){
            story::castleWestPad(step,last,tour.storyRun.cutsceneSeen,tick,keys,circleX,circleY);
        }else{
            const bool near=last.enemyCount&&last.enemyDistance<430;
            if(near)keys|=KEY_L;
            if(tick%16==0)keys|=KEY_B;
            if(!near)story::steer((last.enemyCount?last.enemyX:step.x)-last.position[0],
                (last.enemyCount?last.enemyZ:step.z)-last.position[2],last.cameraForwardX,last.cameraForwardZ,circleX,circleY);
        }
        return;
    }
    // Route time of this tick: with route=ticks the phase's tick (carried
    // into the next phase when this picture passes its end, routePhase).
    unsigned phase=tour.phase,tick=tour.phaseFrame;
    if(harness.ticks&&phase!=profilePhase){tick+=padTickOffset-caseRun.pictureHeld;routePhase(phase,tick);}
    // A game event's tick: no input, the phase's clock waits (L31b, eventHoldInput).
    unsigned rewind;if(eventHoldInput(phase,tick,rewind))return;
    if(phase==stillPhase&&tick>=phaseFrames(stillPhase)){stillProgramPad(cstickX,circleX,circleY);return;}
    const unsigned f=tick,n=phaseFrames(phase),percent=f*100/n;
    const bool steered=harness.ticks&&caseRun.spawnKnown&&harnessMovement(phase,f,n,keys,circleX,circleY);
    auto pulse=[&](unsigned period,unsigned offset){return (f+period-offset)%period<3;};
    if(!steered&&!applyRoomProbeMovement(phase,f,n,keys,circleX,circleY,cstickX))switch(phase){
    case targetPhase: // targeting: strafing, swings and jumps
        keys|=KEY_L;if(percent>=50)circleX=150;
        if(pulse(16,0))keys|=KEY_B;
        if(pulse(32,8))keys|=KEY_A;
        break;
    case 5: // Y item, X item (lantern on), shield, X again (lantern away)
        if(percent>=5&&percent<9)keys|=KEY_Y;
        if(percent>=40&&percent<44)keys|=KEY_X;
        if(percent>=60&&percent<75)keys|=KEY_R;
        if(percent>=85&&percent<89)keys|=KEY_X;
        break;
    case menuPhase: // START opens the collection screen and closes it; B makes sure
        if(!menuPhaseOn)break;
        if(harness.ring){
            // One wheel cycle per n/ring ticks; q is the percent inside the cycle.
            const unsigned cycle=f*harness.ring/n,q=(f*harness.ring%n)*100/n;
            if(q>=2&&q<6)keys|=cycle&1u?KEY_DDOWN:KEY_DUP;
            if(q>=30&&q<45){circleX=std::int16_t(cycle&2u?-150:150);circleY=std::int16_t(cycle&4u?60:-60);}
            if(q>=55&&q<58)keys|=cycle&1u?KEY_Y:KEY_X;
            if((q>=75&&q<79)||(q>=88&&q<91))keys|=KEY_B;
            break;
        }
        if(percent>=4&&percent<8)keys|=KEY_START;
        if(percent>=70&&percent<74)keys|=KEY_START;
        if((percent>=84&&percent<87)||(percent>=92&&percent<95))keys|=KEY_B;
        break;
    }
    // The latest tick sample, not the picture's status (P49, I-TEST-13).
    if(caseRun.haveTick)steerCastleStreetSurvey(caseRun.tick,phase,percent,circleX,circleY);
    // Room probes ask A for a roll or jump. At a door the same input orders
    // the exit event, leaving subsequent item and menu samples in another room.
    if((keys&KEY_A) && hooks.doorPrompt && hooks.doorPrompt()){
        keys&=~KEY_A;
        ++tour.blockedDoorInputs;
    }
}
bool devConsoleExitRequested(){return exitRequested;}
bool devConsoleHolding(){return finished.active;}
void serviceDevConsoleHold(){
    if(!finished.active)return;
    const auto now=svcGetSystemTick();
    if(finished.powerStage){
        // The system closes the application when the power-off proceeds; the
        // game loop then ends by itself (aptMainLoop).
        const auto waited=(now-finished.stageTick)/SYSCLOCK_ARM11;
        if(finished.powerStage==1&&waited>=10){
            finished.powerStage=2;finished.stageTick=now;
            requestPtmPowerOff();flushNativeLog();
        }else if(finished.powerStage==2&&waited>=10){
            // Neither request powered the console off (an emulator): leave
            // the game, the least that keeps running is the HOME menu.
            OSReport("Native power off: not available here; leaving the game instead\n");
            finished.active=false;exitRequested=true;
        }
        return;
    }
    if(now>=finished.untilTick){
        finishedLine("power_off=requested after %u s without input\n",finished.hold);
        OSReport("Native test finished: no input for %u s, powering the console off\n",finished.hold);
        std::printf("\x1b[19;1H" C_HDR "  Powering off...                     " C_RST "\x1b[K");std::fflush(stdout);
        if(auto* pixels=gfxGetFramebuffer(GFX_BOTTOM,GFX_LEFT,nullptr,nullptr))GSPGPU_FlushDataCache(pixels,320*240*2);
        flushNativeLog();
        finished.powerStage=1;finished.stageTick=now;
        notifyPowerOff();flushNativeLog();
        return;
    }
    const unsigned left=unsigned((finished.untilTick-now)/SYSCLOCK_ARM11);
    const bool first=finished.shown==~0u;
    if(dirty||left!=finished.shown){finished.shown=left;const bool clear=dirty;dirty=false;draw(clear);}
    // The screen as it was shown, beside the test's results.
    if(first){char path[128];std::snprintf(path,sizeof(path),"%s/finished.bmp",finished.dir);writeBmp(path,GFX_BOTTOM,320);}
}
void devConsoleRates(float& fps,int& speedPercent){fps=smoothLoop>0?1000.0f/smoothLoop:0.0f;speedPercent=gameSpeedPercent();}
bool devConsoleProfiling(){return !storyZone(tour.index)&&tour.state==tourRun&&tour.phase==profilePhase;}
bool serviceDevConsole(const DevGameStatus& status){
    last=status;
    // Wherever the game is, in the test or in ordinary play: a full dump
    // (L+R+A) measures with one draw per list too.
    measured::setOneDrawPictures(oneDrawEverywhere()||!oneDrawStopRoom(status.stage,status.room));
    smoothLoop=smoothLoop>0?smoothLoop*0.9f+status.loopMs*0.1f:status.loopMs;
    smoothExec=smoothExec>0?smoothExec*0.9f+status.execMs*0.1f:status.execMs;
    smoothTicks=smoothTicks>0?smoothTicks*0.9f+float(status.ticks)*0.1f:float(status.ticks);
    if(betaScreenEnabled()){updateBetaScreen(smoothLoop,gameSpeedPercent());return false;}
    const bool wrote=stepTour(status);
    if(exitRequested&&tour.state!=tourIdle&&!tour.restarting){ // a clean exit does not resume later
        tour.autoExit=false;endTour("stopped by exit");
    }
    // During gameplay the companion owns the lower screen (companion_game.cpp);
    // the console repaints in full as soon as it lets go.
    static bool companionHad=false;
    const bool companion=dusk::companion::companionOwnsLowerScreen();
    if(companionHad&&!companion)dirty=true;
    companionHad=companion;
    if(!companion&&(dirty||status.frame%30==0)){
        const bool clear=dirty;dirty=false;draw(clear);
    }
    return wrote;
}
void devConsoleRedraw(){dirty=true;}
void shutdownDevConsole(){
    // A clean exit (EXIT, HOME close) must not resume the test at the next launch.
    if(tour.state!=tourIdle&&!tour.restarting){tour.autoExit=false;endTour("stopped by exit");}
    // A restart leaves without endTour: the counting threads end before libc unmaps their stacks.
    coreIdleStop();
}
}
