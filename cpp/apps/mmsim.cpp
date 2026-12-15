// mmsim: run the Avellaneda-Stoikov baseline (SPEC §6) on one .evt day through the
// queue-aware execution simulator (SPEC §5), from a JSON config, and write a run
// directory (SPEC §9): config.json, meta.json (git hash, engine version, input hashes),
// pnl_1min.csv, fills.csv, summary.json.
//
// usage: mmsim <config.json> <file.evt> [--minutes N] [--out DIR] [--name NAME]
//              [--set /json/pointer=value]...
//   --minutes N : only the first N minutes of the day's local time (warm-up included)
//   --set       : override a config value, e.g. --set /as/gamma=0.01 (value parsed as JSON)
//
// Arms (SPEC §8): "as" (the baseline), "flat" (no trading control) and "fill_matched"
// (AS with both quotes widened by extra_half_spread_ticks, bisected until its maker
// fill count matches fill_matched.target_fills).
//
// Timeline of a day: decisions, sigma samples and touch samples happen on a local-time
// grid T = k * decision_ms, each with the state after every event with local_ts <= T
// (orders decided at T reach the exchange at T + latency). The first warmup_min minutes
// (end rounded up to a whole UTC minute) fit k from market prints and the A1-N4 order
// size from the median touch; quoting and the 1-min mark-to-mid series start flat at the
// warm-up end. Quoting stops 1 s before the last event (begin_liquidation), then
// liquidate() exits the position (A1-S9), booked in the last series sample.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <cstring>
#include <vector>

#include <nlohmann/json.hpp>

#include "app_util.hpp"
#include "sha256.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/exec_sim.hpp"
#include "mmsim/strategy_as.hpp"
#include "mmsim/version.hpp"

using namespace mmsim;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

constexpr Ts kMin = 60'000'000;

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
        {"fill_matched", {{"target_fills", 0}, {"max_iter", 12}, {"max_extra_ticks", 4096.0}}}};
}

struct RunCfg {
    std::string name, arm;
    std::uint64_t seed = 1;
    Ts warmup_us = 30 * kMin, step_us = 100'000, pnl_us = kMin, adverse_us = 1'000'000;
    ExecConfig exec;
    AsConfig as;
    std::uint64_t target_fills = 0;
    int fm_max_iter = 12;
    double fm_max_extra = 4096.0;
};

bool parse_cfg(const json& j, RunCfg& c, std::string& err) {
    try {
        c.name = j.at("name").get<std::string>();
        c.arm = j.at("arm").get<std::string>();
        if (c.arm != "as" && c.arm != "flat" && c.arm != "fill_matched") {
            err = "arm must be as | flat | fill_matched";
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
        c.as.gamma = a.at("gamma").get<double>();
        c.as.tau_s = a.at("tau_s").get<double>();
        c.as.sigma_half_life_s = a.at("sigma_half_life_s").get<double>();
        c.as.k_default = a.at("k_default").get<double>();
        c.as.calibrate_k = a.at("calibrate_k").get<bool>();
        c.as.k_min = a.at("k_min").get<double>();
        c.as.k_max = a.at("k_max").get<double>();
        c.as.k_min_count = a.at("k_min_count").get<std::uint64_t>();
        c.as.k_fit_max_ticks = a.at("k_fit_max_ticks").get<double>();
        c.as.requote_ticks = a.at("requote_ticks").get<double>();
        c.as.max_quote_age_us = a.at("max_quote_age_ms").get<Ts>() * 1000;
        c.as.order_notional = a.at("order_notional").get<double>();
        c.as.touch_cap_frac = a.at("touch_cap_frac").get<double>();
        c.as.q_max_units = a.at("q_max_units").get<double>();
        c.as.alpha = a.at("alpha").get<double>();
        c.as.beta = a.at("beta").get<double>();
        c.as.extra_half_spread_ticks = a.at("extra_half_spread_ticks").get<double>();
        if (c.as.gamma < 0 || c.as.tau_s < 0 || c.as.k_default <= 0 || c.as.sigma_half_life_s <= 0) {
            err = "as: gamma, tau_s >= 0 and k_default, sigma_half_life_s > 0 required";
            return false;
        }
        const json& f = j.at("fill_matched");
        c.target_fills = f.at("target_fills").get<std::uint64_t>();
        c.fm_max_iter = f.at("max_iter").get<int>();
        c.fm_max_extra = f.at("max_extra_ticks").get<double>();
    } catch (const std::exception& ex) {
        err = ex.what();
        return false;
    }
    return true;
}

struct FillRow {
    Ts local_ts, exch_ts;
    OrderId id;
    Px px;
    Qty qty;
    double fee;
    double mid;        // exchange mid (ticks) just before the filling event
    double mid_after;  // mid at the first grid time >= local_ts + adverse horizon
    Qty pos_after;
    Side side;
    FillSource src;
};

struct DayResult {
    KFit kfit;
    double mid_start = 0;
    double k_used = 0, median_touch = 0, var_at_start = 0, var_sum = 0;
    std::uint64_t var_n = 0;
    Qty size = 0, q_max = 0;
    bool started = false;
    Ts start_ts = 0, end_ts = 0;
    double eq_start = 0, eq_pre_eod = 0, eq_final = 0;
    Qty pos_pre_eod = 0;
    std::uint64_t maker_fills = 0, decisions = 0, guard_blocks = 0, quotes_placed = 0, side_off_minutes = 0;
    Qty maker_qty = 0;
    double spread_capture = 0, adverse = 0, maker_fees = 0, liq_cost = 0, liq_fees = 0;
    ExecStats st;
    L3SynthStats ss;
    Portfolio pf{1.0, 1.0, 0};
    bool ledger_ok = false, engine_ok = false, qmax_ok = false;
    double wall_s = 0;
};

DayResult run_day(const RunCfg& rc, const EvtHeader& hdr, std::span<const Event> ev, const std::vector<GapRange>& gaps,
                  double extra, bool flat, std::vector<FillRow>& fills) {
    DayResult R;
    const auto w0 = std::chrono::steady_clock::now();
    ExecConfig ec = rc.exec;
    ec.tick_size = hdr.tick_size;
    ec.lot_size = hdr.lot_size;
    ec.day = hdr.date;
    ec.series_reserve = 2048;
    // The AS strategy enforces |q| <= q_max itself (worst case incl. in-flight orders);
    // ExecSim's own limit is left as a backstop at its default.
    auto sim = std::make_unique<ExecSim>(ec);
    sim->reset_day(hdr.date, gaps);

    AsConfig ac = rc.as;
    ac.extra_half_spread_ticks = extra;
    AsStrategy strat(ac);
    SigmaEwma sigma(ac.sigma_half_life_s);
    KCalibrator kc;
    TouchMedian touch(static_cast<std::size_t>(2 * rc.warmup_us / rc.step_us + 16));
    fills.clear();
    fills.reserve(1u << 18);

    const Ts first_ts = ev.front().local_ts_us;
    const Ts warm_end = ((first_ts + rc.warmup_us + kMin - 1) / kMin) * kMin;
    Ts next_T = ((first_ts + rc.step_us - 1) / rc.step_us) * rc.step_us;
    Ts next_sample = 0;
    Ts cur_group = first_ts;
    bool group_mid = false;
    bool quoting = false;
    Px last_bb = kNoBid, last_ba = kNoAsk;
    std::size_t pend = 0;  // first fill without mid_after
    OrderId live_id[2] = {0, 0};
    Px live_px[2] = {0, 0};
    Ts live_ts[2] = {0, 0};
    double mid_before = std::numeric_limits<double>::quiet_NaN();
    Qty led_pos = 0;
    std::int64_t led_cash = 0;
    double led_fees = 0;
    std::uint64_t consistency_fail = 0;

    auto handle_reports = [&]() {
        for (const ExecReport& r : sim->reports()) {
            const int si = r.side == Side::Bid ? 0 : 1;
            if (r.type == ReportType::Fill) {
                led_pos += r.side == Side::Bid ? r.qty : -r.qty;
                led_cash += (r.side == Side::Bid ? -1 : 1) * static_cast<std::int64_t>(r.px) * r.qty;
                led_fees += r.fee;
                fills.push_back(FillRow{r.local_ts, r.exch_ts, r.id, r.px, r.qty, r.fee, mid_before,
                                        std::numeric_limits<double>::quiet_NaN(), led_pos, r.side, r.source});
                if (r.remaining == 0 && live_id[si] == r.id) live_id[si] = 0;
            } else if (live_id[si] == r.id) {
                live_id[si] = 0;
            }
        }
    };

    auto on_grid = [&](Ts T) {
        const Px bb = sim->exch_best_bid(), ba = sim->exch_best_ask();
        const bool valid = bb != kNoBid && ba != kNoAsk && bb < ba && !sim->in_gap();
        const double mid = 0.5 * (static_cast<double>(bb) + static_cast<double>(ba));
        if (valid) {
            last_bb = bb;
            last_ba = ba;
        }
        sigma.on_sample(T, mid, valid);
        const double mark = 0.5 * (static_cast<double>(last_bb) + static_cast<double>(last_ba));
        while (pend < fills.size() && fills[pend].local_ts + rc.adverse_us <= T) fills[pend++].mid_after = mark;
        if (!quoting) {
            if (valid) {
                touch.add(sim->synth().phantom_qty(Side::Bid, bb));
                touch.add(sim->synth().phantom_qty(Side::Ask, ba));
            }
            if (T < warm_end || !valid) return;
            // end of warm-up: per-day k and order size, then quote from flat
            R.kfit = kc.fit(static_cast<double>(T - first_ts) * 1e-6, ac.k_min_count, ac.k_fit_max_ticks);
            R.k_used = ac.k_default;
            if (ac.calibrate_k && R.kfit.ok) R.k_used = std::clamp(R.kfit.k, ac.k_min, ac.k_max);
            strat.set_k(R.k_used);
            R.median_touch = touch.median();
            strat.set_order_size(as_order_size(ac.order_notional, mid, hdr.tick_size, hdr.lot_size, R.median_touch,
                                               ac.touch_cap_frac));
            R.size = strat.order_size();
            R.q_max = strat.q_max_lots();
            R.var_at_start = sigma.var_per_s();
            R.mid_start = mid;
            quoting = true;
            R.started = true;
            R.start_ts = T;
            R.eq_start = sim->portfolio().equity_mid(bb, ba);
            sim->portfolio().sample(T, bb, ba);
            next_sample = T + rc.pnl_us;
        } else if (T >= next_sample) {
            sim->portfolio().sample(T, last_bb, last_ba);
            if (!sim->consistent()) ++consistency_fail;
            next_sample += rc.pnl_us;
        }
        // End of day (A1-S9): stop quoting 1 s before the last event, so that the closing
        // cancels go through the cancel latency while events are still replayed.
        if (quoting && T >= ev.back().local_ts_us - 1'000'000) {
            if (!sim->liquidating()) sim->begin_liquidation(T);
            live_id[0] = live_id[1] = 0;
            return;
        }
        if (sim->in_gap()) {
            live_id[0] = live_id[1] = 0;  // ExecSim cancelled them
            return;
        }
        if (!valid || flat) return;
        ++R.decisions;
        R.var_sum += sigma.var_per_s();
        ++R.var_n;
        const Qty pos = sim->portfolio().position();
        const double signal_ticks = 0.0;  // ML hook: latest .sig value visible at T (M8)
        const QuoteTarget tg = strat.target(mid, bb, ba, sigma.var_per_s(), pos, signal_ticks);
        for (int si = 0; si < 2; ++si) {
            const Side side = si == 0 ? Side::Bid : Side::Ask;
            const bool want = si == 0 ? tg.bid_on : tg.ask_on;
            const Px px = si == 0 ? tg.bid : tg.ask;
            const SideAction act = strat.side_action(want, px, live_id[si] != 0, live_px[si], live_ts[si], T);
            if (act == SideAction::None || act == SideAction::Keep) continue;
            if (act == SideAction::Cancel || act == SideAction::Replace) {
                sim->cancel(T, live_id[si]);
                live_id[si] = 0;
            }
            if (act == SideAction::Cancel) continue;
            // hard limit, worst case: every working order on this side (incl. cancels in
            // flight, which can still fill) plus the new one
            const Qty exposure = side == Side::Bid ? pos : -pos;
            if (exposure + sim->working_qty(side) + strat.order_size() > strat.q_max_lots()) {
                ++R.guard_blocks;
                continue;
            }
            const SubmitResult sr = sim->submit(T, side, px, strat.order_size());
            if (sr.id != 0) {
                live_id[si] = sr.id;
                live_px[si] = px;
                live_ts[si] = T;
                ++R.quotes_placed;
            }
        }
    };

    for_each_trades_first(ev, [&](const Event& e) {
        if (e.local_ts_us != cur_group) {
            while (next_T < e.local_ts_us) {
                on_grid(next_T);
                next_T += rc.step_us;
            }
            cur_group = e.local_ts_us;
            group_mid = false;
        }
        // Exchange mid before this local_ts group (trades come first in a group): the
        // reference for k calibration prints and for our fills' spread capture.
        if (!group_mid && ((!quoting && e.is_trade()) || sim->live_orders() > 0)) {
            group_mid = true;
            const Px bb = sim->exch_best_bid(), ba = sim->exch_best_ask();
            const bool ok = bb != kNoBid && ba != kNoAsk && bb < ba && !sim->in_gap();
            mid_before = ok ? 0.5 * (static_cast<double>(bb) + static_cast<double>(ba))
                            : std::numeric_limits<double>::quiet_NaN();
        }
        if (!quoting && e.is_trade()) kc.add(e.price_ticks, mid_before);
        sim->on_event(e);
        if (!sim->reports().empty()) handle_reports();
    });

    // End of day (A1-S9): liquidate at the last event, booked in the final sample.
    const Ts t_end = ev.back().local_ts_us;
    R.end_ts = t_end;
    {
        const Px bb = sim->exch_best_bid(), ba = sim->exch_best_ask();
        if (bb != kNoBid && ba != kNoAsk && bb < ba) {
            last_bb = bb;
            last_ba = ba;
        }
    }
    const double final_mid = 0.5 * (static_cast<double>(last_bb) + static_cast<double>(last_ba));
    for (; pend < fills.size(); ++pend) fills[pend].mid_after = final_mid;
    R.eq_pre_eod = sim->portfolio().equity_mid(last_bb, last_ba);
    R.pos_pre_eod = sim->portfolio().position();
    mid_before = final_mid;
    sim->liquidate(t_end);
    handle_reports();
    for (; pend < fills.size(); ++pend) fills[pend].mid_after = final_mid;
    if (R.started) sim->portfolio().sample(t_end, last_bb, last_ba);
    R.eq_final = sim->portfolio().equity_mid(last_bb, last_ba);

    // Decomposition from the fill rows (quote currency):
    // pnl = spread_capture + inventory_pnl - maker_fees - (liq_cost + liq_fees)
    const double unit = hdr.tick_size * hdr.lot_size;
    for (const FillRow& f : fills) {
        const double sgn = f.side == Side::Bid ? 1.0 : -1.0;
        const double edge = sgn * (f.mid - static_cast<double>(f.px)) * static_cast<double>(f.qty) * unit;
        if (f.src == FillSource::Liquidation) {
            R.liq_cost -= edge;
            R.liq_fees += f.fee;
        } else {
            ++R.maker_fills;
            R.maker_qty += f.qty;
            R.spread_capture += edge;
            R.adverse += sgn * (f.mid_after - f.mid) * static_cast<double>(f.qty) * unit;
            R.maker_fees += f.fee;
        }
    }
    R.st = sim->stats();
    R.ss = sim->synth_stats();
    R.pf = sim->portfolio();
    R.ledger_ok = led_pos == R.pf.position() && led_cash == R.pf.cash_ticks_lots() &&
                  std::fabs(led_fees - R.pf.fees()) < 1e-9 * (1.0 + std::fabs(R.pf.fees()));
    R.engine_ok = sim->consistent() && consistency_fail == 0 && R.st.engine_errors == 0 &&
                  R.st.ineligible_fills == 0 && R.ss.engine_errors == 0;
    R.qmax_ok = !R.started || R.pf.max_abs_position() <= R.q_max;
    R.wall_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - w0).count();
    return R;
}

std::string run_cmd(const char* cmd) {
    std::string out;
#ifdef _WIN32
    FILE* p = _popen(cmd, "r");
#else
    FILE* p = popen(cmd, "r");
#endif
    if (!p) return out;
    char buf[256];
    while (std::fgets(buf, sizeof buf, p)) out += buf;
#ifdef _WIN32
    _pclose(p);
#else
    pclose(p);
#endif
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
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

json summary_json(const RunCfg& rc, const EvtHeader& hdr, const DayResult& R, std::size_t n_events, double extra) {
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
    const double inventory_pnl = pnl + R.maker_fees + R.liq_cost + R.liq_fees - R.spread_capture;
    const double unit = hdr.tick_size * hdr.lot_size;
    return json{
        {"symbol", std::string(hdr.symbol, strnlen(hdr.symbol, sizeof hdr.symbol))},
        {"date", hdr.date},
        {"arm", rc.arm},
        {"events", n_events},
        {"wall_s", R.wall_s},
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
          {"extra_half_spread_ticks", extra}}},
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
          {"inventory", inventory_pnl},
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
          {"final_position_lots", R.pf.position()},
          {"liq_shortfall_lots", st.liq_shortfall_qty}}}};
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr,
                     "usage: mmsim <config.json> <file.evt> [--minutes N] [--out DIR] [--name NAME] [--set /ptr=json]...\n");
        return 2;
    }
    const std::string cfg_path = argv[1], evt_path = argv[2];
    long long minutes = 0;
    std::string out_root = "results/runs", name_override;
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

    json cfg = default_config();
    {
        std::ifstream in(cfg_path);
        if (!in) {
            std::fprintf(stderr, "cannot open config %s\n", cfg_path.c_str());
            return 1;
        }
        const json user = json::parse(in, nullptr, false, true);
        if (user.is_discarded()) {
            std::fprintf(stderr, "config is not valid JSON\n");
            return 1;
        }
        cfg.merge_patch(user);
    }
    for (const auto& [ptr, val] : sets) {
        json jv = json::parse(val, nullptr, false);
        if (jv.is_discarded()) jv = val;  // bare string
        try {
            cfg[json::json_pointer(ptr)] = jv;
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "--set %s: %s\n", ptr.c_str(), ex.what());
            return 2;
        }
    }
    if (!name_override.empty()) cfg["name"] = name_override;
    RunCfg rc;
    std::string err;
    if (!parse_cfg(cfg, rc, err)) {
        std::fprintf(stderr, "config error: %s\n", err.c_str());
        return 2;
    }

    // Load the day (or its first N minutes).
    EventReader rd;
    if (!rd.open(evt_path)) {
        std::fprintf(stderr, "open failed: %s\n", rd.error().c_str());
        return 1;
    }
    const EvtHeader hdr = rd.header();
    std::vector<Event> ev;
    ev.reserve(minutes > 0 ? std::min<std::size_t>(hdr.n_events, static_cast<std::size_t>(minutes) * 3'000'000)
                           : static_cast<std::size_t>(hdr.n_events));
    Ts t_end = 0;
    bool done = false;
    for (auto ch = rd.next_chunk(); !ch.empty() && !done; ch = rd.next_chunk()) {
        for (const Event& e : ch) {
            if (ev.empty()) t_end = minutes > 0 ? e.local_ts_us + minutes * kMin : std::numeric_limits<Ts>::max();
            if (e.local_ts_us > t_end) {
                done = true;
                break;
            }
            ev.push_back(e);
        }
    }
    if (!rd.error().empty()) {
        std::fprintf(stderr, "read error: %s\n", rd.error().c_str());
        return 1;
    }
    if (ev.empty()) {
        std::fprintf(stderr, "no events\n");
        return 1;
    }
    std::vector<GapRange> gaps;
    find_reconnect_gaps(ev, gaps);

    // Run the arm.
    std::vector<FillRow> fills;
    double extra = rc.as.extra_half_spread_ticks;
    json fm_log = json::array();
    DayResult R;
    if (rc.arm == "fill_matched") {
        if (rc.target_fills == 0) {
            std::fprintf(stderr, "fill_matched needs fill_matched.target_fills > 0\n");
            return 2;
        }
        // Fill count falls as the quotes widen: bracket, then bisect; keep the closest.
        auto run_at = [&](double x) {
            DayResult r = run_day(rc, hdr, ev, gaps, x, false, fills);
            fm_log.push_back({{"extra_half_spread_ticks", x}, {"fills", r.maker_fills}});
            return r.maker_fills;
        };
        auto dist = [&](std::uint64_t f) { return f > rc.target_fills ? f - rc.target_fills : rc.target_fills - f; };
        double lo = rc.as.extra_half_spread_ticks, hi = lo + 1.0;
        std::uint64_t f_lo = run_at(lo);
        double best = lo;
        std::uint64_t best_d = dist(f_lo);
        if (f_lo > rc.target_fills) {
            std::uint64_t f_hi = run_at(hi);
            while (f_hi > rc.target_fills && hi < rc.fm_max_extra) {
                lo = hi;
                hi *= 2;
                f_hi = run_at(hi);
            }
            if (dist(f_hi) < best_d) best = hi, best_d = dist(f_hi);
            for (int it = 0; it < rc.fm_max_iter && best_d > 0; ++it) {
                const double m = 0.5 * (lo + hi);
                const std::uint64_t f = run_at(m);
                if (dist(f) < best_d) best = m, best_d = dist(f);
                (f > rc.target_fills ? lo : hi) = m;
            }
        }
        extra = best;
    }
    R = run_day(rc, hdr, ev, gaps, extra, rc.arm == "flat", fills);

    // Run directory.
    const std::string sym(hdr.symbol, strnlen(hdr.symbol, sizeof hdr.symbol));
    const std::string run_id = utc_stamp("%Y%m%dT%H%M%SZ") + "_" + rc.name + "_" + sym + "_" + std::to_string(hdr.date);
    fs::path dir = fs::path(out_root) / run_id;
    for (int k = 2; fs::exists(dir); ++k) dir = fs::path(out_root) / (run_id + "_" + std::to_string(k));
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        std::fprintf(stderr, "cannot create %s\n", dir.string().c_str());
        return 1;
    }
    std::ofstream(dir / "config.json") << cfg.dump(2) << '\n';

    bool from_cache = false;
    const std::string evt_hash = cached_sha256(evt_path, from_cache);
    json meta{{"run_id", dir.filename().string()},
              {"created_utc", utc_stamp("%Y-%m-%dT%H:%M:%SZ")},
              {"engine_version", std::string(version())},
              {"git_commit", run_cmd("git rev-parse HEAD 2>NUL")},
              {"git_dirty", !run_cmd("git status --porcelain 2>NUL").empty()},
              {"config_path", cfg_path},
              {"minutes_limit", minutes},
              {"inputs",
               {{"evt", {{"path", fs::absolute(evt_path).string()}, {"bytes", fs::file_size(evt_path, ec)}, {"sha256", evt_hash}}}}}};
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
    json summ = summary_json(rc, hdr, R, ev.size(), extra);
    summ["run_id"] = dir.filename().string();
    if (rc.arm == "fill_matched") summ["fill_matched"] = {{"target_fills", rc.target_fills}, {"search", fm_log}};
    std::ofstream(dir / "summary.json") << summ.dump(2) << '\n';

    const json& p = summ["pnl"];
    std::printf("mmsim %s  %s %u  arm=%s  events=%zu  wall=%.1fs\n", summ["run_id"].get<std::string>().c_str(), sym.c_str(),
                hdr.date, rc.arm.c_str(), ev.size(), R.wall_s);
    std::printf("k=%.3f/tick (fit %s, %d pts, %llu prints)  sigma=%.2f ticks/sqrt(s)  size=%lld lots (%.4f of median touch %.0f)  q_max=%lld\n",
                R.k_used, R.kfit.ok ? "ok" : "fallback", R.kfit.points, (unsigned long long)R.kfit.n_prints,
                std::sqrt(R.var_at_start), (long long)R.size, R.median_touch > 0 ? R.size / R.median_touch : 0.0,
                R.median_touch, (long long)R.q_max);
    std::printf("fills=%llu (%lld lots)  max|q|=%lld  pnl net=%.4f  spread=%.4f  inventory=%.4f  maker_fees=%.4f  eod_exit=%.4f  adverse1s=%.4f USDT\n",
                (unsigned long long)R.maker_fills, (long long)R.maker_qty, (long long)R.pf.max_abs_position(),
                p["net"].get<double>(), p["spread_capture"].get<double>(), p["inventory"].get<double>(),
                p["maker_fees"].get<double>(), p["eod_exit_cost"].get<double>(), p["adverse_selection_1s"].get<double>());
    std::printf("checks: ledger %s  engine %s  qmax %s  rej_post_only=%llu  out=%s\n", R.ledger_ok ? "OK" : "DRIFT",
                R.engine_ok ? "OK" : "FAIL", R.qmax_ok ? "OK" : "FAIL", (unsigned long long)R.st.rej_post_only,
                dir.string().c_str());
    return R.ledger_ok && R.engine_ok && R.qmax_ok && R.pf.position() == 0 ? 0 : 3;
}
