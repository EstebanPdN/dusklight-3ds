#pragma once
#include "story_benchmark.hpp"
#include "story_chapter_proof.hpp"
#include "story_portal.hpp"
#include "boot_stage.hpp"
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace dusk::native {
enum class TourVisualReason : unsigned;
// Developer console on the bottom screen (touch tabs) and the automatic test
// mode. Ordinary play is unchanged until the player touches a tab or holds
// START+SELECT:
//   STATS  frame time, scene and memory figures; SHADER A/B asks the next
//          start for the single-texture shader route (the GPU guard turns it
//          off again if it stops this console)
//   ZONES  every stage of the disc; D-pad moves, LEFT/RIGHT picks the room,
//          X the form, A travels there through the original PLAY_SCENE change
//   TEST   automatic test: travels through a list of zones and in each one
//          plays a fixed input script (camera, walking, rolling, sword,
//          targeting, items) while recording telemetry. START+SELECT starts
//          and stops it. Every zone leaves a report, the frame samples, two
//          screenshots and the log under sdmc:/3ds/DuskLight/tour/NNN/.
//          shot1.bmp: the view at the end of the camera phase (phase 1).
//          shot2.bmp and bottom.bmp: the end of the zone; the items phase
//          comes before still/plain/profile, so an item (bow, clawshot,
//          Dominion Rod aim) may still be out in shot2.
//          The last phase, menu (Alpha 8), opens the collection screen with
//          START, holds it and closes it again: its pictures measure the
//          game's own 2D menus on the console. shot3.bmp is taken with the
//          menu open; report.txt menu_pictures_open= counts the pictures the
//          game was paused in. The plain, profile and menu phases stay out
//          of the zone's overall figures, which so remain comparable with
//          earlier builds. tour-options.txt menu=0 leaves the phase out.
//          Link's life is restored to the zone's starting value at the start
//          of every phase; a zone where he dies anyway ends "died" and its
//          frames after the death are left out of the statistics. A zone
//          the game itself leaves ends "moved"; report.txt then names the
//          request (scene_change_in_zone: exit, caller, speed). A restarted
//          test keeps its elapsed time (tour-state.txt elapsed=, started_ms=;
//          the wall clock counts at most 10 minutes past the last zone
//          start, so a frozen or switched-off console adds no hours).
//          When the last zone is done the bottom screen shows TESTS
//          FINISHED and the game stands still. A button or a touch keeps the
//          console on; after 15 minutes without one the log is written and
//          the console powers off (it is left running overnight).
//   EXIT   leaves the game (writes perf-summary.csv and frames.csv)
// L+R+A takes the complete RAM + VRAM + LCD dump at once (one packed file).
struct ZoneRoom {std::uint8_t room;std::int16_t point;};
// primary: index (within the stage) of the room taken when one room stands for the stage.
struct ZoneStage {const char* stage;const char* label;std::uint16_t firstRoom;std::uint8_t roomCount,primary,mainTour;};
#include "zone_table.inc"

// Sampled by the game loop once per completed frame.
struct DevGameStatus {
    std::uint64_t submitTick{};
    std::uint64_t frame{};
    const char* stage{""};
    int room{-1},point{},layer{};
    bool playScene{},playerReady{},stageChanging{};
    // A zone change is held behind the curtain (runtime/scene_transition.hpp).
    bool transitionHeld{};
    bool submittedTransition{}; // state at submission, before the curtain can release
    float loopMs{},execMs{},paintMs{},updateMs{},gpuWaitMs{};
    // The game thread's draw phase and the GPU's own busy time of the
    // picture (the in-run A/B blocks, ab.csv).
    float drawMs{},gpuMs{};
    // Original logic ticks this picture carried (real-speed scheduling).
    unsigned ticks{1};
    std::uint32_t draws{};
    std::uint64_t rejected{},degraded{};
    std::uint32_t textureBytes{},geometryBytes{},gameHeapFree{},linearFree{};
    float position[3]{};
    // Link's life in quarter hearts (-1 without a player); 0 means he died.
    int life{-1};
    // The game is paused by one of its menus (collection, map, item wheel).
    bool menuOpen{};
    // Scene change requests the game made itself (rising edges of the next
    // stage; test, console and boot-stage travels not counted) and a
    // description of the latest request: stages, who, exit, caller, speed.
    std::uint32_t sceneChanges{};
    const char* sceneChange{""};
    // Story evidence. Room surveys also sample the event, dialogue and camera direction.
    story::Change storyChange{};
    story::PortalWarpSample portalWarp{};
    story::ChapterEvidence chapterEvidence{};
    story::ChapterControl chapterControl{};
    std::uint32_t chapterScene{};
    bool wolf{}, cutsceneCamera{}, midnaVisible{}, lanternLit{}, portalOpen{}, eventRunning{}, dialogueActive{};
    unsigned cutsceneFrame{}, enemyCount{}, damagedEnemies{};
    unsigned portalLockCount{};
    bool portalChargeActive{};
    std::uint32_t playSceneId{};
    float cameraForwardX{}, cameraForwardZ{}, enemyX{}, enemyZ{}, enemyDistance{};
    bool attacked{};
};
// The default forward run crosses a loading boundary at these two starts.
// Follow the street's RPPN points with the same camera and normal player movement.
// From one sample of the game: `playing` (a play scene with no stage change
// asked for), the stage, room and start point, Link's position and the
// camera's forward direction on the ground (x, z).
inline void steerCastleStreet(bool playing, const char* stage, int room, int point, const float (&position)[3],
                              float forwardX, float forwardZ, unsigned phase, unsigned percent,
                              std::int16_t& x, std::int16_t& y) {
    if ((!x && !y) || (phase != 2 && phase != 3) || !playing ||
        !stage || std::string_view(stage) != "F_SP116") return;
    const bool near = phase == 2 && (percent < 25 || percent >= 75);
    story::RoutePoint target;
    if (room == 2 && point == 0) {
        target = near ? story::RoutePoint{-6030, 107} : story::RoutePoint{-5657, 60};
    } else if (room == 4 && point == 5) {
        target = near ? story::RoutePoint{7240, -720} : story::RoutePoint{6675, -563};
    } else {
        return;
    }
    const float dx = target.x - position[0], dz = target.z - position[2];
    x = y = 0;
    if (dx * dx + dz * dz > 16 * 16)
        story::steer(dx, dz, forwardX, forwardZ, x, y);
}
// From a picture's status (the same for every tick of that picture).
inline void steerCastleStreetSurvey(const DevGameStatus& status, unsigned phase, unsigned percent,
                                   std::int16_t& x, std::int16_t& y) {
    steerCastleStreet(status.playScene && !status.stageChanging, status.stage, status.room, status.point,
                      status.position, status.cameraForwardX, status.cameraForwardZ, phase, percent, x, y);
}
// What the automatic test asks of the second-core worker: off (the onecore
// phase: every draw on the game thread), as in play (it may rest where it
// draws too little, gx_worker_ctru.cpp), or on for a measurement (the still
// phase: a rest in progress ends and none starts, so that onecore minus
// still is the worker's effect at that spot; a rest during still made the
// two phases measure the same thing in the first Alpha 10 gate).
enum class SecondCoreTest:std::uint8_t {off,play,measured};
struct DevGameHooks {
    // Requests the original stage change (form 0 human, 1 wolf). False when
    // the current scene cannot accept it yet; the caller retries. The test
    // always plays on an empty save with its own equipment; a manual trip
    // keeps the save the player loaded.
    bool (*warp)(const char* stage,int room,int point,int layer,int form,bool test){};
    // Appends renderer and memory counters as key=value lines.
    void (*report)(std::FILE*){};
    // Requests the complete application dump (same as L+R+A).
    void (*fullDump)(bool waitForInput){};
    bool (*fullDumpBusy)(){};
    // Records the completed picture before the harness advances. RAM only.
    void (*benchmarkCapture)(){};
    void (*tourVisualCapture)(TourVisualReason){};
    // Logs why a stage is not starting: disc state, scene overlap, and the
    // processes still being created.
    void (*stuck)(){};
    // One line describing the equipment and state the last test warp applied
    // (clothes, sword, shield, X/Y items, hearts, time of day).
    const char* (*loadout)(){};
    // Restores Link's life to the value the zone started with when it is
    // lower but above zero (between frames, main thread). Alpha 6: 12 of 93
    // random zones ended on the Game Over screen and measured it.
    void (*refillLife)(){};
    // The second-core worker during the automatic test, between two
    // pictures (SecondCoreTest). Does nothing when the worker is off for
    // the session.
    void (*secondCore)(SecondCoreTest state){};
    void (*logRoomPose)(const char*,const DevGameStatus&){};
    bool (*doorPrompt)(){};
    // Reseeds the game's random generators (cM_initRnd, cM_initRnd2) from a
    // room case's seed when its phases begin (the story steps reseed at their
    // warp): two runs of a case then draw the same random numbers from the
    // same game moment.
    void (*reseed)(std::uint32_t seed){};
    // Flips one logic.txt rule between its session value and the opposite
    // for an in-run A/B block (dNativeLogic::applyWords). Returns false for
    // a name that is no rule.
    bool (*logicSwitch)(const char* name,bool flipped){};
    // Beta 03 B3: flips the logic pace for an in-run A/B block: `capN` holds
    // at most N ticks a picture, `debtN` drops owed ticks after N pictures
    // (tick-pace.txt words; logic_pace.hpp). false: the session value again.
    bool (*paceSwitch)(const char* name,bool flipped){};
    // The test's end (every zone run): the native Link's lines the game has
    // not said yet, verify totals included, into the log. endTour calls it
    // before it flushes the log and before the core probe, so the SD log
    // holds them whatever the finished screen does next.
    void (*nativeLinkReport)(){};
};
// One logic tick of a room case, sampled right after the tick ran
// (game_startup.cpp). The test's steering reads it for the next tick's
// input: feedback per tick, never per picture (tour_route.hpp).
struct TourTick {
    bool valid{};            // Link exists and is not being created
    float position[3]{};
    std::int16_t linkYaw{},cameraYaw{};
    std::uint16_t proc{0xffff},equip{0xffff};
    // acting: a sword cut, a roll, a back jump, a side hop or the wolf's
    // dash or attacks (the action phase's coverage counts their starts).
    bool attacking{},acting{},locked{},menuOpen{},eventRunning{},dialogue{},wolf{};
    // The nearest live enemy of the room within 3000 units (only while the
    // test asks for it: devConsoleWantsEnemy).
    bool enemy{};
    float enemyX{},enemyZ{},enemyDistance{};
    // Where the tick ran: the start stage, room and start point, and whether
    // a stage change is asked for (the castle-street survey's steering).
    const char* stage{""};
    int room{-1},point{-1};
    bool nextStage{};
    // The loop's logic tick count (duskNativeLogicTick) and, while the load
    // and the settle are counted per tick (devConsoleWantsArrival, P64), what
    // arrival reads, as the picture's status has it.
    std::uint32_t logicTick{};
    bool playerReady{},playScene{},transitionHeld{};
};
// The castle-street survey from the latest tick sample (the room route of
// devConsoleVirtualPad, P49): a function of the tick, like every other room
// input (docs/INVARIANTS.md I-TEST-13). The camera's forward direction comes
// from its yaw as in route::worldStick and observeTourPad (cM_ssin, cM_scos).
inline void steerCastleStreetSurvey(const TourTick& tick, unsigned phase, unsigned percent,
                                   std::int16_t& x, std::int16_t& y) {
    constexpr float toRadians = 6.28318530718f / 65536.0f;
    steerCastleStreet(tick.valid && !tick.nextStage, tick.stage, tick.room, tick.point, tick.position,
                      std::sin(float(tick.cameraYaw) * toRadians), std::cos(float(tick.cameraYaw) * toRadians),
                      phase, percent, x, y);
}
// A room case is loading (route=ticks), settling or running its phases: the
// game loop samples every tick.
bool devConsoleWantsTourTicks();
// The load and the settle of a room case, counted per tick (route=ticks,
// P64): the tick sample carries what arrival reads.
bool devConsoleWantsArrival();
bool devConsoleWantsEnemy();
unsigned devConsoleProfileCase();
void devConsoleTourTick(const TourTick&);
// The test's labels of the picture being submitted (play-frames.csv
// trailing columns through FrameTelemetryInput::harness): A/B block and
// state, view, logic ticks into the case, target lock.
struct HarnessPicture;
void devConsolePictureTags(HarnessPicture&);
// The zone the automatic test is entering: its form (0 human, 1 wolf) and,
// in the random test, the seed of its random state (0: the fixed test
// equipment). The warp and the direct boot into a resumed zone both use it.
// zone is the 1-based zone number (0 outside a test) and tour its folder:
// a full dump records both, because dump folders are numbered in order of
// capture, not by zone (a crashed zone leaves no dump and shifts the rest).
struct DevZoneLoadout {
    int form{};
    std::uint32_t seed{};
    unsigned zone{};
    const char* tour{""};
    story::Checkpoint checkpoint{};
};
struct DevStoryContext {
    const char* step{};
    const char* phase{};
    unsigned tick{};
    const story::Step* definition{};
};
DevStoryContext devConsoleStoryContext();
DevZoneLoadout devConsoleZoneLoadout();
// Whether this start draws on the second core, and when it does not, why (a
// few words): the STATS page and the test's tour.txt say it. A start on one
// core paints about as fast as the build before with two.
void devConsoleSecondCoreState(bool on,const char* why);
// Beta 03 guards R1-R3: tour.txt says the run's learned worker strikes, its game
// speed mode and its build code (build_identity.hpp).
void devConsoleWorkerStrikes(unsigned strikes);
void devConsoleRealSpeed(bool on);
struct DevZoneCaptureContext {
    DevZoneLoadout loadout;
    const char* phase{};
    const char* stage{};
    int room{}, point{}, layer{-1};
    DevStoryContext story;
    unsigned phasePicture{}; // zero-based, before the harness advances
};
DevZoneCaptureContext devConsoleZoneCaptureContext();
bool requestDevRoomGpuLists();
bool devConsoleTourVisualActive();
// The automatic test is running (any mode, from its first warp to its end).
bool devConsoleTourRunning();
bool devConsoleHeroTunicRequested();
void labelDevConsoleFrameTelemetry();
// Before the boot stage is read and before the log file is first opened.
void initializeDevConsole(const DevGameHooks&);
// A resumed or automatic test starts directly in its next zone.
bool devConsoleBootStage(BootStage& stage);
// Once per frame after hidScanInput.
void updateDevConsoleInput(std::uint32_t held,std::uint32_t down);
// True while the console or the test owns the pad: the game then receives
// only the virtual input (all zero outside a test).
bool devConsoleOwnsPad();
// The game's normal catch-up loop may read the pad more than once per picture.
void devConsolePadTick(unsigned offset, const DevGameStatus* chapterStatus = nullptr);
void devConsoleVirtualPad(std::uint32_t& keys,std::int16_t& circleX,std::int16_t& circleY,std::int16_t& cstickX,std::int16_t& cstickY);
bool devConsoleExitRequested();
// The automatic test ran its last zone: the finished screen is up. The game
// loop then only calls serviceDevConsoleHold once per display refresh (no
// logic, no drawing: the top screen keeps its last picture) until a button or
// a touch ends the hold, or its time (15 minutes; tour-options.txt hold=
// seconds, 0 none) runs out and the console is asked to power off. After a
// cancelled hold the caller resets its frame timing.
bool devConsoleHolding();
void serviceDevConsoleHold();
// Smoothed picture rate and game speed (percent of the original 30 Hz logic).
void devConsoleRates(float& fps,int& speedPercent);
// The test's profile phase wants the sparse detailed profile and its report.
bool devConsoleProfiling();
// Main owner, after the GPU frame is closed. Returns true when it spent time
// outside the game (SD writes): the caller resets its frame timing.
bool serviceDevConsole(const DevGameStatus&);
// Something else printed on the bottom screen (dump progress): repaint it.
void devConsoleRedraw();
// After the game loop: a clean exit ends a running test instead of resuming it.
void shutdownDevConsole();
// Native log ring access (main.cpp), used to keep each zone's log lines.
std::size_t nativeLogPosition();
void writeNativeLogSince(std::size_t mark,std::FILE* file);
}
