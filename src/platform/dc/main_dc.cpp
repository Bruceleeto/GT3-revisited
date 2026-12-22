// The Dreamcast build's entry point, for now a race test: the files make assets extracted, read as /pc through dcload,
// a 6-car race of GT3's physics, the player's car driven by its AI, and the course and the cars drawn behind it
// (pc/dc/crs/<course>.dcm and pc/dc/car/<model>.dcm, src/platform/dc/dc_render.cpp; headless when the course is not
// there). The race step's and the frame's times. No sound.
//   gt3r.elf [pc dir] [event] [steps]     (defaults: /pc, the arcade's first event, 1800 steps)
// With <pc dir>/shots/frames.txt (tools/compare_frames.sh): no race; the scenes the PC wrote for those steps
// (shots/pc_<step>.png.txt: its camera and cars) drawn and saved as shots/dc_<step>.ppm.

#include "platform/dc/dc_render.h"

#include "base/file.h"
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
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <exception>
#include <fstream>
#include <map>
#include <sstream>
#include <memory>
#include <string>
#include <vector>

using namespace gt3r;
namespace ex = gt3r::sim::exact;

// make dcsim's report of what holds the memory (src/platform/dcsim/dcsim.c); none on the Dreamcast.
extern "C" void dcsim_report(const char* why) __attribute__((weak));

namespace {

// A car's state as the renderer places it, its wheels straight and its light a plain one from above.
dc_placed place(const dc_course* model, const sim::VehicleState& s) {
    const sim::Quat& q = s.orientation;
    dc_placed p{};
    p.model = model;
    const float m[12] = {1 - 2 * (q.y * q.y + q.z * q.z), 2 * (q.x * q.y - q.w * q.z), 2 * (q.x * q.z + q.w * q.y), s.position.x,
                         2 * (q.x * q.y + q.w * q.z), 1 - 2 * (q.x * q.x + q.z * q.z), 2 * (q.y * q.z - q.w * q.x), s.position.y,
                         2 * (q.x * q.z - q.w * q.y), 2 * (q.y * q.z + q.w * q.x), 1 - 2 * (q.x * q.x + q.y * q.y), s.position.z};
    std::memcpy(p.body, m, sizeof m);
    for (int i = 0; i < 4; ++i) std::memcpy(p.wheel[i], m, sizeof m), std::memcpy(p.hub[i], m, sizeof m), std::memcpy(p.band[i], m, sizeof m);
    p.nshadow = -1;
    p.lights.n = 1, p.lights.dir[0][1] = 1;
    for (int k = 0; k < 3; ++k) p.lights.ambient[k] = p.lights.diffuse[0][k] = 0.5f;
    return p;
}

// Words in hex as RaceScreen::write_shot_scene has them.
void read_words(std::istream& in, void* to, size_t bytes) {
    for (size_t i = 0; i < bytes; i += 4) in >> std::hex >> *reinterpret_cast<u32*>(static_cast<u8*>(to) + i);
}

int run(const std::string& dir, const std::string& event, int steps) {
    const auto t_start = std::chrono::steady_clock::now();
    auto mark = [&](const char* what) {
        std::printf("load %6.0f ms: %s\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_start).count(),
                    what);
    };
    std::unique_ptr<Volume> vol = Volume::open_folder(dir);
    mark("file list");
    Vfs vfs(vol.get());
    data::CarDatabase db;
    if (!db.load(vfs)) return std::printf("no car database\n"), 1;
    mark("car database");
    std::shared_ptr<const ex::ProgramData> program;
    // CORE.GT3's tables as make assets found them (pc/dc/program.bin), else found here: seconds on the SH-4
    if (std::optional<Bytes> saved = read_host_file(dir + "/dc/program.bin"))
        if (std::optional<ex::ProgramData> d = ex::ProgramData::restore(*saved)) program = std::make_shared<const ex::ProgramData>(std::move(*d));
    if (!program) {
        const std::optional<Bytes> core = vol->read_program(); // (freed once decoded)
        if (!core) return std::printf("no CORE.GT3\n"), 1;
        mark("CORE.GT3 read");
        program = std::make_shared<const ex::ProgramData>(ex::ProgramData::load(CoreImage::decode(*core)));
    }
    mark("CORE.GT3 decoded");

    const data::Event* ev = db.event(event);
    if (!ev || ev->entries.empty()) return std::printf("no event %s\n", event.c_str()), 1;
    const std::string course_path = course_file_path(vfs, ev->course);
    std::optional<Bytes> read = course_path.empty() ? std::nullopt : vfs.read(course_path);
    if (!read) return std::printf("no course %s\n", ev->course.c_str()), 1;
    const auto course = std::make_shared<const Bytes>(std::move(*read)); // (one copy, shared with the race)
    read.reset();
    mark("course file");
    std::unique_ptr<race::RaceTrack> track = race::make_track(vfs, *course, ev->course);
    mark("track");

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
    mark("race field");
    std::printf("race: %s on %s, %zu cars\n", event.c_str(), ev->course.c_str(), size_t(race::exact_race_of(*field)->size()));

    if (!field->player().ai_take_over()) std::printf("the player's car stays on the grid (no AI take-over)\n");

    // The course drawn, when it was converted (make assets) and the PVR starts.
    dc_course* drawn = nullptr;
    if (dc_render_init() == 0) {
        const std::string dcm = dir + "/dc/crs/" + ev->course + ".dcm";
        if (!(drawn = dc_course_load(dcm.c_str()))) std::printf("%s: not loaded, headless\n", dcm.c_str());
    }
    mark("course drawn (.dcm)");
    // The field's cars, each model once: the player's first (its textures first into VRAM), then the opponents'.
    std::map<std::string, dc_course*> car_models;
    std::vector<const dc_course*> opponent_model;
    auto car_model = [&](const std::string& model) -> const dc_course* {
        if (!drawn || model.empty()) return nullptr;
        auto [it, fresh] = car_models.emplace(model, nullptr);
        if (fresh) {
            const std::string dcm = dir + "/dc/car/" + model + ".dcm";
            if (!(it->second = dc_course_load(dcm.c_str()))) std::printf("%s: not loaded\n", dcm.c_str());
        }
        return it->second;
    };
    // The PC's scenes, when asked for: drawn as the PC saw them, then saved.
    if (std::ifstream list(dir + "/shots/frames.txt"); drawn && list) {
        std::string course = ev->course;
        for (int frame; list >> frame;) {
            char name[64];
            std::snprintf(name, sizeof name, "/shots/pc_%04d.png.txt", frame);
            std::ifstream in(dir + name);
            if (!in) {
                std::printf("%s%s: none\n", dir.c_str(), name);
                continue;
            }
            dc_cam cam{};
            float view[9]{}, fovy = 0.8f, aspect = 4.0f / 3.0f;
            dc_placed cars[8];
            dc_env env{};
            env.fog_b = 1;
            int n = 0;
            for (std::string line; std::getline(in, line);) {
                std::istringstream l(line);
                std::string key;
                l >> key;
                if (key == "course") {
                    std::string c;
                    l >> c;
                    if (c != course) { // (the PC's pick: an arcade event's course is the player's)
                        const std::string dcm = dir + "/dc/crs/" + c + ".dcm";
                        dc_course_free(drawn); // (first: its RAM and VRAM)
                        if (!(drawn = dc_course_load(dcm.c_str()))) std::printf("%s: not loaded\n", dcm.c_str());
                        course = c;
                    }
                } else if (key == "eye") l >> cam.eye[0] >> cam.eye[1] >> cam.eye[2];
                else if (key == "view")
                    for (float& x : view) l >> x;
                else if (key == "fovy") l >> fovy >> aspect;
                else if (key == "env") read_words(l, &env, sizeof env);
                else if (key == "at" && n) read_words(l, cars[n - 1].body, sizeof cars[0].shadow + offsetof(dc_placed, shadow) - offsetof(dc_placed, body));
                else if (key == "car" && n < 8) {
                    std::string model;
                    sim::VehicleState s;
                    l >> model >> s.position.x >> s.position.y >> s.position.z >> s.orientation.w >> s.orientation.x >>
                        s.orientation.y >> s.orientation.z;
                    cars[n++] = place(car_model(model), s);
                }
            }
            // view rows: right, up, back; the PC's frame x wider than 4:3 per its aspect
            if (!drawn) break;
            const float xs = (4.0f / 3.0f) / aspect;
            for (int j = 0; j < 3; ++j) cam.r[j] = view[j] * xs, cam.u[j] = view[3 + j], cam.f[j] = -view[6 + j];
            cam.focal = 240.0f / std::tan(fovy * 0.5f);
            dc_stats stats{};
            for (int k = 0; k < 3; ++k) dc_render_frame(drawn, cars, n, &cam, &env, &stats); // (shown before it is read)
            std::snprintf(name, sizeof name, "/shots/dc_%04d.ppm", frame);
            std::printf(dc_render_shot((dir + name).c_str()) ? "shot: cannot write %s%s\n" : "shot: %s%s\n", dir.c_str(), name);
        }
        for (auto& [model, m] : car_models) dc_course_free(m);
        dc_course_free(drawn);
        return 0;
    }
    std::string player_model;
    if (const data::CarVariant* v = db.variant(ev->entries.front()))
        if (const data::Car* c = db.car(v->car)) player_model = db.model_of(*c);
    const dc_course* player_car = car_model(player_model);
    for (int i = 0; i < field->opponents(); ++i) opponent_model.push_back(car_model(field->opponent_model(i)));
    mark("cars drawn (.dcm)");

    using clock = std::chrono::steady_clock;
    double worst = 0, total = 0, frame_total = 0, frame_worst = 0;
    dc_stats stats{};
    for (int k = 0; k < steps; ++k) {
        const auto t0 = clock::now();
        field->player().step(sim::ControlInputs{}, 1.0 / 60.0);
        const auto t1 = clock::now();
        const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
        total += us, worst = us > worst ? us : worst;
        if (drawn) {
            dc_placed cars[8];
            int n = 0;
            cars[n++] = place(player_car, field->player().state());
            for (int i = 0; i < field->opponents() && n < 8; ++i) cars[n++] = place(opponent_model[size_t(i)], field->opponent_state(i));
            dc_cam cam;
            const float* m = cars[0].body;
            const float pos[3] = {m[3], m[7], m[11]}, rot[9] = {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]};
            dc_chase_cam(pos, rot, &cam);
            dc_render_frame(drawn, cars, n, &cam, nullptr, &stats);
            const double ms = std::chrono::duration<double, std::milli>(clock::now() - t1).count();
            frame_total += ms, frame_worst = ms > frame_worst ? ms : frame_worst;
        }
        if (k == 0 && dcsim_report) dcsim_report("racing");
        if ((k + 1) % 600 == 0) {
            std::printf("step %d: %.0f us on average, worst %.0f\n", k + 1, total / (k + 1), worst);
            if (drawn)
                std::printf("  frame (CPU, with the wait for the PVR): %.1f ms on average, worst %.1f; now %u groups, %u strips, "
                            "%u vertices; textures %u KB in VRAM, %u not\n",
                            frame_total / (k + 1), frame_worst, stats.groups, stats.strips, stats.verts, stats.tex_kb,
                            stats.tex_missing);
        }
    }
    for (auto& [model, m] : car_models) dc_course_free(m);
    dc_course_free(drawn);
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
