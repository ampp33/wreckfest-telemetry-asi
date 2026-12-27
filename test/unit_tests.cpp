// Real assertion-based tests for the logic that doesn't need Windows APIs
// or a live game -- runs natively on Linux via `ctest`. The LZ4/cars5.ccrs
// pipeline's behavior against an actual save file is covered separately by
// cars5_tuning_test (manual, needs a real file).
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "io/LogTrim.h"
#include "lz4.h"
#include "race/GameMode.h"
#include "race/RaceEmitGate.h"
#include "race/RaceRoster.h"
#include "miniz.h"
#include "replay/ReplayEncode.h"
#include "replay/ReplayRecorder.h"
#include "race/LapSplits.h"
#include "strings/Utf8.h"
#include "tuning/AssemblyTuning.h"
#include "tuning/CarParts.h"
#include "tuning/Lz4Block.h"
#include "tuning/SaveFileTuning.h"
#include "tuning/TuningDisplay.h"
#include "tuning/TuningMerge.h"

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", what);
        ++g_failures;
    }
}

void TestLz4RoundTrip() {
    std::string original =
        "the quick brown fox jumps over the lazy dog, the quick brown fox jumps over the lazy dog";
    std::string compressed(static_cast<size_t>(LZ4_compressBound(static_cast<int>(original.size()))), '\0');
    int compressedSize = LZ4_compress_default(original.data(), compressed.data(),
                                               static_cast<int>(original.size()),
                                               static_cast<int>(compressed.size()));
    Check(compressedSize > 0, "Lz4RoundTrip: compress succeeded");
    compressed.resize(static_cast<size_t>(compressedSize));

    auto decompressed = wreckfest_telemetry::DecompressLz4Chunk(compressed, "");
    Check(decompressed.has_value(), "Lz4RoundTrip: decompress succeeded");
    if (decompressed) {
        Check(*decompressed == original, "Lz4RoundTrip: decompressed bytes match original");
    }
}

void TestLz4RejectsGarbage() {
    auto result = wreckfest_telemetry::DecompressLz4Chunk(std::string("\xff\xff\xff\xff", 4), "");
    Check(!result.has_value(), "Lz4RejectsGarbage: malformed block returns nullopt, not garbage output");
}

// codename/key/preset triples, exactly the grammar _CARS5_PART_PATH_RE
// matches: "data/vehicle/<codename>/part/<key>/<preset>.ve".
void TestExtractCars5Tuning() {
    std::string chunk =
        "junk before data/vehicle/06_american_01/part/gearbox/std.ve more junk "
        "data/vehicle/06_american_01/part/brakes/mrear.ve "
        "data/vehicle/16_race_car/part/suspension/mhard.ve trailing junk";
    auto cars = wreckfest_telemetry::ExtractCars5Tuning({chunk});

    Check(cars.size() == 2, "ExtractCars5Tuning: found both codenames");
    Check(cars["06_american_01"]["gearbox"] == "std", "ExtractCars5Tuning: gearbox parsed");
    Check(cars["06_american_01"]["brakes"] == "mrear", "ExtractCars5Tuning: brakes parsed");
    Check(cars["16_race_car"]["suspension"] == "mhard", "ExtractCars5Tuning: second codename parsed");
}

// "VEHICLE_NAME_<id>_<n>" + length-prefixed display name + length-prefixed
// "<codename>:default..." field.
void TestExtractCars5DisplayNames() {
    auto lenPrefixed = [](const std::string& s) {
        uint32_t len = static_cast<uint32_t>(s.size());
        std::string out(reinterpret_cast<const char*>(&len), 4);
        return out + s;
    };
    std::string chunk = "VEHICLE_NAME_12_3" + lenPrefixed("Supervan") + lenPrefixed("06_supervan:default_x");
    auto names = wreckfest_telemetry::ExtractCars5DisplayNames({chunk});

    Check(names.size() == 1, "ExtractCars5DisplayNames: found one entry");
    Check(names["06_supervan"] == "Supervan", "ExtractCars5DisplayNames: codename maps to display name");
}

void TestFindVehicleNameKey() {
    auto lenPrefixed = [](const std::string& s) {
        uint32_t len = static_cast<uint32_t>(s.size());
        std::string out(reinterpret_cast<const char*>(&len), 4);
        return out + s;
    };
    std::string chunk = "VEHICLE_NAME_12_3" + lenPrefixed("Supervan") + lenPrefixed("06_supervan:default_x");

    auto found = wreckfest_telemetry::FindVehicleNameKey({chunk}, "VEHICLE_NAME_12_3");
    Check(found.has_value(), "FindVehicleNameKey: exact key found");
    if (found) {
        Check(found->display_name == "Supervan", "FindVehicleNameKey: display name matches");
        Check(found->codename == "06_supervan", "FindVehicleNameKey: codename matches");
    }

    auto missing = wreckfest_telemetry::FindVehicleNameKey({chunk}, "VEHICLE_NAME_99_9");
    Check(!missing.has_value(), "FindVehicleNameKey: no match for a key that isn't present");
}

void TestMatchCars5CodenameExactOnly() {
    // The exact scenario wreckfest_telemetry.py's docstring warns about: a
    // prefix match would wrongly return the base car for its RS variant.
    std::map<std::string, std::string> names = {
        {"16_european", "Hammerhead"},
        {"16_race_car", "Hammerhead RS"},
    };
    auto match = wreckfest_telemetry::MatchCars5Codename("Hammerhead", names);
    Check(match.has_value() && *match == "16_european", "MatchCars5Codename: exact match, not a prefix hit");

    auto noMatch = wreckfest_telemetry::MatchCars5Codename("Hammer", names);
    Check(!noMatch.has_value(), "MatchCars5Codename: no match for an unrelated prefix");
}

void TestParseAssemblyName() {
    using wreckfest_telemetry::ParseAssemblyName;

    // Names seen live 2026-09-29 (24-car AI race, local player in slot 0).
    auto local = ParseAssemblyName("vehicle/00/04_european_790483856/assembly.veas");
    Check(local && local->slot == 0 && local->codename == "04_european" && !local->ai,
          "ParseAssemblyName: local player's car");
    auto ai = ParseAssemblyName("vehicle/23/04_european_ai_729575408/assembly.veas");
    Check(ai && ai->slot == 23 && ai->codename == "04_european" && ai->ai,
          "ParseAssemblyName: AI car of the same model, '_ai' stripped from the codename");
    auto multi = ParseAssemblyName("vehicle/03/03_american_01_ai_736577360/assembly.veas");
    Check(multi && multi->codename == "03_american_01" && multi->ai, "ParseAssemblyName: codename with underscores");

    Check(!ParseAssemblyName("vehicle/00/04_european_790483856/assemblyRuntime.vear"),
          "ParseAssemblyName: other per-car resources rejected");
    Check(!ParseAssemblyName("vehicle/00/damage_contact_info"), "ParseAssemblyName: non-car entry rejected");
    Check(!ParseAssemblyName("vehicle/0x/04_european_790483856/assembly.veas"), "ParseAssemblyName: bad slot");
    Check(!ParseAssemblyName("vehicle/00/04_european/assembly.veas"), "ParseAssemblyName: missing spawn id");
}

void TestTuningFromPartPaths() {
    using wreckfest_telemetry::TuningFromPartPaths;
    using Tuning = std::map<std::string, int>;

    // Excerpt of a live assembly (Super Venom tuned 2-1-2-4 SUSP-GEAR-DIFF-BRAK).
    std::vector<std::string> paths = {
        "vehicle/00/26_race_car_790484880/data/vehicle/26_race_car/part/chassis.vecs",
        "data/vehicle/26_race_car/part/engine/a_class/air_filter/stock.vefi",
        "data/vehicle/26_race_car/part/gearbox/eshort.vege",
        "data/vehicle/26_race_car/part/transmission/soft.vetr",
        "data/vehicle/26_race_car/part/suspension/msoft.vesu",
        "data/vehicle/26_race_car/part/suspension/visual.vesv",
        "data/vehicle/26_race_car/part/brakes/mfront.vebr",
        "data/vehicle/26_race_car/part/steering.vest",
        "data/vehicle/shared/physics/steering/default_faster.vpst",
    };
    Check(TuningFromPartPaths(paths, "26_race_car") ==
              Tuning{{"GEARING", 0}, {"DIFFERENTIAL", 1}, {"SUSPENSION", 1}, {"BRAKES", 3}},
          "TuningFromPartPaths: all four categories, non-tuning parts ignored");
    Check(TuningFromPartPaths(paths, "04_european").empty(), "TuningFromPartPaths: another car's paths don't count");
    Check(TuningFromPartPaths({"data/vehicle/26_race_car/part/gearbox/bogus.vege"}, "26_race_car").empty(),
          "TuningFromPartPaths: unknown preset omitted");
}

void TestSanitizeUtf8() {
    using wreckfest_telemetry::SanitizeUtf8;

    // Raw server name seen live, color codes intact.
    std::string wwf = "^7WWF ^1| ^7Wednesday Wreck Fest ^1| ^7No Rules ^1| ^7Voting ^1";
    Check(SanitizeUtf8(wwf) == wwf, "SanitizeUtf8: ASCII with color codes unchanged");
    Check(SanitizeUtf8("Caf\xC3\xA9 \xE2\x9C\x93 \xF0\x9F\x8F\x81") == "Caf\xC3\xA9 \xE2\x9C\x93 \xF0\x9F\x8F\x81",
          "SanitizeUtf8: valid 2/3/4-byte sequences kept");
    Check(SanitizeUtf8("Caf\xE9") == "Caf?", "SanitizeUtf8: Latin-1 byte replaced");
    Check(SanitizeUtf8("a\xC3") == "a?", "SanitizeUtf8: truncated sequence replaced");
    Check(SanitizeUtf8("\xC0\xAF") == "??", "SanitizeUtf8: overlong encoding replaced");
    Check(SanitizeUtf8("\xED\xA0\x80") == "???", "SanitizeUtf8: UTF-16 surrogate replaced");
}

void TestMergeTuning() {
    using wreckfest_telemetry::MergeTuning;

    std::map<std::string, int> save = {{"SUSPENSION", 2}, {"GEARING", 4}, {"DIFFERENTIAL", 4}, {"BRAKES", 1}};
    auto merged = MergeTuning(save, {{"SUSPENSION", 4}, {"BRAKES", 0}});
    std::map<std::string, int> expected = {{"SUSPENSION", 4}, {"GEARING", 4}, {"DIFFERENTIAL", 4}, {"BRAKES", 0}};
    Check(merged == expected, "MergeTuning: overlay wins per category, base fills the rest");

    std::map<std::string, int> display = wreckfest_telemetry::ToDisplayTuning(expected);
    std::map<std::string, int> expectedDisplay = {{"SUSPENSION", 5}, {"GEARING", 5}, {"DIFFERENTIAL", 5}, {"BRAKES", 1}};
    Check(display == expectedDisplay, "ToDisplayTuning: every value shifted 0-4 -> 1-5");
    Check(expected["BRAKES"] == 0, "ToDisplayTuning: input left untouched");
}

void TestEngineTier() {
    using wreckfest_telemetry::EngineTier;
    Check(EngineTier("engine_block_c") == "street", "EngineTier: engine_block_c is street");
    Check(EngineTier("engine_block_b") == "sport", "EngineTier: engine_block_b is sport");
    Check(EngineTier("engine_block_a") == "race", "EngineTier: engine_block_a is race");
    Check(EngineTier("b_class(327)") == "sport", "EngineTier: native b-class engine is sport");
    Check(EngineTier("c_class(gt-r)") == "street", "EngineTier: native engine with a non-numeric suffix");
    Check(EngineTier("c_class") == "street", "EngineTier: bare native engine");
    Check(EngineTier("a_class(455)") == "race", "EngineTier: native a-class engine is race");
    Check(!EngineTier("bigrig"), "EngineTier: special engine unrecognized");
    Check(!EngineTier("engine_block_x"), "EngineTier: unknown class letter");
    Check(!EngineTier("c_classic"), "EngineTier: not a class name");
}

void TestPartsFromPartPaths() {
    using wreckfest_telemetry::PartsFromPartPaths;

    // Excerpt of a live RoadSlayer assembly (garage, 2026-10-08).
    std::vector<std::string> paths = {
        "vehicle/00/06_american_01_761324816/data/vehicle/06_american_01/part/chassis.vecs",
        "vehicle/00/06_american_01_761324816/data/vehicle/06_american_01/part/engine/b_class/engine_block_c.veen",
        "data/vehicle/06_american_01/part/engine/b_class/air_filter/racing.vefi",
        "data/vehicle/06_american_01/part/engine/b_class/pistons/sport.veps",
        "data/vehicle/06_american_01/part/engine/b_class/turbo/turbo.veaf",
        "data/vehicle/06_american_01/part/gearbox/std.vege",
        "data/vehicle/06_american_01/part/bumper_front/bumper_front3.vfbu",
        "data/vehicle/06_american_01/part/side_protector/dlc_side_protector03.vpsp",
        "data/vehicle/06_american_01/part/hood/hood0.vhod",
        "data/vehicle/04_european/part/bumper_rear/bumper_rear2.vrbu",
        "data/vehicle/06_american_01/part/tires/tour_tires_front1.vtif",
        "data/vehicle/06_american_01/part/tires/tour_tires_rear1.vtir",
        "data/vehicle/04_european/part/tires/standard_tires_front1.vtif",
    };
    std::vector<std::string> looked;
    std::vector<std::string> wheelsLooked;
    auto parts = PartsFromPartPaths(
        paths, "06_american_01",
        [&](const std::string& path) {
            looked.push_back(path);
            wreckfest_telemetry::ArmorPart part;
            if (path.find("bumper_front3") != std::string::npos) part = {"ignored", "Mesh Guard", 20};
            return part;
        },
        [&](const std::string& path) -> std::optional<std::string> {
            wheelsLooked.push_back(path);
            if (path.find("front1") != std::string::npos) return "Racer";
            return std::nullopt;
        });
    Check(parts.visual ==
              std::map<std::string, std::optional<std::string>>{{"front_wheels", "Racer"}, {"rear_wheels", std::nullopt}},
          "PartsFromPartPaths: front/rear wheels from .vtif/.vtir, unresolved name kept as nullopt");
    Check(wheelsLooked.size() == 2, "PartsFromPartPaths: another car's wheels ignored");
    Check(parts.engine == "street", "PartsFromPartPaths: engine tier from instance-prefixed path");
    Check(parts.engine_parts == std::map<std::string, std::string>{{"air_filter", "racing"}, {"pistons", "sport"}},
          "PartsFromPartPaths: engine sub-parts raw, turbo/tuning ignored");
    Check(parts.armor.size() == 2, "PartsFromPartPaths: armor only, another car's path ignored");
    Check(parts.armor["front_bumper"].code == "bumper_front3" && parts.armor["front_bumper"].name == "Mesh Guard" &&
              parts.armor["front_bumper"].weight_kg == 20,
          "PartsFromPartPaths: armor code from the path, name + weight from the lookup");
    Check(parts.armor["side_protector"].code == "dlc_side_protector03" && !parts.armor["side_protector"].name &&
              !parts.armor["side_protector"].weight_kg,
          "PartsFromPartPaths: DLC armor, unresolved name + weight");
    Check(looked.size() == 2, "PartsFromPartPaths: details looked up for armor only");

    // School bus (no armor options): armor slots point at shared parts.
    auto bus = PartsFromPartPaths({"data/vehicle/schoolbus_loaner/part/engine/c_class/c_class.veen",
                                   "data/vehicle/shared/part/roll_cage/stock.vrol",
                                   "data/vehicle/shared/part/window_bar/none.vewb"},
                                  "schoolbus_loaner", nullptr);
    Check(bus.engine == "street" && bus.armor["roll_cage"].code == "stock" && bus.armor["window_bars"].code == "none",
          "PartsFromPartPaths: shared armor parts count");

    auto special = PartsFromPartPaths({"data/vehicle/bigrig/part/engine/bigrig/bigrig.veen"}, "bigrig", nullptr);
    Check(special.engine == "bigrig", "PartsFromPartPaths: unrecognized engine kept as its raw stem");
    Check(PartsFromPartPaths({}, "bigrig", nullptr).empty(), "PartsFromPartPaths: no paths, empty parts");
}

void TestPartsToJson() {
    wreckfest_telemetry::CarParts parts;
    parts.engine = "sport";
    parts.engine_parts = {{"ignition", "racing"}};
    parts.armor["roll_cage"] = {"roll_cage2", std::string("Driver Cage"), 30};
    parts.armor["window_bars"] = {"window_bar0", std::nullopt, std::nullopt};
    parts.visual = {{"front_wheels", std::string("Racer")}, {"rear_wheels", std::nullopt}};
    parts.stats.weight_kg = 1524;
    auto j = wreckfest_telemetry::PartsToJson(parts);
    Check(j.dump() ==
              R"({"armor":{"roll_cage":{"name":"Driver Cage","weight_kg":30},"window_bars":{"name":null,"weight_kg":null}},"engine":"sport","engine_parts":{"ignition":"racing"},"stats":{"weight_kg":1524},"visual":{"front_wheels":"Racer","rear_wheels":null}})",
          "PartsToJson: shape, no code, unresolved name/weight/wheel as null, stats nested");
    wreckfest_telemetry::CarParts weightOnly;
    weightOnly.stats.weight_kg = 900;
    Check(!weightOnly.empty(), "CarParts: stats alone is not empty");
    Check(wreckfest_telemetry::PartsToJson({}).empty(), "PartsToJson: empty parts, empty object");
}

void TestEngineStats() {
    using wreckfest_telemetry::EngineStats;
    // Live 2026-12-12: Speedemon's per-spawn engine; its garage panel read 250 hp @ 6000, 314 Nm @ 4800.
    auto s = EngineStats({6000.0f, 185856.0f, 4800.0f, 314.688f});
    Check(s.power_hp == 249 && s.power_rpm == 6000 && s.torque_nm == 314 && s.torque_rpm == 4800 && !s.weight_kg,
          "EngineStats: W -> mechanical hp, torque truncated like the panel");
    auto bad = EngineStats({6000.0f, NAN, 4800.0f, 314.688f});
    Check(!bad.power_hp && !bad.power_rpm && !bad.torque_nm && !bad.torque_rpm, "EngineStats: NaN, all unset");

    s.weight_kg = 1524;
    Check(wreckfest_telemetry::StatsToJson(s).dump() ==
              R"({"power_hp":249,"power_rpm":6000,"torque_nm":314,"torque_rpm":4800,"weight_kg":1524})",
          "StatsToJson: every field");
    Check(wreckfest_telemetry::StatsToJson({}).empty(), "StatsToJson: unresolved, empty object");
}

void TestTrimToLastLines() {
    using wreckfest_telemetry::TrimToLastLines;
    auto lines = [](int from, int to) {
        std::string s;
        for (int i = from; i <= to; ++i) s += "{\"race\":" + std::to_string(i) + "}\n";
        return s;
    };
    Check(!TrimToLastLines("", 3, 1), "TrimToLastLines: empty file untouched");
    Check(!TrimToLastLines(lines(1, 4), 3, 1), "TrimToLastLines: within slack, untouched");
    Check(TrimToLastLines(lines(1, 5), 3, 1) == lines(3, 5), "TrimToLastLines: past slack, keeps the newest");
    Check(TrimToLastLines(lines(1, 4) + "{\"race\":5", 3, 1) == lines(3, 4) + "{\"race\":5",
          "TrimToLastLines: unterminated last line counts and is kept");
    Check(TrimToLastLines(lines(1, 3), 0, 0) == "", "TrimToLastLines: zero max drops everything");
}

// Replays a tick sequence through a fresh gate (emitting on kEmit, as the
// worker does), returning the decision per tick. nullopt = no players.
std::vector<wreckfest_telemetry::RaceEmitGate::Decision> RunGate(
    const std::vector<std::optional<std::pair<std::string, bool>>>& ticks) {
    wreckfest_telemetry::RaceEmitGate gate;
    std::vector<wreckfest_telemetry::RaceEmitGate::Decision> out;
    for (const auto& t : ticks) {
        if (!t) {
            gate.ObserveEmpty();
            out.push_back(wreckfest_telemetry::RaceEmitGate::Decision::kNone);
            continue;
        }
        auto d = gate.Observe(t->first, t->second);
        if (d == wreckfest_telemetry::RaceEmitGate::Decision::kEmit) gate.MarkEmitted(t->first);
        out.push_back(d);
    }
    return out;
}

int CountDecisions(const std::vector<wreckfest_telemetry::RaceEmitGate::Decision>& ds,
                   wreckfest_telemetry::RaceEmitGate::Decision which) {
    int n = 0;
    for (auto d : ds) n += d == which ? 1 : 0;
    return n;
}

void TestRaceEmitGate() {
    using Gate = wreckfest_telemetry::RaceEmitGate;
    using D = Gate::Decision;
    const std::optional<std::pair<std::string, bool>> none;
    auto racing = [](const std::string& fp) { return std::optional(std::pair(fp, false)); };
    auto final = [](const std::string& fp) { return std::optional(std::pair(fp, true)); };

    // Every sequence opens mid-race (as a real session does) so the
    // first-poll adoption doesn't swallow the race under test.
    const auto warmup = racing("warmup");
    auto r = RunGate({warmup, racing("A"), racing("A"), final("A"), final("A"), final("A")});
    Check(r[3] == D::kEmit, "RaceEmitGate: emits on the first final tick once the fingerprint is stable");
    Check(CountDecisions(r, D::kEmit) == 1, "RaceEmitGate: emits once while results stay up");
    Check(CountDecisions(r, D::kDuplicate) == 0, "RaceEmitGate: no duplicate report on a steady results screen");

    r = RunGate({warmup, final("A")});
    Check(CountDecisions(r, D::kEmit) == 0, "RaceEmitGate: a single final tick isn't stable yet");

    // Bug 1: one tick with no players visible re-armed the old gate.
    r = RunGate({warmup, final("A"), final("A"), none, final("A"), final("A"), final("A")});
    Check(CountDecisions(r, D::kEmit) == 1, "RaceEmitGate: empty-tick flicker doesn't re-emit");
    Check(r[5] == D::kDuplicate, "RaceEmitGate: empty-tick flicker reported once as a duplicate");
    Check(CountDecisions(r, D::kDuplicate) == 1, "RaceEmitGate: duplicate reported only once per run");

    // Bug 2: a different fingerprint in between (e.g. local player not
    // identified for a tick) overwrote the old gate's single memory.
    r = RunGate({warmup, final("A"), final("A"), final("B"), final("B"), final("A"), final("A")});
    Check(r[4] == D::kEmit, "RaceEmitGate: the flipped-to fingerprint is still its own emit");
    Check(r[6] == D::kDuplicate, "RaceEmitGate: flipping back to A doesn't re-emit A");
    Check(CountDecisions(r, D::kEmit) == 2, "RaceEmitGate: A and B each emitted once");

    // Back-and-forth over minutes in the lobby (A, gap, A, gap, ...).
    r = RunGate({warmup, final("A"), final("A"), none, final("A"), final("A"), none, none, final("A"), final("A")});
    Check(CountDecisions(r, D::kEmit) == 1, "RaceEmitGate: repeated flickers never re-emit");

    // Consecutive real races still each get logged.
    r = RunGate({warmup, final("A"), final("A"), none, racing("B"), racing("B"), final("C"), final("C"), none,
                 final("D"), final("D")});
    Check(CountDecisions(r, D::kEmit) == 3, "RaceEmitGate: back-to-back races all emitted");
    Check(CountDecisions(r, D::kDuplicate) == 0, "RaceEmitGate: back-to-back races aren't duplicates");

    // Attaching on a results screen adopts that race instead of emitting it.
    r = RunGate({final("A"), final("A"), final("A")});
    Check(CountDecisions(r, D::kEmit) == 0, "RaceEmitGate: race final at attach is adopted, not emitted");

    // A solo race's racer first appears already final; empty menu ticks
    // before it mean the plugin watched it, so it's emitted.
    r = RunGate({none, final("A"), final("A")});
    Check(r[2] == D::kEmit, "RaceEmitGate: first race of a session after empty ticks is emitted");

    // Gap kind feeds the debug log line.
    Gate gate;
    gate.Observe("warmup", false);
    gate.Observe("A", true);
    gate.Observe("A", true);
    gate.MarkEmitted("A");
    gate.ObserveEmpty();
    gate.Observe("A", true);
    Check(gate.Observe("A", true) == D::kDuplicate && gate.LastGapWasEmpty(),
          "RaceEmitGate: gap after empty ticks reported as empty");
    gate.Observe("B", false);
    gate.Observe("A", true);
    Check(gate.Observe("A", true) == D::kDuplicate && !gate.LastGapWasEmpty(),
          "RaceEmitGate: gap after a different fingerprint reported as non-empty");

    // Memory is bounded: the oldest fingerprint ages out.
    Gate bounded;
    bounded.Observe("warmup", false);
    for (std::size_t i = 0; i <= Gate::kMaxRemembered; ++i) bounded.MarkEmitted("fp" + std::to_string(i));
    bounded.Observe("fp0", true);
    Check(bounded.Observe("fp0", true) == D::kEmit, "RaceEmitGate: oldest remembered fingerprint ages out");
    bounded.ObserveEmpty();
    bounded.Observe("fp1", true);
    Check(bounded.Observe("fp1", true) == D::kDuplicate, "RaceEmitGate: newer fingerprints still remembered");
}

wreckfest_telemetry::PlayerResult Racer(int position, int lapsCompleted) {
    wreckfest_telemetry::PlayerResult p;
    p.position = position;
    p.laps_completed = lapsCompleted;
    return p;
}

void TestGameMode() {
    using namespace wreckfest_telemetry;
    // Values captured live 2026-11-05 on each event's results screen.
    Check(!SkipReason(EventInfo{1, false}), "SkipReason: race is logged");
    Check(!SkipReason(EventInfo{8, false}), "SkipReason: team race is logged");
    Check(!SkipReason(EventInfo{9, false}), "SkipReason: elimination race is logged");
    Check(SkipReason(EventInfo{4, false}).has_value(), "SkipReason: derby is skipped");
    for (int mode : {0, 2, 3, 5, 6, 7, 10, 11, 12, 13, 99}) {
        Check(SkipReason(EventInfo{mode, false}).has_value(), "SkipReason: every other mode is skipped");
    }
    Check(SkipReason(EventInfo{1, true}).has_value(), "SkipReason: tournament race is skipped");
    Check(SkipReason(EventInfo{5, true}).has_value(), "SkipReason: tournament derby is skipped");
    Check(SkipReason(EventInfo{std::nullopt, false}).has_value(), "SkipReason: unreadable mode is skipped");
    Check(SkipReason(EventInfo{1, std::nullopt}).has_value(), "SkipReason: unreadable tournament flag is skipped");

    Check(LoggedGameModeName(1) == "race" && LoggedGameModeName(8) == "team_race" &&
              LoggedGameModeName(9) == "elimination",
          "LoggedGameModeName: names of the logged modes");
    Check(!LoggedGameModeName(4), "LoggedGameModeName: none for a skipped mode");

    // Every-lap elimination observed live: winner on 3 laps, others out
    // after 2, 1 and 0. Players arrive unsorted.
    Check(EliminationLapCount({Racer(3, 1), Racer(1, 3), Racer(2, 2), Racer(4, 0)}) == 3,
          "EliminationLapCount: the winner's completed laps");
    Check(EliminationLapCount({Racer(2, 1), Racer(3, 0)}) == 0, "EliminationLapCount: 0 with no winner");
}

wreckfest_telemetry::PlayerResult Seen(const char* name, int laps, int totalMs, uint32_t status = 0,
                                       bool local = false) {
    wreckfest_telemetry::PlayerResult p;
    p.name = name;
    p.laps_completed = laps;
    p.total_time_ms = totalMs;
    p.status_flags = status;
    p.is_local = local;
    return p;
}

void TestRaceRoster() {
    using namespace wreckfest_telemetry;
    RaceRoster roster;
    // Lobby/grid: named slots, clock not running yet.
    Check(!roster.Observe({Seen("me", 1, 0, 0, true), Seen("quitter", 1, 0)}), "RaceRoster: lobby not tracked");
    // Results screen of an earlier race: classified.
    Check(!roster.Observe({Seen("old", 6, 300000, 0x41)}), "RaceRoster: classified leftovers not tracked");

    Check(roster.Observe({Seen("me", 1, 5000, 0, true), Seen("quitter", 1, 5000), Seen("slow", 1, 5000)}),
          "RaceRoster: racers added once the clock runs");
    auto withCar = Seen("quitter", 1, 5000);
    withCar.car = "Speedemon";
    withCar.parts.stats.weight_kg = 1524;
    roster.SetCarInfo({withCar});
    // Quitter DNFs, then their slot is wiped.
    roster.Observe({Seen("me", 2, 60000, 0, true), Seen("quitter", 2, 61000, 0x13), Seen("slow", 2, 62000)});
    roster.Observe({Seen("me", 3, 120000, 0, true), Seen("slow", 3, 125000)});

    auto finalPresent = std::vector<PlayerResult>{Seen("me", 3, 120000, 0x41, true), Seen("slow", 3, 125000, 0x41)};
    // "slow" is still in a slot but didn't make the ranked results -- not QUIT.
    auto quit = roster.Missing({Seen("me", 3, 120000, 0x41, true)}, finalPresent);
    Check(quit.size() == 1 && quit[0].name == "quitter", "RaceRoster: only the wiped racer is QUIT");
    Check(quit.size() == 1 && quit[0].quit && quit[0].dnf() && quit[0].car == "Speedemon" && quit[0].parts.stats.weight_kg == 1524 &&
              quit[0].laps_completed == 2,
          "RaceRoster: QUIT keeps last-seen state and car info, flagged DNF");

    // Local player's clock goes backwards: a new race, old roster dropped.
    roster.Observe({Seen("me", 1, 0, 0, true)});
    Check(roster.Missing({}, {}).empty(), "RaceRoster: restart starts a new roster");
}

using namespace wreckfest_telemetry;  // the replay tests below

ReplayCar Car(int slot, int lapCounter, int timer, int last, float x = 0) {
    ReplayCar c;
    c.slot = slot, c.lap_counter = lapCounter, c.lap_timer_ms = timer, c.last_lap_ms = last;
    c.position = slot + 1, c.has_car = true, c.x = x, c.speed_kmh = 100.4f, c.gear = 3, c.slip = {0.01f, -0.5f, 1.2f, 0};
    c.heading_deg = 359.7f, c.drift_deg = -12.4f;
    return c;
}

void TestHeadingDrift() {
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    auto deg = [](float d) { return d / 57.29578f; };
    ReplayCar c;
    SetHeadingDrift(c, 0, 1, 10, 10);
    Check(near(c.heading_deg, 0) && near(c.drift_deg, 45), "SetHeadingDrift: pointing +z, moving +x+z: drift 45 right");
    SetHeadingDrift(c, -1, 0, 0, -10);
    Check(near(c.heading_deg, 270) && near(c.drift_deg, -90), "SetHeadingDrift: heading 0..360; facing -x, moving -z: left");
    SetHeadingDrift(c, std::sin(deg(170)), std::cos(deg(170)), 10 * std::sin(deg(-170)), 10 * std::cos(deg(-170)));
    Check(near(c.drift_deg, 20), "SetHeadingDrift: wraps across 180 (170 -> -170 is 20, not -340)");
    SetHeadingDrift(c, 0, 1, -10, 0.01f);
    Check(near(c.drift_deg, -89.94f), "SetHeadingDrift: moving left is negative");
    SetHeadingDrift(c, 0, 1, 1, 0);
    Check(c.drift_deg == 0, "SetHeadingDrift: nearly stopped (3.6 km/h) is 0");
}

void TestWithoutRewind() {
    auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    // 30 m/s towards +x, pointing 10 degrees off it
    auto at = [](float x, int clock) {
        ReplayCar c = Car(0, 1, 0, 0, x);
        c.speed_kmh = 108, c.heading_deg = 80, c.drift_deg = 10, c.race_clock_ms = clock, c.gear = 4;
        return c;
    };
    ReplayCar rewound = at(97, 1000);   // 100 ms back
    rewound.gear = 3;
    ReplayCar c = WithoutRewind(rewound, at(100, 1000));
    Check(near(c.x, 100) && c.gear == 4, "WithoutRewind: a rewound first read is replaced whole");
    c = WithoutRewind(rewound, at(100.48f, 1016));
    Check(near(c.x, 100) && near(c.z, 0) && c.race_clock_ms == 1000, "WithoutRewind: ...moved back to the first read's clock");
    Check(near(WithoutRewind(at(100, 1000), at(100.96f, 1032)).x, 100), "WithoutRewind: ordinary driving keeps the first read");
    Check(near(WithoutRewind(at(100, 1000), at(97, 1000)).x, 100), "WithoutRewind: a rewound second read is ignored");
    ReplayCar unread = at(100, 1000);
    unread.has_car = false;
    Check(near(WithoutRewind(rewound, unread).x, 97), "WithoutRewind: no second read keeps the first");
    ReplayCar still = at(100, 1000);
    still.speed_kmh = 0;
    Check(near(WithoutRewind(rewound, still).x, 97), "WithoutRewind: a stopped car keeps the first read");
}

void TestReplayRecorder() {
    ReplayRecorder rec;
    LapSplitTracker laps;   // fed the same tick's cars first, as the worker loop does
    int64_t wall = 0;
    int pollMs = 500;
    auto obs = [&](bool started, const std::vector<ReplayCar>& cars) {
        laps.Observe(LapReadings(cars));
        return rec.Observe(started, cars, laps, wall += pollMs);
    };
    // grid: timers at zero, not moving -- nothing recorded
    obs(true, {Car(0, 1, 0, 0), Car(1, 1, 0, 0)});
    obs(true, {Car(0, 1, 0, 0), Car(1, 1, 0, 0)});
    PlayerResult a, b, q;
    a.position = 2, a.slot_index = 0, b.position = 1, b.slot_index = 1, q.position = 3;  // q: no slot (unrecorded)
    Check(!rec.Take({a, b}, laps).has_value(), "ReplayRecorder: nothing before the green light");

    // race: polls every 500 ms; slot 1 crosses the line at 60.2 s (counter up, new last lap)
    obs(true, {Car(0, 1, 0, 0), Car(1, 1, 0, 0)});
    for (int ms = 300; ms <= 64300; ms += 500) {
        bool crossed = ms >= 60200 + 300;
        obs(true, {Car(0, 1, ms, 0, ms / 1000.0f), Car(1, crossed ? 2 : 1, crossed ? ms - 60200 : ms, crossed ? 60200 : 0)});
    }
    // finish freeze: the clock stops, no more samples
    for (int i = 0; i < 4; ++i) obs(true, {Car(0, 1, 64300, 0), Car(1, 2, 4100, 60200)});
    auto j = rec.Take({a, b, q}, laps);
    Check(j.has_value(), "ReplayRecorder: a recorded race comes back");
    if (j) {
        Check((*j)["version"] == kReplayFormatVersion, "ReplayRecorder: the format version is in the JSON");
        auto& t = (*j)["t_ms"];
        Check(t.size() == 130 && t[0] == 300 && t[129] == 64300, "ReplayRecorder: two samples a second of race clock, none while frozen");
        Check(t[119] == 59800 && t[120] == 60200 && t[121] == 60300 && (*j)["racers"][1]["x"][120] == 602,
              "ReplayRecorder: a sample exactly at the line crossing, positions interpolated");
        auto& racers = (*j)["racers"];
        Check(racers.size() == 3, "ReplayRecorder: one racer per roster entry");
        Check(racers[0]["laps_ms"] == std::vector<int>{60200} && racers[1]["laps_ms"].empty(),
              "ReplayRecorder: racers in finishing order with their own laps");
        Check(racers[1]["x"][20] == 103 &&racers[1]["kmh"][0] == 100 && racers[1]["pos"][0] == 1,
              "ReplayRecorder: decimeters, rounded km/h, live position");
        Check(racers[1]["slip"][0] == nlohmann::json::array({1, 50, 120, 0}), "ReplayRecorder: slip as whole percent, unsigned");
        Check(racers[1]["hdg"][0] == 0 && racers[1]["drift"][0] == -12 && racers[2]["drift"][0].is_null(),
              "ReplayRecorder: heading 0..359 and signed drift in whole degrees, null when unrecorded");
        Check(racers[2]["x"].size() == 130 &&racers[2]["x"][0].is_null(), "ReplayRecorder: an unrecorded racer is all nulls");
    }
    Check(!rec.Take({a, b}, laps).has_value(), "ReplayRecorder: Take clears the recording");

    // orientation: nose 30 degrees up, pointing along +x, rolled right 90 (on its right side: right row points down)
    ReplayCar tipped = Car(0, 1, 0, 0);
    const float half = 0.5f, rootThreeHalves = 0.8660254f;
    SetOrientation(tipped, {0, -1, 0}, {-half, 0, rootThreeHalves}, {rootThreeHalves, half, 0});
    Check(std::lround(tipped.pitch) == 30 && std::lround(tipped.roll) == 90,
          "SetOrientation: pitch and roll in degrees from the matrix rows");
    obs(true, {Car(0, 1, 0, 0), Car(1, 1, 0, 0)});
    for (int ms = 500; ms <= 2000; ms += 500) {
        ReplayCar c = tipped;
        c.lap_timer_ms = ms, c.vertical_mps = -7.34f;
        obs(true, {c, Car(1, 1, ms, 0)});
    }
    j = rec.Take({a, b}, laps);   // racers[1] is slot 0
    Check(j && (*j)["racers"][1]["pitch"][0] == 30 && (*j)["racers"][1]["roll"][0] == 90 &&
              (*j)["racers"][0]["pitch"][0] == 0 && (*j)["racers"][1]["vy"][0] == -73,
          "ReplayRecorder: pitch and roll as whole degrees, vertical speed in decimeters a second");

    // a finished race's final lap never shows as a crossing (the finish freeze), so a racer's resolved lap times,
    // final lap included, win over the crossings recorded; without them the crossings stand
    obs(true, {Car(0, 1, 0, 0), Car(1, 1, 0, 0)});
    for (int ms = 500; ms <= 3000; ms += 500) {   // slot 1 crosses at 2 s: one recorded crossing
        obs(true, {Car(0, 1, ms, 0), Car(1, ms >= 2000 ? 2 : 1, ms, ms >= 2000 ? 60200 : 0)});
    }
    PlayerResult done = b;
    done.lap_times_ms = {60200, 58900};
    j = rec.Take({a, done}, laps);
    Check(j && (*j)["racers"][0]["laps_ms"] == std::vector<int>{60200, 58900} && (*j)["racers"][1]["laps_ms"].empty(),
          "ReplayRecorder: resolved lap times (with the final lap) replace the crossings");

    // first-race start with a leftover seat: slot 5's stale 95 s timer never moves, so it neither blocks the
    // start nor sets the clock
    obs(true, {Car(0, 1, 0, 0), Car(5, 3, 95000, 0)});
    for (int ms = 500; ms <= 3000; ms += 500) obs(true, {Car(0, 1, ms, 0), Car(5, 3, 95000, 0)});
    j = rec.Take({a}, laps);
    Check(j && (*j)["t_ms"].front() == 500 && (*j)["t_ms"].back() == 3000, "ReplayRecorder: a stale seat doesn't block or skew recording");

    // restart: a new green light behind the recorded clock starts over (and says so: the worker clears the roster)
    obs(true, {Car(0, 1, 0, 0)});
    Check(obs(true, {Car(0, 1, 500, 0)}), "ReplayRecorder: Observe reports the green light");
    int startsReported = 0;
    for (int ms = 1000; ms <= 20000; ms += 500) startsReported += obs(true, {Car(0, 1, ms, 0)});
    obs(true, {Car(0, 1, 0, 0)});
    Check(startsReported == 0 && obs(true, {Car(0, 1, 500, 0)}), "ReplayRecorder: Observe reports a restart, not a running race");
    for (int ms = 1000; ms <= 3000; ms += 500) obs(true, {Car(0, 1, ms, 0)});
    j = rec.Take({a}, laps);
    Check(j && (*j)["t_ms"].front() == 500 && (*j)["t_ms"].back() == 3000, "ReplayRecorder: a restart starts a new recording");

    // online: the slot timer steps 384 ms at a time, the per-frame race clock doesn't; samples are timed by the
    // latter (+16 ms: positions read beside clock C are the cars a physics tick later), and the slot timer freezing
    // still ends the recording though the per-frame clock runs on
    auto online = [](int ms, int frameClock) {
        ReplayCar c = Car(0, 1, ms / 384 * 384, 0);
        c.race_clock_ms = frameClock;
        return c;
    };
    obs(true, {online(0, 0)});
    for (int ms = 500; ms <= 5000; ms += 500) obs(true, {online(ms, ms)});
    obs(true, {online(6000, 999999)});   // garbage, far off the slot timer: falls back to it (5760)
    for (int ms = 6500; ms <= 8000; ms += 500) obs(true, {online(6000, ms)});  // finished: slot timer frozen
    j = rec.Take({a}, laps);
    Check(j && (*j)["t_ms"] == std::vector<int>{516, 1016, 1516, 2016, 2516, 3016, 3516, 4016, 4516, 5016, 5760},
          "ReplayRecorder: samples timed by the per-frame clock, the slot timer still ends the race");

    // the same polled every 250 ms, so some polls see no step of the slot timer: still a sample each, up to the finish
    // (the slot timer stops at 6 s), or to the last line crossing when that's between the polls after it
    pollMs = 250;
    for (int finish : {0, 6100}) {
        obs(true, {online(0, 0)});
        for (int ms = 250; ms <= 6000; ms += 250) obs(true, {online(ms, ms)});
        for (int ms = 6250; ms <= 8000; ms += 250) obs(true, {online(6000, ms)});
        PlayerResult p = a;
        if (finish) p.lap_times_ms = {finish};
        std::vector<int> want;
        for (int t = 516; t <= 6016; t += 250) want.push_back(t);
        if (finish) want.push_back(finish);
        j = rec.Take({p}, laps);
        Check(j && (*j)["t_ms"] == want, "ReplayRecorder: four even samples a second online, ending at the finish");
    }
    pollMs = 500;

    // the last human's finish between polls (here at 3.2 s, after the 3 s sample), as seen live offline 2026-12-07:
    // the counter goes up, the last lap doesn't, the slot timer and every per-frame clock stop at the finish -- and
    // the cars drive on. The poll after it (its clocks short of the 500 ms passed) places the crossing on the line,
    // and the replay ends there.
    auto racing = [](int lap, int timer, int frameClock, float x) {
        ReplayCar c = Car(0, lap, timer, 0, x);
        c.race_clock_ms = frameClock;
        return c;
    };
    obs(true, {racing(1, 0, 0, 0)});
    for (int ms = 500; ms <= 3000; ms += 500) obs(true, {racing(1, ms, ms, (ms + 16) / 1000.0f)});
    for (int k = 0; k < 3; ++k) obs(true, {racing(2, 3200, 3200, 3.516f + k * 0.5f)});
    PlayerResult finished = a;
    finished.lap_times_ms = {3200};
    j = rec.Take({finished}, laps);
    Check(j && (*j)["t_ms"].back() == 3200 && (*j)["racers"][0]["x"].back() == 32,
          "ReplayRecorder: the last finisher's crossing is on the line, though the clock froze before a sample");

    // online, this client's per-frame clock started 250 ms after the server's, whose lap times these are: the car
    // crosses at 2.9 s on it, a 3.15 s lap. Samples move onto the server's clock, so the crossing is on the line.
    auto behind = [](int clientMs) {
        bool crossed = clientMs >= 2900;
        ReplayCar c = Car(0, crossed ? 2 : 1, crossed ? clientMs - 2900 : clientMs + 250, crossed ? 3150 : 0,
                          (clientMs + 16) / 1000.0f);
        c.race_clock_ms = clientMs, c.lap_start_ms = crossed ? 2900 : 0;
        return c;
    };
    obs(true, {behind(0)});
    for (int ms = 500; ms <= 4000; ms += 500) obs(true, {behind(ms)});
    PlayerResult oneLap = a;
    oneLap.lap_times_ms = {3150};
    j = rec.Take({oneLap}, laps);
    Check(j && (*j)["t_ms"].front() == 766 && (*j)["t_ms"][5] == 3150 && (*j)["racers"][0]["x"][5] == 29,
          "ReplayRecorder: online samples move onto the lap times' (server's) clock");

    // online, two cars whose server-client gaps differ (250 and 262 ms; seen per car live): the samples move by the
    // median's (262), and each car's lap-end sample has that car where it was at its own crossing on this client's
    // clock (2900 and 3000 ms; at 40 m/s, x 116.0 and 1120.0 m; the median's gap would put car 0 0.48 m short)
    auto gapped = [](int slot, int clientMs, int crossAt, int gapMs, float x0) {
        bool crossed = clientMs >= crossAt;
        ReplayCar c = Car(slot, crossed ? 2 : 1, crossed ? clientMs - crossAt : clientMs + gapMs,
                          crossed ? crossAt + gapMs : 0, x0 + clientMs * 0.04f);
        c.race_clock_ms = clientMs, c.lap_start_ms = crossed ? crossAt : 0;
        return c;
    };
    // positions read beside clock C are the cars at C + 16 ms
    obs(true, {gapped(0, 0, 2900, 250, 0.64f), gapped(1, 0, 3000, 262, 1000.64f)});
    for (int ms = 500; ms <= 4000; ms += 500) {
        obs(true, {gapped(0, ms, 2900, 250, 0.64f), gapped(1, ms, 3000, 262, 1000.64f)});
    }
    PlayerResult first = a, second = b;
    first.position = 1, first.lap_times_ms = {3150};
    second.position = 2, second.lap_times_ms = {3262};
    j = rec.Take({first, second}, laps);
    auto xAt = [&](int racer, int t) {
        const auto& ts = (*j)["t_ms"];
        auto k = std::find(ts.begin(), ts.end(), t) - ts.begin();
        return k < static_cast<long>(ts.size()) ? (*j)["racers"][racer]["x"][k].get<int>() : -1;
    };
    Check(j && (*j)["t_ms"].front() == 778 && xAt(0, 3150) == 1160 && xAt(1, 3262) == 11200,
          "ReplayRecorder: each car's lap end is at its own crossing, though the cars' clock gaps differ");

    // a pause freezes the clock too: the sample taken then is dropped when it runs again
    obs(true, {Car(0, 1, 0, 0)});
    for (int ms = 500; ms <= 2000; ms += 500) obs(true, {Car(0, 1, ms, 0)});
    for (int k = 0; k < 4; ++k) obs(true, {Car(0, 1, 2000, 0)});   // paused 2 s
    for (int ms = 2500; ms <= 3000; ms += 500) obs(true, {Car(0, 1, ms, 0)});
    j = rec.Take({a}, laps);
    Check(j && (*j)["t_ms"] == std::vector<int>{500, 1000, 1500, 2000, 2500, 3000},
          "ReplayRecorder: a pause leaves no extra sample");

    // a seat whose lap counter never passed 1 (quit in lap 1, which writes the unfinished lap as a last lap) keeps
    // that lap into the next race, as its counter doesn't go backwards; the green light drops it, so it doesn't
    // push the next race's clock ahead (which also delayed the start, restarting the recording for 10 s)
    obs(true, {Car(0, 1, 0, 0), Car(2, 1, 0, 0)});
    for (int ms = 500; ms <= 3000; ms += 500) obs(true, {Car(0, 1, ms, 0), Car(2, 1, ms, 0)});
    obs(true, {Car(0, 1, 3000, 0), Car(2, 1, 3000, 43000)});   // slot 2 quits
    rec.Take({a}, laps);
    obs(true, {Car(0, 1, 0, 0), Car(2, 1, 0, 43000)});
    for (int ms = 500; ms <= 3000; ms += 500) obs(true, {Car(0, 1, ms, 0), Car(2, 1, ms, 43000)});
    j = rec.Take({a}, laps);
    Check(j && (*j)["t_ms"].front() == 500 && (*j)["t_ms"].back() == 3000 && laps.CompletedMs(2) == 0,
          "ReplayRecorder: a lap left over from the last race doesn't carry into the next");

    // online: lap timers run from zero while the game hasn't started this client's race (cars at a staging
    // spot), then the cars are put on the grid and the race starts -- only the started race is recorded
    obs(false, {Car(0, 1, 0, 0, -2000)});
    for (int ms = 500; ms <= 3000; ms += 500) obs(false, {Car(0, 1, ms, 0, -2000)});
    Check(!rec.Recording(), "ReplayRecorder: timers moving before the race starts don't start a recording");
    obs(false, {Car(0, 1, 0, 0, 7)});   // reset: on the grid, counting down
    obs(true, {Car(0, 1, 0, 0, 7)});    // green light
    for (int ms = 500; ms <= 3000; ms += 500) obs(true, {Car(0, 1, ms, 0, 7 + ms / 100.0f)});
    j = rec.Take({a}, laps);
    Check(j && (*j)["t_ms"].front() == 500 && (*j)["racers"][0]["x"][0] == 120,
          "ReplayRecorder: recording starts at the green light, on the grid");

    // damage (format 2): health and per-sector damage as whole percent; a car without damage data gets nulls
    auto hurt = [](int ms) {
        ReplayCar c = Car(0, 1, ms, 0);
        c.has_damage = true, c.health = 0.682f, c.sectors = {0.787f, 1.286f, 0, 0.0046f};
        return c;
    };
    obs(true, {Car(0, 1, 0, 0), Car(1, 1, 0, 0)});
    for (int ms = 500; ms <= 2000; ms += 500) obs(true, {hurt(ms), Car(1, 1, ms, 0)});
    j = rec.Take({a, b}, laps);   // racers[0] is slot 1 (b), racers[1] is slot 0 (a)
    Check(j.has_value(), "ReplayRecorder: a race with damage comes back");
    if (j) {
        auto& r = (*j)["racers"];
        Check(r[1]["hp"][0] == 69 && r[1]["dmg"][0] == nlohmann::json::array({79, 129, 0, 0}),
              "ReplayRecorder: health (rounded up like the HUD) and sector damage in whole percent");
        Check(r[0]["hp"][0].is_null() && r[0]["dmg"][0].is_null(), "ReplayRecorder: no damage data is null");
    }

    // resets (format 3): the resetting flag coming on is a reset, at that tick's clock, from last tick's spot to this
    // one's; staying on (the 3 s after) isn't another, nor a flag already on at the green light (waiting on the grid)
    auto car = [](int slot, int ms, float x, bool resetting) {
        ReplayCar c = Car(slot, 1, ms, 0, x);
        c.resetting = resetting;
        return c;
    };
    obs(true, {car(0, 0, 0, true), car(1, 0, 5, true)});   // the grid, ghosted
    for (int ms = 500; ms <= 8000; ms += 500) {
        bool slot0Resetting = ms >= 4000 && ms < 7000;
        float slot0X = ms < 4000 ? ms / 100.0f : 12.5f + ms / 1000.0f;   // put back from x 35 to x 16.5
        obs(true, {car(0, ms, slot0X, slot0Resetting), car(1, ms, 5 + ms / 100.0f, ms == 500)});
    }
    j = rec.Take({a, b}, laps);   // racers[0] is slot 1 (b), racers[1] is slot 0 (a)
    Check(j && (*j)["version"] >= 3, "ReplayRecorder: resets came with format 3");
    if (j) {
        auto& r = (*j)["racers"];
        Check(r[1]["resets"] == nlohmann::json::parse(R"([{"t_ms": 4000, "from": [350, 0, 0], "to": [165, 0, 0]}])"),
              "ReplayRecorder: a reset's clock, and where the car was taken from and put back, in decimeters");
        Check(r[0]["resets"].empty(), "ReplayRecorder: still ghosted from the grid isn't a reset");
    }
}

void TestReplayEncode() {
    // the same example as the site's tools/check-replay-format.mjs
    auto file = nlohmann::json::parse(R"({"version": 6, "t_ms": [300, 556, 800], "racers": [
        {"x": [-10, null, 30000], "y": [0, 1, 2], "z": [5, 5, 5], "kmh": [100, 101, 99], "hdg": [359, 0, 1], "drift": [0, -1, 1],
         "vy": [0, 0, 0], "pitch": [0, 0, 0], "roll": [0, 0, 0], "gear": [-1, 0, 1], "pos": [1, 1, 2], "hp": [100, null, 93],
         "slip": [[0, 1], null, [2, 3]], "dmg": [null, null, null], "laps_ms": [700], "resets": []}]})");
    auto packed = PackReplay(file);
    Check(packed.has_value(), "PackReplay: packs");
    if (packed) {
        Check((*packed)["version"] == 6 && (*packed)["racers"][0]["laps_ms"][0] == 700, "PackReplay: version and laps as they are");
        Check((*packed)["gear"][0] == "$#%" && (*packed)["pos"][0] == "%#%" && (*packed)["y"][0] == "#%#" &&
                  (*packed)["drift"][0] == "#$'", "PackReplay: a character per value, change, or change of change");
        Check((*packed)["hp"][0] == "\u00eb 0" && (*packed)["slip"][0] == nlohmann::json::array({"# '", "% )"}) &&
                  (*packed)["dmg"][0].empty(), "PackReplay: null is a space, lists are a string per part");
        Check((*packed)["x"][0] == "6 \U0000f2ab", "PackReplay: skips the surrogates");
    }
    file["racers"][0]["x"][2] = 2000000;
    Check(!PackReplay(file).has_value(), "PackReplay: refuses a change too big for a character");

    Check(Base64("") == "" && Base64("f") == "Zg==" && Base64("fo") == "Zm8=" && Base64("foobar") == "Zm9vYmFy",
          "Base64: RFC 4648 test vectors");
    std::string text;
    for (int i = 0; i < 2000; ++i) text += "{\"x\":[" + std::to_string(i % 97) + "]}";
    auto gz = Gzip(text);
    Check(gz && gz->size() < text.size() / 4 && gz->substr(0, 3) == std::string("\x1f\x8b\x08", 3), "Gzip: compresses, gzip header");
    if (gz) {
        size_t outLen = 0;
        void* raw = tinfl_decompress_mem_to_heap(gz->data() + 10, gz->size() - 18, &outLen, 0);
        bool same = raw && std::string(static_cast<char*>(raw), outLen) == text;
        mz_free(raw);
        auto crc = static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char*>(text.data()), text.size()));
        auto tail = reinterpret_cast<const unsigned char*>(gz->data() + gz->size() - 8);
        uint32_t storedCrc = tail[0] | tail[1] << 8 | tail[2] << 16 | static_cast<uint32_t>(tail[3]) << 24;
        Check(same && storedCrc == crc, "Gzip: round-trips, CRC32 trailer matches");
    }
}

// One slot's poll tick for the lap tracker: {lap counter, last lap, total time}.
std::vector<wreckfest_telemetry::LapReading> Reading(int ctr, int lastLap, int total) {
    return {{0, ctr, lastLap, total}};
}

// Slot 0's result as Resolve sees it.
wreckfest_telemetry::PlayerResult Tick(int ctr, int lastLap, int total, bool dnf = false) {
    wreckfest_telemetry::PlayerResult p;
    p.slot_index = 0;
    p.laps_completed = ctr;
    p.last_lap_ms = lastLap;
    p.total_time_ms = total;
    p.best_lap_ms = lastLap;
    if (dnf) p.status_flags = wreckfest_telemetry::offsets::STATUS_DNF_BIT;
    return p;
}

void TestLapTrackerFromTheGreenLight() {
    using wreckfest_telemetry::LapSplitTracker;
    // Slots are read from the green light, before any lap: the last-lap field still holds the previous race's final
    // lap, which isn't one of this race's. The first real lap is the next new value; the finish bumps the counter
    // without one.
    LapSplitTracker t;
    t.Observe(Reading(1, 71000, 0));        // green light: a stale last lap
    t.Observe(Reading(1, 71000, 30000));
    t.Observe(Reading(2, 66000, 66000));    // lap 1 done
    t.Observe(Reading(3, 64000, 130000));   // lap 2 done
    t.Observe(Reading(4, 64000, 195000));   // the finish: counter up, no new last lap
    Check(t.Splits(0) == std::vector<int>({66000, 64000}), "LapTracker: the stale last lap and the finish bump aren't laps");
    Check(t.CompletedMs(0) == 130000 && t.CompletedMs(7) == 0, "LapTracker: completed time is the laps' sum (0 if unseen)");
    t.Observe(Reading(1, 64000, 0));        // next race on the same slot: counter back to 1
    Check(t.Splits(0).empty() && t.CompletedMs(0) == 0, "LapTracker: a new race starts the slot over");
}

void TestQuitPartialLapIsNotBestLap() {
    using wreckfest_telemetry::LapSplitTracker;
    {
        // Two real laps, then quits 38s into lap 3: the engine writes the
        // partial lap as last/best lap and freezes the clock.
        LapSplitTracker t;
        t.Observe(Reading(2, 90000, 95000));
        t.Observe(Reading(3, 91000, 185000));
        t.Observe(Reading(3, 91000, 200000));
        t.Observe(Reading(4, 38000, 219000));
        std::vector<wreckfest_telemetry::PlayerResult> ps{Tick(4, 38000, 219000, true)};
        ps[0].best_lap_ms = 38000;
        t.Resolve(ps);
        Check(ps[0].best_lap_ms == 90000, "QuitPartialLap: best lap ignores the quit lap");
    }
    {
        // Quit during lap 1: no real lap at all.
        LapSplitTracker t;
        t.Observe(Reading(2, 30000, 30000));
        std::vector<wreckfest_telemetry::PlayerResult> ps{Tick(2, 30000, 30000, true)};
        t.Resolve(ps);
        Check(ps[0].best_lap_ms == 0, "QuitPartialLap: quit on lap 1 has no best lap");
    }
    {
        // Timed-out DNF (still driving when the race ended) keeps its laps.
        LapSplitTracker t;
        t.Observe(Reading(2, 90000, 95000));
        t.Observe(Reading(3, 85000, 180000));
        std::vector<wreckfest_telemetry::PlayerResult> ps{Tick(3, 85000, 230000, true)};
        ps[0].best_lap_ms = 85000;
        t.Resolve(ps);
        Check(ps[0].best_lap_ms == 85000, "QuitPartialLap: timed-out DNF keeps its best lap");
        Check(ps[0].lap_times_ms == std::vector<int>({90000, 85000}), "QuitPartialLap: timed-out DNF keeps splits");
    }
}

}  // namespace

int main() {
    TestLz4RoundTrip();
    TestLz4RejectsGarbage();
    TestExtractCars5Tuning();
    TestExtractCars5DisplayNames();
    TestFindVehicleNameKey();
    TestMatchCars5CodenameExactOnly();
    TestParseAssemblyName();
    TestTuningFromPartPaths();
    TestSanitizeUtf8();
    TestMergeTuning();
    TestEngineTier();
    TestPartsFromPartPaths();
    TestPartsToJson();
    TestEngineStats();
    TestTrimToLastLines();
    TestRaceEmitGate();
    TestGameMode();
    TestRaceRoster();
    TestHeadingDrift();
    TestWithoutRewind();
    TestReplayRecorder();
    TestReplayEncode();
    TestLapTrackerFromTheGreenLight();
    TestQuitPartialLapIsNotBestLap();

    if (g_failures == 0) {
        std::printf("all tests passed\n");
        return 0;
    }
    std::fprintf(stderr, "%d test(s) failed\n", g_failures);
    return 1;
}
