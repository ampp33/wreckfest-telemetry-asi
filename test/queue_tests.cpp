// The race folders, the send/retry logic around them and the upgrade from the old layout
// (io/RaceStore.cpp, io/Queue.cpp, io/Upgrade.cpp), run natively against a temp folder with PostPayload
// faked: each test scripts what the "API" answers and checks which files land in pending\, failed\ and
// uploaded\.
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "io/AtomicFile.h"
#include "io/Queue.h"
#include "io/RaceStore.h"
#include "io/Upgrade.h"
#include "net/SupabaseClient.h"

namespace fs = std::filesystem;

// ── Fakes for the Windows-only pieces Queue.cpp links against ─────────────
namespace wreckfest_telemetry {

std::deque<PostResult> g_answers;            // next answers; empty = ok
std::vector<nlohmann::json> g_sentPayloads;  // what was posted, in order

PostResult PostPayload(const ApiConfig&, nlohmann::json payload, double) {
    g_sentPayloads.push_back(std::move(payload));
    if (g_answers.empty()) return {true, false, "ok"};
    PostResult r = g_answers.front();
    g_answers.pop_front();
    return r;
}

bool ApiConfigComplete(const ApiConfig&) { return true; }

bool AtomicWriteFile(const std::wstring& path, const std::string& content) {
    std::ofstream out(fs::path(path), std::ios::binary | std::ios::trunc);
    out << content;
    return static_cast<bool>(out);
}

}  // namespace wreckfest_telemetry

using namespace wreckfest_telemetry;

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", what);
        ++g_failures;
    }
}

const PostResult kRetry{false, true, "network error: request failed"};
const PostResult kReject{false, false, "rejected: nope"};

struct TempRaces {
    fs::path root;
    RaceDirs dirs;
    ApiConfig config;
    explicit TempRaces(const char* name) {
        root = fs::temp_directory_path() / (std::string("wft_races_test_") + name);
        fs::remove_all(root);
        dirs = RaceDirsUnder((root / "wreckfest_telemetry").wstring());
        EnsureRaceDirs(dirs);
        g_answers.clear();
        g_sentPayloads.clear();
    }
    ~TempRaces() { fs::remove_all(root); }
    static std::string Slurp(const std::wstring& p) {
        std::ifstream in{fs::path(p), std::ios::binary};
        std::stringstream s;
        s << in.rdbuf();
        return s.str();
    }
    // Files in `dir` whose name ends in `suffix` ("" for all).
    static int Files(const std::wstring& dir, const std::string& suffix) {
        int n = 0;
        for (auto& e : fs::directory_iterator(fs::path(dir))) {
            std::string name = e.path().filename().string();
            n += name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
        }
        return n;
    }
};

std::string ReplayOf(const std::string& vehicle) { return "H4sI" + std::string(1000, 'A') + vehicle; }

nlohmann::json Race(const std::string& vehicle, bool withReplay) {
    nlohmann::json p = {{"track", "T"}, {"variant", "V"}, {"vehicle", vehicle}};
    if (withReplay) p["replay"] = ReplayOf(vehicle);
    return p;
}

void TestRaceIds() {
    TempRaces t("ids");
    std::set<std::string> ids;
    for (int i = 0; i < 1000; ++i) ids.insert(NewRaceId(t.dirs));
    Check(ids.size() == 1000, "NewRaceId never repeats within a run");

    // A race already on disk with a "future" id (clock set back) is stepped past.
    std::string next = std::to_string(std::stoll(NewRaceId(t.dirs)) + 1);
    StoredRace r;
    r.id = next;
    WriteRace(t.dirs.failed, r);
    Check(NewRaceId(t.dirs) != next, "NewRaceId skips an id already on disk");

    std::vector<std::string> unsorted = {"999", "1000", "20"};
    for (const auto& id : unsorted) {
        StoredRace s;
        s.id = id;
        WriteRace(t.dirs.uploaded, s);
    }
    Check(ListRaceIds(t.dirs.uploaded) == std::vector<std::string>{"20", "999", "1000"}, "ids listed in numeric order");
}

void TestUploadTimeout() {
    Check(UploadTimeoutSeconds(10.0, 0) == 10.0, "no body: the base timeout");
    double big = UploadTimeoutSeconds(10.0, 13 * 1024 * 1024);
    Check(big > 60.0 && big < 70.0, "13 MB body: ~52 s on top of the base");
}

void TestSentAtOnce() {
    TempRaces t("sent");
    PostOrQueue(t.config, Race("a", true), "100", t.dirs);
    Check(g_sentPayloads.size() == 1 && g_sentPayloads[0].contains("replay"), "posted with its replay");
    Check(ListRaceIds(t.dirs.pending).empty(), "nothing pending");
    auto up = ReadRace(t.dirs.uploaded, "100");
    Check(up && up->payload.value("vehicle", "") == "a" && !up->uploaded_at.empty(), "recorded in uploaded\\");
    Check(!up->payload.contains("replay") && !HasReplay(t.dirs.uploaded, "100"), "no replay kept for uploads");
}

void TestRetryThenSend() {
    TempRaces t("retry");
    g_answers = {kRetry};
    PostOrQueue(t.config, Race("a", true), "200", t.dirs);

    Check(TempRaces::Slurp(RaceFilePath(t.dirs.pending, "200")).find("H4sI") == std::string::npos,
          "race file holds no replay base64");
    Check(ReadReplay(t.dirs.pending, "200") == ReplayOf("a"), "replay-200.json beside it");
    Check(ReadRace(t.dirs.pending, "200")->attempts == 1, "one attempt counted");

    g_answers = {kRetry};
    auto r = FlushQueue(t.config, t.dirs);
    Check(r.sent == 0 && r.remaining == 1, "retry fails again: still pending");
    Check(ReadRace(t.dirs.pending, "200")->attempts == 2, "attempts updated in the race file");

    g_sentPayloads.clear();
    r = FlushQueue(t.config, t.dirs);
    Check(r.sent == 1 && r.remaining == 0, "flush sends it");
    Check(g_sentPayloads.size() == 1 && g_sentPayloads[0].value("replay", "") == ReplayOf("a"),
          "replay read back from its file");
    Check(!g_sentPayloads[0].contains("id") && !g_sentPayloads[0].contains("attempts"), "only the payload is sent");
    Check(TempRaces::Files(t.dirs.pending, "") == 0, "pending\\ emptied, replay included");
    Check(ReadRace(t.dirs.uploaded, "200").has_value(), "moved to uploaded\\");
}

void TestRejected() {
    TempRaces t("reject");
    g_answers = {kReject};
    PostOrQueue(t.config, Race("a", true), "300", t.dirs);
    auto f = ReadRace(t.dirs.failed, "300");
    Check(f && !f->failed_at.empty() && f->last_error == "rejected: nope", "rejected race in failed\\");
    Check(ReadReplay(t.dirs.failed, "300") == ReplayOf("a"), "with its replay");

    // Rejected on a retry: both files move from pending\ to failed\.
    g_answers = {kRetry};
    PostOrQueue(t.config, Race("b", true), "301", t.dirs);
    g_answers = {kReject};
    FlushQueue(t.config, t.dirs);
    Check(TempRaces::Files(t.dirs.pending, "") == 0, "nothing left in pending\\");
    Check(ReadRace(t.dirs.failed, "301") && ReadReplay(t.dirs.failed, "301") == ReplayOf("b"),
          "race and replay moved to failed\\");
}

void TestFailedTrimmed() {
    TempRaces t("trim");
    for (int i = 0; i < 25; ++i) {
        g_answers = {kReject};
        PostOrQueue(t.config, Race("car" + std::to_string(i), true), std::to_string(1000 + i), t.dirs);
    }
    auto ids = ListRaceIds(t.dirs.failed);
    Check(ids.size() == kMaxFailedRaces && ids.front() == "1005" && ids.back() == "1024", "failed\\ keeps the newest 20");
    Check(TempRaces::Files(t.dirs.failed, "-replay.json") == 20, "dropped races' replays deleted too");
}

void TestUploadedTrimmed() {
    TempRaces t("uptrim");
    for (int i = 0; i < 105; ++i) PostOrQueue(t.config, Race("c", true), std::to_string(5000 + i), t.dirs);
    auto ids = ListRaceIds(t.dirs.uploaded);
    Check(ids.size() == kMaxUploadedRaces && ids.front() == "5005", "uploaded\\ keeps the newest 100");
}

void TestOrderBehindBacklog() {
    TempRaces t("order");
    g_answers = {kRetry};
    PostOrQueue(t.config, Race("first", true), "500", t.dirs);
    g_answers = {kRetry};  // backlog flush fails again -> second is queued behind it, unsent
    PostOrQueue(t.config, Race("second", true), "501", t.dirs);
    Check(ListRaceIds(t.dirs.pending) == std::vector<std::string>{"500", "501"}, "both pending, in order");
    auto q = ReadRace(t.dirs.pending, "501");
    Check(q && q->attempts == 0, "the one queued behind the backlog was never tried");
    g_sentPayloads.clear();
    auto r = FlushQueue(t.config, t.dirs);
    Check(r.sent == 2 && g_sentPayloads[0].value("vehicle", "") == "first", "flushed oldest first");
}

void TestMissingReplayStillSends() {
    TempRaces t("missing");
    g_answers = {kRetry};
    PostOrQueue(t.config, Race("a", true), "600", t.dirs);
    DeleteReplay(t.dirs.pending, "600");
    g_sentPayloads.clear();
    FlushQueue(t.config, t.dirs);
    Check(g_sentPayloads.size() == 1 && !g_sentPayloads[0].contains("replay"), "race sent without its lost replay");
}

void TestUnposted() {
    TempRaces t("unposted");
    KeepUnpostedRecord(t.dirs, "700", nlohmann::json{{"track", "T"}}, ReplayOf("x"), "not posted: no local player");
    auto r = ReadRace(t.dirs.failed, "700");
    Check(r && r->payload.is_null() && r->record.value("track", "") == "T", "no-payload race kept with its record");
    Check(ReadReplay(t.dirs.failed, "700") == ReplayOf("x"), "and its replay");

    KeepUnpostedRace(t.dirs, "701", Race("y", true), "not posted: identity unconfirmed");
    r = ReadRace(t.dirs.failed, "701");
    Check(r && r->payload.value("vehicle", "") == "y" && !r->payload.contains("replay"), "payload kept, replay split");
    Check(ReadReplay(t.dirs.failed, "701") == ReplayOf("y"), "replay from the payload");
    Check(g_sentPayloads.empty(), "never posted");
}

void TestQueuedWithoutPosting() {
    TempRaces t("queued");
    QueueRace(t.dirs, "800", Race("q", true), "not posted yet: config");
    auto r = ReadRace(t.dirs.pending, "800");
    Check(r && r->attempts == 0 && g_sentPayloads.empty(), "kept in pending\\ untried");
    Check(fs::exists(fs::path(RaceFilePath(t.dirs.pending, "800")).parent_path() / "800-race.json") &&
              fs::exists(fs::path(t.dirs.pending) / "800-replay.json"),
          "files named <id>-race.json / <id>-replay.json");
}

void TestUpgradeAndTidy() {
    TempRaces t("upgrade");
    fs::path pluginDir = t.root;
    fs::path dataDir = t.root / "wreckfest_telemetry";
    {
        std::ofstream out(pluginDir / "pending_races.jsonl", std::ios::binary);
        for (const char* v : {"old1", "old2"}) {
            out << nlohmann::json{{"queued_at", "2026-01-01 00:00:00"}, {"attempts", 3}, {"last_error", "e"},
                                  {"payload", Race(v, true)}}
                       .dump()
                << "\n";
        }
        out << "not json\n";
    }
    {
        std::ofstream out(pluginDir / "failed_races.jsonl", std::ios::binary);
        for (int i = 0; i < 22; ++i) {
            out << nlohmann::json{{"queued_at", "x"}, {"attempts", 1}, {"last_error", "e"},
                                  {"payload", Race("dead" + std::to_string(i), i % 2 == 0)}, {"failed_at", "y"}}
                       .dump()
                << "\n";
        }
    }
    { std::ofstream(pluginDir / "race_log.jsonl") << "{}\n"; }
    { std::ofstream(pluginDir / "debug_log.txt") << "old log"; }
    { std::ofstream(dataDir / "debug_log.txt") << "new log"; }
    WriteRace(t.dirs.pending, [] {
        StoredRace r;
        r.id = "42";
        r.replay = "orphan";
        return r;
    }());
    fs::remove(fs::path(RaceFilePath(t.dirs.pending, "42")));
    { std::ofstream(fs::path(t.dirs.pending) / "7-race.json.tmp") << "half"; }
    { std::ofstream(fs::path(t.dirs.pending) / "notes.txt") << "not ours"; }

    MoveOldFiles(pluginDir.wstring(), dataDir.wstring());
    Check(!fs::exists(pluginDir / "race_log.jsonl") && fs::exists(dataDir / "race_log.jsonl"), "old files moved in");
    Check(TempRaces::Slurp((dataDir / "debug_log.txt").wstring()) == "new log" && fs::exists(pluginDir / "debug_log.txt"),
          "a file already in the data dir isn't overwritten");

    ConvertOldQueueFiles(dataDir.wstring(), t.dirs);
    TidyRaceDirs(t.dirs);

    Check(!fs::exists(dataDir / "pending_races.jsonl") && !fs::exists(dataDir / "failed_races.jsonl"),
          "old queue files deleted once converted");
    auto pending = ListRaceIds(t.dirs.pending);
    Check(pending.size() == 2, "both queued races converted to pending\\");
    auto first = ReadRace(t.dirs.pending, pending[0]);
    Check(first && first->payload.value("vehicle", "") == "old1" && first->attempts == 3 &&
              first->captured_at == "2026-01-01 00:00:00",
          "converted in order, fields kept");
    Check(ReadReplay(t.dirs.pending, pending[0]) == ReplayOf("old1"), "inline replay split into its file");
    Check(ListRaceIds(t.dirs.failed).size() == kMaxFailedRaces, "failed\\ trimmed to 20 after converting 22");
    Check(!HasReplay(t.dirs.pending, "42"), "replay without a race swept");
    Check(!fs::exists(fs::path(t.dirs.pending) / "7-race.json.tmp"), "temp file swept");
    Check(fs::exists(fs::path(t.dirs.pending) / "notes.txt"), "files that aren't ours left alone");

    g_sentPayloads.clear();
    FlushQueue(t.config, t.dirs);
    Check(g_sentPayloads.size() == 2 && g_sentPayloads[0].contains("replay"), "converted races sent with replays");
}

}  // namespace

int main() {
    TestRaceIds();
    TestUploadTimeout();
    TestSentAtOnce();
    TestRetryThenSend();
    TestRejected();
    TestFailedTrimmed();
    TestUploadedTrimmed();
    TestOrderBehindBacklog();
    TestMissingReplayStillSends();
    TestUnposted();
    TestQueuedWithoutPosting();
    TestUpgradeAndTidy();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("queue_tests: all passed\n");
    return 0;
}
