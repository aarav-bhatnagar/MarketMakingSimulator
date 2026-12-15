#pragma once
// File helper for SigStream: reads a whole .sig file into memory with std::ifstream
// (standard C++, as in event_reader). Kept out of sig_stream.hpp so a WASM build can load
// the stream from a fetched byte buffer instead.

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "mmsim/sig_stream.hpp"

namespace mmsim {

inline bool read_file_bytes(const std::string& path, std::vector<std::byte>& out, std::string& err) {
    out.clear();
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        err = "cannot open " + path;
        return false;
    }
    const std::streamoff n = f.tellg();
    if (n < 0) {
        err = "cannot size " + path;
        return false;
    }
    out.resize(static_cast<std::size_t>(n));
    f.seekg(0);
    if (n > 0 && !f.read(reinterpret_cast<char*>(out.data()), n)) {
        err = "short read on " + path;
        return false;
    }
    return true;
}

// Loads `path` into `s` with the consumer's model latency, and fails unless the header's
// date and symbol match (the form backtests must use). On failure err says why.
inline bool load_sig_file(const std::string& path, std::int64_t model_latency_us, std::uint32_t expected_date,
                          std::string_view expected_symbol, SigStream& s, std::string& err) {
    std::vector<std::byte> buf;
    if (!read_file_bytes(path, buf, err)) return false;
    if (!s.load(buf, model_latency_us, expected_date, expected_symbol)) {
        err = path + ": " + std::string(s.error());
        return false;
    }
    return true;
}

// Unchecked variant (tools/tests): no date/symbol check.
inline bool load_sig_file(const std::string& path, std::int64_t model_latency_us, SigStream& s, std::string& err) {
    std::vector<std::byte> buf;
    if (!read_file_bytes(path, buf, err)) return false;
    if (!s.load(buf, model_latency_us)) {
        err = path + ": " + std::string(s.error());
        return false;
    }
    return true;
}

}  // namespace mmsim
