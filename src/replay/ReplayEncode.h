#pragma once

#include <cstddef>
#include <optional>
#include <string>

namespace wreckfest_telemetry {

// The most gzipped replay the API takes (insert_race_with_api_key_wf1 rejects the whole race over it).
// A bigger replay is left off so the race itself still gets in.
inline constexpr size_t kMaxReplayGzipBytes = 10 * 1024 * 1024;

// gzip (RFC 1952) of `data`, best compression; nullopt if compression fails.
// gzip rather than zlib: the site's storage serves the file with
// Content-Encoding: gzip and browsers unpack it themselves.
std::optional<std::string> Gzip(const std::string& data);

// Standard base64 with padding -- how the API takes binary inside its JSON body.
std::string Base64(const std::string& bytes);

}  // namespace wreckfest_telemetry
