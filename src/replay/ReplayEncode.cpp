#include "replay/ReplayEncode.h"

#include <cstdlib>

#include "miniz.h"

namespace wreckfest_telemetry {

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
