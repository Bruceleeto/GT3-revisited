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
    unsigned fast; // of verts, by the hand-scheduled loop (dc_run.cpp)
    unsigned points; // the cars' worked out (their strips share them)
} dc_stats;

// pvr_init with the renderer's lists; 0 when it can draw.
int dc_render_init(void);
// Its headers alone, when the PVR was started elsewhere (src/platform/dc/sdl_dc.cpp).
void dc_render_setup(void);
// A converted course (pc/dc/crs/<label>.dcm) or car (pc/dc/car/<model>.dcm). Its textures go to VRAM while there is
// room; the rest are drawn in their mean colour. NULL on failure.
dc_course* dc_course_load(const char* path);
dc_course* dc_car_load(const char* path);
void dc_course_free(dc_course* c);
// Up to four lights far away, as GT3 lights a car: `dir` towards the light (world, unit).
typedef struct {
    float ambient[3];
    int n;
    float dir[4][3], diffuse[4][3], specular[4][3];
} dc_lights;
// The course's light and air (Env0).
typedef struct {
    float fog_a, fog_b, fog_rgb[3]; // visibility b + (1 - b) min(1, a / depth) towards the colour; b >= 1: none
    dc_lights lights;               // the first makes the road's sheen
    float panorama[2];              // DCM_PANORAMA's vertical scale and offset
    float shadow_rgb[3], shadow_alpha;
    float reflection;               // 0: the cars mirror nothing
} dc_env;
// A car in the world. Matrices are row-major 3 x 4 (world = m x (p, 1)), rigid.
typedef struct {
    const dc_course* model;
    int level;               // which of its models: 0 near, 1 middle, 2 far (DCM_LEVELS)
    float body[12];
    float wheel[4][12], hub[4][12], band[4][12]; // spinning, steered alone, and neither
    float ground[12];                            // on the road under it: right, up, back, the point between the wheels
    dc_lights lights;
    float reflection, lamp; // how much it mirrors (less with dirt), its brake lamps (0..1)
    int braking;            // its brake lamps lit this frame (DCM_LAMPS_ON)
    int nshadow;            // its shadows from lights (-1: no shadow at all): each a shift along the ground's x and z a metre of height, a strength
    float shadow[4][3];
} dc_placed;

// One frame: the course's sky, backdrop and scenery, and the `n` cars, as `cam` sees them.
void dc_render_frame(const dc_course* c, const dc_placed* models, int n, const dc_cam* cam, const dc_env* env, dc_stats* stats);
// The same into one list (PVR_LIST_OP_POLY, _PT_ or _TR_, not sorted by the PVR) of a frame begun elsewhere, the list open.
void dc_render_list(const dc_course* c, const dc_placed* models, int n, const dc_cam* cam, const dc_env* env, int pvr_list, dc_stats* stats);
// The frame on screen as a 640x480 PPM (after the last dc_render_frame is shown); 0 when written.
int dc_render_shot(const char* path);
// A chase camera behind a car: `pos`, and `rot` row-major (world = rot x car; the car's nose towards -z).
void dc_chase_cam(const float pos[3], const float rot[9], dc_cam* cam);

}
