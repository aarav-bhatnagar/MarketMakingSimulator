// The day loop shared by mmsim and the WASM build; see backtest.hpp.
#include "mmsim/backtest.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

namespace mmsim {

namespace {
// Quoting stops this long before the last event (A1-S9).
constexpr Ts kQuoteStopUs = 1'000'000;
}  // namespace

DayResult run_day(const DayConfig& rc, const EvtHeader& hdr, std::span<const Event> ev, std::span<const GapRange> gaps,
                  double extra, bool flat, SigStream* sig, std::vector<FillRow>& fills, std::vector<TraceRow>* trace) {
    DayScan scan;
    if (!ev.empty()) scan = DayScan{ev.size(), ev.front().local_ts_us, ev.back().local_ts_us, {gaps.begin(), gaps.end()}};
    SpanSource src(ev);
    return run_day(rc, hdr, src, scan, extra, flat, sig, fills, trace);
}

DayResult run_day(const DayConfig& rc, const EvtHeader& hdr, EventSource& src, const DayScan& scan, double extra,
                  bool flat, SigStream* sig, std::vector<FillRow>& fills, std::vector<TraceRow>* trace) {
    DayResult R;
    if (scan.n_events == 0) return R;
    ExecConfig ec = rc.exec;
    ec.tick_size = hdr.tick_size;
    ec.lot_size = hdr.lot_size;
    ec.day = hdr.date;
    ec.series_reserve = 2048;
    // The AS strategy enforces |q| <= q_max itself (worst case incl. in-flight orders);
    // ExecSim's own limit is left as a backstop at its default.
    auto sim = std::make_unique<ExecSim>(ec);
    sim->reset_day(hdr.date, scan.gaps);

    AsConfig ac = rc.as;
    ac.extra_half_spread_ticks = extra;
    AsStrategy strat(ac);
    FillGate gate(ac.gate);
    const bool gated = ac.gate.on && sig && sig->has_fill_net();
    if (!rc.bp.gamma) R.gamma_ticks = ac.gamma;
    if (!rc.bp.requote) R.requote_ticks = ac.requote_ticks;
    if (!rc.bp.extra) R.extra_ticks = extra;
    SigmaEwma sigma(ac.sigma_half_life_s);
    KCalibrator kc;
    TouchMedian touch(static_cast<std::size_t>(2 * rc.warmup_us / rc.step_us + 16));
    fills.clear();
    fills.reserve(1u << 18);
    if (sig) sig->reset();
    const Ts sig_max_age = sig ? sig_default_max_age_us(sig->latency_us()) : 0;
    if (trace) trace->clear();

    const Ts first_ts = scan.first_ts;
    const Ts warm_end = ((first_ts + rc.warmup_us + kMinuteUs - 1) / kMinuteUs) * kMinuteUs;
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
    // Inventory PnL in ticks * lots: position held times each change of the mark.
    double inv_tl = 0, inv_mark = 0;
    const auto last_mid = [&] { return 0.5 * (static_cast<double>(last_bb) + static_cast<double>(last_ba)); };
    const auto mark_to = [&](double m) {
        inv_tl += static_cast<double>(led_pos) * (m - inv_mark);
        inv_mark = m;
    };

    auto handle_reports = [&]() {
        for (const ExecReport& r : sim->reports()) {
            const int si = r.side == Side::Bid ? 0 : 1;
            if (r.type == ReportType::Fill) {
                const double fill_mid = std::isfinite(mid_before) ? mid_before : last_mid();
                mark_to(fill_mid);  // with the position held before this fill
                led_pos += r.side == Side::Bid ? r.qty : -r.qty;
                led_cash += (r.side == Side::Bid ? -1 : 1) * static_cast<std::int64_t>(r.px) * r.qty;
                led_fees += r.fee;
                fills.push_back(FillRow{r.local_ts, r.exch_ts, r.id, r.px, r.qty, r.fee, fill_mid,
                                        std::numeric_limits<double>::quiet_NaN(), led_pos, r.side, r.source});
                if (r.remaining == 0 && live_id[si] == r.id) live_id[si] = 0;
            } else if (live_id[si] == r.id) {
                live_id[si] = 0;
            }
        }
    };

    auto decide = [&](Ts T) {
        const Px bb = sim->exch_best_bid(), ba = sim->exch_best_ask();
        const bool valid = bb != kNoBid && ba != kNoAsk && bb < ba && !sim->in_gap();
        const double mid = 0.5 * (static_cast<double>(bb) + static_cast<double>(ba));
        if (valid) {
            last_bb = bb;
            last_ba = ba;
        }
        sigma.on_sample(T, mid, valid);
        const double mark = last_mid();
        if (quoting) mark_to(mark);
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
            const double ticks_per_bp = mid * 1e-4;
            if (rc.bp.gamma) R.gamma_ticks = *rc.bp.gamma / ticks_per_bp;
            if (rc.bp.requote) R.requote_ticks = std::max(1.0, *rc.bp.requote * ticks_per_bp);
            if (rc.bp.extra) R.extra_ticks = extra * ticks_per_bp;
            strat.set_quote_params(R.gamma_ticks, R.requote_ticks, R.extra_ticks);
            inv_mark = mid;
            quoting = true;
            R.started = true;
            R.start_ts = T;
            R.eq_start = sim->portfolio().equity_mid(bb, ba);
            sim->portfolio().sample(T, bb, ba);
            // Whole minutes even when an invalid book delayed the start. Equity is 0 before T,
            // so the first return equals the return over its full minute.
            next_sample = (T / rc.pnl_us + 1) * rc.pnl_us;
        } else if (T >= next_sample) {
            sim->portfolio().sample(T, last_bb, last_ba);
            if (!sim->consistent()) ++consistency_fail;
            next_sample += rc.pnl_us;
        }
        // End of day (A1-S9): stop quoting 1 s before the last event, so that the closing
        // cancels go through the cancel latency while events are still replayed.
        if (quoting && T >= scan.last_ts - kQuoteStopUs) {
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
        // ML hook: latest value visible at T, log-return -> ticks (s_hat * s / tick)
        double signal_ticks = 0.0;
        bool fresh = false;
        if (sig) {
            sig->advance_to(T);
            fresh = sig->fresh(T, sig_max_age);
            if (fresh) {
                signal_ticks = sig->value() * mid;
                ++R.signal_decisions;
            }
        }
        QuoteTarget tg = strat.target(mid, bb, ba, sigma.var_per_s(), pos, signal_ticks);
        if (gated) {
            if (fresh) {
                ++gate.stats.predicted;
                const bool bid_ok = gate.allow(0, sig->fill_net_bp(0, static_cast<double>(tg.bid)), pos, strat.q_max_lots());
                const bool ask_ok = gate.allow(1, sig->fill_net_bp(1, static_cast<double>(tg.ask)), pos, strat.q_max_lots());
                tg.bid_on = tg.bid_on && bid_ok;
                tg.ask_on = tg.ask_on && ask_ok;
            } else {
                gate.no_prediction();
            }
        }
        // Both sides' cancels go out before any submit (shared message FIFO).
        const Px want_px[2] = {tg.bid, tg.ask};
        bool place[2];
        for (int si = 0; si < 2; ++si) {
            const SideAction act = strat.side_action(si == 0 ? tg.bid_on : tg.ask_on, want_px[si], live_id[si] != 0,
                                                     live_px[si], live_ts[si], T);
            if (act == SideAction::Cancel || act == SideAction::Replace) {
                sim->cancel(T, live_id[si]);
                live_id[si] = 0;
            }
            place[si] = act == SideAction::Place || act == SideAction::Replace;
        }
        for (int si = 0; si < 2; ++si) {
            if (!place[si]) continue;
            const Side side = si == 0 ? Side::Bid : Side::Ask;
            const Px px = want_px[si];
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

    auto on_grid = [&](Ts T) {
        decide(T);
        if (!trace || !quoting) return;
        const double mark = last_mid();
        trace->push_back(TraceRow{T, mark, sim->portfolio().equity(mark) - R.eq_start, sim->portfolio().position(),
                                  live_id[0] != 0 ? live_px[0] : kNoBid, live_id[1] != 0 ? live_px[1] : kNoAsk});
    };

    const auto on_event = [&](const Event& e) {
        ++R.events;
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
    };
    std::vector<Event> carry;
    carry.reserve(4096);
    src.rewind();
    for_each_trades_first(src, carry, on_event, [&](std::span<const Event> next) { sim->look_ahead(next); });

    // End of day (A1-S9): liquidate at the last event, booked in the final sample.
    const Ts t_end = scan.last_ts;
    R.end_ts = t_end;
    {
        const Px bb = sim->exch_best_bid(), ba = sim->exch_best_ask();
        if (bb != kNoBid && ba != kNoAsk && bb < ba) {
            last_bb = bb;
            last_ba = ba;
        }
    }
    const double final_mid = last_mid();
    if (R.started) mark_to(final_mid);
    for (; pend < fills.size(); ++pend) fills[pend].mid_after = final_mid;
    R.eq_pre_eod = sim->portfolio().equity_mid(last_bb, last_ba);
    R.pos_pre_eod = sim->portfolio().position();
    mid_before = final_mid;
    sim->liquidate(t_end);
    handle_reports();
    for (; pend < fills.size(); ++pend) fills[pend].mid_after = final_mid;
    if (R.started) {
        // A short tail is merged into the previous interval (never into the start sample).
        const auto& s = sim->portfolio().series();
        if (s.size() >= 2 && t_end - s.back().ts < rc.pnl_us - kQuoteStopUs) sim->portfolio().drop_last_sample();
        sim->portfolio().sample(t_end, last_bb, last_ba);
    }
    R.eq_final = sim->portfolio().equity_mid(last_bb, last_ba) + rc.test_equity_fault;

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
    R.inventory_pnl = inv_tl * unit;
    const double pnl = R.eq_final - R.eq_start;
    R.decomp_error = R.spread_capture + R.inventory_pnl - R.maker_fees - R.liq_cost - R.liq_fees - pnl;
    R.decomp_ok = std::fabs(R.decomp_error) <= 1e-6 * (1.0 + std::fabs(pnl) + std::fabs(sim->portfolio().fees()));
    R.gate = gate.stats;
    R.st = sim->stats();
    R.ss = sim->synth_stats();
    R.pf = sim->portfolio();
    R.ledger_ok = led_pos == R.pf.position() && led_cash == R.pf.cash_ticks_lots() &&
                  std::fabs(led_fees - R.pf.fees()) < 1e-9 * (1.0 + std::fabs(R.pf.fees()));
    R.engine_ok = sim->consistent() && consistency_fail == 0 && R.st.engine_errors == 0 &&
                  R.st.ineligible_fills == 0 && R.ss.engine_errors == 0;
    R.qmax_ok = !R.started || R.pf.max_abs_position() <= R.q_max;
    return R;
}

}  // namespace mmsim
