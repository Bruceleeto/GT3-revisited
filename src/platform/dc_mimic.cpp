#include "platform/dc_mimic.h"

#include <cstdio>
#include <cstdlib>
#include <new>

#if !defined(_arch_dreamcast)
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
std::string dc_root() { return "/pc/dc/"; }
void dc_heap_report(int) {}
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
    std::fprintf(stderr, "dc heap: in use %zu KB; %zu live blocks, %zu KB asked, written to %s\n", g_used.load() >> 10,
                 count, total >> 10, path && *path ? path : "dc_heap.txt");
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
        const size_t now = g_used += malloc_usable_size(p);
        for (size_t peak = g_peak.load(); now > peak && !g_peak.compare_exchange_weak(peak, now);) {}
    }
    return p;
}

void give(void* p) {
    if (!p) return;
    if (limit()) {
        const size_t n = malloc_usable_size(p);
        g_used -= n;
        if (tracking()) forget(p);
    }
    std::free(p);
}

} // namespace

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
