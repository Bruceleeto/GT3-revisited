#include "platform/dc_mimic.h"

#include "platform/dc/dcm.h"

#include <cstdio>
#include <cstdlib>
#include <new>
#include <map>

#if !defined(_arch_dreamcast)
#include <SDL3/SDL_render.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <malloc.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#endif

namespace gt3r::platform {

#ifdef _arch_dreamcast
bool dc_paths() { return true; }
const std::string& dc_data_dir() {
    static const std::string dir = [] {
        std::FILE* f = std::fopen("/pc/vol/index.txt", "r");
        if (f) std::fclose(f);
        return std::string(f ? "/pc" : "/cd");
    }();
    return dir;
}
std::string dc_root() { return dc_data_dir() + "/dc/"; }
void dc_heap_report(int) {}
void dc_vram_only(bool) {}
void dc_hold_drawn(const std::string&, const std::vector<std::string>&) {}
#else
bool dc_paths() {
    static const bool on = [] {
        const char* e = std::getenv("GT3R_DC");
        return e && *e && *e != '0';
    }();
    return on;
}
std::string dc_root() {
    const char* e = std::getenv("GT3R_DC_ROOT");
    return e && *e ? std::string(e) + "/" : std::string("pc/dc/");
}
static std::map<std::string, std::vector<char>> held;
void dc_release_drawn() { held.clear(); }
void dc_hold_drawn(const std::string& course, const std::vector<std::string>& cars) {
    if (!dc_paths()) return;
    auto hold = [](const std::string& path, bool car) {
        if (held.count(path)) return;
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return;
        dcm_header h{};
        size_t bytes = 0;
        bool ok = std::fread(&h, sizeof h, 1, f) == 1;
        for (uint32_t i = 0; ok && i < h.ntex; ++i) {
            dcm_texture t;
            ok = std::fread(&t, sizeof t, 1, f) == 1 && !std::fseek(f, long(t.size), SEEK_CUR);
        }
        const size_t extra = h.nprobes * sizeof(dcm_probe) + h.nmats * sizeof(dcm_material) + h.vis;
        bytes += extra + h.ntex * 20;
        ok = ok && !std::fseek(f, long(extra), SEEK_CUR);
        for (int k = 0; ok && k < DCM_SETS * (car ? DCM_LEVELS : 1); ++k) { // (dc_render.cpp's Set: groups, their grids and list bits, strips, 12-byte vertices, normals;
            // a car's: 6-byte corners and some 0.68 10-byte points each, its strips' blocks)
            dcm_set n;
            if (!(ok = std::fread(&n, sizeof n, 1, f) == 1)) break;
            bytes += n.ngroups * (sizeof(dcm_group) + (car ? 21 : 37)) + n.nstrips * (sizeof(dcm_strip) + (car ? 2 : 0)) + size_t(n.nverts) * (car ? 13 : n.normals ? 16 : 12);
            ok = !std::fseek(f, long(n.ngroups * sizeof(dcm_group) + n.nstrips * sizeof(dcm_strip) + n.nverts * (sizeof(dcm_vert) + (n.normals ? 4 : 0))), SEEK_CUR);
        }
        std::fclose(f);
        std::fprintf(stderr, "dc heap: %s drawn from %zu KB\n", path.c_str(), bytes >> 10);
        held[path].resize(bytes);
    };
    hold(dc_root() + "crs/" + course + ".dcm", false);
    for (const std::string& c : cars) hold(dc_root() + "car/" + c + ".dcm", true);
}
#endif

} // namespace gt3r::platform

#if !defined(_arch_dreamcast)
namespace {
void dump_live();
size_t limit();
}
void gt3r::platform::dc_heap_report(int frame) {
    static const int at = [] {
        const char* e = std::getenv("GT3R_DC_DUMP_FRAME");
        return e && *e ? std::atoi(e) : -1;
    }();
    if (frame != at || !limit()) return;
    dump_live();
}
namespace {

std::atomic<size_t> g_used{0}, g_peak{0};
constexpr int kFrames = 10;
using u32 = unsigned;

// Every live allocation and its callers, when GT3R_DC_DUMP_FRAME is set: an open table keyed on the pointer
// (std::malloc's, so it is not counted itself). dump_live writes them to GT3R_DC_DUMP_FILE (default dc_heap.txt) as
// "<bytes> <code offset> ..." for tools/dc_heap.py.
struct Live {
    void* p; // null: free; kGone: removed
    u32 n;
    u32 at[kFrames];
};
void* const kGone = reinterpret_cast<void*>(1);
constexpr size_t kSlots = size_t(1) << 21;
Live* g_live = nullptr;
std::atomic_flag g_live_lock = ATOMIC_FLAG_INIT;
uintptr_t g_base = 0;
void lock() {
    while (g_live_lock.test_and_set(std::memory_order_acquire)) {}
}
void unlock() { g_live_lock.clear(std::memory_order_release); }

bool tracking() {
    static const bool on = [] {
        const char* e = std::getenv("GT3R_DC_DUMP_FRAME");
        if (!e || !*e || !gt3r::platform::dc_paths()) return false;
        g_live = static_cast<Live*>(std::calloc(kSlots, sizeof(Live)));
        Dl_info info{};
        if (dladdr(reinterpret_cast<void*>(&tracking), &info)) g_base = uintptr_t(info.dli_fbase);
        return g_live != nullptr;
    }();
    return on;
}
size_t slot_of(void* p) { return (uintptr_t(p) * 0x9E3779B1u >> 7) & (kSlots - 1); }

void note(void* p, size_t n) {
    void* frames[kFrames + 2];
    const int k = backtrace(frames, kFrames + 2);
    lock();
    for (size_t i = slot_of(p);; i = (i + 1) & (kSlots - 1))
        if (!g_live[i].p || g_live[i].p == kGone) {
            Live& l = g_live[i];
            l.p = p, l.n = u32(n);
            for (int j = 0; j < kFrames; ++j) l.at[j] = j + 2 < k ? u32(uintptr_t(frames[j + 2]) - g_base) : 0;
            break;
        }
    unlock();
}
void forget(void* p) {
    lock();
    for (size_t i = slot_of(p); g_live[i].p; i = (i + 1) & (kSlots - 1))
        if (g_live[i].p == p) {
            g_live[i].p = kGone;
            break;
        }
    unlock();
}

void dump_live() {
    if (!tracking()) return;
    const char* path = std::getenv("GT3R_DC_DUMP_FILE");
    std::FILE* f = std::fopen(path && *path ? path : "dc_heap.txt", "w");
    if (!f) return;
    lock();
    size_t total = 0, count = 0;
    for (size_t i = 0; i < kSlots; ++i) {
        const Live& l = g_live[i];
        if (!l.p || l.p == kGone) continue;
        std::fprintf(f, "%u", l.n);
        for (u32 a : l.at) std::fprintf(f, " %x", a);
        std::fputc('\n', f);
        total += l.n, ++count;
    }
    unlock();
    std::fclose(f);
    std::fprintf(stderr, "dc heap: in use %zu KB, peak %zu KB; %zu live blocks, %zu KB asked, written to %s\n",
                 g_used.load() >> 10, g_peak.load() >> 10, count, total >> 10, path && *path ? path : "dc_heap.txt");
}

size_t limit() {
    static const size_t n = [] {
        if (!gt3r::platform::dc_paths()) return size_t(0);
        const char* e = std::getenv("GT3R_DC_HEAP_MB");
        const double mb = e && *e ? std::atof(e) : 20.0;
        return size_t(mb * 1024 * 1024);
    }();
    return n;
}

void trace(const char* what, size_t n) {
    std::fprintf(stderr, "dc heap: %s %zu KB (in use %zu KB, peak %zu KB)\n", what, n >> 10, g_used.load() >> 10,
                 g_peak.load() >> 10);
    void* frames[24];
    const int k = backtrace(frames, 24);
    backtrace_symbols_fd(frames + 2, k > 2 ? k - 2 : 0, STDERR_FILENO);
}

void* take(size_t n) {
    const size_t cap = limit();
    if (cap) {
        if (g_used.load() + n > cap) {
            trace("OUT OF MEMORY asking", n);
            static std::atomic<int> dumps{0};
            if (dumps++ == 0) dump_live();
            throw std::bad_alloc();
        }
        if (n >= 256 * 1024) trace("alloc", n);
    }
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    if (cap && tracking()) note(p, n);
    if (cap) {
        const size_t now = g_used += malloc_usable_size(p) + sizeof(size_t); // (and the block's header)
        for (size_t peak = g_peak.load(); now > peak && !g_peak.compare_exchange_weak(peak, now);) {}
    }
    return p;
}

void give(void* p) {
    if (!p) return;
    if (limit()) {
        const size_t n = malloc_usable_size(p) + sizeof(size_t);
        g_used -= n;
        if (tracking()) forget(p);
    }
    std::free(p);
}

} // namespace

// The Dreamcast's SDL layer keeps each 2D texture's pixels in RAM, 16-bit (sdl_dc.cpp): counted here at that size.
namespace {
std::map<SDL_Texture*, void*>& textures() {
    static std::map<SDL_Texture*, void*> m;
    return m;
}
bool g_vram_only = false;
} // namespace
void gt3r::platform::dc_vram_only(bool on) { g_vram_only = on; }
extern "C" SDL_Texture* SDL_CreateTexture(SDL_Renderer* r, SDL_PixelFormat format, SDL_TextureAccess access, int w, int h) {
    static const auto real = reinterpret_cast<decltype(&SDL_CreateTexture)>(dlsym(RTLD_NEXT, "SDL_CreateTexture"));
    SDL_Texture* t = real(r, format, access, w, h);
    if (t && limit() && !g_vram_only && access != SDL_TEXTUREACCESS_TARGET) textures()[t] = operator new(size_t(w) * h * 2);
    return t;
}
extern "C" void SDL_DestroyTexture(SDL_Texture* t) {
    static const auto real = reinterpret_cast<decltype(&SDL_DestroyTexture)>(dlsym(RTLD_NEXT, "SDL_DestroyTexture"));
    if (limit())
        if (auto it = textures().find(t); it != textures().end()) operator delete(it->second), textures().erase(it);
    real(t);
}

void* operator new(size_t n) { return take(n); }
void* operator new[](size_t n) { return take(n); }
void* operator new(size_t n, const std::nothrow_t&) noexcept {
    try {
        return take(n);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](size_t n, const std::nothrow_t& t) noexcept { return operator new(n, t); }
void operator delete(void* p) noexcept { give(p); }
void operator delete[](void* p) noexcept { give(p); }
void operator delete(void* p, size_t) noexcept { give(p); }
void operator delete[](void* p, size_t) noexcept { give(p); }
#endif
