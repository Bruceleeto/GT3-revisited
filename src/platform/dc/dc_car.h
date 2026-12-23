// A car's points worked out and its strips sent (dc_car.cpp): the hot loops of dc_render.cpp's draw_points.
#pragma once

#include <stdint.h>

struct dc_point {
    uint16_t p[3];  // a place in its group's grid
    uint8_t c[4];   // DCM_PRELIT, DCM_SHADE: its colour (b g r a); else its normal in 1/127, and alpha
};

struct alignas(32) dc_cv { // a vertex worked out, as the PVR has it
    float w;               // (where the PVR's command goes)
    float x, y, z, u, v;
    uint32_t argb;
    uint32_t oc; // the offset colour; before the near plane's cut its outcodes: 1 left, 2 right, 4 top, 8 bottom, 16 near, 32 past the guard band
};

struct dc_corner {
    int16_t uv[2];  // in steps of the group's; DCM_REFLECT: [0] how much it mirrors, 0..255
    uint16_t point; // of its block, x 32 (its dc_cv's offset); bit 0: its strip ends here
};

struct dc_car_lamp { // a light, for normals in 1/127
    float dir[3], half[3];
};

struct dc_car_glass { // what a reflection is made of
    float twice; // -2 over the square of the normal's length in the eye's frame
    float edge, full; // the colour: full + edge x (vn - |vn|), vn how squarely the ray meets the surface (in that frame)
    float a1, a0, t0; // the ray's squeeze (DCM_REFLECT)
};

extern "C" {
// The matrix unit: the fog's alpha (0..255, below 0 none), x, y and 1 x the depth in its rows. `ds`: the depth's scale.
void dc_car_place(const dc_point* v, dc_cv* o, unsigned n, const float* ds);
void dc_car_place_fogged(const dc_point* v, dc_cv* o, unsigned n, const float* ds);
// The matrix unit: a colour from (2 x diffuse, (2 x shine)^8 or ^16, 0, 1). None below 0; dc_car_light's none over 255 either.
void dc_car_light(const dc_point* v, dc_cv* o, unsigned n, const dc_car_lamp* k);
void dc_car_light_sat(const dc_point* v, dc_cv* o, unsigned n, const dc_car_lamp* k);
void dc_car_light_8(const dc_point* v, dc_cv* o, unsigned n, const dc_car_lamp* k);
void dc_car_light_16(const dc_point* v, dc_cv* o, unsigned n, const dc_car_lamp* k);
// The matrix unit: the grid to the eye's frame, its last row 0. A grey, and the ray squeezed in u, v, w; then with the matrix
// unit the map's frame (x and z x half the map's scale, 1 + y between them), the place on the map in u, v.
void dc_car_mirror(const dc_point* v, dc_cv* o, unsigned n, const dc_car_glass* k);
void dc_car_mirror_map(dc_cv* o, unsigned n);
#ifdef __sh__
struct dc_sending { float uvs; const dc_cv* points; };
struct dc_sending_mirror { uint32_t share; const dc_cv* points; }; // share: of the corners' alpha, x 2^24, that at most
// `n` corners to the store queues; `sq`: pvr_dr_addr, returns the new one.
uint32_t dc_car_send(uint32_t sq, const dc_corner* q, unsigned n, const dc_sending* k);
uint32_t dc_car_send_mirror(uint32_t sq, const dc_corner* q, unsigned n, const dc_sending_mirror* k);
#endif
}
