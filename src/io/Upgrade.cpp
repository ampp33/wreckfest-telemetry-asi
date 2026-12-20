#include "io/Upgrade.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include "debug/DebugLog.h"
#include "io/AtomicFile.h"

namespace wreckfest_telemetry {

namespace fs = std::filesystem;

namespace {

// One line of an old queue file -- {"queued_at", "attempts", "last_error", "payload" (replay inline),
// "failed_at"} -- as a race in `dir`. False if it couldn't be written (the line is kept for next time).
bool ConvertLine(const std::string& line, const RaceDirs& dirs, const std::wstring& dir) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(line);
    } catch (const nlohmann::json::exception&) {
        return true;  // unreadable already: nothing to keep
    }
    if (!j.is_object() || !j.contains("payload") || !j["payload"].is_object()) return true;
    StoredRace race = RaceFromPayload(NewRaceId(dirs), j["payload"]);
    race.captured_at = j.value("queued_at", "");
    race.attempts = j.value("attempts", 0);
    race.last_error = j.value("last_error", "");
    race.failed_at = j.value("failed_at", "");
    return WriteRace(dir, race);
}

void ConvertQueueFile(const fs::path& path, const RaceDirs& dirs, const std::wstring& dir) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return;
    std::vector<std::string> unconverted;
    int converted = 0;
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) return;  // locked: try again next run
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            if (ConvertLine(line, dirs, dir)) {
                ++converted;
            } else {
                unconverted.push_back(line);
            }
        }
    }
    if (unconverted.empty()) {
        fs::remove(path, ec);
    } else {
        std::ostringstream rest;
        for (const auto& l : unconverted) rest << l << "\n";
        AtomicWriteFile(path.wstring(), rest.str());  // only what's left, so nothing is converted twice
    }
    DebugLog((L"upgrade: converted " + std::to_wstring(converted) + L" races from " + path.wstring() +
              (unconverted.empty() ? L"" : L" (" + std::to_wstring(unconverted.size()) + L" left for next run)"))
                 .c_str());
}

}  // namespace

void MoveOldFiles(const std::wstring& pluginDir, const std::wstring& dataDir) {
    if (pluginDir.empty() || dataDir.empty()) return;
    std::error_code ec;
    fs::create_directories(fs::path(dataDir), ec);
    for (const char* name :
         {"asi_loaded.txt", "debug_log.txt", "race_log.jsonl", "pending_races.jsonl", "failed_races.jsonl"}) {
        fs::path from = fs::path(pluginDir) / name;
        fs::path to = fs::path(dataDir) / name;
        if (fs::exists(from, ec) && !fs::exists(to, ec)) fs::rename(from, to, ec);
    }
}

void ConvertOldQueueFiles(const std::wstring& dataDir, const RaceDirs& dirs) {
    if (dataDir.empty()) return;
    EnsureRaceDirs(dirs);
    ConvertQueueFile(fs::path(dataDir) / "pending_races.jsonl", dirs, dirs.pending);
    ConvertQueueFile(fs::path(dataDir) / "failed_races.jsonl", dirs, dirs.failed);
}

}  // namespace wreckfest_telemetry
