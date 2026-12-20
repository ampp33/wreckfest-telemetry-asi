#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "json.hpp"

namespace wreckfest_telemetry {

// Every race the plugin captures is kept as files in the plugin's data directory (see io/PluginPaths.h),
// one folder per state:
//   pending\   not on the site yet: waiting to send, or to retry
//   failed\    rejected by the API, or never postable (no confirmed local player) -- kept for review
//   uploaded\  accepted by the site -- a local record only
// Each race is <id>-race.json (StoredRace, minus its replay) plus, when it has one, <id>-replay.json
// holding {"replay": "<base64 of the gzipped replay>"}. The id is the race's local id -- epoch ms when it
// was captured, never sent to the API -- and ties the two files together; sorted by name, a folder lists
// races oldest first with each replay beside its race. The replay is kept apart so race files stay a few
// KB however big replays get.
// Plain std::filesystem, no Windows APIs, so this runs in the native tests.

struct RaceDirs {
    std::wstring pending;
    std::wstring failed;
    std::wstring uploaded;
};

RaceDirs RaceDirsUnder(const std::wstring& dataDir);

// Creates all three folders. False if any is missing afterwards.
bool EnsureRaceDirs(const RaceDirs& dirs);

struct StoredRace {
    std::string id;
    std::string captured_at;  // "%Y-%m-%d %H:%M:%S", local time
    int attempts = 0;         // API posts tried
    std::string last_error;
    std::string failed_at;    // failed\ only
    std::string uploaded_at;  // uploaded\ only
    // The API body, without "replay" or api_key. Null for a race that couldn't be posted at all (no local
    // player identified), which keeps the plugin's own `record` of it (RaceToDict) instead.
    nlohmann::json payload;
    nlohmann::json record;
    // base64 of the gzipped replay, "" for none. Written to <id>-replay.json by WriteRace; ReadRace leaves
    // it empty (replays are only read to send them -- see ReadReplay).
    std::string replay;
};

// A race for an API body (`payload` as BuildApiPayload made it), its "replay" moved out to `replay`.
StoredRace RaceFromPayload(std::string id, nlohmann::json payload);

// A new race's id: epoch ms, bumped past the last id handed out this run and past any race already on
// disk (a clock set back), so ids never collide.
std::string NewRaceId(const RaceDirs& dirs);

std::wstring RaceFilePath(const std::wstring& dir, const std::string& id);
std::wstring ReplayFilePath(const std::wstring& dir, const std::string& id);

// Writes race.replay (when set) then the race file, each via a temp file + rename, so a crash never leaves
// half a file -- or a race file without the replay it should have. An empty race.replay leaves any replay
// file already there alone. False if the race file couldn't be written (a replay just written for it is
// removed again).
bool WriteRace(const std::wstring& dir, const StoredRace& race);

std::optional<StoredRace> ReadRace(const std::wstring& dir, const std::string& id);
std::optional<std::string> ReadReplay(const std::wstring& dir, const std::string& id);
bool HasReplay(const std::wstring& dir, const std::string& id);

// Ids of the races in `dir`, oldest first.
std::vector<std::string> ListRaceIds(const std::wstring& dir);

// Moves a race's files from one folder to another. False if the race file couldn't be moved (its replay
// then stays with it).
bool MoveRace(const std::wstring& from, const std::wstring& to, const std::string& id);

void DeleteRace(const std::wstring& dir, const std::string& id);
void DeleteReplay(const std::wstring& dir, const std::string& id);

// Keeps the newest `keep` races in `dir`, deleting both files of the rest. Returns how many went.
int TrimRaces(const std::wstring& dir, size_t keep);

// Deletes replay files with no race file beside them (a crash between writing the two) and leftover temp
// files. Returns how many went.
int DeleteStrayFiles(const std::wstring& dir);

}  // namespace wreckfest_telemetry
