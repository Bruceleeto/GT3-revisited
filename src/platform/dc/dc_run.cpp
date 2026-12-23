// The loop nearly all of a course's vertices go through (dc_render.cpp's send_run_packed), by hand: packed vertices (Pv: u16
// x y z, s16 u v, u16 colour index with bit 15 on a strip's last) through the matrix unit straight to the store queues. After
// Moon Engine's dc_run_strips. Its order comes from a search on Optimizer's SH-4 pipeline model: 26 cycles a vertex there,
// where GCC's took 50; change it with that at hand.
//
//   uint32_t dc_run_strips(uint32_t sq, const Pv* v, unsigned n, const dc_run* k)
//
// `sq`: pvr_dr_addr; returns the new one. n >= 1. Reads one vertex past the last. XMTRX has the group's grid to the screen
// in its rows 1..3 (X = x w, Y = y w, w), so a transformed vertex lies as the PVR's: fr8 (the command), fr9 x, fr10 y, fr11 z,
// fr12 u, fr13 v, fr14 colour, fr15 offset colour (0). The next vertex goes through the unit in fr4..fr7 meanwhile. FPSCR.SZ
// is set in the loop: every fmov there moves a pair. The store queue's address just goes on by 32 (the TA takes 8 MB of them).
//
// dc_run_strips_fogged (37 cycles) has the fog too, GT3's, a vertex: the matrix's row 0 makes the fog x w (0..255, below 0 for
// none), so fr8 / w is the offset colour's alpha, by way of r11 and r12.
//
// r0 the colour index, then the colour; r1 the command; r2 PVR_CMD_VERTEX; r3 the colours; r4 past the half being filled;
// r5 the source; r6 the count; r7 the end-of-strip bit; r8..r12 the next x y z u v; r13 the prefetch, 5 vertices on; r14
// 0x7fff; fr0 the texture coordinates' step; fr1 the depth's scale.

#ifdef __sh__
asm(R"(
    .section .text.dc_run_strips, "ax"
.macro HEAD name
    .align  5
    .global \name
    .type   \name, @function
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
    mov.l   @r7+, r3
    fmov.s  @r7+, fr0
    fmov.s  @r7+, fr1
    mov.l   @r7+, r2
    mov.l   @r7+, r14
    mov.l   @r7, r7
    mov     r4, r0
    xor     #32, r0
    mov     r0, r4
    add     #32, r4
    mov     r5, r13
    add     #60, r13
    fldi0   fr15
    mov.w   @r5+, r8
    mov.w   @r5+, r9
    mov.w   @r5+, r10
    mov.w   @r5+, r11
    mov.w   @r5+, r12
    mov.w   @r5+, r0
    extu.w  r8, r8
    lds     r8, fpul
    float   fpul, fr4
    extu.w  r9, r9
    lds     r9, fpul
    float   fpul, fr5
    extu.w  r10, r10
    lds     r10, fpul
    float   fpul, fr6
    fldi1   fr7
    fschg
    bra     1f
    ftrv    xmtrx, fv4
    .align  5
.endm
.macro TAIL
    fschg
    add     #-64, r4
    mov     r4, r0
    and     #32, r0         ! which half was last
    mov     r0, r1
    mov     #-32, r0
    shll16  r0
    shll8   r0              ! 0xe0000000
    or      r1, r0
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

    HEAD    _dc_run_strips
1:
    mov.w   @r5+, r8
    mov.w   @r5+, r9
    mov     r0, r1
    and     r14, r0
    lds     r11, fpul
    and     r7, r1
    float   fpul, fr12
    shll2   r0
    lds     r12, fpul
    fmov    dr6, dr10
    fmul    fr11, fr11
    mov.l   @(r0, r3), r0
    extu.w  r9, r9
    float   fpul, fr13
    add     #12, r13
    fsrra   fr11
    mov.w   @r5+, r10
    or      r2, r1
    fmov    dr4, dr8
    mov.w   @r5+, r11
    lds     r0, fpul
    fsts    fpul, fr14
    extu.w  r8, r8
    pref    @r13
    fmul    fr0, fr12
    fmul    fr11, fr9
    fldi1   fr7
    fmov    dr14, @-r4
    extu.w  r10, r10
    fmul    fr0, fr13
    lds     r8, fpul
    fmul    fr11, fr10
    mov.w   @r5+, r12
    fmul    fr1, fr11
    fmov    dr12, @-r4
    float   fpul, fr4
    lds     r9, fpul
    float   fpul, fr5
    lds     r10, fpul
    float   fpul, fr6
    fmov    dr10, @-r4
    fmov    dr8, @-r4
    mov.l   r1, @r4
    dt      r6
    ftrv    xmtrx, fv4
    pref    @r4
    add     #64, r4
    mov.w   @r5+, r0
    bf      1b
    TAIL
    .size   _dc_run_strips, . - _dc_run_strips

    HEAD    _dc_run_strips_fogged
1:
    add     #12, r13
    fmov    dr6, dr10
    fmul    fr11, fr11
    lds     r11, fpul
    float   fpul, fr12
    fsrra   fr11
    mov     r0, r1
    and     r14, r0
    mov.w   @r5+, r8
    shll2   r0
    pref    @r13
    lds     r12, fpul
    float   fpul, fr13
    mov.w   @r5+, r9
    and     r7, r1
    mov.l   @(r0, r3), r0
    fmov    dr4, dr8
    fmul    fr11, fr8
    fmul    fr11, fr9
    fldi1   fr7
    lds     r0, fpul
    fmul    fr11, fr10
    fsts    fpul, fr14
    ftrc    fr8, fpul
    sts     fpul, r11
    or      r2, r1
    cmp/pz  r11
    movt    r12
    fmul    fr1, fr11
    fmul    fr0, fr12
    neg     r12, r12
    mov.w   @r5+, r10
    and     r12, r11
    shll16  r11
    shll8   r11
    extu.w  r10, r10
    lds     r11, fpul
    fsts    fpul, fr15
    extu.w  r8, r8
    extu.w  r9, r9
    lds     r8, fpul
    float   fpul, fr4
    lds     r9, fpul
    float   fpul, fr5
    lds     r10, fpul
    float   fpul, fr6
    mov.w   @r5+, r11
    fmul    fr0, fr13
    mov.w   @r5+, r12
    fmov    dr14, @-r4
    fmov    dr12, @-r4
    ftrv    xmtrx, fv4
    fmov    dr10, @-r4
    fmov    dr8, @-r4
    mov.l   r1, @r4
    dt      r6
    pref    @r4
    mov.w   @r5+, r0
    add     #64, r4
    bf      1b
    TAIL
    .size   _dc_run_strips_fogged, . - _dc_run_strips_fogged
    .text
)");
#endif
