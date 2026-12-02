#pragma once

#include <cstdint>
#include <vector>

#include "replay/ReplayRecorder.h"

namespace wreckfest_telemetry {

// Every occupied result slot's timing (from `slotAddrs`, the scraper's slot
// addresses) joined with its car's live position/speed/gear/slip (from the
// race's sim objects, matched by the NN of the car's assembly path). A slot
// whose car isn't found keeps has_car = false. Each read is SEH-guarded; a
// slot that faults is left out.
std::vector<ReplayCar> ReadReplayCars(uintptr_t moduleBase, uintptr_t tableBase, const std::vector<uintptr_t>& slotAddrs);

}  // namespace wreckfest_telemetry
