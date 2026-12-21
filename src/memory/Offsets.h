#pragma once

#include <cstdint>

// Struct offsets/constants for the live race-results slot array, ported
// from wreckfest_telemetry.py. Full discovery history lives in that repo's
// PROJECT.md; only the load-bearing usage notes are kept here.
namespace wreckfest_telemetry::offsets {

constexpr int SLOT_STRIDE = 272;
constexpr int MAX_PLAYERS = 24;

// The slot array is a block owned by the registry object SLOTS_REGISTRY_NAME,
// an array descriptor {u64 data, u32 count = 24, ...}; slot[0]'s anchor is
// CHAIN_ARRAY_OFFSET past data. Looked up by name because the module statics
// that point at it move between launches: module+0x2cbcde0 -> +0x1d84 broke,
// then module+0x2cc36b0 (found 2026-11-30) no longer resolved on 2026-12-01,
// when the descriptor was at module+0x2cce630 instead. Verified by name live
// 2026-12-01 in a 5-car race.
constexpr const char* SLOTS_REGISTRY_NAME = "gameplay_rule_data";
constexpr uint64_t CHAIN_ARRAY_OFFSET = 0x44;

// Offsets below are relative to a slot's total_time_ms address.
constexpr int OFF_TOTAL_TIME = 76;
constexpr int OFF_BEST_LAP = -4;
constexpr int OFF_CLASS_RATING = 16;
constexpr int OFF_SENTINEL_A = 20;  // always {65535, -1000000}
constexpr int OFF_PLAYER_PTR = 68;  // ptr64 -> player/car data block

// int32 at OFF_FINISHED_FLAG packs three fields:
//   byte 0 = finishing position (0-indexed, position = byte+1)
//   byte 1 = lap counter (real lap-completion count, not a finish flag)
//   bit 0x100 = low bit of byte 1 -- NOT a finish signal, just parity noise
constexpr int OFF_FINISHED_FLAG = -32;
constexpr int OFF_FINISH_POSITION = -32;  // byte 0 of the word above
constexpr int OFF_LAP_COUNTER = -31;      // byte 1
constexpr uint32_t FINISHED_BIT = 0x100;

constexpr int OFF_LAST_LAP = 8;     // most recently completed lap's time
constexpr int OFF_CURRENT_LAP = 4;  // still-running current lap timer, never a completed time

// Per-player status bitfield, populated only once results finalize.
constexpr int OFF_STATUS_FLAGS = -36;
// "Result classified" (finished/DNF/timed out). The real settled/not-settled
// signal -- terminal values are always odd, mid-race values always even.
constexpr uint32_t STATUS_CLASSIFIED_BIT = 0x01;
// "This racer did not finish". Verified reliable; no finisher has ever
// carried it.
constexpr uint32_t STATUS_DNF_BIT = 0x10;
// Marks a racer whose own run is complete. NOT an identity signal (does not
// mean "local player") -- only valid scoped to the already-identified local
// player, as a finality edge.
constexpr uint32_t STATUS_RUN_COMPLETE_BIT = 0x40;

constexpr int POFF_NAME = 0;  // offset from the player_ptr block to the name cstring

constexpr int32_t SENTINEL_A = 65535;
constexpr int32_t SENTINEL_B = -1000000;

constexpr int MIN_LAP_MS = 3000;
constexpr int MAX_LAP_MS = 3600000;
constexpr int MAX_TOTAL_MS = 36000000;
constexpr uint64_t MIN_HEAP_PTR = 0x10000000;

// Engine's global name -> object hash registry (every "system", e.g.
// event_settings, CLIENT).
constexpr uint64_t PTR_DAT_OFFSET = 0x127e7f8;   // module_base + this -> registry table_base
constexpr uint64_t BUCKET_ARR_OFF = 0x306020;    // table_base + this + bucket*8 -> head node ptr
constexpr uint64_t NAME_ARR_OFF = 0x40605c;      // table_base + this + idx*STRIDE -> registered name cstr
constexpr uint64_t OBJ_ARR_OFF = 0x406040;       // table_base + this + idx*STRIDE -> object ptr
constexpr int REGISTRY_STRIDE = 0x138;
// Entries scanned when listing the registry by name (it can't be walked by
// hash without the full name). Matches the 0x20000-bucket hash; a live
// session registers ~58k names, and the whole range is readable.
constexpr uint32_t REGISTRY_CAPACITY = 0x20000;

constexpr uint64_t EVENT_SETTINGS_TRACK_FIELD_OFF = 0xb0;       // -> "<track>_<variation>" cstr
constexpr uint64_t EVENT_SETTINGS_BASE_TRACK_FIELD_OFF = 0xa0;  // -> "<track>" cstr (no variation)
constexpr uint64_t EVENT_SETTINGS_LAP_COUNT_OFF = 0x108;
constexpr uint64_t EVENT_SETTINGS_OPPONENTS_OFF = 0x10c;
constexpr uint64_t EVENT_SETTINGS_GAME_MODE_OFF = 0x38;  // int32 game-mode enum, see race/GameMode.h
// Elimination race interval (int32 seconds): 0 = last place eliminated
// every lap, else every N seconds (the game offers 20/30/45/60/90/120).
// Verified live 2026-11-05 (0 and 20). Not read -- documented for reference.
constexpr uint64_t EVENT_SETTINGS_ELIMINATION_INTERVAL_OFF = 0x104;
constexpr uint64_t ENVIRONMENT_SYS_IDX_OFF = 0x18fbd08;  // module_base + this -> registry idx for track/environment system

// module_base + this -> int32, nonzero while the game is in Tournament
// Mode. The static behind the engine's own bgTournamentModeGet() (engine
// interface slot +0xe70 -> 0x1402cdd50: `cmp [0x14185648c], 0; setne al`;
// the setter at +0xe68 writes it, with 1 on "Enter Tournament Mode").
// Verified live 2026-11-05: 0 in the main menu and normal/online events,
// 1 from entering the Tournament menu through a tournament event's
// results, back to 0 on leaving.
constexpr uint64_t TOURNAMENT_MODE_FLAG_OFF = 0x185648c;

// module_base + this -> byte, 1 from the green light on. The static behind
// the engine's own bgIsRaceStarted() (engine interface slot +0xda8 ->
// 0x1402ca160: `movzx eax, byte [0x141854f66]`); the race-start call
// (slot +0xd98) sets it as it releases the cars, the race reset (+0xda0)
// clears it before they're put on the grid. Verified live 2026-12-01, local
// and online: 0 while cars sit at a staging spot, are placed on the grid
// and count down, and while spectating an online race whose lap timers
// run; 1 at "GO", the same moment this client's lap timers start.
constexpr uint64_t RACE_STARTED_FLAG_OFF = 0x1854f66;

// Driving-assist difficulty settings. Resolved through the hash registry by
// a name that is literally the persisted save file's own path
// ("save/assists.aids") -- this is the live object that file gets loaded
// into, a global settings singleton (unlike the Tune screen's per-widget
// objects, present for the whole session regardless of whether the Assists
// options screen was ever opened). All four fields are plain int32, no
// widget-hash indirection needed. Full 0-2 range verified live for all four
// by cycling each setting on-screen one step at a time.
constexpr const char* ASSISTS_REGISTRY_NAME = "save/assists.aids";
constexpr uint64_t ASSIST_SHIFTING_OFF = 0x00;   // 0=automatic, 1=manual, 2=manual+clutch
constexpr uint64_t ASSIST_ABS_OFF = 0x04;        // 0=off, 1=half, 2=full
constexpr uint64_t ASSIST_TCS_OFF = 0x08;        // 0=off, 1=half, 2=full
constexpr uint64_t ASSIST_STABILITY_OFF = 0x0c;  // 0=off, 1=half, 2=full

// Every racer's assists, online included: each other player's settings
// arrive as an "assists-<N>" object with the same layout as above (N is not
// the car slot). Reached per car through a static array of the race's
// simulation objects (filled by the ctor at 0x140305040's callers):
//   sim     = [module + RACE_SIM_ARRAY_OFF + i*8], i < RACE_SIM_ARRAY_LEN
//   record  = [sim + SIM_PLAYER_RECORD_OFF]
//   int32 [record + RECORD_ASSEMBLY_IDX_OFF] = registry index of the car's
//            "vehicle/NN/<car>/assembly.veas" -- the slot comes from NN,
//            array position isn't the slot
//   [record + RECORD_ASSISTS_OFF] = that racer's assists object
// Verified live 2026-11-08 (Proton/Steam, online, 2 humans + 2 AI) on the
// grid and on the results screen, each human's values matching what they
// set in-game.
constexpr uint64_t RACE_SIM_ARRAY_OFF = 0x183c2c8;
constexpr int RACE_SIM_ARRAY_LEN = 24;
constexpr uint64_t SIM_PLAYER_RECORD_OFF = 0xb38;
constexpr uint64_t RECORD_ASSEMBLY_IDX_OFF = 0x78;
constexpr uint64_t RECORD_ASSISTS_OFF = 0xf8;
// float32 kg: the car's weight as its garage stats panel shows it (armor included). Verified live 2026-12-13
// (Proton/Steam, online, 22 cars): local car = panel, two other humans' = their own panels (read in lb there).
// +0x8 before it is another, smaller mass of unknown meaning (not weight minus armor).
constexpr uint64_t SIM_WEIGHT_OFF = 0xaace0c;

// Live car state on the same sim objects, for the race replay (read ~1/s
// while racing). Verified live 2026-11-28/29 (Proton/Steam, solo and with
// 13 AI) against real shift points and an e-brake slide.
// The car's 4x4 world matrix, row-major, rows 16 bytes apart: right (0x7a0), up (0x7b0), forward (0x7c0), then the
// position row below. From the decompile: the sim's set-transform copies a 16-float matrix to 0x7a0..0x7dc, and the
// wheels' world points are local x*row0 + y*row1 + z*row2 + position. The forward row checked live 2026-12-10 (online,
// two cars): it lines up with the velocity while driving (median cos +0.98); pitch and roll from it looked right in
// replays 2026-12-20 (jumps, a rollover).
constexpr uint64_t SIM_ORIENTATION_OFF = 0x7a0;
constexpr uint64_t SIM_MATRIX_ROW_STRIDE = 0x10;
constexpr uint64_t SIM_POSITION_OFF = 0x7d0;  // 3 x float32 x, y, z meters (y up, left-handed)
constexpr uint64_t SIM_VELOCITY_OFF = 0x7e0;  // 3 x float32 m/s; speed = length * 3.6 km/h
constexpr uint64_t SIM_GEAR_OFF = 0xe44;      // int32: 0 neutral, -1 reverse
constexpr uint64_t SIM_WHEEL_SLIP_OFF = 0x9e4;  // float32 per wheel at + w*SIM_WHEEL_STRIDE, w 0-1 front, 2-3 rear
constexpr uint64_t SIM_WHEEL_STRIDE = 0x10;
// A word of state bits; SIM_RESETTING_BIT is on for the 3 s after the game puts the car back on the road (a reset,
// the player's or the AI's), from the very tick it lands. Also on while cars wait on the grid and in the menus, never
// while driving. Found by diffing sim objects around known resets; verified live 2026-12-04 (Proton/Steam, solo
// with 4 AI: 10 resets; online, 24 cars: 11 resets, other humans' included; no false ones in either).
constexpr uint64_t SIM_FLAGS_OFF = 0x10e0;
constexpr uint32_t SIM_RESETTING_BIT = 0x100;

// Each car's lap record, a static array parallel to the sims (same index i):
//   rec = [module + LAP_RECORD_ARRAY_OFF + i*8], valid only when int32 [rec] == i (other entries are stale)
//   int32 [rec + 0x4] time into the current lap, [rec + 0x10] race time the lap began,
//   [rec + LAP_RECORD_CLOCK_OFF] race clock (ms from the green light; freezes when that car finishes)
// Updated every frame, online too, where the result slots' timers only step every ~384 ms (server-synced), which
// put replay samples up to 384 ms off their positions. Found by scanning for a per-frame clock and verified live
// 2026-12-07 (Proton/Steam, online, two races of 10 cars): the cars sit within +-0.6 m of the finish line when
// their record rolls over a lap, at any speed, against +-6 m for the slot timers.
// Online that clock is this client's: it starts a little after the server's (70-90 ms seen on one server, ~250 ms on
// a laggy one), while lap times are the server's -- the server's first lap is longer by that much, later laps match
// within a few ms (two races of 10 cars, 2026-12-07). Offline they're the same clock.
constexpr uint64_t LAP_RECORD_ARRAY_OFF = 0x183c448;
constexpr uint64_t LAP_RECORD_LAP_START_OFF = 0x10;
constexpr uint64_t LAP_RECORD_CLOCK_OFF = 0x14;

// Car health and per-sector damage, for the race replay. The registry object
// DAMAGE_REGISTRY_NAME is a block descriptor {u64 data, int32 count = 24};
// car N (= result slot N = sim N, verified with 5 AI 2026-12-01) is at
// data + N * DAMAGE_CAR_STRIDE. From the game's damage.cpp (machine_code_damage,
// the "pCarData->maxHitPoints" assert) and checked live against the HUD.
// Unused seats read 100/100 with 0 sectors. Like the slots' registry object,
// this can sit below MIN_HEAP_PTR, so validate by content.
constexpr const char* DAMAGE_REGISTRY_NAME = "damage_tracker";
constexpr uint64_t DAMAGE_CAR_STRIDE = 0x40;
constexpr uint64_t DAMAGE_MAX_HP_OFF = 0x04;    // int32 max hit points (vehicle-dependent, e.g. 1970-5274)
constexpr uint64_t DAMAGE_SECTORS_OFF = 0x20;   // block {u64 data, int32 count = 11}
constexpr uint64_t DAMAGE_HP_OFF = 0x38;        // float32 hit points left; health = hp / max
// Sector element: int32 id, float32 weight, int32 status, float32 damage, float32 damage / weight. The last is
// the one shown: 0 intact, 1 destroyed (status flips 3 -> 4 there, seen across 55 sectors 2026-12-01), and it
// keeps adding up past 1. Ids 0-6 per the game's damage_sector_* names:
// front_left, front_right, rear_left, rear_right, side_left, side_right, engine; 7-10 unnamed (7 moves with front-left
// hits, 8 with front-right). Online (verified live 2026-12-11, 14 racers) only the last field is set, in 1/255 steps
// (a byte from the server, so 0..1), and id/weight/status read 0/1.0/0 for every sector: index by array position,
// which offline always equals the id (verified 2026-12-11 against the HUD: front red, back pink, sides faint).
constexpr uint64_t DAMAGE_SECTOR_STRIDE = 0x14;
constexpr uint64_t DAMAGE_SECTOR_NORM_OFF = 0x10;
constexpr int DAMAGE_MAX_SECTORS = 16;

// Local player's current vehicle weight (kg), a plain float32. Resolved
// through the hash registry to a "career-carstats-temp" object -- the same
// per-car stats block that backs the Performance/Upgrades screen's stat
// panel (a horsepower-vs-RPM curve sits immediately before this field in
// the same struct). Despite the "-temp" in its name, verified live that it
// tracks whichever car is currently selected in the career garage (not a
// stale UI cache tied to the last-opened Performance screen), and survives
// through an entire race, reading correctly at the post-race results
// screen.
constexpr const char* CARSTATS_REGISTRY_NAME = "career-carstats-temp";
constexpr uint64_t CARSTATS_WEIGHT_OFF = 0x64;

}  // namespace wreckfest_telemetry::offsets
