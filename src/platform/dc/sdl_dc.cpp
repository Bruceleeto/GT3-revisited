// SDL3 on the Dreamcast: what the game calls of it, written on KOS (the PVR, maple, its clock and dcload's files), the
// declarations SDL3's own headers (the host's, build/dc/sdlinc). The rest of what the game names does nothing
// (sdl_dc_stubs.cpp). As Moon Engine's dc_video.c and dc_input.c:
// - the 2D renderer: every draw a list of triangles in the frame's translucent list, autosort off, so they blend in the
//   order drawn. Textures are ARGB4444, kept in main RAM; those a frame draws go into VRAM at the next power of two (not
//   twiddled), the longest undrawn put out when there is no room (Moon Engine's reload when VRAM runs short).
// - a render target texture keeps the triangles drawn into it; drawing it lays them out again where it is drawn (no
//   rendering to a texture: the PVR would take a scene each).
// - one Dreamcast controller as SDL's gamepad 1, its buttons and axes as events and polled.
// - SDL's app callbacks run by SDL_EnterAppMainCallbacks with the arguments of a run from /pc.

#include <SDL3/SDL.h>

#include <malloc.h>
#include <pthread.h>
#include "platform/dc_mimic.h"
#include "platform/dc/dc_render.h"
#include "platform/dc/dc_sq.h"
#include "platform/dc/sdl_dc.h"
#define SDL_MAIN_NOIMPL // (SDL_main_func, SDL_RunApp: the declarations alone)
#include <SDL3/SDL_main.h>

#include <arch/timer.h>
#include <dc/maple.h>
#include <dc/maple/controller.h>
#include <dc/pvr.h>
#include <dc/video.h>
#include <kos/thread.h>

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <string>
#include <vector>

#include "platform/dc/dc_prof.h"
#include "platform/perf_mark.h"

// The race's 3D (dc_race_view.cpp), drawn into the frame's lists before the 2D.
extern "C" void dc_race_view_list(int pvr_list);
extern "C" void dc_race_view_done(void);

namespace {

constexpr int kScreenW = 640, kScreenH = 480;

// ---- textures and their triangles --------------------------------------------------------------------------------

struct V {
    float x, y, u, v; // u, v: of the image (0..1 across its w x h)
    uint32_t argb;
};

struct Tex;

// Triangles of one texture and blend, clipped where they were drawn.
struct Batch {
    Tex* tex; // null: untextured
    SDL_BlendMode blend;
    bool nearest;
    uint32_t first, count; // vertices (count a multiple of 3)
};

// What was drawn into a target (or the screen) since it was cleared.
struct Layer {
    std::vector<V> v;
    std::vector<Batch> b;
    void clear() { v.clear(), b.clear(); }
};

struct Tex : SDL_Texture {
    int tw = 0, th = 0; // its power-of-two texture
    SDL_TextureAccess access = SDL_TEXTUREACCESS_STATIC;
    pvr_ptr_t vram = nullptr;
    SDL_BlendMode blend = SDL_BLENDMODE_BLEND;
    SDL_ScaleMode scale = SDL_SCALEMODE_LINEAR;
    float mod[4] = {1, 1, 1, 1};
    Layer layer;          // a target's drawing
    bool has_clip = false; // a target's clip rectangle
    SDL_Rect clip{};
    std::vector<uint8_t> locked; // SDL_LockTexture's pixels
    SDL_Rect lock_rect{};
    std::vector<uint16_t> ram; // its pixels (w x h, ARGB4444): it goes into VRAM when drawn, out when room is needed
    std::shared_ptr<const gt3r::Bytes> dt; // or a pvrtex .dt (dc_texture), as it goes into VRAM
    uint32_t dt_word = 0; // (its PVR texture word)
    size_t dt_head = 0, dt_bytes = 0;
    bool dirty = false;        // ram newer than vram
    uint64_t used = 0;         // the frame it was last drawn
    int bank = 0;              // a 4-bit texture's palette bank + 1 (dc_texture_pair): in VRAM for good, no copy in RAM
    bool owns_vram = true;     // (the second of a pair draws the first's texels)
    struct Header {            // its last header (header_for), and what that was made for
        pvr_ptr_t vram = nullptr;
        SDL_BlendMode blend = 0;
        bool nearest = false;
        uint32_t w[4] = {};
    } header;
};

// The PVR's palette RAM as 64 banks of 16 ARGB8888 colours, shared by the textures that have the same ones.
struct Bank {
    uint32_t c[16];
    int users = 0;
};
Bank g_banks[64];
int take_bank(const uint32_t (&c)[16]) {
    for (int b = 0; b < 64; ++b)
        if (g_banks[b].users && !std::memcmp(g_banks[b].c, c, sizeof c)) return ++g_banks[b].users, b;
    for (int b = 0; b < 64; ++b)
        if (!g_banks[b].users) {
            std::memcpy(g_banks[b].c, c, sizeof c);
            for (int k = 0; k < 16; ++k) pvr_set_pal_entry(uint32_t(b * 16 + k), c[k]);
            return ++g_banks[b].users, b;
        }
    return -1;
}

std::vector<Tex*> g_targets;
std::vector<Tex*> g_textures; // (the static ones: those that can be put out of VRAM)

int pow2(int n) {
    int p = 8;
    while (p < n && p < 1024) p <<= 1;
    return p;
}

// ---- renderer state -------------------------------------------------------------------------------------------------

struct Renderer {
    bool pvr = false;
    Tex* target = nullptr;
    Layer screen;
    bool screen_clip = false;
    SDL_Rect clip_screen{};
    float draw[4] = {0, 0, 0, 1};
    SDL_BlendMode draw_blend = SDL_BLENDMODE_NONE;
    float clear[3] = {0, 0, 0};
    int logical_w = 0, logical_h = 0;
    SDL_RendererLogicalPresentation logical_mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    float scale_x = 1, scale_y = 1;
    uint64_t frames = 0;
} R;

struct SDL_RendererImpl {};
SDL_RendererImpl g_renderer;
int g_window;

Layer& layer() { return R.target ? R.target->layer : R.screen; }

bool clip_of(SDL_FRect& c) {
    if (R.target) {
        if (!R.target->has_clip) return false;
        c = {float(R.target->clip.x), float(R.target->clip.y), float(R.target->clip.w), float(R.target->clip.h)};
        return true;
    }
    if (!R.screen_clip) return false;
    c = {float(R.clip_screen.x), float(R.clip_screen.y), float(R.clip_screen.w), float(R.clip_screen.h)};
    return true;
}

uint32_t argb(const float c[4]) {
    auto q = [](float f) { return uint32_t(f <= 0 ? 0 : f >= 1 ? 255 : int(f * 255.0f + 0.5f)); };
    return q(c[3]) << 24 | q(c[0]) << 16 | q(c[1]) << 8 | q(c[2]);
}

uint32_t mul_argb(uint32_t a, uint32_t b) {
    auto ch = [&](int s) { return (((a >> s) & 255) * ((b >> s) & 255) + 127) / 255 << s; };
    return ch(24) | ch(16) | ch(8) | ch(0);
}

V lerp(const V& a, const V& b, float t) {
    auto mix = [&](int s) {
        const float x = float((a.argb >> s) & 255), y = float((b.argb >> s) & 255);
        return uint32_t(x + (y - x) * t + 0.5f) << s;
    };
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t,
            mix(24) | mix(16) | mix(8) | mix(0)};
}

// A triangle cut to the rectangle, as a fan into `out` (triangles).
void clip_triangle(const V t[3], const SDL_FRect& c, std::vector<V>& out) {
    V a[9], b[9];
    int n = 3;
    for (int k = 0; k < 3; ++k) a[k] = t[k];
    const float lim[4] = {c.x, c.x + c.w, c.y, c.y + c.h};
    for (int side = 0; side < 4 && n >= 3; ++side) {
        auto inside = [&](const V& p) {
            const float x = side < 2 ? p.x : p.y;
            return side & 1 ? x <= lim[side] : x >= lim[side];
        };
        int m = 0;
        for (int k = 0; k < n; ++k) {
            const V &p = a[k], &q = a[(k + 1) % n];
            const bool pi = inside(p), qi = inside(q);
            if (pi) b[m++] = p;
            if (pi != qi) {
                const float pp = side < 2 ? p.x : p.y, qq = side < 2 ? q.x : q.y;
                b[m++] = lerp(p, q, (lim[side] - pp) / (qq - pp));
            }
        }
        n = m;
        for (int k = 0; k < n; ++k) a[k] = b[k];
    }
    for (int k = 1; k + 1 < n; ++k) out.push_back(a[0]), out.push_back(a[k]), out.push_back(a[k + 1]);
}

// Triangles into the current target, cut to its clip.
void add(Tex* tex, SDL_BlendMode blend, bool nearest, const V* v, size_t n) {
    Layer& l = layer();
    if (l.b.empty() || l.b.back().tex != tex || l.b.back().blend != blend || l.b.back().nearest != nearest)
        l.b.push_back({tex, blend, nearest, uint32_t(l.v.size()), 0});
    const size_t before = l.v.size();
    SDL_FRect c;
    if (clip_of(c))
        for (size_t k = 0; k + 2 < n; k += 3) clip_triangle(&v[k], c, l.v);
    else
        l.v.insert(l.v.end(), v, v + n);
    l.b.back().count += uint32_t(l.v.size() - before);
}

// A plain rectangle onto a target. A target is a list, not pixels, and the menus' fades draw onto the same one every frame:
// one that covers it starts the list again, and one over the same rows as another of the last batch is put into it.
void fill_target(const SDL_FRect& f, uint32_t c, const V (&q)[6]) {
    Layer& l = R.target->layer;
    const bool opaque = c >> 24 == 255 && (R.draw_blend == SDL_BLENDMODE_NONE || R.draw_blend == SDL_BLENDMODE_BLEND);
    if (SDL_FRect clip; !clip_of(clip)) {
        if (opaque && f.x <= 0 && f.y <= 0 && f.x + f.w >= R.target->w && f.y + f.h >= R.target->h) l.clear();
        if ((opaque || R.draw_blend == SDL_BLENDMODE_BLEND) && !l.b.empty() && !l.b.back().tex && l.b.back().blend == R.draw_blend) {
            const Batch& b = l.b.back();
            for (uint32_t k = b.first; k + 6 <= b.first + b.count; k += 6) {
                V* o = &l.v[k]; // (as laid out below: 0 and 4 opposite corners)
                if (o[0].x != q[0].x || o[0].y != q[0].y || o[4].y != q[4].y) continue;
                uint32_t to = c;
                if (!opaque) {
                    if ((o[0].argb ^ c) & 0xffffff) continue;
                    const uint32_t under = 255 - (o[0].argb >> 24), over = 255 - (c >> 24);
                    to = (255 - under * over / 255) << 24 | (c & 0xffffff);
                }
                const float x1 = std::max(o[4].x, q[4].x);
                o[1].x = o[3].x = o[4].x = x1;
                for (int i = 0; i < 6; ++i) o[i].argb = to;
                return;
            }
        }
    }
    add(nullptr, R.draw_blend, false, q, 6);
}

// A texture drawn: its own triangles, or a target's laid out through `map` (from its pixels to the target's), its colour
// `col` (modulation) on each.
template <class Map>
void add_texture(Tex* t, const V* quad_or_tris, size_t n, Map map, uint32_t col) {
    if (t->access != SDL_TEXTUREACCESS_TARGET) {
        add(t, t->blend, t->scale == SDL_SCALEMODE_NEAREST, quad_or_tris, n);
        return;
    }
    const Layer& from = t->layer;
    std::vector<V> tmp;
    for (const Batch& b : from.b) {
        tmp.clear();
        for (uint32_t k = 0; k < b.count; ++k) {
            V p = from.v[b.first + k];
            map(p.x, p.y);
            p.argb = mul_argb(p.argb, col);
            tmp.push_back(p);
        }
        // (premultiplied layers composite their contents' own blends: as drawn straight on)
        add(b.tex, b.blend, b.nearest, tmp.data(), tmp.size());
    }
}

// ---- the PVR --------------------------------------------------------------------------------------------------------

pvr_poly_hdr_t header_for(Tex* t, SDL_BlendMode blend, bool nearest) {
    pvr_poly_cxt_t cxt;
    if (t)
        pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY,
                         t->bank ? PVR_TXRFMT_PAL4BPP | PVR_TXRFMT_4BPP_PAL(t->bank - 1)
                                 : PVR_TXRFMT_ARGB4444 | PVR_TXRFMT_NONTWIDDLED,
                         t->tw, t->th, t->vram, nearest ? PVR_FILTER_NONE : PVR_FILTER_BILINEAR);
    else
        pvr_poly_cxt_col(&cxt, PVR_LIST_TR_POLY);
    cxt.gen.culling = PVR_CULLING_NONE;
    cxt.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    cxt.depth.write = PVR_DEPTHWRITE_DISABLE;
    switch (blend) {
    case SDL_BLENDMODE_NONE: cxt.blend.src = PVR_BLEND_ONE, cxt.blend.dst = PVR_BLEND_ZERO; break;
    case SDL_BLENDMODE_BLEND_PREMULTIPLIED: cxt.blend.src = PVR_BLEND_ONE, cxt.blend.dst = PVR_BLEND_INVSRCALPHA; break;
    case SDL_BLENDMODE_ADD: cxt.blend.src = PVR_BLEND_SRCALPHA, cxt.blend.dst = PVR_BLEND_ONE; break;
    case SDL_BLENDMODE_ADD_PREMULTIPLIED: cxt.blend.src = PVR_BLEND_ONE, cxt.blend.dst = PVR_BLEND_ONE; break;
    case SDL_BLENDMODE_MOD: cxt.blend.src = PVR_BLEND_DESTCOLOR, cxt.blend.dst = PVR_BLEND_ZERO; break;
    case SDL_BLENDMODE_MUL: cxt.blend.src = PVR_BLEND_DESTCOLOR, cxt.blend.dst = PVR_BLEND_INVSRCALPHA; break;
    default:
        if (blend > 0xff && blend != SDL_BLENDMODE_INVALID) { // custom (SDL_ComposeCustomBlendMode): its colour factors
            auto factor = [](uint32_t f) {
                switch (f) {
                case SDL_BLENDFACTOR_ZERO: return PVR_BLEND_ZERO;
                case SDL_BLENDFACTOR_ONE: return PVR_BLEND_ONE;
                case SDL_BLENDFACTOR_SRC_COLOR: return PVR_BLEND_DESTCOLOR; // (the PVR has no source colour factor)
                case SDL_BLENDFACTOR_SRC_ALPHA: return PVR_BLEND_SRCALPHA;
                case SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA: return PVR_BLEND_INVSRCALPHA;
                case SDL_BLENDFACTOR_DST_COLOR: return PVR_BLEND_DESTCOLOR;
                case SDL_BLENDFACTOR_ONE_MINUS_DST_COLOR: return PVR_BLEND_INVDESTCOLOR;
                case SDL_BLENDFACTOR_DST_ALPHA: return PVR_BLEND_DESTALPHA;
                case SDL_BLENDFACTOR_ONE_MINUS_DST_ALPHA: return PVR_BLEND_INVDESTALPHA;
                default: return PVR_BLEND_ONE;
                }
            };
            cxt.blend.src = factor((uint32_t(blend) >> 4) & 0xf), cxt.blend.dst = factor((uint32_t(blend) >> 8) & 0xf);
        } else {
            cxt.blend.src = PVR_BLEND_SRCALPHA, cxt.blend.dst = PVR_BLEND_INVSRCALPHA;
        }
        break;
    }
    pvr_poly_hdr_t h;
    pvr_poly_compile(&h, &cxt);
    if (t && t->dt) {
        // the .dt's size and format (dc_render.cpp's course textures the same); a codebook under 256 entries starts
        // the texture early
        uintptr_t addr = uintptr_t(t->vram);
        if ((t->dt_word >> 30) & 1) addr = addr - 2048 + (size_t((*t->dt)[10]) + 1) * 8;
        h.mode2 = (h.mode2 & ~0x3Fu) | (t->dt_word & 0x3Fu);
        h.mode3 = (t->dt_word & 0xFC000000u) | (0x1ffffffu & uint32_t(addr >> 3));
    }
    return h;
}

void pvr_start() {
    if (R.pvr) return;
    pvr_init_params_t p{};
    p.opb_sizes[0] = PVR_BINSIZE_16;
    p.opb_sizes[2] = PVR_BINSIZE_32;
    p.opb_sizes[4] = PVR_BINSIZE_16;
    p.vertex_buf_size = 1408 * 1024; // (two of them, 45k vertices each; the race's 3D: up to ~40k with every car near. The rest is the textures')
    p.autosort_disabled = 1;
    p.opb_overflow_count = 3;
    R.pvr = pvr_init(&p) == 0;
    if (R.pvr) pvr_set_pal_format(PVR_PAL_ARGB8888), dc_prof_init();
}

// The texture in VRAM for this frame: put in (its pixels uploaded), other textures put out for room if need be.
bool resident(Tex* t) {
    t->used = R.frames + 1;
    if (!t->vram) {
        const size_t bytes = t->dt ? t->dt_bytes : size_t(t->tw) * t->th * 2;
        while (!(t->vram = pvr_mem_malloc(bytes))) {
            Tex* oldest = nullptr;
            for (Tex* o : g_textures)
                if (o->vram && o->used <= R.frames && (!oldest || o->used < oldest->used)) oldest = o;
            if (!oldest) {
                std::printf("sdl_dc: no VRAM for %dx%d (%u KB free)\n", t->w, t->h, unsigned(pvr_mem_available() >> 10));
                return false;
            }
            pvr_mem_free(oldest->vram);
            oldest->vram = nullptr;
        }
        t->dirty = true;
    }
    if (!t->dirty) return true;
    PERF_MARK(PM_TEXTURES);
    ++dc_prof_count.tex_loads;
    if (t->dirty && t->dt) {
        pvr_txr_load(t->dt->data() + t->dt_head, t->vram, t->dt_bytes);
        t->dirty = false;
    } else if (t->dirty) {
        // (a few rows at a time: a copy of it all found no room in a full heap)
        alignas(32) static uint16_t up[2048];
        const int rows = std::min(int(std::size(up)) / t->tw, t->th);
        for (int y = 0; y < t->th; y += rows) {
            std::memset(up, 0, sizeof up);
            if (!t->ram.empty())
                for (int k = 0; k < rows && y + k < t->h; ++k) std::memcpy(up + k * t->tw, &t->ram[size_t(y + k) * t->w], size_t(t->w) * 2);
            pvr_txr_load(up, static_cast<uint8_t*>(t->vram) + size_t(y) * t->tw * 2, size_t(rows) * t->tw * 2);
        }
        t->dirty = false;
    }
    return true;
}

// The frame's lists: the race's 3D, then the 2D, then the profiler.
void send_lists(const Layer& l, float sx, float sy, float ox, float oy) {
    PERF_MARK(PM_LISTS);
    pvr_scene_begin();
    for (int list : {PVR_LIST_OP_POLY, PVR_LIST_PT_POLY}) {
        pvr_list_begin(pvr_list_t(list));
        dc_race_view_list(list);
        pvr_list_finish();
    }
    pvr_list_begin(PVR_LIST_TR_POLY);
    dc_race_view_list(PVR_LIST_TR_POLY);
    dc_race_view_done();
    PERF_MARK(PM_2D);
    constexpr uint32_t kMost = 24000; // (more would run past the PVR's vertex buffer, over its tile table)
    for (const Batch& b : l.b) {
        if (b.first + b.count > kMost) {
            std::printf("sdl_dc: %u vertices of 2D, not all drawn\n", unsigned(l.v.size()));
            break;
        }
        Tex* t = b.tex;
        if (t && !resident(t)) continue;
        if (!t) {
            const pvr_poly_hdr_t h = header_for(t, b.blend, b.nearest);
            sq_header(h.cmd, h.mode1, h.mode2, h.mode3);
        } else {
            Tex::Header& k = t->header;
            if (k.vram != t->vram || k.blend != b.blend || k.nearest != b.nearest) {
                const pvr_poly_hdr_t h = header_for(t, b.blend, b.nearest);
                k = {t->vram, b.blend, b.nearest, {h.cmd, h.mode1, h.mode2, h.mode3}};
            }
            sq_header(k.w[0], k.w[1], k.w[2], k.w[3]);
        }
        dc_prof_count.verts_2d += b.count, ++dc_prof_count.batches_2d;
        const float us = t ? float(t->w) / t->tw : 1, vs = t ? float(t->h) / t->th : 1;
        const auto one = [&](const V& p, uint32_t flags) { sq_vertex(flags, ox + p.x * sx, oy + p.y * sy, 1.0f, p.u * us, p.v * vs, p.argb, 0); };
        const V* p = l.v.data() + b.first;
        for (const V* const end = p + b.count; p != end; p += 3) one(p[0], PVR_CMD_VERTEX), one(p[1], PVR_CMD_VERTEX), one(p[2], PVR_CMD_VERTEX_EOL);
    }
    dc_prof_draw();
    pvr_list_finish();
    pvr_scene_finish();
}

// The screen's layer, through the logical presentation, to the PVR.
void present() {
    pvr_start();
    float sx = R.scale_x, sy = R.scale_y, ox = 0, oy = 0;
    if (R.logical_mode != SDL_LOGICAL_PRESENTATION_DISABLED && R.logical_w > 0 && R.logical_h > 0) {
        float fx = float(kScreenW) / R.logical_w, fy = float(kScreenH) / R.logical_h;
        if (R.logical_mode == SDL_LOGICAL_PRESENTATION_LETTERBOX) fx = fy = std::min(fx, fy);
        else if (R.logical_mode == SDL_LOGICAL_PRESENTATION_OVERSCAN) fx = fy = std::max(fx, fy);
        else if (R.logical_mode == SDL_LOGICAL_PRESENTATION_INTEGER_SCALE) fx = fy = std::max(1.0f, std::floor(std::min(fx, fy)));
        sx *= fx, sy *= fy;
        ox = (kScreenW - R.logical_w * fx) * 0.5f, oy = (kScreenH - R.logical_h * fy) * 0.5f;
    }
    pvr_set_bg_color(R.clear[0], R.clear[1], R.clear[2]);
    {
        PERF_MARK(PM_WAIT);
        pvr_wait_ready();
    }
    send_lists(R.screen, sx, sy, ox, oy);
    ++R.frames;
    dc_prof_frame();
    const Layer& l = R.screen;
    // Checks (tools/dc_shots.sh): the frames listed in /pc/shots/menu_frames.txt saved as /pc/shots/menu_<frame>.ppm.
    static std::vector<unsigned> shots;
    static bool read;
    if (!read) {
        read = true;
        if (std::FILE* f = std::fopen("/pc/shots/menu_frames.txt", "r")) {
            for (unsigned n; std::fscanf(f, "%u", &n) == 1;) shots.push_back(n);
            std::fclose(f);
        }
    }
    if (std::find(shots.begin(), shots.end(), unsigned(R.frames)) != shots.end()) {
        size_t tex_kb = 0, ntex = 0;
        for (const Tex* t : g_textures) tex_kb += t->ram.size() * 2 / 1024, ++ntex;
        const struct mallinfo mi = mallinfo();
        std::printf("frame %u: %zu batches, %zu vertices, VRAM free %u KB, heap %d KB used (arena %d KB), %zu textures %zu KB, "
                    "logical %dx%d mode %d\n",
                    unsigned(R.frames), l.b.size(), l.v.size(), unsigned(pvr_mem_available() >> 10), mi.uordblks >> 10,
                    mi.arena >> 10, ntex, tex_kb, R.logical_w, R.logical_h, int(R.logical_mode));
        for (size_t k = 0; k < l.b.size() && k < 12; ++k) {
            const Batch& b = l.b[k];
            const V& p = l.v[b.first];
            std::printf("  %s %dx%d%s blend %d, %u vertices, first (%.0f, %.0f) uv (%.2f, %.2f) %08lx\n", b.tex ? "tex" : "col",
                        b.tex ? b.tex->w : 0, b.tex ? b.tex->h : 0, b.tex && !b.tex->vram ? " (no VRAM)" : "", int(b.blend),
                        unsigned(b.count), p.x, p.y, p.u, p.v, (unsigned long)p.argb);
        }
        char path[64];
        std::snprintf(path, sizeof path, "/pc/shots/menu_%05u.ppm", unsigned(R.frames));
        std::printf(dc_render_shot(path) ? "shot: cannot write %s\n" : "shot: %s\n", path);
    }
}

// ---- input ----------------------------------------------------------------------------------------------------------

std::deque<SDL_Event> g_events;
uint32_t g_buttons; // maple's, last poll
int g_axes[SDL_GAMEPAD_AXIS_COUNT];
bool g_added;
struct SDL_GamepadImpl {};
struct SDL_JoystickImpl {};
SDL_GamepadImpl g_pad;
SDL_JoystickImpl g_joy;
constexpr SDL_JoystickID kPadId = 1;

struct ButtonMap {
    uint32_t maple;
    SDL_GamepadButton button;
};
const ButtonMap kButtons[] = {{CONT_A, SDL_GAMEPAD_BUTTON_SOUTH},       {CONT_B, SDL_GAMEPAD_BUTTON_EAST},
                              {CONT_X, SDL_GAMEPAD_BUTTON_WEST},        {CONT_Y, SDL_GAMEPAD_BUTTON_NORTH},
                              {CONT_START, SDL_GAMEPAD_BUTTON_START},   {CONT_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_UP},
                              {CONT_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN}, {CONT_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
                              {CONT_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT}};

// Checks: Dreamcast buttons pressed at frames (/pc/shots/pad.txt: <frame>:<a b x y start up down left right>,...), each
// held 4 frames (tools/dc_shots.sh PAD=...).
struct PadPress {
    unsigned frame;
    uint32_t bits;
};
std::vector<PadPress> g_pad_script;

void read_pad_script() {
    std::FILE* f = std::fopen("/pc/shots/pad.txt", "r");
    if (!f) return;
    char buf[2048] = {};
    if (std::fgets(buf, sizeof buf, f))
        for (char* item = std::strtok(buf, ",\r\n"); item; item = std::strtok(nullptr, ",\r\n")) {
            char* colon = std::strchr(item, ':');
            if (!colon) continue;
            static const struct {
                const char* name;
                uint32_t bits;
            } kNames[] = {{"a", CONT_A},          {"b", CONT_B},           {"x", CONT_X},
                          {"y", CONT_Y},          {"start", CONT_START},   {"up", CONT_DPAD_UP},
                          {"down", CONT_DPAD_DOWN}, {"left", CONT_DPAD_LEFT}, {"right", CONT_DPAD_RIGHT}};
            for (const auto& k : kNames)
                if (std::strcmp(colon + 1, k.name) == 0) g_pad_script.push_back({unsigned(std::atoi(item)), k.bits});
        }
    std::fclose(f);
}

void poll_input() {
    if (!g_added) {
        SDL_Event e{};
        e.type = SDL_EVENT_JOYSTICK_ADDED;
        e.jdevice.which = kPadId;
        g_events.push_back(e);
        e.type = SDL_EVENT_GAMEPAD_ADDED;
        e.gdevice.which = kPadId;
        g_events.push_back(e);
        g_added = true;
    }
    maple_device_t* dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    cont_state_t* st = dev ? static_cast<cont_state_t*>(maple_dev_status(dev)) : nullptr;
    uint32_t now = st ? st->buttons : 0;
    for (const PadPress& p : g_pad_script)
        if (R.frames >= p.frame && R.frames < p.frame + 4) now |= p.bits;
    for (const ButtonMap& m : kButtons)
        if ((now ^ g_buttons) & m.maple) {
            SDL_Event e{};
            e.type = now & m.maple ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
            e.gbutton.which = kPadId, e.gbutton.button = Uint8(m.button), e.gbutton.down = (now & m.maple) != 0;
            g_events.push_back(e);
        }
    g_buttons = now;
    int axes[SDL_GAMEPAD_AXIS_COUNT] = {};
    if (st) {
        axes[SDL_GAMEPAD_AXIS_LEFTX] = std::clamp(st->joyx * 256, -32768, 32767);
        axes[SDL_GAMEPAD_AXIS_LEFTY] = std::clamp(st->joyy * 256, -32768, 32767);
        axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = st->ltrig * 128;
        axes[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = st->rtrig * 128;
    }
    for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a)
        if (axes[a] != g_axes[a]) {
            SDL_Event e{};
            e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
            e.gaxis.which = kPadId, e.gaxis.axis = Uint8(a), e.gaxis.value = Sint16(axes[a]);
            g_events.push_back(e);
            g_axes[a] = axes[a];
        }
}

bool pad_button(SDL_GamepadButton b) {
    for (const ButtonMap& m : kButtons)
        if (m.button == b) return (g_buttons & m.maple) != 0;
    return false;
}

std::string g_error;
// The saves' folder: /pc/user (make assets makes it: dcload cannot), /pc/shots/user in a check run (tools/dc_shots.sh);
// from a disc /ram, lost at power off.
const char* g_user = "/pc/user/";

} // namespace

unsigned dc_2d_vram() { // (dc_prof.cpp)
    size_t n = 0;
    for (const Tex* t : g_textures)
        if (t->vram) n += t->dt ? t->dt_bytes : size_t(t->tw) * t->th * 2;
    return unsigned(n);
}

struct SDL_Renderer : SDL_RendererImpl {};
struct SDL_Window {};
struct SDL_Gamepad : SDL_GamepadImpl {};
struct SDL_Joystick : SDL_JoystickImpl {};

namespace {
Tex* tex_of(SDL_Texture* t) { return static_cast<Tex*>(t); }
SDL_Renderer* the_renderer() { return static_cast<SDL_Renderer*>(&g_renderer); }
} // namespace

extern "C" {

// ---- main -------------------------------------------------------------------------------------------------------------

int SDL_EnterAppMainCallbacks(int argc, char* argv[], SDL_AppInit_func init, SDL_AppIterate_func iterate,
                              SDL_AppEvent_func event, SDL_AppQuit_func quit) {
    // A run from /pc: the folder make assets wrote, the 2D renderer alone, no movies yet.
    // The command line: the data folder (/pc or /cd), no SDL_GPU, plus its dc/args.txt's lines (NAME=value sets the environment, anything else is
    // an argument: e.g. "--screen race" and "GT3R_RACE=course=midfield").
    static std::vector<std::string> extra;
    static std::vector<char*> args;
    if (argc < 2) {
        const std::string& data = gt3r::platform::dc_data_dir();
        std::printf("data: %s\n", data.c_str());
        if (data == "/cd") g_user = "/ram/";
        extra = {"gt3r", data, "--no-gpu", "--visible"};
        if (std::FILE* f = std::fopen((data + "/dc/args.txt").c_str(), "r")) {
            char line[512];
            while (std::fgets(line, sizeof line, f)) {
                line[std::strcspn(line, "\r\n")] = 0;
                std::string l = line;
                if (l.empty() || l[0] == '#') continue;
                const size_t eq = l.find('='), sp = l.find(' ');
                if (l[0] != '-' && eq != std::string::npos && (sp == std::string::npos || eq < sp))
                    setenv(l.substr(0, eq).c_str(), l.c_str() + eq + 1, 1);
                else
                    for (size_t at = 0; at < l.size();) { // (split at spaces)
                        const size_t end = std::min(l.find(' ', at), l.size());
                        if (end > at) extra.push_back(l.substr(at, end - at));
                        at = end + 1;
                    }
            }
            std::fclose(f);
        }
        for (std::string& x : extra) args.push_back(x.data());
        args.push_back(nullptr);
        argc = int(extra.size()), argv = args.data();
    }
    setenv("GT3R_SKIP_MOVIES", "1", 0);
    if (std::FILE* f = std::fopen("/pc/shots/menu_frames.txt", "r")) g_user = "/pc/shots/user/", std::fclose(f);
    read_pad_script();
    // checks: the PC's input script (GT3R_POINTER_SCRIPT, App::pointer_script), from tools/dc_shots.sh
    if (std::FILE* f = std::fopen("/pc/shots/keys.txt", "r")) {
        char buf[2048] = {};
        if (std::fgets(buf, sizeof buf, f)) {
            buf[std::strcspn(buf, "\r\n")] = 0;
            setenv("GT3R_POINTER_SCRIPT", buf, 1);
        }
        std::fclose(f);
    }
    // KOS's main thread has a small fixed stack: the game runs on a thread with kStackBytes of it (Moon Engine's
    // dc_platform.c the same).
    struct Run {
        int argc;
        char** argv;
        SDL_AppInit_func init;
        SDL_AppIterate_func iterate;
        SDL_AppEvent_func event;
        SDL_AppQuit_func quit;
        int result;
    } run{argc, argv, init, iterate, event, quit, 1};
    constexpr size_t kStackBytes = 512 * 1024;
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, kStackBytes);
    auto body = [](void* p) -> void* {
        Run& g = *static_cast<Run*>(p);
        void* state = nullptr;
        SDL_AppResult r = g.init(&state, g.argc, g.argv);
        while (r == SDL_APP_CONTINUE) {
            poll_input();
            while (r == SDL_APP_CONTINUE && !g_events.empty()) {
                SDL_Event e = g_events.front();
                g_events.pop_front();
                r = g.event(state, &e);
            }
            if (r == SDL_APP_CONTINUE) r = g.iterate(state);
        }
        g.quit(state, r);
        g.result = r == SDL_APP_FAILURE ? 1 : 0;
        return nullptr;
    };
    if (pthread_create(&thread, &attr, body, &run)) {
        std::printf("cannot start the game thread\n");
        return 1;
    }
    pthread_join(thread, nullptr);
    return run.result;
}

int SDL_RunApp(int argc, char* argv[], SDL_main_func main_function, void*) { return main_function(argc, argv); }

bool SDL_Init(SDL_InitFlags) { return true; }
bool SDL_InitSubSystem(SDL_InitFlags) { return true; }
void SDL_QuitSubSystem(SDL_InitFlags) {}
void SDL_Quit(void) {}
const char* SDL_GetError(void) { return g_error.c_str(); }
bool SDL_SetError(SDL_PRINTF_FORMAT_STRING const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g_error = buf;
    return false;
}
const char* SDL_GetPlatform(void) { return "Dreamcast"; }
void SDL_Log(SDL_PRINTF_FORMAT_STRING const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    std::putchar('\n');
}

// ---- memory, environment ------------------------------------------------------------------------------------------------

void* SDL_malloc(size_t n) { return std::malloc(n); }
void* SDL_calloc(size_t n, size_t s) { return std::calloc(n, s); }
void* SDL_realloc(void* p, size_t n) { return std::realloc(p, n); }
void SDL_free(void* p) { std::free(p); }
const char* SDL_getenv(const char* name) { return std::getenv(name); }
int SDL_setenv_unsafe(const char* name, const char* value, int overwrite) { return setenv(name, value, overwrite); }
int SDL_unsetenv_unsafe(const char* name) { return unsetenv(name); }
int SDL_strcmp(const char* a, const char* b) { return std::strcmp(a, b); }
int SDL_strcasecmp(const char* a, const char* b) { return strcasecmp(a, b); }

// ---- time -------------------------------------------------------------------------------------------------------------

Uint64 SDL_GetTicks(void) { return timer_ms_gettime64(); }
Uint64 SDL_GetTicksNS(void) { return timer_ns_gettime64(); }
Uint64 SDL_GetPerformanceCounter(void) { return timer_ns_gettime64(); }
Uint64 SDL_GetPerformanceFrequency(void) { return 1000000000ull; }
void SDL_Delay(Uint32 ms) { thd_sleep(int(ms)); }
void SDL_DelayNS(Uint64 ns) { thd_sleep(int(ns / 1000000)); }
bool SDL_GetCurrentTime(SDL_Time* t) {
    *t = SDL_Time(std::time(nullptr)) * 1000000000ll;
    return true;
}
bool SDL_TimeToDateTime(SDL_Time t, SDL_DateTime* dt, bool) {
    const std::time_t s = std::time_t(t / 1000000000ll);
    std::tm tm{};
    gmtime_r(&s, &tm);
    dt->year = tm.tm_year + 1900, dt->month = tm.tm_mon + 1, dt->day = tm.tm_mday;
    dt->hour = tm.tm_hour, dt->minute = tm.tm_min, dt->second = tm.tm_sec;
    dt->nanosecond = int(t % 1000000000ll), dt->day_of_week = tm.tm_wday, dt->utc_offset = 0;
    return true;
}

// ---- files ------------------------------------------------------------------------------------------------------------

const char* SDL_GetBasePath(void) {
    static const std::string base = gt3r::platform::dc_data_dir() + "/";
    return base.c_str();
}
char* SDL_GetPrefPath(const char*, const char*) { return strdup(g_user); }
const char* SDL_GetUserFolder(SDL_Folder) { return g_user; }
bool SDL_CreateDirectory(const char* path) { return mkdir(path, 0777) == 0 || errno == EEXIST; }
bool SDL_RemovePath(const char* path) { return std::remove(path) == 0; }
bool SDL_RenamePath(const char* from, const char* to) { return std::rename(from, to) == 0; }
bool SDL_GetPathInfo(const char* path, SDL_PathInfo* info) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
    if (info) {
        *info = {};
        info->type = S_ISDIR(st.st_mode) ? SDL_PATHTYPE_DIRECTORY : SDL_PATHTYPE_FILE;
        info->size = Uint64(st.st_size);
    }
    return true;
}

// ---- window -----------------------------------------------------------------------------------------------------------

SDL_Window* SDL_CreateWindow(const char*, int, int, SDL_WindowFlags) { return reinterpret_cast<SDL_Window*>(&g_window); }
void SDL_DestroyWindow(SDL_Window*) {}
bool SDL_GetWindowSize(SDL_Window*, int* w, int* h) {
    if (w) *w = kScreenW;
    if (h) *h = kScreenH;
    return true;
}
bool SDL_GetWindowSizeInPixels(SDL_Window* win, int* w, int* h) { return SDL_GetWindowSize(win, w, h); }
float SDL_GetWindowPixelDensity(SDL_Window*) { return 1; }
float SDL_GetWindowDisplayScale(SDL_Window*) { return 1; }
bool SDL_GetWindowSafeArea(SDL_Window*, SDL_Rect* r) {
    *r = {0, 0, kScreenW, kScreenH};
    return true;
}
SDL_WindowFlags SDL_GetWindowFlags(SDL_Window*) { return 0; }
SDL_WindowID SDL_GetWindowID(SDL_Window*) { return 1; }

// ---- renderer ---------------------------------------------------------------------------------------------------------

SDL_Renderer* SDL_CreateRenderer(SDL_Window*, const char*) {
    pvr_start();
    return R.pvr ? the_renderer() : nullptr;
}
void SDL_DestroyRenderer(SDL_Renderer*) {}
const char* SDL_GetRendererName(SDL_Renderer*) { return "pvr"; }
SDL_Window* SDL_GetRenderWindow(SDL_Renderer*) { return reinterpret_cast<SDL_Window*>(&g_window); }
bool SDL_GetRenderOutputSize(SDL_Renderer* r, int* w, int* h) { return SDL_GetWindowSize(nullptr, w, h); }
bool SDL_GetCurrentRenderOutputSize(SDL_Renderer*, int* w, int* h) {
    if (R.target) {
        if (w) *w = R.target->w;
        if (h) *h = R.target->h;
        return true;
    }
    return SDL_GetWindowSize(nullptr, w, h);
}
bool SDL_SetRenderVSync(SDL_Renderer*, int) { return true; }
bool SDL_GetRenderVSync(SDL_Renderer*, int* v) {
    if (v) *v = 1;
    return true;
}
bool SDL_SetRenderLogicalPresentation(SDL_Renderer*, int w, int h, SDL_RendererLogicalPresentation mode) {
    R.logical_w = w, R.logical_h = h, R.logical_mode = mode;
    return true;
}
bool SDL_GetRenderLogicalPresentation(SDL_Renderer*, int* w, int* h, SDL_RendererLogicalPresentation* mode) {
    if (w) *w = R.logical_w;
    if (h) *h = R.logical_h;
    if (mode) *mode = R.logical_mode;
    return true;
}
bool SDL_GetRenderLogicalPresentationRect(SDL_Renderer*, SDL_FRect* rect) {
    if (!rect) return true;
    if (R.logical_mode == SDL_LOGICAL_PRESENTATION_DISABLED || R.logical_w <= 0 || R.logical_h <= 0) {
        *rect = {0, 0, float(kScreenW), float(kScreenH)};
        return true;
    }
    const float f = std::min(float(kScreenW) / R.logical_w, float(kScreenH) / R.logical_h);
    *rect = {(kScreenW - R.logical_w * f) * 0.5f, (kScreenH - R.logical_h * f) * 0.5f, R.logical_w * f, R.logical_h * f};
    return true;
}
bool SDL_RenderCoordinatesFromWindow(SDL_Renderer*, float wx, float wy, float* x, float* y) {
    SDL_FRect r;
    SDL_GetRenderLogicalPresentationRect(nullptr, &r);
    const float lw = R.logical_w > 0 && R.logical_mode != SDL_LOGICAL_PRESENTATION_DISABLED ? R.logical_w : kScreenW;
    const float lh = R.logical_h > 0 && R.logical_mode != SDL_LOGICAL_PRESENTATION_DISABLED ? R.logical_h : kScreenH;
    if (x) *x = (wx - r.x) * lw / r.w / R.scale_x;
    if (y) *y = (wy - r.y) * lh / r.h / R.scale_y;
    return true;
}
bool SDL_RenderCoordinatesToWindow(SDL_Renderer*, float x, float y, float* wx, float* wy) {
    SDL_FRect r;
    SDL_GetRenderLogicalPresentationRect(nullptr, &r);
    const float lw = R.logical_w > 0 && R.logical_mode != SDL_LOGICAL_PRESENTATION_DISABLED ? R.logical_w : kScreenW;
    const float lh = R.logical_h > 0 && R.logical_mode != SDL_LOGICAL_PRESENTATION_DISABLED ? R.logical_h : kScreenH;
    if (wx) *wx = r.x + x * R.scale_x * r.w / lw;
    if (wy) *wy = r.y + y * R.scale_y * r.h / lh;
    return true;
}
bool SDL_SetRenderScale(SDL_Renderer*, float x, float y) {
    R.scale_x = x, R.scale_y = y;
    return true;
}
bool SDL_GetRenderScale(SDL_Renderer*, float* x, float* y) {
    if (x) *x = R.scale_x;
    if (y) *y = R.scale_y;
    return true;
}
bool SDL_GetRenderViewport(SDL_Renderer*, SDL_Rect* r) {
    int w, h;
    SDL_GetCurrentRenderOutputSize(nullptr, &w, &h);
    if (R.logical_w > 0 && !R.target && R.logical_mode != SDL_LOGICAL_PRESENTATION_DISABLED) w = R.logical_w, h = R.logical_h;
    *r = {0, 0, w, h};
    return true;
}

bool SDL_SetRenderClipRect(SDL_Renderer*, const SDL_Rect* rect) {
    if (R.target) {
        R.target->has_clip = rect != nullptr;
        if (rect) R.target->clip = *rect;
    } else {
        R.screen_clip = rect != nullptr;
        if (rect) R.clip_screen = *rect;
    }
    return true;
}
bool SDL_GetRenderClipRect(SDL_Renderer*, SDL_Rect* rect) {
    const bool on = R.target ? R.target->has_clip : R.screen_clip;
    if (rect) *rect = on ? (R.target ? R.target->clip : R.clip_screen) : SDL_Rect{0, 0, 0, 0};
    return true;
}
bool SDL_RenderClipEnabled(SDL_Renderer*) { return R.target ? R.target->has_clip : R.screen_clip; }

bool SDL_SetRenderDrawColor(SDL_Renderer*, Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    R.draw[0] = r / 255.0f, R.draw[1] = g / 255.0f, R.draw[2] = b / 255.0f, R.draw[3] = a / 255.0f;
    return true;
}
bool SDL_SetRenderDrawColorFloat(SDL_Renderer*, float r, float g, float b, float a) {
    R.draw[0] = r, R.draw[1] = g, R.draw[2] = b, R.draw[3] = a;
    return true;
}
bool SDL_GetRenderDrawColor(SDL_Renderer*, Uint8* r, Uint8* g, Uint8* b, Uint8* a) {
    if (r) *r = Uint8(R.draw[0] * 255);
    if (g) *g = Uint8(R.draw[1] * 255);
    if (b) *b = Uint8(R.draw[2] * 255);
    if (a) *a = Uint8(R.draw[3] * 255);
    return true;
}
bool SDL_SetRenderDrawBlendMode(SDL_Renderer*, SDL_BlendMode m) {
    R.draw_blend = m;
    return true;
}
bool SDL_GetRenderDrawBlendMode(SDL_Renderer*, SDL_BlendMode* m) {
    if (m) *m = R.draw_blend;
    return true;
}

bool SDL_RenderClear(SDL_Renderer*) {
    Layer& l = layer();
    l.clear();
    if (R.target) {
        if (R.draw[3] > 0) { // (a cleared target: what it shows over)
            int w = R.target->w, h = R.target->h;
            const uint32_t c = argb(R.draw);
            const V q[6] = {{0, 0, 0, 0, c}, {float(w), 0, 0, 0, c}, {0, float(h), 0, 0, c},
                            {float(w), 0, 0, 0, c}, {float(w), float(h), 0, 0, c}, {0, float(h), 0, 0, c}};
            l.b.push_back({nullptr, SDL_BLENDMODE_BLEND, false, 0, 6});
            l.v.assign(q, q + 6);
        }
    } else
        R.clear[0] = R.draw[0], R.clear[1] = R.draw[1], R.clear[2] = R.draw[2];
    return true;
}

bool SDL_RenderFillRects(SDL_Renderer*, const SDL_FRect* rects, int n) {
    const uint32_t c = argb(R.draw);
    for (int k = 0; k < n; ++k) {
        const SDL_FRect& f = rects[k];
        const float x0 = f.x, y0 = f.y, x1 = f.x + f.w, y1 = f.y + f.h;
        const V q[6] = {{x0, y0, 0, 0, c}, {x1, y0, 0, 0, c}, {x0, y1, 0, 0, c},
                        {x1, y0, 0, 0, c}, {x1, y1, 0, 0, c}, {x0, y1, 0, 0, c}};
        if (R.target) fill_target(f, c, q);
        else add(nullptr, R.draw_blend, false, q, 6);
    }
    return true;
}
bool SDL_RenderFillRect(SDL_Renderer* r, const SDL_FRect* rect) {
    SDL_FRect all;
    if (!rect) {
        SDL_Rect vp;
        SDL_GetRenderViewport(r, &vp);
        all = {0, 0, float(vp.w), float(vp.h)};
        rect = &all;
    }
    return SDL_RenderFillRects(r, rect, 1);
}
bool SDL_RenderRect(SDL_Renderer* r, const SDL_FRect* rect) {
    if (!rect) return true;
    const SDL_FRect e[4] = {{rect->x, rect->y, rect->w, 1},
                            {rect->x, rect->y + rect->h - 1, rect->w, 1},
                            {rect->x, rect->y, 1, rect->h},
                            {rect->x + rect->w - 1, rect->y, 1, rect->h}};
    return SDL_RenderFillRects(r, e, 4);
}
bool SDL_RenderLine(SDL_Renderer*, float x0, float y0, float x1, float y1) {
    const float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
    if (len <= 0) return true;
    const float nx = -dy / len * 0.5f, ny = dx / len * 0.5f;
    const uint32_t c = argb(R.draw);
    const V q[6] = {{x0 + nx, y0 + ny, 0, 0, c}, {x1 + nx, y1 + ny, 0, 0, c}, {x0 - nx, y0 - ny, 0, 0, c},
                    {x1 + nx, y1 + ny, 0, 0, c}, {x1 - nx, y1 - ny, 0, 0, c}, {x0 - nx, y0 - ny, 0, 0, c}};
    add(nullptr, R.draw_blend, false, q, 6);
    return true;
}
bool SDL_RenderLines(SDL_Renderer* r, const SDL_FPoint* p, int n) {
    for (int k = 0; k + 1 < n; ++k) SDL_RenderLine(r, p[k].x, p[k].y, p[k + 1].x, p[k + 1].y);
    return true;
}
bool SDL_RenderDebugText(SDL_Renderer*, float, float, const char*) { return true; }

// -- textures

SDL_Texture* SDL_CreateTexture(SDL_Renderer*, SDL_PixelFormat format, SDL_TextureAccess access, int w, int h) {
    if (w <= 0 || h <= 0) return nullptr;
    Tex* t = new Tex();
    t->format = format, t->w = w, t->h = h, t->refcount = 1;
    t->access = access;
    if (access != SDL_TEXTUREACCESS_TARGET) {
        t->tw = pow2(w), t->th = pow2(h);
        t->ram.assign(size_t(w) * h, 0);
        g_textures.push_back(t);
    } else g_targets.push_back(t);
    return t;
}
SDL_Texture* SDL_CreateTextureWithProperties(SDL_Renderer* r, SDL_PropertiesID) {
    return nullptr; // (wrapping GPU textures: no GPU)
}
SDL_Texture* SDL_CreateTextureFromSurface(SDL_Renderer* r, SDL_Surface* s) {
    if (!s) return nullptr;
    SDL_Texture* t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, s->w, s->h);
    if (t && s->format == SDL_PIXELFORMAT_RGBA32) SDL_UpdateTexture(t, nullptr, s->pixels, s->pitch);
    return t;
}
void SDL_DestroyTexture(SDL_Texture* t) {
    if (!t) return;
    Tex* x = tex_of(t);
    if (R.target == x) R.target = nullptr;
    if (x->vram && x->owns_vram) pvr_mem_free(x->vram);
    if (x->bank) --g_banks[x->bank - 1].users;
    g_textures.erase(std::remove(g_textures.begin(), g_textures.end(), x), g_textures.end());
    g_targets.erase(std::remove(g_targets.begin(), g_targets.end(), x), g_targets.end());
    // (what was drawn with it and is still kept: not drawn any more)
    auto forget = [x](Layer& l) { l.b.erase(std::remove_if(l.b.begin(), l.b.end(), [x](const Batch& b) { return b.tex == x; }), l.b.end()); };
    forget(R.screen);
    for (Tex* t : g_targets) forget(t->layer);
    delete x;
}
bool SDL_GetTextureSize(SDL_Texture* t, float* w, float* h) {
    if (!t) return false;
    if (w) *w = float(t->w);
    if (h) *h = float(t->h);
    return true;
}
// Two RGBA images of one size drawn over each other (a font's two variants): with at most 16 pairs of colours between
// them, one 4-bit texture in VRAM for good seen through two palettes, and no copy in RAM (Moon Engine's
// plat_texture_create_pair). False when they have more, or no room: make ordinary textures then.
extern "C++" bool dc_texture_pair(int w, int h, const void* rgba_a, const void* rgba_b, SDL_Texture** ta, SDL_Texture** tb) {
    pvr_start();
    if (!R.pvr || w <= 0 || h <= 0 || w > 1024 || h > 1024) return false;
    const uint32_t* a = static_cast<const uint32_t*>(rgba_a);
    const uint32_t* b = static_cast<const uint32_t*>(rgba_b);
    uint32_t c[2][16] = {};
    int used = 0;
    std::vector<uint8_t> texel(size_t(w) * h);
    auto to_argb = [](uint32_t rgba) { // (the bytes R G B A in memory)
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&rgba);
        return uint32_t(p[3]) << 24 | uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2];
    };
    for (size_t i = 0, k = 0; i < texel.size(); ++i) {
        const uint32_t v = to_argb(a[i]), o = to_argb(b[i]);
        if (int(k) >= used || c[0][k] != v || c[1][k] != o)
            for (k = 0; int(k) < used && (c[0][k] != v || c[1][k] != o);) ++k;
        if (k == 16) return false;
        if (int(k) == used) c[0][k] = v, c[1][k] = o, ++used;
        texel[i] = uint8_t(k);
    }
    const int tw = pow2(w), th = pow2(h);
    const size_t bytes = size_t(tw) * th / 2;
    pvr_ptr_t vram = pvr_mem_malloc(bytes);
    if (!vram) return false;
    const int bank0 = take_bank(c[0]), bank1 = bank0 < 0 ? -1 : take_bank(c[1]);
    if (bank1 < 0) {
        if (bank0 >= 0) --g_banks[bank0].users;
        pvr_mem_free(vram);
        return false;
    }
    // Twiddled (the PVR's paletted textures are): a long texture is a row of squares of its short side, each in Morton
    // order, y in the low bit; rows and columns past the image repeat its edge.
    auto spread = [](unsigned v) {
        unsigned r = 0;
        for (int k = 0; k < 10; ++k) r |= ((v >> k) & 1u) << (2 * k);
        return r;
    };
    const int small = std::min(tw, th);
    int bits = 0;
    while ((1 << bits) < small) ++bits;
    std::vector<uint8_t> out(bytes);
    for (int y = 0; y < th; ++y) {
        const int sy = std::min(y, h - 1);
        for (int x = 0; x < tw; ++x) {
            const int k = texel[size_t(sy) * w + size_t(std::min(x, w - 1))];
            const unsigned at = (unsigned(x >> bits) + unsigned(y >> bits)) << (2 * bits) |
                                spread(unsigned(x) & unsigned(small - 1)) << 1 | spread(unsigned(y) & unsigned(small - 1));
            out[at >> 1] |= uint8_t(k << ((at & 1) * 4));
        }
    }
    pvr_txr_load(out.data(), vram, bytes);
    Tex* t[2];
    for (int i = 0; i < 2; ++i) {
        t[i] = new Tex();
        t[i]->format = SDL_PIXELFORMAT_RGBA32, t[i]->w = w, t[i]->h = h, t[i]->refcount = 1;
        t[i]->tw = tw, t[i]->th = th, t[i]->vram = vram;
        t[i]->bank = (i ? bank1 : bank0) + 1;
        t[i]->owns_vram = i == 0;
    }
    *ta = t[0], *tb = t[1];
    return true;
}

extern "C++" SDL_Texture* dc_texture(unsigned kind, int w, int h, std::shared_ptr<const gt3r::Bytes> data) {
    if (kind == 0) {
        if (!data || data->size() < size_t(w) * h * 2) return nullptr;
        SDL_Texture* t = SDL_CreateTexture(nullptr, SDL_PIXELFORMAT_ARGB4444, SDL_TEXTUREACCESS_STATIC, w, h);
        if (t) SDL_UpdateTexture(t, nullptr, data->data(), w * 2);
        return t;
    }
    // pvrtex's .dt (its file_dctex.h): +4 the chunk's size, +9 the header's in 32-byte units - 1, +12/+14 the
    // texture's width and height, +16 the PVR's texture word
    const gt3r::Bytes& d = *data;
    if (d.size() < 32 || std::memcmp(d.data(), "DcTx", 4) != 0) return nullptr;
    uint32_t chunk;
    std::memcpy(&chunk, d.data() + 4, 4);
    Tex* t = new Tex();
    t->format = SDL_PIXELFORMAT_ARGB4444, t->w = w, t->h = h, t->refcount = 1;
    t->tw = d[12] | d[13] << 8, t->th = d[14] | d[15] << 8;
    std::memcpy(&t->dt_word, d.data() + 16, 4);
    t->dt_head = (size_t(d[9]) + 1) * 32;
    t->dt_bytes = std::min<size_t>(chunk, d.size()) - t->dt_head;
    t->dt = std::move(data);
    g_textures.push_back(t);
    return t;
}

bool SDL_UpdateTexture(SDL_Texture* t, const SDL_Rect* rect, const void* pixels, int pitch) {
    Tex* x = tex_of(t);
    if (!x || x->ram.empty() || !pixels) return false;
    const SDL_Rect r = rect ? *rect : SDL_Rect{0, 0, x->w, x->h};
    if (x->format == SDL_PIXELFORMAT_ARGB4444) { // (converted offline: as stored)
        for (int y = 0; y < r.h; ++y)
            std::memcpy(&x->ram[size_t(r.y + y) * x->w + r.x], static_cast<const uint8_t*>(pixels) + size_t(y) * pitch,
                        size_t(r.w) * 2);
        x->dirty = true;
        return true;
    }
    const bool bgra = x->format == SDL_PIXELFORMAT_BGRA32 || x->format == SDL_PIXELFORMAT_ARGB8888;
    for (int y = 0; y < r.h; ++y) {
        const uint8_t* s = static_cast<const uint8_t*>(pixels) + size_t(y) * pitch;
        uint16_t* d = &x->ram[size_t(r.y + y) * x->w + r.x];
        for (int i = 0; i < r.w; ++i, s += 4) {
            const int R8 = bgra ? s[2] : s[0], B8 = bgra ? s[0] : s[2];
            d[i] = uint16_t((s[3] >> 4) << 12 | (R8 >> 4) << 8 | (s[1] >> 4) << 4 | (B8 >> 4));
        }
    }
    x->dirty = true;
    return true;
}
bool SDL_LockTexture(SDL_Texture* t, const SDL_Rect* rect, void** pixels, int* pitch) {
    Tex* x = tex_of(t);
    x->lock_rect = rect ? *rect : SDL_Rect{0, 0, x->w, x->h};
    x->locked.assign(size_t(x->lock_rect.w) * x->lock_rect.h * 4, 0);
    *pixels = x->locked.data();
    *pitch = x->lock_rect.w * 4;
    return true;
}
void SDL_UnlockTexture(SDL_Texture* t) {
    Tex* x = tex_of(t);
    SDL_UpdateTexture(t, &x->lock_rect, x->locked.data(), x->lock_rect.w * 4);
    std::vector<uint8_t>().swap(x->locked);
}
bool SDL_SetTextureBlendMode(SDL_Texture* t, SDL_BlendMode m) {
    if (t) tex_of(t)->blend = m;
    return true;
}
bool SDL_GetTextureBlendMode(SDL_Texture* t, SDL_BlendMode* m) {
    if (m) *m = t ? tex_of(t)->blend : SDL_BLENDMODE_NONE;
    return true;
}
bool SDL_SetTextureScaleMode(SDL_Texture* t, SDL_ScaleMode m) {
    if (t) tex_of(t)->scale = m;
    return true;
}
bool SDL_GetTextureScaleMode(SDL_Texture* t, SDL_ScaleMode* m) {
    if (m) *m = t ? tex_of(t)->scale : SDL_SCALEMODE_LINEAR;
    return true;
}
bool SDL_SetTextureColorMod(SDL_Texture* t, Uint8 r, Uint8 g, Uint8 b) {
    if (t) tex_of(t)->mod[0] = r / 255.0f, tex_of(t)->mod[1] = g / 255.0f, tex_of(t)->mod[2] = b / 255.0f;
    return true;
}
bool SDL_SetTextureColorModFloat(SDL_Texture* t, float r, float g, float b) {
    if (t) tex_of(t)->mod[0] = r, tex_of(t)->mod[1] = g, tex_of(t)->mod[2] = b;
    return true;
}
bool SDL_SetTextureAlphaMod(SDL_Texture* t, Uint8 a) {
    if (t) tex_of(t)->mod[3] = a / 255.0f;
    return true;
}
bool SDL_SetTextureAlphaModFloat(SDL_Texture* t, float a) {
    if (t) tex_of(t)->mod[3] = a;
    return true;
}
bool SDL_GetTextureAlphaModFloat(SDL_Texture* t, float* a) {
    if (a) *a = t ? tex_of(t)->mod[3] : 1;
    return true;
}
SDL_PropertiesID SDL_GetTextureProperties(SDL_Texture*) { return 0; }

bool SDL_SetRenderTarget(SDL_Renderer*, SDL_Texture* t) {
    R.target = t && tex_of(t)->access == SDL_TEXTUREACCESS_TARGET ? tex_of(t) : nullptr;
    return true;
}
SDL_Texture* SDL_GetRenderTarget(SDL_Renderer*) { return R.target; }

// -- drawing textures

bool SDL_RenderTextureRotated(SDL_Renderer*, SDL_Texture* texture, const SDL_FRect* src, const SDL_FRect* dst, double angle,
                              const SDL_FPoint* center, SDL_FlipMode flip) {
    Tex* t = tex_of(texture);
    if (!t) return false;
    const SDL_FRect s = src ? *src : SDL_FRect{0, 0, float(t->w), float(t->h)};
    SDL_FRect d;
    if (dst) d = *dst;
    else {
        SDL_Rect vp;
        SDL_GetRenderViewport(nullptr, &vp);
        d = {0, 0, float(vp.w), float(vp.h)};
    }
    if (s.w <= 0 || s.h <= 0 || d.w == 0 || d.h == 0) return true;
    if (angle == 0 && flip == SDL_FLIP_NONE && t->access != SDL_TEXTUREACCESS_TARGET) { // nearly all: letters, dials
        const float iw = 1.0f / float(t->w), ih = 1.0f / float(t->h);
        const float u0 = s.x * iw, v0 = s.y * ih, u1 = (s.x + s.w) * iw, v1 = (s.y + s.h) * ih, x1 = d.x + d.w, y1 = d.y + d.h;
        const uint32_t c = argb(t->mod);
        const V a{d.x, d.y, u0, v0, c}, b{x1, d.y, u1, v0, c}, e{d.x, y1, u0, v1, c}, f{x1, y1, u1, v1, c};
        const V tri[6] = {a, b, e, b, f, e};
        add(t, t->blend, t->scale == SDL_SCALEMODE_NEAREST, tri, 6);
        return true;
    }
    const float cx = center ? center->x : d.w * 0.5f, cy = center ? center->y : d.h * 0.5f;
    const float a = float(angle * 3.14159265358979 / 180.0), ca = std::cos(a), sa = std::sin(a);
    const bool fx = flip & SDL_FLIP_HORIZONTAL, fy = flip & SDL_FLIP_VERTICAL;
    // from the texture's pixels to the target's
    auto map = [&](float& x, float& y) {
        float lx = (x - s.x) / s.w, ly = (y - s.y) / s.h;
        if (fx) lx = 1 - lx;
        if (fy) ly = 1 - ly;
        const float px = lx * d.w - cx, py = ly * d.h - cy;
        x = d.x + cx + px * ca - py * sa, y = d.y + cy + px * sa + py * ca;
    };
    const float c[4] = {t->mod[0], t->mod[1], t->mod[2], t->mod[3]};
    const uint32_t col = argb(c);
    if (t->access == SDL_TEXTUREACCESS_TARGET) {
        // only what lies in the source rectangle: the destination cuts it
        Layer& l = layer();
        (void)l;
        SDL_FRect saved;
        const bool had = clip_of(saved);
        // clip to the destination (axis-aligned only) as well as the target's clip
        SDL_FRect dc = d;
        if (had) {
            const float x0 = std::max(dc.x, saved.x), y0 = std::max(dc.y, saved.y);
            const float x1 = std::min(dc.x + dc.w, saved.x + saved.w), y1 = std::min(dc.y + dc.h, saved.y + saved.h);
            dc = {x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0)};
        }
        const bool tgt = R.target != nullptr;
        const bool old_on = tgt ? R.target->has_clip : R.screen_clip;
        const SDL_Rect old = tgt ? R.target->clip : R.clip_screen;
        if (angle == 0) {
            const SDL_Rect ic{int(std::floor(dc.x)), int(std::floor(dc.y)), int(std::ceil(dc.w)), int(std::ceil(dc.h))};
            if (tgt) R.target->has_clip = true, R.target->clip = ic;
            else R.screen_clip = true, R.clip_screen = ic;
        }
        add_texture(t, nullptr, 0, map, col);
        if (tgt) R.target->has_clip = old_on, R.target->clip = old;
        else R.screen_clip = old_on, R.clip_screen = old;
        return true;
    }
    float xs[4] = {s.x, s.x + s.w, s.x, s.x + s.w}, ys[4] = {s.y, s.y, s.y + s.h, s.y + s.h};
    V q[4];
    for (int k = 0; k < 4; ++k) {
        q[k].u = xs[k] / t->w, q[k].v = ys[k] / t->h;
        map(xs[k], ys[k]);
        q[k].x = xs[k], q[k].y = ys[k], q[k].argb = col;
    }
    const V tri[6] = {q[0], q[1], q[2], q[1], q[3], q[2]};
    add_texture(t, tri, 6, map, col);
    return true;
}
bool SDL_RenderTexture(SDL_Renderer* r, SDL_Texture* t, const SDL_FRect* src, const SDL_FRect* dst) {
    return SDL_RenderTextureRotated(r, t, src, dst, 0, nullptr, SDL_FLIP_NONE);
}

bool SDL_RenderGeometry(SDL_Renderer*, SDL_Texture* texture, const SDL_Vertex* vertices, int num_vertices,
                        const int* indices, int num_indices) {
    Tex* t = tex_of(texture);
    const int n = indices ? num_indices : num_vertices;
    static std::vector<V> tri;
    tri.clear();
    const float* m = t ? t->mod : nullptr;
    const SDL_Vertex* last = nullptr;
    uint32_t col = 0;
    for (int k = 0; k < n; ++k) {
        const SDL_Vertex& s = vertices[indices ? indices[k] : k];
        // (runs of one colour, as nearly all are: packed once)
        if (!k || s.color.r != last->color.r || s.color.g != last->color.g || s.color.b != last->color.b || s.color.a != last->color.a) {
            float c[4] = {s.color.r, s.color.g, s.color.b, s.color.a};
            if (m)
                for (int j = 0; j < 4; ++j) c[j] *= m[j];
            col = argb(c);
        }
        last = &s;
        tri.push_back({s.position.x, s.position.y, s.tex_coord.x, s.tex_coord.y, col});
    }
    if (!t) {
        add(nullptr, R.draw_blend == SDL_BLENDMODE_NONE ? SDL_BLENDMODE_BLEND : R.draw_blend, false, tri.data(), tri.size());
        return true;
    }
    if (t->access == SDL_TEXTUREACCESS_TARGET) {
        // a target through geometry: laid out by the first triangle's mapping (quads: exact)
        if (tri.size() < 3) return true;
        const V &a = tri[0], &b = tri[1], &c = tri[2];
        const float du1 = (b.u - a.u) * t->w, dv1 = (b.v - a.v) * t->h, du2 = (c.u - a.u) * t->w, dv2 = (c.v - a.v) * t->h;
        const float det = du1 * dv2 - du2 * dv1;
        if (std::fabs(det) < 1e-6f) return true;
        auto map = [&](float& x, float& y) {
            const float pu = x - a.u * t->w, pv = y - a.v * t->h;
            const float s1 = (pu * dv2 - pv * du2) / det, s2 = (du1 * pv - dv1 * pu) / det;
            x = a.x + s1 * (b.x - a.x) + s2 * (c.x - a.x), y = a.y + s1 * (b.y - a.y) + s2 * (c.y - a.y);
        };
        add_texture(t, nullptr, 0, map, a.argb);
        return true;
    }
    add(t, t->blend, t->scale == SDL_SCALEMODE_NEAREST, tri.data(), tri.size());
    return true;
}

bool SDL_RenderPresent(SDL_Renderer*) {
    present();
    R.screen.clear();
    return true;
}
bool SDL_FlushRenderer(SDL_Renderer*) { return true; }
SDL_Surface* SDL_RenderReadPixels(SDL_Renderer*, const SDL_Rect*) { return nullptr; }

// ---- events and the controller ----------------------------------------------------------------------------------------

bool SDL_PollEvent(SDL_Event* e) {
    poll_input();
    if (g_events.empty()) return false;
    if (e) *e = g_events.front();
    g_events.pop_front();
    return true;
}
bool SDL_PushEvent(SDL_Event* e) {
    g_events.push_back(*e);
    return true;
}
void SDL_SetEventFilter(SDL_EventFilter, void*) {}

// Gamepad buttons and axes by name (the bindings are stored and parsed so): SDL's own names, in enum order.
namespace {
const char* const kButtonNames[SDL_GAMEPAD_BUTTON_COUNT] = {
    "a", "b", "x", "y", "back", "guide", "start", "leftstick", "rightstick", "leftshoulder", "rightshoulder", "dpup",
    "dpdown", "dpleft", "dpright", "misc1", "paddle1", "paddle2", "paddle3", "paddle4", "touchpad", "misc2", "misc3",
    "misc4", "misc5", "misc6"};
const char* const kAxisNames[SDL_GAMEPAD_AXIS_COUNT] = {"leftx", "lefty", "rightx", "righty", "lefttrigger",
                                                         "righttrigger"};
} // namespace
SDL_GamepadButton SDL_GetGamepadButtonFromString(const char* s) {
    for (int i = 0; s && i < SDL_GAMEPAD_BUTTON_COUNT; ++i)
        if (SDL_strcasecmp(s, kButtonNames[i]) == 0) return SDL_GamepadButton(i);
    return SDL_GAMEPAD_BUTTON_INVALID;
}
SDL_GamepadAxis SDL_GetGamepadAxisFromString(const char* s) {
    for (int i = 0; s && i < SDL_GAMEPAD_AXIS_COUNT; ++i)
        if (SDL_strcasecmp(s, kAxisNames[i]) == 0) return SDL_GamepadAxis(i);
    return SDL_GAMEPAD_AXIS_INVALID;
}
const char* SDL_GetGamepadStringForButton(SDL_GamepadButton b) {
    return b >= 0 && b < SDL_GAMEPAD_BUTTON_COUNT ? kButtonNames[b] : nullptr;
}
const char* SDL_GetGamepadStringForAxis(SDL_GamepadAxis a) {
    return a >= 0 && a < SDL_GAMEPAD_AXIS_COUNT ? kAxisNames[a] : nullptr;
}

bool SDL_GetRectIntersection(const SDL_Rect* a, const SDL_Rect* b, SDL_Rect* out) {
    if (!a || !b || a->w <= 0 || a->h <= 0 || b->w <= 0 || b->h <= 0) {
        if (out) *out = {};
        return false;
    }
    const int x0 = std::max(a->x, b->x), y0 = std::max(a->y, b->y);
    const int x1 = std::min(a->x + a->w, b->x + b->w), y1 = std::min(a->y + a->h, b->y + b->h);
    if (out) *out = {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    return x1 > x0 && y1 > y0;
}

// No properties are kept: every query gets its default.
bool SDL_GetBooleanProperty(SDL_PropertiesID, const char*, bool d) { return d; }
const char* SDL_GetStringProperty(SDL_PropertiesID, const char*, const char* d) { return d; }
void* SDL_GetPointerProperty(SDL_PropertiesID, const char*, void* d) { return d; }

// SDL's own encoding of a custom blend mode (SDL_blendmode.h; header_for reads its colour factors back)
SDL_BlendMode SDL_ComposeCustomBlendMode(SDL_BlendFactor sc, SDL_BlendFactor dc, SDL_BlendOperation co, SDL_BlendFactor sa,
                                         SDL_BlendFactor da, SDL_BlendOperation ao) {
    return SDL_BlendMode(uint32_t(co) | uint32_t(sc) << 4 | uint32_t(dc) << 8 | uint32_t(ao) << 16 | uint32_t(sa) << 20 |
                         uint32_t(da) << 24);
}

// Keys by name (GT3R_POINTER_SCRIPT's keydown:<name>): the few a menu uses.
namespace {
const struct {
    const char* name;
    SDL_Scancode code;
    SDL_Keycode key;
} kKeyNames[] = {{"Return", SDL_SCANCODE_RETURN, SDLK_RETURN}, {"Escape", SDL_SCANCODE_ESCAPE, SDLK_ESCAPE},
                 {"Up", SDL_SCANCODE_UP, SDLK_UP},             {"Down", SDL_SCANCODE_DOWN, SDLK_DOWN},
                 {"Left", SDL_SCANCODE_LEFT, SDLK_LEFT},       {"Right", SDL_SCANCODE_RIGHT, SDLK_RIGHT},
                 {"Space", SDL_SCANCODE_SPACE, SDLK_SPACE},    {"Backspace", SDL_SCANCODE_BACKSPACE, SDLK_BACKSPACE},
                 {"Tab", SDL_SCANCODE_TAB, SDLK_TAB}};
} // namespace
SDL_Scancode SDL_GetScancodeFromName(const char* name) {
    for (const auto& k : kKeyNames)
        if (SDL_strcasecmp(name, k.name) == 0) return k.code;
    return SDL_SCANCODE_UNKNOWN;
}
SDL_Keycode SDL_GetKeyFromScancode(SDL_Scancode code, SDL_Keymod, bool) {
    for (const auto& k : kKeyNames)
        if (k.code == code) return k.key;
    return SDLK_UNKNOWN;
}
bool SDL_HasGamepad(void) { return true; }
bool SDL_IsGamepad(SDL_JoystickID id) { return id == kPadId; }
SDL_Gamepad* SDL_OpenGamepad(SDL_JoystickID id) { return id == kPadId ? static_cast<SDL_Gamepad*>(&g_pad) : nullptr; }
void SDL_CloseGamepad(SDL_Gamepad*) {}
SDL_Joystick* SDL_OpenJoystick(SDL_JoystickID id) { return id == kPadId ? static_cast<SDL_Joystick*>(&g_joy) : nullptr; }
void SDL_CloseJoystick(SDL_Joystick*) {}
SDL_Joystick* SDL_GetGamepadJoystick(SDL_Gamepad*) { return static_cast<SDL_Joystick*>(&g_joy); }
const char* SDL_GetGamepadName(SDL_Gamepad*) { return "Dreamcast Controller"; }
const char* SDL_GetJoystickName(SDL_Joystick*) { return "Dreamcast Controller"; }
const char* SDL_GetJoystickNameForID(SDL_JoystickID) { return "Dreamcast Controller"; }
SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad*) { return SDL_GAMEPAD_TYPE_STANDARD; }
bool SDL_GamepadHasButton(SDL_Gamepad*, SDL_GamepadButton b) {
    for (const ButtonMap& m : kButtons)
        if (m.button == b) return true;
    return false;
}
bool SDL_GamepadHasAxis(SDL_Gamepad*, SDL_GamepadAxis a) {
    return a == SDL_GAMEPAD_AXIS_LEFTX || a == SDL_GAMEPAD_AXIS_LEFTY || a == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ||
           a == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
}
bool SDL_GetGamepadButton(SDL_Gamepad*, SDL_GamepadButton b) { return pad_button(b); }
Sint16 SDL_GetGamepadAxis(SDL_Gamepad*, SDL_GamepadAxis a) {
    return a >= 0 && a < SDL_GAMEPAD_AXIS_COUNT ? Sint16(g_axes[a]) : 0;
}
SDL_GamepadButtonLabel SDL_GetGamepadButtonLabel(SDL_Gamepad*, SDL_GamepadButton b) {
    switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return SDL_GAMEPAD_BUTTON_LABEL_A;
    case SDL_GAMEPAD_BUTTON_EAST: return SDL_GAMEPAD_BUTTON_LABEL_B;
    case SDL_GAMEPAD_BUTTON_WEST: return SDL_GAMEPAD_BUTTON_LABEL_X;
    case SDL_GAMEPAD_BUTTON_NORTH: return SDL_GAMEPAD_BUTTON_LABEL_Y;
    default: return SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
    }
}
const bool* SDL_GetKeyboardState(int* n) {
    static bool keys[SDL_SCANCODE_COUNT];
    if (n) *n = SDL_SCANCODE_COUNT;
    return keys;
}
SDL_MouseButtonFlags SDL_GetMouseState(float* x, float* y) {
    if (x) *x = 0;
    if (y) *y = 0;
    return 0;
}

} // extern "C"


