#include "replay/ReplayRecorder.h"

#include <algorithm>
#include <cmath>

namespace wreckfest_telemetry {

namespace {

constexpr int kSampleMs = 500;        // every poll (WorkerThread's kPollIntervalSeconds)
constexpr int kStartWindowMs = 10000;   // timers must start moving below this to count as a race start
constexpr int kRestartJumpMs = 5000;    // the clock going back this far = a new race
constexpr size_t kMaxSamples = 2 * 60 * 60 * 2;  // two hours, a safety cap

// The cars at clock t, between sample a (at ta) and b (at tb): position and speed linear, the rest from the nearer
// sample. A car seen in only one of them, or reset in between, is as the nearer sample has it.
std::map<int, ReplayCar> Between(const std::map<int, ReplayCar>& a, int ta, const std::map<int, ReplayCar>& b, int tb,
                                 int t, const std::map<int, std::vector<ReplayReset>>& resets) {
    float f = static_cast<float>(t - ta) / (tb - ta);
    std::map<int, ReplayCar> out = f < 0.5f ? a : b;
    for (auto& [slot, c] : out) {
        auto ia = a.find(slot), ib = b.find(slot);
        if (ia == a.end() || ib == b.end() || !ia->second.has_car || !ib->second.has_car) continue;
        auto own = resets.find(slot);
        if (own != resets.end() && std::any_of(own->second.begin(), own->second.end(),
                                               [&](const ReplayReset& r) { return ta < r.t_ms && r.t_ms <= tb; })) {
            continue;
        }
        auto lerp = [f](float p, float q) { return p + (q - p) * f; };
        const ReplayCar &p = ia->second, &q = ib->second;
        c.x = lerp(p.x, q.x), c.y = lerp(p.y, q.y), c.z = lerp(p.z, q.z), c.speed_kmh = lerp(p.speed_kmh, q.speed_kmh);
    }
    return out;
}

}  // namespace

void SetOrientation(ReplayCar& car, const std::array<float, 3>& right, const std::array<float, 3>& up,
                    const std::array<float, 3>& forward) {
    constexpr float kDegreesPerRadian = 57.2957795f;
    float forwardLength = std::sqrt(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
    if (forwardLength <= 0) return;
    float noseRise = std::clamp(forward[1] / forwardLength, -1.0f, 1.0f);
    car.pitch = std::asin(noseRise) * kDegreesPerRadian;
    car.yaw = std::atan2(forward[0], forward[2]) * kDegreesPerRadian;
    car.roll = std::atan2(-right[1], up[1]) * kDegreesPerRadian;   // the right side's drop against the roof's rise
}

std::vector<LapReading> LapReadings(const std::vector<ReplayCar>& cars) {
    std::vector<LapReading> out;
    out.reserve(cars.size());
    for (const auto& c : cars) out.push_back({c.slot, c.lap_counter, c.last_lap_ms, c.total_time_ms});
    return out;
}

void ReplayRecorder::Clear() {
    recording_ = false;
    lastClock_ = -1;
    running_.clear();
    times_.clear();
    samples_.clear();
    resets_.clear();
}

void ReplayRecorder::Observe(bool raceStarted, const std::vector<ReplayCar>& cars, LapSplitTracker& laps) {
    // the green light: lap timers moving, all the moving ones still near zero (a seat left over from an
    // earlier race can keep a stale timer, but it doesn't move)
    bool moving = false, nearZero = true;
    int maxTimer = 0;
    std::set<int> movedNow;
    std::map<int, ReplayCar> before;   // each slot's state last tick
    before.swap(prevCar_);
    for (const auto& c : cars) prevCar_[c.slot] = c;
    for (const auto& c : cars) {
        auto prev = before.find(c.slot);
        if (prev == before.end() || c.lap_timer_ms <= prev->second.lap_timer_ms) continue;
        moving = true;
        movedNow.insert(c.slot);
        if (c.lap_timer_ms >= kStartWindowMs || c.lap_counter > 1) nearZero = false;
        maxTimer = std::max(maxTimer, c.lap_timer_ms);
    }
    bool starting = raceStarted && moving && nearZero;

    // start, or start over when a race starts behind the recorded clock (restart, or the next race)
    if (starting && (!recording_ || maxTimer < lastClock_ - kRestartJumpMs)) {
        Clear();
        laps.Clear();   // no laps done yet; a seat's counter needn't go backwards between races to drop its old ones
        recording_ = true;
    }
    if (!recording_ || !raceStarted) return;
    running_.insert(movedNow.begin(), movedNow.end());

    int clock = -1;
    for (const auto& c : cars) {
        if (running_.count(c.slot)) clock = std::max(clock, laps.CompletedMs(c.slot) + c.lap_timer_ms);
    }

    // a reset: the car's resetting flag comes on (the tick it lands); it was where it was last tick. A flag already on
    // last tick (cars waiting on the grid at the green light) isn't a new reset.
    for (const auto& c : cars) {
        auto prev = before.find(c.slot);
        if (clock < 0 || !c.has_car || !c.resetting || prev == before.end() || !prev->second.has_car ||
            prev->second.resetting) {
            continue;
        }
        const ReplayCar& from = prev->second;
        resets_[c.slot].push_back({clock, {from.x, from.y, from.z}, {c.x, c.y, c.z}});
    }

    if (clock <= lastClock_) return;  // frozen (race over) or a stale tick: nothing new
    lastClock_ = clock;

    if (samples_.size() >= kMaxSamples) return;
    if (!times_.empty() && clock - times_.back() < kSampleMs - 50) return;  // a poll early by a few ms still counts
    times_.push_back(clock);
    auto& sample = samples_.emplace_back();
    for (const auto& c : cars) sample[c.slot] = c;
}

std::optional<nlohmann::json> ReplayRecorder::Take(const std::vector<PlayerResult>& players, const LapSplitTracker& laps) {
    if (times_.size() < 2) {
        Clear();
        return std::nullopt;
    }
    std::vector<const PlayerResult*> ordered;
    for (const auto& p : players) ordered.push_back(&p);
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const PlayerResult* a, const PlayerResult* b) { return a->position < b->position; });

    // lap times: the resolved ones (cross-checked, final lap included) when Resolve could vouch for them, else
    // the laps seen (the final lap never shows as one; see LapSplitTracker::Resolve)
    const std::vector<int> none;
    auto lapsOf = [&](const PlayerResult* p) -> const std::vector<int>& {
        return !p->lap_times_ms.empty() ? p->lap_times_ms : p->slot_index ? laps.Splits(*p->slot_index) : none;
    };

    // a sample exactly at every racer's every line crossing (lap ends, finish included), between the polls around it
    std::set<int> lineTimes;
    for (const auto* p : ordered) {
        int end = 0;
        for (int ms : lapsOf(p)) lineTimes.insert(end += ms);
    }
    for (int t : lineTimes) {
        auto it = std::lower_bound(times_.begin(), times_.end(), t);
        if (it == times_.begin() || it == times_.end() || *it == t) continue;  // outside the recording, or sampled
        auto i = it - times_.begin();
        auto sample = Between(samples_[i - 1], times_[i - 1], samples_[i], times_[i], t, resets_);
        times_.insert(it, t);
        samples_.insert(samples_.begin() + i, std::move(sample));
    }

    auto racers = nlohmann::json::array();
    for (const auto* p : ordered) {
        // every roster entry gets a racer, all nulls if unrecorded, so racers[i] stays roster entry i
        nlohmann::json x = nlohmann::json::array(), y = x, z = x, kmh = x, gear = x, pos = x, slip = x, hp = x, dmg = x,
                       pitch = x, roll = x, yaw = x, vy = x;
        for (const auto& sample : samples_) {
            auto it = p->slot_index ? sample.find(*p->slot_index) : sample.end();
            if (it != sample.end() && it->second.has_damage) {
                // whole percent, rounded up like the HUD (68.2 shows 69); the 0.001 keeps a float 93.0000001 at 93
                hp.push_back(std::lround(std::ceil(it->second.health * 100 - 0.001f)));
                auto sectors = nlohmann::json::array();
                for (float s : it->second.sectors) sectors.push_back(std::min(999L, std::lround(s * 100)));
                dmg.push_back(sectors);
            } else {
                hp.push_back(nullptr);
                dmg.push_back(nullptr);
            }
            if (it == sample.end() || !it->second.has_car) {
                for (auto* a : {&x, &y, &z, &kmh, &gear, &pos, &slip, &pitch, &roll, &yaw, &vy}) a->push_back(nullptr);
                continue;
            }
            const ReplayCar& c = it->second;
            x.push_back(std::lround(c.x * 10));  // decimeters
            y.push_back(std::lround(c.y * 10));
            z.push_back(std::lround(c.z * 10));
            kmh.push_back(std::lround(c.speed_kmh));
            pitch.push_back(std::lround(c.pitch));  // whole degrees
            roll.push_back(std::lround(c.roll));
            yaw.push_back(std::lround(c.yaw));
            vy.push_back(std::lround(c.vertical_mps * 10));  // decimeters a second
            gear.push_back(c.gear);
            pos.push_back(c.position);
            auto wheels = nlohmann::json::array();
            for (float s : c.slip) wheels.push_back(std::min(999L, std::lround(std::fabs(s) * 100)));  // whole percent
            slip.push_back(wheels);
        }
        const std::vector<int>& lapsMs = lapsOf(p);
        auto resets = nlohmann::json::array();
        auto own = p->slot_index ? resets_.find(*p->slot_index) : resets_.end();
        if (own != resets_.end()) {
            auto decimeters = [](const std::array<float, 3>& at) {
                return nlohmann::json::array({std::lround(at[0] * 10), std::lround(at[1] * 10), std::lround(at[2] * 10)});
            };
            for (const auto& r : own->second) {
                resets.push_back({{"t_ms", r.t_ms}, {"from", decimeters(r.from)}, {"to", decimeters(r.to)}});
            }
        }
        racers.push_back({{"x", x}, {"y", y}, {"z", z}, {"kmh", kmh}, {"gear", gear}, {"pos", pos}, {"slip", slip},
                          {"hp", hp}, {"dmg", dmg}, {"pitch", pitch}, {"roll", roll}, {"yaw", yaw}, {"vy", vy}, {"laps_ms", lapsMs}, {"resets", resets}});
    }
    nlohmann::json out = {{"version", kReplayFormatVersion}, {"t_ms", times_}, {"racers", racers}};
    Clear();
    return out;
}

}  // namespace wreckfest_telemetry
