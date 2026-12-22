// DCM: a course converted for the Dreamcast by `make assets` (gt3tool dc-course, tools/gt3tool/cmd_dc.cpp) and drawn by
// src/platform/dc/dc_render.cpp. After Moon Engine's. Little-endian, as the SH-4. One file a course,
// pc/dc/crs/<label>.dcm:
//
//   dcm_header
//   textures[ntex]:  dcm_texture, then size bytes: a .dt file from KOS's pvrtex (VQ, mipmaps when square; its 32-byte
//                    header gives the PVR's texture word)
//   sets[DCM_SETS]:  dcm_set, then groups[ngroups], strips[nstrips], verts[nverts]
//
// A strip is a PVR triangle strip: vertices n, n+1, n+2 make triangle n (drawn double-sided). A group is a run of strips
// from one mesh with its bounding box, the unit of culling; its vertices are its strips' one after the other. Vertex
// colours are ARGB with 0xFF = the PS2's 0x80 (1.0).
#pragma once

#include <stdint.h>

#define DCM_MAGIC 0x32334344u // "DC32"
enum { DCM_WORLD, DCM_FAR, DCM_SKY, DCM_SETS };

typedef struct {
    uint32_t magic, ntex;
} dcm_header;

typedef struct {
    uint16_t w, h;  // powers of two, 8..256
    uint32_t tint;  // the mean colour, ARGB: drawn instead when the texture is not in VRAM
    uint32_t size;  // bytes of .dt that follow (a multiple of 32)
    uint8_t clamp;  // bit 0: u clamped, bit 1: v
    uint8_t pad[3];
} dcm_texture;

typedef struct {
    uint32_t ngroups, nstrips, nverts;
} dcm_set;

typedef struct {
    uint32_t first_strip, nstrips, first_vert, nverts;
    float lo[3], hi[3];
} dcm_group;

#define DCM_STRIP_BLEND 1u      // blended (TR list)
#define DCM_STRIP_ALPHA_TEST 2u // cut out (PT list)
#define DCM_STRIP_ADDITIVE 4u   // with DCM_STRIP_BLEND: added
#define DCM_STRIP_CULL 8u       // single-sided: back faces culled (the strip's first triangle counter-clockwise)
typedef struct {
    uint16_t len;  // vertices, >= 3
    int16_t tex;   // texture index, -1 none
    uint8_t flags; // DCM_STRIP_*
    uint8_t pad[3];
} dcm_strip;

typedef struct {
    float x, y, z, u, v;
    uint32_t argb;
} dcm_vert;
