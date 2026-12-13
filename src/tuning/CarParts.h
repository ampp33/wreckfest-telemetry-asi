#pragma once

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "json.hpp"

namespace wreckfest_telemetry {

// A car's installed engine and armor upgrades, from the same race assembly
// part paths as its tuning (see AssemblyTuning.h). Each assembly part path
// ends in a per-slot extension (".vfbu" = front bumper, ...), so a slot is
// identified by its extension wherever the file lives -- cars without armor
// options point their armor slots at "data/vehicle/shared/part/...".
// Verified live 2026-10-08 against the garage UI and two online races.
struct ArmorPart {
    std::string code;                 // file stem, e.g. "bumper_front3" -- debug log only, not in the JSON
    std::optional<std::string> name;  // display name in the game's language; nullopt if unresolved
    std::optional<int> weight_kg;     // what the part adds to the car (0 for "None" parts); nullopt if unresolved
};

// A racer's engine peaks and weight, as their garage stats panel shows them
// ("250 hp @ 6000", "314 Nm @ 4800", "1524 kg"); nullopt when unresolved.
// The engine figures come from the car's own engine part (see EngineStats),
// the weight from its race sim (SIM_WEIGHT_OFF).
struct CarStats {
    std::optional<int> power_hp, power_rpm, torque_nm, torque_rpm, weight_kg;
};

struct CarParts {
    // "street"/"sport"/"race", or the raw engine file stem if it doesn't
    // fit the class-letter pattern. Empty if no engine part was found.
    std::string engine;
    // Engine sub-part -> raw preset name ("stock"/"street"/"sport"/"racing"
    // seen so far). Kept raw rather than mapped to a level: tournament
    // reward parts may use other preset names (unverified).
    std::map<std::string, std::string> engine_parts;
    // "front_bumper"/"rear_bumper"/"roll_cage"/"side_protector"/"window_bars".
    std::map<std::string, ArmorPart> armor;
    // Cosmetic parts: "front_wheels"/"rear_wheels" -> display name (nullopt
    // if unresolved). Front and rear wheels are separate parts and can
    // differ (e.g. "Racer" front, "Drag X" rear).
    std::map<std::string, std::optional<std::string>> visual;
    // Engine peaks (set with the parts) and weight (set later from the race sim).
    CarStats stats;

    bool empty() const {
        return engine.empty() && engine_parts.empty() && armor.empty() && visual.empty() && !stats.power_hp &&
               !stats.torque_nm && !stats.weight_kg;
    }
};

// Engine peaks from the four floats at +0x10 of a car's per-spawn engine
// part ("vehicle/NN/<car>_<id>/data/.../engine/<class>/<block>.veen", the
// assembly's own engine path): power rpm, power W, torque rpm, torque Nm.
// That part is the engine block's base data scaled to the car's upgrades.
// Read for human cars only (AI cars are skipped), where it's always valid;
// all unset if any value isn't a finite number. Verified live 2026-12-12
// (Proton/Steam, garage + two online races).
CarStats EngineStats(const std::array<float, 4>& raw);

// JSON for logs/the API: only the resolved fields; empty if none.
nlohmann::json StatsToJson(const CarStats& stats);

// Engine tier from an engine part file stem. The tier is the class letter
// of the installed block: c = street, b = sport, a = race. A car's native
// engine is named after its own class ("b_class(327)", "c_class"), the
// other options "engine_block_<letter>". nullopt for anything else.
std::optional<std::string> EngineTier(const std::string& stem);

// Resolves an armor part's name and weight_kg from its full path (as stored
// in the assembly), leaving either nullopt if it can't; `code` is filled in
// by PartsFromPartPaths.
using ArmorLookup = std::function<ArmorPart(const std::string& path)>;

// Resolves a wheel part's display name from its full path, nullopt if it can't.
using WheelLookup = std::function<std::optional<std::string>(const std::string& path)>;

// Parts from an assembly's part paths. Only paths for `codename` or the
// shared part directory count; the first path per slot wins. Pass a null
// `lookupArmor` / `lookupWheel` to skip armor names/weights / wheel names.
CarParts PartsFromPartPaths(const std::vector<std::string>& paths, const std::string& codename,
                            const ArmorLookup& lookupArmor, const WheelLookup& lookupWheel = nullptr);

// JSON for logs/the API: {"engine", "engine_parts", "armor": {slot: {"name", "weight_kg"}},
// "visual": {"front_wheels", "rear_wheels"}, "stats": StatsToJson}, fields left out when unresolved, an unresolved
// armor name/weight or wheel name sent as null.
nlohmann::json PartsToJson(const CarParts& parts);

}  // namespace wreckfest_telemetry
