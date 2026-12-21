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
constexpr int kReplayFormatVersion = 5;  // 2: + hp, dmg; 3: + resets; 4: + pitch, roll, yaw; 5: + vy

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
    float vertical_mps = 0;  // vertical speed, m/s, up +: a jump's arc between samples
    float pitch = 0, roll = 0, yaw = 0;  // degrees, see SetOrientation
    int gear = 0;            // -1 reverse, 0 neutral
    bool resetting = false;  // just put back on the road (offsets::SIM_RESETTING_BIT)
    std::array<float, 4> slip{};  // FL FR RL RR, ~0 gripping .. +-1 sliding
    bool has_damage = false;      // the two below resolved (offsets::DAMAGE_*)
    float health = 0;             // hit points left / max, 0..1
    std::vector<float> sectors;   // per damage sector by id, 0 intact .. 1+ destroyed
};

// The car's pitch (nose up +, -90..90), roll (rolled right, right side down, +; -180..180) and yaw (the way it points:
// 0 along +z, 90 along +x; -180..180) from its world matrix's right, up and forward rows.
void SetOrientation(ReplayCar& car, const std::array<float, 3>& right, const std::array<float, 3>& up,
                    const std::array<float, 3>& forward);

// The lap fields of `cars`, for the lap tracker (read once a tick, shared with the replay).
std::vector<LapReading> LapReadings(const std::vector<ReplayCar>& cars);

// A car put back on the road: when (race clock), where it was the poll before, where it landed.
struct ReplayReset {
    int t_ms = 0;
    std::array<float, 3> from{}, to{};
};

// Records every racer about twice a second (plus, at Take(), a sample exactly
// at each lap end, interpolated), from the green light until the
// lap timers stop, for the site's race replay, and every reset as it happens
// (seen at poll rate, where the car's resetting flag comes on). Observe() every poll tick;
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
    std::map<int, ReplayCar> prevCar_;       // slot -> its state last tick: timers moving (the start), resets
    std::set<int> running_;                  // slots whose timer has moved this recording (others are leftovers)
    std::vector<int> times_;                 // race clock at each sample
    std::vector<std::map<int, ReplayCar>> samples_;  // per sample: slot -> state
    std::map<int, std::vector<ReplayReset>> resets_; // slot -> its resets, in order
};

}  // namespace wreckfest_telemetry
