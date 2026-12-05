#pragma once

#include <cstdint>

namespace dusk::game_clock {

// Amount of time that a simulation tick advances
constexpr float kSimPeriod = 1.0f / 30.0f;
constexpr float kUiMaximumDt = 0.05f;
constexpr float kUiInitialDt = 1.0f / 60.0f;

float original_frames();

struct FrameTiming {
    // Amount of time elapsed in seconds since the last advance
    float dt = 0;
    // Whether interpolation is active
    bool interpolating = false;
    // Run simulation and presentation separately (for interpolation or time scaling)
    bool separatePresentation = false;
    // Number of simulation ticks to run
    int numSimTicks = 0;
    // Changes whenever presentation history must be discarded and re-anchored.
    uint64_t presentationEpoch = 0;
};
extern FrameTiming g_frameTiming;

void initialize();
void reset();
const FrameTiming& advance();
void begin_sim_tick();
void commit_sim_tick();
float sample_interpolation_step();

bool is_sim_frame();
bool is_presentation_frame();

double sample_time();
float consume_interval(double& lastSample);

// Sets the effective simulation rate through the game clock time scale.
void set_sim_rate(float hz);
float get_sim_rate();

// 3DS: number of original ticks the picture being drawn or painted stands
// for (a slow frame runs several logic ticks per picture). Frame-scaled
// draw-time animations (original_frames) advance by it; 1 outside those phases.
void set_presentation_frames(float frames);
float presentation_frames();

// 3DS (P56): the frames of this picture alone. set_presentation_frames sets
// both; they differ only in a HUD pass drawn after pictures its tape replayed
// (m_Do_graphic.cpp, P37), where presentation_frames() also counts theirs.
// Draw-time state the replayed pictures stepped themselves (P56) advances by
// picture_frames() there. P60: a paint sets it to 1 (f_pc_manager.cpp): that
// state is stepped once per logic tick, the paint's own tick here and the
// ticks that skip their paint by dMeter2Draw_hudTickStep.
void set_picture_frames(float frames);
float picture_frames();

// Sets presentation_frames() for a scope, picture_frames() kept.
class PresentationFramesScope {
public:
    explicit PresentationFramesScope(float frames)
        : m_presentation(presentation_frames()), m_picture(picture_frames()) {
        set_presentation_frames(frames);
        set_picture_frames(m_picture);
    }
    ~PresentationFramesScope() {
        set_presentation_frames(m_presentation);
        set_picture_frames(m_picture);
    }
    PresentationFramesScope(const PresentationFramesScope&) = delete;
    PresentationFramesScope& operator=(const PresentationFramesScope&) = delete;

private:
    float m_presentation;
    float m_picture;
};

}  // namespace dusk::game_clock
