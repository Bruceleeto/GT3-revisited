// The Dreamcast's assets (make assets):
//
//   dc-cars <outdir> [model...]   cars (cars/day/<model>, every one when none is named) the same way, to <outdir>/<model>.dcm:
//                                 LOD 0 with its wheels, lit by a fixed light for now
//   dc-course <label> <out.dcm>   a course as the Dreamcast draws it (src/platform/dc/dcm.h): its scenery, backdrop and
//                                 sky as strips in cull groups, its textures through KOS's pvrtex (VQ, mipmaps when
//                                 square) at 8..256 px, cached by content in tex/ beside the out folder (pc/dc/tex)
//
// The scenery is what the PC race draws (race/race_scene.cpp) less its passes the Dreamcast does not have yet: the road
// sheen, the shadow masks and the reflection passes.

#include "tool.h"

#include "formats/course/course_file.h"
#include "formats/course/course_model.h"
#include "formats/model/car_model.h"
#include "formats/model/wheel_spec.h"
#include "game/data/car_database.h"
#include "formats/png_writer.h"
#include "formats/dc/dc_images.h"
#include "menu/menu_scene.h"
#include "platform/dc/dcm.h"
#include "disc/core_image.h"
#include "sim/exact/program_data.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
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
    std::vector<std::pair<std::string, bool>> todo; // pngs to convert (mipmaps or not)
    struct Set {
        std::vector<dcm_group> groups;
        std::vector<dcm_strip> strips;
        std::vector<dcm_vert> verts;
    } sets[DCM_SETS];
};

// A model texture as the Dreamcast's: resampled to a power of two (nearest texel), its alpha as its strips use it
// (`format`: opaque, cut out at half, blended), to pvrtex unless a .dt of the same texels is there.
enum { kOpaque, kCutOut, kBlended };
void add_texture(Out& out, const scene::Texture& t, int format) {
    dcm_texture d{};
    d.w = u16(pow2_in(t.width)), d.h = u16(pow2_in(t.height));
    d.clamp = u8((t.clamp_u ? 1 : 0) | (t.clamp_v ? 2 : 0));
    std::vector<u32> px(size_t(d.w) * d.h);
    double sum[4] = {};
    for (u32 y = 0; y < d.h; ++y)
        for (u32 x = 0; x < d.w; ++x) {
            const u32 sx = std::min(t.width - 1, u32((x + 0.5) * t.width / d.w));
            const u32 sy = std::min(t.height - 1, u32((y + 0.5) * t.height / d.h));
            u32 c = t.rgba.empty() || !t.width ? 0xFFFFFFFFu : t.rgba[size_t(sy) * t.width + sx];
            const u32 a = c >> 24;
            if (format == kOpaque) c |= 0xFF000000u;
            else if (format == kCutOut) c = (c & 0xFFFFFFu) | (a >= 128 ? 0xFF000000u : 0);
            px[size_t(y) * d.w + x] = c;
            sum[0] += c & 0xFF, sum[1] += c >> 8 & 0xFF, sum[2] += c >> 16 & 0xFF, sum[3] += c >> 24;
        }
    const double n = double(d.w) * d.h;
    d.tint = u32(sum[3] / n) << 24 | u32(sum[0] / n) << 16 | u32(sum[1] / n) << 8 | u32(sum[2] / n);
    const bool mips = d.w == d.h; // (the PVR's mipmaps are square)
    u64 hash = 1469598103934665603ull; // FNV-1a over the options and the texels
    for (const char* c = mips ? "AUTO -c -m" : "AUTO -c"; *c; ++c) hash = (hash ^ u8(*c)) * 1099511628211ull;
    for (u32 c : px)
        for (int k = 0; k < 4; ++k) hash = (hash ^ (c >> (8 * k) & 0xFF)) * 1099511628211ull;
    char name[64];
    std::snprintf(name, sizeof name, "%016llx_%ux%u", (unsigned long long)hash, unsigned(d.w), unsigned(d.h));
    const std::string dt = out.tex_dir + "/" + name + ".dt";
    if (!std::filesystem::exists(dt)) {
        const std::string png = out.tex_dir + "/" + name + ".png";
        if (save(png, encode_png(d.w, d.h, px))) out.todo.emplace_back(png, mips);
    }
    out.tex.push_back(d);
    out.dt.push_back(dt);
}

// The textures not converted yet, through pvrtex eight at a time; each .dt written whole (renamed when done).
bool run_pvrtex(Out& out) {
    if (out.todo.empty()) return true;
    const char* tool = std::getenv("PVRTEX");
    const std::string pvrtex = tool && *tool ? tool : "/opt/toolchains/dc/kos/utils/pvrtex/pvrtex";
    const std::string list = out.tex_dir + "/todo.txt";
    {
        std::ofstream f(list);
        for (const auto& [png, mips] : out.todo) f << png << (mips ? " -m\n" : " -\n");
    }
    const std::string cmd = "xargs -P8 -n2 sh -c 'p=${0%.png}; \"" + pvrtex +
                            "\" -i \"$0\" -o \"$p.$$.dt\" -f AUTO -c $([ \"$1\" = -m ] && echo -m) >/dev/null 2>&1 && "
                            "mv -f \"$p.$$.dt\" \"$p.dt\"; rm -f \"$0\"' < \"" + list + "\"";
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

bool drawn(const scene::Primitive& p) {
    using namespace scene;
    if (p.index_count < 3) return false;
    // (not yet: reflections, the frame-alpha passes, destination multiplies)
    if (p.flags & (kEnvironmentMap | kAlphaOnly | kDepthOnly | kMultiplyDest | kDestAlphaAdd | kDestAlphaTest)) return false;
    return p.env_kind == 0;
}

u8 strip_flags(const scene::Primitive& p) {
    using namespace scene;
    if (p.flags & kAdditive) return DCM_STRIP_BLEND | DCM_STRIP_ADDITIVE;
    if (p.flags & kAlphaTest) return DCM_STRIP_ALPHA_TEST; // (foliage's alpha-fail blend: the cut-out alone)
    if (p.flags & kAlphaBlend) return DCM_STRIP_BLEND;
    return 0;
}

// A lit primitive's vertex colour (cars: their materials) under a fixed light from above and ahead, for now: emission +
// ambient + diffuse x (N.L), times its scale, clamped to 1.0.
u32 lit_argb(const scene::Material& mt, const float n[3], u32 rgba) {
    static const float L[3] = {0.27f, 0.89f, -0.36f}; // (normalised)
    const float d = std::max(0.0f, n[0] * L[0] + n[1] * L[1] + n[2] * L[2]);
    u32 out = rgba & 0xFF000000u;
    for (int k = 0; k < 3; ++k) {
        const float c = (mt.emission[k] + 0.55f * mt.ambient[k] + mt.diffuse[k] * (0.35f + 0.65f * d)) * mt.scale;
        out |= u32(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f) << (16 - 8 * k);
    }
    return out;
}

// One set: every mesh a group, every primitive's triangles joined into strips where they share an edge.
void add_set(Out& out, int set, const scene::Model& m) {
    // Each texture once, its alpha as its strips need it (blended, cut out or none).
    std::vector<int> need(m.textures.size(), -1);
    for (const scene::Mesh& mesh : m.meshes)
        for (const scene::Primitive& p : mesh.primitives) {
            if (!drawn(p) || p.texture < 0 || size_t(p.texture) >= m.textures.size()) continue;
            const u8 f = strip_flags(p);
            const int fmt = f & DCM_STRIP_BLEND ? kBlended : f & DCM_STRIP_ALPHA_TEST ? kCutOut : kOpaque;
            int& n = need[size_t(p.texture)];
            n = n < 0 ? fmt : n == fmt ? n : kBlended;
        }
    std::vector<int> index(m.textures.size(), -1);
    for (size_t t = 0; t < m.textures.size(); ++t)
        if (need[t] >= 0) index[t] = int(out.tex.size()), add_texture(out, m.textures[t], need[t]);

    Out::Set& s = out.sets[set];
    for (const scene::Mesh& mesh : m.meshes) {
        dcm_group g{};
        g.first_strip = u32(s.strips.size()), g.first_vert = u32(s.verts.size());
        const float* T = mesh.transform.data(); // column-major
        auto vert = [&](u32 i, const scene::Primitive& p) {
            const scene::Vertex& v = mesh.vertices[i];
            const float x = v.pos[0], y = v.pos[1], z = v.pos[2];
            u32 argb = argb_of(v.color, (p.flags & scene::kVertexColor2x) != 0);
            if (p.material.valid && !(p.flags & scene::kUnlit)) {
                float n[3] = {T[0] * v.normal[0] + T[4] * v.normal[1] + T[8] * v.normal[2],
                              T[1] * v.normal[0] + T[5] * v.normal[1] + T[9] * v.normal[2],
                              T[2] * v.normal[0] + T[6] * v.normal[1] + T[10] * v.normal[2]};
                const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (l > 0) n[0] /= l, n[1] /= l, n[2] /= l;
                argb = lit_argb(p.material, n, v.color);
            }
            return dcm_vert{T[0] * x + T[4] * y + T[8] * z + T[12], T[1] * x + T[5] * y + T[9] * z + T[13],
                            T[2] * x + T[6] * y + T[10] * z + T[14], v.uv[0], v.uv[1], argb};
        };
        auto same = [&](u32 a, u32 b) {
            return a == b || std::memcmp(&mesh.vertices[a], &mesh.vertices[b], sizeof(scene::Vertex)) == 0;
        };
        for (const scene::Primitive& p : mesh.primitives) {
            if (!drawn(p)) continue;
            const int tex = p.texture >= 0 && size_t(p.texture) < index.size() ? index[size_t(p.texture)] : -1;
            std::vector<u32> strip;
            auto finish = [&] {
                if (strip.size() < 3) return;
                for (size_t at = 0; at < strip.size();) { // (at most 65535 vertices a strip: split with 2 overlapping)
                    const size_t n = std::min<size_t>(strip.size() - at, 0xFFFF);
                    dcm_strip d{};
                    d.len = u16(n), d.tex = s16(tex), d.flags = u8(strip_flags(p) | (p.flags & scene::kDoubleSided ? 0 : DCM_STRIP_CULL));
                    s.strips.push_back(d);
                    for (size_t k = 0; k < n; ++k) s.verts.push_back(vert(strip[at + k], p));
                    if (at + n == strip.size()) break;
                    at += n - 2;
                }
                strip.clear();
            };
            for (u32 k = 0; k + 2 < p.index_count; k += 3) {
                const u32* t = &mesh.indices[p.first_index + k];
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
bool write_dcm(Out& out, const std::string& name, const std::string& path) {
    Bytes file;
    auto put = [&](const void* p, size_t n) {
        const u8* b = static_cast<const u8*>(p);
        file.insert(file.end(), b, b + n);
    };
    const dcm_header h{DCM_MAGIC, u32(out.tex.size())};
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
    size_t strips = 0, verts = 0;
    for (const Out::Set& s : out.sets) {
        const dcm_set n{u32(s.groups.size()), u32(s.strips.size()), u32(s.verts.size())};
        put(&n, sizeof n);
        put(s.groups.data(), s.groups.size() * sizeof(dcm_group));
        put(s.strips.data(), s.strips.size() * sizeof(dcm_strip));
        put(s.verts.data(), s.verts.size() * sizeof(dcm_vert));
        strips += s.strips.size(), verts += s.verts.size();
    }
    std::printf("%s: %zu textures (%zu KB), %zu strips, %zu vertices (%.1f a strip), %zu KB\n", name.c_str(),
                out.tex.size(), tex_bytes >> 10, strips, verts, strips ? double(verts) / double(strips) : 0.0,
                file.size() >> 10);
    return save(path, file);
}

int cmd_dc_course(Disc& disc, const Args& a) {
    Vfs vfs(&disc.volume());
    const std::string path = course_file_path(vfs, a[0]);
    const std::optional<Bytes> data = path.empty() ? std::nullopt : vfs.read(path);
    if (!data) return std::fprintf(stderr, "no course %s\n", a[0].c_str()), 1;
    Out out;
    out.tex_dir = (std::filesystem::path(a[1]).parent_path().parent_path() / "tex").string();
    std::filesystem::create_directories(out.tex_dir);
    CourseModelOptions o; // the race's scenery (race_scene.cpp CourseScene)
    o.backdrop = o.sky = o.course_line = false;
    add_set(out, DCM_WORLD, build_course_model(*data, o, a[0]));
    o.scenery = false, o.backdrop = true;
    add_set(out, DCM_FAR, build_course_model(*data, o, a[0] + "/backdrop"));
    o.backdrop = false, o.sky = true;
    add_set(out, DCM_SKY, build_course_model(*data, o, a[0] + "/sky"));

    if (!run_pvrtex(out)) std::fprintf(stderr, "pvrtex failed (PVRTEX=%s)\n", std::getenv("PVRTEX") ? std::getenv("PVRTEX") : "");
    return write_dcm(out, a[0], a[1]) ? 0 : 1;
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
    std::vector<std::pair<std::string, Out>> cars;
    std::vector<std::pair<std::string, bool>> todo;
    for (const std::string& model : models) {
        const std::optional<Bytes> file = vfs.read("cars/day/" + model);
        if (!file || !CarFile::is_car(*file)) {
            std::fprintf(stderr, "%s: no car file\n", model.c_str());
            continue;
        }
        Out out;
        out.tex_dir = (dir.parent_path() / "tex").string();
        std::filesystem::create_directories(out.tex_dir);
        CarModelOptions o; // the race's LOD 0 (race_scene.cpp CarVisual), less its shadows and reflections
        o.lod = 0;
        o.wheels = true;
        o.reflection = false;
        o.wheel_spec = wheel_spec_from_database(db, model);
        try {
            add_set(out, DCM_WORLD, load_car_model(*file, o, model));
        } catch (const std::exception& e) {
            std::fprintf(stderr, "%s: %s\n", model.c_str(), e.what());
            continue;
        }
        todo.insert(todo.end(), out.todo.begin(), out.todo.end());
        out.todo.clear();
        cars.emplace_back(model, std::move(out));
    }
    Out all; // (pvrtex once for every car's new textures)
    all.tex_dir = (dir.parent_path() / "tex").string();
    all.todo = std::move(todo);
    if (!run_pvrtex(all)) std::fprintf(stderr, "pvrtex failed\n");
    int failed = 0;
    for (auto& [model, out] : cars) failed += !write_dcm(out, model, (dir / (model + ".dcm")).string());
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
                        tex.todo.emplace_back(png, false);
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
