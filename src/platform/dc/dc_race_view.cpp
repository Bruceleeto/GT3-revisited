// The race's 3D on the Dreamcast (platform/race_view.h): the race screen's scene drawn by dc_render.cpp from the
// converted course and cars (pc/dc/crs/<course>.dcm, pc/dc/car/<model>.dcm), loaded when first seen. The SDL layer
// (sdl_dc.cpp) calls dc_race_view_list for each of the frame's lists, before its 2D.

#include "platform/race_view.h"

#include "platform/dc/dc_prof.h"
#include "platform/dc/dc_render.h"
#include "platform/dc_mimic.h"

#include <SDL3/SDL_render.h>

#include <dc/pvr.h>

#include <cmath>
#include <cstdio>
#include <map>
#include <string>

namespace {

std::string g_course_label;
dc_course* g_course = nullptr;
std::map<std::string, dc_course*> g_cars;
bool g_ready, g_pending;
dc_cam g_cam;
dc_placed g_placed[16];
dc_env g_env;
int g_n;
dc_stats g_stats;

dc_course* car_model(const std::string& model) {
    auto [it, fresh] = g_cars.emplace(model, nullptr);
    if (fresh) {
        const std::string path = gt3r::platform::dc_root() + "car/" + model + ".dcm";
        if (!(it->second = dc_car_load(path.c_str()))) std::printf("race view: %s not loaded\n", path.c_str());
    }
    return it->second;
}

} // namespace

namespace gt3r::platform {

bool draw_race_view(const RaceView& v) {
    if (!g_ready) dc_render_setup(), g_ready = true;
    if (v.course != g_course_label) {
        dc_course_free(g_course);
        g_course = nullptr;
        g_course_label = v.course;
        const std::string path = dc_root() + "crs/" + v.course + ".dcm";
        if (!(g_course = dc_course_load(path.c_str()))) std::printf("race view: %s not loaded\n", path.c_str());
    }
    // the view's rectangle on the screen (the renderer's logical units to its pixels)
    float x0, y0, x1, y1;
    SDL_RenderCoordinatesToWindow(nullptr, v.rect[0], v.rect[1], &x0, &y0);
    SDL_RenderCoordinatesToWindow(nullptr, v.rect[0] + v.rect[2], v.rect[1] + v.rect[3], &x1, &y1);
    const float w = x1 - x0, h = y1 - y0;
    if (w <= 1 || h <= 1) return false;
    const float t = std::tan(v.fovy * 0.5f);
    const float focal = h * 0.5f / t, focal_x = w * 0.5f / (t * v.aspect);
    for (int k = 0; k < 3; ++k) {
        g_cam.eye[k] = v.eye[k];
        g_cam.r[k] = v.view[k] * (focal_x / focal);
        g_cam.u[k] = v.view[3 + k];
        g_cam.f[k] = -v.view[6 + k];
    }
    g_cam.focal = focal;
    g_cam.cx = x0 + w * 0.5f, g_cam.cy = y0 + h * 0.5f;
    g_env = v.env;
    g_n = 0;
    for (const RaceViewCar& c : v.cars) {
        if (g_n == 16) break;
        dc_placed& p = g_placed[g_n++];
        p = c.at;
        p.model = car_model(c.model);
    }
    g_pending = true;
    return true;
}

void dc_release_drawn() {
    g_pending = false, g_n = 0;
    dc_course_free(g_course);
    g_course = nullptr, g_course_label.clear();
    for (auto& [model, car] : g_cars) dc_course_free(car);
    g_cars.clear();
}

} // namespace gt3r::platform

// This frame's race view into one of its lists (sdl_dc.cpp; the TR list before the 2D). Nothing when the race screen
// drew none this frame.
extern "C" void dc_race_view_list(int pvr_list) {
    if (!g_pending) return;
    dc_render_list(g_course, g_placed, g_n, &g_cam, &g_env, pvr_list, &g_stats);
}

extern "C" void dc_race_view_done(void) {
    if (!g_pending) return;
    g_pending = false;
    dc_prof_counts& k = dc_prof_count;
    k.verts_3d += g_stats.verts, k.verts_fast += g_stats.fast, k.points += g_stats.points, k.strips += g_stats.strips, k.groups += g_stats.groups;
}
