// CarDatabase::keep_cars: a race's cars built from the cut database are the same, byte for byte, as from the whole one.
#include "disc/disc.h"
#include "formats/db/gt_db.h"
#include "game/data/car_database.h"
#include "race/exact_setup.h"
#include "race/pool_draw.h"
#include "sim/exact/params_build.h"
#include "test_framework.h"
#include "vfs/vfs.h"

using namespace gt3r;

TEST(keep_cars_disc_same_builds) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Vfs vfs(&disc->volume());
    data::CarDatabase full, cut;
    CHECK(full.load(vfs) && cut.load(vfs));
    const auto program = race::exact_program_data(vfs);
    CHECK(program != nullptr);
    if (!program) return;
    int events = 0, builds = 0;
    for (size_t k = 0; k < full.events().size(); k += 45) { // events across the table, each a cut of its own
        const data::Event& ev = full.events()[k];
        std::vector<std::string> labels = race::event_pool(full, ev);
        labels.push_back("ni0137"), labels.push_back(full.cars()[k % full.cars().size()].label);
        for (const data::CarVariant& a : full.arcade_cars())
            if (a.car == labels.back()) labels.push_back(a.label);
        std::vector<u64> cars;
        for (const std::string& l : labels)
            if (const std::string b = race::exact_base_car(full, l); !b.empty()) cars.push_back(db::id_hash(b));
        CHECK(cut.load(vfs));
        CHECK(cut.has_every_car());
        cut.keep_cars(cars, {});
        CHECK(!cut.has_every_car() && cut.has_cars(cars, {}));
        CHECK(cut.cars().size() == full.cars().size() && cut.events().size() == full.events().size());
        for (size_t i = 0; i < full.cars().size(); ++i)
            CHECK(cut.cars()[i].label == full.cars()[i].label && cut.model_of(cut.cars()[i]) == full.model_of(full.cars()[i]));
        CHECK(race::event_pool(cut, cut.events()[k]) == race::event_pool(full, ev));
        ++events;
        for (const std::string& l : labels) {
            const auto a = race::exact_equipment(full, race::ExactCarSource{l}, nullptr);
            const auto b = race::exact_equipment(cut, race::ExactCarSource{l}, nullptr);
            CHECK(a.has_value() == b.has_value());
            if (!a || !b) continue;
            CHECK(a->car == b->car && a->part == b->part && a->setting == b->setting);
            for (u8 category : {u8(0), u8(1), u8(2)}) { // dry, wet and dirt tyres
                sim::exact::Equipment ea = *a, eb = *b;
                CHECK(sim::exact::course_tires(full, ea, category) == sim::exact::course_tires(cut, eb, category));
                CHECK(ea.part == eb.part);
                sim::exact::Spec sa{}, sb{};
                sim::exact::build_spec(full, *program, ea, 0, category, false, sa);
                sim::exact::build_spec(cut, *program, eb, 0, category, false, sb);
                CHECK(sa == sb);
                ++builds;
            }
        }
    }
    std::printf("  %d events, %d builds\n", events, builds);
    CHECK(builds > 100);
}
