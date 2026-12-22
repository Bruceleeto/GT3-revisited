#pragma once

// A file's decoded images for the Dreamcast, converted offline (gt3tool dc-images, make assets) so that it never decodes
// them through GsMemory: pc/dc/img/<vfs path>.dci, one per menu file.
//
//   "DCI2"  u32 count
//   count x { u16 width, u16 height, u32 kind, u32 bytes, bytes of data, padded to 4 }
//     kind 0: width * height u16 ARGB4444 (small images); 1: pvrtex's .dt (VQ, twiddled) of the image padded to a power
//     of two (the image at its top left); 2: the same data as image u32 <index> (an earlier one); width 0: an image
//     that did not decode

#include "base/bytes.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gt3r::dc_images {

enum Kind : u32 { kArgb4444 = 0, kDt = 1, kSame = 2 };

struct Image {
    u32 width = 0, height = 0;
    Kind kind = kArgb4444; // (never kSame: read gives the earlier image's kind and data)
    std::shared_ptr<const Bytes> data; // null if the image failed to decode
};

// RGBA8 (bytes R G B A in memory) -> ARGB4444, rounded.
std::vector<u16> to_argb4444(const std::vector<u32>& rgba);
// (images with the same data pointer stored once)
Bytes write(const std::vector<Image>& images);
// From the file, image by image (no copy of the whole file in memory).
std::optional<std::vector<Image>> read_file(const std::string& path);
// The converted file of a volume path (lower case), under `root` (the Dreamcast: /pc/dc/img/).
std::string path_for(const std::string& root, const std::string& vfs_path);

} // namespace gt3r::dc_images
