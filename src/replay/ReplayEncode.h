#pragma once

#include <optional>
#include <string>

namespace wreckfest_telemetry {

// gzip (RFC 1952) of `data`, best compression; nullopt if compression fails.
// gzip rather than zlib: the site's storage serves the file with
// Content-Encoding: gzip and browsers unpack it themselves.
std::optional<std::string> Gzip(const std::string& data);

// Standard base64 with padding -- how the API takes binary inside its JSON body.
std::string Base64(const std::string& bytes);

}  // namespace wreckfest_telemetry
