// The Dreamcast's assets (make assets):
//
//   dc-cars <outdir> [model...]   cars (cars/day/<model>, every one when none is named) the same way, to <outdir>/<model>.dcm:
//                                 each LOD with its wheels, brakes and shadows, lit as it is drawn
//   dc-course <label> <out.dcm>   a course as the Dreamcast draws it (src/platform/dc/dcm.h): its scenery, backdrop and
//                                 sky as strips in cull groups, its textures through KOS's pvrtex (VQ, mipmaps when
//                                 square) at 8..256 px, cached by content in tex/ beside the out folder (pc/dc/tex)
//
// The scenery is what the PC race draws (race/race_scene.cpp) less the shadow masks (they switch the road's sheen off under
// trees and bridges): its passes on the frame's alpha get that alpha per vertex here.

#include "tool.h"

#include "formats/course/ai_lines.h"
#include "formats/course/course_file.h"
#include "formats/course/course_model.h"
#include "formats/course/visibility.h"
#include "formats/model/brake_model.h"
#include "formats/model/car_model.h"
#include "formats/model/wheel_spec.h"
#include "game/data/car_database.h"
#include "formats/png_writer.h"
#include "formats/dc/dc_images.h"
#include "menu/menu_scene.h"
#include "platform/dc/dcm.h"
#include "race/sun_glare.h"
#include "render/math3d.h"
#include "render/view3d.h"
#include "disc/core_image.h"
#include "sim/exact/program_data.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <map>
#include <string>
#include <vector>

namespace gt3r::tool {

namespace {

using namespace gt3r::course;

u32 pow2_in(u32 n) { // the power of two nearest n, 8..256
    u32 p = 8;
    while (p < 256 && p * 3 / 2 < n) p *= 2;
    return p;
}

struct Out {
    std::string tex_dir; // pvrtex's .dt files, by content
    std::vector<dcm_texture> tex;
    std::vector<std::string> dt; // each texture's .dt
    struct Texels { int format; std::vector<u32> px; };
    std::vector<Texels> texels;  // a car's: what each was made from (alike)
    std::vector<std::pair<std::string, std::string>> todo; // pngs to convert with their pvrtex options
    struct Set {
        std::vector<dcm_group> groups;
        std::vector<dcm_strip> strips;
        std::vector<dcm_vert> verts;
        std::vector<std::array<s8, 4>> normals; // one a vertex
        bool lit = false;                       // some strip needs them
    } sets[DCM_SETS * DCM_LEVELS]; // (a course has the first DCM_SETS)
    std::vector<dcm_probe> probes;
    std::vector<dcm_material> mats;
    Bytes vis; // padded to 4 bytes
};

// The texture of `out` that `px` (w x h) is but for its size, as GT3's far models of a car have their own small copies of
// the near one's: the like of it at least as large; -1 none.
int alike(const Out& out, const dcm_texture& d, int format, const std::vector<u32>& px, int level) {
    int found = -1;
    double least = level > 1 ? 24.0 * 24.0 : 14.0 * 14.0; // (the mean square of the difference, 0..255: more for the farthest)
    for (size_t t = 0; t < out.texels.size(); ++t) {
        const dcm_texture& o = out.tex[t];
        if (out.texels[t].format != format || o.clamp != d.clamp || o.w < d.w || u32(o.w) * d.h != u32(o.h) * d.w) continue;
        const u32 k = o.w / d.w;
        double sum = 0;
        for (u32 y = 0; y < d.h; ++y)
            for (u32 x = 0; x < d.w; ++x)
                for (int c = 0; c < 32; c += 8) {
                    u32 mean = 0;
                    for (u32 j = 0; j < k * k; ++j) mean += out.texels[t].px[size_t(y * k + j / k) * o.w + x * k + j % k] >> c & 255;
                    const double e = double(mean) / (k * k) - double(px[size_t(y) * d.w + x] >> c & 255);
                    sum += e * e;
                }
        sum /= 4.0 * d.w * d.h;
        if (sum < least) least = sum, found = int(t);
    }
    return found;
}

// A model texture as the Dreamcast's: resampled to a power of two (nearest texel), its alpha as its strips use it
// (`format`: opaque, cut out below alpha `cut`, blended; added: black where cut out), to pvrtex unless a .dt of the same texels is
// there, its colours x `gain`. Its index: one there already when it is the same.
enum { kOpaque, kCutOut, kNet, kBlended, kAdded }; // (kNet: cut out at its full size, its smaller levels see-through)
int add_texture(Out& out, const scene::Texture& t, int format, u32 cut = 128, const std::array<float, 3>& gain = {1, 1, 1},
                int level = 0) { // (`level`: the car's model it is for, 0 the near one)
    dcm_texture d{};
    d.w = u16(pow2_in(t.width)), d.h = u16(pow2_in(t.height));
    d.clamp = u8((t.clamp_u ? 1 : 0) | (t.clamp_v ? 2 : 0));
    std::vector<u32> px(size_t(d.w) * d.h), soft(px.size()); // (soft: before the cut)
    double sum[4] = {};
    for (u32 y = 0; y < d.h; ++y)
        for (u32 x = 0; x < d.w; ++x) {
            const u32 sx = std::min(t.width - 1, u32((x + 0.5) * t.width / d.w));
            const u32 sy = std::min(t.height - 1, u32((y + 0.5) * t.height / d.h));
            u32 c = t.rgba.empty() || !t.width ? 0xFFFFFFFFu : t.rgba[size_t(sy) * t.width + sx];
            const u32 a = c >> 24;
            for (int k = 0; k < 3; ++k)
                c = (c & ~(0xFFu << 8 * k)) | u32(std::min(255.0f, float(c >> 8 * k & 255) * gain[size_t(k)] + 0.5f)) << 8 * k;
            soft[size_t(y) * d.w + x] = c;
            if (format == kOpaque) c |= 0xFF000000u;
            else if (format == kAdded) c = a >= cut ? c | 0xFF000000u : 0xFF000000u;
            else if (format == kCutOut || format == kNet) c = (c & 0xFFFFFFu) | (a >= cut ? 0xFF000000u : 0);
            px[size_t(y) * d.w + x] = c;
            sum[0] += c & 0xFF, sum[1] += c >> 8 & 0xFF, sum[2] += c >> 16 & 0xFF, sum[3] += c >> 24;
        }
    if (format == kNet && sum[3] > 0) { // the holes in the wires' colour, or they pale it in the smaller levels
        double wire[3] = {};
        for (u32 c : px)
            for (int k = 0; k < 3; ++k) wire[k] += c >> 24 ? c >> 8 * k & 0xFF : 0;
        u32 mean = 0;
        for (int k = 0; k < 3; ++k) mean |= u32(wire[k] * 255 / sum[3]) << 8 * k;
        for (u32& c : px)
            if (!(c >> 24)) c = mean;
    }
    const double n = double(d.w) * d.h;
    d.tint = u32(sum[3] / n) << 24 | u32(sum[0] / n) << 16 | u32(sum[1] / n) << 8 | u32(sum[2] / n);
    const bool mips = d.w == d.h; // (the PVR's mipmaps are square)
    // AUTO goes by the full size: alphas of 0 and 1 alone get one bit, and a blended net is gone from its mipmaps.
    // A small one's codebook has no more entries than it has 2 x 2 blocks (nothing is lost).
    u32 blocks = u32(d.w) * d.h / 4;
    for (u32 w = mips ? d.w / 2u : 0; w; w /= 2) blocks += std::max(1u, w * w / 4);
    const std::string options = std::string(mips && (format == kBlended || format == kNet) ? "ARGB4444" : "AUTO") + " -c" +
                                (blocks < 256 ? " " + std::to_string((blocks + 3) & ~3u) : "") + (mips ? " -m" : "");
    // A cut-out's smaller levels, cut after the averaging and with the unseen texels' colours in it, as the PC's: a fine
    // net goes solid far off and a tree takes its background's green.
    std::vector<std::vector<u32>> levels;
    if (mips && format == kCutOut)
        for (u32 w = d.w / 2u; w; w /= 2) {
            std::vector<u32> half(size_t(w) * w), seen(half.size());
            for (u32 y = 0; y < w; ++y)
                for (u32 x = 0; x < w; ++x) {
                    const u32* q = &soft[size_t(y) * 4 * w + x * 2];
                    u32 c = 0;
                    for (int k = 0; k < 32; k += 8)
                        c |= (((q[0] >> k & 255) + (q[1] >> k & 255) + (q[2 * w] >> k & 255) + (q[2 * w + 1] >> k & 255) + 2) / 4) << k;
                    half[size_t(y) * w + x] = c;
                    seen[size_t(y) * w + x] = (c & 0xFFFFFFu) | (c >> 24 >= cut ? 0xFF000000u : 0);
                }
            levels.push_back(std::move(seen));
            soft = std::move(half);
        }
    u64 hash = 1469598103934665603ull; // FNV-1a over the options and the texels
    for (const char* c = options.c_str(); *c; ++c) hash = (hash ^ u8(*c)) * 1099511628211ull;
    for (u32 c : px)
        for (int k = 0; k < 4; ++k) hash = (hash ^ (c >> (8 * k) & 0xFF)) * 1099511628211ull;
    for (const std::vector<u32>& level : levels)
        for (u32 c : level)
            for (int k = 0; k < 4; ++k) hash = (hash ^ (c >> (8 * k) & 0xFF)) * 1099511628211ull;
    char name[64];
    std::snprintf(name, sizeof name, "%016llx_%ux%u", (unsigned long long)hash, unsigned(d.w), unsigned(d.h));
    const std::string dt = out.tex_dir + "/" + name + ".dt";
    for (size_t t = 0; t < out.tex.size(); ++t)
        if (out.dt[t] == dt && out.tex[t].clamp == d.clamp) return int(t);
    if (level)
        if (const int t = alike(out, d, format, px, level); t >= 0) return t;
    if (!std::filesystem::exists(dt)) {
        const std::string png = out.tex_dir + "/" + name + ".png";
        for (size_t k = 0; k < levels.size(); ++k)
            save(out.tex_dir + "/" + name + ".m" + std::to_string(k + 1) + ".png", encode_png(d.w >> (k + 1), d.w >> (k + 1), levels[k]));
        if (save(png, encode_png(d.w, d.h, px))) out.todo.emplace_back(png, options);
    }
    out.tex.push_back(d);
    out.dt.push_back(dt);
    out.texels.push_back({format, std::move(px)});
    return int(out.tex.size()) - 1;
}

// The textures not converted yet, through pvrtex four at a time; each .dt written whole (renamed when done).
bool run_pvrtex(Out& out) {
    if (out.todo.empty()) return true;
    const char* tool = std::getenv("PVRTEX");
    const std::string pvrtex = tool && *tool ? tool : "/opt/toolchains/dc/kos/utils/pvrtex/pvrtex";
    const std::string list = out.tex_dir + "/todo.txt";
    {
        std::ofstream f(list);
        for (const auto& [png, options] : out.todo) f << png << " '" << options << "'\n";
    }
    const std::string cmd = "xargs -P4 -n2 sh -c 'p=${0%.png}; o=$1; set -- -i \"$0\"; " // (.m<n>.png: its smaller levels)
                            "for q in \"$p\".m*.png; do [ -f \"$q\" ] && set -- \"$@\" -i \"$q\"; done; \"" + pvrtex +
                            "\" \"$@\" -o \"$p.$$.dt\" -f $o >/dev/null 2>&1 && "
                            "mv -f \"$p.$$.dt\" \"$p.dt\"; rm -f \"$0\" \"$p\".m*.png' < \"" + list + "\"";
    std::printf("pvrtex: %zu textures\n", out.todo.size());
    std::fflush(stdout);
    const int r = std::system(cmd.c_str());
    std::filesystem::remove(list);
    out.todo.clear();
    return r == 0;
}

u32 argb_of(u32 rgba, bool twice) {
    u32 r = rgba & 0xFF, g = rgba >> 8 & 0xFF, b = rgba >> 16 & 0xFF;
    const u32 a = rgba >> 24;
    if (twice) r = std::min(255u, r * 2), g = std::min(255u, g * 2), b = std::min(255u, b * 2);
    return a << 24 | r << 16 | g << 8 | b;
}

// How the drawing colours a primitive (dcm.h), -1: not drawn.
int mode_of(const scene::Primitive& p, bool car) {
    using namespace scene;
    if (p.index_count < 3) return -1;
    if (p.flags & (kAlphaOnly | kDepthOnly | kMultiplyDest)) return -1; // (the frame-alpha passes, destination multiplies)
    if (p.env_kind) return p.texture < 0 ? -1 : p.env_kind == 2 ? DCM_SPHERE : DCM_PANORAMA;
    if (p.flags & kEnvironmentMap) return car ? DCM_REFLECT : -1;
    if (p.material.valid && !(p.flags & kUnlit)) return p.material.specular_local ? DCM_SHEEN : DCM_LIT;
    return DCM_PRELIT;
}

enum { NO_SCREEN, SCREEN, SCREEN_MIPS }; // is_screen of a texture; and it has mipmaps (it is square)
bool is_net(const scene::Primitive& p) { // cut out, not blended at all in GT3
    return (p.flags & scene::kAlphaTest) && !(p.flags & (scene::kAlphaFailBlend | scene::kAlphaBlend | scene::kAdditive));
}
u8 strip_flags(const scene::Primitive& p, int mode, u8 screen = NO_SCREEN) { // `screen`: its texture's
    using namespace scene;
    if (mode == DCM_REFLECT || mode == DCM_SHEEN || (p.flags & kDestAlphaAdd)) return DCM_STRIP_BLEND | DCM_STRIP_SUM;
    if (p.flags & kAdditive) return DCM_STRIP_BLEND | DCM_STRIP_ADDITIVE;
    if (screen && (p.flags & kAlphaTest) && (p.flags & kAlphaFailBlend)) return DCM_STRIP_BLEND;
    if (screen == SCREEN_MIPS && is_net(p)) return DCM_STRIP_BLEND;
    if ((p.flags & kAlphaBlend) && !(p.flags & kAlphaFailBlend)) return DCM_STRIP_BLEND; // (shadows, marks on the road)
    if (p.flags & kAlphaTest) return DCM_STRIP_ALPHA_TEST; // (foliage's alpha-fail blend: the cut-out alone)
    return 0;
}

// Mostly see-through at a quarter of its size (a fence, a windbreak, a fine net): blended, a cut-out loses its wires
// or goes solid in its smaller mipmaps.
bool is_screen(const scene::Texture& t) {
    size_t half = 0, n = 0;
    for (u32 y = 0; y + 4 <= t.height && !t.rgba.empty(); y += 4)
        for (u32 x = 0; x + 4 <= t.width; x += 4, ++n) {
            u32 a = 0;
            for (u32 k = 0; k < 16; ++k) a += t.rgba[size_t(y + k / 4) * t.width + x + k % 4] >> 24;
            half += a > 24 * 16 && a < 232 * 16;
        }
    return half * 2 > n;
}

int format_of(const scene::Primitive& p, u8 flags) {
    return flags & DCM_STRIP_SUM ? (p.flags & scene::kAlphaTest ? kAdded : kOpaque)
         : flags & DCM_STRIP_BLEND ? (is_net(p) ? kNet : kBlended) : flags & DCM_STRIP_ALPHA_TEST ? kCutOut : kOpaque;
}

// A lit packet of a course (not a car: the drawing lights those): its lights never move, so its colour is made here.
u32 lit_argb(const scene::Material& mt, const render::ItemLights& l, const float n[3], u32 rgba) {
    u32 out = rgba & 0xFF000000u;
    for (int k = 0; k < 3; ++k) {
        float c = mt.emission[k] + l.ambient[k] * mt.ambient[k];
        for (int i = 0; i < l.count; ++i)
            c += l.diffuse[i][k] * mt.diffuse[k] * std::max(0.0f, n[0] * l.dir[i][0] + n[1] * l.dir[i][1] + n[2] * l.dir[i][2]);
        out |= u32(std::clamp(c * mt.scale, 0.0f, 1.0f) * 255.0f + 0.5f) << (16 - 8 * k);
    }
    return out;
}

int add_material(Out& out, const scene::Primitive& p) {
    dcm_material d{};
    const scene::Material& m = p.material;
    for (int k = 0; k < 3; ++k) {
        d.ambient[k] = m.ambient[k], d.diffuse[k] = m.diffuse[k], d.specular[k] = m.specular[k];
        d.emission[k] = m.emission[k], d.lamp[k] = m.lamp_emission[k];
        d.c0[k] = p.env_rows ? p.env_c0[k] : 1, d.c1[k] = p.env_rows ? p.env_c1[k] : 0.8f;
        d.point[k] = p.env_point_pos[k];
    }
    d.scale = m.scale, d.shininess = m.shininess, d.has_point = p.env_point;
    for (size_t i = 0; i < out.mats.size(); ++i)
        if (!std::memcmp(&out.mats[i], &d, sizeof d)) return int(i);
    out.mats.push_back(d);
    return int(out.mats.size()) - 1;
}

float texel_alpha(const scene::Texture& t, float u, float v) {
    if (t.rgba.empty() || !t.width) return 1;
    u = t.clamp_u ? std::clamp(u, 0.0f, 1.0f) : u - std::floor(u), v = t.clamp_v ? std::clamp(v, 0.0f, 1.0f) : v - std::floor(v);
    return float(t.rgba[size_t(std::min(t.height - 1, u32(v * float(t.height)))) * t.width + std::min(t.width - 1, u32(u * float(t.width)))] >> 24) / 255.0f;
}

// The mean of f(weights of the corners) over a triangle.
template <class F> float triangle_mean(F f) {
    float sum = 0;
    int n = 0;
    for (int i = 0; i < 6; ++i)
        for (int j = 0; i + j < 6; ++j, ++n) sum += f((i + 1 / 3.0f) / 6, (j + 1 / 3.0f) / 6);
    return sum / float(n);
}

// How much of it each vertex of a pass on the frame's alpha adds (0..1): GT3 weights it per pixel by the alpha the passes
// under it left, here the mean of that over the triangles round the vertex. A car's reflections: the alpha of the texture
// under them (the pass has it), nothing where another pass covers them (scene::kDestAlphaTest). A course's: the vertex
// alpha, x the alpha of the road's texture there (`under`, by position).
using Under = std::map<std::array<float, 3>, float>;
std::vector<float> pass_weights(const scene::Model& m, const scene::Mesh& mesh, const scene::Primitive& p, int mode, const Under& under) {
    std::vector<float> sum(mesh.vertices.size()), area(mesh.vertices.size());
    for (u32 k = 0; k + 2 < p.index_count; k += 3) {
        const u32* t = &mesh.indices[p.first_index + k];
        const scene::Vertex* v[3] = {&mesh.vertices[t[0]], &mesh.vertices[t[1]], &mesh.vertices[t[2]]};
        const float a[3] = {float(v[0]->color >> 24) / 255, float(v[1]->color >> 24) / 255, float(v[2]->color >> 24) / 255};
        const render::Vec3 e1{v[1]->pos[0] - v[0]->pos[0], v[1]->pos[1] - v[0]->pos[1], v[1]->pos[2] - v[0]->pos[2]};
        const render::Vec3 e2{v[2]->pos[0] - v[0]->pos[0], v[2]->pos[1] - v[0]->pos[1], v[2]->pos[2] - v[0]->pos[2]};
        const float s = render::length(render::cross(e1, e2)) + 1e-9f;
        for (int j = 0; j < 3; ++j) {
            float w = a[j];
            if (mode == DCM_REFLECT)
                w = triangle_mean([&](float b, float c) {
                    const float d = 1 - b - c;
                    float ta = p.texture < 0 ? 1.0f : texel_alpha(m.textures[size_t(p.texture)], v[0]->uv[0] * d + v[1]->uv[0] * b + v[2]->uv[0] * c,
                                                                 v[0]->uv[1] * d + v[1]->uv[1] * b + v[2]->uv[1] * c);
                    if (p.under_ref >= 0 && ta <= p.under_ref) ta = p.under_alpha;
                    ta *= a[0] * d + a[1] * b + a[2] * c;
                    return (p.flags & scene::kDestAlphaTest) && ta > 254 / 255.0f ? 0.0f : ta;
                });
            else if (auto it = under.find({v[j]->pos[0], v[j]->pos[1], v[j]->pos[2]}); it != under.end())
                w *= it->second;
            sum[t[j]] += w * s, area[t[j]] += s;
        }
    }
    for (size_t i = 0; i < sum.size(); ++i) sum[i] = area[i] > 0 ? sum[i] / area[i] : 0;
    return sum;
}

// The alpha the mesh's plain passes leave in the frame at each of their vertices, less the vertex's own: their texture's.
Under under_of(const scene::Model& m, const scene::Mesh& mesh) {
    Under out;
    std::map<int, float> mean;
    for (const scene::Primitive& p : mesh.primitives) {
        const int mode = mode_of(p, false);
        if ((mode != DCM_PRELIT && mode != DCM_LIT) || (p.flags & (scene::kKeepAlpha | scene::kAdditive)) || p.texture < 0) continue;
        auto [it, fresh] = mean.emplace(p.texture, 0.0f);
        const scene::Texture& t = m.textures[size_t(p.texture)];
        if (fresh && !t.rgba.empty()) {
            double sum = 0;
            for (size_t i = 0; i < size_t(t.width) * t.height; ++i) sum += t.rgba[i] >> 24;
            it->second = float(sum / (255.0 * t.width * t.height));
        }
        for (u32 k = 0; k < p.index_count; ++k) {
            const float* q = mesh.vertices[mesh.indices[p.first_index + k]].pos;
            out[{q[0], q[1], q[2]}] = it->second;
        }
    }
    return out;
}

// A course's cut-out strips with no hole in the part of the texture they show, to the opaque list: it costs the PVR less.
// Not those that lie on another surface (they would flicker in it: the cut-outs are drawn a little nearer).
void solid_strips(const Out& out, Out::Set& s) {
    using render::Vec3;
    struct Tri {
        Vec3 p[3], n;
        float lo[3], hi[3];
        size_t strip;
    };
    std::vector<Tri> tris;
    std::vector<char> solid(s.strips.size());
    size_t at = 0;
    for (size_t i = 0; i < s.strips.size(); at += s.strips[i++].len) {
        const dcm_strip& d = s.strips[i];
        if (d.flags & DCM_STRIP_BLEND) continue;
        const dcm_vert* v = &s.verts[at];
        if (d.flags & DCM_STRIP_ALPHA_TEST && d.tex >= 0) {
            const dcm_texture& t = out.tex[size_t(d.tex)];
            float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
            bool ok = true;
            for (u32 k = 0; k < d.len; ++k) {
                lo[0] = std::min(lo[0], v[k].u), hi[0] = std::max(hi[0], v[k].u);
                lo[1] = std::min(lo[1], v[k].v), hi[1] = std::max(hi[1], v[k].v);
                ok = ok && v[k].argb >> 24 >= 250;
            }
            const int x0 = int(std::floor(lo[0] * t.w - 0.5f)), x1 = std::min(int(std::ceil(hi[0] * t.w + 0.5f)), x0 + t.w);
            const int y0 = int(std::floor(lo[1] * t.h - 0.5f)), y1 = std::min(int(std::ceil(hi[1] * t.h + 0.5f)), y0 + t.h);
            for (int y = y0; ok && y < y1; ++y) // (sizes are powers of two)
                for (int x = x0; ok && x < x1; ++x) ok = out.texels[size_t(d.tex)].px[size_t(y & (t.h - 1)) * t.w + size_t(x & (t.w - 1))] >> 24 == 255;
            solid[i] = ok;
        }
        for (u32 k = 0; k + 2 < d.len; ++k) {
            Tri t{};
            for (u32 j = 0; j < 3; ++j) t.p[j] = {v[k + j].x, v[k + j].y, v[k + j].z};
            t.n = render::cross(t.p[1] - t.p[0], t.p[2] - t.p[0]);
            const float l = render::length(t.n);
            if (l < 1e-6f) continue;
            t.n = t.n * (1 / l);
            for (int j = 0; j < 3; ++j) {
                const float q[3] = {(&t.p[0].x)[j], (&t.p[1].x)[j], (&t.p[2].x)[j]};
                t.lo[j] = std::min({q[0], q[1], q[2]}) - 0.1f, t.hi[j] = std::max({q[0], q[1], q[2]}) + 0.1f;
            }
            t.strip = i;
            tris.push_back(t);
        }
    }
    auto under = [&](const Tri& a, const Tri& b) { // some of `a` on `b`
        if (std::fabs(render::dot(a.n, b.n)) < 0.98f) return false;
        const Vec3 middle = (a.p[0] + a.p[1] + a.p[2]) * (1 / 3.0f);
        for (int k = 0; k < 4; ++k) {
            const Vec3 q = k == 3 ? middle : (middle + a.p[k]) * 0.5f;
            if (std::fabs(render::dot(b.n, q - b.p[0])) > 0.06f) continue;
            bool in = true;
            for (int e = 0; e < 3 && in; ++e) in = render::dot(render::cross(b.p[(e + 1) % 3] - b.p[e], q - b.p[e]), b.n) >= -1e-4f;
            if (in) return true;
        }
        return false;
    };
    for (const Tri& a : tris) {
        if (!solid[a.strip]) continue;
        for (const Tri& b : tris) {
            if (b.strip == a.strip || b.lo[0] > a.hi[0] || b.hi[0] < a.lo[0] || b.lo[2] > a.hi[2] || b.hi[2] < a.lo[2] || b.lo[1] > a.hi[1] || b.hi[1] < a.lo[1]) continue;
            if (!under(a, b) && !under(b, a)) continue;
            solid[a.strip] = 0;
            break;
        }
    }
    for (size_t i = 0; i < solid.size(); ++i)
        if (solid[i]) s.strips[i].flags &= u8(~DCM_STRIP_ALPHA_TEST);
}

// One set: every mesh a group, every primitive's triangles joined into strips where they share an edge. `lights`: a
// course's (null: a car, lit as it is drawn). A course's passes that shine go to the set `shine`.
void add_set(Out& out, int set, const scene::Model& m, const render::ItemLights* lights = nullptr, int shine = -1, bool only_shine = false) {
    if (shine >= 0 && !only_shine) add_set(out, shine, m, lights, shine, true);
    auto drawn = [&](const scene::Primitive& p) {
        const int mode = mode_of(p, !lights);
        const bool shines = mode == DCM_SHEEN || mode == DCM_SPHERE || mode == DCM_PANORAMA || (mode >= 0 && (p.flags & scene::kDestAlphaAdd));
        return mode >= 0 && (!lights || shines == only_shine);
    };
    // Vertex colours past 1.0 (scene::kVertexColor2x), which the PVR has not: the texture brighter by the most of them.
    std::vector<std::array<float, 3>> gain(m.textures.size(), {1, 1, 1});
    for (const scene::Mesh& mesh : m.meshes)
        for (const scene::Primitive& p : mesh.primitives)
            if ((p.flags & scene::kVertexColor2x) && p.texture >= 0 && size_t(p.texture) < gain.size() && drawn(p) && mode_of(p, !lights) == DCM_PRELIT)
                for (u32 k = 0; k < p.index_count; ++k)
                    for (int q = 0; q < 3; ++q) {
                        float& g = gain[size_t(p.texture)][size_t(q)];
                        g = std::max(g, float(mesh.vertices[mesh.indices[p.first_index + k]].color >> 8 * q & 255) / 128.0f);
                    }
    for (size_t t = 0; t < gain.size(); ++t) // (no more than leaves its bright texels, all but 2 %, under white)
        for (size_t k = 0; k < 3; ++k) {
            if (gain[t][k] <= 1) continue;
            size_t count[256] = {}, left = m.textures[t].rgba.size() / 50;
            for (u32 c : m.textures[t].rgba) ++count[c >> 24 ? c >> (8 * k) & 255 : 0];
            int top = 255;
            for (; top > 1 && count[top] <= left; --top) left -= count[top];
            gain[t][k] = std::max(1.0f, std::min(gain[t][k], 255.0f / float(top)));
        }
    std::vector<u8> screen(m.textures.size()); // (a course's)
    for (size_t t = 0; t < m.textures.size(); ++t)
        if (const scene::Texture& x = m.textures[t]; lights && is_screen(x)) screen[t] = pow2_in(x.width) == pow2_in(x.height) ? SCREEN_MIPS : SCREEN;
    // Each texture once, its alpha as its strips need it (blended, cut out or none).
    std::vector<int> need(m.textures.size(), -1);
    std::vector<u32> cut(m.textures.size(), 96); // (GT3's threshold, where its soft edges are not blended)
    for (const scene::Mesh& mesh : m.meshes)
        for (const scene::Primitive& p : mesh.primitives) {
            const int mode = mode_of(p, !lights);
            if (!drawn(p) || mode == DCM_REFLECT || p.texture < 0 || size_t(p.texture) >= m.textures.size()) continue;
            const int fmt = format_of(p, strip_flags(p, mode, screen[size_t(p.texture)]));
            int& n = need[size_t(p.texture)];
            n = n < 0 ? fmt : n == fmt ? n : only_shine ? kAdded : std::max(n, fmt);
            if ((fmt == kCutOut || fmt == kNet) && p.alpha_ref >= 0 && !(p.flags & scene::kAlphaFailBlend))
                cut[size_t(p.texture)] = std::min(cut[size_t(p.texture)], u32(p.alpha_ref * 255) + 1);
        }
    std::vector<int> index(m.textures.size(), -1);
    for (size_t t = 0; t < m.textures.size(); ++t)
        if (need[t] >= 0) index[t] = add_texture(out, m.textures[t], need[t], cut[t], gain[t], set / DCM_SETS);

    Out::Set& s = out.sets[set];
    for (const scene::Mesh& mesh : m.meshes) {
        dcm_group g{};
        g.node = u32(mesh.node);
        g.first_strip = u32(s.strips.size()), g.first_vert = u32(s.verts.size());
        const float* T = mesh.transform.data(); // column-major
        const Under under = only_shine ? under_of(m, mesh) : Under{};
        std::vector<float> weight;
        auto put = [&](u32 i, const scene::Primitive& p, int mode) {
            const scene::Vertex& v = mesh.vertices[i];
            const float x = v.pos[0], y = v.pos[1], z = v.pos[2];
            float n[3] = {T[0] * v.normal[0] + T[4] * v.normal[1] + T[8] * v.normal[2],
                          T[1] * v.normal[0] + T[5] * v.normal[1] + T[9] * v.normal[2],
                          T[2] * v.normal[0] + T[6] * v.normal[1] + T[10] * v.normal[2]};
            const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (l > 0) n[0] /= l, n[1] /= l, n[2] /= l;
            const bool twice = (p.flags & scene::kVertexColor2x) != 0;
            u32 argb = argb_of(v.color, twice);
            if (p.texture >= 0 && size_t(p.texture) < gain.size() && mode != DCM_SHADE)
                for (int k = 0; k < 3; ++k) { // (less what the texture has)
                    const float c = float(v.color >> 8 * k & 255) * (twice ? 255 / 128.0f : 1.0f) / gain[size_t(p.texture)][size_t(k)];
                    argb = (argb & ~(0xFFu << (16 - 8 * k))) | u32(std::min(255.0f, c + 0.5f)) << (16 - 8 * k);
                }
            if (mode == DCM_LIT) argb = lights ? lit_argb(p.material, *lights, n, v.color) : argb | 0xFFFFFFu;
            if (mode == DCM_SHEEN || mode == DCM_SHADE) argb |= 0xFFFFFFu;
            if (!weight.empty()) argb = (argb & 0xFFFFFFu) | u32(std::clamp(weight[i], 0.0f, 1.0f) * 255.0f + 0.5f) << 24;
            if (!weight.empty() && mode == DCM_PRELIT) // (added as it is: x its weight here)
                for (int k = 0; k < 24; k += 8) argb = (argb & ~(0xFFu << k)) | u32(float(argb >> k & 255) * weight[i]) << k;
            s.verts.push_back({T[0] * x + T[4] * y + T[8] * z + T[12], T[1] * x + T[5] * y + T[9] * z + T[13],
                               T[2] * x + T[6] * y + T[10] * z + T[14], mode == DCM_REFLECT ? 0 : v.uv[0], mode == DCM_REFLECT ? 0 : v.uv[1], argb});
            s.normals.push_back({s8(std::lround(n[0] * 127)), s8(std::lround(n[1] * 127)), s8(std::lround(n[2] * 127)), 0});
        };
        auto same = [&](u32 a, u32 b) {
            return a == b || std::memcmp(&mesh.vertices[a], &mesh.vertices[b], sizeof(scene::Vertex)) == 0;
        };
        for (const scene::Primitive& p : mesh.primitives) {
            if (!drawn(p)) continue;
            int mode = mode_of(p, !lights);
            u8 flags = strip_flags(p, mode, p.texture >= 0 && size_t(p.texture) < screen.size() ? screen[size_t(p.texture)] : NO_SCREEN);
            if (set % DCM_SETS == DCM_SHADOW || set % DCM_SETS == DCM_CONTACT) mode = DCM_SHADE, flags = DCM_STRIP_BLEND;
            weight.clear();
            if (flags & DCM_STRIP_SUM) weight = pass_weights(m, mesh, p, mode, under);
            const bool baked = lights && mode == DCM_LIT; // (its colours made here: put)
            if (!baked && mode != DCM_PRELIT && mode != DCM_SHADE) s.lit = true;
            const int mat = baked || mode == DCM_PRELIT || mode == DCM_SHADE ? 0 : add_material(out, p);
            const int tex = mode != DCM_REFLECT && mode != DCM_SHADE && p.texture >= 0 && size_t(p.texture) < index.size() ? index[size_t(p.texture)] : -1;
            std::vector<u32> strip;
            auto finish = [&] {
                if (strip.size() < 3) return;
                for (size_t at = 0; at < strip.size();) { // (at most 65535 vertices a strip: split with 2 overlapping)
                    const size_t n = std::min<size_t>(strip.size() - at, 0xFFFF);
                    dcm_strip d{};
                    d.len = u16(n), d.tex = s16(tex), d.flags = u8(flags | (p.flags & scene::kDoubleSided || mode == DCM_SHADE ? 0 : DCM_STRIP_CULL));
                    d.mode = u8(baked ? DCM_PRELIT : mode), d.mat = u16(mat);
                    s.strips.push_back(d);
                    for (size_t k = 0; k < n; ++k) put(strip[at + k], p, mode);
                    if (at + n == strip.size()) break;
                    at += n - 2;
                }
                strip.clear();
            };
            for (u32 k = 0; k + 2 < p.index_count; k += 3) {
                const u32* t = &mesh.indices[p.first_index + k];
                if (!weight.empty() && std::max({weight[t[0]], weight[t[1]], weight[t[2]]}) * 255 < 0.5f) continue; // (adds nothing)
                if (strip.size() >= 3) { // the triangle on the strip's last edge, its winding kept: one vertex more
                    const u32 a = strip[strip.size() - 2], b = strip.back();
                    const bool odd = (strip.size() - 2) & 1; // (a strip's odd triangles are wound the other way)
                    int other = -1;
                    for (int j = 0; j < 3 && other < 0; ++j) {
                        const u32 x = t[(j + 1) % 3], y = t[(j + 2) % 3];
                        if (odd ? same(x, b) && same(y, a) : same(x, a) && same(y, b)) other = j;
                    }
                    if (other >= 0) {
                        strip.push_back(t[other]);
                        continue;
                    }
                    finish();
                }
                strip = {t[0], t[1], t[2]};
            }
            finish();
        }
        g.nstrips = u32(s.strips.size()) - g.first_strip, g.nverts = u32(s.verts.size()) - g.first_vert;
        if (!g.nstrips) continue;
        for (int k = 0; k < 3; ++k) g.lo[k] = 1e30f, g.hi[k] = -1e30f;
        for (u32 i = g.first_vert; i < g.first_vert + g.nverts; ++i) {
            const float p[3] = {s.verts[i].x, s.verts[i].y, s.verts[i].z};
            for (int k = 0; k < 3; ++k) g.lo[k] = std::min(g.lo[k], p[k]), g.hi[k] = std::max(g.hi[k], p[k]);
        }
        s.groups.push_back(g);
    }
}

// The .dcm of `out`, its textures' .dt files converted.
bool write_dcm(Out& out, const std::string& name, const std::string& path, bool car = false) {
    Bytes file;
    auto put = [&](const void* p, size_t n) {
        const u8* b = static_cast<const u8*>(p);
        file.insert(file.end(), b, b + n);
    };
    const dcm_header h{DCM_MAGIC, u32(out.tex.size()), u32(out.probes.size()), u32(out.mats.size()), u32(out.vis.size())};
    put(&h, sizeof h);
    size_t tex_bytes = 0;
    for (size_t t = 0; t < out.tex.size(); ++t) {
        std::ifstream f(out.dt[t], std::ios::binary);
        const Bytes dt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (dt.size() < 32 || std::memcmp(dt.data(), "DcTx", 4) != 0)
            return std::fprintf(stderr, "%s: not a pvrtex .dt\n", out.dt[t].c_str()), false;
        out.tex[t].size = u32(dt.size());
        put(&out.tex[t], sizeof out.tex[t]);
        put(dt.data(), dt.size());
        tex_bytes += dt.size();
    }
    put(out.probes.data(), out.probes.size() * sizeof(dcm_probe));
    put(out.mats.data(), out.mats.size() * sizeof(dcm_material));
    put(out.vis.data(), out.vis.size());
    size_t strips = 0, verts = 0;
    for (int k = 0; k < DCM_SETS * (car ? DCM_LEVELS : 1); ++k) {
        const Out::Set& s = out.sets[k];
        const dcm_set n{u32(s.groups.size()), u32(s.strips.size()), u32(s.verts.size()), s.lit};
        put(&n, sizeof n);
        put(s.groups.data(), s.groups.size() * sizeof(dcm_group));
        put(s.strips.data(), s.strips.size() * sizeof(dcm_strip));
        put(s.verts.data(), s.verts.size() * sizeof(dcm_vert));
        if (s.lit) put(s.normals.data(), s.normals.size() * 4);
        strips += s.strips.size(), verts += s.verts.size();
    }
    std::printf("%s: %zu textures (%zu KB), %zu strips, %zu vertices (%.1f a strip), %zu KB\n", name.c_str(),
                out.tex.size(), tex_bytes >> 10, strips, verts, strips ? double(verts) / double(strips) : 0.0,
                file.size() >> 10);
    return save(path, file);
}

// ---- the reflection maps ----------------------------------------------------------------------------------------------

// The scenery GT3 makes for its cars' reflection map (CourseScene::add_env_items: the slot 23 dome turned to the sun, slot
// 5's nodes in view of the car, both dark) seen from `eye` all round: six square views, then a dcm_probe's map of them.
struct Surround {
    static constexpr int N = 128;
    std::vector<u32> color[6];
    std::vector<float> depth[6];
    render::Vec3 eye;
    explicit Surround(const render::Vec3& e) : eye(e) {
        for (int f = 0; f < 6; ++f) color[f].assign(N * N, 0xFF000000u), depth[f].assign(N * N, 0.0f);
    }
    // face f looks along its axis (0 +x, 1 -x, 2 +y, ...); a direction's place on it: x y in -1..1 and the depth
    static std::array<float, 3> on(int f, const render::Vec3& d) {
        const float c[3] = {d.x, d.y, d.z}, s = f & 1 ? -1.0f : 1.0f;
        const int a = f >> 1;
        return {c[(a + 1) % 3], c[(a + 2) % 3], c[a] * s};
    }
    void triangle(const scene::Model& m, const scene::Primitive& p, const scene::Vertex* const v[3], const render::Vec3 q[3], bool sky) {
        struct P { float x, y, z, u, v, c[4]; };
        for (int f = 0; f < 6; ++f) {
            P in[3], cut[4];
            for (int k = 0; k < 3; ++k) {
                const auto o = on(f, q[k]);
                in[k] = {o[0], o[1], o[2], v[k]->uv[0], v[k]->uv[1], {}};
                for (int j = 0; j < 4; ++j)
                    in[k].c[j] = float(v[k]->color >> (8 * j) & 255) / (j < 3 && (p.flags & scene::kVertexColor2x) ? 128.0f : 255.0f);
            }
            bool out = false; // wholly past one side of the view
            for (int side = 0; side < 4 && !out; ++side) {
                out = true;
                for (const P& k : in) out = out && (side & 1 ? -1 : 1) * (side < 2 ? k.x : k.y) > k.z;
            }
            if (out) continue;
            int n = 0;
            constexpr float near = 0.05f;
            for (int k = 0; k < 3; ++k) {
                const P &a = in[k], &b = in[(k + 1) % 3];
                if (a.z >= near) cut[n++] = a;
                if ((a.z >= near) != (b.z >= near)) {
                    const float t = (near - a.z) / (b.z - a.z);
                    P c;
                    for (size_t j = 0; j < sizeof(P) / 4; ++j) (&c.x)[j] = (&a.x)[j] + ((&b.x)[j] - (&a.x)[j]) * t;
                    cut[n++] = c;
                }
            }
            for (int k = 2; k < n; ++k) fill(f, m, p, cut[0], cut[k - 1], cut[k], sky);
        }
    }
    template <class P> void fill(int f, const scene::Model& m, const scene::Primitive& p, const P& a, const P& b, const P& c, bool sky) {
        const P* v[3] = {&a, &b, &c};
        float x[3], y[3], w[3];
        for (int k = 0; k < 3; ++k) w[k] = 1 / v[k]->z, x[k] = (v[k]->x * w[k] + 1) * N / 2, y[k] = (v[k]->y * w[k] + 1) * N / 2;
        const float area = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
        if (std::fabs(area) < 1e-9f) return;
        const auto lo = [](const float* q) { return int(std::floor(std::clamp(std::min({q[0], q[1], q[2]}), 0.0f, float(N)))); };
        const auto hi = [](const float* q) { return int(std::ceil(std::clamp(std::max({q[0], q[1], q[2]}), 0.0f, float(N)))); };
        const scene::Texture* t = p.texture >= 0 ? &m.textures[size_t(p.texture)] : nullptr;
        for (int j = lo(y); j < hi(y); ++j)
            for (int i = lo(x); i < hi(x); ++i) {
                const float px = i + 0.5f, py = j + 0.5f;
                const float k0 = ((x[1] - px) * (y[2] - py) - (y[1] - py) * (x[2] - px)) / area;
                const float k1 = ((x[2] - px) * (y[0] - py) - (y[2] - py) * (x[0] - px)) / area, k2 = 1 - k0 - k1;
                if (k0 < 0 || k1 < 0 || k2 < 0) continue;
                const float iw = k0 * w[0] + k1 * w[1] + k2 * w[2];
                float& z = depth[f][size_t(j * N + i)];
                if (!sky && iw < z) continue;
                auto at = [&](float P::*q) { return (k0 * a.*q * w[0] + k1 * b.*q * w[1] + k2 * c.*q * w[2]) / iw; };
                float col[4];
                for (int q = 0; q < 4; ++q) col[q] = (k0 * a.c[q] * w[0] + k1 * b.c[q] * w[1] + k2 * c.c[q] * w[2]) / iw;
                if (t && t->width && !t->rgba.empty()) {
                    const float u = at(&P::u), vv = at(&P::v);
                    const u32 tx = std::min(t->width - 1, u32((u - std::floor(u)) * float(t->width)));
                    const u32 ty = std::min(t->height - 1, u32((vv - std::floor(vv)) * float(t->height)));
                    const u32 e = t->rgba[size_t(ty) * t->width + tx];
                    for (int q = 0; q < 4; ++q) col[q] *= float(e >> (8 * q) & 255) / 255.0f;
                }
                if ((p.flags & scene::kAlphaTest) && col[3] < 0.5f) continue;
                const float al = p.flags & scene::kAlphaBlend ? std::min(1.0f, col[3]) : 1.0f;
                u32& d = color[f][size_t(j * N + i)];
                u32 o = 0xFF000000u;
                for (int q = 0; q < 3; ++q)
                    o |= u32(std::clamp(col[q] * al + float(d >> (8 * q) & 255) / 255.0f * (1 - al), 0.0f, 1.0f) * 255.0f + 0.5f) << (8 * q);
                d = o;
                if (!sky && !(p.flags & scene::kNoDepthWrite)) z = iw;
            }
    }
    void draw(const scene::Model& m, const render::Mat4& place, const std::vector<u16>* nodes, bool sky) {
        for (const scene::Mesh& mesh : m.meshes) {
            if (nodes && std::find(nodes->begin(), nodes->end(), mesh.node) == nodes->end()) continue;
            render::Mat4 t;
            std::memcpy(&t, mesh.transform.data(), sizeof(float) * 16);
            t = place * t;
            for (const scene::Primitive& p : mesh.primitives) {
                if (p.env_kind || (p.flags & (scene::kEnvironmentMap | scene::kAlphaOnly | scene::kDepthOnly | scene::kMultiplyDest))) continue;
                for (u32 k = 0; k + 2 < p.index_count; k += 3) {
                    const scene::Vertex* v[3];
                    render::Vec3 q[3];
                    bool near = sky;
                    for (int j = 0; j < 3; ++j) {
                        v[j] = &mesh.vertices[mesh.indices[p.first_index + k + u32(j)]];
                        q[j] = t.transform_point({v[j]->pos[0], v[j]->pos[1], v[j]->pos[2]}) - eye;
                        near = near || render::length(q[j]) < 200; // (RaceScreen::update_env_cube's draw distance)
                    }
                    if (near) triangle(m, p, v, q, sky);
                }
            }
        }
    }
    u32 look(const render::Vec3& d) const {
        const float c[3] = {std::fabs(d.x), std::fabs(d.y), std::fabs(d.z)};
        const int a = c[0] >= c[1] && c[0] >= c[2] ? 0 : c[1] >= c[2] ? 1 : 2, f = a * 2 + ((&d.x)[a] < 0);
        const auto o = on(f, d);
        const auto px = [&](float v) { return std::clamp(int((v / o[2] + 1) * N / 2), 0, N - 1); };
        return color[f][size_t(px(o[1]) * N + px(o[0]))];
    }
    scene::Texture map() const { // (dcm.h's layout, 3 x 3 looks a texel)
        constexpr int W = 64, S = 3;
        scene::Texture t;
        t.width = t.height = W, t.clamp_u = t.clamp_v = true;
        std::vector<u32> px(W * W);
        for (int y = 0; y < W; ++y)
            for (int x = 0; x < W; ++x) {
                int sum[3] = {};
                for (int k = 0; k < S * S; ++k) {
                    float p = ((x + (k % S + 0.5f) / S) / W * 2 - 1) / DCM_ENV_SCALE, q = ((y + (k / S + 0.5f) / S) / W * 2 - 1) / DCM_ENV_SCALE;
                    const float r2 = p * p + q * q, y1 = 2 / (1 + r2);
                    const u32 c = look({p * y1, y1 - 1, q * y1});
                    for (int j = 0; j < 3; ++j) sum[j] += int(c >> (8 * j) & 255);
                }
                px[size_t(y * W + x)] = 0xFF000000u | u32(sum[0] / 9) | u32(sum[1] / 9) << 8 | u32(sum[2] / 9) << 16;
            }
        t.rgba = std::move(px);
        return t;
    }
};

// A course's reflection maps, evenly along the line its cars drive: one every 60 m, 64 at most.
void add_probes(Out& out, ByteSpan data, const std::string& name) {
    const Course c = load_course(data);
    const CourseFile& file = c.file;
    CourseModelOptions o;
    o.scenery = o.backdrop = o.course_line = false;
    o.scenery2 = true;
    const scene::Model near = build_course_model(data, o, name + "/env");
    o.scenery2 = false, o.sky_object = true;
    const scene::Model dome = build_course_model(data, o, name + "/env_sky");
    if (near.meshes.empty() && dome.meshes.empty()) return;
    const AiLine* line = nullptr;
    for (const AiLine& l : c.ai.lines)
        if (l.points.size() > 1 && (!line || l.points.size() > line->points.size())) line = &l;
    std::vector<Vec3> at = line ? line->sample(c.road, 4.0f) : std::vector<Vec3>{};
    if (at.empty() && !c.road.grid.empty()) at.push_back(c.road.grid[0].pos);
    const size_t count = std::clamp<size_t>(at.size() * 4 / 60, 1, 64);
    const race::SunParams e = race::SunParams::from_env0(file.section(data, kSlotEnv));
    const Visibility vis = Visibility::parse(file.section(data, kSlotScenery2Vis));
    constexpr float kDeg = 3.14159265f / 180.0f;
    const render::Mat4 turn = render::rotate_x(e.sky_pitch * kDeg) * render::rotate_y(e.sky_yaw * kDeg);
    for (size_t i = 0; i < count && !at.empty(); ++i) {
        const Vec3& p = at[i * at.size() / count];
        Surround s({p.x, p.y + 0.8f, p.z});
        s.draw(dome, render::translate(s.eye) * turn, nullptr, true);
        s.draw(near, {}, vis.visible(s.eye.x, s.eye.y, s.eye.z), false);
        out.probes.push_back({{p.x, p.y, p.z}, add_texture(out, s.map(), kOpaque)});
    }
}

int cmd_dc_course(Disc& disc, const Args& a) {
    Vfs vfs(&disc.volume());
    const std::string path = course_file_path(vfs, a[0]);
    const std::optional<Bytes> data = path.empty() ? std::nullopt : vfs.read(path);
    if (!data) return std::fprintf(stderr, "no course %s\n", a[0].c_str()), 1;
    Out out;
    out.tex_dir = (std::filesystem::path(a[1]).parent_path().parent_path() / "tex").string();
    std::filesystem::create_directories(out.tex_dir);
    render::ItemLights lights; // the course's own
    race::SunParams::from_env0(CourseFile::parse(*data).section(*data, kSlotEnv)).course_lights(lights);
    CourseModelOptions o; // the race's scenery (race_scene.cpp CourseScene)
    o.backdrop = o.sky = o.course_line = false;
    o.reflections = true;
    add_set(out, DCM_WORLD, build_course_model(*data, o, a[0]), &lights, DCM_SHINE);
    o.reflections = false;
    scene::Model line = course_line_model(*data, a[0] + "/line"); // a licence's, over the whole scenery and always in view
    for (scene::Mesh& m : line.meshes) {
        m.node = 0xFFFF;
        for (scene::Primitive& p : m.primitives) p.flags |= scene::kAlphaBlend;
    }
    add_set(out, DCM_WORLD, line, &lights);
    o.scenery = false, o.backdrop = true;
    solid_strips(out, out.sets[DCM_WORLD]);
    add_set(out, DCM_FAR, build_course_model(*data, o, a[0] + "/backdrop"), &lights);
    o.backdrop = false, o.sky = true;
    add_set(out, DCM_SKY, build_course_model(*data, o, a[0] + "/sky"), &lights);
    add_probes(out, *data, a[0]);
    const CourseFile file = CourseFile::parse(*data);
    if (const int slot = scenery_list_slot(file, SceneryView::Main)) {
        const ByteSpan v = file.section(*data, slot);
        if (!Visibility::parse(v).empty()) out.vis.assign(v.begin(), v.end()), out.vis.resize((v.size() + 3) & ~size_t(3));
    }

    if (!run_pvrtex(out)) std::fprintf(stderr, "pvrtex failed (PVRTEX=%s)\n", std::getenv("PVRTEX") ? std::getenv("PVRTEX") : "");
    return write_dcm(out, a[0], a[1]) ? 0 : 1;
}

// The primitives of `m` that `other` has too (`shared`), or those it has not.
scene::Model shared_with(const scene::Model& m, const scene::Model& other, bool shared) {
    const auto key = [](const scene::Mesh& mesh, const scene::Primitive& p) {
        std::string k(reinterpret_cast<const char*>(&p.flags), sizeof p.flags);
        k.append(reinterpret_cast<const char*>(&p.material), sizeof p.material);
        for (u32 i = 0; i < p.index_count; ++i) {
            const scene::Vertex& v = mesh.vertices[mesh.indices[p.first_index + i]];
            k.append(reinterpret_cast<const char*>(v.pos), sizeof v.pos).append(reinterpret_cast<const char*>(v.uv), sizeof v.uv);
            k.append(reinterpret_cast<const char*>(&v.color), sizeof v.color);
        }
        return k;
    };
    std::set<std::string> there;
    for (const scene::Mesh& mesh : other.meshes)
        for (const scene::Primitive& p : mesh.primitives) there.insert(key(mesh, p));
    scene::Model out = m;
    for (scene::Mesh& mesh : out.meshes)
        std::erase_if(mesh.primitives, [&](const scene::Primitive& p) { return there.count(key(mesh, p)) != size_t(shared); });
    std::erase_if(out.meshes, [](const scene::Mesh& mesh) { return mesh.primitives.empty(); });
    return out;
}

int cmd_dc_cars(Disc& disc, const Args& a) {
    Vfs vfs(&disc.volume());
    data::CarDatabase db;
    if (!db.load(vfs)) return std::fprintf(stderr, "no car database\n"), 1;
    std::vector<std::string> models(a.begin() + 1, a.end());
    if (models.empty())
        for (const std::string& e : disc.volume().list_dir("cars/day/"))
            if (!e.empty() && e.back() != '/') models.push_back(e);
    const std::filesystem::path dir(a[0]);
    std::optional<BrakeParts> brakes;
    if (const std::optional<Bytes> b = vfs.read("race/brake.bin")) brakes = BrakeParts::parse(*b);
    std::vector<std::pair<std::string, Out>> cars;
    std::vector<std::pair<std::string, std::string>> todo;
    for (const std::string& model : models) {
        const std::optional<Bytes> file = vfs.read("cars/day/" + model);
        if (!file || !CarFile::is_car(*file)) {
            std::fprintf(stderr, "%s: no car file\n", model.c_str());
            continue;
        }
        Out out;
        out.tex_dir = (dir.parent_path() / "tex").string();
        std::filesystem::create_directories(out.tex_dir);
        CarModelOptions o; // the race's (race_scene.cpp CarVisual)
        o.wheels = true;
        o.effects = true; // (its shadows)
        const WheelSpec ws = wheel_spec_from_database(db, model).value_or(WheelSpec{});
        o.wheel_spec = ws;
        try {
            for (int level = 0; level < DCM_LEVELS; ++level) { // GT3's LODs
                const int at = level * DCM_SETS;
                o.lod = level;
                scene::Model lit; // the body on its brakes
                o.brake_body = &lit;
                const auto is_body = [](const std::string& n) { return n.rfind("wheel_", 0) != 0 && n.rfind("node", 0) != 0; };
                scene::Model car = load_car_model(*file, o, model);
                if (level && std::none_of(car.meshes.begin(), car.meshes.end(), [&](const scene::Mesh& m) { return is_body(m.name); })) {
                    o.lod = level - 1, lit = {}; // (three cars' far model has no body: the middle one stays)
                    car = load_car_model(*file, o, model);
                }
                auto part = [&](auto is) { return scene::extract(car, [&](const scene::Mesh& m) { return is(m.name); }); };
                const scene::Model body = part(is_body), braking = scene::extract(lit, [&](const scene::Mesh& m) { return is_body(m.name); });
                if (braking.meshes.empty()) {
                    add_set(out, at + DCM_WORLD, body);
                } else {
                    add_set(out, at + DCM_WORLD, shared_with(body, braking, true));
                    add_set(out, at + DCM_LAMPS_OFF, shared_with(body, braking, false));
                    add_set(out, at + DCM_LAMPS_ON, shared_with(braking, body, false));
                }
                add_set(out, at + DCM_SHADOW, part([](const std::string& n) { return n == "node1"; }));
                add_set(out, at + DCM_CONTACT, part([](const std::string& n) { return n == "node6"; }));
                const CarFile f = CarFile::parse(*file);
                const std::array<BrakeRecord, 2> brake = parse_brake_records(f.info);
                float shine = 8; // (GTTR +0x18)
                if (f.tire.size() >= 0x1C) std::memcpy(&shine, f.tire.data() + 0x18, 4);
                for (int i = 0; i < 4; ++i) { // each about its hub, as CarVisual has them
                    static const char* const names[4] = {"wheel_fl", "wheel_fr", "wheel_rl", "wheel_rr"};
                    const int axle = i >> 1;
                    const std::string n = names[i];
                    const float c[3] = {(i & 1 ? 0.5f : -0.5f) * ws.track[axle], ws.radius[axle], (axle ? 0.5f : -0.5f) * ws.wheelbase};
                    auto hub = [&](scene::Model m) {
                        for (scene::Mesh& mesh : m.meshes)
                            for (scene::Vertex& v : mesh.vertices)
                                for (int k = 0; k < 3; ++k) v.pos[k] -= c[k];
                        return m;
                    };
                    add_set(out, at + DCM_WHEEL + i, hub(part([&](const std::string& s) { return s == n || s == n + "_tyre"; })));
                    add_set(out, at + DCM_BAND + i, hub(part([&](const std::string& s) { return s == n + "_band"; })));
                    if (brakes && !level) add_set(out, DCM_BRAKE + i, build_brake_parts(*brakes, brake[size_t(axle)], (i & 1) != 0, shine));
                }
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "%s: %s\n", model.c_str(), e.what());
            continue;
        }
        todo.insert(todo.end(), out.todo.begin(), out.todo.end());
        out.todo.clear(), out.texels.clear();
        cars.emplace_back(model, std::move(out));
    }
    Out all; // (pvrtex once for every car's new textures)
    all.tex_dir = (dir.parent_path() / "tex").string();
    all.todo = std::move(todo);
    if (!run_pvrtex(all)) std::fprintf(stderr, "pvrtex failed\n");
    int failed = 0;
    for (auto& [model, out] : cars) failed += !write_dcm(out, model, (dir / (model + ".dcm")).string(), true);
    std::printf("%zu cars converted, %d failed\n", cars.size() - size_t(failed), failed);
    return failed ? 1 : 0;
}

int cmd_dc_program(Disc& disc, const Args& a) {
    const std::optional<Bytes> core = disc.volume().read_program();
    if (!core) return std::fprintf(stderr, "no CORE.GT3\n"), 1;
    const Bytes out = sim::exact::ProgramData::load(CoreImage::decode(*core)).save();
    std::printf("%s: %zu bytes\n", a[0].c_str(), out.size());
    return save(a[0], out) ? 0 : 1;
}

// Menu images: small ones as ARGB4444, the rest VQ through pvrtex (padded to a power of two, not resampled: the
// Dreamcast draws the top left part), each .dt shared by every image of the same texels.
int cmd_dc_images(Disc& disc, const Args& a) {
    Vfs vfs(&disc.volume());
    Out tex;
    tex.tex_dir = a[0] + "/tex";
    std::filesystem::create_directories(tex.tex_dir);
    struct Planned {
        dc_images::Image image; // (data: ARGB4444, or empty with `dt` set)
        std::string dt;
    };
    std::vector<std::pair<std::string, std::vector<Planned>>> files;
    size_t images = 0, failed = 0;
    for (const Volume::Entry& e : disc.volume().entries()) {
        if (e.path.size() < 4 || e.path.compare(e.path.size() - 4, 4, ".pmb") != 0) continue;
        const std::optional<Bytes> data = vfs.read(e.path);
        if (!data) continue;
        std::vector<Planned> plan;
        try {
            const menu::MenuScene scene = menu::MenuScene::load(*data, e.path);
            for (const menu::MenuImage& im : scene.images()) {
                Planned p;
                p.image.width = im.width, p.image.height = im.height;
                ++images;
                if (im.rgba.empty()) {
                    ++failed, plan.push_back(std::move(p));
                    continue;
                }
                auto pow2_up = [](u32 n) { // 8..1024 (the PVR's largest)
                    u32 p = 8;
                    while (p < n && p < 1024) p *= 2;
                    return p;
                };
                const u32 tw = pow2_up(im.width), th = pow2_up(im.height);
                if (tw < im.width || th < im.height || size_t(tw) * th <= 64 * 64) { // (small: the codebook outweighs it)
                    const std::vector<u16> px = dc_images::to_argb4444(im.rgba);
                    p.image.kind = dc_images::kArgb4444;
                    auto d = std::make_shared<Bytes>(px.size() * 2);
                    std::memcpy(d->data(), px.data(), d->size());
                    p.image.data = std::move(d);
                } else {
                    std::vector<u32> px(size_t(tw) * th, 0);
                    for (u32 y = 0; y < im.height; ++y)
                        std::memcpy(&px[size_t(y) * tw], &im.rgba[size_t(y) * im.width], im.width * 4);
                    u64 hash = 1469598103934665603ull; // FNV-1a over the texels
                    for (u32 c : px)
                        for (int k = 0; k < 4; ++k) hash = (hash ^ (c >> (8 * k) & 0xFF)) * 1099511628211ull;
                    char name[64];
                    std::snprintf(name, sizeof name, "%016llx_%ux%u", (unsigned long long)hash, unsigned(tw), unsigned(th));
                    p.image.kind = dc_images::kDt;
                    p.dt = tex.tex_dir + "/" + name + ".dt";
                    const std::string png = tex.tex_dir + "/" + name + ".png";
                    if (!std::filesystem::exists(p.dt) && !std::filesystem::exists(png) && save(png, encode_png(tw, th, px)))
                        tex.todo.emplace_back(png, "AUTO -c");
                }
                plan.push_back(std::move(p));
            }
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "%s: %s\n", e.path.c_str(), ex.what());
            continue;
        }
        files.emplace_back(e.path, std::move(plan));
    }
    if (!run_pvrtex(tex)) std::fprintf(stderr, "pvrtex failed\n");
    size_t kb = 0;
    for (auto& [path, plan] : files) {
        std::vector<dc_images::Image> out;
        std::map<std::string, std::shared_ptr<const Bytes>> dts; // (one per .dt: write stores it once)
        for (Planned& p : plan) {
            if (!p.dt.empty()) {
                std::shared_ptr<const Bytes>& d = dts[p.dt];
                if (!d) {
                    std::ifstream f(p.dt, std::ios::binary);
                    d = std::make_shared<const Bytes>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
                }
                if (d->empty()) std::fprintf(stderr, "%s: no %s\n", path.c_str(), p.dt.c_str());
                else p.image.data = d;
            }
            out.push_back(std::move(p.image));
        }
        const std::filesystem::path file = dc_images::path_for(a[0] + "/", path);
        std::filesystem::create_directories(file.parent_path());
        const Bytes bytes = dc_images::write(out);
        if (!save(file.string(), bytes)) return 1;
        kb += bytes.size() >> 10;
    }
    std::printf("%zu files, %zu images (%zu failed), %zu KB\n", files.size(), images, failed, kb);
    return 0;
}

// Every course less what only draws it (the Dreamcast draws from its .dcm): <outdir>/<label>.crs.
int cmd_dc_crs(Disc& disc, const Args& a) {
    Vfs vfs(&disc.volume());
    std::filesystem::create_directories(a[0]);
    size_t n = 0, kb_in = 0, kb_out = 0;
    for (const std::string& name : disc.volume().list_dir("courses/US/")) {
        if (name.empty() || name.back() == '/') continue;
        const std::optional<Bytes> file = vfs.read("courses/US/" + name);
        if (!file || !course::CourseFile::looks_like_course(*file)) continue;
        std::array<Bytes, course::kSlotCount> s = course::sections_of(*file);
        for (int slot : {int(course::kSlotScenery), 5, int(course::kSlotSky)}) s[size_t(slot)].clear();
        const Bytes out = course::write_course_file(s);
        if (!save(a[0] + "/" + name + ".crs", out)) return 1;
        ++n, kb_in += file->size() >> 10, kb_out += out.size() >> 10;
    }
    std::printf("%zu courses, %zu KB -> %zu KB\n", n, kb_in, kb_out);
    return 0;
}

} // namespace

GT3TOOL_COMMAND(dc_crs, "dc-crs", "<outdir>", "courses less their drawn sections, for the Dreamcast's race", 1, cmd_dc_crs);
GT3TOOL_COMMAND(dc_images, "dc-images", "<outdir>", "menu images decoded for the Dreamcast (formats/dc/dc_images.h)", 1,
                cmd_dc_images);
GT3TOOL_COMMAND(dc_program, "dc-program", "<out.bin>", "CORE.GT3's tables as found, for the Dreamcast (ProgramData::save)", 1,
                cmd_dc_program);
GT3TOOL_COMMAND(dc_cars, "dc-cars", "<outdir> [model...]", "cars converted for the Dreamcast (platform/dc/dcm.h)", 1, cmd_dc_cars);
GT3TOOL_COMMAND(dc_course, "dc-course", "<label> <out.dcm>", "a course converted for the Dreamcast (platform/dc/dcm.h)", 2,
                cmd_dc_course);

} // namespace gt3r::tool
