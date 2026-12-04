#include "race/LapSplits.h"

#include <algorithm>
#include <numeric>

#include "memory/Offsets.h"

namespace wreckfest_telemetry {

using namespace offsets;

void LapSplitTracker::Observe(const std::vector<LapReading>& slots) {
    for (const auto& r : slots) {
        bool firstSight = slots_.find(r.slot) == slots_.end();
        SlotState& st = slots_[r.slot];
        if (r.lap_counter < st.ctr) {  // counter went backwards -> new race
            st = SlotState{};
            firstSight = true;
        }
        st.ctr = r.lap_counter;
        int v = r.last_lap_ms;
        auto record = [&] {
            st.splits.push_back(v);
            st.totals.push_back(r.total_time_ms);
            st.sum_ms += v;
        };

        if (firstSight) {
            // OFF_LAST_LAP already holds a value on first sight; whether it's
            // real or stale depends on laps completed so far: 0 -> stale
            // (previous race's final lap; the normal case, as slots are read
            // from the green light), 1 -> real lap 1 (first seen just after
            // it), 2+ -> attached mid-race, earlier laps unrecoverable.
            int lapsDone = std::max(0, r.lap_counter - 1);
            if (lapsDone == 1 && v != 0 && v >= MIN_LAP_MS && v <= MAX_LAP_MS) record();
            st.seen = v;
            continue;
        }
        // A lap is a new last-lap value. The finish bumps the counter alone, without one (see Resolve).
        if (v != 0 && v >= MIN_LAP_MS && v <= MAX_LAP_MS && (!st.seen || v != *st.seen)) {
            record();
            st.seen = v;
        }
    }
}

const std::vector<int>& LapSplitTracker::Splits(int slot) const {
    static const std::vector<int> none;
    auto it = slots_.find(slot);
    return it == slots_.end() ? none : it->second.splits;
}

int LapSplitTracker::CompletedMs(int slot) const {
    auto it = slots_.find(slot);
    return it == slots_.end() ? 0 : it->second.sum_ms;
}

void LapSplitTracker::Resolve(std::vector<PlayerResult>& players) {
    for (auto& p : players) {
        if (!p.slot_index) continue;
        auto it = slots_.find(*p.slot_index);
        if (it == slots_.end()) continue;

        std::vector<int> splits = it->second.splits;

        // Quitting mid-lap writes the unfinished lap as a "completed" one
        // (into OFF_LAST_LAP and OFF_BEST_LAP) and freezes the clock in the
        // same instant. A real lap is followed by more driving, so for a DNF
        // drop trailing splits seen once the clock already read its final
        // value, and take best lap from what's left instead of the engine.
        if (p.dnf()) {
            const auto& totals = it->second.totals;
            while (!splits.empty() && totals[splits.size() - 1] >= p.total_time_ms) splits.pop_back();
            p.best_lap_ms = splits.empty() ? 0 : *std::min_element(splits.begin(), splits.end());
        }

        int expected = std::max(0, p.laps_completed - 1);
        if (splits.empty() || expected == 0) continue;

        // The final lap is never written to OFF_LAST_LAP (crossing the
        // finish ends the race rather than starting a new lap) -- derive it
        // as total - sum(observed), valid only for an actual finisher (a
        // DNF's clock freezes mid-lap, not at a lap boundary).
        if (!p.dnf() && splits.size() == static_cast<size_t>(expected - 1)) {
            int sum = std::accumulate(splits.begin(), splits.end(), 0);
            int remainder = p.total_time_ms - sum;
            if (remainder >= MIN_LAP_MS && remainder <= MAX_LAP_MS) {
                splits.push_back(remainder);
            }
        }

        if (splits.size() != static_cast<size_t>(expected)) continue;
        if (p.best_lap_ms != 0 && *std::min_element(splits.begin(), splits.end()) != p.best_lap_ms) continue;

        p.lap_times_ms = splits;
    }
}

}  // namespace wreckfest_telemetry
