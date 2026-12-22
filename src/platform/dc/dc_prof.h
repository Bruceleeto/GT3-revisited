// The on-screen profiler, after Moon Engine's (dc_prof.c, itself iortcw's after SHAR's): down on the d-pad twice, quickly,
// shows and hides it (GT3R_PROF=1 in pc/dc/args.txt: shown from the start). The frame rate and a graph of the last frames,
// where a frame's time goes (platform/perf_mark.h), what it draws, main RAM and VRAM, averaged over half a second. Only the
// game's own thread is timed, and only while it is shown. The clock is KOS's timer (Flycast has no performance counters).
#pragma once

struct dc_prof_counts {
    unsigned verts_3d, verts_fast; // sent, and those of them by the hand-scheduled loop (dc_run.cpp)
    unsigned points; // the cars', worked out
    unsigned strips, groups, verts_2d, batches_2d, steps, tex_loads;
};
extern dc_prof_counts dc_prof_count; // since the start

void dc_prof_init();  // after pvr_init, before anything else takes VRAM
void dc_prof_draw();  // into the open translucent list, its last
void dc_prof_frame(); // a frame's end
void dc_prof_toggle();
