#pragma once

#include <cstddef>
#include <string>

#include "io/Config.h"
#include "io/RaceStore.h"
#include "json.hpp"

namespace wreckfest_telemetry {

std::string NowTimestamp();  // "%Y-%m-%d %H:%M:%S", local time

// How a race gets from the game to the site, by way of the race folders (io/RaceStore.h): posted at once
// when it can be, else kept in pending\ and retried, oldest first, until the API takes it (-> uploaded\)
// or rejects it (-> failed\).
//
// failed\ keeps the newest kMaxFailedRaces and uploaded\ the newest kMaxUploadedRaces (race files only:
// an uploaded race's replay is on the site), so neither can slowly fill the disk. pending\ is never
// trimmed -- those races are still owed to the site.
inline constexpr size_t kMaxFailedRaces = 20;
inline constexpr size_t kMaxUploadedRaces = 100;

// The send path for a freshly captured race: drains any backlog first (oldest has to land first), then
// posts this one -- recorded in uploaded\ if accepted, kept in pending\ to retry, or in failed\ if
// rejected. `payload` carries its replay inline, as sent; on disk it goes to the race's replay file.
void PostOrQueue(const ApiConfig& config, nlohmann::json payload, const std::string& id, const RaceDirs& dirs);

// Keeps a race in pending\ without posting it now (e.g. the API config didn't load this run).
void QueueRace(const RaceDirs& dirs, const std::string& id, nlohmann::json payload, const std::string& reason);

// Keeps a race the plugin won't post in failed\, for review: KeepUnpostedRace for one with an API body
// (the local player's identity is in doubt), KeepUnpostedRecord for one without (no local player at all),
// which keeps the plugin's own record of it (RaceToDict) instead.
void KeepUnpostedRace(const RaceDirs& dirs, const std::string& id, nlohmann::json payload, const std::string& reason);
void KeepUnpostedRecord(const RaceDirs& dirs, const std::string& id, nlohmann::json record, std::string replay,
                        const std::string& reason);

struct FlushResult {
    int sent;
    int remaining;
    int dead;
};

// Sends pending\ oldest-first, each with its replay read back from its file. A sent race's pending files
// are deleted before its record is written to uploaded\ (a crash can't double-post); a rejected one moves
// to failed\ with its replay. Stops at the first retryable failure rather than burning a timeout on every
// remaining race.
FlushResult FlushQueue(const ApiConfig& config, const RaceDirs& dirs, double timeoutSeconds = 5.0);

// Startup housekeeping, before the first flush: creates the folders, deletes stray files (see
// DeleteStrayFiles), and trims failed\ and uploaded\.
void TidyRaceDirs(const RaceDirs& dirs);

}  // namespace wreckfest_telemetry
