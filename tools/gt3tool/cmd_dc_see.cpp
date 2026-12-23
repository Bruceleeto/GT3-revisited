// dc-see <label> <course.dcm> [--test]: a converted course (dc-course) made cheaper to draw, in place.
//
// Its scenery's groups are cut into pieces of kSize metres, and the PC's graphics card draws them from all over the road to
// find which show from where (dcm_see, after Moon Engine's gt4_hide): what is behind a hill or faces away is not sent. Only
// solid strips hide anything (no fences, no trees), and what lies on a surface is pulled nearer.
// --test looks from places of its own and counts the pixels that would be missing.

#include "tool.h"

#include "formats/course/ai_lines.h"
#include "formats/course/course_file.h"
#include "formats/course/course_model.h"
#include "formats/course/visibility.h"
#include "platform/dc/dcm.h"
#include "vfs/vfs.h"

#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/glcorearb.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace gt3r::tool {

namespace {

using namespace gt3r::course;

constexpr float kSize = 40, kStep = 15; // metres
constexpr u32 kFew = 32, kMostSteps = 256;
constexpr int kView = 1024;

// The few GL calls, by name: the tool itself links no GL.
#define GL_CALLS(X) \
    X(PFNGLCREATESHADERPROC, CreateShader) X(PFNGLSHADERSOURCEPROC, ShaderSource) X(PFNGLCOMPILESHADERPROC, CompileShader) \
    X(PFNGLCREATEPROGRAMPROC, CreateProgram) X(PFNGLATTACHSHADERPROC, AttachShader) X(PFNGLLINKPROGRAMPROC, LinkProgram) \
    X(PFNGLGETPROGRAMIVPROC, GetProgramiv) X(PFNGLUSEPROGRAMPROC, UseProgram) X(PFNGLGETUNIFORMLOCATIONPROC, GetUniformLocation) \
    X(PFNGLUNIFORMMATRIX4FVPROC, UniformMatrix4fv) X(PFNGLUNIFORM1IPROC, Uniform1i) X(PFNGLGENFRAMEBUFFERSPROC, GenFramebuffers) \
    X(PFNGLBINDFRAMEBUFFERPROC, BindFramebuffer) X(PFNGLGENRENDERBUFFERSPROC, GenRenderbuffers) \
    X(PFNGLBINDRENDERBUFFERPROC, BindRenderbuffer) X(PFNGLRENDERBUFFERSTORAGEPROC, RenderbufferStorage) \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, FramebufferRenderbuffer) X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, CheckFramebufferStatus) \
    X(PFNGLDRAWBUFFERPROC, DrawBuffer) X(PFNGLREADBUFFERPROC, ReadBuffer) X(PFNGLVIEWPORTPROC, Viewport) X(PFNGLENABLEPROC, Enable) \
    X(PFNGLDISABLEPROC, Disable) X(PFNGLDEPTHFUNCPROC, DepthFunc) X(PFNGLDEPTHMASKPROC, DepthMask) X(PFNGLCLEARPROC, Clear) \
    X(PFNGLPOLYGONOFFSETPROC, PolygonOffset) X(PFNGLGENVERTEXARRAYSPROC, GenVertexArrays) X(PFNGLBINDVERTEXARRAYPROC, BindVertexArray) \
    X(PFNGLGENBUFFERSPROC, GenBuffers) X(PFNGLBINDBUFFERPROC, BindBuffer) X(PFNGLBUFFERDATAPROC, BufferData) \
    X(PFNGLBINDBUFFERBASEPROC, BindBufferBase) X(PFNGLVERTEXATTRIBPOINTERPROC, VertexAttribPointer) \
    X(PFNGLVERTEXATTRIBIPOINTERPROC, VertexAttribIPointer) X(PFNGLENABLEVERTEXATTRIBARRAYPROC, EnableVertexAttribArray) \
    X(PFNGLMULTIDRAWELEMENTSPROC, MultiDrawElements) X(PFNGLMEMORYBARRIERPROC, MemoryBarrier) \
    X(PFNGLGETBUFFERSUBDATAPROC, GetBufferSubData) X(PFNGLCLEARBUFFERDATAPROC, ClearBufferData) X(PFNGLGETERRORPROC, GetError)
struct {
#define X(type, name) type name;
    GL_CALLS(X)
#undef X
    GLint m, count;
} gl;

bool open_gl() {
    void* lib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    if (!lib) return false;
#define EGL(type, name) const auto name = reinterpret_cast<type>(dlsym(lib, #name))
    EGL(PFNEGLGETPROCADDRESSPROC, eglGetProcAddress);
    EGL(PFNEGLINITIALIZEPROC, eglInitialize);
    EGL(PFNEGLBINDAPIPROC, eglBindAPI);
    EGL(PFNEGLCHOOSECONFIGPROC, eglChooseConfig);
    EGL(PFNEGLCREATECONTEXTPROC, eglCreateContext);
    EGL(PFNEGLMAKECURRENTPROC, eglMakeCurrent);
#undef EGL
    const auto display = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    const auto query = reinterpret_cast<PFNEGLQUERYDEVICESEXTPROC>(eglGetProcAddress("eglQueryDevicesEXT"));
    EGLDeviceEXT dev[8];
    EGLint n = 0;
    if (!display || !query || !query(8, dev, &n)) return false;
    bool open = false;
    for (int i = 0; i < n && !open; ++i) {
        const EGLDisplay d = display(EGL_PLATFORM_DEVICE_EXT, dev[i], nullptr);
        const EGLint want[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE};
        const EGLint ver[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5, EGL_CONTEXT_OPENGL_PROFILE_MASK,
                              EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
        EGLConfig cfg;
        EGLint got = 0;
        if (!d || !eglInitialize(d, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_API) || !eglChooseConfig(d, want, &cfg, 1, &got) || !got) continue;
        const EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, ver);
        open = c && eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c);
    }
    if (!open) return false;
#define X(type, name) if (!(gl.name = reinterpret_cast<type>(eglGetProcAddress("gl" #name)))) return false;
    GL_CALLS(X)
#undef X
    const GLuint p = gl.CreateProgram();
    const auto shader = [&](GLenum kind, const char* text) {
        const GLuint s = gl.CreateShader(kind);
        gl.ShaderSource(s, 1, &text, nullptr), gl.CompileShader(s), gl.AttachShader(p, s);
    };
    shader(GL_VERTEX_SHADER, "#version 430\nlayout(location=0) in vec3 p; layout(location=1) in uint g; uniform mat4 m;\n"
                             "flat out uint k; void main(){ k=g; gl_Position=m*vec4(p,1.); }");
    shader(GL_FRAGMENT_SHADER, "#version 430\nlayout(early_fragment_tests) in; flat in uint k; uniform int count;\n"
                               "layout(std430,binding=0) buffer B { uint seen[]; }; void main(){ if(count==1) seen[k]=1u; else if(count==2) atomicAdd(seen[k],1u); }");
    gl.LinkProgram(p);
    GLint ok = 0;
    gl.GetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) return false;
    gl.UseProgram(p);
    gl.m = gl.GetUniformLocation(p, "m"), gl.count = gl.GetUniformLocation(p, "count");
    GLuint fb, z;
    gl.GenFramebuffers(1, &fb), gl.BindFramebuffer(GL_FRAMEBUFFER, fb);
    gl.GenRenderbuffers(1, &z), gl.BindRenderbuffer(GL_RENDERBUFFER, z);
    gl.RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, kView, kView);
    gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, z);
    gl.DrawBuffer(GL_NONE), gl.ReadBuffer(GL_NONE), gl.Viewport(0, 0, kView, kView);
    gl.Enable(GL_DEPTH_TEST), gl.DepthFunc(GL_LEQUAL), gl.PolygonOffset(-1, -8);
    return gl.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

struct Set {
    dcm_set n{};
    std::vector<dcm_group> g;
    std::vector<dcm_strip> s;
    std::vector<dcm_vert> v;
    std::vector<std::array<s8, 4>> normal;
};

// The set's groups cut where their strips' middles fall, halves of halves, each piece's strips in the order they were.
Set cut(const Set& in) {
    Set out;
    struct Box { float lo[3], hi[3]; };
    const auto grow = [](Box& a, const Box& b) {
        for (int k = 0; k < 3; ++k) a.lo[k] = std::min(a.lo[k], b.lo[k]), a.hi[k] = std::max(a.hi[k], b.hi[k]);
    };
    constexpr Box none{{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
    std::vector<Box> box(in.s.size(), none);
    std::vector<u32> at(in.s.size());
    for (const dcm_group& g : in.g)
        for (u32 i = g.first_strip, v = g.first_vert; i < g.first_strip + g.nstrips; v += in.s[i++].len) {
            at[i] = v;
            for (u32 k = v; k < v + in.s[i].len; ++k) {
                const float x = in.v[k].x, y = in.v[k].y, z = in.v[k].z;
                grow(box[i], {{x, y, z}, {x, y, z}});
            }
        }
    const auto piece = [&](auto& self, const dcm_group& of, std::vector<u32> strips) -> void {
        Box b = none;
        u32 nv = 0;
        for (const u32 i : strips) grow(b, box[i]), nv += in.s[i].len;
        int ax = 0;
        for (int k = 1; k < 3; ++k)
            if (b.hi[k] - b.lo[k] > b.hi[ax] - b.lo[ax]) ax = k;
        if (of.node != 0xFFFF && b.hi[ax] - b.lo[ax] > kSize && nv > kFew && strips.size() > 1) {
            const auto mid = [&](u32 i) { return box[i].lo[ax] + box[i].hi[ax]; };
            std::vector<float> m;
            for (const u32 i : strips) m.push_back(mid(i));
            std::nth_element(m.begin(), m.begin() + long(m.size() / 2), m.end());
            const float half = m[m.size() / 2];
            std::vector<u32> a, c;
            for (const u32 i : strips) (mid(i) < half ? a : c).push_back(i);
            if (!a.empty() && !c.empty()) return self(self, of, std::move(a)), self(self, of, std::move(c));
        }
        dcm_group g{};
        g.node = of.node, g.first_strip = u32(out.s.size()), g.first_vert = u32(out.v.size()), g.nstrips = u32(strips.size()), g.nverts = nv;
        std::copy(b.lo, b.lo + 3, g.lo), std::copy(b.hi, b.hi + 3, g.hi);
        for (const u32 i : strips) {
            out.s.push_back(in.s[i]);
            out.v.insert(out.v.end(), in.v.begin() + at[i], in.v.begin() + at[i] + in.s[i].len);
            if (in.n.normals) out.normal.insert(out.normal.end(), in.normal.begin() + at[i], in.normal.begin() + at[i] + in.s[i].len);
        }
        out.g.push_back(g);
    };
    for (const dcm_group& g : in.g) {
        std::vector<u32> strips(g.nstrips);
        for (u32 i = 0; i < g.nstrips; ++i) strips[i] = g.first_strip + i;
        piece(piece, g, std::move(strips));
    }
    out.n = {u32(out.g.size()), u32(out.s.size()), u32(out.v.size()), in.n.normals};
    return out;
}

// The two sets on the graphics card.
struct Scene {
    struct Piece {
        const dcm_group* g;
        u32 first[4], count[4]; // indices: solid one-sided, solid, the rest one-sided, the rest
    };
    std::vector<Piece> pieces;
    std::vector<GLsizei> n[4];
    std::vector<const void*> at[4];
    std::vector<u8> on;

    Scene(const Set& world, const Set& shine) {
        std::vector<float> pos;
        std::vector<u32> id, idx;
        for (const Set* s : {&world, &shine})
            for (const dcm_group& g : s->g) {
                const u32 base = u32(id.size());
                Piece p{&g, {}, {}};
                for (u32 k = g.first_vert; k < g.first_vert + g.nverts; ++k)
                    pos.insert(pos.end(), {s->v[k].x, s->v[k].y, s->v[k].z}), id.push_back(u32(pieces.size()));
                for (u32 kind = 0; kind < 4; ++kind) {
                    p.first[kind] = u32(idx.size());
                    for (u32 i = g.first_strip, v = base; i < g.first_strip + g.nstrips; v += s->s[i++].len) {
                        const u8 f = s->s[i].flags;
                        const bool rest = s == &shine || (f & (DCM_STRIP_BLEND | DCM_STRIP_ALPHA_TEST));
                        if (kind == u32(rest) * 2 + !(f & DCM_STRIP_CULL))
                            for (u32 j = 0; j + 2 < s->s[i].len; ++j) idx.insert(idx.end(), {v + j, v + j + (j & 1 ? 2 : 1), v + j + (j & 1 ? 1 : 2)});
                    }
                    p.count[kind] = u32(idx.size()) - p.first[kind];
                }
                pieces.push_back(p);
            }
        GLuint vao, b[4];
        gl.GenVertexArrays(1, &vao), gl.BindVertexArray(vao), gl.GenBuffers(4, b);
        gl.BindBuffer(GL_ARRAY_BUFFER, b[0]), gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(pos.size() * 4), pos.data(), GL_STATIC_DRAW);
        gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, nullptr), gl.EnableVertexAttribArray(0);
        gl.BindBuffer(GL_ARRAY_BUFFER, b[1]), gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(id.size() * 4), id.data(), GL_STATIC_DRAW);
        gl.VertexAttribIPointer(1, 1, GL_UNSIGNED_INT, 0, nullptr), gl.EnableVertexAttribArray(1);
        gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[2]), gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(idx.size() * 4), idx.data(), GL_STATIC_DRAW);
        gl.BindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b[3]);
        gl.BufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(pieces.size() * 4), nullptr, GL_DYNAMIC_READ);
        on.resize(pieces.size());
        answers();
    }
    std::vector<u32> answers() { // since the last time
        std::vector<u32> seen(pieces.size());
        gl.MemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        gl.GetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(seen.size() * 4), seen.data());
        const u32 zero = 0;
        gl.ClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
        return seen;
    }
    // the four ways round from an eye, of the nodes GT3 lists there (null: all)
    void look(const Vec3& eye, const std::vector<u16>* nodes, int count = 1) {
        std::vector<u8> listed(65536, nodes == nullptr);
        if (nodes)
            for (const u16 k : *nodes) listed[k] = 1;
        for (int way = 0; way < 4; ++way) {
            const float s = way == 1 ? 1.0f : way == 3 ? -1.0f : 0.0f, c = way == 0 ? 1.0f : way == 2 ? -1.0f : 0.0f, nr = .2f, fr = 20000;
            const float f[3] = {s, 0, -c}, r[3] = {c, 0, s}, a = (fr + nr) / (nr - fr), b = 2 * fr * nr / (nr - fr);
            const float ez = -(f[0] * eye.x + f[2] * eye.z), ex = -(r[0] * eye.x + r[2] * eye.z);
            const float m[16] = {r[0], 0, -a * f[0], f[0], 0, 1, 0, 0, r[2], 0, -a * f[2], f[2], ex, -eye.y, -a * ez + b, ez};
            for (int k = 0; k < 4; ++k) n[k].clear(), at[k].clear();
            for (const Piece& p : pieces) {
                if (p.g->node < 65536 && p.g->node != 0xFFFF && !listed[p.g->node]) continue;
                u32 all = 31;
                for (int k = 0; k < 8 && all; ++k) {
                    const float x = k & 1 ? p.g->hi[0] : p.g->lo[0], y = (k & 2 ? p.g->hi[1] : p.g->lo[1]) - eye.y, z = k & 4 ? p.g->hi[2] : p.g->lo[2];
                    const float w = f[0] * x + f[2] * z + ez, q = r[0] * x + r[2] * z + ex;
                    all &= u32(q < -w) | u32(q > w) << 1 | u32(y < -w) << 2 | u32(y > w) << 3 | u32(w < nr) << 4;
                }
                for (int k = 0; !all && k < 4; ++k)
                    if (p.count[k]) n[k].push_back(GLsizei(p.count[k])), at[k].push_back(reinterpret_cast<const void*>(uintptr_t(p.first[k] * 4)));
            }
            const auto draw = [&](int k) {
                (k & 1 ? gl.Disable : gl.Enable)(GL_CULL_FACE);
                gl.MultiDrawElements(GL_TRIANGLES, n[k].data(), GL_UNSIGNED_INT, at[k].data(), GLsizei(n[k].size()));
            };
            gl.UniformMatrix4fv(gl.m, 1, GL_FALSE, m);
            gl.DepthMask(GL_TRUE), gl.Clear(GL_DEPTH_BUFFER_BIT), gl.Uniform1i(gl.count, 0);
            draw(0), draw(1);
            gl.DepthMask(GL_FALSE), gl.Enable(GL_POLYGON_OFFSET_FILL), gl.Uniform1i(gl.count, count);
            for (int k = 0; k < 4; ++k) draw(k);
            gl.Disable(GL_POLYGON_OFFSET_FILL);
        }
    }
};

// Steps down the road's middle, with how far the road goes to each side.
std::vector<dcm_see_step> steps_of(const Road& road) {
    std::vector<dcm_see_step> out;
    if (road.checkpoints.size() < 3) return out;
    const TrackFrame line(road);
    if (!(line.length > 100)) return out;
    const u32 n = std::min(kMostSteps, u32(line.length / kStep));
    float y = line.points.empty() ? 0 : line.points[0].y;
    for (u32 i = 0; i < n; ++i) {
        const float s = line.length * float(i) / float(n);
        const Vec3 p = line.at(s, 0), q = line.at(std::fmod(s + 2, line.length), 0);
        const float dx = q.x - p.x, dz = q.z - p.z, l = std::max(1e-6f, std::hypot(dx, dz));
        const size_t near = size_t(std::lower_bound(line.s.begin(), line.s.end(), s) - line.s.begin()) % line.points.size();
        y = road.height_at(p.x, p.z, line.points[near].y + 4).value_or(line.points[near].y);
        dcm_see_step e{{p.x, y, p.z}, {dx / l, dz / l}, 0, 0};
        for (int side = 0; side < 2; ++side) { // (`left`: along (d.z, -d.x))
            float& reach = side ? e.right : e.left;
            for (float w = 1; w <= 20; ++w) {
                const float k = side ? -w : w;
                if (!road.height_at(p.x + e.d[1] * k, p.z - e.d[0] * k, y + 4)) break;
                reach = w;
            }
            reach = std::max(reach, 3.0f);
        }
        out.push_back(e);
    }
    return out;
}

int cmd_dc_see(Disc& disc, const Args& a) {
    Vfs vfs(&disc.volume());
    const std::string path = course_file_path(vfs, a[0]);
    const std::optional<Bytes> data = path.empty() ? std::nullopt : vfs.read(path);
    std::ifstream f(a[1], std::ios::binary);
    const Bytes d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    dcm_header h{};
    if (!data || d.size() < sizeof h || (std::memcpy(&h, d.data(), sizeof h), h.magic != DCM_MAGIC))
        return std::fprintf(stderr, "%s: no course or no .dcm\n", a[0].c_str()), 1;
    size_t o = sizeof h;
    const auto take = [&](void* to, size_t n) {
        if (n > d.size() - o) throw FormatError("dcm: short");
        if (n) std::memcpy(to, d.data() + o, n);
        o += n;
    };
    for (u32 i = 0; i < h.ntex; ++i) {
        dcm_texture t;
        take(&t, sizeof t);
        o += t.size;
        if (o > d.size()) throw FormatError("dcm: short");
    }
    o += h.nprobes * sizeof(dcm_probe) + h.nmats * sizeof(dcm_material);
    const size_t before = o; // (as it was up to here)
    Bytes vls(h.vis);
    take(vls.data(), h.vis);
    if (dcm_see old; vls.size() > sizeof old && (std::memcpy(&old, vls.data(), sizeof old), old.magic == DCM_SEE_MAGIC))
        vls.erase(vls.begin(), vls.begin() + long(std::min<size_t>(old.vls, vls.size())));
    std::array<Set, DCM_SETS> set;
    for (Set& s : set) {
        take(&s.n, sizeof s.n);
        s.g.resize(s.n.ngroups), s.s.resize(s.n.nstrips), s.v.resize(s.n.nverts), s.normal.resize(s.n.normals ? s.n.nverts : 0);
        take(s.g.data(), s.g.size() * sizeof(dcm_group)), take(s.s.data(), s.s.size() * sizeof(dcm_strip));
        take(s.v.data(), s.v.size() * sizeof(dcm_vert)), take(s.normal.data(), s.normal.size() * 4);
    }
    Set &world = set[DCM_WORLD], &shine = set[DCM_SHINE];
    const size_t whole = world.g.size() + shine.g.size();
    world = cut(world), shine = cut(shine);

    if (!open_gl()) return std::fprintf(stderr, "dc-see: no OpenGL 4.5 here\n"), 1;
    const Road road = Road::parse(CourseFile::parse(*data).section(*data, kSlotRoad));
    const std::vector<dcm_see_step> step = steps_of(road);
    const Visibility vis = Visibility::parse(vls);
    const u32 n = u32(step.size()), np = u32(world.g.size() + shine.g.size());
    dcm_see see{DCM_SEE_MAGIC, 0, n, (np + 31) / 32, world.n.ngroups, shine.n.ngroups};
    std::vector<u32> bits(size_t(n) * see.words);
    u64 listed = 0, kept = 0;
    u32 views = 0, lacking = 0, worst = 0;
    u64 lost_all = 0;
    if (n) {
        Scene scene(world, shine);
        for (u32 i = 0; i < n; ++i) {
            const dcm_see_step& e = step[i];
            const Vec3 to = {step[(i + 1) % n].p[0], step[(i + 1) % n].p[1], step[(i + 1) % n].p[2]};
            const float gap = std::hypot(to.x - e.p[0], to.z - e.p[2]), slope = (to.y - e.p[1]) / std::max(gap, 1.0f);
            const std::vector<u16>* mid = vis.visible(e.p[0], e.p[1] + 1.5f, e.p[2]);
            for (int k = 0; k < 60; ++k) { // 5 along, 6 across, 2 up
                const float along = float(k % 5 - 2) * gap / 4, across = -e.right + (e.right + e.left) * float(k / 5 % 6) / 5;
                const float x = e.p[0] + e.d[0] * along + e.d[1] * across, z = e.p[2] + e.d[1] * along - e.d[0] * across, y0 = e.p[1] + slope * along;
                const float y = road.height_at(x, z, y0 + 3).value_or(y0) + (k < 30 ? 0.6f : 2.8f);
                scene.look({x, y, z}, vis.visible(x, y, z));
            }
            const std::vector<u32> seen = scene.answers();
            for (u32 g = 0; g < np; ++g) {
                const dcm_group& q = *scene.pieces[g].g;
                if (seen[g] || q.node == 0xFFFF) bits[size_t(i) * see.words + g / 32] |= 1u << g % 32;
                if (!mid || std::find(mid->begin(), mid->end(), q.node) != mid->end()) listed += q.nverts;
            }
        }
        if (a.size() > 2 && a[2] == "--test") {
            u32 seed = 1;
            const auto unit = [&] { return seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5, float(seed >> 8) / 16777216.0f; };
            for (u32 i = 0; i < n * 2; ++i, ++views) {
                const dcm_see_step& e = step[i % n];
                const dcm_see_step& t = step[(i + 1) % n];
                const float along = (unit() - .5f) * std::hypot(t.p[0] - e.p[0], t.p[2] - e.p[2]), across = -e.right + (e.right + e.left) * unit();
                const float x = e.p[0] + e.d[0] * along + e.d[1] * across, z = e.p[2] + e.d[1] * along - e.d[0] * across;
                const float y = road.height_at(x, z, e.p[1] + 4).value_or(e.p[1]) + DCM_SEE_LOW + unit() * (DCM_SEE_HIGH - DCM_SEE_LOW);
                scene.look({x, y, z}, vis.visible(x, y, z), 2);
                const std::vector<u32> seen = scene.answers();
                u32 lost = 0;
                for (u32 g = 0; g < np; ++g)
                    if (!(bits[size_t(i % n) * see.words + g / 32] >> g % 32 & 1)) lost += seen[g];
                lost_all += lost, lacking += lost != 0, worst = std::max(worst, lost);
            }
        }
        if (const GLenum e = gl.GetError()) return std::fprintf(stderr, "dc-see: GL error %x\n", e), 1;
        for (u32 i = 0; i < n; ++i)
            for (u32 g = 0; g < np; ++g)
                if (bits[size_t(i) * see.words + g / 32] >> g % 32 & 1) kept += scene.pieces[g].g->nverts;
    }

    Bytes blob;
    const auto put = [&](Bytes& to, const void* p, size_t size) { to.insert(to.end(), static_cast<const u8*>(p), static_cast<const u8*>(p) + size); };
    if (n) {
        see.vls = u32(sizeof see + step.size() * sizeof step[0] + bits.size() * 4);
        put(blob, &see, sizeof see), put(blob, step.data(), step.size() * sizeof step[0]), put(blob, bits.data(), bits.size() * 4);
    }
    put(blob, vls.data(), vls.size());
    h.vis = u32(blob.size());
    Bytes out;
    put(out, &h, sizeof h);
    out.insert(out.end(), d.begin() + sizeof h, d.begin() + long(before));
    put(out, blob.data(), blob.size());
    for (const Set& s : set) {
        put(out, &s.n, sizeof s.n), put(out, s.g.data(), s.g.size() * sizeof(dcm_group)), put(out, s.s.data(), s.s.size() * sizeof(dcm_strip));
        put(out, s.v.data(), s.v.size() * sizeof(dcm_vert)), put(out, s.normal.data(), s.normal.size() * 4);
    }
    const std::string tmp = a[1] + ".tmp";
    {
        std::ofstream t(tmp, std::ios::binary);
        t.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
        if (!t.flush()) return std::fprintf(stderr, "%s: not written\n", tmp.c_str()), 1;
    }
    if (std::rename(tmp.c_str(), a[1].c_str())) return std::perror(a[1].c_str()), 1;
    std::printf("%s: %zu groups cut to %u, %u steps, %.0f%% of the listed vertices show, table %zu KB\n", a[0].c_str(), whole, np, n,
                listed ? 100.0 * double(kept) / double(listed) : 100.0, (blob.size() - vls.size()) >> 10);
    if (views)
        std::printf("test: %u looks round, %u lack something, %.1f pixels on average, %u at worst of %d\n", views, lacking,
                    double(lost_all) / views, worst, 4 * kView * kView);
    return 0;
}

} // namespace

GT3TOOL_COMMAND(dc_see, "dc-see", "<label> <course.dcm> [--test]", "a converted course cut small, with what shows from where (graphics card)", 2, cmd_dc_see);

} // namespace gt3r::tool
