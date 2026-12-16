// mmsim: run the Avellaneda-Stoikov baseline (SPEC §6) on one .evt day through the
// queue-aware execution simulator (SPEC §5), from a JSON config, and write a run
// directory (SPEC §9): config.json, meta.json (git hash, engine version, input hashes),
// pnl_1min.csv, fills.csv, summary.json.
//
// usage: mmsim <config.json> <file.evt> [--minutes N] [--out DIR] [--name NAME]
//              [--sig FILE] [--set /json/pointer=value]...
//              [--prereg FILE --selection FILE [--ablation NAME] [--rerun-reason TEXT]]
//              [--stage validation --prereg FILE [--ablation NAME] [--rerun-reason TEXT]]
//   --minutes N : only the first N minutes of the day's local time (warm-up included)
//   --sig FILE  : .sig of the same day and symbol (AS + ML); required when alpha or beta != 0
//   --prereg, --selection : the frozen pre-registration and the fold's frozen selection
//                 (SPEC §7.1). Required for any .evt whose header is not a dev day (d1-d4 of
//                 BTCUSDT, ETHUSDT) or the generated demo market (SYNTHETIC 20000101). The
//                 run must then equal them field by field, the git tree must be clean, and
//                 every run_day first appends a line to <repo>/results/test_ledger.jsonl.
//   --stage validation : tune on a test day that is the validation day of a later fold. The
//                 settings must be a point of the prereg's grids, and the ledger must show that
//                 the day's test runs of both primary arms have finished. Takes no --selection.
//   --ablation  : run the named ablation of the prereg instead of its primary_config
//   --rerun-reason : allow a logged repeat of a test day with the same configuration
//   --set       : override a config value, e.g. --set /as/gamma=0.01 (value parsed as JSON;
//                 null removes the config file's value)
//
// as.gamma, as.requote_ticks and as.extra_half_spread_ticks can be given in basis points
// instead, as as.gamma_bp, as.requote_bps and as.extra_half_spread_bps; run_day converts them
// with the mid at the end of the warm-up. Giving both forms of one setting is an error.
// fill_matched then searches in bp, up to fill_matched.max_extra_bps.
//
// as.fill_gate = {"min_net_bp": x [, "hysteresis_bp": h] [, "reduce_frac": f]} withdraws a side
// whose predicted net result per fill is below x (SPEC §6). It needs a version 3 --sig.
//
// Arms (SPEC §8): "as" (the baseline), "flat" (no trading control) and "fill_matched"
// (AS with both quotes widened by the extra half-spread, bisected until its maker
// fill count is within fill_matched.tolerance of fill_matched.target_fills).
//
// Arm "execution" is another program in the same shell (SPEC §5.1): parent orders that must be
// done by a deadline, set by the config section "execution" (defaults below; the sections "as"
// and "fill_matched" are unused). It writes parents.csv, one row per parent, in place of
// pnl_1min.csv and fills.csv, and runs on development days only.
//
// Exit codes: 0 ok, 1 I/O or input error, 2 usage or config error, 3 a run check failed,
// 4 fill_matched found no match (the run directory is written and flagged), 5 test day
// refused.
//
// The day loop itself (timeline, warm-up, liquidation) is run_day in mmsim/backtest.hpp.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <cstring>
#include <vector>

#include <nlohmann/json.hpp>

#include "app_util.hpp"
#include "day_guard.hpp"
#include "evt_stream.hpp"
#include "sha256.hpp"
#include "mmsim/backtest.hpp"
#include "mmsim/event_source.hpp"
#include "mmsim/fill_match.hpp"
#include "mmsim/parent_exec.hpp"
#include "mmsim/sig_file.hpp"
#include "mmsim/version.hpp"

using namespace mmsim;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

constexpr Ts kMin = kMinuteUs;

// Leaves the arm when the events could not be read again as they were scanned.
struct ReadFailed {};
// Leaves the fill_matched search when a ledger line cannot be written.
struct LedgerRefused {};

json default_config() {
    return json{
        {"name", "as"},
        {"arm", "as"},
        {"seed", 1},
        {"warmup_min", 30},
        {"decision_ms", 100},
        {"pnl_sample_s", 60},
        {"adverse_horizon_ms", 1000},
        {"exec",
         {{"entry_latency_us", 5000},
          {"cancel_latency_us", 5000},
          {"jitter_us", 0},
          {"model_latency_us", 1000},
          {"cancel_model", "uniform"},
          {"split_model", "time_weighted"},
          {"cancel_hold_us", 50000},
          {"maker_bps", 2.0},
          {"taker_bps", 5.0}}},
        {"as",
         {{"gamma", 0.001},
          {"tau_s", 10.0},
          {"sigma_half_life_s", 60.0},
          {"k_default", 1.0},
          {"calibrate_k", true},
          {"k_min", 0.01},
          {"k_max", 50.0},
          {"k_min_count", 20},
          {"k_fit_max_ticks", 20.0},
          {"requote_ticks", 1.0},
          {"max_quote_age_ms", 5000},
          {"order_notional", 1000.0},
          {"touch_cap_frac", 0.05},
          {"q_max_units", 5.0},
          {"alpha", 0.0},
          {"beta", 0.0},
          {"extra_half_spread_ticks", 0.0}}},
        {"fill_matched", {{"target_fills", 0}, {"tolerance", 0.01}, {"max_iter", 12}, {"max_extra_ticks", 4096.0}}}};
}

// The section "execution" exists only in runs of that arm, so other configs are unchanged.
json default_execution() {
    return json{{"policy", "rest"},       // rest | cross (at arrival)
                {"deadline_ms", 30000},
                {"interval_ms", 40000},
                {"notional", 1000.0},
                {"sides", "random"},      // random | alternating
                {"side_seed", 1},
                {"ack_latency_us", 5000},
                {"cross_book", "before"}, // before | after
                {"repeg_bps", 0.0},
                {"give_up_ms", 0},
                {"stop_bps", 0.0},
                {"signal", "none"},       // none | imbalance | forecast
                {"cross_at", 0.0},
                {"wait_at", 0.0}};
}

// Settings that exist in ticks and in basis points.
struct UnitPair {
    const char *ticks, *bps;
};
constexpr UnitPair kUnitPairs[] = {{"/as/gamma", "/as/gamma_bp"},
                                   {"/as/requote_ticks", "/as/requote_bps"},
                                   {"/as/extra_half_spread_ticks", "/as/extra_half_spread_bps"},
                                   {"/fill_matched/max_extra_ticks", "/fill_matched/max_extra_bps"}};
constexpr double kDefaultMaxExtraBps = 100.0;

// The defaults with the user's values on top. Exactly one form of each unit pair remains.
bool effective_config(const json& user, json& cfg, std::string& err) {
    const auto given = [&](const char* ptr) {
        const json::json_pointer p(ptr);
        return user.contains(p) && !user.at(p).is_null();
    };
    cfg = default_config();
    if (user.contains("arm") && user["arm"] == "execution") cfg["execution"] = default_execution();
    cfg.merge_patch(user);
    for (const UnitPair& u : kUnitPairs) {
        if (given(u.ticks) && given(u.bps)) {
            err = std::string(u.ticks) + " and " + u.bps + " are the same setting: give one of them";
            return false;
        }
        const json::json_pointer t(u.ticks);
        if (given(u.bps) && cfg.contains(t)) cfg.at(t.parent_pointer()).erase(t.back());
    }
    if (given("/as/extra_half_spread_bps")) {  // the search limit has the unit of the widening
        if (given("/fill_matched/max_extra_ticks")) {
            err = "/as/extra_half_spread_bps needs /fill_matched/max_extra_bps, not max_extra_ticks";
            return false;
        }
        if (!given("/fill_matched/max_extra_bps")) {
            cfg["fill_matched"].erase("max_extra_ticks");
            cfg["fill_matched"]["max_extra_bps"] = kDefaultMaxExtraBps;
        }
    } else if (given("/fill_matched/max_extra_bps")) {
        err = "/fill_matched/max_extra_bps needs /as/extra_half_spread_bps";
        return false;
    }
    return true;
}

struct RunCfg : DayConfig {
    std::string name, arm;
    std::uint64_t seed = 1;
    double extra = 0;  // in ticks, or in bp if bp.extra
    FillMatchConfig fm;
    ParentConfig parents;  // arm "execution"
};

bool parse_execution(const json& x, RunCfg& c, std::string& err) {
    const json known = default_execution();
    for (const auto& [k, v] : x.items())
        if (!known.contains(k)) {
            err = "execution: unknown key " + k;
            return false;
        }
    ParentConfig& p = c.parents;
    p.exec = c.exec;
    p.warmup_us = c.warmup_us;
    p.step_us = c.step_us;
    p.deadline_us = x.at("deadline_ms").get<Ts>() * 1000;
    p.interval_us = x.at("interval_ms").get<Ts>() * 1000;
    p.notional = x.at("notional").get<double>();
    p.side_seed = x.at("side_seed").get<std::uint64_t>();
    p.ack_us = x.at("ack_latency_us").get<Ts>();
    p.policy.repeg_bps = x.at("repeg_bps").get<double>();
    p.policy.give_up_us = x.at("give_up_ms").get<Ts>() * 1000;
    p.policy.stop_bps = x.at("stop_bps").get<double>();
    p.policy.cross_at = x.at("cross_at").get<double>();
    p.policy.wait_at = x.at("wait_at").get<double>();
    const auto pick = [&](const char* key, std::initializer_list<const char*> names) {
        const std::string v = x.at(key).get<std::string>();
        int i = 0;
        for (const char* n : names) {
            if (v == n) return i;
            ++i;
        }
        err = std::string("bad execution.") + key;
        return -1;
    };
    const int pol = pick("policy", {"rest", "cross"}), sides = pick("sides", {"random", "alternating"}),
              book = pick("cross_book", {"before", "after"}), sg = pick("signal", {"none", "imbalance", "forecast"});
    if (pol < 0 || sides < 0 || book < 0 || sg < 0) return false;
    p.policy.cross_at_once = pol == 1;
    p.alternate = sides == 1;
    p.cross_book = static_cast<CrossBook>(book);
    p.policy.signal = static_cast<ParentSignal>(sg);
    const Ts trip = c.exec.latency.entry_us + c.exec.latency.cancel_us + p.ack_us;
    if (c.exec.latency.jitter_us != 0) err = "execution needs exec.jitter_us = 0";
    else if (p.ack_us < 0 || p.notional <= 0 || p.policy.repeg_bps < 0 || p.policy.give_up_us < 0 || p.policy.stop_bps < 0 ||
             p.policy.cross_at < 0 || p.policy.wait_at < 0)
        err = "execution: values must not be negative, notional must be positive";
    else if (p.deadline_us < p.step_us + trip || p.interval_us % p.step_us != 0 ||
             p.interval_us < p.deadline_us + p.step_us + c.exec.cancel_hold_us)
        err = "execution: interval_ms must be a multiple of decision_ms and exceed the deadline by a decision step and the "
              "cancel hold; the deadline must leave time for one decision and a crossing";
    return err.empty();
}

bool parse_cfg(const json& j, RunCfg& c, std::string& err) {
    try {
        c.name = j.at("name").get<std::string>();
        c.arm = j.at("arm").get<std::string>();
        if (c.arm != "as" && c.arm != "flat" && c.arm != "fill_matched" && c.arm != "execution") {
            err = "arm must be as | flat | fill_matched | execution";
            return false;
        }
        c.seed = j.at("seed").get<std::uint64_t>();
        c.warmup_us = j.at("warmup_min").get<Ts>() * kMin;
        c.step_us = j.at("decision_ms").get<Ts>() * 1000;
        c.pnl_us = j.at("pnl_sample_s").get<Ts>() * 1'000'000;
        c.adverse_us = j.at("adverse_horizon_ms").get<Ts>() * 1000;
        if (c.step_us <= 0 || kMin % c.step_us != 0 || c.pnl_us <= 0 || c.pnl_us % c.step_us != 0) {
            err = "decision_ms must divide 60000 and pnl_sample_s";
            return false;
        }
        const json& e = j.at("exec");
        c.exec.seed = c.seed;
        c.exec.latency.seed = c.seed;
        c.exec.latency.entry_us = e.at("entry_latency_us").get<Ts>();
        c.exec.latency.cancel_us = e.at("cancel_latency_us").get<Ts>();
        c.exec.latency.jitter_us = e.at("jitter_us").get<Ts>();
        c.exec.latency.model_us = e.at("model_latency_us").get<Ts>();
        if (!parse_cancel_model(e.at("cancel_model").get<std::string>(), c.exec.cancel_model)) {
            err = "bad exec.cancel_model";
            return false;
        }
        const std::string sm = e.at("split_model").get<std::string>();
        if (sm == "time_weighted") c.exec.split_model = SplitModel::TimeWeighted;
        else if (sm == "pessimistic") c.exec.split_model = SplitModel::Pessimistic;
        else {
            err = "bad exec.split_model";
            return false;
        }
        c.exec.cancel_hold_us = e.at("cancel_hold_us").get<Ts>();
        c.exec.fees.maker_bps = e.at("maker_bps").get<double>();
        c.exec.fees.taker_bps = e.at("taker_bps").get<double>();
        const json& a = j.at("as");
        const auto in_bp = [&](const char* key) {
            std::optional<double> v;
            if (a.contains(key)) v = a.at(key).get<double>();
            return v;
        };
        c.bp.gamma = in_bp("gamma_bp");
        c.bp.requote = in_bp("requote_bps");
        const std::optional<double> extra_bps = in_bp("extra_half_spread_bps");
        c.bp.extra = extra_bps.has_value();
        if (c.bp.gamma.value_or(0) < 0 || c.bp.requote.value_or(0) < 0 || extra_bps.value_or(0) < 0) {
            err = "as: gamma_bp, requote_bps and extra_half_spread_bps must be >= 0";
            return false;
        }
        if (!c.bp.gamma) c.as.gamma = a.at("gamma").get<double>();
        c.as.tau_s = a.at("tau_s").get<double>();
        c.as.sigma_half_life_s = a.at("sigma_half_life_s").get<double>();
        c.as.k_default = a.at("k_default").get<double>();
        c.as.calibrate_k = a.at("calibrate_k").get<bool>();
        c.as.k_min = a.at("k_min").get<double>();
        c.as.k_max = a.at("k_max").get<double>();
        c.as.k_min_count = a.at("k_min_count").get<std::uint64_t>();
        c.as.k_fit_max_ticks = a.at("k_fit_max_ticks").get<double>();
        if (!c.bp.requote) c.as.requote_ticks = a.at("requote_ticks").get<double>();
        c.as.max_quote_age_us = a.at("max_quote_age_ms").get<Ts>() * 1000;
        c.as.order_notional = a.at("order_notional").get<double>();
        c.as.touch_cap_frac = a.at("touch_cap_frac").get<double>();
        c.as.q_max_units = a.at("q_max_units").get<double>();
        c.as.alpha = a.at("alpha").get<double>();
        c.as.beta = a.at("beta").get<double>();
        if (a.contains("fill_gate")) {
            FillGateConfig& g = c.as.gate;
            const json& fg = a.at("fill_gate");
            g.on = true;
            g.min_net_bp = fg.at("min_net_bp").get<double>();
            g.hysteresis_bp = fg.value("hysteresis_bp", g.hysteresis_bp);
            g.reduce_frac = fg.value("reduce_frac", g.reduce_frac);
            for (const auto& [k, v] : fg.items())
                if (k != "min_net_bp" && k != "hysteresis_bp" && k != "reduce_frac") {
                    err = "as.fill_gate: unknown field " + k;
                    return false;
                }
            if (!(g.hysteresis_bp >= 0) || !(g.reduce_frac >= 0)) {
                err = "as.fill_gate: hysteresis_bp and reduce_frac must be >= 0";
                return false;
            }
            if (c.arm == "fill_matched") {
                err = "fill_matched is plain AS: it takes no as.fill_gate";
                return false;
            }
        }
        c.extra = extra_bps ? *extra_bps : a.at("extra_half_spread_ticks").get<double>();
        if (c.as.gamma < 0 || c.as.tau_s < 0 || c.as.k_default <= 0 || c.as.sigma_half_life_s <= 0) {
            err = "as: gamma, tau_s >= 0 and k_default, sigma_half_life_s > 0 required";
            return false;
        }
        const json& f = j.at("fill_matched");
        c.fm.target = f.at("target_fills").get<std::uint64_t>();
        c.fm.tolerance = f.at("tolerance").get<double>();
        c.fm.max_iter = f.at("max_iter").get<int>();
        c.fm.max_extra = f.at(c.bp.extra ? "max_extra_bps" : "max_extra_ticks").get<double>();
        c.fm.start_extra = c.extra;
        if (!(c.fm.tolerance >= 0 && c.fm.tolerance < 1)) {
            err = "fill_matched.tolerance must be in [0, 1)";
            return false;
        }
        if (c.arm == "fill_matched" && c.fm.target == 0) {
            err = "fill_matched needs fill_matched.target_fills > 0";
            return false;
        }
        if (c.arm == "fill_matched" && (c.as.alpha != 0 || c.as.beta != 0)) {
            err = "fill_matched is plain AS: as.alpha and as.beta must be 0";
            return false;
        }
        if (c.arm == "execution") return parse_execution(j.at("execution"), c, err);
    } catch (const std::exception& ex) {
        err = ex.what();
        return false;
    }
    return true;
}

// Full-file SHA-256, cached in "<file>.sha256" next to it ("hex size mtime").
std::string cached_sha256(const std::string& path, bool& from_cache) {
    from_cache = false;
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    const auto mt = fs::last_write_time(path, ec).time_since_epoch().count();
    const std::string side = path + ".sha256";
    {
        std::ifstream in(side);
        std::string hex;
        unsigned long long s = 0;
        long long m = 0;
        if (in >> hex >> s >> m && s == size && m == static_cast<long long>(mt) && hex.size() == 64) {
            from_cache = true;
            return hex;
        }
    }
    const std::string hex = app::sha256_file(path);
    if (!hex.empty()) {
        std::ofstream o(side);
        o << hex << ' ' << static_cast<unsigned long long>(size) << ' ' << static_cast<long long>(mt) << '\n';
    }
    return hex;
}

std::string utc_stamp(const char* fmt) {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &now);
#else
    gmtime_r(&now, &tm);
#endif
    char b[64];
    std::strftime(b, sizeof b, fmt, &tm);
    return b;
}

// extra is in the unit of the config. Values that were never set come out as null.
json summary_json(const RunCfg& rc, const EvtHeader& hdr, const DayResult& R, std::uint64_t n_events, double extra,
                  double wall_s) {
    const auto& s = R.pf.series();
    std::vector<double> d;
    for (std::size_t i = 1; i < s.size(); ++i) d.push_back(s[i].equity - s[i - 1].equity);
    double mean = 0, var = 0;
    for (double x : d) mean += x;
    if (!d.empty()) mean /= static_cast<double>(d.size());
    for (double x : d) var += (x - mean) * (x - mean);
    if (d.size() > 1) var /= static_cast<double>(d.size() - 1);
    const double sd = std::sqrt(var);
    const double pnl = R.eq_final - R.eq_start;
    const ExecStats& st = R.st;
    const double fq = st.fill_qty > 0 ? static_cast<double>(st.fill_qty) : 1.0;
    const double unit = hdr.tick_size * hdr.lot_size;
    return json{
        {"symbol", std::string(hdr.symbol, strnlen(hdr.symbol, sizeof hdr.symbol))},
        {"date", hdr.date},
        {"arm", rc.arm},
        {"events", n_events},
        {"wall_s", wall_s},
        {"started", R.started},
        {"start_ts_us", R.start_ts},
        {"end_ts_us", R.end_ts},
        {"minutes_scored", R.started ? static_cast<double>(R.end_ts - R.start_ts) / 6e7 : 0.0},
        {"calibration",
         {{"k_fit", R.kfit.k},
          {"k_fit_ok", R.kfit.ok},
          {"k_fit_points", R.kfit.points},
          {"k_fit_prints", R.kfit.n_prints},
          {"A_per_s", R.kfit.a_per_s},
          {"k_used", R.k_used},
          {"sigma_ticks_per_sqrt_s_at_start", std::sqrt(R.var_at_start)},
          {"sigma_ticks_per_sqrt_s_mean_var", R.var_n ? std::sqrt(R.var_sum / static_cast<double>(R.var_n)) : 0.0},
          {"extra_half_spread_ticks", R.extra_ticks}}},
        {"quote_settings",
         {{"mid_start_ticks", R.started ? json(R.mid_start) : json()},
          {"gamma_bp", rc.bp.gamma ? json(*rc.bp.gamma) : json()},
          {"requote_bps", rc.bp.requote ? json(*rc.bp.requote) : json()},
          {"extra_half_spread_bps", rc.bp.extra ? json(extra) : json()},
          {"gamma", R.gamma_ticks},
          {"requote_ticks", R.requote_ticks},
          {"extra_half_spread_ticks", R.extra_ticks}}},
        {"sizing",
         {{"order_size_lots", R.size},
          {"order_notional_at_start", static_cast<double>(R.size) * unit * R.mid_start},
          {"median_touch_lots", R.median_touch},
          {"size_to_median_touch", R.median_touch > 0 ? static_cast<double>(R.size) / R.median_touch : 0.0},
          {"q_max_lots", R.q_max}}},
        {"fills", R.maker_fills},
        {"fill_qty_lots", R.maker_qty},
        {"bought_lots", R.pf.bought()},
        {"sold_lots", R.pf.sold()},
        {"max_abs_q_lots", R.pf.max_abs_position()},
        {"position_before_eod_lots", R.pos_pre_eod},
        {"pnl",
         {{"net", pnl},
          {"before_eod", R.eq_pre_eod - R.eq_start},
          {"spread_capture", R.spread_capture},
          {"inventory", R.inventory_pnl},
          {"decomposition_error", R.decomp_error},
          {"maker_fees", R.maker_fees},
          {"eod_exit_cost", R.liq_cost + R.liq_fees},
          {"eod_walk_cost", R.liq_cost},
          {"eod_taker_fee", R.liq_fees},
          {"adverse_selection_1s", R.adverse},
          {"fees_total", R.pf.fees()},
          {"traded_notional", static_cast<double>(R.pf.traded_notional_ticks_lots()) * unit}}},
        {"minute_series",
         {{"n_returns", d.size()},
          {"mean", mean},
          {"std", sd},
          {"sharpe_annualised_day", sd > 0 ? mean / sd * std::sqrt(525600.0) : 0.0}}},
        {"orders",
         {{"decisions", R.decisions},
          {"decisions_with_signal", R.signal_decisions},
          {"placed", R.quotes_placed},
          {"guard_blocks_qmax", R.guard_blocks},
          {"submits", st.submits},
          {"accepted", st.accepted},
          {"rej_post_only", st.rej_post_only},
          {"rej_inventory", st.rej_inventory},
          {"rej_gap", st.rej_gap},
          {"rej_table_full", st.rej_full},
          {"cancels_done", st.cancels_done},
          {"cancels_before_arrival", st.cancels_before_arrival}}},
        {"fill_sources_pct",
         {{"trade", 100.0 * static_cast<double>(st.fill_qty_trade) / fq},
          {"cross_no_print", 100.0 * static_cast<double>(st.fill_qty_cross) / fq},
          {"reflected", 100.0 * static_cast<double>(st.fill_qty_reflected) / fq},
          {"split_dependent", 100.0 * static_cast<double>(st.fill_qty_split) / fq}}},
        {"gaps", {{"count", st.gaps}, {"gap_s", static_cast<double>(st.gap_us) / 1e6}, {"scoring_minutes_touched", st.gap_minutes}}},
        {"checks",
         {{"ledger_ok", R.ledger_ok},
          {"engine_ok", R.engine_ok},
          {"qmax_ok", R.qmax_ok},
          {"decomposition_ok", R.decomp_ok},
          {"final_position_lots", R.pf.position()},
          {"liq_shortfall_lots", st.liq_shortfall_qty}}}};
}

json parents_json(const EvtHeader& hdr, const ParentResult& R, const std::vector<ParentRow>& rows, std::uint64_t n_events,
                  double wall_s) {
    std::vector<double> cost;
    double fees = 0, notional = 0;
    Qty maker = 0, taker = 0, shortfall = 0;
    std::uint64_t in_time = 0, started = 0;
    json reasons = json::object();
    for (const ParentRow& r : rows) {
        if (r.qty == 0) continue;
        ++started;
        in_time += r.in_time;
        fees += r.fees;
        notional += static_cast<double>(r.cash) * hdr.tick_size * hdr.lot_size;
        maker += r.maker_qty;
        taker += r.taker_qty;
        shortfall += r.shortfall_qty;
        if (r.complete) cost.push_back(r.cost_bps);
        const char* why = to_string(r.reason);
        reasons[why] = reasons.value(why, 0) + 1;
    }
    double mean = 0;
    for (double c : cost) mean += c / static_cast<double>(cost.size());
    std::sort(cost.begin(), cost.end());
    const ExecStats& st = R.st;
    return json{{"symbol", std::string(hdr.symbol, strnlen(hdr.symbol, sizeof hdr.symbol))},
                {"date", hdr.date},
                {"arm", "execution"},
                {"events", n_events},
                {"wall_s", wall_s},
                {"parents",
                 {{"started", started},
                  {"not_started", R.not_started},
                  {"incomplete", R.incomplete},
                  {"in_time", in_time},
                  {"mean_cost_bps", mean},
                  {"p95_cost_bps", cost.empty() ? 0.0 : cost[(cost.size() - 1) * 95 / 100]},
                  {"cross_reasons", reasons},
                  {"maker_lots", maker},
                  {"taker_lots", taker},
                  {"shortfall_lots", shortfall},
                  {"fees", fees},
                  {"traded_notional", notional},
                  {"mean_touch_lots", R.mean_touch}}},
                {"decisions", R.decisions},
                {"decisions_with_signal", R.signal_decisions},
                {"orders",
                 {{"submits", st.submits},
                  {"rej_post_only", st.rej_post_only},
                  {"rej_gap", st.rej_gap},
                  {"cancel_requests", st.cancel_requests},
                  {"dropped_prints", st.dropped_prints}}},
                {"checks",
                 {{"ledger_ok", R.ledger_ok}, {"engine_ok", R.engine_ok}, {"signal_ok", R.signal_ok}, {"cash_error", R.cash_error}}}};
}

void write_parents(const fs::path& file, const std::vector<ParentRow>& rows) {
    std::ofstream o(file);
    o << "parent,side,arrival_ts_us,arrival_mid_ticks,qty_lots,avg_px_ticks,maker_lots,taker_lots,fees,time_to_complete_us,"
         "cost_bps,complete,in_time,orders,cancels,rejects,cross_reason,cross_decided_ts_us,cross_signal_ts_us,gap\n";
    char b[384];
    for (const ParentRow& r : rows) {
        std::snprintf(b, sizeof b, "%u,%s,%lld,%.1f,%lld,%.6f,%lld,%lld,%.8f,%lld,%.8f,%d,%d,%u,%u,%u,%s,%lld,%lld,%d\n", r.idx,
                      r.side == Side::Bid ? "buy" : "sell", (long long)r.arrival_ts, r.mid, (long long)r.qty, r.avg_px(),
                      (long long)r.maker_qty, (long long)r.taker_qty, r.fees,
                      (long long)(r.complete ? r.done_ts - r.arrival_ts : -1), r.cost_bps, r.complete, r.in_time, r.orders,
                      r.cancels, r.rejects, to_string(r.reason), (long long)r.cross_decided_ts, (long long)r.cross_signal_ts, r.gap);
        o << b;
    }
}

// The whole program. `root` is the repository whose git state and test ledger are used.
int run_mmsim(int argc, const char* const* argv, const fs::path& root) {
    if (argc < 3) {
        std::fprintf(stderr,
                     "usage: mmsim <config.json> <file.evt> [--minutes N] [--out DIR] [--name NAME] [--sig FILE] [--set /ptr=json]...\n"
                     "       [--prereg FILE --selection FILE [--ablation NAME] [--rerun-reason TEXT]]\n"
                     "       [--stage validation --prereg FILE [--ablation NAME] [--rerun-reason TEXT]]\n");
        return 2;
    }
    const std::string cfg_path = argv[1], evt_path = argv[2];
    long long minutes = 0;
    std::string out_root = "results/runs", name_override, sig_path, rerun_reason;
    app::TestDayRequest rq;
    std::vector<std::pair<std::string, std::string>> sets;
    for (int i = 3; i < argc; ++i) {
        const std::string a = argv[i];
        if (i + 1 >= argc) {
            std::fprintf(stderr, "missing value for %s\n", a.c_str());
            return 2;
        }
        const std::string v = argv[++i];
        if (a == "--minutes") minutes = app::parse_ll(v.c_str(), "minutes");
        else if (a == "--out") out_root = v;
        else if (a == "--name") name_override = v;
        else if (a == "--sig") sig_path = v;
        else if (a == "--prereg") rq.prereg_path = v;
        else if (a == "--selection") rq.selection_path = v;
        else if (a == "--stage") {
            if (v != "validation") {
                std::fprintf(stderr, "--stage takes only: validation\n");
                return 2;
            }
            rq.validation = true;
        } else if (a == "--ablation") rq.ablation = v;
        else if (a == "--rerun-reason") rerun_reason = v;
        else if (a == "--set") {
            const auto eq = v.find('=');
            if (eq == std::string::npos || v.empty() || v[0] != '/') {
                std::fprintf(stderr, "--set expects /json/pointer=value\n");
                return 2;
            }
            sets.emplace_back(v.substr(0, eq), v.substr(eq + 1));
        } else {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }

    json cfg, user;
    std::string err;
    {
        std::ifstream in(cfg_path);
        if (!in) {
            std::fprintf(stderr, "cannot open config %s\n", cfg_path.c_str());
            return 1;
        }
        user = json::parse(in, nullptr, false, true);
        if (!user.is_object()) {
            std::fprintf(stderr, "config is not a valid JSON object\n");
            return 1;
        }
    }
    for (const auto& [ptr, val] : sets) {
        json jv = json::parse(val, nullptr, false);
        if (jv.is_discarded()) jv = val;  // bare string
        try {
            user[json::json_pointer(ptr)] = jv;
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "--set %s: %s\n", ptr.c_str(), ex.what());
            return 2;
        }
    }
    if (!name_override.empty()) user["name"] = name_override;
    RunCfg rc;
    if (!effective_config(user, cfg, err) || !parse_cfg(cfg, rc, err)) {
        std::fprintf(stderr, "config error: %s\n", err.c_str());
        return 2;
    }

    // The day is read in chunks, once for the scan and once for every simulation.
    app::EvtFileSource src;
    if (!src.open(evt_path)) {
        std::fprintf(stderr, "open failed: %s\n", src.error().c_str());
        return 1;
    }
    src.limit(minutes > 0 ? minutes * kMin : 0);
    const EvtHeader hdr = src.header();
    const std::string sym(hdr.symbol, strnlen(hdr.symbol, sizeof hdr.symbol));
    const bool test_day = app::is_guarded_day(sym, hdr.date);
    const app::GitState git = app::git_state(root);
    const std::string ledger_path = (root / app::kLedgerRel).string();
    const auto refuse = [&](const std::string& why) {
        std::fprintf(stderr, "refused: %s %u (SPEC 7.1): %s\n", sym.c_str(), hdr.date, why.c_str());
        return 5;
    };
    const bool is_exec = rc.arm == "execution";
    if (is_exec && test_day) return refuse("arm: execution runs on development days only");
    SigStream sig_stream;
    SigStream* sig = nullptr;
    if (!sig_path.empty()) {
        if (!load_sig_file(sig_path, rc.exec.latency.model_us, hdr.date, sym, sig_stream, err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        sig = &sig_stream;
    }
    app::TestDayPlan plan;
    json ledger_line;
    if (rq.validation && !test_day)
        return refuse("stage: --stage validation is for test days; this day is tuned on without it");
    if (test_day) {
        rq.symbol = sym;
        rq.date = hdr.date;
        rq.config = cfg;
        rq.minutes = minutes;
        if (sig) rq.sig = &sig_stream.meta();
        if (!app::check_test_day(rq, plan, err)) return refuse("not a dev day: " + err);
        if (sig && !app::check_test_sig(plan, sig_stream.meta(), err)) return refuse(err);
        if (root.empty() || !fs::is_directory(root / ".git"))
            return refuse("repository: mmsim.exe must lie inside the main checkout, not a linked worktree");
        if (!git.known) return refuse("git: cannot read the commit or the status");
        if (git.dirty) return refuse("git: the working tree is not clean");
        ledger_line = json{{"exp_id", plan.exp_id},
                           {"stage", rq.validation ? "validation" : "simulate"},
                           {"symbol", sym},
                           {"day", hdr.date},
                           {"git_commit", git.commit},
                           {"prereg_sha256", plan.prereg_sha256},
                           {"run_id", nullptr},
                           {"rerun_reason", rerun_reason.empty() ? json() : json(rerun_reason)},
                           {"timestamp_utc", nullptr},
                           {"n_previous", 0},
                           {"sim_index", 0},
                           {"purpose", nullptr},
                           {"extra_half_spread_ticks", nullptr},
                           {"extra_half_spread_bps", nullptr},
                           {"arm", rc.arm},
                           {"strategy", plan.strategy},
                           {"ablation", rq.ablation},
                           {"selection", plan.selection},
                           {"selection_sha256", plan.selection_sha256.empty() ? json() : json(plan.selection_sha256)},
                           {"model_sha256", plan.model_sha256.empty() ? json() : json(plan.model_sha256)},
                           {"sig_sha256", sig_path.empty() ? json() : json(app::sha256_file(sig_path))},
                           {"config_sha256", plan.config_sha256},
                           {"config", cfg}};
        // Fail before any work; the check that counts is repeated under the ledger lock.
        int n_previous = 0;
        if (!app::check_ledger(ledger_path, ledger_line, n_previous, err)) return refuse(err);
        if (!app::check_signal_line(ledger_path, plan, sym, err)) return refuse(err);
    }
    DayScan scan;
    switch (app::scan_day(src, scan, err)) {
        case app::ScanResult::Ok: break;
        case app::ScanResult::ReadError: std::fprintf(stderr, "read error: %s\n", err.c_str()); return 1;
        // The header decides whether a day is guarded, so the events must agree with it.
        case app::ScanResult::WrongDate: return refuse(err);
    }
    if (scan.n_events == 0) {
        std::fprintf(stderr, "no events\n");
        return 1;
    }

    if (!sig && (rc.as.alpha != 0 || rc.as.beta != 0)) {
        std::fprintf(stderr, "as.alpha / as.beta are non-zero but no --sig was given\n");
        return 2;
    }

    if (rc.as.gate.on && !(sig && sig->has_fill_net())) {
        std::fprintf(stderr, "as.fill_gate needs a version 3 --sig\n");
        return 2;
    }
    if (sig && sig->has_fill_net() && (rc.as.alpha != 0 || rc.as.beta != 0)) {
        std::fprintf(stderr, "a version 3 --sig holds no mid forecast: as.alpha and as.beta must be 0\n");
        return 2;
    }
    if (is_exec && rc.parents.policy.signal == ParentSignal::Forecast && (!sig || sig->has_fill_net())) {
        std::fprintf(stderr, "execution.signal = forecast needs a --sig with a mid forecast\n");
        return 2;
    }

    // Run directory (created first, so that ledger lines can name it).
    const std::string run_id = utc_stamp("%Y%m%dT%H%M%SZ") + "_" + rc.name + "_" + sym + "_" + std::to_string(hdr.date);
    fs::path dir = fs::path(out_root) / run_id;
    std::error_code ec;
    fs::create_directories(out_root, ec);
    // create_directory says whether it made the directory, so parallel runs never share one.
    for (int k = 2; !ec && !fs::create_directory(dir, ec); ++k)
        dir = fs::path(out_root) / (run_id + "_" + std::to_string(k));
    if (ec) {
        std::fprintf(stderr, "cannot create %s\n", dir.string().c_str());
        return 1;
    }

    // Run the arm. Every simulation goes through simulate(), which writes the ledger line
    // of a test day before the run, so an aborted run is counted too.
    std::vector<FillRow> fills;
    DayResult R;
    const char* const extra_key = rc.bp.extra ? "extra_half_spread_bps" : "extra_half_spread_ticks";
    double extra = rc.extra, wall_s = 0;
    int n_sims = 0;
    auto simulate = [&](double x, const char* purpose) {
        if (test_day) {
            ledger_line["run_id"] = dir.filename().string();
            ledger_line["timestamp_utc"] = utc_stamp("%Y-%m-%dT%H:%M:%SZ");
            ledger_line["purpose"] = purpose;
            ledger_line["sim_index"] = n_sims;
            ledger_line[extra_key] = x;
            if (!app::record_ledger(ledger_path, ledger_line, err)) throw LedgerRefused{};
        }
        ++n_sims;
        const auto w0 = std::chrono::steady_clock::now();
        R = run_day(rc, hdr, src, scan, x, rc.arm == "flat", sig, fills);
        wall_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - w0).count();
        if (R.events != scan.n_events) throw ReadFailed{};
        extra = x;
        return R.maker_fills;
    };
    FillMatchResult fm;
    const bool is_fm = rc.arm == "fill_matched";
    std::vector<ParentRow> parents;
    ParentResult PR;
    try {
        if (is_exec) {
            ++n_sims;
            const auto w0 = std::chrono::steady_clock::now();
            PR = run_parents(rc.parents, hdr, src, scan, sig, parents);
            wall_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - w0).count();
            R.events = PR.events;  // for the message below
            if (PR.events != scan.n_events) throw ReadFailed{};
        } else if (is_fm) {
            fm = match_fills(rc.fm, [&](double x) { return simulate(x, "fill_matched_search"); });
            if (extra != fm.extra) simulate(fm.extra, "fill_matched_final");  // report the closest one
        } else {
            simulate(extra, "run");
        }
    } catch (const LedgerRefused&) {
        fs::remove(dir, ec);  // still empty
        return refuse(err);
    } catch (const ReadFailed&) {
        fs::remove(dir, ec);
        std::fprintf(stderr, "read error: %llu of %llu events replayed: %s\n", (unsigned long long)R.events,
                     (unsigned long long)scan.n_events, src.error().c_str());
        return 1;
    }

    std::ofstream(dir / "config.json") << cfg.dump(2) << '\n';

    bool from_cache = false;
    const std::string evt_hash = cached_sha256(evt_path, from_cache);
    json meta{{"run_id", dir.filename().string()},
              {"created_utc", utc_stamp("%Y-%m-%dT%H:%M:%SZ")},
              {"engine_version", std::string(version())},
              {"git_commit", git.commit},
              {"git_dirty", git.dirty},
              {"config_path", cfg_path},
              {"minutes_limit", minutes},
              {"test_day", test_day},
              {"stage", !test_day ? "open" : rq.validation ? "validation" : "test"},
              {"simulations", n_sims},
              {"inputs",
               {{"evt", {{"path", fs::absolute(evt_path).string()}, {"bytes", fs::file_size(evt_path, ec)}, {"sha256", evt_hash}}}}}};
    if (test_day) {
        meta["prereg"] = {{"path", fs::absolute(rq.prereg_path).string()}, {"sha256", plan.prereg_sha256}};
        if (!rq.validation)
            meta["selection"] = {{"path", fs::absolute(rq.selection_path).string()}, {"sha256", plan.selection_sha256}};
        meta["ablation"] = rq.ablation;
        meta["exp_id"] = plan.exp_id;
        meta["rerun_reason"] = ledger_line["rerun_reason"];
        meta["test_ledger"] = ledger_path;
    }
    if (sig)
        meta["inputs"]["sig"] = {{"path", fs::absolute(sig_path).string()},
                                 {"sha256", app::sha256_file(sig_path)},
                                 {"model_id", std::string(sig_stream.meta().model_id)},
                                 {"model_latency_us", sig_stream.latency_us()}};
    {
        // Converter sidecar: its own hash and the raw-input fingerprints it records.
        fs::path sc = fs::path(evt_path);
        sc.replace_extension(".stats.json");
        std::ifstream in(sc);
        if (in) {
            const json sj = json::parse(in, nullptr, false);
            json side{{"path", fs::absolute(sc).string()}, {"sha256", app::sha256_file(sc.string())}};
            if (!sj.is_discarded() && sj.contains("inputs")) side["raw_inputs"] = sj["inputs"];
            for (const char* key : {"git_commit", "converter_git", "converter_version"})
                if (!sj.is_discarded() && sj.contains(key)) side[key] = sj[key];
            meta["inputs"]["stats_sidecar"] = side;
        }
    }
    std::ofstream(dir / "meta.json") << meta.dump(2) << '\n';

    if (is_exec) {
        write_parents(dir / "parents.csv", parents);
        json s = parents_json(hdr, PR, parents, scan.n_events, wall_s);
        s["run_id"] = dir.filename().string();
        s["stage"] = meta["stage"];
        std::ofstream(dir / "summary.json") << s.dump(2) << '\n';
        const json& q = s["parents"];
        const bool ok = PR.ledger_ok && PR.engine_ok && PR.signal_ok;
        std::printf("mmsim %s  parents=%llu  in time=%llu  incomplete=%llu  cost=%.4f bp  p95=%.4f  wall=%.1fs  checks %s  out=%s\n",
                    s["run_id"].get<std::string>().c_str(), (unsigned long long)q["started"].get<std::uint64_t>(),
                    (unsigned long long)q["in_time"].get<std::uint64_t>(), (unsigned long long)PR.incomplete,
                    q["mean_cost_bps"].get<double>(), q["p95_cost_bps"].get<double>(), wall_s, ok ? "OK" : "FAIL",
                    dir.string().c_str());
        return ok ? 0 : 3;
    }

    {
        std::ofstream o(dir / "pnl_1min.csv");
        o << "ts_us,equity_mid,equity_liq,position_lots,fees\n";
        char b[192];
        for (const PnlSample& s : R.pf.series()) {
            std::snprintf(b, sizeof b, "%lld,%.6f,%.6f,%lld,%.6f\n", static_cast<long long>(s.ts), s.equity,
                          s.equity_liq, static_cast<long long>(s.position), s.fees);
            o << b;
        }
    }
    {
        std::ofstream o(dir / "fills.csv");
        o << "local_ts_us,exch_ts_us,order_id,side,px_ticks,qty_lots,fee,source,mid_ticks,mid_after_ticks,position_after_lots\n";
        char b[256];
        for (const FillRow& f : fills) {
            std::snprintf(b, sizeof b, "%lld,%lld,%llu,%s,%d,%lld,%.8f,%s,%.1f,%.1f,%lld\n",
                          static_cast<long long>(f.local_ts), static_cast<long long>(f.exch_ts),
                          static_cast<unsigned long long>(f.id), f.side == Side::Bid ? "buy" : "sell", f.px,
                          static_cast<long long>(f.qty), f.fee, to_string(f.src), f.mid, f.mid_after,
                          static_cast<long long>(f.pos_after));
            o << b;
        }
    }
    json summ = summary_json(rc, hdr, R, scan.n_events, extra, wall_s);
    if (rc.as.gate.on)
        summ["fill_gate"] = {{"decisions_with_prediction", R.gate.predicted},
                             {"withheld_bid", R.gate.withheld[0]},
                             {"withheld_ask", R.gate.withheld[1]},
                             {"kept_to_reduce", R.gate.overrides},
                             {"flips", R.gate.flips}};
    summ["run_id"] = dir.filename().string();
    summ["stage"] = meta["stage"];
    if (is_fm) {
        json search = json::array();
        for (const FillMatchEval& e : fm.evals)
            search.push_back({{extra_key, e.extra}, {"fills", e.fills}});
        summ["fill_matched"] = {{"matched", fm.matched()},
                                {"status", to_string(fm.status)},
                                {"target_fills", rc.fm.target},
                                {"achieved_fills", fm.fills},
                                {"allowed_diff", fm.allowed_diff},
                                {"tolerance", rc.fm.tolerance},
                                {"monotone", fm.monotone},
                                {"search", search}};
    }
    std::ofstream(dir / "summary.json") << summ.dump(2) << '\n';

    const json& p = summ["pnl"];
    std::printf("mmsim %s  %s %u  arm=%s  events=%llu  wall=%.1fs\n", summ["run_id"].get<std::string>().c_str(), sym.c_str(),
                hdr.date, rc.arm.c_str(), (unsigned long long)scan.n_events, wall_s);
    std::printf("k=%.3f/tick (fit %s, %d pts, %llu prints)  sigma=%.2f ticks/sqrt(s)  size=%lld lots (%.4f of median touch %.0f)  q_max=%lld\n",
                R.k_used, R.kfit.ok ? "ok" : "fallback", R.kfit.points, (unsigned long long)R.kfit.n_prints,
                std::sqrt(R.var_at_start), (long long)R.size, R.median_touch > 0 ? R.size / R.median_touch : 0.0,
                R.median_touch, (long long)R.q_max);
    std::printf("fills=%llu (%lld lots)  max|q|=%lld  pnl net=%.4f  spread=%.4f  inventory=%.4f  maker_fees=%.4f  eod_exit=%.4f  adverse1s=%.4f USDT\n",
                (unsigned long long)R.maker_fills, (long long)R.maker_qty, (long long)R.pf.max_abs_position(),
                p["net"].get<double>(), p["spread_capture"].get<double>(), p["inventory"].get<double>(),
                p["maker_fees"].get<double>(), p["eod_exit_cost"].get<double>(), p["adverse_selection_1s"].get<double>());
    std::printf("checks: ledger %s  engine %s  qmax %s  decomposition %s  rej_post_only=%llu  out=%s\n", R.ledger_ok ? "OK" : "DRIFT",
                R.engine_ok ? "OK" : "FAIL", R.qmax_ok ? "OK" : "FAIL", R.decomp_ok ? "OK" : "FAIL", (unsigned long long)R.st.rej_post_only,
                dir.string().c_str());
    if (is_fm)
        std::printf("fill_matched: %s  target=%llu  achieved=%llu  allowed_diff=%llu  extra=%.4f %s  simulations=%d\n",
                    to_string(fm.status), (unsigned long long)rc.fm.target, (unsigned long long)fm.fills,
                    (unsigned long long)fm.allowed_diff, fm.extra, rc.bp.extra ? "bp" : "ticks", n_sims);
    const bool checks_ok = R.ledger_ok && R.engine_ok && R.qmax_ok && R.decomp_ok && R.pf.position() == 0;
    if (test_day && !rq.validation) {
        // The test run is finished: the validation stage and fill_matched look for this line.
        json result;
        for (const char* k : app::kLedgerKeys) result[k] = ledger_line[k];
        for (const char* k : {"arm", "strategy", "ablation", "selection", "selection_sha256", "model_sha256"})
            result[k] = ledger_line[k];
        result["stage"] = "result";
        result["timestamp_utc"] = utc_stamp("%Y-%m-%dT%H:%M:%SZ");
        result["fills"] = R.maker_fills;
        result["checks_ok"] = checks_ok;
        if (!app::append_ledger(ledger_path, result, err)) {
            std::fprintf(stderr, "the run finished, but its result line was not written: %s\n", err.c_str());
            return 1;
        }
    }
    if (!checks_ok) return 3;
    return is_fm && !fm.matched() ? 4 : 0;
}

}  // namespace

// The repository is found from the executable, never from the working directory.
int main(int argc, char** argv) {
    fs::path exe = argc > 0 ? argv[0] : "";
#ifdef _WIN32
    char* full = nullptr;
    if (_get_pgmptr(&full) == 0 && full) exe = full;
#endif
    return run_mmsim(argc, argv, app::find_repo_root(exe.parent_path()));
}
