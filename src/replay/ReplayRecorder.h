#pragma once

#include <array>
#include <cstdint>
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
constexpr int kReplayFormatVersion = 6;  // 2: + hp, dmg; 3: + resets; 4: + hdg, drift; 5: + pitch, roll, vy; 6: PackReplay

// One racer's live state at one poll tick (see ReadReplayCars).
struct ReplayCar {
    int slot = 0;
    int lap_counter = 0;     // result slot byte 1 of OFF_FINISHED_FLAG
    int position = 0;        // live race position, 1-based
    int lap_timer_ms = 0;    // OFF_CURRENT_LAP: time into the current lap
    int last_lap_ms = 0;     // OFF_LAST_LAP
    int total_time_ms = 0;   // OFF_TOTAL_TIME
    int race_clock_ms = -1;  // the car's per-frame race clock (offsets::LAP_RECORD_*), -1 when unread
    int lap_start_ms = -1;   // on that clock, when its current lap began (0 in lap 1), -1 when unread
    bool has_car = false;   // the fields below resolved (the car's sim object was found)
    float x = 0, y = 0, z = 0;  // meters, game's left-handed coordinates (y up)
    float speed_kmh = 0;
    float heading_deg = 0;   // where the car points, top down: 0 = +z, 90 = +x
    // where it's moving relative to that, -180..180, + to the right; 0 when nearly stopped. Unlike slip, it's built
    // from network-synced motion, so it should hold for other players' cars too (slip doesn't, see offsets::SIM_*)
    float drift_deg = 0;
    float pitch = 0, roll = 0;  // degrees, see SetOrientation
    float vertical_mps = 0;     // vertical speed, m/s, up +: a jump's arc between samples
    int gear = 0;            // -1 reverse, 0 neutral
    bool resetting = false;  // just put back on the road (offsets::SIM_RESETTING_BIT)
    std::array<float, 4> slip{};  // FL FR RL RR, ~0 gripping .. +-1 sliding
    bool has_damage = false;      // the two below resolved (offsets::DAMAGE_*)
    float health = 0;             // hit points left / max, 0..1
    std::vector<float> sectors;   // per damage sector by id, 0 intact .. 1+ destroyed
};

// The car's pitch (nose up +, -90..90) and roll (rolled right, right side down, +; -180..180) from its world matrix's
// right, up and forward rows (offsets::SIM_ORIENTATION_OFF). Its heading is SetHeadingDrift's.
void SetOrientation(ReplayCar& car, const std::array<float, 3>& right, const std::array<float, 3>& up,
                    const std::array<float, 3>& forward);
// car's heading_deg and drift_deg from the x, z of its forward row (the third of offsets::SIM_ORIENTATION_OFF's rows) and of its velocity
void SetHeadingDrift(ReplayCar& car, float fx, float fz, float vx, float vz);

// `car`, or if it was read rewound, `again` (the same car read a few ms later) moved back to car's clock. Online the
// game keeps putting each car back 50-300 ms for under 4 ms, several times a second (most likely replaying it from the
// server's correction); a sample of that showed as a jump back and a snap forward (measured 2026-12-26).
ReplayCar WithoutRewind(const ReplayCar& car, ReplayCar again);

// The lap fields of `cars`, for the lap tracker (read once a tick, shared with the replay).
std::vector<LapReading> LapReadings(const std::vector<ReplayCar>& cars);

// A car put back on the road: when (race clock), where it was the poll before, where it landed.
struct ReplayReset {
    int t_ms = 0;
    std::array<float, 3> from{}, to{};
};

// Records every racer about four times a second (plus, at Take(), a sample exactly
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
    // wallMs: a steady clock in ms, to time the one sample taken after the race clock freezes.
    // Returns true when a race starts (or starts over) this tick: the green light of a race this client drives.
    bool Observe(bool raceStarted, const std::vector<ReplayCar>& cars, LapSplitTracker& laps, int64_t wallMs);

    // The replay JSON, before PackReplay, for `players`, in finishing order (the API's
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
    int64_t lastSampleWall_ = 0;             // wallMs of the last sample
    int64_t lastTickWall_ = 0;               // wallMs of the last Observe
    int64_t lastAdvanceWall_ = 0;            // wallMs when the slot timers last moved
    int heldSamples_ = 0;                    // samples since then (see Observe)
    bool extraTail_ = false;                 // the last sample is the one past the freeze (see Observe)
    std::vector<std::map<int, ReplayCar>> samples_;  // per sample: slot -> state
    std::map<int, std::vector<ReplayReset>> resets_; // slot -> its resets, in order
    std::map<int, std::set<int>> crossings_; // slot -> its line crossings seen on the per-frame clock (some skipped)
};

}  // namespace wreckfest_telemetry
