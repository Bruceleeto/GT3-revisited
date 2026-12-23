// The loops a car's points and vertices go through (dc_render.cpp's draw_points), by hand, and the same in C++ for the PC.
// Their order comes from a search on Optimizer's SH-4 pipeline model; the cycles a point there are by each. Each does the
// first instructions of the next point ahead, so it reads one past the last. The machine code was checked against the C++ in
// an interpreter (qemu-sh4 has no fsrra).
//
// The matrix unit does most: a place; a normal's light and shine together make a colour (columns: diffuse, specular, -, base);
// a view ray and a normal go to the eye's frame, where the reflected ray is one step away; that ray to its place on the map.
#include "dc_car.h"

#include <cmath>
#include <sh4zam/shz_sh4zam.h>

#ifndef __sh__
extern "C" {

static inline shz_vec4_t at(const dc_point* v) {
    return shz_xmtrx_transform_vec4(shz_vec4_init(float(v->p[0]), float(v->p[1]), float(v->p[2]), 1));
}
static inline float side(const dc_point* v, int k) { return float(int8_t(v->c[k])); }

static void place(const dc_point* v, dc_cv* o, unsigned n, const float* ds, bool fogged) {
    for (; n; --n, ++v, ++o) {
        const shz_vec4_t p = at(v);
        const float iz = shz_invf_fsrra(p.w), f = p.x * iz;
        o->x = p.y * iz, o->y = p.z * iz, o->z = iz * *ds;
        o->oc = fogged && f > 0 ? uint32_t(int(f)) << 24 : 0;
    }
}
void dc_car_place(const dc_point* v, dc_cv* o, unsigned n, const float* ds) { place(v, o, n, ds, false); }
void dc_car_place_fogged(const dc_point* v, dc_cv* o, unsigned n, const float* ds) { place(v, o, n, ds, true); }

static void light(const dc_point* v, dc_cv* o, unsigned n, const dc_car_lamp* k, int squares) {
    for (; n; --n, ++v, ++o) {
        const float x = side(v, 0), y = side(v, 1), z = side(v, 2);
        float d = shz_dot6f(x, y, z, k->dir[0], k->dir[1], k->dir[2]), h = 0;
        d += std::fabs(d);
        if (squares) h = shz_dot6f(x, y, z, k->half[0], k->half[1], k->half[2]), h += std::fabs(h);
        for (int i = 0; i < squares; ++i) h *= h;
        const shz_vec4_t c = shz_xmtrx_transform_vec4(shz_vec4_init(d, h, 0, 1));
        const auto byte = [](float f) { return f >= 255 ? 255u : uint32_t(int(f)); };
        o->argb = uint32_t(v->c[3]) << 24 | byte(c.x) << 16 | byte(c.y) << 8 | byte(c.z);
    }
}
void dc_car_light(const dc_point* v, dc_cv* o, unsigned n, const dc_car_lamp* k) { light(v, o, n, k, 0); }
void dc_car_light_sat(const dc_point* v, dc_cv* o, unsigned n, const dc_car_lamp* k) { light(v, o, n, k, 0); }
void dc_car_light_8(const dc_point* v, dc_cv* o, unsigned n, const dc_car_lamp* k) { light(v, o, n, k, 3); }
void dc_car_light_16(const dc_point* v, dc_cv* o, unsigned n, const dc_car_lamp* k) { light(v, o, n, k, 4); }

void dc_car_mirror(const dc_point* v, dc_cv* o, unsigned n, const dc_car_glass* k) {
    for (; n; --n, ++v, ++o) {
        shz_vec4_t e = at(v);
        const shz_vec4_t m = shz_xmtrx_transform_vec4(shz_vec4_init(side(v, 0), side(v, 1), side(v, 2), 0));
        const float one = shz_inv_sqrtf_fsrra(shz_dot6f(e.x, e.y, e.z, e.x, e.y, e.z));
        e.x *= one, e.y *= one, e.z *= one;
        const float vn = shz_dot6f(e.x, e.y, e.z, m.x, m.y, m.z), two = vn * k->twice;
        e.x += two * m.x, e.y += two * m.y, e.z += two * m.z;
        o->argb = uint32_t(int((vn - std::fabs(vn)) * k->edge + k->full)) * 0x10101u;
        const float t = e.z + k->t0, a = k->a0 + k->a1 * t, g = a * shz_inv_sqrtf_fsrra(a * t);
        o->u = e.x * g, o->v = e.y * g, o->w = e.z;
    }
}
void dc_car_mirror_map(dc_cv* o, unsigned n) {
    for (; n; --n, ++o) {
        const shz_vec4_t p = shz_xmtrx_transform_vec4(shz_vec4_init(o->u, o->v, o->w, 1));
        const float h = shz_invf_fsrra(p.y);
        float x = p.x * h, y = p.z * h;
        const float far2 = x * x + y * y;
        if (far2 > 0.24f) {
            const float rim = 0.49f * shz_inv_sqrtf_fsrra(far2);
            x *= rim, y *= rim;
        }
        o->u = 0.5f + x, o->v = 0.5f + y;
    }
}
}
#else
asm(R"(
    .section .text.dc_car, "ax"
.macro ENTER name
    .align  5
    .global \name
\name:
    mov.l   r8, @-r15
    mov.l   r9, @-r15
    mov.l   r10, @-r15
    mov.l   r11, @-r15
    mov.l   r12, @-r15
    mov.l   r13, @-r15
    mov.l   r14, @-r15
    fmov.s  fr12, @-r15
    fmov.s  fr13, @-r15
    fmov.s  fr14, @-r15
    fmov.s  fr15, @-r15
.endm
.macro LEAVE
    fmov.s  @r15+, fr15
    fmov.s  @r15+, fr14
    fmov.s  @r15+, fr13
    fmov.s  @r15+, fr12
    mov.l   @r15+, r14
    mov.l   @r15+, r13
    mov.l   @r15+, r12
    mov.l   @r15+, r11
    mov.l   @r15+, r10
    mov.l   @r15+, r9
    rts
    mov.l   @r15+, r8
.endm
.macro SATURATE         ! r0..r2 at 255 (r14) at most; r8, T free
9:  cmp/gt  r14, r0
    bf      7f
    mov     r14, r0
7:  cmp/gt  r14, r1
    bf      7f
    mov     r14, r1
7:  cmp/gt  r14, r2
    bf      7f
    mov     r14, r2
7:  bra     8b
    nop
.endm
.macro SENDING          ! r4: past the store queue's half being filled; r12..r14 a command, 28, a point's offset
    mov     r4, r0
    xor     #32, r0
    mov     r0, r4
    add     #32, r4
    mov     r5, r11
    add     #64, r11
    mov     #-32, r12
    shll16  r12
    shll8   r12
    mov     #28, r13
    mov     #0x7f, r14
    shll8   r14
    add     #0x70, r14
    add     #0x70, r14      ! 0x7fe0
.endm
.macro SENT
    add     #-64, r4
    mov     r4, r0
    and     #32, r0         ! which half was last
    mov     r0, r1
    mov     #-32, r0
    shll16  r0
    shll8   r0              ! 0xe0000000
    or      r1, r0
.endm

! 22 cycles
    ENTER   _dc_car_place
    fmov.s  @r7, fr15
    add     #16, r5
    mov     #0, r3
    mov     r4, r7
    add     #50, r7
    fschg
    mov.w   @r4+, r0
    mov.w   @r4+, r1
    mov.w   @r4+, r2
    extu.w  r0, r0
    extu.w  r1, r1
    extu.w  r2, r2
    lds     r0, fpul
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    fldi1   fr7
    add     #4, r4
    add     #10, r7
    pref    @r7
    ftrv    xmtrx, fv4
    .align  5
1:
    mov.w   @r4+, r0
    mov.w   @r4+, r1
    dt      r6
    extu.w  r0, r0
    extu.w  r1, r1
    fmov    dr6, dr10
    fmul    fr11, fr11
    fsrra   fr11
    fldi1   fr7
    mov.w   @r4+, r2
    add     #4, r4
    fmov    dr4, dr8
    lds     r0, fpul
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    extu.w  r2, r2
    fmul    fr11, fr9
    fmul    fr11, fr10
    fmul    fr15, fr11
    lds     r2, fpul
    float   fpul, fr6
    fmov    dr10, @-r5
    add     #10, r7
    ftrv    xmtrx, fv4
    fmov    dr8, @-r5
    mov.l   r3, @(28, r5)
    add     #48, r5
    bf.s    1b
    pref    @r7
    fschg
    LEAVE

! 32 cycles
    ENTER   _dc_car_place_fogged
    fmov.s  @r7, fr15
    add     #16, r5
    mov     r4, r7
    add     #50, r7
    fschg
    mov.w   @r4+, r0
    mov.w   @r4+, r1
    mov.w   @r4+, r2
    extu.w  r0, r0
    extu.w  r1, r1
    extu.w  r2, r2
    lds     r0, fpul
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    fldi1   fr7
    add     #4, r4
    add     #10, r7
    pref    @r7
    ftrv    xmtrx, fv4
    .align  5
1:
    fmov    dr4, dr8
    fmov    dr6, dr10
    fmul    fr11, fr11
    fsrra   fr11
    fmul    fr11, fr10
    mov.w   @r4+, r0
    fmul    fr11, fr8
    mov.w   @r4+, r1
    mov.w   @r4+, r2
    fmul    fr11, fr9
    fmul    fr15, fr11
    extu.w  r0, r0
    ftrc    fr8, fpul
    sts     fpul, r3
    extu.w  r2, r2
    lds     r0, fpul
    extu.w  r1, r1
    fmov    dr10, @-r5
    cmp/pz  r3
    movt    r8
    float   fpul, fr4
    lds     r1, fpul
    neg     r8, r8
    and     r8, r3
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    fldi1   fr7
    ftrv    xmtrx, fv4
    add     #10, r7
    pref    @r7
    shll16  r3
    shll8   r3
    add     #4, r4
    fmov    dr8, @-r5
    dt      r6
    mov.l   r3, @(28, r5)
    bf.s    1b
    add     #48, r5
    fschg
    LEAVE

! 27 cycles
    ENTER   _dc_car_light
    fmov.s  @r7+, fr0
    fmov.s  @r7+, fr1
    fmov.s  @r7+, fr2
    fldi0   fr3
    add     #24, r5
    add     #6, r4
    mov     #0, r14
    not     r14, r14
    extu.b  r14, r14
    mov.b   @r4+, r0
    mov.b   @r4+, r1
    mov.b   @r4+, r2
    lds     r0, fpul
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    mov.b   @r4+, r9
    add     #6, r4
    .align  5
1:
    fldi0   fr9
    fipr    fv0, fv4
    fldi1   fr11
    mov     r9, r3
    fldi0   fr10
    fmov    fr7, fr8
    fabs    fr8
    fadd    fr7, fr8
    shll8   r3
    ftrv    xmtrx, fv8
    ftrc    fr8, fpul
    sts     fpul, r0
    ftrc    fr9, fpul
    sts     fpul, r1
    dt      r6
    ftrc    fr10, fpul
    or      r0, r3
    mov.b   @r4+, r0
    shll8   r3
    sts     fpul, r2
    lds     r0, fpul
    or      r1, r3
    mov.b   @r4+, r1
    shll8   r3
    or      r2, r3
    mov.b   @r4+, r2
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    mov.b   @r4+, r9
    add     #6, r4
    mov.l   r3, @r5
    bf.s    1b
    add     #32, r5
    LEAVE

! 31 cycles
    ENTER   _dc_car_light_sat
    fmov.s  @r7+, fr0
    fmov.s  @r7+, fr1
    fmov.s  @r7+, fr2
    fldi0   fr3
    add     #24, r5
    add     #6, r4
    mov     #0, r14
    not     r14, r14
    extu.b  r14, r14
    mov.b   @r4+, r0
    mov.b   @r4+, r1
    mov.b   @r4+, r2
    lds     r0, fpul
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    mov.b   @r4+, r9
    add     #6, r4
    .align  5
1:
    fipr    fv0, fv4
    fldi0   fr9
    fldi0   fr10
    fldi1   fr11
    fmov    fr7, fr8
    mov     r9, r3
    fabs    fr8
    fadd    fr7, fr8
    ftrv    xmtrx, fv8
    ftrc    fr8, fpul
    sts     fpul, r0
    ftrc    fr9, fpul
    sts     fpul, r1
    ftrc    fr10, fpul
    sts     fpul, r2
    shll8   r3
    mov     r0, r8
    or      r1, r8
    or      r2, r8
    cmp/gt  r14, r8
    bt      9f
8:
    or      r0, r3
    mov.b   @r4+, r0
    shll8   r3
    or      r1, r3
    mov.b   @r4+, r1
    lds     r0, fpul
    shll8   r3
    or      r2, r3
    mov.b   @r4+, r2
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    dt      r6
    mov.l   r3, @r5
    add     #32, r5
    mov.b   @r4+, r9
    bf.s    1b
    add     #6, r4
    LEAVE
    SATURATE

! 46 cycles
    ENTER   _dc_car_light_8
    fmov.s  @r7+, fr0
    fmov.s  @r7+, fr1
    fmov.s  @r7+, fr2
    fldi0   fr3
    fmov.s  @r7+, fr12
    fmov.s  @r7+, fr13
    fmov.s  @r7+, fr14
    fldi0   fr15
    add     #24, r5
    add     #6, r4
    mov     #0, r14
    not     r14, r14
    extu.b  r14, r14
    mov.b   @r4+, r0
    mov.b   @r4+, r1
    mov.b   @r4+, r2
    lds     r0, fpul
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    mov.b   @r4+, r9
    add     #6, r4
    fipr    fv0, fv4
    .align  5
1:
    mov     r9, r3
    fldi1   fr11
    fmov    fr7, fr8
    fabs    fr8
    fadd    fr7, fr8
    fipr    fv12, fv4
    fmov    fr7, fr9
    fabs    fr9
    fadd    fr7, fr9
    fmul    fr9, fr9
    fmul    fr9, fr9
    fmul    fr9, fr9
    fldi0   fr10
    ftrv    xmtrx, fv8
    ftrc    fr8, fpul
    sts     fpul, r0
    ftrc    fr9, fpul
    sts     fpul, r1
    ftrc    fr10, fpul
    sts     fpul, r2
    mov     r0, r8
    shll8   r3
    or      r1, r8
    or      r2, r8
    cmp/gt  r14, r8
    bt      9f
8:
    or      r0, r3
    shll8   r3
    mov.b   @r4+, r0
    or      r1, r3
    mov.b   @r4+, r1
    shll8   r3
    lds     r0, fpul
    or      r2, r3
    mov.b   @r4+, r2
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    mov.l   r3, @r5
    add     #32, r5
    mov.b   @r4+, r9
    dt      r6
    fipr    fv0, fv4
    bf.s    1b
    add     #6, r4
    LEAVE
    SATURATE

! 49 cycles
    ENTER   _dc_car_light_16
    fmov.s  @r7+, fr0
    fmov.s  @r7+, fr1
    fmov.s  @r7+, fr2
    fldi0   fr3
    fmov.s  @r7+, fr12
    fmov.s  @r7+, fr13
    fmov.s  @r7+, fr14
    fldi0   fr15
    add     #24, r5
    add     #6, r4
    mov     #0, r14
    not     r14, r14
    extu.b  r14, r14
    mov.b   @r4+, r0
    mov.b   @r4+, r1
    mov.b   @r4+, r2
    lds     r0, fpul
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    mov.b   @r4+, r9
    add     #6, r4
    .align  5
1:
    fipr    fv0, fv4
    fmov    fr7, fr8
    fabs    fr8
    fadd    fr7, fr8
    fipr    fv12, fv4
    fmov    fr7, fr9
    fabs    fr9
    fadd    fr7, fr9
    fmul    fr9, fr9
    fmul    fr9, fr9
    fmul    fr9, fr9
    fldi0   fr10
    fmul    fr9, fr9
    fldi1   fr11
    ftrv    xmtrx, fv8
    ftrc    fr8, fpul
    sts     fpul, r0
    ftrc    fr9, fpul
    sts     fpul, r1
    ftrc    fr10, fpul
    sts     fpul, r2
    mov     r0, r8
    or      r1, r8
    or      r2, r8
    mov     r9, r3
    shll8   r3
    cmp/gt  r14, r8
    bt      9f
8:
    or      r0, r3
    mov.b   @r4+, r0
    shll8   r3
    or      r1, r3
    mov.b   @r4+, r1
    lds     r0, fpul
    shll8   r3
    or      r2, r3
    mov.b   @r4+, r2
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    dt      r6
    mov.l   r3, @r5
    add     #32, r5
    mov.b   @r4+, r9
    bf.s    1b
    add     #6, r4
    LEAVE
    SATURATE

! 74 cycles
    ENTER   _dc_car_mirror
    fmov.s  @r7+, fr12
    fmov.s  @r7+, fr13
    fmov.s  @r7+, fr14
    fmov.s  @r7+, fr15
    fmov.s  @r7+, fr2
    fmov.s  @r7+, fr3
    mov     r5, r8
    add     #24, r8
    mov     #1, r14
    shll8   r14
    add     #1, r14
    shll8   r14
    add     #1, r14         ! 0x10101
    mov     r4, r7
    add     #50, r7
    mov.w   @r4+, r0
    mov.w   @r4+, r1
    mov.w   @r4+, r2
    extu.w  r0, r0
    extu.w  r1, r1
    extu.w  r2, r2
    lds     r0, fpul
    float   fpul, fr4
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    fldi1   fr7
    mov.b   @r4+, r0
    mov.b   @r4+, r1
    mov.b   @r4+, r2
    add     #1, r4
    lds     r0, fpul
    float   fpul, fr8
    lds     r1, fpul
    float   fpul, fr9
    lds     r2, fpul
    float   fpul, fr10
    fldi0   fr11
    add     #10, r7
    pref    @r7
    ftrv    xmtrx, fv4
    .align  5
1:
    fipr    fv4, fv4
    ftrv    xmtrx, fv8
    fsrra   fr7
    fmul    fr7, fr6
    fmul    fr7, fr5
    add     #10, r7
    fmul    fr7, fr4
    fipr    fv4, fv8
    fmov    fr11, fr0
    fmov    fr11, fr1
    fmul    fr12, fr0
    fabs    fr1
    fsub    fr1, fr11
    fmac    fr0, fr9, fr5
    fmul    fr13, fr11
    fmac    fr0, fr10, fr6
    fadd    fr14, fr11
    fmov    fr6, fr1
    fadd    fr3, fr1
    ftrc    fr11, fpul
    mov.w   @r4+, r0
    fmac    fr0, fr8, fr4
    sts     fpul, r3
    fmov    fr1, fr0
    fmul    fr15, fr0
    fadd    fr2, fr0
    fmul    fr0, fr1
    fsrra   fr1
    extu.w  r0, r0
    mul.l   r3, r14
    sts     macl, r3
    mov.w   @r4+, r1
    fmul    fr0, fr1
    fmul    fr1, fr5
    mov.l   r3, @(24, r5)
    fmov.s  fr6, @r5
    add     #32, r5
    dt      r6
    mov.w   @r4+, r2
    fmul    fr1, fr4
    lds     r0, fpul
    fmov.s  fr5, @-r8
    fmov.s  fr4, @-r8
    float   fpul, fr4
    add     #40, r8
    fldi1   fr7
    mov.b   @r4+, r0
    extu.w  r1, r1
    extu.w  r2, r2
    lds     r1, fpul
    float   fpul, fr5
    lds     r2, fpul
    float   fpul, fr6
    lds     r0, fpul
    float   fpul, fr8
    ftrv    xmtrx, fv4
    mov.b   @r4+, r1
    mov.b   @r4+, r2
    lds     r1, fpul
    float   fpul, fr9
    lds     r2, fpul
    float   fpul, fr10
    fldi0   fr11
    pref    @r7
    bf.s    1b
    add     #1, r4
    LEAVE

! 34 cycles
    ENTER   _dc_car_mirror_map
    mov     r5, r6
    mov     r4, r7
    mov     r4, r5
    add     #16, r4
    add     #24, r5
    mova    5f, r0
    fmov.s  @r0+, fr13
    fmov.s  @r0+, fr14
    fmov.s  @r0+, fr15
    fmov.s  @r4+, fr4
    fmov.s  @r4+, fr5
    fmov.s  @r7, fr6
    fldi1   fr7
    add     #32, r7
    add     #24, r4
    .align  5
1:
    ftrv    xmtrx, fv4
    fmul    fr5, fr5
    fsrra   fr5
    fmul    fr5, fr4
    fmul    fr5, fr6
    fmov    fr4, fr1
    fmul    fr4, fr1
    fmov    fr6, fr0
    fmac    fr0, fr6, fr1
    fcmp/gt fr15, fr1
    fldi1   fr7
    bt      9f
8:
    fadd    fr13, fr6
    fadd    fr13, fr4
    fmov.s  fr6, @-r5
    fmov.s  fr4, @-r5
    fmov.s  @r4+, fr4
    fmov.s  @r4+, fr5
    fmov.s  @r7, fr6
    add     #32, r7
    dt      r6
    add     #24, r4
    bf.s    1b
    add     #40, r5
    LEAVE
9:  fsrra   fr1
    fmul    fr14, fr1
    fmul    fr1, fr4
    bra     8b
    fmul    fr1, fr6
    .align  2
5:  .float  0.5, 0.49, 0.24

! 16 cycles
    ENTER   _dc_car_send
    fmov.s  @r7+, fr8
    mov.l   @r7, r7
    mov     r7, r8
    add     #8, r8
    mov     r7, r9
    add     #24, r9
    SENDING
    fschg
    mov.w   @r5+, r1
    mov.w   @r5+, r2
    mov.w   @r5+, r0
    .align  5
1:
    lds     r1, fpul
    float   fpul, fr4
    lds     r2, fpul
    mov     r0, r3
    and     r14, r0
    fmov    @(r0, r7), dr0
    float   fpul, fr5
    fmov    @(r0, r9), dr6
    fmov    @(r0, r8), dr2
    fmul    fr8, fr4
    mov.w   @r5+, r1
    fmul    fr8, fr5
    fmov    dr6, @-r4
    fmov    dr4, @-r4
    add     #6, r11
    shld    r13, r3
    pref    @r11
    or      r12, r3
    fmov    dr2, @-r4
    fmov    dr0, @-r4
    mov.l   r3, @r4
    pref    @r4
    add     #64, r4
    dt      r6
    mov.w   @r5+, r2
    bf.s    1b
    mov.w   @r5+, r0
    fschg
    SENT
    LEAVE

! 22 cycles
    ENTER   _dc_car_send_mirror
    mov.l   @r7+, r10
    mov.l   @r7, r7
    mov     r7, r8
    add     #8, r8
    mov     r7, r9
    add     #16, r9
    mov     r7, r2
    add     #24, r2
    fldi0   fr7
    SENDING
    fschg
    mov.w   @r5, r1
    add     #4, r5
    mov.w   @r5+, r0
    .align  5
1:
    mul.l   r10, r1
    mov     r0, r3
    and     r14, r0
    fmov    @(r0, r7), dr0
    add     #6, r11
    sts     macl, r1
    pref    @r11
    fmov    @(r0, r9), dr4
    shlr16  r1
    fmov    @(r0, r8), dr2
    mov.l   @(r0, r2), r0
    shlr8   r1
    shll16  r1
    shll8   r1
    or      r0, r1
    lds     r1, fpul
    shld    r13, r3
    fsts    fpul, fr6
    fmov    dr6, @-r4
    mov.w   @r5, r1
    dt      r6
    or      r12, r3
    fmov    dr4, @-r4
    fmov    dr2, @-r4
    fmov    dr0, @-r4
    add     #4, r5
    mov.l   r3, @r4
    pref    @r4
    add     #64, r4
    bf.s    1b
    mov.w   @r5+, r0
    fschg
    SENT
    LEAVE
    .text
)");
#endif
