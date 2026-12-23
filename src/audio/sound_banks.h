#pragma once

// The disc's sound banks, read and parsed. On the Dreamcast the converted ones (formats/dc/dc_sound.h), their sounds in the
// AICA's RAM and shared while anyone has them.

#include "formats/sound/engn.h"
#include "formats/sound/inst.h"

#include <memory>
#include <string>

namespace gt3r {
class Vfs;
}

namespace gt3r::sound {

// nullptr when the file is missing; throws when it is bad.
std::shared_ptr<InstBank> load_inst_bank(const Vfs& vfs, const std::string& path);
std::shared_ptr<EngineBank> load_engine_bank(const Vfs& vfs, const std::string& path);

} // namespace gt3r::sound
