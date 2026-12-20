#pragma once

#include <string>

#include "io/RaceStore.h"

namespace wreckfest_telemetry {

// Bringing an install over from an older plugin version's layout, which kept its files next to the .asi
// and its unsent races in JSON-lines files with their replays inline. Both steps are no-ops on an install
// that's already up to date.

// Moves the files older versions wrote next to the .asi (asi_loaded.txt, debug_log.txt, race_log.jsonl,
// pending_races.jsonl, failed_races.jsonl) into `dataDir`, never overwriting one already there. Runs first
// thing at startup, before anything writes to `dataDir` -- debug_log.txt included.
void MoveOldFiles(const std::wstring& pluginDir, const std::wstring& dataDir);

// Turns each line of dataDir's pending_races.jsonl / failed_races.jsonl into a race in pending\ /
// failed\, deleting each file once every line in it is converted.
void ConvertOldQueueFiles(const std::wstring& dataDir, const RaceDirs& dirs);

}  // namespace wreckfest_telemetry
