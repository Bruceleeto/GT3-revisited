#pragma once

// The race's 3D as a scene for a machine without SDL_GPU (the Dreamcast draws it: src/platform/dc/dc_race_view.cpp):
// the course, the camera and the cars as the race screen sees them this frame. The same scene is what a comparison run
// writes beside its shot (RaceScreen::write_shot_scene, tools/compare_frames.sh).

#include "platform/dc/dc_render.h" // (its plain structs: the light, the cars' places)

#include <string>
#include <vector>

namespace gt3r::platform {

struct RaceViewCar {
    std::string model;        // cars/day/<model>
    float pos[3];             // world
    float quat[4];            // w x y z (world = q car)
    dc_placed at;             // its body, wheels, light and shadows (`model` left to the drawing)
};

struct RaceView {
    std::string course;       // its label (courses/<label>)
    float eye[3];
    float view[9];            // the view's rows: right, up, back (world)
    float fovy, aspect;       // radians; width over height with the pixel aspect
    float rect[4];            // where on the 640 x 480 screen: x y w h
    dc_env env;               // the course's fog, light and shadow colour
    std::vector<RaceViewCar> cars; // the player's first
};

// Draws `v` under this frame's 2D; false when this machine has no such drawing (the PC: it has SDL_GPU).
bool draw_race_view(const RaceView& v) __attribute__((weak));

} // namespace gt3r::platform
