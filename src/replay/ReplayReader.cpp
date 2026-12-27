#include "replay/ReplayReader.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <map>

#include "memory/Offsets.h"
#include "memory/ProcessMemory.h"
#include "strings/HashRegistry.h"
#include "tuning/AssemblyTuning.h"

namespace wreckfest_telemetry {

using namespace offsets;

namespace {

// Between a car's two reads (see WithoutRewind). Replayed over three online recordings (250,000 polls), 4 ms took the
// rewound samples from about 1% to 0.002% at most; longer gaps did no better.
constexpr DWORD kRereadMs = 4;

struct SimRef {
    uintptr_t sim;
    int index;  // in the sim array, and so in the lap record array
};

// slot -> sim object, via each sim's car assembly ("vehicle/NN/...")
std::map<int, SimRef> SimsBySlot(uintptr_t moduleBase, uintptr_t tableBase) {
    std::map<int, SimRef> out;
    for (int i = 0; i < RACE_SIM_ARRAY_LEN; ++i) {
        auto sim = ReadU64(moduleBase + RACE_SIM_ARRAY_OFF + i * 8);
        if (!sim || *sim < 0x10000) continue;
        auto record = ReadU64(*sim + SIM_PLAYER_RECORD_OFF);
        if (!record || *record < 0x10000) continue;
        auto idx = ReadI32(*record + RECORD_ASSEMBLY_IDX_OFF);
        if (!idx || *idx <= 0 || static_cast<uint32_t>(*idx) >= REGISTRY_CAPACITY) continue;
        auto name = ReadCString(tableBase + NAME_ARR_OFF + static_cast<uint64_t>(*idx) * REGISTRY_STRIDE, 160);
        auto parsed = name ? ParseAssemblyName(*name) : std::nullopt;
        if (parsed) out.emplace(parsed->slot, SimRef{static_cast<uintptr_t>(*sim), i});
    }
    return out;
}

// the per-frame race clock and lap start from sim `index`'s lap record into `car`, if it's there
void ReadLapRecord(uintptr_t moduleBase, int index, ReplayCar& car) {
    auto rec = ReadU64(moduleBase + LAP_RECORD_ARRAY_OFF + index * 8);
    if (!rec || *rec < 0x10000) return;
    auto own = ReadI32(*rec);
    auto start = ReadI32(*rec + LAP_RECORD_LAP_START_OFF);
    auto clock = ReadI32(*rec + LAP_RECORD_CLOCK_OFF);
    if (!own || *own != index || !start || !clock || *start < 0 || *clock < *start) return;
    car.lap_start_ms = *start;
    car.race_clock_ms = *clock;
}

bool ReadCar(uintptr_t sim, ReplayCar& car) {
    std::optional<float> v[10];
    for (int k = 0; k < 3; ++k) {
        v[k] = ReadF32(sim + SIM_POSITION_OFF + k * 4);
        v[3 + k] = ReadF32(sim + SIM_VELOCITY_OFF + k * 4);
    }
    for (int w = 0; w < 4; ++w) v[6 + w] = ReadF32(sim + SIM_WHEEL_SLIP_OFF + w * SIM_WHEEL_STRIDE);
    std::array<std::array<float, 3>, 3> rows{};   // right, up, forward
    for (int row = 0; row < 3; ++row) {
        for (int k = 0; k < 3; ++k) {
            auto f = ReadF32(sim + SIM_ORIENTATION_OFF + row * SIM_MATRIX_ROW_STRIDE + k * 4);
            if (!f || !std::isfinite(*f)) return false;
            rows[row][k] = *f;
        }
    }
    auto gear = ReadI32(sim + SIM_GEAR_OFF);
    auto flags = ReadI32(sim + SIM_FLAGS_OFF);
    if (!gear || !flags) return false;
    for (auto& f : v) {
        if (!f || !std::isfinite(*f)) return false;
    }
    car.x = *v[0], car.y = *v[1], car.z = *v[2];
    car.speed_kmh = std::sqrt(*v[3] * *v[3] + *v[4] * *v[4] + *v[5] * *v[5]) * 3.6f;
    car.vertical_mps = *v[4];
    car.gear = *gear;
    car.resetting = (static_cast<uint32_t>(*flags) & SIM_RESETTING_BIT) != 0;
    for (int w = 0; w < 4; ++w) car.slip[w] = *v[6 + w];
    SetOrientation(car, rows[0], rows[1], rows[2]);
    SetHeadingDrift(car, rows[2][0], rows[2][2], *v[3], *v[5]);   // the forward row's x, z
    return true;
}

// car `slot`'s health and sector damage from the damage_tracker block's data (see offsets::DAMAGE_*)
void ReadDamage(uintptr_t damageData, int slot, ReplayCar& car) {
    uintptr_t cd = damageData + static_cast<uint64_t>(slot) * DAMAGE_CAR_STRIDE;
    auto maxHp = ReadI32(cd + DAMAGE_MAX_HP_OFF);
    auto hp = ReadF32(cd + DAMAGE_HP_OFF);
    auto sectors = ReadU64(cd + DAMAGE_SECTORS_OFF);
    auto count = ReadI32(cd + DAMAGE_SECTORS_OFF + 8);
    if (!maxHp || *maxHp <= 0 || !hp || !std::isfinite(*hp) || !sectors || !count || *count <= 0 ||
        *count > DAMAGE_MAX_SECTORS) {
        return;  // an empty seat (0 sectors) or not readable
    }
    std::vector<float> dmg(*count, 0.0f);
    for (int s = 0; s < *count; ++s) {  // by position: online the id field reads 0 for every sector
        auto norm = ReadF32(*sectors + static_cast<uint64_t>(s) * DAMAGE_SECTOR_STRIDE + DAMAGE_SECTOR_NORM_OFF);
        if (!norm || !std::isfinite(*norm)) return;
        dmg[s] = *norm;
    }
    car.health = std::clamp(*hp / static_cast<float>(*maxHp), 0.0f, 1.0f);
    car.sectors = std::move(dmg);
    car.has_damage = true;
}

}  // namespace

std::vector<ReplayCar> ReadReplayCars(uintptr_t moduleBase, uintptr_t tableBase, const std::vector<uintptr_t>& slotAddrs) {
    std::vector<ReplayCar> out;
    if (slotAddrs.empty()) return out;
    auto sims = tableBase ? SimsBySlot(moduleBase, tableBase) : std::map<int, SimRef>{};
    uintptr_t damageData = 0;  // 0 = no damage data this tick
    int damageCount = 0;
    if (auto desc = tableBase ? HashRegistryLookup(tableBase, DAMAGE_REGISTRY_NAME) : std::nullopt; desc && *desc >= 0x10000) {
        auto data = ReadU64(*desc);
        auto count = ReadI32(*desc + 8);
        if (data && *data >= 0x10000 && count) damageData = static_cast<uintptr_t>(*data), damageCount = *count;
    }
    const uintptr_t slot0 = *std::min_element(slotAddrs.begin(), slotAddrs.end());  // as ScrapePlayers
    for (uintptr_t addr : slotAddrs) {
        auto playerPtr = ReadU64(addr + OFF_PLAYER_PTR);
        if (!playerPtr || *playerPtr < MIN_HEAP_PTR) continue;  // empty seat
        auto name = ReadCString(*playerPtr + POFF_NAME);
        if (!name || name->empty()) continue;
        auto word = ReadI32(addr + OFF_FINISHED_FLAG);
        auto timer = ReadI32(addr + OFF_CURRENT_LAP);
        auto last = ReadI32(addr + OFF_LAST_LAP);
        auto total = ReadI32(addr + OFF_TOTAL_TIME);
        if (!word || !timer || !last || !total) continue;
        ReplayCar car;
        car.slot = static_cast<int>((addr - slot0) / SLOT_STRIDE);
        car.position = (*word & 0xff) + 1;
        car.lap_counter = (*word >> 8) & 0xff;
        car.lap_timer_ms = *timer;
        car.last_lap_ms = *last;
        car.total_time_ms = *total;
        auto sim = sims.find(car.slot);
        car.has_car = sim != sims.end() && ReadCar(sim->second.sim, car);
        if (sim != sims.end()) ReadLapRecord(moduleBase, sim->second.index, car);
        if (damageData && car.slot < damageCount) ReadDamage(damageData, car.slot, car);
        out.push_back(car);
    }
    if (std::none_of(out.begin(), out.end(), [](const ReplayCar& c) { return c.has_car; })) return out;
    Sleep(kRereadMs);
    for (auto& car : out) {
        if (!car.has_car) continue;
        const SimRef& sim = sims.at(car.slot);
        ReplayCar again = car;
        again.has_car = ReadCar(sim.sim, again);
        ReadLapRecord(moduleBase, sim.index, again);
        car = WithoutRewind(car, std::move(again));
    }
    return out;
}

}  // namespace wreckfest_telemetry
