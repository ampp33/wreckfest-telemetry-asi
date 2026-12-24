#include "replay/ReplayEncode.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>

#include "miniz.h"

namespace wreckfest_telemetry {

namespace {

struct Field {
    const char* name;
    int order;  // 0: the values, 1: their changes, 2: the changes of their changes -- whichever gzips smallest
};
// The site's unpackReplay (raceReplay.js) has the same table: changing it needs a new format version.
constexpr Field kFields[] = {{"x", 2}, {"y", 2}, {"z", 2}, {"kmh", 1}, {"hdg", 1}, {"drift", 1}, {"vy", 1}, {"pitch", 1},
                             {"roll", 1}, {"gear", 0}, {"pos", 1}, {"hp", 1}, {"slip", 0}, {"dmg", 1}};
constexpr int64_t kMaxValue = 1'000'000'000;  // keeps the sums below far from overflow

// One series as a string, a character per value; false if one doesn't fit. `at(i)` is value i, a number or null.
template <typename At>
bool PackSeries(size_t count, int order, At at, std::string& out) {
    int64_t last = 0, lastChange = 0;
    for (size_t i = 0; i < count; ++i) {
        const nlohmann::json& value = at(i);
        if (value.is_null()) {
            out += ' ';
            continue;
        }
        const auto v = value.get<int64_t>();
        if (v < -kMaxValue || v > kMaxValue) return false;
        const int64_t change = v - last;
        const int64_t n = order == 0 ? v : order == 1 ? change : change - lastChange;
        last = v, lastChange = change;
        int64_t code = '#' + (n < 0 ? -2 * n - 1 : 2 * n);  // from '#', past the space and the quote
        if (code >= 0xD800) code += 0x800;                  // skips the surrogates, which aren't characters
        if (code > 0x10FFFF) return false;
        if (code < 0x80) {
            out += static_cast<char>(code);
            continue;
        }
        const int more = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;  // UTF-8 bytes after the first
        out += static_cast<char>((0xFF00 >> (more + 1) & 0xFF) | code >> (6 * more));
        for (int k = more - 1; k >= 0; --k) out += static_cast<char>(0x80 | (code >> (6 * k) & 0x3F));
    }
    return true;
}

}  // namespace

std::optional<nlohmann::json> PackReplay(const nlohmann::json& replay) {
    const auto& times = replay["t_ms"];
    const size_t count = times.size();
    nlohmann::json out = {{"version", replay["version"]}, {"racers", nlohmann::json::array()}};
    std::string series;
    if (!PackSeries(count, 1, [&](size_t i) -> const nlohmann::json& { return times[i]; }, series)) return std::nullopt;
    out["t_ms"] = series;
    for (const auto& racer : replay["racers"]) {
        out["racers"].push_back({{"laps_ms", racer["laps_ms"]}, {"resets", racer["resets"]}});
    }
    const nlohmann::json null;
    for (const auto& [name, order] : kFields) {
        auto& column = out[name] = nlohmann::json::array();
        const bool nested = std::string_view(name) == "slip" || std::string_view(name) == "dmg";  // a list per sample
        for (const auto& racer : replay["racers"]) {
            const auto& values = racer[name];
            if (!nested) {
                series.clear();
                if (!PackSeries(count, order, [&](size_t i) -> const nlohmann::json& { return values[i]; }, series)) return std::nullopt;
                column.push_back(series);
                continue;
            }
            size_t parts = 0;  // wheels or damage sectors
            for (const auto& v : values) parts = std::max(parts, v.size());
            auto packed = nlohmann::json::array();
            for (size_t part = 0; part < parts; ++part) {
                series.clear();
                auto at = [&](size_t i) -> const nlohmann::json& { return part < values[i].size() ? values[i][part] : null; };
                if (!PackSeries(count, order, at, series)) return std::nullopt;
                packed.push_back(series);
            }
            column.push_back(packed);
        }
    }
    return out;
}

std::optional<std::string> Gzip(const std::string& data) {
    size_t deflatedLen = 0;
    void* deflated = tdefl_compress_mem_to_heap(data.data(), data.size(), &deflatedLen, TDEFL_DEFAULT_MAX_PROBES * 4);
    if (!deflated) return std::nullopt;
    // header: magic, deflate, no flags, no mtime, max compression, unknown OS
    std::string out("\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\xff", 10);
    out.append(static_cast<const char*>(deflated), deflatedLen);
    std::free(deflated);
    auto crc = static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char*>(data.data()), data.size()));
    auto size = static_cast<uint32_t>(data.size());
    for (uint32_t v : {crc, size}) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));  // little-endian
    }
    return out;
}

std::string Base64(const std::string& bytes) {
    static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        uint32_t n = static_cast<unsigned char>(bytes[i]) << 16;
        if (i + 1 < bytes.size()) n |= static_cast<unsigned char>(bytes[i + 1]) << 8;
        if (i + 2 < bytes.size()) n |= static_cast<unsigned char>(bytes[i + 2]);
        out += kAlphabet[(n >> 18) & 63];
        out += kAlphabet[(n >> 12) & 63];
        out += i + 1 < bytes.size() ? kAlphabet[(n >> 6) & 63] : '=';
        out += i + 2 < bytes.size() ? kAlphabet[n & 63] : '=';
    }
    return out;
}

}  // namespace wreckfest_telemetry
