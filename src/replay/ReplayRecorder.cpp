#include "replay/ReplayRecorder.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace wreckfest_telemetry {

namespace {

constexpr int kSampleMs = 250;        // every poll (WorkerThread's kPollIntervalSeconds)
constexpr int kStartWindowMs = 10000;   // timers must start moving below this to count as a race start
constexpr int kRestartJumpMs = 5000;    // the clock going back this far = a new race
constexpr int kMaxClockGapMs = 2000;    // a bigger gap between the server's clock and this client's isn't believed
constexpr int kSlotHoldMs = 450;       // online the slot timers step every ~384 ms: held still longer than this, they stopped
constexpr int kClockSlackMs = 100;     // a per-frame clock advancing this much less than wall time stopped mid-tick
// A frame writes the race clock, then runs its physics: positions read beside clock C are the cars at C + one 16 ms
// tick (measured online 2026-12-09, Drytown: the game's own crossing times sit 17.5-19 ms after the clock-C reading)
constexpr int kTickMs = 16;
constexpr size_t kMaxSamples = 2 * 60 * 60 * 4;  // two hours, a safety cap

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
    car.roll = std::atan2(-right[1], up[1]) * kDegreesPerRadian;   // the right side's drop against the roof's rise
}

void SetHeadingDrift(ReplayCar& car, float fx, float fz, float vx, float vz) {
    constexpr float kDeg = 57.29578f;
    constexpr float kStillMs = 5 / 3.6f;  // below 5 km/h the velocity's direction is mostly noise
    float heading = std::atan2(fx, fz) * kDeg;
    car.heading_deg = heading < 0 ? heading + 360 : heading;
    if (std::hypot(vx, vz) < kStillMs) {
        car.drift_deg = 0;
        return;
    }
    float d = std::atan2(vx, vz) * kDeg - heading;
    car.drift_deg = d > 180 ? d - 360 : d <= -180 ? d + 360 : d;
}

ReplayCar WithoutRewind(const ReplayCar& car, ReplayCar again) {
    constexpr float kRadiansPerDegree = 1 / 57.29578f;
    constexpr float kRewoundSeconds = 0.040f;   // more than the car can move between the two reads
    constexpr float kStillMps = 5 / 3.6f;       // slower, the direction is noise (see SetHeadingDrift) and a rewind hardly shows
    const float speed = again.speed_kmh / 3.6f, vy = again.vertical_mps;
    const float flat = std::sqrt(std::max(0.0f, speed * speed - vy * vy));
    if (!car.has_car || !again.has_car || flat < kStillMps) return car;
    const float course = (again.heading_deg + again.drift_deg) * kRadiansPerDegree;
    const float vx = flat * std::sin(course), vz = flat * std::cos(course);
    // seconds of travel from car to again, and how many of them really passed
    const float ahead = ((again.x - car.x) * vx + (again.y - car.y) * vy + (again.z - car.z) * vz) / (speed * speed);
    const float passed = car.race_clock_ms >= 0 && again.race_clock_ms >= 0 ? (again.race_clock_ms - car.race_clock_ms) / 1000.0f : 0;
    if (ahead - passed < kRewoundSeconds) return car;
    again.x -= vx * passed, again.y -= vy * passed, again.z -= vz * passed;
    again.race_clock_ms = car.race_clock_ms, again.lap_start_ms = car.lap_start_ms;
    return again;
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
    crossings_.clear();
    extraTail_ = false;
    heldSamples_ = 0;
}

bool ReplayRecorder::Observe(bool raceStarted, const std::vector<ReplayCar>& cars, LapSplitTracker& laps,
                             int64_t wallMs) {
    // the green light: lap timers moving, all the moving ones still near zero (a seat left over from an
    // earlier race can keep a stale timer, but it doesn't move)
    bool moving = false, nearZero = true;
    int maxTimer = 0;
    std::set<int> movedNow;
    std::map<int, ReplayCar> before;   // each slot's state last tick
    before.swap(prevCar_);
    for (const auto& c : cars) prevCar_[c.slot] = c;
    const int64_t tickMs = wallMs - lastTickWall_;   // since `before`
    lastTickWall_ = wallMs;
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
    const bool started = starting && (!recording_ || maxTimer < lastClock_ - kRestartJumpMs);
    if (started) {
        Clear();
        laps.Clear();   // no laps done yet; a seat's counter needn't go backwards between races to drop its old ones
        recording_ = true;
    }
    if (!recording_ || !raceStarted) return started;
    running_.insert(movedNow.begin(), movedNow.end());
    for (const auto& c : cars) {
        if (running_.count(c.slot) && c.lap_start_ms > 0) crossings_[c.slot].insert(c.lap_start_ms);
    }

    int clock = -1;
    for (const auto& c : cars) {
        if (running_.count(c.slot)) clock = std::max(clock, laps.CompletedMs(c.slot) + c.lap_timer_ms);
    }
    // what samples and resets are timed by: the per-frame race clock, as the positions are read the same frame;
    // online the slot timers above step only every ~384 ms (they still tell when the race starts and restarts).
    // Within a second of them, or it's not trusted. Each car's stops at its finish, so it counts only if it ran
    // the whole time since last tick: when the last human finishes (offline every car's stops then, the AI's
    // results simulated) the cars drive on, and a clock that stopped mid-tick would time their later positions.
    int frameClock = -1;
    bool anyFrameClock = false;
    for (const auto& c : cars) {
        if (!running_.count(c.slot) || c.race_clock_ms < 0 || std::abs(c.race_clock_ms - clock) >= 1000) continue;
        anyFrameClock = true;
        auto prev = before.find(c.slot);
        if (prev != before.end() && prev->second.race_clock_ms >= 0 &&
            c.race_clock_ms - prev->second.race_clock_ms >= tickMs - kClockSlackMs) {
            frameClock = std::max(frameClock, c.race_clock_ms);
        }
    }
    // every per-frame clock stopped since last tick: the race is over (or paused)
    const bool stopped = anyFrameClock && frameClock < 0;
    const int stamp = frameClock >= 0 ? frameClock + kTickMs : clock;

    // a reset: the car's resetting flag comes on (the tick it lands); it was where it was last tick. A flag already on
    // last tick (cars waiting on the grid at the green light) isn't a new reset.
    for (const auto& c : cars) {
        auto prev = before.find(c.slot);
        if (clock < 0 || !c.has_car || !c.resetting || prev == before.end() || !prev->second.has_car ||
            prev->second.resetting) {
            continue;
        }
        const ReplayCar& from = prev->second;
        resets_[c.slot].push_back({stamp, {from.x, from.y, from.z}, {c.x, c.y, c.z}});
    }

    if (clock > lastClock_) {
        lastAdvanceWall_ = wallMs;
        heldSamples_ = 0;
    }
    // between two steps of the online slot timers, or just past the finish: sampled, and Take drops it if the latter
    const bool held = clock <= lastClock_ && frameClock >= 0 && wallMs - lastAdvanceWall_ < kSlotHoldMs;
    const bool frozen = (clock <= lastClock_ && !held) || stopped;
    lastClock_ = std::max(lastClock_, clock);
    if (frozen) {
        // the last human crossed the line since the last sample (or the game is paused, or a stale tick). The cars
        // still drive on, so one more sample, timed by wall time since the last one, for Take to put the crossings
        // since on the line; it then drops it.
        if (clock >= 0 && !extraTail_ && !times_.empty() && samples_.size() < kMaxSamples &&
            wallMs > lastSampleWall_) {
            times_.push_back(times_.back() + static_cast<int>(wallMs - lastSampleWall_));
            auto& sample = samples_.emplace_back();
            for (const auto& c : cars) sample[c.slot] = c;
            extraTail_ = true;
        }
        return started;
    }
    if (extraTail_) {  // the clock moved again: that was a pause, not the finish
        times_.pop_back();
        samples_.pop_back();
        extraTail_ = false;
    }

    if (samples_.size() >= kMaxSamples) return started;
    if (!times_.empty() && stamp - times_.back() < kSampleMs - 50) return started;  // a poll early by a few ms still counts
    lastSampleWall_ = wallMs;
    if (held) ++heldSamples_;
    times_.push_back(stamp);
    auto& sample = samples_.emplace_back();
    for (const auto& c : cars) sample[c.slot] = c;
    return started;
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

    // onto the lap times' clock: online they're the server's, and this client's per-frame clock started a little
    // later (offsets::LAP_RECORD_*), so a lap's end on it came that much earlier than its time says. The gap differs
    // per car (seen 244-253 ms on one server, steady per car within a few ms): each car's is the median over its
    // crossings seen, each paired with its nearest lap end (the record skips some, so never by index). The samples
    // move by the median car's; each lap end's sample puts its own car at its own crossing (below).
    auto median = [](std::vector<int> v) {
        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
        return v[v.size() / 2];
    };
    std::map<int, int> carGap;   // slot -> lap end (server) - crossing (this client)
    for (const auto* p : ordered) {
        auto seen = p->slot_index ? crossings_.find(*p->slot_index) : crossings_.end();
        if (seen == crossings_.end()) continue;
        std::vector<int> ends, gaps;
        int end = 0;
        for (int ms : lapsOf(p)) ends.push_back(end += ms);
        for (int crossed : seen->second) {
            int best = kMaxClockGapMs;
            for (int e : ends) {
                if (std::abs(e - crossed) < std::abs(best)) best = e - crossed;
            }
            if (std::abs(best) < kMaxClockGapMs) gaps.push_back(best);
        }
        if (!gaps.empty()) carGap[*p->slot_index] = median(gaps);
    }
    int gap = 0;
    if (!carGap.empty()) {
        std::vector<int> all;
        for (const auto& [slot, g] : carGap) all.push_back(g);
        gap = median(all);
        for (int& t : times_) t += gap;
        for (auto& [slot, list] : resets_) {
            for (auto& r : list) r.t_ms += gap;
        }
    }

    // the cars between the samples around clock t, or nullopt outside the recording
    auto at = [&](int t) -> std::optional<std::map<int, ReplayCar>> {
        auto it = std::lower_bound(times_.begin(), times_.end(), t);
        if (it == times_.begin() || it == times_.end()) return std::nullopt;
        auto i = it - times_.begin();
        return Between(samples_[i - 1], times_[i - 1], samples_[i], times_[i], t, resets_);
    };
    // a sample exactly at every racer's every line crossing (lap ends, finish included), between the polls around it;
    // the car crossing then is where it was at its own crossing (its gap, not the median's)
    std::map<int, std::vector<int>> lineTimes;   // lap end -> the slots crossing then
    for (const auto* p : ordered) {
        int end = 0;
        for (int ms : lapsOf(p)) lineTimes[end += ms].push_back(p->slot_index ? *p->slot_index : -1);
    }
    for (const auto& [t, slots] : lineTimes) {
        auto it = std::lower_bound(times_.begin(), times_.end(), t);
        if (it == times_.begin() || it == times_.end() || *it == t) continue;  // outside the recording, or sampled
        auto sample = *at(t);
        for (int slot : slots) {
            auto own = carGap.find(slot);
            if (own == carGap.end() || own->second == gap) continue;
            auto then = at(t - own->second + gap);
            auto car = then ? then->find(slot) : sample.end();
            if (then && car != then->end()) sample[slot] = car->second;
        }
        auto i = std::lower_bound(times_.begin(), times_.end(), t) - times_.begin();
        times_.insert(times_.begin() + i, t);
        samples_.insert(samples_.begin() + i, std::move(sample));
    }
    if (extraTail_) {  // past the finish: only there to place the last crossing
        times_.pop_back();
        samples_.pop_back();
    }
    const int lastLine = lineTimes.empty() ? -1 : lineTimes.rbegin()->first;
    for (; heldSamples_ > 0 && !times_.empty() && times_.back() > lastLine; --heldSamples_) {
        times_.pop_back();
        samples_.pop_back();
    }

    auto racers = nlohmann::json::array();
    for (const auto* p : ordered) {
        // every roster entry gets a racer, all nulls if unrecorded, so racers[i] stays roster entry i
        nlohmann::json x = nlohmann::json::array(), y = x, z = x, kmh = x, hdg = x, drift = x, gear = x, pos = x,
                       slip = x, hp = x, dmg = x, pitch = x, roll = x, vy = x;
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
                for (auto* a : {&x, &y, &z, &kmh, &hdg, &drift, &gear, &pos, &slip, &pitch, &roll, &vy}) a->push_back(nullptr);
                continue;
            }
            const ReplayCar& c = it->second;
            x.push_back(std::lround(c.x * 10));  // decimeters
            y.push_back(std::lround(c.y * 10));
            z.push_back(std::lround(c.z * 10));
            kmh.push_back(std::lround(c.speed_kmh));
            hdg.push_back(std::lround(c.heading_deg) % 360);  // whole degrees
            drift.push_back(std::lround(c.drift_deg));
            pitch.push_back(std::lround(c.pitch));  // whole degrees
            roll.push_back(std::lround(c.roll));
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
        racers.push_back({{"x", x}, {"y", y}, {"z", z}, {"kmh", kmh}, {"hdg", hdg}, {"drift", drift}, {"gear", gear},
                          {"pos", pos}, {"slip", slip}, {"hp", hp}, {"dmg", dmg}, {"pitch", pitch}, {"roll", roll}, {"vy", vy},
                          {"laps_ms", lapsMs}, {"resets", resets}});
    }
    nlohmann::json out = {{"version", kReplayFormatVersion}, {"t_ms", times_}, {"racers", racers}};
    Clear();
    return out;
}

}  // namespace wreckfest_telemetry
