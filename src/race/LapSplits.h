#pragma once

#include <map>
#include <optional>
#include <vector>

#include "race/PlayerResult.h"

namespace wreckfest_telemetry {

// One occupied result slot's lap fields at one poll tick, read straight from
// the slot (see ReadReplayCars / LapReadings) whether or not its results
// validate yet.
struct LapReading {
    int slot = 0;
    int lap_counter = 0;    // OFF_LAP_COUNTER
    int last_lap_ms = 0;    // OFF_LAST_LAP
    int total_time_ms = 0;  // OFF_TOTAL_TIME
};

// The one record of every racer's completed laps, for the race log and the
// replay alike. The game keeps no per-lap list anywhere -- not in the slot
// (see OFF_LAST_LAP: only the most recently completed lap), nor in what an
// online client is sent -- so laps exist only as observed here, one per
// change of a slot's last-lap value. Owns state across the whole
// worker-thread lifetime; construct one instance and keep it alive for the
// process's lifetime (do not reconstruct per poll).
class LapSplitTracker {
public:
    // Call every poll tick with every occupied slot. Resets a slot's
    // history when its lap counter goes backwards (a new race reusing the
    // same slot).
    void Observe(const std::vector<LapReading>& slots);

    // Forget every slot, at a race's green light: a seat whose counter never
    // passed 1 (quit in lap 1) would otherwise keep its last race's laps.
    void Clear() { slots_.clear(); }

    // The laps seen for `slot` so far, in order, as observed (not
    // cross-checked; see Resolve), and their sum: the race clock at the
    // slot's last line crossing.
    const std::vector<int>& Splits(int slot) const;
    int CompletedMs(int slot) const;

    // Call once per finalized race. Attaches validated splits to
    // `players[i].lap_times_ms`, deriving the unrecorded final lap for a
    // finisher and dropping (not partially exporting) any player whose
    // splits fail either cross-check: count matches the lap counter, and
    // min(splits) == best_lap_ms.
    void Resolve(std::vector<PlayerResult>& players);

private:
    struct SlotState {
        std::optional<int> seen;
        std::vector<int> splits;
        std::vector<int> totals;  // total_time_ms when each split was seen
        int sum_ms = 0;           // sum of splits
        int ctr = 0;
    };
    std::map<int, SlotState> slots_;
};

}  // namespace wreckfest_telemetry
