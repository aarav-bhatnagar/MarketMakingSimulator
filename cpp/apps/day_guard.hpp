#pragma once
// Test-day guard and ledger (SPEC §7.1, A1-B4/B5). App-side only: it does file I/O.
//
// Days d1-d4 of BTCUSDT and ETHUSDT are dev days. The generated demo market (symbol
// SYNTHETIC, date 20000101) is exempt: it is neither a dev day nor a test day. Any other
// symbol or date counts as a test day: it may be simulated only when the run equals the
// frozen pre-registration (or an ablation listed in it) plus the fold's frozen selection
// file, from a clean git tree, and every simulation of it first appends a line to the test
// ledger. A test day can also be the validation day of the next fold (--stage validation):
// then the settings must be a point of the prereg's grids, and the day's own test runs must
// have finished before. The JSON schemas are in SPEC §7.1. Every error names the field that is wrong.
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "mmsim/sig_stream.hpp"
#include "mmsim/types.hpp"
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

// True when a run needs the frozen files and ledger lines.
inline bool is_guarded_day(std::string_view symbol, std::uint32_t date) {
    return !is_dev_day(symbol, date) && !is_generated_market(symbol, date);
}

// Every local_ts must fall on the header's UTC date, give or take this margin (a message
// sent just before midnight may be received just after it). The eight dev files stay inside
// the day without it, so a file relabelled with another date cannot pass.
inline constexpr std::int64_t kDateEdgeUs = 5'000'000;

inline bool check_event_dates(std::span<const mmsim::Event> ev, std::uint32_t date, std::string& err) {
    using namespace std::chrono;
    const year_month_day ymd{year{static_cast<int>(date / 10000)}, month{date / 100 % 100}, day{date % 100}};
    if (!ymd.ok()) {
        err = "header date " + std::to_string(date) + " is not a calendar date";
        return false;
    }
    const std::int64_t t0 = duration_cast<microseconds>(sys_days{ymd}.time_since_epoch()).count();
    const std::int64_t lo = t0 - kDateEdgeUs, hi = t0 + 86'400'000'000 + kDateEdgeUs;
    for (const mmsim::Event& e : ev)
        if (e.local_ts_us < lo || e.local_ts_us >= hi) {
            err = "event local_ts " + std::to_string(e.local_ts_us) + " is not on the header date " +
                  std::to_string(date);
            return false;
        }
    return true;
}

// ---------------------------------------------------------------- repository and git state

// The nearest ancestor of `from` that holds a .git entry; empty if there is none.
inline std::filesystem::path find_repo_root(std::filesystem::path from) {
    std::error_code ec;
    from = std::filesystem::absolute(from, ec);
    for (;; from = from.parent_path()) {
        if (std::filesystem::exists(from / ".git", ec)) return from;
        if (from == from.parent_path()) return {};
    }
}

// Runs a command and returns its exit code; out gets stdout without the final newline.
inline int run_cmd(const std::string& cmd, std::string& out) {
    out.clear();
#ifdef _WIN32
    FILE* p = _popen((cmd + " 2>NUL").c_str(), "r");
#else
    FILE* p = popen((cmd + " 2>/dev/null").c_str(), "r");
#endif
    if (!p) return -1;
    char buf[256];
    while (std::fgets(buf, sizeof buf, p)) out += buf;
#ifdef _WIN32
    const int rc = _pclose(p);
#else
    const int rc = pclose(p);
#endif
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return rc;
}

inline constexpr const char* kLedgerRel = "results/test_ledger.jsonl";

struct GitState {
    std::string commit;  // empty if unknown
    bool known = false;  // git ran and answered
    bool dirty = true;   // changes other than to the test ledger itself
};

inline GitState git_state(const std::filesystem::path& root) {
    std::string git = "git --no-optional-locks ";
    if (!root.empty()) git += "-C \"" + root.generic_string() + "\" ";
    GitState g;
    std::string out;
    if (run_cmd(git + "rev-parse HEAD", out) == 0 && out.size() == 40) g.commit = out;
    const int rc = run_cmd(git + "status --porcelain -- . \":(exclude)" + kLedgerRel + "\"", out);
    g.known = rc == 0 && !g.commit.empty();
    g.dirty = rc != 0 || !out.empty();
    return g;
}

// ------------------------------------------------------- pre-registration and selection

// Chosen per fold on the validation day, so they come from the selection file (under /as).
// The first three can be given in ticks or in basis points, in exactly one of the two forms.
struct TunedField {
    const char *name, *bp_name;
};
inline constexpr std::array<TunedField, 5> kTuned{{{"gamma", "gamma_bp"},
                                                   {"requote_ticks", "requote_bps"},
                                                   {"extra_half_spread_ticks", "extra_half_spread_bps"},
                                                   {"alpha", nullptr},
                                                   {"beta", nullptr}}};
// Limit of the fill_matched search when the widths are in bp and the config gives none (SPEC 6).
inline constexpr double kDefaultMaxExtraBps = 100.0;
inline constexpr std::array<const char*, 8> kTunedFields{
    "gamma", "gamma_bp", "requote_ticks", "requote_bps", "extra_half_spread_ticks", "extra_half_spread_bps",
    "alpha", "beta"};

// The grids of a prereg: {"as": [point, ...], "as_ml": [point, ...]}, where a point holds the
// five tuned fields, as in a selection file. Same rules as mmml.prereg.check_grid_parity
// (fixture: cpp/tests/fixtures/prereg_grids.json): the same number of distinct points for both
// strategies, one unit throughout, both can widen, AS does not use the signal, and every
// AS + ML point with alpha = beta = 0 is also an AS point.
inline bool check_grids(const nlohmann::json& grids, std::string& err) {
    using nlohmann::json;
    const auto fail = [&](const std::string& m) {
        err = "prereg: grids: " + m;
        return false;
    };
    if (!grids.is_object() || grids.size() != 2 || !grids.contains("as") || !grids.contains("as_ml"))
        return fail("need exactly the lists as and as_ml");
    const json* first = nullptr;
    for (const char* arm : {"as", "as_ml"}) {
        const json& g = grids[arm];
        if (!g.is_array() || g.empty()) return fail(std::string(arm) + " must be a non-empty list of points");
        std::set<double> widths;
        for (const json& p : g) {
            const std::string at = std::string(arm) + " point " + p.dump();
            if (!p.is_object() || p.size() != kTuned.size()) return fail(at + " must hold the five tuned fields");
            for (const TunedField& f : kTuned)
                if (p.contains(f.name) == (f.bp_name && p.contains(f.bp_name)))
                    return fail(at + " must give " + f.name + " in exactly one form");
            for (const json& v : p)
                if (!v.is_number()) return fail(at + " has a value that is not a number");
            if (!first) first = &p;
            for (const auto& [k, v] : p.items())
                if (!first->contains(k)) return fail("the points mix ticks and basis points");
            widths.insert(p.contains("extra_half_spread_bps") ? p["extra_half_spread_bps"].get<double>()
                                                              : p["extra_half_spread_ticks"].get<double>());
            if (std::count(g.begin(), g.end(), p) != 1) return fail(std::string(arm) + " has duplicates");
            const bool plain = p["alpha"] == 0 && p["beta"] == 0;
            if (std::string_view(arm) == "as" && !plain) return fail("as uses the signal");
            if (std::string_view(arm) == "as_ml" && plain &&
                std::find(grids["as"].begin(), grids["as"].end(), p) == grids["as"].end())
                return fail("as lacks the " + at);
        }
        if (widths.size() < 2) return fail(std::string(arm) + " cannot widen its quotes");
    }
    if (grids["as"].size() != grids["as_ml"].size())
        return fail("unequal tuning budget: as " + std::to_string(grids["as"].size()) + ", as_ml " +
                    std::to_string(grids["as_ml"].size()));
    return true;
}

// What the caller wants to run on a guarded day.
struct TestDayRequest {
    std::string symbol;
    std::uint32_t date = 0;
    nlohmann::json config;  // the complete effective mmsim config
    long long minutes = 0;
    const mmsim::SigMeta* sig = nullptr;  // the loaded --sig file, if any
    bool validation = false;              // --stage validation
    std::string prereg_path, selection_path;
    std::string ablation = "primary";
};

// What the frozen files say about it.
struct TestDayPlan {
    std::string prereg_sha256, selection_sha256, selection;  // selection = its name; no hash in validation
    std::string strategy;                                    // "as" or "as_ml"
    std::string config_sha256, exp_id;                       // identity of the settings
    std::int64_t horizon_us = 0;                             // signal fields: as_ml only
    std::string model_id, model_sha256;
    std::uint32_t signal_day = 0;              // test day of the fold that the model belongs to
    std::vector<std::string> signal_variants;  // prereg variants with the model configuration of this run
};

inline std::string sha256_text(const std::string& s) {
    Sha256 h;
    h.update(reinterpret_cast<const unsigned char*>(s.data()), s.size());
    return h.hex();
}

// Reads a frozen JSON object once, so the hash is that of the bytes that were parsed.
inline bool load_frozen_json(const std::string& what, const std::string& path, const char* schema, nlohmann::json& j,
                             std::string& sha, std::string& err) {
    if (path.empty()) {
        err = "no --" + what + " file given";
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "cannot open " + what + " file " + path;
        return false;
    }
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    j = nlohmann::json::parse(text, nullptr, false);
    if (!j.is_object()) {
        err = what + ": not a JSON object";
        return false;
    }
    if (!j.contains("schema") || j["schema"] != schema) {
        err = what + ": schema must be \"" + schema + "\"";
        return false;
    }
    if (!j.contains("frozen") || j["frozen"] != true) {
        err = what + ": frozen must be true";
        return false;
    }
    sha = sha256_text(text);
    return true;
}

// First difference between two JSON values as "/pointer: run has X, <source> has Y"; empty
// if they are equal. Numbers compare by value (1 == 1.0).
inline std::string json_diff(const nlohmann::json& run, const nlohmann::json& want, const std::string& source,
                             const std::string& at = "") {
    if (run.is_object() && want.is_object()) {
        std::set<std::string> keys;
        for (const auto& [k, v] : run.items()) keys.insert(k);
        for (const auto& [k, v] : want.items()) keys.insert(k);
        for (const std::string& k : keys) {
            const std::string p = at + "/" + k;
            if (!want.contains(k)) return p + ": run has " + run[k].dump() + ", " + source + " does not have it";
            if (!run.contains(k)) return p + ": run does not have it, " + source + " has " + want[k].dump();
            std::string d = json_diff(run[k], want[k], source, p);
            if (!d.empty()) return d;
        }
        return {};
    }
    if (run == want) return {};
    return at + ": run has " + run.dump() + ", " + source + " has " + want.dump();
}

// Numbers as doubles, so that 1 and 1.0 hash alike.
inline nlohmann::json canonical(const nlohmann::json& j) {
    if (j.is_number()) return j.get<double>();
    if (!j.is_structured()) return j;
    nlohmann::json out = j;
    for (auto& v : out) v = canonical(v);
    return out;
}

// A field that the prereg must leave to the selection file or to the run; empty if none.
inline std::string open_field(const nlohmann::json& c) {
    for (const char* f : kTunedFields)
        if (c.contains("as") && c["as"].contains(f)) return std::string("/as/") + f;
    if (c.contains("fill_matched") && c["fill_matched"].contains("target_fills")) return "/fill_matched/target_fills";
    for (const char* f : {"name", "arm"})
        if (c.contains(f)) return std::string("/") + f;
    return {};
}

inline std::string sig_model_hex(const mmsim::SigMeta& m) {
    char hex[65];
    for (int i = 0; i < 32; ++i) std::snprintf(hex + 2 * i, 3, "%02x", static_cast<unsigned>(m.model_sha256[i]));
    return hex;
}

// Checks a run on a guarded day against the frozen prereg and selection files (SPEC §7.1).
inline bool check_test_day(const TestDayRequest& rq, TestDayPlan& plan, std::string& err) {
    using nlohmann::json;
    plan = {};
    const auto fail = [&](const std::string& m) {
        err = m;
        return false;
    };
    if (rq.minutes != 0) return fail("minutes: must be 0 on a test day, run has " + std::to_string(rq.minutes));
    try {
        json pre, sel;
        if (!load_frozen_json("prereg", rq.prereg_path, "mmsim-prereg-1", pre, plan.prereg_sha256, err)) return false;
        for (const char* key : {"test_days", "primary_config", "grids", "horizon_us", "model_latency_us",
                                "order_notional", "q_max_units", "k_method", "primary_metric", "ablations", "model",
                                "claim", "sim_seeds", "dev_days", "dev_trials"})  // the last five: mmml.prereg
            if (!pre.contains(key) || pre[key].is_null()) return fail(std::string("prereg: missing ") + key);
        for (const char* key : {"test_days", "primary_config", "grids"})
            if (!pre[key].is_object() || pre[key].empty())
                return fail(std::string("prereg: ") + key + " must be a non-empty object");
        if (!pre["ablations"].is_object()) return fail("prereg: ablations must be an object");
        const json days = pre["test_days"].value(rq.symbol, json::array());
        if (std::find(days.begin(), days.end(), json(rq.date)) == days.end())
            return fail("prereg: test_days does not list " + rq.symbol + " " + std::to_string(rq.date));

        json want = pre["primary_config"];
        std::string bad = open_field(want);
        if (!bad.empty()) return fail("prereg: primary_config must not set " + bad);
        const std::array<std::array<const char*, 2>, 3> twice{{{"model_latency_us", "/exec/model_latency_us"},
                                                               {"order_notional", "/as/order_notional"},
                                                               {"q_max_units", "/as/q_max_units"}}};
        for (const auto& [key, ptr] : twice) {
            const json::json_pointer p(ptr);
            if (!want.contains(p) || want.at(p) != pre[key])
                return fail(std::string("prereg: ") + key + " differs from primary_config" + ptr);
        }
        plan.selection = "primary";
        json horizon = pre["horizon_us"], grids = pre["grids"];
        std::string source = "prereg primary_config";
        if (rq.ablation != "primary") {
            if (!pre["ablations"].contains(rq.ablation))
                return fail("ablation: \"" + rq.ablation + "\" is not listed in the prereg");
            const json& ab = pre["ablations"][rq.ablation];
            const json patch = ab.value("config", json::object());
            bad = open_field(patch);
            if (!bad.empty()) return fail("prereg: ablation " + rq.ablation + " must not set " + bad);
            want.merge_patch(patch);
            plan.selection = ab.value("selection", std::string("primary"));
            horizon = ab.value("horizon_us", horizon);
            if (ab.contains("grids")) {
                if (plan.selection == "primary")
                    return fail("prereg: ablation " + rq.ablation + " has its own grids, so it needs its own selection");
                grids = ab["grids"];
            }
            source = "prereg ablation " + rq.ablation;
        }
        // The one field a prereg may leave out: with widths in bp, it then stands for the documented default.
        if (rq.config.at("as").contains("extra_half_spread_bps") && want.contains("fill_matched") &&
            want["fill_matched"].is_object() && !want["fill_matched"].contains("max_extra_bps") &&
            !want["fill_matched"].contains("max_extra_ticks"))
            want["fill_matched"]["max_extra_bps"] = kDefaultMaxExtraBps;

        if (!check_grids(grids, err)) return false;

        // The model of AS + ML must come from the signal run of this fold (check_signal_line).
        const auto model_of = [&](const std::string& variant) {  // mmml.prereg.model_spec
            json m = pre["model"];
            m["horizon_us"] = pre["horizon_us"];
            if (variant == "primary") return canonical(m);
            const json& ab = pre["ablations"].at(variant);
            const json patch = ab.value("model", json::object());
            for (const auto& [k, v] : patch.items()) m[k] = v;
            m["horizon_us"] = ab.value("horizon_us", pre["horizon_us"]);
            return canonical(m);
        };
        const json model = model_of(rq.ablation);
        if (model == model_of("primary")) plan.signal_variants.push_back("primary");
        for (const auto& [name, ab] : pre["ablations"].items())
            if (model == model_of(name)) plan.signal_variants.push_back(name);
        plan.signal_day = rq.date;
        if (rq.validation) {  // the model tuned on this day is tested on the next one
            plan.signal_day = 0;
            for (const json& d : days) {
                const auto x = d.get<std::uint32_t>();
                if (x > rq.date && (plan.signal_day == 0 || x < plan.signal_day)) plan.signal_day = x;
            }
        }

        // Every field that is not tuned must equal the prereg; unknown fields are refused.
        json run = rq.config;
        const std::string arm = run.at("arm").get<std::string>();
        run.erase("name");
        run.erase("arm");
        json tuned = json::object();
        for (const char* f : kTunedFields) {
            if (!run.at("as").contains(f)) continue;
            tuned[f] = run["as"][f];
            run["as"].erase(f);
        }
        run.at("fill_matched").erase("target_fills");
        std::string diff = json_diff(run, want, source);
        if (!diff.empty()) return fail(diff);

        if (rq.sig && arm != "as") return fail("sig: arm " + arm + " takes no signal on a test day");
        plan.strategy = rq.sig ? "as_ml" : "as";
        const auto on_grid = [&](const std::string& strategy, const json& point) {
            return grids.contains(strategy) &&
                   std::find(grids[strategy].begin(), grids[strategy].end(), point) != grids[strategy].end();
        };
        json chosen;
        if (rq.validation) {
            // Tuning: any grid point of the strategy, on a day that a later fold validates on.
            if (arm != "as") return fail("arm: " + arm + " is not tuned; the validation stage runs arm as");
            if (!rq.selection_path.empty()) return fail("selection: the validation stage takes no --selection");
            if (plan.signal_day == 0)
                return fail("stage: no later test day is tuned on " + std::to_string(rq.date));
            if (!on_grid(plan.strategy, tuned))
                return fail("/as: " + tuned.dump() + " is not a point of the prereg grids for " + plan.strategy);
            chosen = tuned;
            if (rq.sig) {  // no selection names the model yet, so the ledger records it
                plan.horizon_us = horizon.get<std::int64_t>();
                plan.model_id = rq.sig->model_id;
                plan.model_sha256 = sig_model_hex(*rq.sig);
            }
        } else {
            // The tuned fields must equal the fold's selection, which must be on the grids.
            if (!load_frozen_json("selection", rq.selection_path, "mmsim-selection-1", sel, plan.selection_sha256, err))
                return false;
            std::uint32_t val_day = 0;  // d_{i-1}: the newest dev or test day before this one
            for (const std::uint32_t d : kDevDays)
                if (d < rq.date) val_day = std::max(val_day, d);
            for (const json& d : days)
                if (d.get<std::uint32_t>() < rq.date) val_day = std::max(val_day, d.get<std::uint32_t>());
            const json id{{"selection", plan.selection},
                          {"symbol", rq.symbol},
                          {"test_day", rq.date},
                          {"val_day", val_day},
                          {"prereg_sha256", plan.prereg_sha256}};
            for (const auto& [k, v] : id.items())
                if (!sel.contains(k) || sel[k] != v)
                    return fail("selection: " + k + " is " + (sel.contains(k) ? sel[k].dump() : "missing") + ", need " +
                                v.dump());
            chosen = sel.at("strategies").at(plan.strategy);
            for (const auto& [name, point] : sel["strategies"].items())
                if (!on_grid(name, point))
                    return fail("selection: strategies/" + name + " " + point.dump() + " is not in the prereg grids");
            diff = json_diff(tuned, chosen, "selection " + plan.strategy, "/as");
            if (!diff.empty()) return fail(diff);
            if (plan.strategy == "as_ml") {
                const json& sg = sel.at("signal");
                plan.horizon_us = sg.at("horizon_us").get<std::int64_t>();
                plan.model_id = sg.at("model_id").get<std::string>();
                plan.model_sha256 = sg.at("model_sha256").get<std::string>();
                if (horizon != plan.horizon_us)
                    return fail("selection: signal/horizon_us is " + std::to_string(plan.horizon_us) + ", prereg has " +
                                horizon.dump());
                if (plan.model_id.empty()) return fail("selection: signal/model_id is empty");
            }
        }

        // Identity of the experiment: the settings only. The run name, the fill target and
        // fields without effect in this arm are left out, so they cannot hide a repeat.
        if (arm != "fill_matched") want.erase("fill_matched");
        plan.config_sha256 = sha256_text(canonical(json{{"arm", arm},
                                                        {"strategy", plan.strategy},
                                                        {"config", want},
                                                        {"tuned", chosen},
                                                        {"model", plan.model_sha256}})
                                             .dump());
        plan.exp_id = "sim-" + plan.config_sha256.substr(0, 16);
    } catch (const json::exception& ex) {
        return fail(std::string("prereg, selection or config has a missing or mistyped field: ") + ex.what());
    }
    return true;
}

// The .sig of a test day must be the one the selection was made for.
inline bool check_test_sig(const TestDayPlan& plan, const mmsim::SigMeta& m, std::string& err) {
    const std::string hex = sig_model_hex(m);
    if (m.version != 2)
        err = "sig: version is " + std::to_string(m.version) + ", need 2";
    else if (m.horizon_us != plan.horizon_us)
        err = "sig: horizon_us is " + std::to_string(m.horizon_us) + ", need " + std::to_string(plan.horizon_us);
    else if (plan.model_id != m.model_id)
        err = "sig: model_id is \"" + std::string(m.model_id) + "\", selection has \"" + plan.model_id + "\"";
    else if (plan.model_sha256 != hex)
        err = "sig: model_sha256 is " + hex + ", selection has " + plan.model_sha256;
    else
        return true;
    return false;
}

// ------------------------------------------------------------------------- test ledger
// Shared with mmml.ml.splits.TestLedger: the same file, line schema, repeat rule and lock
// file (SPEC §7.1). Fixture: cpp/tests/fixtures/test_ledger.jsonl.

inline constexpr std::array<const char*, 10> kLedgerKeys{"exp_id",        "stage",         "symbol", "day",
                                                         "git_commit",    "prereg_sha256", "run_id", "rerun_reason",
                                                         "timestamp_utc", "n_previous"};

inline bool is_blank(const std::string& s) {
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c) != 0; });
}

// Exclusive lock: creating the file is the lock, as in TestLedger._acquire.
class LedgerLock {
public:
    explicit LedgerLock(const std::string& ledger, int timeout_ms = 60'000) : path_(ledger + ".lock") {
        for (int waited = 0;; waited += 50) {
            FILE* f = nullptr;
#ifdef _WIN32
            if (fopen_s(&f, path_.c_str(), "wx") != 0) f = nullptr;
#else
            f = std::fopen(path_.c_str(), "wx");
#endif
            if (f) {
                std::fclose(f);
                held_ = true;
                return;
            }
            if (waited >= timeout_ms) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    ~LedgerLock() {
        if (held_) std::remove(path_.c_str());
    }
    LedgerLock(const LedgerLock&) = delete;
    LedgerLock& operator=(const LedgerLock&) = delete;
    [[nodiscard]] bool held() const { return held_; }

private:
    std::string path_;
    bool held_ = false;
};

// May `line` be added? It must carry the prereg hash of every earlier line. If its (exp_id,
// stage, symbol, day) was used before, or its selection file changed, it needs a
// rerun_reason. Lines with sim_index > 0 continue an experiment and are not uses.
// n_previous gets the number of earlier uses.
//
// Two more rules read the "result" lines, which mmsim adds when a test run has finished:
// - stage "validation": the day's test runs with passed checks must be there for both primary
//   strategies (as, as_ml) and for this line's own ablation and strategy. A day can therefore
//   not be tuned on before it is tested. For the same reason the selection of a day cannot
//   change any more, and no further selection can appear, once the day has validation lines.
//   TestLedger.check has the first rule too.
// - arm fill_matched: the target must be the fill count of the latest finished AS + ML run
//   of the day with the same ablation and selection file.
inline bool check_ledger(const std::string& path, const nlohmann::json& line, int& n_previous, std::string& err) {
    using nlohmann::json;
    n_previous = 0;
    const bool validation = line.at("stage") == "validation";
    const bool fill_matched = line.at("stage") == "simulate" && line.value("arm", "") == "fill_matched";
    std::set<std::pair<std::string, std::string>> untested;  // (ablation, strategy)
    if (validation)
        untested = {{"primary", "as"}, {"primary", "as_ml"}, {line.at("ablation").get<std::string>(), line.at("strategy").get<std::string>()}};
    json ml_fills;
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    std::ifstream in(path, std::ios::binary);
    if (exists && !in) {
        err = "cannot read the test ledger " + path;
        return false;
    }
    bool selection_changed = false, selection_seen = false, tuned_on = false;
    std::string text;
    for (int n = 1; std::getline(in, text); ++n) {
        if (is_blank(text)) continue;
        const std::string where = "test ledger line " + std::to_string(n);
        const json e = json::parse(text, nullptr, false);
        if (!e.is_object()) {
            err = where + ": not a JSON object";
            return false;
        }
        for (const char* k : kLedgerKeys)
            if (!e.contains(k)) {
                err = where + ": missing " + k;
                return false;
            }
        if (e["prereg_sha256"] != line.at("prereg_sha256")) {
            err = "prereg_sha256: run has " + line.at("prereg_sha256").dump() + ", " + where + " has " +
                  e["prereg_sha256"].dump();
            return false;
        }
        if (e["symbol"] == line.at("symbol") && e["day"] == line.at("day")) {
            tuned_on = tuned_on || e["stage"] == "validation";
            if (e["stage"] == "result" && e.value("arm", "") == "as" && e.value("checks_ok", false)) {
                untested.erase({e.value("ablation", ""), e.value("strategy", "")});
                if (fill_matched && e.value("strategy", "") == "as_ml" &&
                    e.value("ablation", json()) == line.at("ablation") &&
                    e.value("selection_sha256", json()) == line.at("selection_sha256"))
                    ml_fills = e.at("fills");
            }
        }
        if (e["stage"] != line.at("stage") || e["symbol"] != line.at("symbol") || e["day"] != line.at("day")) continue;
        if (e.contains("sim_index") && e["sim_index"] != 0) continue;
        if (e["exp_id"] == line.at("exp_id")) ++n_previous;
        if (e.contains("selection") && line.contains("selection") && e["selection"] == line["selection"]) {
            selection_seen = true;
            if (e.value("selection_sha256", json()) != line.value("selection_sha256", json())) selection_changed = true;
        }
    }
    const std::string what = line.at("symbol").get<std::string>() + " " + line.at("day").dump();
    const json& why = line.at("rerun_reason");
    const bool reason = why.is_string() && !is_blank(why.get<std::string>());
    if (selection_changed && tuned_on) {
        err = "selection_sha256: the selection file changed after " + what + " was used for tuning";
        return false;
    }
    // Also an ablation's first selection: it could have been made with the day's tuning results.
    if (tuned_on && !selection_seen && line.at("stage") == "simulate" && line.contains("selection")) {
        err = "selection: " + line["selection"].dump() + " was first used after " + what + " was used for tuning";
        return false;
    }
    if (n_previous > 0 && !reason) {
        err = what + " was already run " + std::to_string(n_previous) + "x with this configuration (" +
              line.at("exp_id").get<std::string>() + "); a repeat needs --rerun-reason";
        return false;
    }
    if (selection_changed && !reason) {
        err = "selection_sha256: the selection file changed since an earlier run of this day; that needs --rerun-reason";
        return false;
    }
    if (!untested.empty()) {
        err = "stage: " + what + " cannot be tuned on before it is tested; the ledger has no finished test run of";
        for (const auto& [ablation, strategy] : untested) err += " " + ablation + "/" + strategy;
        return false;
    }
    if (fill_matched) {
        const json target = line.at("config").at("fill_matched").at("target_fills");
        if (ml_fills.is_null())
            err = "/fill_matched/target_fills: the ledger has no finished AS+ML run of " + what + " to match";
        else if (target != ml_fills)
            err = "/fill_matched/target_fills: run has " + target.dump() + ", the AS+ML run of the day had " +
                  ml_fills.dump() + " fills";
        else
            return true;
        return false;
    }
    return true;
}

// AS + ML runs only with the model that the registered signal run trained for this fold: the
// ledger needs a "signal" line for the fold's test day with this model hash, the prereg hash
// and a variant of the same model configuration. A later fold's model was fitted or stopped on
// this day, so it has a line for another day only. Lines are never removed, so the answer
// holds without the lock. Same rule: TestLedger.require_signal.
inline bool check_signal_line(const std::string& path, const TestDayPlan& plan, const std::string& symbol,
                              std::string& err) {
    if (plan.strategy != "as_ml") return true;
    std::ifstream in(path, std::ios::binary);
    for (std::string text; std::getline(in, text);) {
        const nlohmann::json e = nlohmann::json::parse(text, nullptr, false);
        if (!e.is_object() || e.value("stage", "") != "signal" || e.value("symbol", "") != symbol) continue;
        const auto is = [&](const char* k, const nlohmann::json& v) { return e.contains(k) && e[k] == v; };
        if (is("day", plan.signal_day) && is("model_sha256", plan.model_sha256) &&
            is("prereg_sha256", plan.prereg_sha256) && e.contains("variant") && e["variant"].is_string() &&
            std::find(plan.signal_variants.begin(), plan.signal_variants.end(), e["variant"].get<std::string>()) !=
                plan.signal_variants.end())
            return true;
    }
    err = "sig: the ledger has no signal line of " + symbol + " " + std::to_string(plan.signal_day) + " for model " +
          plan.model_sha256 + " and the model configuration of this run";
    return false;
}

// Appends a line; the caller holds the lock.
inline bool append_locked(const std::string& path, const nlohmann::json& line, std::string& err) {
    std::ofstream o(path, std::ios::binary | std::ios::app);
    if (o) o << line.dump() + "\n" << std::flush;
    if (o) return true;
    err = "cannot append to the test ledger " + path;
    return false;
}

// Appends a "result" line. It reports on a use that is already in the ledger.
inline bool append_ledger(const std::string& path, const nlohmann::json& line, std::string& err) {
    const LedgerLock lock(path);
    if (lock.held()) return append_locked(path, line, err);
    err = "cannot take the ledger lock " + path + ".lock";
    return false;
}

// Checks (the first line of an experiment only) and appends, under the lock. Fills in
// n_previous. The directory must already exist.
inline bool record_ledger(const std::string& path, nlohmann::json& line, std::string& err) {
    std::error_code ec;
    if (!std::filesystem::is_directory(std::filesystem::path(path).parent_path(), ec)) {
        err = "the directory of the test ledger " + path + " does not exist";
        return false;
    }
    const LedgerLock lock(path);
    if (!lock.held()) {
        err = "cannot take the ledger lock " + path + ".lock (left by a crashed run? then delete it)";
        return false;
    }
    if (line.at("sim_index") == 0) {
        int n = 0;
        if (!check_ledger(path, line, n, err)) return false;
        line["n_previous"] = n;
    }
    return append_locked(path, line, err);
}

}  // namespace app
