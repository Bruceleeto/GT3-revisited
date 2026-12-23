#include "audio/sound_banks.h"

#include "platform/dc_mimic.h"
#include "vfs/vfs.h"

#if defined(_arch_dreamcast) || defined(GT3R_AICA)
#include "platform/dc/dc_sound.h"
#endif

namespace gt3r::sound {

namespace {

template <class B> std::shared_ptr<B> load(const Vfs& vfs, const std::string& path) {
#if defined(_arch_dreamcast) || defined(GT3R_AICA)
    Bytes head;
    const std::shared_ptr<const Bytes> data = dc_sound::load_bank(path, head);
    if (!data) return nullptr;
    auto bank = std::make_shared<B>(B::parse(head));
    bank->adpcm = data;
    return bank;
#else
    if (platform::dc_paths()) return nullptr; // (Linux as the Dreamcast: silent, and not its memory)
    const std::optional<Bytes> file = vfs.read(path);
    return file ? std::make_shared<B>(B::parse(*file)) : nullptr;
#endif
}

} // namespace

std::shared_ptr<InstBank> load_inst_bank(const Vfs& vfs, const std::string& path) { return load<InstBank>(vfs, path); }
std::shared_ptr<EngineBank> load_engine_bank(const Vfs& vfs, const std::string& path) { return load<EngineBank>(vfs, path); }

} // namespace gt3r::sound
