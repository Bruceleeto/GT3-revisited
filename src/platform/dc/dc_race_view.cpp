// The race's 3D on the Dreamcast (platform/race_view.h): the race screen's scene drawn by dc_render.cpp from the
// converted course and cars (pc/dc/crs/<course>.dcm, pc/dc/car/<model>.dcm), loaded when first seen. The SDL layer
// (sdl_dc.cpp) calls dc_race_view_list for each of the frame's lists, before its 2D.

#include "platform/race_view.h"

#include "platform/dc/dc_render.h"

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
int g_n;

dc_course* car_model(const std::string& model) {
    auto [it, fresh] = g_cars.emplace(model, nullptr);
    if (fresh) {
        const std::string path = "/pc/dc/car/" + model + ".dcm";
        if (!(it->second = dc_course_load(path.c_str()))) std::printf("race view: %s not loaded\n", path.c_str());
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
        const std::string path = "/pc/dc/crs/" + v.course + ".dcm";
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
    g_n = 0;
    for (const RaceViewCar& c : v.cars) {
        if (g_n == 16) break;
        const float qw = c.quat[0], qx = c.quat[1], qy = c.quat[2], qz = c.quat[3];
        dc_placed& p = g_placed[g_n++];
        p.model = car_model(c.model);
        for (int k = 0; k < 3; ++k) p.pos[k] = c.pos[k];
        const float rot[9] = {1 - 2 * (qy * qy + qz * qz), 2 * (qx * qy - qw * qz),     2 * (qx * qz + qw * qy),
                              2 * (qx * qy + qw * qz),     1 - 2 * (qx * qx + qz * qz), 2 * (qy * qz - qw * qx),
                              2 * (qx * qz - qw * qy),     2 * (qy * qz + qw * qx),     1 - 2 * (qx * qx + qy * qy)};
        for (int k = 0; k < 9; ++k) p.rot[k] = rot[k];
    }
    g_pending = true;
    return true;
}

} // namespace gt3r::platform

// This frame's race view into one of its lists (sdl_dc.cpp; the TR list before the 2D). Nothing when the race screen
// drew none this frame.
extern "C" void dc_race_view_list(int pvr_list) {
    if (!g_pending) return;
    dc_render_list(g_course, g_placed, g_n, &g_cam, pvr_list, nullptr);
}

extern "C" void dc_race_view_done(void) { g_pending = false; }
