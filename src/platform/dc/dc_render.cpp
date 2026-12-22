// The Dreamcast renderer (dc_render.h). A frame: the opaque list, the punch-through list (cut-outs) and the translucent
// list (blended, sorted by the PVR), in each the groups whose bounding box is in view, their vertices transformed on the
// CPU, runs of on-screen triangles sent as strips and triangles across the near plane clipped one by one. After Moon
// Engine's first renderer.

#include "dc_render.h"
#include "dcm.h"

#include <dc/pvr.h>
#include <dc/video.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>

namespace {

constexpr float kNear = 0.2f;
constexpr float kCourseDepth = 256.0f; // depth_scale of everything but the sky
constexpr float kFar = 4000.0f; // metres: scenery groups wholly beyond are skipped

enum { OP, PT, TR, ADD, KINDS }; // the headers a texture may need

struct Tex {
    pvr_ptr_t vram; // null: not in VRAM, its tint stands in
    uint32_t tint;
    uint32_t kb;
    pvr_poly_hdr_t hdr[KINDS][2]; // [kind][culled]
};

// A vertex packed as Moon Engine's DCM_PACKED (12 bytes, not dcm_vert's 24): its position on its group's grid, its
// texture coordinates in steps of the group's, its colour an index into the set's table.
struct Pv {
    uint16_t p[3];
    int16_t uv[2];
    uint16_t colour;
};
struct Grid {
    float origin[3], step, uv_step;
};
struct Set {
    dcm_set n;
    dcm_group* g;
    dcm_strip* s;
    Pv* v;
    Grid* grid;       // per group
    uint32_t* colour; // the set's colours (ARGB)
    uint8_t* lists;   // per group: bit k, it has strips for list k (OP, PT, TR)
};

// The group's vertices packed. Positions on a 1/256 m grid that every group shares (so a corner two groups have packs
// the same in both: no cracks), coarser for a group too big for 16 bits; texture coordinates in a power-of-two step that
// fits the group's. False: more than 65536 colours.
bool pack_group(const dcm_vert* v, unsigned n, const dcm_group& g, Grid& grid, Pv* out, std::vector<uint32_t>& colours,
                std::vector<std::pair<uint32_t, uint16_t>>& index) {
    float ext = 0, uv = 0;
    for (int k = 0; k < 3; ++k) ext = std::max(ext, g.hi[k] - g.lo[k]);
    for (unsigned i = 0; i < n; ++i) uv = std::max({uv, std::fabs(v[i].u), std::fabs(v[i].v)});
    float step = 1.0f / 256;
    while ((ext + 2 * step) / step > 65535 && step < 64) step *= 2;
    float uvs = 1.0f / 4096;
    while (uv / uvs > 32767 && uvs < 1024) uvs *= 2;
    for (int k = 0; k < 3; ++k) grid.origin[k] = std::floor(g.lo[k] / step) * step;
    grid.step = step, grid.uv_step = uvs;
    for (unsigned i = 0; i < n; ++i) {
        const float x[3] = {v[i].x, v[i].y, v[i].z};
        for (int k = 0; k < 3; ++k)
            // (x / step exact for a power-of-two step: the same corner the same units in every group)
            out[i].p[k] = uint16_t(std::clamp(std::lround(x[k] / step) - std::lround(grid.origin[k] / step), 0L, 65535L));
        out[i].uv[0] = int16_t(std::clamp(std::lround(v[i].u / uvs), -32768L, 32767L));
        out[i].uv[1] = int16_t(std::clamp(std::lround(v[i].v / uvs), -32768L, 32767L));
        auto it = std::lower_bound(index.begin(), index.end(), v[i].argb,
                                   [](const std::pair<uint32_t, uint16_t>& e, uint32_t c) { return e.first < c; });
        if (it == index.end() || it->first != v[i].argb) {
            if (colours.size() == 65536) return false;
            it = index.insert(it, {v[i].argb, uint16_t(colours.size())});
            colours.push_back(v[i].argb);
        }
        out[i].colour = it->second;
    }
    return true;
}

pvr_poly_hdr_t untextured[KINDS][2];

void compile(pvr_poly_hdr_t& h, int kind, bool cull, int fmt, int w, int h_, pvr_ptr_t at, int clamp, bool mips = false) {
    pvr_poly_cxt_t cxt;
    const pvr_list_t list = kind == OP ? PVR_LIST_OP_POLY : kind == PT ? PVR_LIST_PT_POLY : PVR_LIST_TR_POLY;
    if (at) {
        pvr_poly_cxt_txr(&cxt, list, fmt, w, h_, at, PVR_FILTER_BILINEAR);
        cxt.txr.uv_clamp = clamp == 3 ? PVR_UVCLAMP_UV : clamp == 1 ? PVR_UVCLAMP_U : clamp == 2 ? PVR_UVCLAMP_V : PVR_UVCLAMP_NONE;
        if (mips) cxt.txr.mipmap = true, cxt.txr.mipmap_bias = PVR_MIPBIAS_NORMAL;
    } else
        pvr_poly_cxt_col(&cxt, list);
    // the PC's front faces are counter-clockwise with y up: clockwise on the screen, y down
    cxt.gen.culling = PVR_CULLING_NONE; // (culling later)
    (void)cull;
    if (kind == TR || kind == ADD) {
        cxt.blend.src = PVR_BLEND_SRCALPHA;
        cxt.blend.dst = kind == ADD ? PVR_BLEND_ONE : PVR_BLEND_INVSRCALPHA;
        cxt.depth.write = PVR_DEPTHWRITE_DISABLE;
    }
    pvr_poly_compile(&h, &cxt);
}

} // namespace

struct dc_course {
    int ntex;
    Tex* tex;
    Set set[DCM_SETS];
};

extern "C" void dc_render_setup(void) {
    for (int k = 0; k < KINDS; ++k)
        for (int cull = 0; cull < 2; ++cull) compile(untextured[k][cull], k, cull, 0, 0, 0, nullptr, 0);
}

extern "C" int dc_render_init(void) {
    pvr_init_params_t params{};
    params.opb_sizes[0] = PVR_BINSIZE_32; // opaque
    params.opb_sizes[2] = PVR_BINSIZE_16; // translucent
    params.opb_sizes[4] = PVR_BINSIZE_16; // punch-through
    params.vertex_buf_size = 1024 * 1024;
    params.opb_overflow_count = 3;
    if (pvr_init(&params)) return 1;
    pvr_set_bg_color(0.45f, 0.6f, 0.8f);
    dc_render_setup();
    return 0;
}

// ---- loading ---------------------------------------------------------------------------------------------------------

namespace {
bool read_all(FILE* f, void* p, size_t n) { return !n || std::fread(p, 1, n, f) == n; }
} // namespace

extern "C" void dc_course_free(dc_course* c) {
    if (!c) return;
    for (int i = 0; i < c->ntex; ++i)
        if (c->tex[i].vram) pvr_mem_free(c->tex[i].vram);
    std::free(c->tex);
    for (Set& s : c->set) std::free(s.g), std::free(s.s), std::free(s.v), std::free(s.grid), std::free(s.colour), std::free(s.lists);
    std::free(c);
}

extern "C" dc_course* dc_course_load(const char* path) {
    FILE* f = std::fopen(path, "rb");
    dc_course* c = f ? static_cast<dc_course*>(std::calloc(1, sizeof(dc_course))) : nullptr;
    uint8_t* dt = nullptr;
    size_t dt_cap = 0;
    dcm_header h;
    if (!c || !read_all(f, &h, sizeof h) || h.magic != DCM_MAGIC || h.ntex > 65535) goto fail;
    c->ntex = int(h.ntex);
    c->tex = static_cast<Tex*>(std::calloc(h.ntex + 1, sizeof(Tex)));
    if (!c->tex) goto fail;
    for (int i = 0; i < c->ntex; ++i) {
        dcm_texture t;
        if (!read_all(f, &t, sizeof t) || t.size < 64 || t.size > 512 * 1024) goto fail;
        if (t.size > dt_cap) {
            uint8_t* grown = static_cast<uint8_t*>(std::realloc(dt, t.size));
            if (!grown) goto fail;
            dt = grown, dt_cap = t.size;
        }
        if (!read_all(f, dt, t.size) || std::memcmp(dt, "DcTx", 4) != 0) goto fail;
        // pvrtex's .dt header (its file_dctex.h): +4 the chunk's size, +9 the header's in 32-byte units - 1, +10 the
        // codebook's entries - 1, +16 the PVR's texture word
        uint32_t chunk, word;
        std::memcpy(&chunk, dt + 4, 4);
        std::memcpy(&word, dt + 16, 4);
        const size_t head = (size_t(dt[9]) + 1) * 32;
        const size_t bytes = (chunk <= t.size ? chunk : t.size) - head;
        const bool vq = (word >> 30) & 1, mips = int32_t(word) < 0;
        Tex& x = c->tex[i];
        x.tint = t.tint;
        x.kb = uint32_t(bytes >> 10);
        // (some VRAM kept back for the frame's vertices)
        if (head >= t.size || pvr_mem_available() <= bytes + 512 * 1024 || !(x.vram = pvr_mem_malloc(bytes))) continue;
        pvr_txr_load(dt + head, x.vram, bytes);
        // the size and format from the .dt (its fDtSetTAParameters); a codebook under 256 entries starts the texture early
        uintptr_t addr = uintptr_t(x.vram);
        if (vq) addr = addr - 2048 + (size_t(dt[10]) + 1) * 8;
        for (int k = 0; k < KINDS; ++k)
            for (int cull = 0; cull < 2; ++cull) {
                pvr_poly_hdr_t& h = x.hdr[k][cull];
                compile(h, k, cull, PVR_TXRFMT_RGB565 | PVR_TXRFMT_TWIDDLED, t.w, t.h, x.vram, t.clamp, mips);
                h.mode2 = (h.mode2 & ~0x3Fu) | (word & 0x3Fu);
                h.mode3 = (word & 0xFC000000u) | (0x1ffffffu & uint32_t(addr >> 3));
            }
    }
    std::free(dt);
    dt = nullptr;
    for (Set& d : c->set) {
        if (!read_all(f, &d.n, sizeof d.n)) goto fail;
        d.g = static_cast<dcm_group*>(std::malloc(sizeof(dcm_group) * d.n.ngroups + 1));
        d.s = static_cast<dcm_strip*>(std::malloc(sizeof(dcm_strip) * d.n.nstrips + 1));
        d.v = static_cast<Pv*>(std::malloc(sizeof(Pv) * d.n.nverts + 1));
        d.grid = static_cast<Grid*>(std::malloc(sizeof(Grid) * d.n.ngroups + 1));
        d.lists = static_cast<uint8_t*>(std::calloc(d.n.ngroups + 1, 1));
        if (!d.g || !d.s || !d.v || !d.grid || !d.lists || !read_all(f, d.g, sizeof(dcm_group) * d.n.ngroups) ||
            !read_all(f, d.s, sizeof(dcm_strip) * d.n.nstrips))
            goto fail;
        {
            // the vertices a group at a time (the groups' in file order), packed as they come
            const long base = std::ftell(f);
            std::vector<dcm_vert> in;
            std::vector<uint32_t> colours;
            std::vector<std::pair<uint32_t, uint16_t>> index;
            for (uint32_t gi = 0; gi < d.n.ngroups; ++gi) {
                const dcm_group& g = d.g[gi];
                if (size_t(g.first_vert) + g.nverts > d.n.nverts) goto fail;
                in.resize(g.nverts);
                if (std::fseek(f, base + long(g.first_vert) * long(sizeof(dcm_vert)), SEEK_SET) ||
                    !read_all(f, in.data(), sizeof(dcm_vert) * g.nverts) ||
                    !pack_group(in.data(), g.nverts, g, d.grid[gi], d.v + g.first_vert, colours, index))
                    goto fail;
            }
            if (std::fseek(f, base + long(d.n.nverts) * long(sizeof(dcm_vert)), SEEK_SET)) goto fail;
            d.colour = static_cast<uint32_t*>(std::malloc(4 * colours.size() + 4));
            if (!d.colour) goto fail;
            std::memcpy(d.colour, colours.data(), 4 * colours.size());
        }
        for (uint32_t gi = 0; gi < d.n.ngroups; ++gi)
            for (uint32_t si = 0; si < d.g[gi].nstrips; ++si) {
                const uint8_t fl = d.s[d.g[gi].first_strip + si].flags;
                d.lists[gi] |= uint8_t(1u << (fl & DCM_STRIP_BLEND ? TR : fl & DCM_STRIP_ALPHA_TEST ? PT : OP));
            }
    }
    std::fclose(f);
    return c;
fail:
    if (f) std::fclose(f);
    std::free(dt);
    dc_course_free(c);
    return nullptr;
}

// ---- drawing ---------------------------------------------------------------------------------------------------------

namespace {

struct Cv {
    float x, y, z, u, v;
    uint32_t argb;
    uint32_t oc; // outcodes: 1 left, 2 right, 4 top, 8 bottom, 16 near, 32 past the guard band
};

float depth_scale, focal, cx = 320, cy = 240;
dc_stats* st;
const pvr_poly_hdr_t* last_hdr;

constexpr int kBatch = 64;
pvr_vertex_t batch[kBatch];
int nbatch;

void flush() {
    if (nbatch) pvr_prim(batch, size_t(nbatch) * sizeof *batch);
    nbatch = 0;
}

void header(const pvr_poly_hdr_t* h) {
    if (h == last_hdr) return;
    flush();
    pvr_prim(h, sizeof *h);
    last_hdr = h;
}

void emit(const Cv& c, bool eol) {
    pvr_vertex_t& o = batch[nbatch++];
    const float iz = 1.0f / c.z;
    o.flags = eol ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
    o.x = cx + focal * c.x * iz;
    o.y = cy - focal * c.y * iz;
    o.z = iz * depth_scale;
    o.u = c.u;
    o.v = c.v;
    o.argb = c.argb;
    o.oargb = 0;
    st->verts++;
    if (nbatch == kBatch) flush();
}

Cv lerp(const Cv& a, const Cv& b) {
    const float t = (kNear - a.z) / (b.z - a.z);
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, kNear, a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t,
            t < 0.5f ? a.argb : b.argb, 0};
}

// A triangle clipped against the near plane, as a 3 or 4 vertex strip.
// `odd`: a strip's odd triangle, wound the other way.
void triangle(const Cv* strip, bool odd) {
    const Cv in[3] = {strip[odd], strip[!odd], strip[2]};
    Cv poly[4];
    int n = 0;
    for (int i = 0; i < 3; ++i) {
        const Cv &a = in[i], &b = in[(i + 1) % 3];
        if (a.z >= kNear) poly[n++] = a;
        if ((a.z >= kNear) != (b.z >= kNear)) poly[n++] = lerp(a, b);
    }
    if (n < 3) return;
    emit(poly[0], false);
    emit(poly[1], false);
    if (n == 4) {
        emit(poly[3], false);
        emit(poly[2], true);
    } else
        emit(poly[2], true);
}

uint32_t outcode(float x, float y, float z, bool far) {
    const float sx = focal * x, sy = focal * y;
    return uint32_t((sx < -320 * z) | (sx > 320 * z) << 1 | (sy > 240 * z) << 2 | (sy < -240 * z) << 3 |
                    (z < kNear) << 4 | (far && z > kFar) << 6);
}

// In view: not all eight corners past one plane of the frustum.
bool box_visible(const dcm_group& g, const float m[12], bool far) {
    uint32_t all = 0x7f;
    for (int c = 0; c < 8; ++c) {
        const float p[3] = {c & 1 ? g.hi[0] : g.lo[0], c & 2 ? g.hi[1] : g.lo[1], c & 4 ? g.hi[2] : g.lo[2]};
        all &= outcode(m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3], m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7],
                       m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11], far);
    }
    return !all;
}

int kind_of(uint8_t flags) {
    return flags & DCM_STRIP_BLEND ? (flags & DCM_STRIP_ADDITIVE ? ADD : TR) : flags & DCM_STRIP_ALPHA_TEST ? PT : OP;
}

// The set's strips of one list (OP, PT or TR: TR takes the additive ones too).
void draw_set(const dc_course* c, const Set& d, const float m[12], int list, bool far) {
    static Cv* buf;
    static unsigned cap;
    for (unsigned gi = 0; gi < d.n.ngroups; ++gi) {
        const dcm_group& g = d.g[gi];
        if (!(d.lists[gi] >> list & 1) || !box_visible(g, m, far)) continue;
        st->groups++;
        if (g.nverts > cap) {
            Cv* nb = static_cast<Cv*>(std::realloc(buf, sizeof(Cv) * g.nverts));
            if (!nb) return;
            buf = nb, cap = g.nverts;
        }
        // the group's vertices into camera space, once each: the grid's step and origin folded into the rows
        const Pv* v = d.v + g.first_vert;
        const Grid& gr = d.grid[gi];
        float gm[12];
        for (int r = 0; r < 3; ++r) {
            const float* a = m + r * 4;
            gm[r * 4 + 0] = a[0] * gr.step, gm[r * 4 + 1] = a[1] * gr.step, gm[r * 4 + 2] = a[2] * gr.step;
            gm[r * 4 + 3] = a[0] * gr.origin[0] + a[1] * gr.origin[1] + a[2] * gr.origin[2] + a[3];
        }
        const float uvs = gr.uv_step;
        for (unsigned i = 0; i < g.nverts; ++i) {
            Cv& o = buf[i];
            const float px = float(v[i].p[0]), py = float(v[i].p[1]), pz = float(v[i].p[2]);
            o.x = gm[0] * px + gm[1] * py + gm[2] * pz + gm[3];
            o.y = gm[4] * px + gm[5] * py + gm[6] * pz + gm[7];
            o.z = gm[8] * px + gm[9] * py + gm[10] * pz + gm[11];
            o.u = float(v[i].uv[0]) * uvs, o.v = float(v[i].uv[1]) * uvs, o.argb = d.colour[v[i].colour];
            const float sx = focal * o.x, sy = focal * o.y;
            o.oc = outcode(o.x, o.y, o.z, false) | uint32_t(std::fabs(sx) > 4096 * o.z || std::fabs(sy) > 4096 * o.z) << 5;
        }
        Cv* sv = buf;
        for (unsigned si = 0; si < g.nstrips; ++si) {
            const dcm_strip& s = d.s[g.first_strip + si];
            const int n = s.len, kind = kind_of(s.flags);
            if ((kind == ADD ? TR : kind) != list) {
                sv += n;
                continue;
            }
            const Tex* t = s.tex >= 0 && s.tex < c->ntex ? &c->tex[s.tex] : nullptr;
            if (t && !t->vram) // not in VRAM: its mean colour, modulated
                for (int j = 0; j < n; ++j) {
                    const uint32_t a = sv[j].argb, b = t->tint;
                    sv[j].argb = (a & 0xff000000u) | ((a >> 16 & 255) * (b >> 16 & 255) / 255) << 16 |
                                 ((a >> 8 & 255) * (b >> 8 & 255) / 255) << 8 | (a & 255) * (b & 255) / 255;
                }
            const bool cull = s.flags & DCM_STRIP_CULL;
            header(t && t->vram ? &t->hdr[kind][cull] : &untextured[kind][cull]);
            for (int j = 0; j + 2 < n;) {
                const uint32_t and3 = sv[j].oc & sv[j + 1].oc & sv[j + 2].oc, or3 = sv[j].oc | sv[j + 1].oc | sv[j + 2].oc;
                if (and3 & 15) {
                    ++j;
                    continue;
                }
                if (or3 & 48) {
                    triangle(&sv[j], j & 1);
                    ++j;
                    continue;
                }
                int k = j;
                while (k + 3 < n && !(sv[k + 1].oc & sv[k + 2].oc & sv[k + 3].oc & 15) &&
                       !((sv[k + 1].oc | sv[k + 2].oc | sv[k + 3].oc) & 48))
                    ++k;
                const int count = k - j + 3;
                st->strips++;
                // a run that starts on an odd triangle of the strip: its first vertex twice, to keep the winding
                if (j & 1) emit(sv[j], false);
                for (int i = 0; i < count; ++i) emit(sv[j + i], i == count - 1);
                j = k + 1;
            }
            sv += n;
        }
    }
}

} // namespace

extern "C" void dc_render_list(const dc_course* c, const dc_placed* models, int n, const dc_cam* cam, int pvr_list,
                               dc_stats* stats) {
    static dc_stats dummy;
    st = stats ? stats : &dummy;
    const int list = pvr_list == PVR_LIST_OP_POLY ? OP : pvr_list == PVR_LIST_PT_POLY ? PT : TR;
    if (list == OP) std::memset(st, 0, sizeof *st);
    focal = cam->focal;
    cx = cam->cx > 0 ? cam->cx : 320.0f, cy = cam->cy > 0 ? cam->cy : 240.0f;
    // world -> camera rows; the sky is centred on the eye
    float cam_m[12], sky_m[12];
    for (int k = 0; k < 3; ++k) {
        const float* a = k == 0 ? cam->r : k == 1 ? cam->u : cam->f;
        for (int j = 0; j < 3; ++j) cam_m[k * 4 + j] = sky_m[k * 4 + j] = a[j];
        cam_m[k * 4 + 3] = -(a[0] * cam->eye[0] + a[1] * cam->eye[1] + a[2] * cam->eye[2]);
        sky_m[k * 4 + 3] = 0;
    }
    for (int i = 0; list == OP && c && i < c->ntex; ++i) {
        if (c->tex[i].vram) st->tex_kb += c->tex[i].kb;
        else st->tex_missing++;
    }
    {
        last_hdr = nullptr;
        if (c) {
            // the sky dome (100 m) behind everything, then the rest with its depth scaled up past it (Moon Engine's
            // COURSE_DEPTH)
            depth_scale = 1.0f;
            draw_set(c, c->set[DCM_SKY], sky_m, list, false);
            depth_scale = kCourseDepth;
            draw_set(c, c->set[DCM_FAR], cam_m, list, false);
            draw_set(c, c->set[DCM_WORLD], cam_m, list, true);
        }
        for (int i = 0; i < n; ++i) {
            const dc_placed& p = models[i];
            if (!p.model) continue;
            // camera = A (rot x + pos - eye): rows A rot, translation A (pos - eye)
            float m[12];
            const float d[3] = {p.pos[0] - cam->eye[0], p.pos[1] - cam->eye[1], p.pos[2] - cam->eye[2]};
            for (int k = 0; k < 3; ++k) {
                const float* a = &cam_m[k * 4];
                for (int j = 0; j < 3; ++j) m[k * 4 + j] = a[0] * p.rot[j] + a[1] * p.rot[3 + j] + a[2] * p.rot[6 + j];
                m[k * 4 + 3] = a[0] * d[0] + a[1] * d[1] + a[2] * d[2];
            }
            draw_set(p.model, p.model->set[DCM_WORLD], m, list, true);
        }
        flush();
    }
}

extern "C" void dc_render_frame(const dc_course* c, const dc_placed* models, int n, const dc_cam* cam, dc_stats* stats) {
    pvr_wait_ready();
    pvr_scene_begin();
    for (int list : {PVR_LIST_OP_POLY, PVR_LIST_PT_POLY, PVR_LIST_TR_POLY}) {
        pvr_list_begin(pvr_list_t(list));
        dc_render_list(c, models, n, cam, list, stats);
        pvr_list_finish();
    }
    pvr_scene_finish();
}

extern "C" int dc_render_shot(const char* path) {
    // the PVR done with the frame, the display on it; then the buffer it scans (FB_R_SOF1), RGB565
    pvr_wait_ready();
    vid_waitvbl();
    vid_waitvbl();
    const uint32_t sof = *reinterpret_cast<volatile uint32_t*>(0xa05f8050) & 0x00fffffc;
    const uint16_t* fb = reinterpret_cast<const uint16_t*>(0xa5000000u | sof);
    const int w = vid_mode->width, h = vid_mode->height;
    FILE* f = std::fopen(path, "wb");
    uint8_t* rgb = static_cast<uint8_t*>(std::malloc(size_t(w) * 3));
    if (!f || !rgb) {
        if (f) std::fclose(f);
        std::free(rgb);
        return 1;
    }
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint16_t p = fb[y * w + x];
            rgb[x * 3] = uint8_t((p >> 11) << 3 | (p >> 13));
            rgb[x * 3 + 1] = uint8_t((p >> 5 & 63) << 2 | (p >> 9 & 3));
            rgb[x * 3 + 2] = uint8_t((p & 31) << 3 | (p >> 2 & 7));
        }
        std::fwrite(rgb, 3, size_t(w), f);
    }
    std::fclose(f);
    std::free(rgb);
    return 0;
}

extern "C" void dc_chase_cam(const float pos[3], const float rot[9], dc_cam* cam) {
    // the car's nose towards -z in its own frame; rot row-major, world = rot x car
    float fwd[3] = {-rot[2], -rot[5], -rot[8]};
    float flat = std::sqrt(fwd[0] * fwd[0] + fwd[2] * fwd[2]);
    if (flat < 1e-4f) flat = 1;
    fwd[0] /= flat, fwd[2] /= flat, fwd[1] = 0;
    const float target[3] = {pos[0], pos[1] + 1.0f, pos[2]};
    cam->eye[0] = pos[0] - fwd[0] * 6.0f;
    cam->eye[1] = pos[1] + 2.2f;
    cam->eye[2] = pos[2] - fwd[2] * 6.0f;
    const float f[3] = {target[0] - cam->eye[0], target[1] - cam->eye[1], target[2] - cam->eye[2]};
    float l = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    for (int k = 0; k < 3; ++k) cam->f[k] = f[k] / l;
    // right = forward x up (0, 1, 0), up = right x forward
    const float r[3] = {-cam->f[2], 0, cam->f[0]};
    l = std::sqrt(r[0] * r[0] + r[2] * r[2]);
    for (int k = 0; k < 3; ++k) cam->r[k] = r[k] / l;
    cam->u[0] = cam->r[1] * cam->f[2] - cam->r[2] * cam->f[1];
    cam->u[1] = cam->r[2] * cam->f[0] - cam->r[0] * cam->f[2];
    cam->u[2] = cam->r[0] * cam->f[1] - cam->r[1] * cam->f[0];
    cam->focal = 240.0f / std::tan(22.5f * 3.14159265f / 180.0f); // 45 degrees vertical
    cam->cx = cam->cy = 0;
}
