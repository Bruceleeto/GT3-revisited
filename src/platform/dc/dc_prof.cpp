// The on-screen profiler (dc_prof.h). In pixels on the 640x480 screen; its font is a 128x128 VQ .dt.

#include "platform/dc/dc_prof.h"

#include "platform/perf_mark.h"

#include <arch/arch.h>
#include <arch/timer.h>
#include <dc/maple.h>
#include <dc/maple/controller.h>
#include <dc/pvr.h>
#include <dc/vblank.h>
#include <malloc.h>
#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "platform/dc/dc_prof_font.inc"

dc_prof_counts dc_prof_count;
unsigned dc_2d_vram(); // sdl_dc.cpp
extern "C" char end[];

namespace gt3r::platform {
bool perf_on;
}
using namespace gt3r::platform;

namespace {

constexpr int ENGINE = PM_COUNT, SECTIONS = PM_COUNT + 1; // ENGINE: under no mark
const char* name_of(int section) {
    switch (section) {
    case PM_UPDATE: return "race logic";
    case PM_STEP: return "race step, the rest";
    case PM_PHYSICS: return "physics, the rest";
    case PM_DRIVERS: return "physics: drivers, engine";
    case PM_WALLS: return "physics: walls, cars";
    case PM_CHASSIS: return "physics: road, chassis";
    case PM_SCENE: return "scene, 2D";
    case PM_VIEW: return "race view";
    case PM_HUD: return "hud, the rest";
    case PM_DIALS: return "hud: dials";
    case PM_WAIT: return "gpu wait";
    case PM_LISTS: return "lists, the rest";
    case PM_SKY: return "draw sky, far";
    case PM_TRACK: return "draw track";
    case PM_SHINE: return "draw road shine";
    case PM_IN_VIEW: return "what is in view";
    case PM_CARS: return "draw cars";
    case PM_SHADOWS: return "draw shadows";
    case PM_2D: return "submit 2D";
    case PM_TEXTURES: return "2D texture loads";
    case PM_PROFILER: return "profiler";
    default: return "engine, the rest";
    }
}

// ---- the sections ---------------------------------------------------------------------------------------------------

constexpr int DEPTH = 32;
int stack[DEPTH], depth;
uint64_t last, frame_ns[SECTIONS];
pthread_t owner; // the game's thread: a loader's marks do not count

void charge(uint64_t now) {
    frame_ns[depth ? stack[std::min(depth, DEPTH) - 1] : ENGINE] += now - last;
    last = now;
}

} // namespace

void gt3r::platform::perf_push(PerfMark m) {
    if (!pthread_equal(pthread_self(), owner)) return;
    if (m == PM_PHYSICS) ++dc_prof_count.steps;
    charge(timer_ns_gettime64());
    if (depth < DEPTH) stack[depth] = m;
    ++depth;
}

void gt3r::platform::perf_pop() {
    if (!pthread_equal(pthread_self(), owner)) return;
    charge(timer_ns_gettime64());
    if (depth) --depth;
}

namespace {

// ---- half a second of them, laid out ------------------------------------------------------------------------------------

constexpr int INTERVAL = 30, HISTORY = 128; // frames
constexpr int LINE = 12, GRAPH_X = 16, GRAPH_Y = 44, GRAPH_H = 64, RIGHT_X = 420, VALUE_X = 610;
constexpr float PX_MS = GRAPH_H / 50.0f;
constexpr unsigned VERTEX_K = 1408; // sdl_dc.cpp's vertex_buf_size
constexpr uint32_t WHITE = 0xffffffff, GREY = 0xff9aa0b0, GREEN = 0xff40e060, YELLOW = 0xffffd040, RED = 0xffff5050,
                   BLUE = 0xff5080ff, PANEL = 0xb0101010;

volatile bool shown;
bool laid_out;
uint64_t sum_ns[SECTIONS], sum_total, sum_most, sum_pvr;
int sum_frames;
dc_prof_counts mark;
float ms[SECTIONS], per_frame[sizeof(dc_prof_counts) / sizeof(unsigned)], fps, frame_ms, most_ms, pvr_ms;
float history[HISTORY], history_wait[HISTORY];
int history_at;
unsigned vram_all, heap_most;

struct Box {
    short x0, y0, x1, y1;
};
struct Text {
    short x, y;
    uint32_t argb;
    char s[32];
};
Box panels[3];
Text texts[128];
int npanels, ntexts, left, top, right, y;

// the font's characters from ' ', packed into rows 11 high
const uint8_t widths[95] = {3, 1, 4, 6, 5, 7, 6, 2, 3, 3, 5, 5, 2, 4, 1, 7, 5, 2, 5, 5, 5, 5, 5, 5, 5, 5, 1, 1, 3, 4, 3, 6,
                            7, 6, 6, 6, 6, 6, 6, 6, 6, 3, 5, 6, 5, 7, 6, 6, 6, 6, 6, 6, 7, 6, 7, 7, 6, 6, 6, 2, 7, 2, 3, 5,
                            2, 5, 5, 5, 5, 5, 4, 5, 5, 1, 2, 5, 2, 5, 5, 5, 5, 5, 5, 5, 4, 5, 5, 5, 5, 5, 5, 3, 1, 3, 4};
constexpr int FONT_H = 10;
float char_u[95], char_v[95];
pvr_ptr_t font;
pvr_poly_hdr_t font_hdr, box_hdr;

int width(const char* s) {
    int w = 0;
    for (; *s; ++s) w += *s >= ' ' && *s <= '~' ? widths[*s - ' '] + 2 : 0;
    return w;
}

// at x, or ending there if it is a value
__attribute__((format(printf, 4, 5))) void put(int x, bool value, uint32_t argb, const char* format, ...) {
    if (ntexts == int(std::size(texts))) return;
    Text& t = texts[ntexts++];
    va_list a;
    va_start(a, format);
    vsnprintf(t.s, sizeof t.s, format, a);
    va_end(a);
    const int w = width(t.s);
    if (value) x -= w;
    t.x = short(x), t.y = short(y), t.argb = argb;
    right = std::max(right, x + w);
}

void begin_panel(int x, int at) { left = right = x, top = y = at; }
void end_panel() { panels[npanels++] = {short(left - 5), short(top - 4), short(right + 5), short(y + 2)}; }

void row(const char* name, uint32_t argb, unsigned n) {
    put(RIGHT_X, false, argb, "%s", name);
    put(VALUE_X, true, argb, "%u", n);
    y += LINE;
}

void title(const char* name, unsigned of) {
    y += 4;
    put(RIGHT_X, false, GREY, "%s", name);
    put(VALUE_X, true, GREY, "K of %u", of);
    y += LINE;
}

uint32_t rate_colour(float t) { return t <= 17.5f ? GREEN : t <= 34.5f ? YELLOW : RED; }

void lay_out() {
    npanels = ntexts = 0;
    begin_panel(GRAPH_X, 14);
    put(GRAPH_X, false, rate_colour(frame_ms), "%.1f", double(fps));
    put(GRAPH_X + 48, false, WHITE, "fps   %.1f ms   max %.1f", double(frame_ms), double(most_ms));
    y = 27;
    put(GRAPH_X + 48, false, BLUE, "gpu %.1f ms, waited for %.1f", double(pvr_ms), double(ms[PM_WAIT]));
    const int base = GRAPH_Y + GRAPH_H, end_x = GRAPH_X + 2 * HISTORY + 4;
    y = base - int(16.7f * PX_MS) - 6;
    put(end_x, false, GREEN, "16.7");
    y = base - int(33.3f * PX_MS) - 6;
    put(end_x, false, YELLOW, "33.3");
    y = base + 2;
    end_panel();

    // the sections, most first
    int order[SECTIONS], n = 0, names_w = 0;
    for (int i = 0; i < SECTIONS; ++i) {
        if (ms[i] < 0.005f) continue;
        int at = n++;
        for (; at && ms[order[at - 1]] < ms[i]; --at) order[at] = order[at - 1];
        order[at] = i;
        names_w = std::max(names_w, width(name_of(i)));
    }
    const int ms_x = GRAPH_X + names_w + 48, part_x = ms_x + 32;
    begin_panel(GRAPH_X, base + 12);
    put(GRAPH_X, false, GREY, "section");
    put(ms_x, true, GREY, "ms");
    put(part_x, true, GREY, "%%");
    y += LINE;
    for (int i = 0; i < n; ++i) {
        const float t = ms[order[i]], part = frame_ms > 0 ? t * 100 / frame_ms : 0;
        const uint32_t c = order[i] == PM_WAIT ? BLUE : part >= 15 ? YELLOW : WHITE;
        put(GRAPH_X, false, c, "%s", name_of(order[i]));
        put(ms_x, true, c, "%.2f", double(t));
        put(part_x, true, c, "%.0f", double(part));
        y += LINE;
    }
    end_panel();

    // what it drew
    static const char* const names[] = {"vertices 3D", "  track, fast loop", "car points", "strips", "groups", "vertices 2D", "batches 2D",
                                        "race steps", "2D textures loaded"};
    static_assert(std::size(names) == std::size(per_frame));
    begin_panel(RIGHT_X, 14);
    put(RIGHT_X, false, GREY, "count");
    put(VALUE_X, true, GREY, "a frame");
    y += LINE;
    for (size_t i = 0; i < std::size(names); ++i) {
        put(RIGHT_X, false, WHITE, "%s", names[i]);
        // (few a frame: the fraction matters)
        put(VALUE_X, true, WHITE, per_frame[i] > 0 && per_frame[i] < 10 ? "%.1f" : "%.0f", double(per_frame[i]));
        y += LINE;
    }
    pvr_stats_t ps;
    if (pvr_get_stats(&ps) == 0) {
        const unsigned k = unsigned(ps.vtx_buffer_used / 1024);
        title("PVR vertex buffer", VERTEX_K);
        row("used", k > VERTEX_K * 7 / 8 ? RED : k > VERTEX_K * 3 / 4 ? YELLOW : WHITE, k);
    }

    // the memory: what the program itself takes, and what malloc could still hand out
    const struct mallinfo mi = mallinfo();
    const unsigned program = unsigned(uintptr_t(end) - 0x8c000000u), heap = unsigned(mi.uordblks), used = program + heap;
    const unsigned spare = unsigned(_arch_mem_top - 64 * 1024 - uintptr_t(sbrk(0))) + unsigned(mi.fordblks);
    heap_most = std::max(heap_most, heap);
    title("RAM", unsigned(HW_MEMSIZE) / 1024);
    row("program", WHITE, program / 1024);
    row("heap", WHITE, heap / 1024);
    row("heap, most seen", WHITE, heap_most / 1024);
    row("free", spare < 512 * 1024 ? RED : spare < 2048 * 1024 ? YELLOW : WHITE, spare / 1024);
    if (used > 16u << 20) row("over 16 MB by", YELLOW, (used - (16u << 20)) / 1024);
    const unsigned free_vram = unsigned(pvr_mem_available()), flat = dc_2d_vram(), taken = vram_all - free_vram;
    title("texture VRAM", vram_all / 1024);
    row("track and cars", WHITE, (taken > flat ? taken - flat : 0) / 1024);
    row("2D", WHITE, flat / 1024);
    row("free", free_vram < 64 * 1024 ? YELLOW : WHITE, free_vram / 1024);
    end_panel();
}

// ---- drawn --------------------------------------------------------------------------------------------------------------

void rectangle(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t argb) {
    pvr_vertex_t p[4];
    for (int i = 0; i < 4; ++i) {
        p[i].flags = i == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        p[i].x = i & 1 ? x1 : x0, p[i].y = i & 2 ? y1 : y0, p[i].z = 1;
        p[i].u = i & 1 ? u1 : u0, p[i].v = i & 2 ? v1 : v0;
        p[i].argb = argb, p[i].oargb = 0;
    }
    pvr_prim(p, sizeof p);
}

// ---- the pad --------------------------------------------------------------------------------------------------------------

// Watched at each vertical blank: at a few frames a second the game's own look at the pad misses a quick press.
void watch(uint32_t, void*) {
    static uint32_t before;
    static int since = 1000; // blanks since the first press
    maple_device_t* d = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    const auto* c = d ? static_cast<const cont_state_t*>(maple_dev_status(d)) : nullptr;
    if (!c) return;
    const uint32_t pressed = c->buttons & ~before;
    before = c->buttons;
    if (since < 1000) ++since;
    if (pressed == CONT_DPAD_DOWN && since <= 20) dc_prof_toggle(), since = 1000;
    else if (pressed) since = pressed == CONT_DPAD_DOWN ? 0 : 1000;
}

void header(pvr_poly_hdr_t* hdr, pvr_poly_cxt_t* cxt) {
    cxt->gen.alpha = PVR_ALPHA_ENABLE;
    cxt->gen.culling = PVR_CULLING_NONE;
    cxt->depth.comparison = PVR_DEPTHCMP_ALWAYS;
    cxt->depth.write = PVR_DEPTHWRITE_DISABLE;
    cxt->blend.src = PVR_BLEND_SRCALPHA;
    cxt->blend.dst = PVR_BLEND_INVSRCALPHA;
    pvr_poly_compile(hdr, cxt);
}

} // namespace

void dc_prof_toggle() { shown = !shown; }

void dc_prof_frame() {
    static uint64_t started;
    const uint64_t now = timer_ns_gettime64();
    if (perf_on != shown || !perf_on) { // shown or hidden just now: timed from here
        perf_on = shown;
        owner = pthread_self();
        last = started = now;
        std::memset(frame_ns, 0, sizeof frame_ns), std::memset(sum_ns, 0, sizeof sum_ns);
        sum_total = sum_most = sum_pvr = 0, sum_frames = 0;
        mark = dc_prof_count;
        return;
    }
    charge(now);
    const uint64_t took = now - started;
    started = now;
    sum_total += took;
    sum_most = std::max(sum_most, took);
    pvr_stats_t ps;
    if (pvr_get_stats(&ps) == 0) sum_pvr += ps.rnd_last_time;
    history[history_at] = float(took) / 1e6f, history_wait[history_at] = float(frame_ns[PM_WAIT]) / 1e6f;
    history_at = (history_at + 1) % HISTORY;
    for (int i = 0; i < SECTIONS; ++i) sum_ns[i] += frame_ns[i];
    std::memset(frame_ns, 0, sizeof frame_ns);
    if (++sum_frames < INTERVAL && sum_total < 500000000u) return; // half a second, however slow the frames
    const float n = float(sum_frames);
    frame_ms = float(sum_total) / 1e6f / n;
    fps = frame_ms > 0 ? 1000 / frame_ms : 0;
    most_ms = float(sum_most) / 1e6f, pvr_ms = float(sum_pvr) / 1e6f / n;
    for (int i = 0; i < SECTIONS; ++i) ms[i] = float(sum_ns[i]) / 1e6f / n;
    unsigned a[std::size(per_frame)], b[std::size(per_frame)];
    std::memcpy(a, &dc_prof_count, sizeof a), std::memcpy(b, &mark, sizeof b);
    for (size_t i = 0; i < std::size(per_frame); ++i) per_frame[i] = float(a[i] - b[i]) / n;
    mark = dc_prof_count;
    std::memset(sum_ns, 0, sizeof sum_ns);
    sum_total = sum_most = sum_pvr = 0, sum_frames = 0;
    laid_out = false;
}

void dc_prof_draw() {
    if (!perf_on) return;
    PERF_MARK(PM_PROFILER);
    if (!laid_out) lay_out(), laid_out = true;
    pvr_prim(&box_hdr, sizeof box_hdr);
    for (int i = 0; i < npanels; ++i) rectangle(panels[i].x0, panels[i].y0, panels[i].x1, panels[i].y1, 0, 0, 0, 0, PANEL);
    // the frames, oldest first, the wait for the PVR on top of the rest
    const float base = GRAPH_Y + GRAPH_H;
    for (int i = 0; i < HISTORY; ++i) {
        const int at = (history_at + i) % HISTORY;
        const float x = float(GRAPH_X + 2 * i), h = std::min(history[at] * PX_MS, float(GRAPH_H)), g = std::min(history_wait[at] * PX_MS, h);
        if (h - g >= 1) rectangle(x, base - (h - g), x + 2, base, 0, 0, 0, 0, rate_colour(history[at]));
        if (g >= 1) rectangle(x, base - h, x + 2, base - (h - g), 0, 0, 0, 0, BLUE);
    }
    for (int i = 1; i < 3; ++i) {
        const float line = base - float(int(16.67f * PX_MS * float(i)));
        rectangle(GRAPH_X, line, GRAPH_X + 2 * HISTORY, line + 1, 0, 0, 0, 0, 0x90ffffff);
    }
    if (!font) return;
    pvr_prim(&font_hdr, sizeof font_hdr);
    for (int i = 0; i < ntexts; ++i) {
        float x = texts[i].x;
        const float at = texts[i].y;
        for (const char* s = texts[i].s; *s; ++s) {
            if (*s < ' ' || *s > '~') continue;
            const int c = *s - ' ';
            const float w = widths[c];
            if (c)
                rectangle(x, at, x + w, at + FONT_H, char_u[c], char_v[c], char_u[c] + w / 128, char_v[c] + FONT_H / 128.0f,
                          texts[i].argb);
            x += w + 2;
        }
    }
}

void dc_prof_init() {
    pvr_poly_cxt_t cxt;
    const size_t at = (size_t(perfFontDt[9]) + 1) * 32; // the .dt's header
    vram_all = unsigned(pvr_mem_available());
    pvr_poly_cxt_col(&cxt, PVR_LIST_TR_POLY);
    header(&box_hdr, &cxt);
    // 6 KB, taken now: in a race there may be no room left
    font = pvr_mem_malloc(sizeof perfFontDt - at);
    if (font) {
        uint32_t type;
        pvr_txr_load(perfFontDt + at, font, sizeof perfFontDt - at);
        std::memcpy(&type, perfFontDt + 16, 4);
        pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, int(type & 0x7e000000u), 128, 128, font, PVR_FILTER_NONE);
        cxt.txr.env = PVR_TXRENV_MODULATEALPHA;
        header(&font_hdr, &cxt);
    }
    for (int i = 0, x = 1, v = 1; i < 95; ++i) {
        if (x + widths[i] + 1 > 128) x = 1, v += FONT_H + 1;
        char_u[i] = float(x) / 128, char_v[i] = float(v) / 128;
        x += widths[i] + 1;
    }
    const char* on = std::getenv("GT3R_PROF");
    shown = on && *on == '1';
    vblank_handler_add(watch, nullptr);
}
