// The Dreamcast build has no mods, texture packs, custom paints or the player's own music (Makefile DC_PC_ONLY): what
// the game still names of them is here, finding none.
#include "audio/audio_engine.h"
#include "audio/music_file.h"
#include "formats/course/course_glb.h"
#include "formats/course/road_glb.h"
#include "formats/pcsx2_textures.h"
#include "formats/texture_pack.h"
#include "game/data/mod_cars.h"
#include "game/data/mod_events.h"
#include "game/livery_package.h"
#include "race/custom_music.h"
#include "race/custom_paints.h"
#include "vfs/mod_archive.h"
#include "vfs/mod_manifest.h"
#include "vfs/mod_wheels.h"

namespace gt3r {

namespace course {
std::array<Bytes, kSlotCount> course_sections_from_glb(ByteSpan, const std::vector<int>&, std::array<scene::Model, kSlotCount>*,
                                                       ByteSpan) {
    throw FormatError("no glTF courses on the Dreamcast");
}
RoadMesh gtrw_road_mesh(ByteSpan) { return {}; }
Bytes gtrw_with_road_mesh(ByteSpan gtrw, const RoadMesh&) { return Bytes(gtrw.begin(), gtrw.end()); }
} // namespace course

namespace data {
void load_mod_car_files(CarDatabase&, const std::vector<std::string>&, const std::string&, const text::JisTable*) {}
void load_mod_event_files(CarDatabase&, const std::vector<std::string>&, const std::string&) {}
void load_mod_maker_file(CarDatabase&, const std::string&, const std::string&, const text::JisTable*) {}
void settle_mod_car_makers(CarDatabase&) {}
} // namespace data

void delete_removed_mods(const std::string&) {}
std::string disc_rim(const std::string& rim) { return rim; }
ModWheelDef load_mod_wheel(const std::string&, const std::string&, const std::string&) { throw FormatError("no mods"); }
namespace vfs {
StructuralModManifest structural_mod_manifest(const std::vector<ModInfo>&) { return {}; }
} // namespace vfs
namespace game {
std::string downloaded_livery_id(const std::string&) { return {}; }
} // namespace game

MusicFileType music_file_type(std::string_view) { return {}; }
std::unique_ptr<MusicStream> open_music_file(const std::string&, bool) { return nullptr; }
std::unique_ptr<MusicStream> open_ads_music(AdsStream::ReadFn) { return nullptr; }
std::unique_ptr<MusicStream> open_music_reader(u64, MusicReadFn, MusicFileType, bool) { return nullptr; }

namespace race {
std::shared_ptr<const CustomPaints> custom_paints() { return nullptr; }
std::shared_ptr<CustomPaints> load_custom_paints(const Vfs&) { return nullptr; }
void set_custom_paints(std::shared_ptr<const CustomPaints>) {}
const std::vector<CustomPaint>& CustomPaints::of(const std::string&) const {
    static const std::vector<CustomPaint> none;
    return none;
}
const CustomPaint* CustomPaints::at(const std::string&, int) const { return nullptr; }
int CustomPaints::index_of_livery(const std::string&, const std::string&) const { return -1; }
std::string livery_id_for_hash(const std::string&) { return {}; }
int received_paint(const std::string&, u32, int, const std::string&) { return -1; }

u64 custom_song_id(std::string_view, u64) { return 0; }
std::string menu_ascii(std::string_view utf8) { return std::string(utf8); }
std::string_view music_source_name(MusicSource) { return "original"; }
MusicSource parse_music_source(std::string_view) { return MusicSource::Original; }
bool pick_custom(bool, size_t, size_t, bool, bool, bool, double) { return false; }
MusicLibrary::~MusicLibrary() = default;
bool MusicLibrary::set_folder(std::string) { return false; }
void MusicLibrary::rescan() {}
bool MusicLibrary::poll() { return false; }
void MusicLibrary::cancel() {}
void MusicLibrary::set_disc_songs(std::string, std::vector<StreamOpener>) {}
float MusicLibrary::gain(const CustomSong&) const { return 1; }
void MusicLibrary::want_measured(u64) {}
void MusicLibrary::racing() {}
const CustomSong* MusicLibrary::find(u64) const { return nullptr; }
const CustomSong* MusicLibrary::find_path(const std::string&) const { return nullptr; }
void MusicLibrary::save_playlist() const {}
} // namespace race

namespace texture_pack {
std::shared_ptr<const Pack> current_pack() { return nullptr; }
void set_pack(std::shared_ptr<const Pack>) {}
u64 key_of(u32, u32, const u32*) { return 0; }
bool Pack::add_file(u64, std::string, std::string, size_t) { return false; }
bool Pack::add_pcsx2_file(std::string, std::string, std::string, size_t) { return false; }
std::shared_ptr<const Image> Pack::find(u64) const { return nullptr; }
std::vector<std::pair<u64, std::string>> pictures_in(const std::string&) { return {}; }
std::vector<std::pair<std::string, std::string>> pcsx2_pictures_in(const std::string&) { return {}; }
bool replace_decoded(ByteSpan, size_t, Tex1::Image&) { return false; }
std::shared_ptr<const Image> replacement_for_set(const Pack&, const Tex1&, size_t, const GsMemory*, const u32*, u64,
                                                const Tex0*) {
    return nullptr;
}
std::optional<Image> replacement(ByteSpan, size_t, const Tex1::Region&) { return std::nullopt; }
} // namespace texture_pack

} // namespace gt3r
