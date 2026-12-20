#pragma once

#include <cstddef>
#include <string>

#include "io/Config.h"
#include "json.hpp"

namespace wreckfest_telemetry {

struct PostResult {
    bool ok;
    bool retryable;  // meaningful only when ok == false
    std::string message;
};

// POSTs one race payload to the Supabase RPC endpoint configured in
// `config`, via HttpClient's generic HttpPost. api_key is injected here,
// at send time -- callers must never persist a payload that already has
// it baked in (the queue file gets the payload before this call, not
// after).
//
// Response handling: the backend answers HTTP 200 even for validation
// failures -- the real success signal is the in-body JSON "success" field.
// A non-2xx status is retryable only if >=500 or in {408, 429}; a
// non-JSON/non-object body is treated as retryable (proxy/captive-portal
// misbehavior, not a real rejection). A malformed supabase_url is treated
// as not retryable -- retrying won't fix it. Never throws.
//
// timeoutSeconds is for a small body; PostPayload adds time for a bigger
// one (see UploadTimeoutSeconds), so a race with a large replay isn't cut
// off mid-upload on a slow connection -- and then again on every retry.
PostResult PostPayload(const ApiConfig& config, nlohmann::json payload, double timeoutSeconds = 10.0);

// Upload speed the timeout allows for: 256 KB/s (about 2 Mbit/s), so a
// 10 MB replay (~13 MB as base64) gets ~53 s on top of the base timeout.
inline constexpr double kMinUploadBytesPerSecond = 256.0 * 1024.0;

inline double UploadTimeoutSeconds(double baseSeconds, size_t bodyBytes) {
    return baseSeconds + static_cast<double>(bodyBytes) / kMinUploadBytesPerSecond;
}

// Tells the backend the game is running (shown as "online now" on the
// site). Sends nothing but the api_key -- no server or game state -- to
// config.heartbeat_url (the heartbeat_wf1 RPC).
PostResult PostHeartbeat(const ApiConfig& config);

}  // namespace wreckfest_telemetry
