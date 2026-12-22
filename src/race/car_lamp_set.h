#pragma once

// A car's lamp records (the car file's GTCI block): what the lamp glows draw (race/lamp_glows.h)
// and what a mod car's [lamps] edits (race/car_lamp_list.h). Data only.

#include "base/bytes.h"
#include "render/math3d.h"

#include <array>
#include <vector>

namespace gt3r::race {

struct CarLampRecord {
    render::Vec3 xaxis, view_axis, pos, test;
    float a = 0, b = 0;
    std::array<float, 3> rgb{};
    int exponent = 0;
    bool fade = false; // brake list: scaled by k/4
    bool glow = false; // tail list: drawn with the glow too, not the halo only (a mod car's [lamps] `glow 1`; never on the disc)
};
struct CarLampSet {
    std::vector<CarLampRecord> head, tail, brake;
    // `gtci` = the car file's GTCI block.
    static CarLampSet parse(ByteSpan gtci);
    bool empty() const { return head.empty() && tail.empty() && brake.empty(); }
};

} // namespace gt3r::race
