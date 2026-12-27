#include "worker/WorkerThread.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "debug/DebugLog.h"
#include "PluginVersion.h"
#include "io/Config.h"
#include "io/JsonlLog.h"
#include "io/PluginPaths.h"
#include "io/Queue.h"
#include "memory/ProcessMemory.h"
#include "memory/SehGuard.h"
#include "net/SupabaseClient.h"
#include "race/CarNames.h"
#include "race/GameMode.h"
#include "race/LapSplits.h"
#include "race/PlayerScraper.h"
#include "race/RaceEmitGate.h"
#include "race/RaceFinality.h"
#include "race/RaceRoster.h"
#include "replay/ReplayEncode.h"
#include "replay/ReplayReader.h"
#include "replay/ReplayRecorder.h"
#include "strings/AssistSettings.h"
#include "strings/HashRegistry.h"
#include "strings/ServerName.h"
#include "strings/TrackDetection.h"
#include "strings/VehicleWeight.h"
#include "tuning/RaceCarTuning.h"

namespace wreckfest_telemetry {

namespace {

constexpr double kFlushBackoffSeconds[] = {60.0, 120.0, 300.0, 900.0};
// Slept after each poll, so a slow one delays the next rather than piling up. Every poll reads the cars and laps.
constexpr double kPollIntervalSeconds = 0.25;
// Results are read every 2nd poll: RaceEmitGate wants them unchanged over two reads, which must be further apart than
// the ~384 ms between online updates of the slots.
constexpr int kPollsPerResults = 2;
// The site rejects the whole race if its replay is bigger.
constexpr size_t kMaxReplayBytes = 2 * 1024 * 1024;
// The site treats a player as offline after 90s without one (3 missed pings).
constexpr double kHeartbeatIntervalSeconds = 30.0;

// Diagnostic builds only: log to debug_log.txt without needing debug.txt.
// Keep false for releases.
constexpr bool kAlwaysDebugLog = false;

// Remote source for {supabase_url, supabase_anon_key} -- see Config.h.
// wfracelog.com is GitHub Pages, which enforces HTTPS (a plain http://
// request 301s here) -- go straight to https:// rather than relying on
// WinHTTP's redirect-following. FetchRemoteApiDefaults() degrades to an
// empty result (API posting disabled for the run) if it can't be reached.
const wchar_t kRemoteConfigUrl[] = L"https://wfracelog.com/plugin/config.default.json";

// After AssignRaceCars, which sets `ai` and the engine half of `parts.stats`.
void ApplyRacerSimInfo(uintptr_t base, uintptr_t tableBase, std::vector<PlayerResult>& players) {
    auto bySlot = ReadRacersBySlot(base, tableBase);
    for (auto& p : players) {
        if (p.ai == false && p.slot_index && bySlot.count(*p.slot_index)) {
            p.assists = bySlot[*p.slot_index].assists;
            p.parts.stats.weight_kg = bySlot[*p.slot_index].weight_kg;
        }
    }
}

std::chrono::steady_clock::time_point SecondsFromNow(double seconds) {
    return std::chrono::steady_clock::now() +
           std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
}

void AppendMarker(HMODULE hModule, const std::wstring& line) {
    std::wstring path = PluginFilePath(hModule, L"asi_loaded.txt");
    if (path.empty()) return;
    std::wofstream out(path.c_str(), std::ios::app);
    if (out) out << line << L"\n";
}

// Local player's (name, total_time_ms) if identified, else the whole
// field's -- scoped to the local player alone whenever possible so a
// straggler elsewhere in the field can't hold this "unstable" forever
// (see RaceFinality.h and main()'s poll loop in the Python source).
std::string ComputeFingerprint(const std::vector<PlayerResult>& players) {
    const PlayerResult* local = FindLocalPlayer(players);
    if (local) {
        return local->name + "\x01" + std::to_string(local->total_time_ms);
    }
    std::string s;
    for (const auto& p : players) {
        s += p.name + "\x01" + std::to_string(p.total_time_ms) + "\x02";
    }
    return s;
}

struct WorkerLoopState {
    std::optional<std::vector<uintptr_t>> cachedAddrs;
    bool scanNeeded = true;
    RaceEmitGate emitGate;
    // Once a name is established as local for this session, a race later
    // resolving a DIFFERENT name as local is still logged to file for
    // review, but the API post is skipped -- guards against CLIENT
    // occasionally mislabeling a real other racer as local.
    std::optional<std::string> confirmedLocalName;
    LapSplitTracker lapSplits;
    RaceRoster roster;
    ReplayRecorder replay;
    unsigned poll = 0;
    std::vector<uintptr_t> slotAddrs;  // from the last results read
    // how long reading the game's memory took per poll, this recording (debug log)
    double readMsTotal = 0, readMsMax = 0;
    int readCount = 0;
    int flushBackoffIdx = 0;
    std::chrono::steady_clock::time_point nextFlushAt;
    int queuePending = 0;
};

void EmitRace(const RaceResult& race, const std::wstring& logPath, const ApiConfig& apiConfig,
              const std::wstring& queuePath, const std::wstring& deadPath, bool allowApi) {
    bool logged = AppendRaceLog(race, logPath, false);
    DebugLog((L"race logged: " + WidenAscii(race.track) + L" (" +
              WidenAscii(logged ? "ok" : "FAILED TO WRITE LOG FILE") + L")")
                 .c_str());
    if (logged) {
        int dropped = TrimRaceLog(logPath);
        if (dropped > 0) {
            DebugLog((L"race log trimmed: dropped the oldest " + std::to_wstring(dropped) + L" races").c_str());
        } else if (dropped < 0) {
            DebugLog(L"race log trim FAILED (file unreadable or locked) -- will retry after the next race");
        }
    }
    if (!allowApi) {
        DebugLog(L"API post skipped: local player identity unconfirmed this race");
        return;
    }
    auto payload = BuildApiPayload(race);
    if (!payload) {
        DebugLog(L"API post skipped: no local player identified");
        return;
    }
    // Tuning fields here are already 1-indexed. Logged before PostPayload()
    // adds api_key, so the key never reaches the log.
    std::string tuningFields;
    for (const char* field : {"suspension", "gear_ratio", "differential", "brake_balance"}) {
        if (!tuningFields.empty()) tuningFields += ", ";
        tuningFields += std::string(field) + "=" + (payload->contains(field) ? (*payload)[field].dump() : "(missing)");
    }
    DebugLog((L"API payload: vehicle='" + WidenAscii(payload->value("vehicle", "")) + L"' " +
              WidenAscii(tuningFields))
                 .c_str());
    // ensure_ascii: player names can be UTF-8, which the wide log stream
    // can fail to convert (and then stop writing altogether). The replay
    // (tens of KB of base64) is logged by size only.
    auto forLog = *payload;
    if (forLog.contains("replay")) forLog["replay"] = std::to_string(race.replay_base64.size()) + " base64 chars";
    DebugLog((L"API payload (full): " + WidenAscii(forLog.dump(-1, ' ', true))).c_str());
    if (!ApiConfigComplete(apiConfig)) {
        // Config incomplete (api-key.txt missing and/or remote
        // config.default.json unreachable this run) -- queue rather than
        // drop. The queue file is drained on a later run's startup once
        // config loads successfully (see RunPollLoop's backlog drain),
        // so nothing racing during a config outage is lost.
        DebugLog(L"API config incomplete this run: race queued for later delivery");
        EnqueuePayload(queuePath, *payload, "queued: API config incomplete this run (api-key.txt and/or remote config unavailable)");
        return;
    }
    PostOrQueue(apiConfig, *payload, queuePath, deadPath);
}

struct PollContext {
    uintptr_t base;
    std::wstring logPath;
    std::wstring queuePath;
    std::wstring deadPath;
    ApiConfig apiConfig;
};

// Attempts to drain pending_races.jsonl right now (a no-op if the queue is
// empty or the config isn't complete this run) and reschedules the
// periodic backoff retry based on the outcome. Called both right after a
// race completes -- a fresh success/failure is as good a reason as any to
// retry a stale backlog immediately, rather than waiting out whatever's
// left of the backoff window -- and from the regular backoff timer below.
void AttemptQueueFlush(const PollContext& ctx, WorkerLoopState& state) {
    if (!ApiConfigComplete(ctx.apiConfig)) return;
    auto flushed = FlushQueue(ctx.apiConfig, ctx.queuePath, ctx.deadPath);
    state.queuePending = flushed.remaining;
    state.flushBackoffIdx = flushed.sent > 0
                                 ? 0
                                 : std::min(state.flushBackoffIdx + 1,
                                            static_cast<int>(std::size(kFlushBackoffSeconds)) - 1);
    state.nextFlushAt = SecondsFromNow(kFlushBackoffSeconds[state.flushBackoffIdx]);
}

// One full poll tick. Wrapped in SehGuarded by the caller as a coarse,
// second line of defense beyond the fine-grained per-read guards already
// inside ScrapePlayers/ResolveCarNames/etc. -- an unanticipated bad pointer
// chain anywhere in here must degrade to "skip this tick", never take the
// game down with it.
void RunOneTick(const PollContext& ctx, WorkerLoopState& state) {
    const auto readStart = std::chrono::steady_clock::now();
    const bool resultsPoll = state.poll++ % kPollsPerResults == 0;
    int stillRacing = 0;
    auto tableBase = GetTableBase(ctx.base);

    ScrapeResult scrape;
    if (resultsPoll) {
        scrape = state.scanNeeded ? ScrapePlayers(ctx.base, tableBase, std::nullopt, stillRacing)
                                  : ScrapePlayers(ctx.base, tableBase, state.cachedAddrs, stillRacing);
        state.scanNeeded = false;
        state.cachedAddrs = scrape.usedAddrs;
        if (!state.cachedAddrs) state.scanNeeded = true;
        state.slotAddrs = scrape.slotAddrs;
    }

    // Every occupied slot, read once: the lap tracker's input (all racers' laps, for the log and the replay) and the
    // replay's samples. slotAddrs, not the cache: the scraper only caches slots once someone's results validate
    // (a lap done), too late to see the green light in a session's first race.
    auto cars = ReadReplayCars(ctx.base, tableBase.value_or(0), state.slotAddrs);
    state.lapSplits.Observe(LapReadings(cars));
    bool wasRecording = state.replay.Recording();
    const bool raceStarted = ReadI32(ctx.base + offsets::RACE_STARTED_FLAG_OFF).value_or(0) & 0xff;  // the low byte
    auto wallMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now().time_since_epoch()).count();
    // a new race: drop the last one's roster, which is only cleared when a race is logged or the local clock goes
    // back -- an unlogged race this client only spectated left its racers in, and a seat's new driver was then
    // reported as that seat's old driver quitting
    if (state.replay.Observe(raceStarted, cars, state.lapSplits, wallMs)) {
        state.roster.Clear();
        state.readMsTotal = state.readMsMax = 0;
        state.readCount = 0;
    }
    if (state.replay.Recording()) {
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - readStart).count();
        state.readMsTotal += ms;
        state.readMsMax = std::max(state.readMsMax, ms);
        ++state.readCount;
    }
    if (state.replay.Recording() != wasRecording) {
        DebugLog(state.replay.Recording() ? L"replay: race start seen, recording" : L"replay: recording dropped");
    }

    if (!resultsPoll) return;

    // A racer's car info is read as they join the race: if they quit, it's
    // wiped long before results settle (see RaceRoster).
    if (state.roster.Observe(scrape.present) && tableBase) {
        auto present = scrape.present;
        ResolveCarNames(ctx.base, *tableBase, present);
        AssignRaceCars(present, ReadRaceCars(*tableBase));
        ApplyRacerSimInfo(ctx.base, *tableBase, present);
        state.roster.SetCarInfo(present);
    }

    auto& players = scrape.players;
    if (!players.empty()) {
        std::string fingerprint = ComputeFingerprint(players);
        auto decision = state.emitGate.Observe(fingerprint, RaceIsFinal(players, stillRacing));

        if (decision == RaceEmitGate::Decision::kDuplicate) {
            const PlayerResult* local = FindLocalPlayer(players);
            DebugLog((L"race skipped: already logged this session (local player '" +
                      (local ? WidenAscii(local->name) : L"(unidentified)") + L"', reappeared after " +
                      (state.emitGate.LastGapWasEmpty() ? L"a tick with no players visible"
                                                         : L"a different result was read") +
                      L")")
                         .c_str());
        }

        // Only racing, team races and elimination races outside Tournament
        // Mode are logged (see GameMode.h). A skipped event is marked
        // emitted so it isn't re-checked every tick while its results stay
        // up -- and can't be logged later from stale results either.
        EventInfo eventInfo;
        std::optional<std::string> skipReason;
        if (decision == RaceEmitGate::Decision::kEmit) {
            eventInfo = ReadEventInfo(ctx.base, tableBase.value_or(0));
            skipReason = SkipReason(eventInfo);
        }
        if (skipReason) {
            DebugLog((L"race skipped: " + WidenAscii(*skipReason)).c_str());
            state.emitGate.MarkEmitted(fingerprint);
            state.roster.Clear();
            state.replay.Clear();
        } else if (decision == RaceEmitGate::Decision::kEmit) {
            if (tableBase) {
                ResolveCarNames(ctx.base, *tableBase, players);
                int withCar = 0;
                for (const auto& p : players) {
                    if (!p.car.empty()) ++withCar;
                }
                DebugLog((L"car names: resolved for " + std::to_wstring(withCar) + L"/" +
                          std::to_wstring(players.size()) + L" player(s)")
                             .c_str());
            } else {
                DebugLog(L"car names: skipped -- hash-registry table base not resolved");
            }
            state.lapSplits.Resolve(players);

            const PlayerResult* local = FindLocalPlayer(players);

            std::string track = "Unknown Track";
            std::string variation;
            int lapCount = 0;
            int opponentCount = 0;
            std::map<std::string, std::string> assists;
            int vehicleWeightKg = 0;
            std::string serverName;
            if (tableBase) {
                serverName = ReadOnlineServerName(*tableBase).value_or("");
                std::tie(track, variation) = DetectTrackAndVariation(ctx.base, *tableBase);
                std::tie(lapCount, opponentCount) = ReadRaceSettings(*tableBase);
                assists = ReadAssistSettings(*tableBase);
                DebugLog((L"assists: " + std::to_wstring(assists.size()) + L" of 4 settings resolved").c_str());
                vehicleWeightKg = ReadVehicleWeight(*tableBase);
                DebugLog((L"vehicle weight: " + std::to_wstring(vehicleWeightKg) + L" kg").c_str());
            }

            // Every car's tuning from its own race assembly. The local
            // player's falls back to cars5.ccrs per category (it lags
            // behind a tune set after Restart or before backing out of the
            // Tune screen).
            auto raceCars = ReadRaceCars(tableBase.value_or(0));
            AssignRaceCars(players, raceCars);
            if (tableBase) ApplyRacerSimInfo(ctx.base, *tableBase, players);
            std::map<std::string, int> tuning;
            if (local) {
                auto carKey = tableBase ? LocalPlayerCarKey(*tableBase, true) : std::nullopt;
                DebugLog((L"tuning: reading for race -- local player's car '" + WidenAscii(local->car) +
                          L"', selected car key '" + (carKey ? WidenAscii(*carKey) : L"(unresolved)") + L"'")
                             .c_str());
                tuning = ReadTuningForRace(raceCars, local->car, carKey, local->slot_index);
                FindLocalPlayer(players)->tuning = tuning;
            } else {
                DebugLog(L"tuning: skipped -- no local player identified");
            }

            RaceResult race;
            race.game_mode = *LoggedGameModeName(*eventInfo.gameMode);
            if (*eventInfo.gameMode == kGameModeEliminationRace) {
                int winnerLaps = EliminationLapCount(players);
                DebugLog((L"elimination race: lap count " + std::to_wstring(winnerLaps) +
                          L" (winner's laps) in place of the lap setting " + std::to_wstring(lapCount))
                             .c_str());
                if (winnerLaps > 0) lapCount = winnerLaps;
            }
            race.lap_count = lapCount;
            race.opponent_count = opponentCount;
            race.track = track;
            race.variation = variation;
            race.timestamp = NowTimestamp();
            race.tuning = tuning;
            race.assists = assists;
            race.vehicle_weight_kg = vehicleWeightKg;
            race.server_name = serverName;
            race.players = players;
            auto quit = state.roster.Missing(players, scrape.present);
            state.lapSplits.Resolve(quit);
            for (auto& p : quit) {
                DebugLog((L"QUIT: '" + WidenAscii(p.name) + L"' left the race on lap " +
                          std::to_wstring(p.laps_completed) + L" -- kept from earlier reads")
                             .c_str());
                p.position = static_cast<int>(race.players.size()) + 1;
                race.players.push_back(std::move(p));
            }

            // race.players is final here (QUITs appended), so the replay's racers line up with results_roster
            if (auto replay = state.replay.Take(race.players, state.lapSplits)) {
                auto packed = PackReplay(*replay);
                auto gz = packed ? Gzip(packed->dump()) : std::nullopt;
                const bool tooBig = gz && gz->size() > kMaxReplayBytes;
                if (gz && !tooBig) race.replay_base64 = Base64(*gz);
                DebugLog((L"replay: " + std::to_wstring((*replay)["t_ms"].size()) + L" samples, " +
                          (gz ? std::to_wstring(gz->size()) + L" bytes gzipped" + (tooBig ? L" -- TOO BIG, not sent" : L"")
                              : std::wstring(L"packing FAILED -- not sent")))
                             .c_str());
                if (state.readCount > 0) {
                    DebugLog((L"replay: reading the game took " + std::to_wstring(state.readMsTotal / state.readCount) +
                              L" ms a poll on average, " + std::to_wstring(state.readMsMax) + L" ms at most, over " +
                              std::to_wstring(state.readCount) + L" polls (with the wait between the cars' two reads)")
                                 .c_str());
                }
            } else {
                DebugLog(L"replay: none recorded for this race");
            }

            bool identityTrusted = true;
            if (local) {
                if (!state.confirmedLocalName) {
                    state.confirmedLocalName = local->name;
                } else if (*state.confirmedLocalName != local->name) {
                    identityTrusted = false;
                }
            }

            EmitRace(race, ctx.logPath, ctx.apiConfig, ctx.queuePath, ctx.deadPath, identityTrusted);
            AttemptQueueFlush(ctx, state);
            state.emitGate.MarkEmitted(fingerprint);
            state.roster.Clear();
        }
    } else {
        state.emitGate.ObserveEmpty();
    }

    // not mid-race: a slow network would leave a gap in the replay. raceStarted too, as a race that's quit stays
    // Recording() until the next one starts
    const bool racing = raceStarted && state.replay.Recording();
    if (!racing && state.queuePending && std::chrono::steady_clock::now() >= state.nextFlushAt) {
        AttemptQueueFlush(ctx, state);
    }
}

// Its own thread, so a slow network can't delay a poll. Owns `param`, its copy of the ApiConfig.
DWORD WINAPI HeartbeatThreadMain(LPVOID param) {
    std::unique_ptr<ApiConfig> config(static_cast<ApiConfig*>(param));
    while (true) {
        auto hb = PostHeartbeat(*config);
        if (!hb.ok) DebugLog((L"heartbeat failed: " + WidenAscii(hb.message)).c_str());
        Sleep(static_cast<DWORD>(kHeartbeatIntervalSeconds * 1000));
    }
}

void RunPollLoop(HMODULE hModule) {
    auto base = FindModuleBase(L"Wreckfest_x64.exe");
    AppendMarker(hModule, base ? L"worker thread started, module base resolved"
                               : L"worker thread started, module base NOT FOUND -- exiting");
    if (!base) return;

    PollContext ctx;
    ctx.base = *base;
    ctx.logPath = PluginFilePath(hModule, L"race_log.jsonl");
    ctx.queuePath = PluginFilePath(hModule, L"pending_races.jsonl");
    ctx.deadPath = PluginFilePath(hModule, L"failed_races.jsonl");

    // Opt-in diagnostics: a `debug.txt` marker file dropped next to the .asi
    // (same directory as the files above) turns on verbose logging to
    // debug_log.txt for this session -- see README's troubleshooting
    // section. DebugLog() calls everywhere else stay no-ops otherwise.
    // kAlwaysDebugLog skips the marker check, for diagnostic builds handed
    // to a player investigating a problem.
    std::wstring debugMarker = PluginFilePath(hModule, L"debug.txt");
    bool markerFound = !debugMarker.empty() && GetFileAttributesW(debugMarker.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (kAlwaysDebugLog || markerFound) {
        InitDebugLog(PluginFilePath(hModule, L"debug_log.txt"));
        DebugLog(markerFound ? L"debug logging enabled (debug.txt marker found)"
                             : L"debug logging enabled (always on in this build)");
        DebugLog((L"plugin version " + WidenAscii(kPluginVersion) + L", built " + WidenAscii(__DATE__ " " __TIME__))
                     .c_str());
    }

    ctx.apiConfig.api_key = LoadApiKey(PluginFilePath(hModule, L"api-key.txt"));
    RemoteApiDefaults remote = FetchRemoteApiDefaults(kRemoteConfigUrl);
    ctx.apiConfig.supabase_url = remote.supabase_url;
    ctx.apiConfig.supabase_anon_key = remote.supabase_anon_key;
    ctx.apiConfig.heartbeat_url = remote.heartbeat_url;
    if (!ApiConfigComplete(ctx.apiConfig)) {
        DebugLog(L"API posting deferred this run: api-key.txt and/or remote config (wfracelog.com) unavailable "
                 L"-- races will be queued and sent on a future run once config loads");
    }

    if (ApiConfigComplete(ctx.apiConfig) && !ctx.apiConfig.heartbeat_url.empty()) {
        auto config = std::make_unique<ApiConfig>(ctx.apiConfig);
        if (HANDLE thread = CreateThread(nullptr, 0, HeartbeatThreadMain, config.get(), 0, nullptr)) {
            config.release();  // the thread's now
            CloseHandle(thread);
        } else {
            DebugLog(L"heartbeat thread FAILED to start");
        }
    }

    WorkerLoopState state;
    // Drain any backlog left over from an offline session before doing
    // anything else -- the common case is "was offline last session,
    // online now".
    if (ApiConfigComplete(ctx.apiConfig) && !ReadQueue(ctx.queuePath).empty()) {
        state.queuePending = FlushQueue(ctx.apiConfig, ctx.queuePath, ctx.deadPath).remaining;
    }
    state.nextFlushAt = SecondsFromNow(kFlushBackoffSeconds[0]);

    while (true) {
        // Coarse safety net: an unanticipated bad pointer chain anywhere
        // in RunOneTick degrades to "skip this tick" rather than crashing
        // Wreckfest. The fine-grained per-read guards inside ScrapePlayers
        // etc. are the primary defense; this is the backstop.
        SehGuarded([&] {
            RunOneTick(ctx, state);
            return 0;
        });
        Sleep(static_cast<DWORD>(kPollIntervalSeconds * 1000));
    }
}

}  // namespace

DWORD WINAPI WorkerThreadMain(LPVOID param) {
    HMODULE hModule = static_cast<HMODULE>(param);
    InstallSehGuard();
    RunPollLoop(hModule);
    return 0;
}

}  // namespace wreckfest_telemetry
