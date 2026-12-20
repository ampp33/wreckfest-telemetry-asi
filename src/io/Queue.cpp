#include "io/Queue.h"

#include <ctime>

#include "debug/DebugLog.h"
#include "net/SupabaseClient.h"

namespace wreckfest_telemetry {

namespace {

void Keep(const std::wstring& dir, const StoredRace& race) {
    if (!WriteRace(dir, race)) {
        DebugLog((L"races: couldn't write " + RaceFilePath(dir, race.id) + L" -- race LOST").c_str());
    }
}

void Trim(const std::wstring& dir, size_t keep) {
    int dropped = TrimRaces(dir, keep);
    if (dropped > 0) {
        DebugLog((L"races: dropped the oldest " + std::to_wstring(dropped) + L" from " + dir).c_str());
    }
}

void KeepFailed(const RaceDirs& dirs, StoredRace race) {
    race.failed_at = NowTimestamp();
    Keep(dirs.failed, race);
    Trim(dirs.failed, kMaxFailedRaces);
}

// An accepted race's record in uploaded\: the payload as sent, minus the replay (that's on the site now).
void RecordUploaded(const RaceDirs& dirs, StoredRace race) {
    race.replay.clear();
    race.last_error.clear();
    race.uploaded_at = NowTimestamp();
    Keep(dirs.uploaded, race);
    Trim(dirs.uploaded, kMaxUploadedRaces);
}

StoredRace NewRace(const std::string& id, nlohmann::json payload) {
    StoredRace race = RaceFromPayload(id, std::move(payload));
    race.captured_at = NowTimestamp();
    return race;
}

// The payload to POST for a kept race: its stored body plus its replay, read back from its file.
nlohmann::json PayloadToSend(const std::wstring& dir, const StoredRace& race) {
    nlohmann::json payload = race.payload;
    if (HasReplay(dir, race.id)) {
        if (auto replay = ReadReplay(dir, race.id)) {
            payload["replay"] = std::move(*replay);
        } else {
            DebugLog((L"races: " + ReplayFilePath(dir, race.id) + L" is unreadable -- sending the race without it")
                         .c_str());
        }
    }
    return payload;
}

}  // namespace

std::string NowTimestamp() {
    std::time_t t = std::time(nullptr);
    std::tm tmVal{};
#ifdef _WIN32
    localtime_s(&tmVal, &t);
#else
    localtime_r(&t, &tmVal);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmVal);
    return buf;
}

void PostOrQueue(const ApiConfig& config, nlohmann::json payload, const std::string& id, const RaceDirs& dirs) {
    if (!ListRaceIds(dirs.pending).empty() && FlushQueue(config, dirs).remaining > 0) {
        DebugLog((L"API post deferred: race " + WidenAscii(id) + L" queued behind an unflushed backlog").c_str());
        QueueRace(dirs, id, std::move(payload), "queued behind an unflushed backlog");
        return;
    }

    auto result = PostPayload(config, payload);
    DebugLog((L"API post (race " + WidenAscii(id) + L"): " + WidenAscii(result.message) +
              (result.ok ? L"" : result.retryable ? L" -- queued for retry" : L" -- giving up (failed\\)"))
                 .c_str());
    StoredRace race = NewRace(id, std::move(payload));
    race.attempts = 1;
    if (result.ok) {
        RecordUploaded(dirs, std::move(race));
        return;
    }
    race.last_error = result.message;
    if (result.retryable) {
        Keep(dirs.pending, race);
    } else {
        KeepFailed(dirs, std::move(race));
    }
}

void QueueRace(const RaceDirs& dirs, const std::string& id, nlohmann::json payload, const std::string& reason) {
    StoredRace race = NewRace(id, std::move(payload));
    race.last_error = reason;
    Keep(dirs.pending, race);
}

void KeepUnpostedRace(const RaceDirs& dirs, const std::string& id, nlohmann::json payload, const std::string& reason) {
    StoredRace race = NewRace(id, std::move(payload));
    race.last_error = reason;
    KeepFailed(dirs, std::move(race));
}

void KeepUnpostedRecord(const RaceDirs& dirs, const std::string& id, nlohmann::json record, std::string replay,
                        const std::string& reason) {
    StoredRace race = NewRace(id, nullptr);
    race.record = std::move(record);
    race.replay = std::move(replay);
    race.last_error = reason;
    KeepFailed(dirs, std::move(race));
}

FlushResult FlushQueue(const ApiConfig& config, const RaceDirs& dirs, double timeoutSeconds) {
    if (!ApiConfigComplete(config)) return {0, 0, 0};
    auto ids = ListRaceIds(dirs.pending);
    int sent = 0;
    int dead = 0;
    for (size_t i = 0; i < ids.size(); ++i) {
        auto race = ReadRace(dirs.pending, ids[i]);
        if (!race || !race->payload.is_object()) {
            DebugLog((L"races: " + RaceFilePath(dirs.pending, ids[i]) + L" is unreadable -- moved to failed\\").c_str());
            MoveRace(dirs.pending, dirs.failed, ids[i]);
            Trim(dirs.failed, kMaxFailedRaces);
            ++dead;
            continue;
        }
        auto result = PostPayload(config, PayloadToSend(dirs.pending, *race), timeoutSeconds);
        DebugLog((L"API post (queued race " + WidenAscii(race->id) + L", vehicle '" +
                  WidenAscii(race->payload.value("vehicle", "")) + L"'): " + WidenAscii(result.message) +
                  (result.ok ? L"" : result.retryable ? L" -- will retry" : L" -- giving up (failed\\)"))
                     .c_str());
        race->attempts += 1;
        if (result.ok) {
            DeleteRace(dirs.pending, race->id);
            RecordUploaded(dirs, std::move(*race));
            ++sent;
            continue;
        }
        race->last_error = result.message;
        if (result.retryable) {
            WriteRace(dirs.pending, *race);
            return {sent, static_cast<int>(ids.size() - i), dead};
        }
        race->failed_at = NowTimestamp();
        if (WriteRace(dirs.pending, *race) && MoveRace(dirs.pending, dirs.failed, race->id)) {
            Trim(dirs.failed, kMaxFailedRaces);
        } else {
            // Stuck in pending\: deleting it beats re-posting a rejected race forever.
            DebugLog((L"races: couldn't move race " + WidenAscii(race->id) + L" to failed\\ -- deleted").c_str());
            DeleteRace(dirs.pending, race->id);
        }
        ++dead;
    }
    return {sent, 0, dead};
}

void TidyRaceDirs(const RaceDirs& dirs) {
    if (!EnsureRaceDirs(dirs)) {
        DebugLog(L"races: couldn't create the race folders -- races that can't be sent now will be LOST");
    }
    int stray = DeleteStrayFiles(dirs.pending) + DeleteStrayFiles(dirs.failed) + DeleteStrayFiles(dirs.uploaded);
    if (stray > 0) DebugLog((L"races: deleted " + std::to_wstring(stray) + L" stray files").c_str());
    Trim(dirs.failed, kMaxFailedRaces);
    Trim(dirs.uploaded, kMaxUploadedRaces);
}

}  // namespace wreckfest_telemetry
