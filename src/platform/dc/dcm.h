// DCM: a course converted for the Dreamcast by `make assets` (gt3tool dc-course, tools/gt3tool/cmd_dc.cpp) and drawn by
// src/platform/dc/dc_render.cpp. After Moon Engine's. Little-endian, as the SH-4. One file a course,
// pc/dc/crs/<label>.dcm:
//
//   dcm_header
//   textures[ntex]:  dcm_texture, then size bytes: a .dt file from KOS's pvrtex (VQ, mipmaps when square; its 32-byte
//                    header gives the PVR's texture word)
//   probes[nprobes]: dcm_probe (a course's reflection maps)
//   materials[nmats]: dcm_material
//   vis:             a course's Vls0 as on the disc (formats/course/visibility.h), vis bytes: the nodes in view from where
//                    the camera is; dcm_see in front of it
//   sets[DCM_SETS]:  (a car's: DCM_LEVELS times, GT3's models of it for near, middle and far, its brakes in the first alone)
//                    dcm_set, then groups[ngroups], strips[nstrips], verts[nverts], and with `normals` int8_t[nverts][4]
//                    (x y z in 1/127, 0)
//
// A strip is a PVR triangle strip: vertices n, n+1, n+2 make triangle n. A group is a run of strips from one mesh with its
// bounding box, the unit of culling; its vertices are its strips' one after the other. Vertex colours are ARGB with 0xFF =
// the PS2's 0x80 (1.0).
#pragma once

#include <stdint.h>

#define DCM_MAGIC 0x34334344u // "DC34"
// A course's sets: its scenery, backdrop, sky, and the passes that shine on the scenery (road sheen, reflecting glass). A
// car's: its body (DCM_WORLD), four wheels that spin (their hub at 0 0 0), what is in each and does not (rotor and
// caliper), each arch's shade, its shadows from the light and from above, and what
// of its body is only there off the brakes and on them. The wheels in GT3's order: FL FR RL RR.
enum {
    DCM_WORLD, DCM_FAR, DCM_SKY, DCM_SHINE,
    DCM_WHEEL, DCM_BRAKE = DCM_WHEEL + 4, DCM_BAND = DCM_BRAKE + 4,
    DCM_SHADOW = DCM_BAND + 4, DCM_CONTACT, DCM_LAMPS_OFF, DCM_LAMPS_ON, DCM_SETS
};
#define DCM_LEVELS 3

typedef struct {
    uint32_t magic, ntex, nprobes, nmats, vis;
} dcm_header;

// What a car at `pos` reflects: the course's reflection scenery drawn around it, texture `tex`. World direction d (unit, y
// up) is at 0.5 + DCM_ENV_SCALE / 2 * (d.x, d.z) / (1 + d.y) of it, never further than its rim (Moon Engine's map).
#define DCM_ENV_SCALE 0.7f
typedef struct {
    float pos[3];
    int32_t tex;
} dcm_probe;

// What the drawing works a strip's colours out from (scene::Material and the environment rows of scene::Primitive)
typedef struct {
    float ambient[3], diffuse[3], specular[3], emission[3], lamp[3];
    float scale, shininess;
    float c0[3], c1[3];        // reflections: the colour x c0 + c1 min(V.N, 0)
    float point[3], has_point; // DCM_PANORAMA
} dcm_material;

typedef struct {
    uint16_t w, h;  // powers of two, 8..256
    uint32_t tint;  // the mean colour, ARGB: drawn instead when the texture is not in VRAM
    uint32_t size;  // bytes of .dt that follow (a multiple of 32)
    uint8_t clamp;  // bit 0: u clamped, bit 1: v
    uint8_t pad[3];
} dcm_texture;

typedef struct {
    uint32_t ngroups, nstrips, nverts, normals;
} dcm_set;

typedef struct {
    uint32_t first_strip, nstrips, first_vert, nverts;
    float lo[3], hi[3];
    uint32_t node; // the course's scenery node it is of (dcm_header::vis)
} dcm_group;

// In front of the Vls0 in dcm_header::vis when `gt3tool dc-see` has been over the course: which groups show from where. Its
// scenery's groups are cut small, and the PC's graphics card looked for them from all over the road. dcm_see, then
// dcm_see_step[nsteps] down the road's middle, then `words` words a step: a bit each for the groups of DCM_WORLD, then those
// of DCM_SHINE. For an eye over the road there, up to DCM_SEE_HIGH; the Vls0 (at `vls`) is for any other.
#define DCM_SEE_MAGIC 0x31454553u // "SEE1"
#define DCM_SEE_LOW 0.3f
#define DCM_SEE_HIGH 3.5f
typedef struct {
    uint32_t magic, vls, nsteps, words, nworld, nshine;
} dcm_see;
typedef struct {
    float p[3], d[2];  // on the road; the way it goes (x z, unit)
    float left, right; // metres of road to each side
} dcm_see_step;

#define DCM_STRIP_BLEND 1u      // blended (TR list)
#define DCM_STRIP_ALPHA_TEST 2u // cut out (PT list)
#define DCM_STRIP_ADDITIVE 4u   // with DCM_STRIP_BLEND: added
#define DCM_STRIP_CULL 8u       // single-sided: back faces culled (the strip's first triangle counter-clockwise)
#define DCM_STRIP_SUM 16u       // with DCM_STRIP_BLEND: added as it is, its colour already x its alpha
enum {
    DCM_PRELIT,   // the vertex colour
    DCM_LIT,      // lit by the car's lights (GT3's car light kernel)
    DCM_SHEEN,    // the first light's glint seen from above the camera (GTM1 chunk kind 4: roads), x the vertex alpha
    DCM_REFLECT,  // the nearest dcm_probe's map mirrored in it, x the vertex alpha (its texture is the map)
    DCM_SPHERE,   // its own texture as a sphere map (chunk kind 2)
    DCM_PANORAMA, // its own texture as a panorama (chunk kind 3)
    DCM_SHADE     // a car's shadow: the course's shadow colour, x the vertex alpha
};
typedef struct {
    uint16_t len;  // vertices, >= 3
    int16_t tex;   // texture index, -1 none
    uint8_t flags; // DCM_STRIP_*
    uint8_t mode;  // DCM_PRELIT..: how the drawing colours it
    uint16_t mat;  // its dcm_material (not DCM_PRELIT, DCM_SHADE)
} dcm_strip;

typedef struct {
    float x, y, z, u, v;
    uint32_t argb;
} dcm_vert;
