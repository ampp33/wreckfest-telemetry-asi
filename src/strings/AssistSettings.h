#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace wreckfest_telemetry {

// {"shifting", "abs", "traction_control", "stability_control"} -> label, for
// whichever of the four resolve to a plausible 0-2 index. Returns {} (not a
// partial/misleading map) if the registry object itself can't be resolved;
// a single field that reads out of range is just omitted.
std::map<std::string, std::string> ReadAssistSettings(uintptr_t tableBase);

// What's read per human racer from their race sim.
struct RacerSimInfo {
    std::map<std::string, std::string> assists;  // same labels as above; empty if unresolved
    std::optional<int> weight_kg;                 // see SIM_WEIGHT_OFF
};

// Every human racer's assists and car weight (online included), keyed by car
// slot -- the NN of their car's "vehicle/NN/.../assembly.veas". A car whose
// chain doesn't resolve, or whose slot appears twice, is left out.
std::map<int, RacerSimInfo> ReadRacersBySlot(uintptr_t moduleBase, uintptr_t tableBase);

}  // namespace wreckfest_telemetry
