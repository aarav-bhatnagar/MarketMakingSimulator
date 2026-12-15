#pragma once
// Test-day guard and ledger (SPEC §7.1, A1-B4/B5). App-side only: it does file I/O.
//
// Days d1-d4 of BTCUSDT and ETHUSDT are dev days. The generated demo market (symbol
// SYNTHETIC, date 20000101) is exempt: it is neither a dev day nor a test day. Any other
// symbol or date counts as a test day: it may be simulated only with a frozen
// pre-registration file that lists it, and every simulation of it appends one line to the
// test ledger before it starts.
#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "sha256.hpp"

namespace app {

// d1-d4; the same dates for BTCUSDT and ETHUSDT.
inline constexpr std::array<std::uint32_t, 4> kDevDays{20241201, 20250101, 20250201, 20250301};

inline bool is_dev_day(std::string_view symbol, std::uint32_t date) {
    return (symbol == "BTCUSDT" || symbol == "ETHUSDT") &&
           std::find(kDevDays.begin(), kDevDays.end(), date) != kDevDays.end();
}

// The public demo's generated market (python/mmml/synth_market.py): no real data in it.
inline bool is_generated_market(std::string_view symbol, std::uint32_t date) {
    return symbol == "SYNTHETIC" && date == 20000101;
}

// True when a run needs a pre-registration file and ledger lines.
inline bool is_guarded_day(std::string_view symbol, std::uint32_t date) {
    return !is_dev_day(symbol, date) && !is_generated_market(symbol, date);
}

struct Prereg {
    std::string path, sha256;
};

// Checks that `path` is a frozen pre-registration (SPEC §7.1) whose day list contains
// (symbol, date), and returns its hash. On failure err says why.
inline bool load_prereg(const std::string& path, const std::string& symbol, std::uint32_t date, Prereg& out,
                        std::string& err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "cannot open prereg file " + path;
        return false;
    }
    const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
    if (!j.is_object()) {
        err = path + ": not a JSON object";
        return false;
    }
    if (!j.contains("frozen") || j["frozen"] != true) {
        err = path + ": not frozen (\"frozen\": true is required)";
        return false;
    }
    for (const char* key : {"test_days", "primary_config", "grids", "model_latency_us", "order_notional", "q_max_units",
                            "k_method", "primary_metric"})
        if (!j.contains(key) || j[key].is_null()) {
            err = path + ": missing \"" + key + "\"";
            return false;
        }
    const nlohmann::json& days = j["test_days"];
    if (!days.is_object() || !days.contains(symbol) || !days[symbol].is_array() ||
        std::find(days[symbol].begin(), days[symbol].end(), nlohmann::json(date)) == days[symbol].end()) {
        err = path + ": " + symbol + " " + std::to_string(date) + " is not in test_days";
        return false;
    }
    out.path = path;
    out.sha256 = sha256_file(path);
    if (out.sha256.empty()) {
        err = "cannot hash " + path;
        return false;
    }
    return true;
}

// Appends one JSON line. The parent directory must already exist, so a run started from
// the wrong working directory fails instead of starting a second ledger.
inline bool append_ledger(const std::string& path, const nlohmann::json& line, std::string& err) {
    std::ofstream o(path, std::ios::binary | std::ios::app);
    if (o) o << line.dump() + "\n" << std::flush;
    if (!o) {
        err = "cannot append to the test ledger " + path + " (run from the repository root)";
        return false;
    }
    return true;
}

}  // namespace app
