#include "platform/dc_mimic.h"

#include <cstdio>
#include <cstdlib>
#include <new>

#if !defined(_arch_dreamcast)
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

// The live allocations of 64 KB or more and their callers (dumped when the heap runs out).
struct Big {
    void* p;
    size_t n;
    void* at[6];
};
constexpr int kBig = 4096;
Big g_big[kBig];
std::atomic_flag g_big_lock = ATOMIC_FLAG_INIT;
void lock() {
    while (g_big_lock.test_and_set(std::memory_order_acquire)) {}
}
void unlock() { g_big_lock.clear(std::memory_order_release); }

void dump_live() {
    lock();
    Big copy[kBig];
    int n = 0;
    for (const Big& b : g_big)
        if (b.p) copy[n++] = b;
    unlock();
    std::sort(copy, copy + n, [](const Big& a, const Big& b) { return a.n > b.n; });
    size_t total = 0;
    for (int i = 0; i < n; ++i) total += copy[i].n;
    std::fprintf(stderr, "dc heap: in use %zu KB; live, 64 KB or more: %d blocks, %zu KB\n", g_used.load() >> 10, n,
                 total >> 10);
    for (int i = 0; i < n && i < 40; ++i) {
        std::fprintf(stderr, "  %6zu KB", copy[i].n >> 10);
        char** names = backtrace_symbols(copy[i].at, 6);
        for (int k = 0; names && k < 6; ++k) std::fprintf(stderr, " %s", names[k]);
        std::fprintf(stderr, "\n");
        std::free(names);
    }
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
    if (cap && n >= 64 * 1024) {
        void* frames[8];
        const int k = backtrace(frames, 8);
        lock();
        for (Big& b : g_big)
            if (!b.p) {
                b.p = p, b.n = n;
                for (int j = 0; j < 6; ++j) b.at[j] = j + 2 < k ? frames[j + 2] : nullptr;
                break;
            }
        unlock();
    }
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
        if (n >= 64 * 1024) {
            lock();
            for (Big& b : g_big)
                if (b.p == p) {
                    b.p = nullptr;
                    break;
                }
            unlock();
        }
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
