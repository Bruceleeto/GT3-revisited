#include "base/frame_clock.h"

#include <atomic>
#include <chrono>
#include <random>

namespace gt3r::frame_clock {

namespace {
std::atomic<bool> g_fixed{false};
std::atomic<u64> g_ns{1'000'000'000};
const std::chrono::steady_clock::time_point g_start = std::chrono::steady_clock::now();

u64 steady_ns() {
    return u64(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g_start).count());
}
} // namespace

u64 now_ns() { return g_fixed.load(std::memory_order_relaxed) ? g_ns.load(std::memory_order_relaxed) : steady_ns(); }

u64 counter() { return now_ns(); }

u32 random_seed() { return g_fixed.load(std::memory_order_relaxed) ? 0x6A09E667u : std::random_device{}(); }

bool fixed() { return g_fixed.load(std::memory_order_relaxed); }

void set_fixed() { g_fixed.store(true, std::memory_order_relaxed); }

void step(u64 ns) {
    if (fixed()) g_ns.fetch_add(ns, std::memory_order_relaxed);
}

} // namespace gt3r::frame_clock
