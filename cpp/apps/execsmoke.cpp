// execsmoke: M4 smoke run of the execution simulator on one real .evt day.
// A trivial fixed quoter (join the exchange touch on both sides, 1 order per side,
// fixed size, |q| <= q_max) is driven through ExecSim for a slice of the day; the run
// prints fills, fees, PnL and accounting cross-checks (an independent ledger rebuilt
// from the fill reports vs Portfolio, engine own volume vs our order table).
// Quoting stops 1 s before the slice end: begin_liquidation() sends the cancels through
// the cancel latency, the remaining events are still replayed, then liquidate() (A1-S9).
// Not a strategy evaluation: no parameters are tuned here. Its quoter can never equal the
// pre-registered one, so any day that mmsim guards (SPEC §7.1) is refused with exit code 5.
//
// usage: execsmoke <file.evt> [--start-min 30] [--minutes 60] [--qty 1] [--qmax 10]
//                  [--latency-us 5000] [--requote-ms 100] [--cancel-model uniform|front|back]
#include <chrono>
#include <cmath>
#include <memory>
#include <cstdio>
#include <string>
#include <vector>

#include "app_util.hpp"
#include "day_guard.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/exec_sim.hpp"

using namespace mmsim;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: execsmoke <file.evt> [--start-min N] [--minutes N] [--qty L] [--qmax L]\n"
                             "       [--latency-us U] [--requote-ms M] [--cancel-model uniform|front|back]\n");
        return 2;
    }
    const std::string path = argv[1];
    long long start_min = 30, minutes = 60, qty = 1, qmax = 10, lat_us = 5000, requote_ms = 100;
    CancelModel cm = CancelModel::Uniform;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        auto val = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--start-min") start_min = app::parse_ll(val(), "start-min");
        else if (a == "--minutes") minutes = app::parse_ll(val(), "minutes");
        else if (a == "--qty") qty = app::parse_ll(val(), "qty");
        else if (a == "--qmax") qmax = app::parse_ll(val(), "qmax");
        else if (a == "--latency-us") lat_us = app::parse_ll(val(), "latency-us");
        else if (a == "--requote-ms") requote_ms = app::parse_ll(val(), "requote-ms");
        else if (a == "--cancel-model") {
            if (!parse_cancel_model(val(), cm)) {
                std::fprintf(stderr, "bad cancel model\n");
                return 2;
            }
        } else {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }

    // Load the slice [day start, start + minutes] (warm-up from the day's first event).
    EventReader rd;
    if (!rd.open(path)) {
        std::fprintf(stderr, "open failed: %s\n", rd.error().c_str());
        return 1;
    }
    const EvtHeader hdr = rd.header();
    if (app::is_guarded_day(rd.symbol(), hdr.date)) {
        std::fprintf(stderr, "refused: %s %u is not a dev day (SPEC 7.1)\n", std::string(rd.symbol()).c_str(),
                     hdr.date);
        return 5;
    }
    std::vector<Event> ev;
    ev.reserve(8u << 20);
    Ts t0 = -1, t_end = 0;
    bool done = false;
    for (auto ch = rd.next_chunk(); !ch.empty() && !done; ch = rd.next_chunk()) {
        for (const Event& e : ch) {
            if (t0 < 0) {
                t0 = e.local_ts_us;
                t_end = t0 + (start_min + minutes) * 60'000'000;
            }
            if (e.local_ts_us > t_end) {
                done = true;
                break;
            }
            ev.push_back(e);
        }
    }
    if (ev.empty()) {
        std::fprintf(stderr, "no events\n");
        return 1;
    }
    if (std::string err; !app::check_event_dates(ev, hdr.date, err)) {
        std::fprintf(stderr, "refused: %s\n", err.c_str());
        return 5;
    }
    const Ts t_quote = t0 + start_min * 60'000'000;

    std::vector<GapRange> gaps;
    find_reconnect_gaps(ev, gaps);

    ExecConfig cfg;
    cfg.tick_size = hdr.tick_size;
    cfg.lot_size = hdr.lot_size;
    cfg.day = hdr.date;
    cfg.seed = 1;
    cfg.cancel_model = cm;
    cfg.latency.entry_us = lat_us;
    cfg.latency.cancel_us = lat_us;
    cfg.q_max = qmax;
    auto sim = std::make_unique<ExecSim>(cfg);
    sim->reset_day(hdr.date, gaps);

    // Strategy state: one order per side.
    OrderId live_id[2] = {0, 0};
    Px live_px[2] = {0, 0};
    // Independent ledger from the reports.
    Qty led_pos = 0;
    std::int64_t led_cash = 0;
    double led_fees = 0;
    std::uint64_t n_fill_reports = 0, n_rejects = 0, n_cancel_reports = 0, consistency_fail = 0;
    Ts next_dec = t_quote, next_sample = t_quote, last_local = ev.front().local_ts_us;
    double eq_start = 0;
    bool started = false;

    auto handle_reports = [&]() {
        for (const ExecReport& r : sim->reports()) {
            const int si = r.side == Side::Bid ? 0 : 1;
            if (r.type == ReportType::Fill) {
                ++n_fill_reports;
                led_pos += r.side == Side::Bid ? r.qty : -r.qty;
                led_cash += (r.side == Side::Bid ? -1 : 1) * static_cast<std::int64_t>(r.px) * r.qty;
                led_fees += r.fee;
                if (r.remaining == 0 && live_id[si] == r.id) live_id[si] = 0;
            } else {
                if (r.type == ReportType::Rejected) ++n_rejects;
                else ++n_cancel_reports;
                if (live_id[si] == r.id) live_id[si] = 0;
            }
        }
    };
    auto decide = [&](Ts t) {
        if (sim->in_gap()) {
            live_id[0] = live_id[1] = 0;
            return;
        }
        const Px bb = sim->exch_best_bid(), ba = sim->exch_best_ask();
        if (bb == kNoBid || ba == kNoAsk || bb >= ba) return;
        const Px target[2] = {bb, ba};
        for (int si = 0; si < 2; ++si) {
            if (live_id[si] != 0 && live_px[si] == target[si]) continue;
            if (live_id[si] != 0) {
                sim->cancel(t, live_id[si]);
                live_id[si] = 0;
            }
            const SubmitResult r = sim->submit(t, si == 0 ? Side::Bid : Side::Ask, target[si], qty);
            if (r.id != 0) {
                live_id[si] = r.id;
                live_px[si] = target[si];
            }
        }
    };

    const auto w0 = std::chrono::steady_clock::now();
    for_each_trades_first(ev, [&](const Event& e) {
        if (e.local_ts_us != last_local) {  // all events with local_ts <= last_local are in
            if (last_local >= next_sample && started) {
                sim->portfolio().sample(last_local, sim->exch_best_bid(), sim->exch_best_ask());
                if (!sim->consistent()) ++consistency_fail;
                next_sample += 60'000'000;
            }
            if (!sim->liquidating() && last_local >= t_end - 1'000'000) sim->begin_liquidation(last_local);  // A1-S9
            if (last_local >= next_dec && !sim->liquidating()) {
                if (!started) {
                    started = true;
                    eq_start = sim->portfolio().equity_mid(sim->exch_best_bid(), sim->exch_best_ask());
                }
                decide(last_local);
                next_dec = last_local + requote_ms * 1000;
            }
            last_local = e.local_ts_us;
        }
        sim->on_event(e);
        handle_reports();
    });
    const Px bb = sim->exch_best_bid(), ba = sim->exch_best_ask();
    const double eq_mid = sim->portfolio().equity_mid(bb, ba);
    const Qty pos_pre = sim->portfolio().position();
    sim->liquidate(last_local);
    handle_reports();
    sim->portfolio().sample(last_local, bb, ba);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - w0).count();

    const Portfolio& pf = sim->portfolio();
    const ExecStats& st = sim->stats();
    const L3SynthStats& ss = sim->synth_stats();
    const bool ledger_ok = led_pos == pf.position() && led_cash == pf.cash_ticks_lots() &&
                           std::fabs(led_fees - pf.fees()) < 1e-9 * (1.0 + std::fabs(pf.fees()));
    const bool engine_ok = sim->consistent() && consistency_fail == 0 && st.engine_errors == 0 &&
                           st.ineligible_fills == 0 && ss.engine_errors == 0;
    const double unit = hdr.tick_size * hdr.lot_size;
    const Qty fq = st.fill_qty;
    auto pct = [&](Qty x) { return fq ? 100.0 * static_cast<double>(x) / static_cast<double>(fq) : 0.0; };

    std::printf("execsmoke %.16s %u  events=%zu  quoting %lld min after %lld min warm-up  wall=%.2fs (%.2fM ev/s)\n",
                hdr.symbol, hdr.date, ev.size(), static_cast<long long>(minutes), static_cast<long long>(start_min), secs,
                static_cast<double>(ev.size()) / secs / 1e6);
    std::printf("config: qty=%lld lot  q_max=%lld  entry/cancel latency=%lld us  requote=%lld ms  cancel_model=%s  fees maker/taker=%.1f/%.1f bps\n",
                qty, qmax, lat_us, requote_ms, to_string(cm), cfg.fees.maker_bps, cfg.fees.taker_bps);
    std::printf("orders: submits=%llu accepted=%llu rej_post_only=%llu rej_inventory=%llu cancels=%llu (before arrival %llu) pullouts=%llu\n",
                (unsigned long long)st.submits, (unsigned long long)st.accepted, (unsigned long long)st.rej_post_only,
                (unsigned long long)st.rej_inventory, (unsigned long long)st.cancels_done,
                (unsigned long long)st.cancels_before_arrival, (unsigned long long)st.pullouts);
    std::printf("fills: %llu (%lld lots; bought %lld sold %lld)  by source: trade %.1f%%  cross-no-print %.1f%%  reflected %.1f%%  split-dependent %.1f%%\n",
                (unsigned long long)st.fills, (long long)fq, (long long)(pf.bought() - (pos_pre < 0 ? st.liq_qty : 0)),
                (long long)(pf.sold() - (pos_pre > 0 ? st.liq_qty : 0)), pct(st.fill_qty_trade), pct(st.fill_qty_cross),
                pct(st.fill_qty_reflected), pct(st.fill_qty_split));
    std::printf("a1-b2: reflected trades=%llu (records used %llu, rotated %lld lots)  a1-b3 splits=%llu (ahead %lld of %lld lots)\n",
                (unsigned long long)st.reflected_trades, (unsigned long long)st.recon_records_used,
                (long long)st.reflected_rotated_qty, (unsigned long long)st.splits, (long long)st.split_ahead_qty,
                (long long)st.split_inc_qty);
    std::printf("a1-b2 records: overflow %llu  no-record (not rotated) %llu   dropped prints (order already removed) %llu (%lld lots)\n",
                (unsigned long long)st.rec_overflow, (unsigned long long)st.reflected_no_record,
                (unsigned long long)st.dropped_prints, (long long)st.dropped_print_qty);
    std::printf("gaps: %llu  gap time %.3f s  scoring minutes touched %llu  orders cancelled by gaps %llu\n",
                (unsigned long long)st.gaps, static_cast<double>(st.gap_us) / 1e6, (unsigned long long)st.gap_minutes,
                (unsigned long long)st.gap_cancels);
    std::printf("pnl (USDT): before EOD %.4f (mid-marked, pos %lld lots)  EOD liquidation cost %.4f (shortfall %lld lots, penalty %.4f) + taker fee %.4f  final %.4f\n",
                eq_mid - eq_start, (long long)pos_pre, st.liq_cost, (long long)st.liq_shortfall_qty, st.liq_penalty, st.liq_fees,
                pf.equity_mid(bb, ba) - eq_start);
    std::printf("fees paid %.4f USDT  traded notional %.2f USDT  max |q| %lld lots  pnl samples %zu\n", pf.fees(),
                static_cast<double>(pf.traded_notional_ticks_lots()) * unit, (long long)pf.max_abs_position(),
                pf.series().size());
    std::printf("checks: ledger(pos/cash/fees vs reports) %s  engine-own-vs-orders %s (minute checks failed %llu)  final pos %lld  engine/synth errors %llu/%llu  ineligible fills %llu\n",
                ledger_ok ? "OK" : "DRIFT", engine_ok ? "OK" : "FAIL", (unsigned long long)consistency_fail,
                (long long)pf.position(), (unsigned long long)st.engine_errors, (unsigned long long)ss.engine_errors,
                (unsigned long long)st.ineligible_fills);
    return ledger_ok && engine_ok && pf.position() == 0 ? 0 : 3;
}
