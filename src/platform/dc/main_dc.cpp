// The Dreamcast build's entry point, for now a headless race: the files make assets extracted, read as /pc through
// dcload, a 6-car race of GT3's physics and the time each race step takes. No picture, no sound.
//   gt3r.elf [pc dir] [event] [steps]     (defaults: /pc, the arcade's first event, 1800 steps)

#include "base/log.h"
#include "disc/core_image.h"
#include "disc/volume.h"
#include "game/data/car_database.h"
#include "race/backend.h"
#include "race/exact_field.h"
#include "race/field.h"
#include "sim/exact/program_data.h"
#include "sim/exact/race.h"
#include "sim/exact/race_record.h"
#include "vfs/vfs.h"

#include <chrono>
#include <cstdio>
#include <exception>
#include <memory>
#include <string>

using namespace gt3r;
namespace ex = gt3r::sim::exact;

// make dcsim's report of what holds the memory (src/platform/dcsim/dcsim.c); none on the Dreamcast.
extern "C" void dcsim_report(const char* why) __attribute__((weak));

namespace {

int run(const std::string& dir, const std::string& event, int steps) {
    std::unique_ptr<Volume> vol = Volume::open_folder(dir);
    Vfs vfs(vol.get());
    data::CarDatabase db;
    if (!db.load(vfs)) return std::printf("no car database\n"), 1;
    std::shared_ptr<const ex::ProgramData> program;
    {
        const std::optional<Bytes> core = vol->read_program(); // (freed once decoded)
        if (!core) return std::printf("no CORE.GT3\n"), 1;
        program = std::make_shared<const ex::ProgramData>(ex::ProgramData::load(CoreImage::decode(*core)));
    }

    const data::Event* ev = db.event(event);
    if (!ev || ev->entries.empty()) return std::printf("no event %s\n", event.c_str()), 1;
    const std::string course_path = course_file_path(vfs, ev->course);
    std::optional<Bytes> read = course_path.empty() ? std::nullopt : vfs.read(course_path);
    if (!read) return std::printf("no course %s\n", ev->course.c_str()), 1;
    const auto course = std::make_shared<const Bytes>(std::move(*read)); // (one copy, shared with the race)
    read.reset();
    std::unique_ptr<race::RaceTrack> track = race::make_track(vfs, *course, ev->course);

    race::FieldConfig cfg;
    cfg.event = event;
    for (size_t k = 0; k < 5; ++k) cfg.opponents.push_back(ev->entries[k % ev->entries.size()]);
    cfg.max_opponents = 5;
    race::ExactFieldOptions o;
    o.data = program;
    o.course_file = course;
    o.course = ev->course;
    o.laps = ev->laps;
    o.player.car = {ev->entries.front()};
    cfg.exact = o;
    std::string err;
    std::unique_ptr<race::RaceField> field = race::RaceField::create(*track, db, cfg, &err);
    if (!field) return std::printf("no race: %s\n", err.c_str()), 1;
    std::printf("race: %s on %s, %zu cars\n", event.c_str(), ev->course.c_str(), size_t(race::exact_race_of(*field)->size()));

    using clock = std::chrono::steady_clock;
    double worst = 0, total = 0;
    for (int k = 0; k < steps; ++k) {
        const auto t0 = clock::now();
        field->player().step(sim::ControlInputs{}, 1.0 / 60.0);
        const double us = std::chrono::duration<double, std::micro>(clock::now() - t0).count();
        total += us, worst = us > worst ? us : worst;
        if (k == 0 && dcsim_report) dcsim_report("racing");
        if ((k + 1) % 600 == 0) std::printf("step %d: %.0f us on average, worst %.0f\n", k + 1, total / (k + 1), worst);
    }
    // The same on every machine when the physics is: compare with the PC's.
    std::printf("race hash after %d steps: %016llx\n", steps, (unsigned long long)ex::race_hash(*race::exact_race_of(*field)));
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "/pc";
    const std::string event = argc > 2 ? argv[2] : "AECT0001";
    const int steps = argc > 3 ? std::atoi(argv[3]) : 1800;
    try {
        return run(dir, event, steps);
    } catch (const std::exception& e) {
        std::printf("error: %s\n", e.what());
        return 1;
    }
}
