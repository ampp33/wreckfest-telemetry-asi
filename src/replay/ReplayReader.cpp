#include "replay/ReplayReader.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "memory/Offsets.h"
#include "memory/ProcessMemory.h"
#include "tuning/AssemblyTuning.h"

namespace wreckfest_telemetry {

using namespace offsets;

namespace {

// slot -> sim object, via each sim's car assembly ("vehicle/NN/...")
std::map<int, uintptr_t> SimsBySlot(uintptr_t moduleBase, uintptr_t tableBase) {
    std::map<int, uintptr_t> out;
    for (int i = 0; i < RACE_SIM_ARRAY_LEN; ++i) {
        auto sim = ReadU64(moduleBase + RACE_SIM_ARRAY_OFF + i * 8);
        if (!sim || *sim < 0x10000) continue;
        auto record = ReadU64(*sim + SIM_PLAYER_RECORD_OFF);
        if (!record || *record < 0x10000) continue;
        auto idx = ReadI32(*record + RECORD_ASSEMBLY_IDX_OFF);
        if (!idx || *idx <= 0 || static_cast<uint32_t>(*idx) >= REGISTRY_CAPACITY) continue;
        auto name = ReadCString(tableBase + NAME_ARR_OFF + static_cast<uint64_t>(*idx) * REGISTRY_STRIDE, 160);
        auto parsed = name ? ParseAssemblyName(*name) : std::nullopt;
        if (parsed) out.emplace(parsed->slot, static_cast<uintptr_t>(*sim));
    }
    return out;
}

bool ReadCar(uintptr_t sim, ReplayCar& car) {
    std::optional<float> v[10];
    for (int k = 0; k < 3; ++k) {
        v[k] = ReadF32(sim + SIM_POSITION_OFF + k * 4);
        v[3 + k] = ReadF32(sim + SIM_VELOCITY_OFF + k * 4);
    }
    for (int w = 0; w < 4; ++w) v[6 + w] = ReadF32(sim + SIM_WHEEL_SLIP_OFF + w * SIM_WHEEL_STRIDE);
    auto gear = ReadI32(sim + SIM_GEAR_OFF);
    if (!gear) return false;
    for (auto& f : v) {
        if (!f || !std::isfinite(*f)) return false;
    }
    car.x = *v[0], car.y = *v[1], car.z = *v[2];
    car.speed_kmh = std::sqrt(*v[3] * *v[3] + *v[4] * *v[4] + *v[5] * *v[5]) * 3.6f;
    car.gear = *gear;
    for (int w = 0; w < 4; ++w) car.slip[w] = *v[6 + w];
    return true;
}

}  // namespace

std::vector<ReplayCar> ReadReplayCars(uintptr_t moduleBase, uintptr_t tableBase, const std::vector<uintptr_t>& slotAddrs) {
    std::vector<ReplayCar> out;
    if (slotAddrs.empty()) return out;
    auto sims = tableBase ? SimsBySlot(moduleBase, tableBase) : std::map<int, uintptr_t>{};
    const uintptr_t slot0 = *std::min_element(slotAddrs.begin(), slotAddrs.end());  // as ScrapePlayers
    for (uintptr_t addr : slotAddrs) {
        auto playerPtr = ReadU64(addr + OFF_PLAYER_PTR);
        if (!playerPtr || *playerPtr < MIN_HEAP_PTR) continue;  // empty seat
        auto name = ReadCString(*playerPtr + POFF_NAME);
        if (!name || name->empty()) continue;
        auto word = ReadI32(addr + OFF_FINISHED_FLAG);
        auto timer = ReadI32(addr + OFF_CURRENT_LAP);
        auto last = ReadI32(addr + OFF_LAST_LAP);
        if (!word || !timer || !last) continue;
        ReplayCar car;
        car.slot = static_cast<int>((addr - slot0) / SLOT_STRIDE);
        car.position = (*word & 0xff) + 1;
        car.lap_counter = (*word >> 8) & 0xff;
        car.lap_timer_ms = *timer;
        car.last_lap_ms = *last;
        auto sim = sims.find(car.slot);
        car.has_car = sim != sims.end() && ReadCar(sim->second, car);
        out.push_back(car);
    }
    return out;
}

}  // namespace wreckfest_telemetry
