#pragma once

#include <array>
#include <map>
#include <set>
#include <optional>
#include <vector>

#include "json.hpp"
#include "race/LapSplits.h"
#include "race/PlayerResult.h"

namespace wreckfest_telemetry {

// Bump when the replay JSON below changes shape. Written into the JSON as
// "version"; the site checks it to know how to read the rest.
constexpr int kReplayFormatVersion = 2;  // 2: + hp, dmg

// One racer's live state at one poll tick (see ReadReplayCars).
struct ReplayCar {
    int slot = 0;
    int lap_counter = 0;     // result slot byte 1 of OFF_FINISHED_FLAG
    int position = 0;        // live race position, 1-based
    int lap_timer_ms = 0;    // OFF_CURRENT_LAP: time into the current lap
    int last_lap_ms = 0;     // OFF_LAST_LAP
    int total_time_ms = 0;   // OFF_TOTAL_TIME
    bool has_car = false;    // the fields below resolved (the car's sim object was found)
    float x = 0, y = 0, z = 0;  // meters, game's left-handed coordinates (y up)
    float speed_kmh = 0;
    int gear = 0;            // -1 reverse, 0 neutral
    std::array<float, 4> slip{};  // FL FR RL RR, ~0 gripping .. +-1 sliding
    bool has_damage = false;      // the two below resolved (offsets::DAMAGE_*)
    float health = 0;             // hit points left / max, 0..1
    std::vector<float> sectors;   // per damage sector by id, 0 intact .. 1+ destroyed
};

// The lap fields of `cars`, for the lap tracker (read once a tick, shared with the replay).
std::vector<LapReading> LapReadings(const std::vector<ReplayCar>& cars);

// Records every racer about once a second, from the green light until the
// lap timers stop, for the site's race replay. Observe() every poll tick;
// Take() once when the race is logged.
//
// Samples are timed by the race clock (a racer's completed laps, from the
// shared LapSplitTracker, + their lap timer), not wall time, so they line up
// with lap times even if a poll runs late. Recording starts when the game says the race has started (cars are
// on the grid and released) and lap timers start moving near zero, starts
// over if the clock jumps back (restart / next race), and stops adding
// samples while the clock is frozen (the game freezes every timer once the
// last human finishes) or the race isn't started (reset, or spectating an
// online race whose timers run while this client's cars aren't placed).
class ReplayRecorder {
public:
    // raceStarted: the game's own bgIsRaceStarted() (offsets::RACE_STARTED_FLAG_OFF).
    // `laps` has already observed this tick's cars; the green light clears it.
    void Observe(bool raceStarted, const std::vector<ReplayCar>& cars, LapSplitTracker& laps);

    // The replay JSON for `players`, in finishing order (the API's
    // results_roster order: racers[i] is roster entry i), or nullopt if
    // nothing was recorded. Each racer's laps_ms is their resolved
    // lap_times_ms when set (cross-checked, final lap included), else the
    // laps `laps` saw. Clears the recording.
    std::optional<nlohmann::json> Take(const std::vector<PlayerResult>& players, const LapSplitTracker& laps);

    void Clear();
    bool Recording() const { return recording_; }

private:
    bool recording_ = false;
    int lastClock_ = -1;
    std::map<int, int> prevTimer_;           // slot -> lap timer last tick, to see the start
    std::set<int> running_;                  // slots whose timer has moved this recording (others are leftovers)
    std::vector<int> times_;                 // race clock at each sample
    std::vector<std::map<int, ReplayCar>> samples_;  // per sample: slot -> state
};

}  // namespace wreckfest_telemetry
