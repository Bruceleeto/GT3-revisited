#pragma once
// Vertices and headers straight into the PVR's store queues, inline: pvr_prim is two calls for 32 bytes.
#include <dc/pvr.h>

#include <bit>
#include <cstdint>

// Three pairs, then x and the flags, from the vertex's end down (Falco Girgis's, sh4zam).
__attribute__((always_inline)) inline void sq_vertex(uint32_t flags, float x, float y, float z, float u, float v, uint32_t argb, uint32_t oargb) {
    pvr_vertex_t* const to = static_cast<pvr_vertex_t*>(pvr_dr_target());
    pvr_vertex_t* at = to + 1;
#ifdef __sh__
    register float r4 asm("fr4") = y;
    register float r5 asm("fr5") = z;
    register float r6 asm("fr6") = u;
    register float r7 asm("fr7") = v;
    register float r8 asm("fr8") = std::bit_cast<float>(argb);
    register float r9 asm("fr9") = std::bit_cast<float>(oargb);
    asm("fschg\n\t"
        "fmov dr8, @-%[at]\n\t"
        "fmov dr6, @-%[at]\n\t"
        "fmov dr4, @-%[at]\n\t"
        "fschg\n\t"
        "fmov.s %[x], @-%[at]\n\t"
        "mov.l %[flags], @-%[at]"
        : [at] "+&r"(at), "=m"(*to)
        : [flags] "r"(flags), [x] "f"(x), "f"(r4), "f"(r5), "f"(r6), "f"(r7), "f"(r8), "f"(r9));
#else
    --at;
    at->flags = flags, at->x = x, at->y = y, at->z = z, at->u = u, at->v = v, at->argb = argb, at->oargb = oargb;
#endif
    pvr_dr_commit(to);
}

// A header's first four words (the rest are for modifiers and intensity colours, which nothing here has).
__attribute__((always_inline)) inline void sq_header(uint32_t cmd, uint32_t mode1, uint32_t mode2, uint32_t mode3) {
    uint32_t* const to = static_cast<uint32_t*>(pvr_dr_target());
    to[0] = cmd, to[1] = mode1, to[2] = mode2, to[3] = mode3;
    pvr_dr_commit(to);
}
