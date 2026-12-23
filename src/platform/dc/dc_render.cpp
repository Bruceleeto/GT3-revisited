// The Dreamcast renderer (dc_render.h). A frame: the opaque list, the punch-through list (cut-outs) and the translucent
// list (blended, in GT3's order, not sorted by the PVR), in each the groups whose bounding box is in view. A strip goes through the
// matrix unit only in its own list: straight into the store queues when its group is wholly on the screen, else its on-screen
// runs are sent and triangles across the near plane clipped one by one. After Moon
// Engine's first renderer.

#include "dc_render.h"
#include "dc_car.h"
#include "dc_sq.h"
#include "dcm.h"
#include "platform/perf_mark.h"

#include <dc/pvr.h>
#include <dc/video.h>
#include <sh4zam/shz_sh4zam.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <malloc.h>
#include <vector>

namespace {

constexpr float kNear = 0.2f;
constexpr float kCourseDepth = 256.0f; // depth_scale of everything but the sky
// A pass on a surface is at its very depth, and the PVR's rounding lets either win: the later lists a little nearer the eye.
constexpr float kNearer = 1.0f / 512;
constexpr float kListDepth[3] = {kCourseDepth, kCourseDepth * (1 + kNearer / 2), kCourseDepth * (1 + kNearer)}; // OP, PT, TR
constexpr float kFar = 4000.0f; // metres: scenery groups wholly beyond are skipped

enum { OP, PT, TR, ADD, SUM, KINDS }; // how a strip is drawn (ADD: + its colour x alpha; SUM: + its colour)

// Cars have some textures in common (the brakes'): each is in VRAM once, by its .dt's hash.
struct Shared {
    pvr_ptr_t vram;
    uint64_t hash;
    unsigned users;
};
std::vector<Shared> g_shared;

struct Tex {
    pvr_ptr_t vram; // null: not in VRAM, its tint stands in
    uint32_t tint;
    uint16_t kb;
    uint8_t clamp;
    uint32_t mode2, mode3; // its size, its format and address in the polygon headers (g_header has the rest)
};

// A vertex packed as Moon Engine's DCM_PACKED (12 bytes, not dcm_vert's 24): its position on its group's grid, its
// texture coordinates in steps of the group's, its colour an index into the set's table.
struct Pv {
    uint16_t p[3];
    int16_t uv[2];
    uint16_t colour; // LAST: its strip ends here
};
constexpr uint16_t LAST = 0x8000;
struct Grid {
    float origin[3], step, uv_step;
};
struct Set {
    dcm_set n;
    dcm_group* g;
    dcm_strip* s;
    Pv** v;           // per group: its vertices, each group's on their own (no room in 16 MB for a course's in one piece)
    Grid* grid;       // per group
    uint32_t* colour; // the set's colours (ARGB)
    uint8_t* lists;   // per group: bit k, it has strips for list k (OP, PT, TR)
    uint8_t any;      // all the groups' together
    uint8_t* seen;    // per group: how much of it is in view (SEEN..), a course's from the frame's first list to its last
    uint16_t* in;     // the groups in view, *nin of them
    unsigned* nin;
    int8_t (*normal)[4]; // per vertex, for the strips coloured as they are drawn; null: none
    // a car's (dc_car_load), in place of v, colour and normal:
    dc_point* point;
    dc_corner* corner; // per vertex of the strips
    struct Block* block;
    uint16_t* block_of; // per strip
};

// A car's points: its strips share many, and its reflections are drawn over its paint. A block is a run of a list's strips
// of one kind, mode and material with the points they use, each worked out once a pass, then the strips sent from those:
// no more points than the cache holds as worked out (Cv).
using Point = dc_point;
using Corner = dc_corner;
struct Block {
    uint32_t first;
    uint16_t n, mat;
    uint8_t kind, mode;
};
constexpr unsigned BLOCK = 256;

// The group's vertices packed. Positions on a 1/256 m grid that every group shares (so a corner two groups have packs
// the same in both: no cracks), coarser for a group too big for 16 bits; texture coordinates in a power-of-two step that
// fits the group's. False: more than 32768 colours (Midfield, the most, has 4300).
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
            if (colours.size() == LAST) return false;
            it = index.insert(it, {v[i].argb, uint16_t(colours.size())});
            colours.push_back(v[i].argb);
        }
        out[i].colour = it->second;
    }
    return true;
}

// The polygon headers less the texture: [kind][culled][0 untextured, 1 + dcm_texture::clamp].
pvr_poly_hdr_t g_header[KINDS][2][5];

void compile(pvr_poly_hdr_t& h, int kind, bool cull, int tex) {
    pvr_poly_cxt_t cxt;
    const pvr_list_t list = kind == OP ? PVR_LIST_OP_POLY : kind == PT ? PVR_LIST_PT_POLY : PVR_LIST_TR_POLY;
    if (tex) {
        pvr_poly_cxt_txr(&cxt, list, PVR_TXRFMT_RGB565 | PVR_TXRFMT_TWIDDLED, 8, 8, nullptr, PVR_FILTER_BILINEAR);
        const int clamp = tex - 1;
        cxt.txr.uv_clamp = clamp == 3 ? PVR_UVCLAMP_UV : clamp == 1 ? PVR_UVCLAMP_U : clamp == 2 ? PVR_UVCLAMP_V : PVR_UVCLAMP_NONE;
        cxt.txr.mipmap_bias = PVR_MIPBIAS_NORMAL;
    } else
        pvr_poly_cxt_col(&cxt, list);
    cxt.gen.culling = cull ? PVR_CULLING_CW : PVR_CULLING_NONE; // (as Moon Engine's: triangle 0 counter-clockwise from its front)
    cxt.depth.comparison = PVR_DEPTHCMP_GEQUAL; // the GS's: a pass on the surface under it is drawn
    if (kind != ADD && kind != SUM) cxt.gen.fog_type = PVR_FOG_VERTEX, cxt.gen.specular = PVR_SPECULAR_ENABLE; // (emit)
    if (kind >= TR) {
        cxt.blend.src = kind == SUM ? PVR_BLEND_ONE : PVR_BLEND_SRCALPHA;
        cxt.blend.dst = kind == TR ? PVR_BLEND_INVSRCALPHA : PVR_BLEND_ONE;
        cxt.depth.write = PVR_DEPTHWRITE_DISABLE;
    }
    pvr_poly_compile(&h, &cxt);
}

} // namespace

struct dc_course {
    int ntex, nprobes, nmats;
    Tex* tex;
    dcm_probe* probe;
    dcm_material* mat;
    uint8_t* vis_data;
    const uint8_t* vis; // its Vls0, null: none
    uint32_t vis_size;
    const dcm_see* see; // null: none
    Set set[DCM_SETS * DCM_LEVELS]; // (a course has the first DCM_SETS)
    int level[DCM_LEVELS];          // the model drawn for each level: a nearer one when some of its textures found no VRAM
};

extern "C" void dc_render_setup(void) {
    for (int k = 0; k < KINDS; ++k)
        for (int cull = 0; cull < 2; ++cull)
            for (int t = 0; t < 5; ++t) compile(g_header[k][cull][t], k, cull, t);
}

extern "C" int dc_render_init(void) {
    pvr_init_params_t params{};
    params.opb_sizes[0] = PVR_BINSIZE_32; // opaque
    params.opb_sizes[2] = PVR_BINSIZE_16; // translucent
    params.opb_sizes[4] = PVR_BINSIZE_16; // punch-through
    params.vertex_buf_size = 1024 * 1024;
    params.opb_overflow_count = 3;
    params.autosort_disabled = 1;
    if (pvr_init(&params)) return 1;
    pvr_set_bg_color(0.45f, 0.6f, 0.8f);
    dc_render_setup();
    return 0;
}

// ---- loading ---------------------------------------------------------------------------------------------------------

namespace {
bool read_all(FILE* f, void* p, size_t n) { return !n || std::fread(p, 1, n, f) == n; }

using Cv = dc_cv; // (not yet on the screen: the camera's x and y times the focal length, and its depth)

Cv* g_points; // the block being drawn, worked out: room for the largest
unsigned g_points_room;

int kind_of(uint8_t flags) {
    return flags & DCM_STRIP_BLEND ? (flags & DCM_STRIP_SUM ? SUM : flags & DCM_STRIP_ADDITIVE ? ADD : TR) : flags & DCM_STRIP_ALPHA_TEST ? PT : OP;
}

template <class T> bool keep(T*& to, const std::vector<T>& v) {
    if (!(to = static_cast<T*>(std::malloc(v.size() * sizeof(T) + 1)))) return false;
    if (!v.empty()) std::memcpy(static_cast<void*>(to), v.data(), v.size() * sizeof(T));
    return true;
}

void free_verts(Set& d) {
    for (uint32_t gi = 0; d.v && gi < d.n.ngroups; ++gi) std::free(d.v[gi]);
    std::free(d.v), d.v = nullptr;
}

// A car's set made into points, corners and blocks from its vertices, which go.
bool make_blocks(Set& d) {
    std::vector<Point> points;
    std::vector<Corner> corners(d.n.nverts);
    std::vector<Block> blocks;
    std::vector<uint16_t> of(d.n.nstrips);
    constexpr unsigned SLOTS = 1024;
    std::vector<uint16_t> slot(SLOTS); // the open block's points by their hash, 0xffff none
    unsigned most = 0;
    for (unsigned gi = 0; gi < d.n.ngroups; ++gi)
        for (int list = OP; list <= TR; ++list) {
            bool open = false;
            const dcm_group& g = d.g[gi];
            for (uint32_t si = g.first_strip, at = g.first_vert; si < g.first_strip + g.nstrips; at += d.s[si++].len) {
                const dcm_strip& s = d.s[si];
                const int kind = kind_of(s.flags);
                if (std::min(kind, int(TR)) != list) continue;
                const bool plain = s.mode == DCM_PRELIT || s.mode == DCM_SHADE;
                if (!plain && !d.normal) return false;
                for (int go = 0;; ++go) {
                    if (!open || go || blocks.back().kind != kind || blocks.back().mode != s.mode || blocks.back().mat != s.mat) {
                        blocks.push_back({uint32_t(points.size()), 0, s.mat, uint8_t(kind), s.mode});
                        std::fill(slot.begin(), slot.end(), uint16_t(0xffff));
                        open = true;
                    }
                    Block& b = blocks.back();
                    const size_t before = points.size();
                    for (uint32_t i = at; i < at + s.len; ++i) {
                        const Pv& v = d.v[gi][i - g.first_vert];
                        const uint32_t argb = d.colour[v.colour & (LAST - 1)];
                        Point p{{v.p[0], v.p[1], v.p[2]}, {uint8_t(argb), uint8_t(argb >> 8), uint8_t(argb >> 16), uint8_t(argb >> 24)}};
                        if (!plain)
                            for (int k = 0; k < 3; ++k) p.c[k] = uint8_t(d.normal[i][k]);
                        corners[i] = {{v.uv[0], v.uv[1]}, uint16_t(v.colour & LAST ? 1 : 0)};
                        if (s.mode == DCM_REFLECT) { // (its colour is a grey)
                            corners[i].uv[0] = int16_t(((argb & 255) * (argb >> 24) + 127) / 255), corners[i].uv[1] = 0;
                            p.c[3] = 255;
                        }
                        uint32_t h = 0;
                        for (int k = 0; k < 3; ++k) h = h * 31 + p.p[k];
                        for (uint8_t c : p.c) h = h * 31 + c;
                        for (h ^= h >> 10;; ++h) {
                            uint16_t& e = slot[h % SLOTS];
                            if (e == 0xffff) {
                                e = uint16_t(points.size() - b.first);
                                points.push_back(p);
                            } else if (std::memcmp(&points[b.first + e], &p, sizeof p) != 0) continue;
                            corners[i].point |= uint16_t(e * sizeof(Cv));
                            break;
                        }
                        if (points.size() - b.first >= SLOTS - 1) return false; // (a strip of a thousand points: no car has)
                    }
                    if (points.size() - b.first <= BLOCK || before == b.first) break;
                    points.resize(before); // full: the strip starts the next one
                }
                Block& b = blocks.back();
                b.n = uint16_t(points.size() - b.first);
                most = std::max(most, unsigned(b.n));
                of[si] = uint16_t(blocks.size() - 1);
            }
        }
    free_verts(d), std::free(d.normal), std::free(d.colour);
    d.normal = nullptr, d.colour = nullptr;
    if (most > g_points_room) {
        std::free(g_points);
        g_points_room = 0;
        if (!(g_points = static_cast<Cv*>(memalign(32, most * sizeof(Cv))))) return false;
        g_points_room = most;
    }
    return blocks.size() < 65536 && keep(d.point, points) && keep(d.corner, corners) && keep(d.block, blocks) && keep(d.block_of, of);
}

void release(pvr_ptr_t vram) {
    const auto s = std::find_if(g_shared.begin(), g_shared.end(), [&](const Shared& k) { return k.vram == vram; });
    if (s != g_shared.end()) {
        if (--s->users) return;
        g_shared.erase(s);
    }
    pvr_mem_free(vram);
}

uint64_t hash_of(const uint8_t* p, size_t n) { // FNV-1a, a word at a time
    uint32_t a = 2166136261u, b = 84696351u, w;
    for (; n >= 4; p += 4, n -= 4) std::memcpy(&w, p, 4), a = (a ^ w) * 16777619u, b = (b + w) * 16777619u ^ b >> 15;
    return uint64_t(a) << 32 | b;
}
} // namespace

extern "C" void dc_course_free(dc_course* c) {
    if (!c) return;
    for (int i = 0; i < c->ntex; ++i)
        if (c->tex[i].vram) release(c->tex[i].vram);
    std::free(c->tex), std::free(c->probe), std::free(c->mat), std::free(c->vis_data);
    for (Set& s : c->set)
        free_verts(s), std::free(s.g), std::free(s.s), std::free(s.grid), std::free(s.colour), std::free(s.lists), std::free(s.seen), std::free(s.in), std::free(s.nin), std::free(s.normal),
            std::free(s.point), std::free(s.corner), std::free(s.block), std::free(s.block_of);
    std::free(c);
}

constexpr unsigned kFor2d = 384; // KB of VRAM kept back for the 2D still to come (some 250 is in by then)

static dc_course* load(const char* path, bool car) {
    FILE* f = std::fopen(path, "rb");
    dc_course* c = f ? static_cast<dc_course*>(std::calloc(1, sizeof(dc_course))) : nullptr;
    uint8_t* dt = nullptr;
    size_t dt_cap = 0, left_out = 0, left_bytes = 0;
    dcm_header h;
    if (!c || !read_all(f, &h, sizeof h) || h.magic != DCM_MAGIC || h.ntex > 65535 || h.nprobes > 1024 || h.nmats > 65535)
        goto fail;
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
        const bool vq = (word >> 30) & 1;
        Tex& x = c->tex[i];
        x.tint = t.tint, x.clamp = t.clamp & 3;
        x.kb = uint16_t(bytes >> 10);
        if (head >= t.size) continue;
        const uint64_t hash = car ? hash_of(dt, t.size) : 0;
        const auto there = std::find_if(g_shared.begin(), g_shared.end(), [&](const Shared& s) { return car && s.hash == hash; });
        if (there != g_shared.end()) {
            x.vram = there->vram, ++there->users;
        } else {
            if (pvr_mem_available() <= bytes + kFor2d * 1024 || !(x.vram = pvr_mem_malloc(bytes))) {
                ++left_out, left_bytes += bytes;
                continue;
            }
            pvr_txr_load(dt + head, x.vram, bytes);
            if (car) g_shared.push_back({x.vram, hash, 1});
        }
        // the size and format from the .dt (its fDtSetTAParameters); a codebook under 256 entries starts the texture early
        uintptr_t addr = uintptr_t(x.vram);
        if (vq) addr = addr - 2048 + (size_t(dt[10]) + 1) * 8;
        x.mode2 = word & 0x3Fu;
        x.mode3 = (word & 0xFC000000u) | (0x1ffffffu & uint32_t(addr >> 3));
    }
    if (left_out)
        std::printf("WARNING: out of VRAM: %s: %u of %d textures (%u KB) not loaded, drawn flat (%u KB free, %u kept for the 2D)\n", path,
                    unsigned(left_out), c->ntex, unsigned(left_bytes >> 10), unsigned(pvr_mem_available() >> 10), kFor2d);
    std::free(dt);
    dt = nullptr;
    c->probe = static_cast<dcm_probe*>(std::malloc(sizeof(dcm_probe) * h.nprobes + 1));
    c->mat = static_cast<dcm_material*>(std::malloc(sizeof(dcm_material) * h.nmats + 1));
    if (!c->probe || !c->mat || !read_all(f, c->probe, sizeof(dcm_probe) * h.nprobes) || !read_all(f, c->mat, sizeof(dcm_material) * h.nmats)) goto fail;
    if (h.vis) {
        if (h.vis > 1024 * 1024 || !(c->vis_data = static_cast<uint8_t*>(std::malloc(h.vis))) || !read_all(f, c->vis_data, h.vis)) goto fail;
        c->vis = c->vis_data, c->vis_size = h.vis;
        const dcm_see* e = reinterpret_cast<const dcm_see*>(c->vis_data);
        if (h.vis > sizeof *e && e->magic == DCM_SEE_MAGIC) {
            if (e->vls > h.vis || e->nsteps < 2 || e->nsteps > 4096 || e->words != (e->nworld + e->nshine + 31) / 32 ||
                sizeof *e + e->nsteps * (sizeof(dcm_see_step) + e->words * 4) > e->vls)
                goto fail;
            c->see = e, c->vis += e->vls, c->vis_size -= e->vls;
            if (!c->vis_size) c->vis = nullptr;
        }
    }
    c->nprobes = int(h.nprobes), c->nmats = int(h.nmats);
    for (int k = 0; k < DCM_SETS * (car ? DCM_LEVELS : 1); ++k) {
        Set& d = c->set[k];
        if (!read_all(f, &d.n, sizeof d.n)) goto fail;
        d.g = static_cast<dcm_group*>(std::malloc(sizeof(dcm_group) * d.n.ngroups + 1));
        d.s = static_cast<dcm_strip*>(std::malloc(sizeof(dcm_strip) * d.n.nstrips + 1));
        d.v = static_cast<Pv**>(std::calloc(d.n.ngroups + 1, sizeof(Pv*)));
        d.grid = static_cast<Grid*>(std::malloc(sizeof(Grid) * d.n.ngroups + 1));
        d.lists = static_cast<uint8_t*>(std::calloc(d.n.ngroups + 1, 1));
        d.seen = static_cast<uint8_t*>(std::calloc(d.n.ngroups + 1, 1));
        d.in = static_cast<uint16_t*>(std::malloc(2 * d.n.ngroups + 2));
        d.nin = static_cast<unsigned*>(std::calloc(1, sizeof *d.nin));
        if (d.n.ngroups > 65535 || !d.in || !d.nin || !d.g || !d.s || !d.v || !d.grid || !d.lists || !d.seen || !read_all(f, d.g, sizeof(dcm_group) * d.n.ngroups) ||
            !read_all(f, d.s, sizeof(dcm_strip) * d.n.nstrips))
            goto fail;
        {
            // the vertices a group at a time (the groups' in file order), packed as they come
            const long base = std::ftell(f);
            std::vector<dcm_vert> in;
            std::vector<uint32_t> colours;
            std::vector<std::pair<uint32_t, uint16_t>> index;
            uint32_t most = 0;
            for (uint32_t gi = 0; gi < d.n.ngroups; ++gi) most = std::max(most, std::min(d.g[gi].nverts, d.n.nverts));
            in.reserve(most);
            for (uint32_t gi = 0; gi < d.n.ngroups; ++gi) {
                const dcm_group& g = d.g[gi];
                if (size_t(g.first_vert) + g.nverts > d.n.nverts) goto fail;
                in.resize(g.nverts);
                if (!(d.v[gi] = static_cast<Pv*>(std::malloc(sizeof(Pv) * g.nverts + 1)))) goto fail;
                if (std::fseek(f, base + long(g.first_vert) * long(sizeof(dcm_vert)), SEEK_SET) ||
                    !read_all(f, in.data(), sizeof(dcm_vert) * g.nverts) ||
                    !pack_group(in.data(), g.nverts, g, d.grid[gi], d.v[gi], colours, index))
                    goto fail;
            }
            if (std::fseek(f, base + long(d.n.nverts) * long(sizeof(dcm_vert)), SEEK_SET)) goto fail;
            d.colour = static_cast<uint32_t*>(std::malloc(4 * colours.size() + 4));
            if (!d.colour) goto fail;
            std::memcpy(d.colour, colours.data(), 4 * colours.size());
            if (d.n.normals && (!(d.normal = static_cast<int8_t(*)[4]>(std::malloc(4 * size_t(d.n.nverts) + 1))) ||
                                !read_all(f, d.normal, 4 * size_t(d.n.nverts))))
                goto fail;
        }
        for (uint32_t gi = 0; gi < d.n.ngroups; d.any |= d.lists[gi], ++gi)
            for (uint32_t si = 0, at = 0; si < d.g[gi].nstrips; ++si) {
                const dcm_strip& s = d.s[d.g[gi].first_strip + si];
                const uint8_t fl = s.flags;
                at += s.len;
                if (!s.len || at > d.g[gi].nverts) goto fail;
                d.v[gi][at - 1].colour |= LAST;
                d.lists[gi] |= uint8_t(1u << (fl & DCM_STRIP_BLEND ? TR : fl & DCM_STRIP_ALPHA_TEST ? PT : OP));
            }
        if (car && !make_blocks(d)) goto fail;
    }
    for (int k = 1; car && k < DCM_LEVELS; ++k) {
        c->level[k] = k;
        for (const Set* d = c->set + k * DCM_SETS; d < c->set + (k + 1) * DCM_SETS; ++d)
            for (uint32_t si = 0; si < d->n.nstrips; ++si)
                if (const int t = d->s[si].tex; t >= 0 && t < c->ntex && !c->tex[t].vram) c->level[k] = c->level[k - 1];
    }
    std::fclose(f);
    return c;
fail:
    if (f) std::fclose(f);
    std::free(dt);
    dc_course_free(c);
    return nullptr;
}

extern "C" dc_course* dc_course_load(const char* path) { return load(path, false); }
extern "C" dc_course* dc_car_load(const char* path) { return load(path, true); }

// ---- drawing ---------------------------------------------------------------------------------------------------------

namespace {

float depth_scale, focal, cx = 320, cy = 240;
float fog_most, fog_near; // the most fog, and its distance over the depth's scale; none: 0
int now_kind;
dc_stats* st;

const Tex* last_tex;
int last_head = -1; // kind x 2 + cull

void header(const Tex* t, int kind, bool cull) { // `t` null: untextured
    const int head = kind * 2 + cull;
    if (t == last_tex && head == last_head) return;
    last_tex = t, last_head = head, now_kind = kind;
    const pvr_poly_hdr_t& h = g_header[kind][cull][t ? 1 + t->clamp : 0];
    sq_header(h.cmd, h.mode1, t ? (h.mode2 & ~0x3Fu) | t->mode2 : h.mode2, t ? t->mode3 : h.mode3);
}

uint32_t scaled(uint32_t argb, float k) {
    return uint32_t(int(float(argb >> 24) * k)) << 24 | uint32_t(int(float(argb >> 16 & 255) * k)) << 16 |
           uint32_t(int(float(argb >> 8 & 255) * k)) << 8 | uint32_t(int(float(argb & 255) * k));
}

// A vertex on the screen, straight into the store queue.
inline void put(uint32_t cmd, float x, float y, float z, float u, float v, uint32_t argb, uint32_t oargb) {
    sq_vertex(cmd, x, y, z, u, v, argb, oargb);
}

// `n` vertices, all in front of the near plane, as one strip; `fogged`: some may be far enough for the fog.
void send_run(const Cv* c, int n, bool fogged) {
    const float x0 = cx, y0 = cy, ds = depth_scale, most = fog_most, near = fog_near;
    const bool fade = now_kind >= ADD; // (what is added fades out instead)
    st->verts += unsigned(n);
    for (int i = 0; i < n; ++i, ++c) {
        const float iz = shz_invf_fsrra(c->z);
        uint32_t argb = c->argb, fog = 0;
        if (fogged && near * iz < 1) { // GT3's, a vertex
            const float f = most * (1 - near * iz);
            if (fade) argb = scaled(argb, 1 - f);
            else fog = uint32_t(int(f * 255)) << 24;
        }
        put(i == n - 1 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX, x0 + c->x * iz, y0 - c->y * iz, iz * ds, c->u, c->v, argb, fog);
    }
}

#ifdef __sh__
// (dc_run.cpp)
struct dc_run {
    const uint32_t* colour;
    float uvs, ds;
    uint32_t cmd, index, last;
};
extern "C" uint32_t dc_run_strips(uint32_t sq, const Pv* v, unsigned n, const dc_run* k);
extern "C" uint32_t dc_run_strips_fogged(uint32_t sq, const Pv* v, unsigned n, const dc_run* k);
#endif

// Strips one after another, their colours the file's, all in front of the near plane (the PVR cuts what is off the screen):
// from the packed vertices through the matrix unit (screen_matrix) to the store queues.
void send_run_packed(const Pv* v, unsigned n, const uint32_t* colour, float uvs, bool fogged) {
#ifdef __sh__
    const dc_run k = {colour, uvs, depth_scale, PVR_CMD_VERTEX, LAST - 1u, PVR_CMD_VERTEX_EOL ^ PVR_CMD_VERTEX};
    pvr_dr_addr = (fogged ? dc_run_strips_fogged : dc_run_strips)(pvr_dr_addr, v, n, &k);
#else // (the same in C++)
    for (const Pv* const end = v + n; v != end; ++v) {
        const shz_vec4_t p = shz_xmtrx_transform_vec4(shz_vec4_init(float(v->p[0]), float(v->p[1]), float(v->p[2]), 1));
        const float iz = shz_invf_fsrra(p.w), f = p.x * iz;
        put(v->colour & LAST ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX, p.y * iz, p.z * iz, iz * depth_scale, float(v->uv[0]) * uvs,
            float(v->uv[1]) * uvs, colour[v->colour & (LAST - 1)], fogged && f > 0 ? uint32_t(int(f)) << 24 : 0);
    }
#endif
}

Cv lerp(const Cv& a, const Cv& b) {
    const float t = (kNear - a.z) / (b.z - a.z);
    return {0, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, kNear, a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t,
            t < 0.5f ? a.argb : b.argb, 0};
}

// A triangle clipped against the near plane, as a 3 or 4 vertex strip.
// `odd`: a strip's odd triangle, wound the other way.
void triangle(const Cv* strip, bool odd, bool fogged) {
    const Cv in[3] = {strip[odd], strip[!odd], strip[2]};
    Cv poly[4];
    int n = 0;
    for (int i = 0; i < 3; ++i) {
        const Cv &a = in[i], &b = in[(i + 1) % 3];
        if (a.z >= kNear) poly[n++] = a;
        if ((a.z >= kNear) != (b.z >= kNear)) poly[n++] = lerp(a, b);
    }
    if (n < 3) return;
    if (n == 4) std::swap(poly[2], poly[3]);
    send_run(poly, n, fogged);
}

// Past the left, right, top, bottom of the view (1 2 4 8), nearer than the near plane (16), past the PVR's range (32).
inline uint32_t outcode(const shz_vec3_t& p) {
    const float w = 320 * p.z, h = 240 * p.z, far = 4096 * p.z;
    return uint32_t((p.x < -w) | (p.x > w) << 1 | (p.y > h) << 2 | (p.y < -h) << 3 | (p.z < kNear) << 4 |
                    ((std::fabs(p.x) > far) | (std::fabs(p.y) > far)) << 5);
}

// Frame `m` (to the camera's) into the matrix unit, focal length and all; with the group's grid folded in, or not.
void load_matrix(const float m[12], const Grid* gr) {
    shz_vec4_t row[3];
    const float s = gr ? gr->step : 1;
    for (int r = 0; r < 3; ++r) {
        const float *a = m + r * 4, k = r < 2 ? focal : 1, ks = k * s;
        const float t = gr ? a[0] * gr->origin[0] + a[1] * gr->origin[1] + a[2] * gr->origin[2] + a[3] : a[3];
        row[r] = shz_vec4_init(a[0] * ks, a[1] * ks, a[2] * ks, t * k);
    }
    shz_xmtrx_load_rows_3x4(&row[0], &row[1], &row[2]);
}

// The same for send_run_packed: the screen's x and y times the depth, and the depth, in the last three rows; in
// the first the fog (0..255, below 0 for none) times the depth.
void screen_matrix(const float m[12], const Grid& gr) {
    shz_vec4_t row[4];
    const float s = gr.step, fx[3] = {focal, -focal, 1}, c[3] = {cx, cy, 0};
    float w[4];
    for (int r = 2; r >= 0; --r) {
        const float* a = m + r * 4;
        float q[4] = {a[0] * s, a[1] * s, a[2] * s, a[0] * gr.origin[0] + a[1] * gr.origin[1] + a[2] * gr.origin[2] + a[3]};
        if (r == 2) std::memcpy(w, q, sizeof w);
        for (int k = 0; k < 4; ++k) q[k] = q[k] * fx[r] + w[k] * c[r];
        row[1 + r] = shz_vec4_init(q[0], q[1], q[2], q[3]);
    }
    const float most = fog_most * 255;
    row[0] = shz_vec4_init(w[0] * most, w[1] * most, w[2] * most, (w[3] - fog_near) * most);
    shz_xmtrx_load_rows_4x4(&row[0], &row[1], &row[2], &row[3]);
}

// The scenery nodes GT3 draws from `eye` (Visibility::visible: the cell's nearest view point), a bit each.
uint32_t in_view[2048 / 32];

enum { SEEN = 1, SIDES = 2, CUT = 4, FOGGED = 8 }; // in view; partly off the screen; across the near plane; far enough for fog

// What shows from where the eye is (dcm_see), a bit a group: the scenery's, then the shine's. Null: not known there.
const uint32_t* shown;

// How much of one group is in view (matrix loaded without a grid): not at all with all eight corners past one plane.
inline __attribute__((always_inline)) void look_at_group(const Set& d, unsigned gi, unsigned& n, bool far) {
    const dcm_group& g = d.g[gi];
    uint32_t all = 0x7f, some = 0;
    float deepest = 0;
    for (int c = 0; c < 8; ++c) {
        const shz_vec3_t p = shz_xmtrx_transform_point3(
            shz_vec3_init(c & 1 ? g.hi[0] : g.lo[0], c & 2 ? g.hi[1] : g.lo[1], c & 4 ? g.hi[2] : g.lo[2]));
        const uint32_t o = outcode(p) | uint32_t(far && p.z > kFar) << 6;
        all &= o, some |= o;
        if (p.z > deepest) deepest = p.z;
    }
    if (all & ~32u) return;
    d.seen[gi] = uint8_t(SEEN | (some & 15 ? SIDES : 0) | (some & 48 ? CUT : 0) | (fog_most > 0 && deepest > fog_near ? FOGGED : 0));
    d.in[n++] = uint16_t(gi);
}

// The groups in view into d.in and d.seen. `bits`: of these alone, from bit `from`.
void look_at(const Set& d, int list, bool far, bool nodes, const uint32_t* bits = nullptr, unsigned from = 0) {
    unsigned n = 0;
    if (bits) {
        const unsigned end = from + d.n.ngroups;
        for (unsigned w = from >> 5; w << 5 < end; ++w) {
            uint32_t b = bits[w];
            if (w << 5 < from) b &= ~0u << (from & 31);
            for (unsigned at = w << 5; b; b >>= 1, ++at)
                if (b & 1) {
                    if (at >= end) break;
                    if (list < 0 || d.lists[at - from] >> list & 1) look_at_group(d, at - from, n, far);
                }
        }
    } else {
        for (unsigned gi = 0; gi < d.n.ngroups; ++gi) {
            if (list >= 0 && !(d.lists[gi] >> list & 1)) continue;
            if (const uint32_t node = d.g[gi].node; nodes && node < 2048 && !(in_view[node >> 5] >> (node & 31) & 1)) continue;
            look_at_group(d, gi, n, far);
        }
    }
    *d.nin = n;
}

// A strip through the matrix unit into `o`. `codes`: with its outcodes; their and in the low half, their or in the high.
uint32_t transform(const Pv* v, int n, Cv* o, const uint32_t* colour, float uvs, bool codes) {
    uint32_t all = 63, some = 0;
    for (int i = 0; i < n; ++i, ++v, ++o) {
        __builtin_prefetch(v + 4);
        const shz_vec3_t p = shz_xmtrx_transform_point3(shz_vec3_init(float(v->p[0]), float(v->p[1]), float(v->p[2])));
        o->x = p.x, o->y = p.y, o->z = p.z;
        o->u = float(v->uv[0]) * uvs, o->v = float(v->uv[1]) * uvs, o->argb = colour[v->colour & (LAST - 1)];
        const uint32_t c = codes ? outcode(p) : 0;
        o->oc = c, all &= c, some |= c;
    }
    return all | some << 16;
}

// What the strips coloured as they are drawn need (dcm.h's modes), in the frame of the set's model.
struct Look {
    float eye[3], above[3];       // the eye, and the sheen's viewer 2 m above it
    float x[3], y[3], z[3];       // the camera's right, up and back
    const dc_lights* l;           // null: none
    float dir[4][3], half[4][3];  // the lights' directions, and half way to the eye's
    float lamp, reflection;
    const Tex* map;               // what a car mirrors: the nearest map
    float shade[4];               // DCM_SHADE: 0..255 r g b, x the alpha
};

struct World { // the frame's camera and course
    const dc_course* c;
    const dc_env* env;
    float cam[12], eye[3];
    const float *x, *y;
    float z[3];
} W;

inline float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline float pos(float v) { return 0.5f * (v + std::fabs(v)); }
inline uint32_t byte(float v) { return v >= 255 ? 255u : uint32_t(int(v)); } // (int: one ftrc; unsigned is a branch more)
inline uint32_t pack(uint32_t a, float r, float g, float b) { return a << 24 | byte(r) << 16 | byte(g) << 8 | byte(b); }

// x^p for the VU programs' exponents
float power(float x, int p) {
    float r = 1;
    for (; p; p >>= 1, x *= x)
        if (p & 1) r *= x;
    return r;
}

void back(const float m[12], const float v[3], float o[3]) { // a world direction in the frame of rigid m
    for (int k = 0; k < 3; ++k) o[k] = v[0] * m[k] + v[1] * m[4 + k] + v[2] * m[8 + k];
}

Look look_of(const float m[12], const dc_lights* l) {
    Look o{};
    const float d[3] = {W.eye[0] - m[3], W.eye[1] - m[7], W.eye[2] - m[11]};
    back(m, d, o.eye), back(m, W.x, o.x), back(m, W.y, o.y), back(m, W.z, o.z);
    for (int k = 0; k < 3; ++k) o.above[k] = o.eye[k] + 2.0f * o.y[k];
    o.l = l;
    for (int i = 0; l && i < l->n; ++i) {
        back(m, l->dir[i], o.dir[i]);
        for (int k = 0; k < 3; ++k) o.half[i][k] = o.dir[i][k] + o.z[k];
        const float s = shz_inv_sqrtf(dot3(o.half[i], o.half[i]) + 1e-12f);
        for (float& h : o.half[i]) h *= s;
    }
    return o;
}

// What a material makes of a Look's lights, once for the strips that share both.
struct Paint {
    const dcm_material* mt = nullptr;
    int lights, shine, glint;
    bool specular;
    float base[3], kd[4][3], ks[4][3];
    float dir[4][3], half[4][3]; // the Look's, for normals in 1/127
    void (*quick)(const Point*, Cv*, unsigned, const dc_car_lamp*); // dc_car.cpp's loop for it, null: light_points
    dc_car_lamp lamp;
    shz_vec4_t colour[3]; // the matrix unit's rows for that
};

void mix(Paint& o, const dcm_material& mt, const Look& k) {
    const float full = 255.0f * mt.scale;
    o.mt = &mt, o.lights = k.l ? k.l->n : 0;
    o.shine = int(mt.shininess + 0.5f), o.glint = mt.shininess < 6 ? 4 : mt.shininess < 12 ? 8 : 16;
    o.specular = o.shine > 0 && mt.specular[0] + mt.specular[1] + mt.specular[2] > 0;
    for (int j = 0; j < 3; ++j) {
        o.base[j] = (mt.emission[j] + mt.lamp[j] * k.lamp + (k.l ? k.l->ambient[j] * mt.ambient[j] : 0)) * full;
        for (int i = 0; i < o.lights; ++i) {
            o.kd[i][j] = k.l->diffuse[i][j] * mt.diffuse[j] * full, o.ks[i][j] = k.l->specular[i][j] * mt.specular[j] * full;
            o.dir[i][j] = k.dir[i][j] * (1.0f / 127), o.half[i][j] = k.half[i][j] * (1.0f / 127);
        }
    }
    o.quick = nullptr;
    if (o.lights != 1 || (o.specular && o.shine != 8 && o.shine != 16)) return;
    bool sat = false;
    const float shine = !o.specular ? 0 : o.shine == 8 ? 1.0f / 256 : 1.0f / 65536; // (the loops leave out the halves)
    for (int j = 0; j < 3; ++j) {
        if (o.base[j] < 0 || o.kd[0][j] < 0 || (o.specular && o.ks[0][j] < 0)) return;
        sat |= o.base[j] + o.kd[0][j] * 1.02f >= 255;
        o.colour[j] = shz_vec4_init(o.kd[0][j] * 0.5f, o.specular ? o.ks[0][j] * shine : 0, 0, o.base[j]);
        o.lamp.dir[j] = o.dir[0][j], o.lamp.half[j] = o.half[0][j];
    }
    o.quick = !o.specular ? (sat ? dc_car_light_sat : dc_car_light) : o.shine == 8 ? dc_car_light_8 : dc_car_light_16;
}

inline float dot(const float* a, float x, float y, float z) { return shz_dot6f(a[0], a[1], a[2], x, y, z); }

// A strip of the road's sheen: the light in the ray from the viewer 2 m above the eye, mirrored: (p.l - 2 p.n l.n) / |p|, to
// the glint'th power. Zero: none on it that 16 bits a pixel show, and it need not be placed.
uint32_t sheen_strip(uint32_t* o, const Pv* v, const Grid& gr, const int8_t (*nb)[4], int n, const uint32_t* colour, const Paint& paint,
                     const Look& k) {
    const float x0 = gr.origin[0] - k.above[0], y0 = gr.origin[1] - k.above[1], z0 = gr.origin[2] - k.above[2], step = gr.step;
    const float lx = k.dir[0][0], ly = k.dir[0][1], lz = k.dir[0][2];
    const float r = paint.ks[0][0] * (1.0f / 255), g = paint.ks[0][1] * (1.0f / 255), b = paint.ks[0][2] * (1.0f / 255);
    constexpr float twice = -2.0f / (127 * 127);
    uint32_t lit = 0;
    for (int i = 0; i < n; ++i, ++v) {
        o[i] = 0xff000000u;
        const uint32_t a = colour[v->colour & (LAST - 1)] >> 24;
        if (!a) continue;
        const float x = x0 + float(v->p[0]) * step, y = y0 + float(v->p[1]) * step, z = z0 + float(v->p[2]) * step;
        const float nx = float(nb[i][0]), ny = float(nb[i][1]), nz = float(nb[i][2]);
        const float in = shz_dot6f(x, y, z, lx, ly, lz) + twice * shz_dot6f(x, y, z, nx, ny, nz) * shz_dot6f(lx, ly, lz, nx, ny, nz);
        if (in <= 0) continue;
        float c = in * shz_inv_sqrtf_fsrra(shz_dot6f(x, y, z, x, y, z));
        c *= c, c *= c;
        if (paint.glint > 4) c *= c;
        if (paint.glint > 8) c *= c;
        c *= float(a);
        o[i] = pack(255, r * c, g * c, b * c);
        lit |= o[i] & 0xfcfcfc;
    }
    return lit;
}

// A course's strip that mirrors: its colours (and texture coordinates) by its mode: `p` its vertices' places, `nb` their normals. Zero: no light on it to see.
uint32_t colour_strip(Cv* sv, const Pv* v, const Grid& gr, const int8_t (*nb)[4], int n, const dcm_strip& s, const Paint& paint,
                      const Look& k) {
    constexpr float unit = 1.0f / 127;
    const dcm_material& mt = *paint.mt;
    // chunk kind 3's frame: turned 45 degrees about y, or 225 (view3d.cpp)
    float turn = 1, pano_u = 0.75f;
    if (s.mode == DCM_PANORAMA) {
        const float to = mt.has_point ? mt.point[0] - k.eye[0] + mt.point[1] - k.eye[1] + mt.point[2] - k.eye[2] : -(k.z[0] + k.z[1] + k.z[2]);
        if (to <= 0) turn = -1, pano_u = 0.25f;
    }
    const float* eye = k.eye;
    const float from[3] = {gr.origin[0] - eye[0], gr.origin[1] - eye[1], gr.origin[2] - eye[2]};
    uint32_t lit = 0;
    for (int i = 0; i < n; ++i) {
        Cv& o = sv[i];
        const uint32_t a = o.argb >> 24;
        const float nn[3] = {float(nb[i][0]) * unit, float(nb[i][1]) * unit, float(nb[i][2]) * unit};
        // the ray from the eye, mirrored
        float d[3] = {from[0] + float(v[i].p[0]) * gr.step, from[1] + float(v[i].p[1]) * gr.step, from[2] + float(v[i].p[2]) * gr.step};
        const float one = shz_inv_sqrtf(dot(d, d[0], d[1], d[2]) + 1e-12f);
        d[0] *= one, d[1] *= one, d[2] *= one;
        const float vn = dot(d, nn[0], nn[1], nn[2]), r[3] = {d[0] - 2 * vn * nn[0], d[1] - 2 * vn * nn[1], d[2] - 2 * vn * nn[2]};
        const float w = float(a) * (1.0f / 255);
        const float in = 0.5f * (vn - std::fabs(vn));
        o.argb = pack(255, float(o.argb >> 16 & 255) * pos(mt.c0[0] + mt.c1[0] * in) * w,
                      float(o.argb >> 8 & 255) * pos(mt.c0[1] + mt.c1[1] * in) * w, float(o.argb & 255) * pos(mt.c0[2] + mt.c1[2] * in) * w);
        lit |= o.argb & 0xfcfcfc;
        if (s.mode == DCM_PANORAMA) {
            const float c = 0.70710678f * turn, x = c * (r[0] - r[2]), z = c * (r[0] + r[2]), p = x - z, q = x + z;
            const float u = p >= 0 && q >= 0 ? z / x : p < 0 && q >= 0 ? 2 - x / z : p < 0 ? 4 + z / x : 6 - x / z;
            o.u = pano_u - u * 0.125f;
            o.v = 0.5f + W.env->panorama[1] - W.env->panorama[0] * (1.0f / 6) * (r[1] * r[1] * r[1] + 2 * r[1]);
            continue;
        }
        const float e[3] = {dot(k.x, r[0], r[1], r[2]), dot(k.y, r[0], r[1], r[2]), dot(k.z, r[0], r[1], r[2])};
        const float m = 0.5f * shz_inv_sqrtf(e[0] * e[0] + e[1] * e[1] + (e[2] + 1) * (e[2] + 1) + 1e-12f); // DCM_SPHERE
        o.u = 0.5f + e[0] * m, o.v = 0.5f - e[1] * m;
    }
    return lit;
}

// A strip's vertices on the screen as runs of triangles: those wholly off one side left out, those across the near plane cut.
void send_strip(const Cv* sv, int n, bool fogged) {
    for (int j = 0; j + 2 < n;) {
        const uint32_t and3 = sv[j].oc & sv[j + 1].oc & sv[j + 2].oc, or3 = sv[j].oc | sv[j + 1].oc | sv[j + 2].oc;
        if (and3 & 15) {
            ++j;
            continue;
        }
        if (or3 & 48) {
            triangle(&sv[j], j & 1, fogged);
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
        if (j & 1) {
            const Cv& c = sv[j];
            const float iz = shz_invf_fsrra(c.z);
            put(PVR_CMD_VERTEX, cx + c.x * iz, cy - c.y * iz, iz * depth_scale, c.u, c.v, c.argb, 0); // (in no triangle seen)
        }
        send_run(&sv[j], count, fogged);
        j = k + 1;
    }
}

// (into `shown`; false: the eye is not over the road)
bool find_shown(const dc_course* c, const float eye[3]) {
    shown = nullptr;
    if (!c->see) return false;
    const dcm_see& e = *c->see;
    const dcm_see_step* const step = reinterpret_cast<const dcm_see_step*>(&e + 1);
    unsigned best = 0;
    float least = 3e38f;
    for (unsigned i = 0; i < e.nsteps; ++i) {
        const float x = step[i].p[0] - eye[0], y = step[i].p[1] - eye[1], z = step[i].p[2] - eye[2], q = x * x + y * y + z * z;
        if (q < least) least = q, best = i;
    }
    const dcm_see_step &s = step[best], &t = step[best + 1 < e.nsteps ? best + 1 : 0];
    const float x = eye[0] - s.p[0], z = eye[2] - s.p[2], along = x * s.d[0] + z * s.d[1], left = x * s.d[1] - z * s.d[0];
    const float gx = t.p[0] - s.p[0], gz = t.p[2] - s.p[2], gap2 = gx * gx + gz * gz;
    const float up = eye[1] - s.p[1] - (t.p[1] - s.p[1]) * along * shz_inv_sqrtf(gap2 + 1);
    if (along * along > gap2 || left > s.left + 1 || -left > s.right + 1 || up < DCM_SEE_LOW - 1 || up > DCM_SEE_HIGH + 1) return false;
    shown = reinterpret_cast<const uint32_t*>(step + e.nsteps) + best * e.words;
    return true;
}

// (into in_view; false: all are)
bool find_nodes(const dc_course* c, const float eye[3]) {
    if (!c->vis) return false;
    const auto u16_at = [&](uint32_t o) { return uint32_t(*reinterpret_cast<const uint16_t*>(c->vis + (o < c->vis_size - 1 ? o & ~1u : 0))); };
    const auto u32_at = [&](uint32_t o) { return *reinterpret_cast<const uint32_t*>(c->vis + (o < c->vis_size - 3 ? o & ~3u : 0)); };
    const auto f32_at = [&](uint32_t o) { return *reinterpret_cast<const float*>(c->vis + (o < c->vis_size - 3 ? o & ~3u : 0)); };
    const int nx = int(u16_at(0x10)), nz = int(u16_at(0x12));
    const int ix = std::clamp(int((eye[0] - f32_at(0x18)) * float(nx) * f32_at(0x28)), 0, nx - 1);
    const int iz = std::clamp(int((eye[2] - f32_at(0x1C)) * float(nz) * f32_at(0x2C)), 0, nz - 1);
    uint32_t best = 0;
    float least = 3e38f;
    for (uint32_t at = u32_at(u32_at(0x14) + 4 * uint32_t(iz * nx + ix)), p; (p = u32_at(at)) != 0; at += 4) {
        const float d[3] = {f32_at(p + 4) - eye[0], f32_at(p + 8) - eye[1], f32_at(p + 12) - eye[2]}, q = dot3(d, d);
        if (q < least) least = q, best = u32_at(p);
    }
    if (!best) return false;
    std::memset(in_view, 0, sizeof in_view);
    for (uint32_t n = u16_at(best); n; --n)
        if (const uint32_t k = u16_at(best + 2 * n); k < 2048) in_view[k >> 5] |= 1u << (k & 31);
    return true;
}

// The set's strips of one list (OP, PT or TR: TR takes the added ones too). `m`: its frame to the camera's. `course`: a
// course's set, looked at once a frame (list OP comes first).
void draw_set(const dc_course* c, const Set& d, const float m[12], int list, bool far, const Look* look, bool course = false, bool nodes = false) {
    static std::vector<Cv> buf;
    static std::vector<uint32_t> sheen; // (as many)
    if (course ? list == OP && d.any : d.any >> list & 1) {
        PERF_MARK(PM_IN_VIEW);
        load_matrix(m, nullptr);
        const bool shine = &d == &c->set[DCM_SHINE];
        look_at(d, course ? -1 : list, far, nodes, far ? shown : nullptr, shine && shown ? c->see->nworld : 0);
    }
    if (!(d.any >> list & 1)) return;
    Paint paint;
    for (const uint16_t *at = d.in, *end = at + *d.nin; at < end; ++at) {
        const unsigned gi = *at;
        const dcm_group& g = d.g[gi];
        const unsigned seen = d.seen[gi];
        if (!(d.lists[gi] >> list & 1)) continue;
        st->groups++;
        const Grid& gr = d.grid[gi];
        const float uvs = gr.uv_step;
        const bool fogged = seen & FOGGED, whole = !(seen & (SIDES | CUT)), ahead = !(seen & CUT);
        int loaded = 0; // the matrix unit: 1 load_matrix's, 2 screen_matrix's
        const Pv* v = d.v[gi];
        const int8_t(*nb)[4] = d.normal ? d.normal + g.first_vert : nullptr;
        const dcm_strip* sp = d.s + g.first_strip;
        for (unsigned si = 0, n; si < g.nstrips; ++si, v += n, nb += nb ? n : 0) {
            const dcm_strip& s = sp[si];
            n = s.len;
            const int kind = kind_of(s.flags);
            if ((kind >= ADD ? TR : kind) != list) continue;
            const bool cull = s.flags & DCM_STRIP_CULL;
            const Tex* t = s.tex >= 0 && s.tex < c->ntex ? &c->tex[s.tex] : nullptr;
            const bool flat = t && !t->vram; // not in VRAM: its mean colour, modulated
            if (ahead && s.mode == DCM_PRELIT && !flat && kind < ADD) {
                header(t, kind, cull);
                if (loaded != 2) screen_matrix(m, gr), loaded = 2;
                // the strips after it that are drawn alike go with it
                while (si + 1 < g.nstrips && sp[si + 1].tex == s.tex && sp[si + 1].flags == s.flags && sp[si + 1].mode == s.mode)
                    n += sp[++si].len, st->strips++;
                st->strips++, st->verts += n, st->fast += n;
                send_run_packed(v, n, d.colour, uvs, fogged);
                continue;
            }
            if (s.mode != DCM_PRELIT && !look) continue;
            if (s.mode != DCM_PRELIT && (s.mode < DCM_SHEEN || s.mode == DCM_REFLECT || s.mode == DCM_SHADE || !nb || s.mat >= c->nmats)) continue; // (a car's)
            if (buf.size() < n) buf.resize(n), sheen.resize(n);
            Cv* const strip = buf.data();
            if (s.mode != DCM_PRELIT && paint.mt != &c->mat[s.mat]) mix(paint, c->mat[s.mat], *look);
            if (s.mode == DCM_SHEEN && (!paint.lights || !sheen_strip(sheen.data(), v, gr, nb, int(n), d.colour, paint, *look)) && kind >= ADD) continue; // (adds nothing)
            if (loaded != 1) load_matrix(m, &gr), loaded = 1;
            const uint32_t codes = transform(v, int(n), strip, d.colour, uvs, !whole);
            if (codes & 15) continue; // wholly past one side
            const auto send = [&] {
                if (codes >> 16) send_strip(strip, int(n), fogged);
                else st->strips++, send_run(strip, int(n), fogged);
            };
            if (s.mode == DCM_SHEEN) {
                for (unsigned j = 0; j < n; ++j) strip[j].argb = paint.lights ? sheen[j] : 0xff000000u;
            } else if (s.mode != DCM_PRELIT) {
                if (!colour_strip(strip, v, gr, nb, int(n), s, paint, *look) && kind >= ADD) continue; // (adds nothing)
            }
            if (flat) {
                for (unsigned j = 0; j < n; ++j) {
                    const uint32_t a = strip[j].argb, b = t->tint;
                    strip[j].argb = (a & 0xff000000u) | ((a >> 16 & 255) * (b >> 16 & 255) / 255) << 16 |
                                    ((a >> 8 & 255) * (b >> 8 & 255) / 255) << 8 | (a & 255) * (b & 255) / 255;
                }
                t = nullptr;
            }
            header(t, kind, cull);
            send();
        }
    }
}

// ---- a car: its points worked out a block at a time ----------------------------------------------------------------------

// Where the points are for a car across the near plane: the camera's (load_matrix), and their outcodes.
void place_cut(const Point* v, unsigned n, Cv* o) {
    for (const Point* const end = v + n; v != end; ++v, ++o) {
        const shz_vec3_t p = shz_xmtrx_transform_point3(shz_vec3_init(float(v->p[0]), float(v->p[1]), float(v->p[2])));
        o->x = p.x, o->y = p.y, o->z = p.z, o->oc = outcode(p);
    }
}

inline float normal(const Point& v, int k) { return float(int8_t(v.c[k])); }

void light_points(const Point* v, unsigned n, Cv* o, const Paint& p) {
    for (const Point* const end = v + n; v != end; ++v, ++o) {
        const float x = normal(*v, 0), y = normal(*v, 1), z = normal(*v, 2);
        float r = p.base[0], g = p.base[1], b = p.base[2];
        for (int q = 0; q < p.lights; ++q) {
            const float d = dot(p.dir[q], x, y, z);
            if (d > 0) r += p.kd[q][0] * d, g += p.kd[q][1] * d, b += p.kd[q][2] * d;
            if (!p.specular) continue;
            float h = dot(p.half[q], x, y, z);
            if (h <= 0) continue;
            h = power(h, p.shine);
            r += p.ks[q][0] * h, g += p.ks[q][1] * h, b += p.ks[q][2] * h;
        }
        o->argb = pack(v->c[3], pos(r), pos(g), pos(b)); // (a light may be negative)
    }
}

// The ray from the eye to a point, mirrored in it; `vn` how squarely it meets it.
struct Mirror {
    float from[3], step;
    Mirror(const Grid& gr, const float eye[3]) : from{gr.origin[0] - eye[0], gr.origin[1] - eye[1], gr.origin[2] - eye[2]}, step(gr.step) {}
    float operator()(const Point& v, float r[3]) const {
        constexpr float unit = 1.0f / 127;
        const float nx = normal(v, 0) * unit, ny = normal(v, 1) * unit, nz = normal(v, 2) * unit;
        float x = from[0] + float(v.p[0]) * step, y = from[1] + float(v.p[1]) * step, z = from[2] + float(v.p[2]) * step;
        const float one = shz_inv_sqrtf(shz_dot6f(x, y, z, x, y, z) + 1e-12f);
        x *= one, y *= one, z *= one;
        const float vn = shz_dot6f(x, y, z, nx, ny, nz), two = 2 * vn;
        r[0] = x - two * nx, r[1] = y - two * ny, r[2] = z - two * nz;
        return vn;
    }
};

void sheen_points(const Point* v, unsigned n, Cv* o, const Grid& gr, const Paint& paint, const Look& k) {
    const Mirror mirror(gr, k.above);
    for (const Point* const end = v + n; v != end; ++v, ++o) {
        o->argb = 0xff000000u;
        if (!v->c[3] || !paint.lights) continue;
        float r[3];
        mirror(*v, r);
        const float g = dot(k.dir[0], r[0], r[1], r[2]);
        if (g <= 0) continue;
        const float c = power(g, paint.glint) * float(v->c[3]) * (1.0f / 255);
        o->argb = pack(255, paint.ks[0][0] * c, paint.ks[0][1] * c, paint.ks[0][2] * c);
    }
}

// The most a material's reflection has over 1, which the vertex colour has not: into its alpha instead.
float gain_of(const dcm_material& mt) {
    float g = 1;
    for (int j = 0; j < 3; ++j) g = std::max({g, mt.c0[j], mt.c0[j] - mt.c1[j]});
    return g;
}

// Where direction `d` mirrored in normal `n` is on the map: GT3 reads its map with the angle from the eye squeezed (sin half
// of it x 0.9) and tilted 15 degrees up; the result's place on the map (dcm_probe), from its middle.
void mirrored(const float d[3], const float n[3], const Look& k, float uv[2]) {
    const float two = 2 * dot3(d, n), r[3] = {d[0] - two * n[0], d[1] - two * n[1], d[2] - two * n[2]};
    const float e0 = dot3(k.x, r), e1 = dot3(k.y, r), e2 = dot3(k.z, r);
    const float s2 = 0.405f * (1 - e2), c2 = 0.5f * (1 + e2) + 1e-4f, g = 0.9f * (1 - s2) * shz_inv_sqrtf((1 - s2) * c2);
    const float ex = e0 * g, ey = e1 * g, ez = 1 - 2 * s2;
    float w[3];
    for (int j = 0; j < 3; ++j) w[j] = W.x[j] * ex + (0.966f * W.y[j] - 0.259f * W.z[j]) * ey + (0.259f * W.y[j] + 0.966f * W.z[j]) * ez;
    const float h = 0.5f * DCM_ENV_SCALE * shz_invf_fsrra(0.05f + pos(0.95f + w[1]));
    uv[0] = w[0] * h, uv[1] = w[2] * h;
    const float far2 = uv[0] * uv[0] + uv[1] * uv[1];
    if (far2 <= 0.24f) return;
    const float rim = 0.49f * shz_inv_sqrtf(far2);
    uv[0] *= rim, uv[1] *= rim;
}

// A car's mirror, near enough: one direction from the eye for all of it, and the place on the map a straight line of the
// normal (a n + b), the closest to `mirrored` for the normals that face the eye. A point is then one matrix.
struct Gloss {
    float d[3];     // from the eye
    float uv[2][4]; // a and b
};

void fit(Gloss& o, const Look& k, const float middle[3]) {
    for (int j = 0; j < 3; ++j) o.d[j] = middle[j] - k.eye[j];
    const float one = shz_inv_sqrtf(dot3(o.d, o.d) + 1e-12f);
    for (float& x : o.d) x *= one;
    float m[4][6] = {}; // least squares: the normals' products, and with u and v
    for (int y = 0; y < 2; ++y)
        for (int x = -1; x < 2; ++x)
            for (int z = -1; z < 2; ++z) { // (a car's normals: none much below level)
                if (!x && !y && !z) continue;
                const float s = shz_inv_sqrtf(float(x * x + y * y + z * z)), n[3] = {float(x) * s, float(y) * s, float(z) * s};
                const float weight = 0.02f + pos(-dot3(o.d, n));
                float a[6] = {n[0], n[1], n[2], 1};
                mirrored(o.d, n, k, a + 4);
                for (int r = 0; r < 4; ++r)
                    for (int c = r; c < 6; ++c) m[r][c] += weight * a[r] * a[c];
            }
    for (int r = 0; r < 4; ++r) { // (symmetric: no pivots needed)
        const float by = 1 / m[r][r];
        for (int q = r + 1; q < 4; ++q) {
            const float f = m[r][q] * by;
            for (int c = q; c < 6; ++c) m[q][c] -= f * m[r][c];
        }
    }
    for (int q = 0; q < 2; ++q)
        for (int r = 3; r >= 0; --r) {
            float v = m[r][4 + q];
            for (int c = r + 1; c < 4; ++c) v -= m[r][c] * o.uv[q][c];
            o.uv[q][r] = v / m[r][r];
        }
}

// The points' places on the map and their colour, the material's by how squarely the eye meets them. The alpha is the corners'.
void gloss_points(const Point* v, unsigned n, Cv* o, const dcm_material& mt, const Gloss& k) {
    constexpr float unit = 1.0f / 127;
    const auto row = [&](const float* a, float by, float more) { return shz_vec4_init(a[0] * by, a[1] * by, a[2] * by, more); };
    const shz_vec4_t none = shz_vec4_init(0, 0, 0, 0), x = row(k.uv[0], unit, 0.5f + k.uv[0][3]), y = row(k.uv[1], unit, 0.5f + k.uv[1][3]);
    const bool grey = mt.c0[0] == mt.c0[1] && mt.c0[0] == mt.c0[2] && mt.c1[0] == mt.c1[1] && mt.c1[0] == mt.c1[2];
    if (grey && mt.c0[0] <= 1 && mt.c1[0] >= 0 && mt.c1[0] <= mt.c0[0]) { // nearly all
        const shz_vec4_t z = row(k.d, 127.5f * mt.c1[0] * unit, 0);
        shz_xmtrx_load_rows_4x4(&x, &y, &z, &none);
        const float full = 255 * mt.c0[0];
        dc_car_gloss(v, o, n, &full);
        return;
    }
    const shz_vec4_t z = row(k.d, 0.5f * unit, 0);
    shz_xmtrx_load_rows_4x4(&x, &y, &z, &none);
    const float full = 255.0f / gain_of(mt);
    const float c0[3] = {mt.c0[0] * full, mt.c0[1] * full, mt.c0[2] * full}, c1[3] = {mt.c1[0] * full, mt.c1[1] * full, mt.c1[2] * full};
    for (const Point* const end = v + n; v != end; ++v, ++o) {
        const shz_vec4_t p = shz_xmtrx_transform_vec4(shz_vec4_init(normal(*v, 0), normal(*v, 1), normal(*v, 2), 1));
        const float in = p.z - std::fabs(p.z);
        o->u = p.x, o->v = p.y, o->argb = pack(0, pos(c0[0] + c1[0] * in), pos(c0[1] + c1[1] * in), pos(c0[2] + c1[2] * in));
    }
}

// What the strips of a block are sent with.
struct Send {
    float uvs;      // DCM_REFLECT: 0, the points' own
    float share;    // of the corners' alpha (DCM_REFLECT)
    uint32_t tint;  // a texture not in VRAM: its mean colour; 0 none
};

inline uint32_t tinted(uint32_t a, uint32_t b) {
    return (a & 0xff000000u) | ((a >> 16 & 255) * (b >> 16 & 255) / 255) << 16 | ((a >> 8 & 255) * (b >> 8 & 255) / 255) << 8 |
           (a & 255) * (b & 255) / 255;
}

inline void finish(const Corner& q, const Cv& p, const Send& s, float& u, float& v, uint32_t& argb) {
    argb = p.argb;
    if (s.uvs == 0) u = p.u, v = p.v, argb |= byte(float(q.uv[0]) * s.share) << 24;
    else u = float(q.uv[0]) * s.uvs, v = float(q.uv[1]) * s.uvs;
    if (s.tint) argb = tinted(argb, s.tint);
}

// `n` corners, strips one after another, from the block's points.
void send_corners(const Corner* q, unsigned n, const Send& s) {
    st->verts += n;
#ifdef __sh__
    if (s.uvs == 0 ? s.share <= 1 : !s.tint) {
        if (s.uvs == 0) {
            const dc_sending_mirror k = {uint32_t(s.share * 16777216.0f), g_points};
            pvr_dr_addr = dc_car_send_mirror(pvr_dr_addr, q, n, &k);
        } else {
            const dc_sending k = {s.uvs, g_points};
            pvr_dr_addr = dc_car_send(pvr_dr_addr, q, n, &k);
        }
        return;
    }
#endif
    const Cv* const points = g_points;
    const Corner* const end = q + n;
    if (s.uvs == 0) {
        const float share = s.share;
        const bool over = share > 1;
        for (; q != end; ++q) {
            const Cv& p = points[q->point / sizeof(Cv)];
            const float a = float(q->uv[0]) * share;
            put(q->point & 1 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX, p.x, p.y, p.z, p.u, p.v, p.argb | (over ? byte(a) : uint32_t(int(a))) << 24, 0);
        }
    } else {
        const float uvs = s.uvs;
        const uint32_t tint = s.tint;
        for (; q != end; ++q) {
            const Cv& p = points[q->point / sizeof(Cv)];
            put(q->point & 1 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX, p.x, p.y, p.z, float(q->uv[0]) * uvs, float(q->uv[1]) * uvs,
                tint ? tinted(p.argb, tint) : p.argb, p.oc);
        }
    }
}

// The same for a car across the near plane: a strip at a time, cut there.
void send_cut(const Corner* q, unsigned n, const Send& s, bool fogged) {
    static std::vector<Cv> buf;
    buf.clear();
    for (; n; --n, ++q) {
        Cv o = g_points[q->point / sizeof(Cv)];
        finish(*q, o, s, o.u, o.v, o.argb);
        buf.push_back(o);
        if (q->point & 1) send_strip(buf.data(), int(buf.size()), fogged), buf.clear();
    }
}

// One of a car's sets in one list, as draw_set.
void draw_points(const dc_course* c, const Set& d, const float m[12], int list, const Look& look) {
    if (!(d.any >> list & 1)) return;
    {
        PERF_MARK(PM_IN_VIEW);
        load_matrix(m, nullptr), look_at(d, list, true, false);
    }
    Paint paint;
    Gloss gloss;
    bool fitted = false;
    for (const uint16_t *at = d.in, *end = at + *d.nin; at < end; ++at) {
        const unsigned gi = *at;
        const dcm_group& g = d.g[gi];
        const unsigned seen = d.seen[gi];
        if (!(d.lists[gi] >> list & 1)) continue;
        st->groups++;
        const Grid& gr = d.grid[gi];
        const bool fogged = seen & FOGGED, cut = seen & CUT;
        cut ? load_matrix(m, &gr) : screen_matrix(m, gr);
        shz_mat4x4_t placing; // (kept: the light and the reflections go through the matrix unit too)
        shz_xmtrx_store_4x4(&placing);
        bool placed = true;
        const Corner* q = d.corner + g.first_vert;
        const dcm_strip* const sp = d.s + g.first_strip;
        const uint16_t* const of = d.block_of + g.first_strip;
        int now = -1;
        for (unsigned si = 0, n; si < g.nstrips; ++si, q += n) {
            const dcm_strip& s = sp[si];
            n = s.len;
            const int kind = kind_of(s.flags);
            if (std::min(kind, int(TR)) != list) continue;
            const bool plain = s.mode == DCM_PRELIT || s.mode == DCM_SHADE;
            if (s.mode == DCM_SPHERE || s.mode == DCM_PANORAMA || (!plain && s.mat >= c->nmats)) continue; // (a course's)
            if (s.mode == DCM_REFLECT && !(look.reflection > 0 && look.map)) continue;
            if (of[si] != now) {
                now = of[si];
                const Block& b = d.block[now];
                const Point* const v = d.point + b.first;
                Cv* const o = g_points;
                st->points += b.n;
                if (!placed) shz_xmtrx_load_4x4(&placing);
                placed = b.mode != DCM_LIT && b.mode != DCM_REFLECT;
                cut ? place_cut(v, b.n, o) : (fogged ? dc_car_place_fogged : dc_car_place)(v, o, b.n, &depth_scale);
                if (!plain && paint.mt != &c->mat[b.mat]) mix(paint, c->mat[b.mat], look);
                switch (b.mode) {
                case DCM_LIT:
                    if (!paint.quick) {
                        light_points(v, b.n, o, paint);
                        break;
                    }
                    shz_xmtrx_load_rows_3x4(&paint.colour[0], &paint.colour[1], &paint.colour[2]);
                    paint.quick(v, o, b.n, &paint.lamp);
                    break;
                case DCM_SHEEN: sheen_points(v, b.n, o, gr, paint, look); break;
                case DCM_REFLECT:
                    if (!fitted) {
                        const float middle[3] = {0.5f * (g.lo[0] + g.hi[0]), 0.5f * (g.lo[1] + g.hi[1]), 0.5f * (g.lo[2] + g.hi[2])};
                        fit(gloss, look, middle), fitted = true;
                    }
                    gloss_points(v, b.n, o, *paint.mt, gloss);
                    break;
                case DCM_SHADE:
                    for (unsigned i = 0; i < b.n; ++i) o[i].argb = pack(byte(float(v[i].c[3]) * look.shade[3]), look.shade[0], look.shade[1], look.shade[2]);
                    break;
                default:
                    for (unsigned i = 0; i < b.n; ++i) o[i].argb = uint32_t(v[i].c[0]) | uint32_t(v[i].c[1]) << 8 | uint32_t(v[i].c[2]) << 16 | uint32_t(v[i].c[3]) << 24;
                }
                if (fogged && !cut && kind >= ADD) // (what is added fades out instead)
                    for (unsigned i = 0; i < b.n; ++i)
                        if (o[i].oc) o[i].argb = scaled(o[i].argb, 1 - float(o[i].oc >> 24) * (1.0f / 255)), o[i].oc = 0;
            }
            // the strips after it that are drawn alike go with it
            while (si + 1 < g.nstrips && of[si + 1] == now && sp[si + 1].tex == s.tex && sp[si + 1].flags == s.flags) n += sp[++si].len, st->strips++;
            st->strips++;
            const auto send = [&](const Send& k) { cut ? send_cut(q, n, k, fogged) : send_corners(q, n, k); };
            const bool cull = s.flags & DCM_STRIP_CULL;
            if (s.mode == DCM_REFLECT) {
                header(look.map, ADD, cull);
                send({0, look.reflection * gain_of(*paint.mt), 0});
                continue;
            }
            const Tex* t = s.tex >= 0 && s.tex < c->ntex ? &c->tex[s.tex] : nullptr;
            const bool flat = t && !t->vram; // not in VRAM: its mean colour, modulated
            header(flat ? nullptr : t, kind, cull);
            send({gr.uv_step, 1, flat ? t->tint | 0xff000000u : 0});
        }
    }
}

void to_camera(const float m[12], float o[12]) { // W.cam x m
    for (int k = 0; k < 3; ++k) {
        const float* a = &W.cam[k * 4];
        for (int j = 0; j < 4; ++j) o[k * 4 + j] = a[0] * m[j] + a[1] * m[4 + j] + a[2] * m[8 + j];
        o[k * 4 + 3] += a[3];
    }
}

// The reflection map nearest a car.
const Tex* find_map(const float at[3]) {
    float best = 1e30f;
    const Tex* map = nullptr;
    const dc_course* c = W.c;
    for (int i = 0; c && i < c->nprobes; ++i) {
        const dcm_probe& p = c->probe[i];
        if (p.tex < 0 || p.tex >= c->ntex || !c->tex[p.tex].vram) continue;
        const float d[3] = {p.pos[0] - at[0], p.pos[1] - at[1], p.pos[2] - at[2]}, q = dot3(d, d);
        if (q < best) best = q, map = &c->tex[p.tex];
    }
    return map;
}

void draw_car(const dc_placed& p, int list) {
    const dc_course* c = p.model;
    const Set* const sets = c->set + c->level[p.level] * DCM_SETS;
    float m[12];
    if (list == TR && W.env && p.nshadow >= 0) { // its shadows, before it: flat on the road, 2 cm up and 2 % nearer the eye (CarVisual::add_items)
        PERF_MARK(PM_SHADOWS);
        const float* g = p.ground;
        auto shadow = [&](int set, float sx, float sz, float strength) {
            if (!sets[set].n.ngroups || strength <= 0.01f) return;
            float f[12]; // x + sx y, 0, z + sz y on the ground
            for (int r = 0; r < 3; ++r) {
                const float* a = g + r * 4;
                f[r * 4] = a[0], f[r * 4 + 1] = a[0] * sx + a[2] * sz, f[r * 4 + 2] = a[2], f[r * 4 + 3] = a[3] + a[1] * 0.02f;
            }
            to_camera(f, m);
            for (float& x : m) x *= 0.98f;
            Look k{};
            for (int j = 0; j < 3; ++j) k.shade[j] = W.env->shadow_rgb[j] * 255;
            k.shade[3] = strength;
            draw_points(c, sets[set], m, list, k);
        };
        for (int i = 0; i < p.nshadow; ++i) shadow(DCM_SHADOW, p.shadow[i][0], p.shadow[i][1], p.shadow[i][2]);
        if (W.env->shadow_alpha > 0) shadow(DCM_CONTACT, 0, 0, W.env->shadow_alpha);
    }
    const Tex* map = nullptr;
    const float at[3] = {p.body[3], p.body[7], p.body[11]};
    if (list == TR && W.env && W.env->reflection > 0 && p.reflection > 0) map = find_map(at);
    auto part = [&](const Set& d, const float* where) {
        if (!(d.any >> list & 1)) return;
        to_camera(where, m);
        Look k = look_of(where, &p.lights);
        k.map = map, k.lamp = p.lamp, k.reflection = p.reflection;
        draw_points(c, d, m, list, k);
    };
    part(sets[DCM_WORLD], p.body);
    const float ds = depth_scale;
    depth_scale = ds * (1 + 2 * kNearer); // (on the body's own, in any list)
    part(sets[p.braking ? DCM_LAMPS_ON : DCM_LAMPS_OFF], p.body);
    depth_scale = ds;
    for (int i = 0; i < 4; ++i) part(c->set[DCM_BRAKE + i], p.hub[i]), part(sets[DCM_WHEEL + i], p.wheel[i]), part(sets[DCM_BAND + i], p.band[i]);
}

} // namespace

extern "C" void dc_render_list(const dc_course* c, const dc_placed* models, int n, const dc_cam* cam, const dc_env* env, int pvr_list,
                               dc_stats* stats) {
    static dc_stats dummy;
    st = stats ? stats : &dummy;
    const int list = pvr_list == PVR_LIST_OP_POLY ? OP : pvr_list == PVR_LIST_PT_POLY ? PT : TR;
    if (list == OP) std::memset(st, 0, sizeof *st);
    focal = cam->focal;
    cx = cam->cx > 0 ? cam->cx : 320.0f, cy = cam->cy > 0 ? cam->cy : 240.0f;
    // world -> camera rows (x scaled by the picture's shape); the sky is centred on the eye
    float sky_m[12], right[3];
    const float wide = shz_inv_sqrtf(dot3(cam->r, cam->r) + 1e-12f);
    for (int k = 0; k < 3; ++k) {
        const float* a = k == 0 ? cam->r : k == 1 ? cam->u : cam->f;
        for (int j = 0; j < 3; ++j) W.cam[k * 4 + j] = sky_m[k * 4 + j] = a[j];
        W.cam[k * 4 + 3] = -dot3(a, cam->eye);
        sky_m[k * 4 + 3] = 0;
        right[k] = cam->r[k] * wide, W.eye[k] = cam->eye[k], W.z[k] = -cam->f[k];
    }
    W.c = c, W.env = env, W.x = right, W.y = cam->u;
    for (int i = 0; list == OP && c && i < c->ntex; ++i) {
        if (c->tex[i].vram) st->tex_kb += c->tex[i].kb;
        else st->tex_missing++;
    }
    last_head = -1;
    const float most = env ? 1 - env->fog_b : 0, from = env ? env->fog_a : 0;
    if (list == OP && most > 0) pvr_fog_vertex_color(env->fog_rgb[0], env->fog_rgb[1], env->fog_rgb[2]);
    fog_most = 0;
    if (!c) shown = nullptr;
    if (c) {
        static bool nodes;
        if (list == OP) nodes = !find_shown(c, cam->eye) && find_nodes(c, cam->eye);
        // the sky dome (100 m) behind everything, unfogged, then the rest with its depth scaled up past it (Moon Engine's
        // COURSE_DEPTH)
        {
            PERF_MARK(PM_SKY);
            depth_scale = 1.0f;
            draw_set(c, c->set[DCM_SKY], sky_m, list, false, nullptr, true);
            depth_scale = kListDepth[list];
            fog_most = most, fog_near = from;
            draw_set(c, c->set[DCM_FAR], W.cam, list, false, nullptr, true);
        }
        if (list == TR && env) {
            PERF_MARK(PM_SHINE);
            static const float still[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            const Look k = look_of(still, &env->lights);
            draw_set(c, c->set[DCM_SHINE], W.cam, list, true, &k, false, nodes);
        }
        PERF_MARK(PM_TRACK);
        draw_set(c, c->set[DCM_WORLD], W.cam, list, true, nullptr, true, nodes);
    }
    PERF_MARK(PM_CARS);
    depth_scale = kListDepth[list], fog_most = most, fog_near = from;
    for (int i = 0; i < n; ++i)
        if (models[i].model) draw_car(models[i], list);
}

extern "C" void dc_render_frame(const dc_course* c, const dc_placed* models, int n, const dc_cam* cam, const dc_env* env, dc_stats* stats) {
    pvr_wait_ready();
    pvr_scene_begin();
    for (int list : {PVR_LIST_OP_POLY, PVR_LIST_PT_POLY, PVR_LIST_TR_POLY}) {
        pvr_list_begin(pvr_list_t(list));
        dc_render_list(c, models, n, cam, env, list, stats);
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
