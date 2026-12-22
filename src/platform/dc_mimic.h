#pragma once

// The Dreamcast's limits on Linux (GT3R_DC=1, with --no-gpu): the game takes the Dreamcast's paths (menu images from
// pc/dc/img, the race through platform/race_view.h with nothing drawn) and its heap is capped at what the Dreamcast has
// (GT3R_DC_HEAP_MB, default 20: 32 MB less the code), every allocation of 256 KB or more logged with its caller, so
// running out of memory shows here, in seconds, with a backtrace. Always on in the Dreamcast build.

#include <string>

namespace gt3r::platform {

bool dc_paths();
// The converted files' folder (make assets: pc/dc/): /pc/dc/ on the Dreamcast, GT3R_DC_ROOT or pc/dc/ on Linux.
std::string dc_root();
// Where the converted menu images are (formats/dc/dc_images.h).
inline std::string dc_image_root() { return dc_root() + "img/"; }
// Linux with GT3R_DC: the heap in use and its live blocks of 64 KB or more with their callers, to stderr, at the frame
// GT3R_DC_DUMP_FRAME (App::iterate calls it each frame).
void dc_heap_report(int frame);

} // namespace gt3r::platform
