// A race car's engine and exhaust come from the parts it races with. A garage car's record (the sheet in use) reaches the
// race as its equipment (menu::race_equipment), and the race adds every entry's sound from that equipment
// (RaceWorld: RaceSound::add_car with the entry's parts): a muffler bought for the car changes the exhaust bank heard,
// a turbo kit the exhaust's "turbo" set, and the engine's bank stays the car's.

#include "test_framework.h"

#include "gt4r/audio/race_sound.h"
#include "gt4r/audio/sound_library.h"
#include "gt4r/audio/render.h"
#include "gt4r/formats/db/car_parts.h"
#include "gt4r/formats/db/specdb.h"
#include "gt4r/menu/game.h"
#include "gt4r/sim/equipment.h"
#include "vfs/vfs.h"

#include <cstdio>
#include <set>

using namespace gt4r;

namespace {

// The car's parts of one table by label ("mu_<car>_b", ...), in label order.
std::vector<db::PartId> parts_of(db::SpecDb& db, const char* table, const std::string& prefix) {
    std::vector<db::PartId> out;
    if (const db::Labels* l = db.labels(table))
        for (const auto& [label, row] : l->entries)
            if (label.starts_with(prefix)) out.push_back(db::part_id(l->table_id, row));
    return out;
}

// A garage with one car whose sheet in use carries `eq`.
menu::GameState garage_of(const std::string& car, const sim::Equipment& eq) {
    menu::GameState g;
    menu::GarageEntry e;
    e.used = true, e.car = car;
    e.record.emplace();
    std::copy(eq.bytes.begin(), eq.bytes.end(), e.record->sheet(0));
    e.record->set_active_sheet(0);
    g.garage = {e};
    return g;
}

// A part fitted on the sheet in use, at its place in the record (as the shop's setParts writes it).
void fit(menu::GameState& g, u32 slot, db::PartId part) {
    sim::Equipment eq;
    u8* sheet = g.garage[0].record->active();
    std::copy_n(sheet, sim::Equipment::kSize, eq.bytes.begin());
    eq.set_part(slot, part);
    std::copy(eq.bytes.begin(), eq.bytes.end(), sheet);
}

} // namespace

TEST(sound_race_fitted_parts_on_disc) {
    Disc* disc = nullptr;
    for (const auto& d : test::reference_discs())
        if (d->info().game == Game::GT4 && d->volume().find("sound/engine/37701")) disc = d;
    if (!disc) SKIP("needs the Gran Turismo 4 disc (GT4R_DISC)");
    gt3r::Vfs vfs(&disc->volume());
    db::SpecDb db([&](const std::string& path) { return vfs.read(path); }, [&](const std::string& dir) { return vfs.list_dir(dir); });
    auto library = std::make_shared<audio::SoundLibrary>(vfs);
    audio::OfflineSound s(false);
    audio::RaceSound sound(vfs, s.mixer(), s.driver(), library, audio::RaceSoundTables::from_core(disc->read_program()));

    // The parts' own rows: the muffler's set (+6, 0..3; 0 without one) and a turbo kit (+9 non-zero).
    const auto muffler_of = [&](db::PartId p) { const ByteSpan r = p == db::kNoPart ? ByteSpan{} : db::part_row(db, p); return r.size() > 6 ? r[6] & 3 : 0; };
    const auto turbo_of = [&](db::PartId p) { const ByteSpan r = db::part_row(db, p); return r.size() > 9 && r[9] != 0; };

    // One car whose stock muffler and the mufflers sold for it name the four sets and that takes a turbo kit (the first such of the database).
    std::string car;
    sim::Equipment stock;
    std::vector<db::PartId> mufflers, turbos;
    for (const auto& c : db.cars()) {
        if (!sim::stock_equipment(db, c.label, stock)) continue;
        mufflers = parts_of(db, "MUFFLER", "mu_" + c.label + "_");
        std::set<int> sets{muffler_of(stock.part(sim::Equipment::Muffler))};
        for (db::PartId m : mufflers) sets.insert(muffler_of(m));
        turbos.clear();
        for (db::PartId t : parts_of(db, "TURBINEKIT", "tk_" + c.label + "_"))
            if (turbo_of(t)) turbos.push_back(t);
        if (sets == std::set<int>{0, 1, 2, 3} && !turbos.empty()) {
            car = c.label;
            break;
        }
    }
    CHECK(!car.empty());
    if (car.empty()) return;
    std::printf("  %s: %zu mufflers, %zu turbo kits\n", car.c_str(), mufflers.size(), turbos.size());

    // The race's sound of a car from the garage record, as RaceWorld adds an entry.
    menu::GameState g = garage_of(car, stock);
    const auto race_files = [&]() -> const audio::CarSoundFiles& {
        const std::optional<sim::Equipment> eq = menu::race_equipment(g, 0);
        CHECK(eq.has_value());
        CHECK(sound.add_car(db, car, eq ? &*eq : nullptr));
        const audio::CarSound& added = sound.car(sound.cars() - 1);
        CHECK(added.engine().loaded() && added.exhaust().loaded());
        return added.files();
    };

    // As sold: the stock parts' files, the same as a car entered without a garage record (an opponent as sold).
    const audio::CarSoundFiles sold = race_files();
    CHECK(sound.add_car(db, car, nullptr));
    CHECK(sound.car(sound.cars() - 1).files().exhaust == sold.exhaust);
    std::printf("  as sold: %s, %s\n", sold.engine.c_str(), sold.exhaust.c_str());

    // Each muffler: its own set's exhaust bank, the engine's bank unchanged.
    CHECK(sold.muffler == muffler_of(stock.part(sim::Equipment::Muffler)) && !sold.turbo);
    std::set<std::string> exhausts{sold.exhaust};
    for (db::PartId m : mufflers) {
        fit(g, sim::Equipment::Muffler, m);
        const audio::CarSoundFiles f = race_files();
        const int want = muffler_of(m);
        std::printf("  %s (set %d): %s\n", db.labels("MUFFLER")->label(db::part_row_id(m))->c_str(), want, f.exhaust.c_str());
        CHECK(f.muffler == want && !f.turbo && f.variant == audio::CarSoundFiles::variant_name(want));
        CHECK(f.engine == sold.engine && f.id == sold.id);
        exhausts.insert(f.exhaust);
    }
    CHECK(exhausts.size() == 4);

    // A turbo kit on the last muffler: the "turbo" set of the same muffler.
    const int last = muffler_of(mufflers.back());
    fit(g, sim::Equipment::TurbineKit, turbos.front());
    const audio::CarSoundFiles boosted = race_files();
    std::printf("  with %s: %s\n", db.labels("TURBINEKIT")->label(db::part_row_id(turbos.front()))->c_str(), boosted.exhaust.c_str());
    CHECK(boosted.turbo && boosted.variant == audio::CarSoundFiles::variant_name(last + 4) && boosted.engine == sold.engine);
    CHECK(!exhausts.contains(boosted.exhaust));
}
