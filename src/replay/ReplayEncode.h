#pragma once

#include <optional>
#include <string>

#include "json.hpp"

namespace wreckfest_telemetry {

// ReplayRecorder::Take's JSON laid out to gzip to about half the size (format 6, see the site's docs/external-api.md):
// each field's samples become one string per racer, a character per change between samples. nullopt if a value is
// too far off to be real (kilometers between samples).
std::optional<nlohmann::json> PackReplay(const nlohmann::json& replay);

// gzip (RFC 1952) of `data`, best compression; nullopt if compression fails.
// gzip rather than zlib: the site's storage serves the file with
// Content-Encoding: gzip and browsers unpack it themselves.
std::optional<std::string> Gzip(const std::string& data);

// Standard base64 with padding -- how the API takes binary inside its JSON body.
std::string Base64(const std::string& bytes);

}  // namespace wreckfest_telemetry
