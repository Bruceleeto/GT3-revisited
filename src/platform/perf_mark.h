#pragma once

// Where a frame's time goes, for the Dreamcast's on-screen profiler (platform/dc/dc_prof.cpp): PERF_MARK(PM_HUD) counts
// the rest of its block under "hud". Marks nest and each counts only its own time. Nothing on the PC; on the Dreamcast
// two tests of a flag while the profiler is hidden.

namespace gt3r::platform {

enum PerfMark {
    PM_UPDATE,    // the screen's update but the below
    PM_STEP,      // a race step but its physics
    PM_PHYSICS,   // the physics but the three below
    PM_DRIVERS,   // the drivers, engines, tyres (tick_until_collision)
    PM_WALLS,     // cars against walls and each other
    PM_CHASSIS,   // the road under the wheels, the bodies (tick_after_collision)
    PM_SCENE,     // the screen's drawing but the below
    PM_VIEW,      // the race's cars and lights gathered for the renderer
    PM_HUD,       // but the below
    PM_DIALS,     // its meters, lamps and gear
    PM_WAIT,      // for the PVR to be done with the last frame
    PM_LISTS,     // the frame's lists but the below
    PM_SKY,       // the sky and the far scenery
    PM_TRACK,
    PM_SHINE,     // the road's shine
    PM_IN_VIEW,   // which groups are in view
    PM_CARS,
    PM_SHADOWS,
    PM_2D,        // the 2D's vertices to the PVR
    PM_TEXTURES,  // the 2D's textures into VRAM
    PM_PROFILER,
    PM_COUNT
};

#ifdef _arch_dreamcast
extern bool perf_on; // changes between frames only
void perf_push(PerfMark m);
void perf_pop();
class PerfScope {
public:
    explicit PerfScope(PerfMark m) : on_(perf_on) {
        if (on_) perf_push(m);
    }
    ~PerfScope() {
        if (on_) perf_pop();
    }
    PerfScope(const PerfScope&) = delete;
    PerfScope& operator=(const PerfScope&) = delete;

private:
    const bool on_;
};
#define PERF_MARK_CAT2(a, b) a##b
#define PERF_MARK_CAT(a, b) PERF_MARK_CAT2(a, b)
#define PERF_MARK(m) const ::gt3r::platform::PerfScope PERF_MARK_CAT(perf_mark_, __LINE__)(::gt3r::platform::m)
#else
#define PERF_MARK(m) static_cast<void>(0)
#endif

} // namespace gt3r::platform
