// The Dreamcast renderer: a converted course (dcm.h) drawn through KOS's pvr API. After Moon Engine's. make dcsim has
// stand-ins that draw nothing (src/platform/dcsim/dcsim.c).
#pragma once

extern "C" {

typedef struct dc_course dc_course;

// A camera: the eye, its right, up and forward axes (world, y up), the focal length in pixels of the 640x480 screen, and
// where on it the view's centre is (0: the screen's, 320 x 240).
typedef struct {
    float eye[3], r[3], u[3], f[3];
    float focal;
    float cx, cy;
} dc_cam;

typedef struct {
    unsigned groups, strips, verts, tex_kb, tex_missing;
} dc_stats;

// pvr_init with the renderer's lists; 0 when it can draw.
int dc_render_init(void);
// Its headers alone, when the PVR was started elsewhere (src/platform/dc/sdl_dc.cpp).
void dc_render_setup(void);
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
// The same into one list (PVR_LIST_OP_POLY, _PT_ or _TR_) of a frame begun elsewhere, the list open.
void dc_render_list(const dc_course* c, const dc_placed* models, int n, const dc_cam* cam, int pvr_list, dc_stats* stats);
// The frame on screen as a 640x480 PPM (after the last dc_render_frame is shown); 0 when written.
int dc_render_shot(const char* path);
// A chase camera behind a car: `pos`, and `rot` row-major (world = rot x car; the car's nose towards -z).
void dc_chase_cam(const float pos[3], const float rot[9], dc_cam* cam);

}
