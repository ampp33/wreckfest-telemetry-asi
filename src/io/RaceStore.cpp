#include "io/RaceStore.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace wreckfest_telemetry {

namespace fs = std::filesystem;

namespace {

bool IsAllDigits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Numeric order for decimal strings without leading zeros.
bool IdLess(const std::string& a, const std::string& b) {
    return a.size() != b.size() ? a.size() < b.size() : a < b;
}

bool EndsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// The id in "<digits><suffix>" (e.g. "1734700000000-race.json"), or "" if `name` isn't one.
std::string IdFromName(const std::string& name, const std::string& suffix) {
    if (!EndsWith(name, suffix)) return "";
    std::string id = name.substr(0, name.size() - suffix.size());
    return IsAllDigits(id) ? id : "";
}

bool IsTempFile(const std::string& name) {
    return !IdFromName(name, "-race.json.tmp").empty() || !IdFromName(name, "-replay.json.tmp").empty();
}

std::wstring Wide(const std::string& ascii) { return std::wstring(ascii.begin(), ascii.end()); }

bool WriteFileAtomically(const fs::path& final, const std::string& content) {
    fs::path tmp = final;
    tmp += L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << content;
        out.flush();
        if (!out) {
            out.close();
            std::error_code ec;
            fs::remove(tmp, ec);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(tmp, final, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

std::optional<nlohmann::json> ReadJsonFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::stringstream buf;
    buf << in.rdbuf();
    try {
        auto j = nlohmann::json::parse(buf.str());
        if (!j.is_object()) return std::nullopt;
        return j;
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

std::string StrField(const nlohmann::json& j, const char* key) {
    return j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : "";
}

bool WriteRaceFile(const std::wstring& dir, const StoredRace& race) {
    nlohmann::json j = {{"id", race.id}, {"captured_at", race.captured_at}, {"attempts", race.attempts}};
    if (!race.last_error.empty()) j["last_error"] = race.last_error;
    if (!race.failed_at.empty()) j["failed_at"] = race.failed_at;
    if (!race.uploaded_at.empty()) j["uploaded_at"] = race.uploaded_at;
    if (!race.payload.is_null()) j["payload"] = race.payload;
    if (!race.record.is_null()) j["record"] = race.record;
    // Indented, since people read these. Invalid UTF-8 (only possible in `record`, which isn't
    // sanitized like the payload) is replaced rather than letting dump() throw.
    return WriteFileAtomically(fs::path(RaceFilePath(dir, race.id)),
                               j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace));
}

}  // namespace

RaceDirs RaceDirsUnder(const std::wstring& dataDir) {
    fs::path root(dataDir);
    return {(root / L"pending").wstring(), (root / L"failed").wstring(), (root / L"uploaded").wstring()};
}

bool EnsureRaceDirs(const RaceDirs& dirs) {
    bool ok = true;
    for (const auto* d : {&dirs.pending, &dirs.failed, &dirs.uploaded}) {
        std::error_code ec;
        fs::create_directories(fs::path(*d), ec);
        ok = fs::is_directory(fs::path(*d), ec) && ok;
    }
    return ok;
}

StoredRace RaceFromPayload(std::string id, nlohmann::json payload) {
    StoredRace race;
    race.id = std::move(id);
    if (payload.is_object() && payload.contains("replay")) {
        if (payload["replay"].is_string()) race.replay = payload["replay"].get<std::string>();
        payload.erase("replay");
    }
    race.payload = std::move(payload);
    return race;
}

std::string NewRaceId(const RaceDirs& dirs) {
    static long long last = 0;
    long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    long long id = now > last ? now : last + 1;
    auto taken = [&](long long candidate) {
        std::error_code ec;
        std::string s = std::to_string(candidate);
        for (const auto* d : {&dirs.pending, &dirs.failed, &dirs.uploaded}) {
            if (fs::exists(fs::path(RaceFilePath(*d, s)), ec) || fs::exists(fs::path(ReplayFilePath(*d, s)), ec)) {
                return true;
            }
        }
        return false;
    };
    while (taken(id)) ++id;
    last = id;
    return std::to_string(id);
}

std::wstring RaceFilePath(const std::wstring& dir, const std::string& id) {
    return (fs::path(dir) / (Wide(id) + L"-race.json")).wstring();
}

std::wstring ReplayFilePath(const std::wstring& dir, const std::string& id) {
    return (fs::path(dir) / (Wide(id) + L"-replay.json")).wstring();
}

bool WriteRace(const std::wstring& dir, const StoredRace& race) {
    bool wroteReplay = !race.replay.empty() &&
                       WriteFileAtomically(fs::path(ReplayFilePath(dir, race.id)),
                                           nlohmann::json{{"replay", race.replay}}.dump());
    if (WriteRaceFile(dir, race)) return true;
    if (wroteReplay) DeleteReplay(dir, race.id);
    return false;
}

std::optional<StoredRace> ReadRace(const std::wstring& dir, const std::string& id) {
    auto j = ReadJsonFile(fs::path(RaceFilePath(dir, id)));
    if (!j) return std::nullopt;
    StoredRace race;
    race.id = id;
    race.captured_at = StrField(*j, "captured_at");
    race.attempts = j->contains("attempts") && (*j)["attempts"].is_number_integer() ? (*j)["attempts"].get<int>() : 0;
    race.last_error = StrField(*j, "last_error");
    race.failed_at = StrField(*j, "failed_at");
    race.uploaded_at = StrField(*j, "uploaded_at");
    if (j->contains("payload") && (*j)["payload"].is_object()) race.payload = (*j)["payload"];
    if (j->contains("record")) race.record = (*j)["record"];
    return race;
}

std::optional<std::string> ReadReplay(const std::wstring& dir, const std::string& id) {
    auto j = ReadJsonFile(fs::path(ReplayFilePath(dir, id)));
    if (!j || !j->contains("replay") || !(*j)["replay"].is_string()) return std::nullopt;
    return (*j)["replay"].get<std::string>();
}

bool HasReplay(const std::wstring& dir, const std::string& id) {
    std::error_code ec;
    return fs::exists(fs::path(ReplayFilePath(dir, id)), ec);
}

std::vector<std::string> ListRaceIds(const std::wstring& dir) {
    std::vector<std::string> ids;
    std::error_code ec;
    for (fs::directory_iterator it(fs::path(dir), ec), end; !ec && it != end; it.increment(ec)) {
        std::string id = IdFromName(it->path().filename().string(), "-race.json");
        if (!id.empty()) ids.push_back(std::move(id));
    }
    std::sort(ids.begin(), ids.end(), IdLess);
    return ids;
}

bool MoveRace(const std::wstring& from, const std::wstring& to, const std::string& id) {
    std::error_code ec;
    // Replay first, and back again if the race file then won't move, so the pair stays together.
    bool replayMoved = false;
    if (HasReplay(from, id)) {
        fs::rename(fs::path(ReplayFilePath(from, id)), fs::path(ReplayFilePath(to, id)), ec);
        replayMoved = !ec;
    }
    fs::rename(fs::path(RaceFilePath(from, id)), fs::path(RaceFilePath(to, id)), ec);
    if (ec) {
        std::error_code back;
        if (replayMoved) fs::rename(fs::path(ReplayFilePath(to, id)), fs::path(ReplayFilePath(from, id)), back);
        return false;
    }
    return true;
}

void DeleteRace(const std::wstring& dir, const std::string& id) {
    std::error_code ec;
    fs::remove(fs::path(RaceFilePath(dir, id)), ec);
    fs::remove(fs::path(ReplayFilePath(dir, id)), ec);
}

void DeleteReplay(const std::wstring& dir, const std::string& id) {
    std::error_code ec;
    fs::remove(fs::path(ReplayFilePath(dir, id)), ec);
}

int TrimRaces(const std::wstring& dir, size_t keep) {
    auto ids = ListRaceIds(dir);
    if (ids.size() <= keep) return 0;
    size_t drop = ids.size() - keep;
    for (size_t i = 0; i < drop; ++i) DeleteRace(dir, ids[i]);
    return static_cast<int>(drop);
}

int DeleteStrayFiles(const std::wstring& dir) {
    std::vector<fs::path> stray;
    std::error_code ec;
    for (fs::directory_iterator it(fs::path(dir), ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = it->path().filename().string();
        std::string replayOf = IdFromName(name, "-replay.json");
        std::error_code existsEc;
        if (IsTempFile(name) || (!replayOf.empty() && !fs::exists(fs::path(RaceFilePath(dir, replayOf)), existsEc))) {
            stray.push_back(it->path());
        }
    }
    int deleted = 0;
    for (const auto& p : stray) {
        std::error_code rm;
        if (fs::remove(p, rm)) ++deleted;
    }
    return deleted;
}

}  // namespace wreckfest_telemetry
