// The Dreamcast renderer: a converted course (dcm.h) drawn through KOS's pvr API. After Moon Engine's. make dcsim has
// stand-ins that draw nothing (src/platform/dcsim/dcsim.c).
#pragma once

extern "C" {

typedef struct dc_course dc_course;

// A camera: the eye, its right, up and forward axes (world, y up), the focal length in pixels of the 640x480 screen.
typedef struct {
    float eye[3], r[3], u[3], f[3];
    float focal;
} dc_cam;

typedef struct {
    unsigned groups, strips, verts, tex_kb, tex_missing;
} dc_stats;

// pvr_init with the renderer's lists; 0 when it can draw.
int dc_render_init(void);
// A converted course (pc/dc/crs/<label>.dcm) or car (pc/dc/car/<model>.dcm). Its textures go to VRAM while there is
// room; the rest are drawn in their mean colour. NULL on failure.
dc_course* dc_course_load(const char* path);
void dc_course_free(dc_course* c);
// A model placed in the world: `pos`, and `rot` row-major (world = rot x model + pos).
typedef struct {
    const dc_course* model;
    float pos[3], rot[9];
} dc_placed;

// One frame: the course's sky, backdrop and scenery, and the `n` models (their scenery set), as `cam` sees them.
void dc_render_frame(const dc_course* c, const dc_placed* models, int n, const dc_cam* cam, dc_stats* stats);
// A chase camera behind a car: `pos`, and `rot` row-major (world = rot x car; the car's nose towards -z).
void dc_chase_cam(const float pos[3], const float rot[9], dc_cam* cam);

}
