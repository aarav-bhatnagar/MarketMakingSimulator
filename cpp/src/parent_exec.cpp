// Execution mode: parent orders with a deadline; see parent_exec.hpp.
#include "mmsim/parent_exec.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>

namespace mmsim {

const char* to_string(CrossReason r) noexcept {
    switch (r) {
        case CrossReason::None: return "none";
        case CrossReason::Arrival: return "arrival";
        case CrossReason::Deadline: return "deadline";
        case CrossReason::GiveUp: return "give_up";
        case CrossReason::Signal: return "signal";
        case CrossReason::Stop: return "stop";
    }
    return "?";
}

namespace {

constexpr Ts kTailUs = 2'000'000;  // no parent whose deadline is closer than this to the end

class ParentRunner {
public:
    ParentRunner(const ParentConfig& pc, const EvtHeader& hdr, const DayScan& scan, SigStream* sig,
                 std::vector<ParentRow>& rows)
        : pc_(pc), pol_(pc.policy), scan_(scan), sig_(sig), rows_(rows), unit_(hdr.tick_size * hdr.lot_size) {
        ExecConfig ec = pc.exec;
        ec.tick_size = hdr.tick_size;
        ec.lot_size = hdr.lot_size;
        ec.day = hdr.date;
        ec.latency.jitter_us = 0;
        sim_ = std::make_unique<ExecSim>(ec);
        sim_->reset_day(hdr.date, scan.gaps);
        const LatencyConfig& l = ec.latency;
        round_trip_ = l.cancel_us + pc.ack_us + l.entry_us;
        sig_max_age_ = sig ? sig_default_max_age_us(sig->latency_us()) : 0;
        if (sig) sig->reset();
        // Grid k * step + model latency, first parent at the first whole minute after the warm-up.
        const Ts off = l.model_us;
        next_T_ = ((scan.first_ts + pc.step_us - 1) / pc.step_us) * pc.step_us + off;
        const Ts minute = 60'000'000;
        next_arrival_ = ((scan.first_ts + pc.warmup_us + minute - 1) / minute) * minute + off;
        last_arrival_ = scan.last_ts - pc.deadline_us - kTailUs;
        rows_.clear();
        if (last_arrival_ >= next_arrival_)
            rows_.reserve(static_cast<std::size_t>((last_arrival_ - next_arrival_) / pc.interval_us + 2));
        cur_group_ = scan.first_ts;
    }

    void on_event(const Event& e) {
        ++R_.events;
        if (e.local_ts_us != cur_group_) {
            end_of_group(e.local_ts_us);
            cur_group_ = e.local_ts_us;
        }
        const bool due = crossing_ && !captured_ && e.exch_ts_us >= cross_arrive_;
        if (due) {
            if (in_gap(e.local_ts_us)) late_ = true;
            else if (pc_.cross_book == CrossBook::Before) capture(late_ ? e.exch_ts_us : cross_arrive_);
        }
        sim_->on_event(e);
        if (!sim_->reports().empty()) take_reports();
        if (due && P_ && !captured_ && e.is_book()) {
            covered_ = true;
            covered_exch_ = e.exch_ts_us;
        }
    }

    ParentResult finish() {
        if (P_) {  // the day ended first
            row().gap = row().gap || late_;
            close(false, 0);
        }
        R_.st = sim_->stats();
        const Portfolio& pf = sim_->portfolio();
        std::int64_t cash = 0;
        Qty pos = 0;
        double fees = 0;
        for (const ParentRow& r : rows_) {
            const std::int64_t s = r.side == Side::Bid ? 1 : -1;
            cash -= s * r.cash;
            pos += s * (r.maker_qty + r.taker_qty);
            fees += r.fees;
            if (r.maker_qty + r.taker_qty > r.qty) ++R_.double_executions;
            if (r.qty == 0) ++R_.not_started;
            else if (!r.complete) ++R_.incomplete;
        }
        R_.cash_error = static_cast<double>(cash - pf.cash_ticks_lots()) * unit_ - (fees - pf.fees());
        R_.ledger_ok = pos == pf.position() && cash == pf.cash_ticks_lots() && R_.orphan_reports == 0 &&
                       std::fabs(fees - pf.fees()) < 1e-9 * (1.0 + std::fabs(pf.fees())) && R_.double_executions == 0;
        R_.engine_ok = sim_->consistent() && R_.st.engine_errors == 0 && R_.st.ineligible_fills == 0 &&
                       sim_->synth_stats().engine_errors == 0;
        R_.signal_ok = R_.early_signals == 0;
        if (n_touch_ > 0) R_.mean_touch = touch_sum_ / static_cast<double>(n_touch_);
        return R_;
    }

    void look_ahead(std::span<const Event> next) const noexcept { sim_->look_ahead(next); }

private:
    ParentRow& row() noexcept { return rows_.back(); }

    [[nodiscard]] bool in_gap(Ts local) noexcept {
        while (gap_i_ < scan_.gaps.size() && local > scan_.gaps[gap_i_].end_incl) ++gap_i_;
        return gap_i_ < scan_.gaps.size() && local > scan_.gaps[gap_i_].begin_excl;
    }

    // Everything with local_ts <= cur_group_ has been applied; the next event is at `next`.
    void end_of_group(Ts next) {
        if (crossing_ && !captured_ && covered_ && !sim_->in_gap()) capture(late_ ? covered_exch_ : cross_arrive_);
        if (again_) {
            again_ = false;
            act(cur_group_);
        }
        while (next_T_ < next) {
            if (next_T_ >= next_arrival_ && next_arrival_ <= last_arrival_) arrive(next_T_);
            act(next_T_);
            next_T_ += pc_.step_us;
        }
    }

    bool read_touch() {
        bb_ = sim_->exch_best_bid();
        ba_ = sim_->exch_best_ask();
        return bb_ != kNoBid && ba_ != kNoAsk && bb_ < ba_ && !sim_->in_gap();
    }

    void arrive(Ts T) {
        const std::uint32_t idx = n_parents_++;
        next_arrival_ += pc_.interval_us;
        const bool valid = read_touch();
        if (P_) {  // only after a long gap: the previous parent is still open
            ++R_.not_started;
            return;
        }
        ParentRow r;
        r.idx = idx;
        const bool sell = pc_.alternate ? (idx & 1u) != 0 : (mix64(mix64(pc_.side_seed ^ 0x9A7E17ull) ^ idx) >> 63) != 0;
        r.side = sell ? Side::Ask : Side::Bid;
        r.arrival_ts = T;
        r.cost_bps = std::numeric_limits<double>::quiet_NaN();
        if (valid) {
            r.mid = 0.5 * (static_cast<double>(bb_) + static_cast<double>(ba_));
            r.qty = std::max<Qty>(1, std::llround(pc_.notional / (r.mid * unit_)));
            touch_sum_ += 0.5 * static_cast<double>(sim_->synth().phantom_qty(Side::Bid, bb_) +
                                                    sim_->synth().phantom_qty(Side::Ask, ba_));
            ++n_touch_;
        }
        rows_.push_back(r);
        if (!valid) return;
        P_ = true;
        rem_ = r.qty;
        order_ = 0;
        cancelling_ = crossing_ = captured_ = covered_ = late_ = false;
    }

    // Signal times side: positive = the price is expected to move against the parent.
    bool signal_x(Ts T, double& x) {
        const double s = row().side == Side::Bid ? 1.0 : -1.0;
        if (pol_.signal == ParentSignal::Imbalance) {
            const auto b = static_cast<double>(sim_->synth().phantom_qty(Side::Bid, bb_));
            const auto a = static_cast<double>(sim_->synth().phantom_qty(Side::Ask, ba_));
            x = s * (b - a) / (b + a);
            return true;
        }
        if (pol_.signal == ParentSignal::Forecast && sig_) {
            sig_->advance_to(T);
            if (!sig_->fresh(T, sig_max_age_)) return false;
            if (sig_->feature_ts() + pc_.exec.latency.model_us > T) ++R_.early_signals;
            x = s * sig_->value();
            return true;
        }
        return false;
    }

    void act(Ts T) {
        if (!P_ || crossing_) return;
        ParentRow& r = row();
        if (pol_.cross_at_once) return start_cross(T, CrossReason::Arrival);
        const Ts deadline = r.arrival_ts + pc_.deadline_us;
        if (T + pc_.step_us + round_trip_ > deadline) return start_cross(T, CrossReason::Deadline);
        if (!read_touch()) return;
        ++R_.decisions;
        double x = 0;
        const bool have = signal_x(T, x);
        if (have) ++R_.signal_decisions;
        const bool wait = have && pol_.wait_at > 0 && x <= -pol_.wait_at;
        if (have && pol_.cross_at > 0 && x >= pol_.cross_at) {
            if (pol_.signal == ParentSignal::Forecast) r.cross_signal_ts = sig_->feature_ts();
            return start_cross(T, CrossReason::Signal);
        }
        const bool buy = r.side == Side::Bid;
        if (!wait) {
            const double mid = 0.5 * (static_cast<double>(bb_) + static_cast<double>(ba_));
            if (pol_.give_up_us > 0 && T - r.arrival_ts >= pol_.give_up_us) return start_cross(T, CrossReason::GiveUp);
            if (pol_.stop_bps > 0 && (buy ? mid - r.mid : r.mid - mid) >= pol_.stop_bps * 1e-4 * r.mid)
                return start_cross(T, CrossReason::Stop);
        }
        if (cancelling_) return;  // decide again when the cancel is confirmed
        const Px touch = buy ? bb_ : ba_;
        if (order_ != 0) {
            const Px away = buy ? touch - order_px_ : order_px_ - touch;  // > 0: the touch left us behind
            if (wait || (away > 0 && static_cast<double>(away) > pol_.repeg_bps * 1e-4 * r.mid)) cancel_order(T);
            return;
        }
        if (wait) return;
        const SubmitResult sr = sim_->submit(T, r.side, touch, rem_);
        if (sr.id == 0) return;
        order_ = sr.id;
        order_px_ = touch;
        ++r.orders;
    }

    void cancel_order(Ts T) {
        sim_->cancel(T, order_);
        cancelling_ = true;
        cancel_confirmed_ = T + pc_.exec.latency.cancel_us + pc_.ack_us;
        ++row().cancels;
    }

    void start_cross(Ts T, CrossReason why) {
        Ts send = T;
        if (order_ != 0) {
            if (!cancelling_) cancel_order(T);
            send = std::max(T, cancel_confirmed_);
        }
        crossing_ = true;
        cross_arrive_ = send + pc_.exec.latency.entry_us;
        row().reason = why;
        row().cross_decided_ts = T;
    }

    void take_reports() {
        for (const ExecReport& x : sim_->reports()) {
            if (!P_ || x.id != order_) {
                ++R_.orphan_reports;
                continue;
            }
            ParentRow& r = row();
            if (x.type == ReportType::Fill) {
                r.maker_qty += x.qty;
                r.cash += static_cast<std::int64_t>(x.px) * x.qty;
                r.fees += x.fee;
                rem_ -= x.qty;
                last_fill_exch_ = x.exch_ts;
                if (x.remaining == 0) order_ = 0;
                if (rem_ <= 0) close(true, last_fill_exch_);
                continue;
            }
            order_ = 0;
            cancelling_ = false;
            if (x.type == ReportType::Rejected) ++r.rejects;
            else again_ = true;
            if (x.reason == RejectReason::Gap) r.gap = true;
        }
        if (P_ && crossing_ && captured_ && order_ == 0) settle();
    }

    // Reads the levels a market order for what may be left would take (no state changes).
    void capture(Ts exch) {
        const Px bb = sim_->exch_best_bid(), ba = sim_->exch_best_ask();
        if (bb == kNoBid || ba == kNoAsk) return;
        const Side hit = row().side == Side::Bid ? Side::Ask : Side::Bid;
        Qty rem = rem_;
        n_takes_ = 0;
        sim_->engine().for_each_level(hit, [&](const LevelView& lv) {
            const Qty avail = lv.qty - lv.own_qty;
            if (avail <= 0) return true;
            const Qty q = std::min(rem, avail);
            takes_[static_cast<std::size_t>(n_takes_++)] = {lv.px, q};
            rem -= q;
            return rem > 0 && n_takes_ < static_cast<int>(takes_.size()) - 1;
        });
        short_at_ = rem > 0 ? n_takes_ : -1;
        if (rem > 0) {  // beyond the book: the last level plus the penalty of liquidate()
            const double lp = static_cast<double>(takes_[static_cast<std::size_t>(n_takes_ - 1)].first);
            const double f = pc_.exec.liq_shortfall_penalty_bps * 1e-4;
            const Px pen = hit == Side::Ask ? static_cast<Px>(std::ceil(lp * (1.0 + f)))
                                            : std::max<Px>(1, static_cast<Px>(std::floor(lp * (1.0 - f))));
            takes_[static_cast<std::size_t>(n_takes_++)] = {pen, rem};
        }
        captured_ = true;
        cross_exch_ = exch;
        if (order_ == 0) settle();
    }

    // The old order is closed and the levels are known: trade what is left.
    void settle() {
        ParentRow& r = row();
        for (int k = 0; k < n_takes_ && rem_ > 0; ++k) {
            const auto [px, avail] = takes_[static_cast<std::size_t>(k)];
            const Qty q = std::min(rem_, avail);
            r.fees += sim_->portfolio().on_fill(r.side, px, q, false, pc_.exec.fees);
            r.cash += static_cast<std::int64_t>(px) * q;
            r.taker_qty += q;
            if (k == short_at_) r.shortfall_qty += q;
            rem_ -= q;
        }
        r.gap = r.gap || late_;
        close(rem_ == 0, cross_exch_);
    }

    void close(bool complete, Ts exch) {
        ParentRow& r = row();
        r.complete = complete;
        r.done_ts = exch;
        r.in_time = complete && exch <= r.arrival_ts + pc_.deadline_us;
        if (complete) {
            const double s = r.side == Side::Bid ? 1.0 : -1.0;
            r.cost_bps = (s * (r.avg_px() - r.mid) / r.mid + r.fees / (r.mid * static_cast<double>(r.qty) * unit_)) * 1e4;
        }
        P_ = crossing_ = captured_ = covered_ = late_ = again_ = cancelling_ = false;
    }

    const ParentConfig& pc_;
    const ParentPolicy& pol_;
    const DayScan& scan_;
    SigStream* sig_;
    std::vector<ParentRow>& rows_;
    std::unique_ptr<ExecSim> sim_;
    ParentResult R_;
    double unit_;
    Ts round_trip_ = 0, sig_max_age_ = 0;
    Ts next_T_ = 0, next_arrival_ = 0, last_arrival_ = 0, cur_group_ = 0;
    std::size_t gap_i_ = 0;
    std::uint32_t n_parents_ = 0;
    double touch_sum_ = 0;
    std::uint64_t n_touch_ = 0;
    Px bb_ = kNoBid, ba_ = kNoAsk;
    // current parent
    bool P_ = false, again_ = false;
    Qty rem_ = 0;
    OrderId order_ = 0;  // 0: none in ExecSim
    Px order_px_ = 0;
    bool cancelling_ = false;
    Ts cancel_confirmed_ = 0, last_fill_exch_ = 0;
    // its market order
    bool crossing_ = false, captured_ = false, covered_ = false, late_ = false;
    Ts cross_arrive_ = 0, covered_exch_ = 0, cross_exch_ = 0;
    std::array<std::pair<Px, Qty>, 257> takes_{};
    int n_takes_ = 0, short_at_ = -1;
};

}  // namespace

ParentResult run_parents(const ParentConfig& pc, const EvtHeader& hdr, EventSource& src, const DayScan& scan,
                         SigStream* sig, std::vector<ParentRow>& rows) {
    rows.clear();
    if (scan.n_events == 0) return {};
    ParentRunner run(pc, hdr, scan, sig, rows);
    std::vector<Event> carry;
    carry.reserve(4096);
    src.rewind();
    for_each_trades_first(src, carry, [&](const Event& e) { run.on_event(e); },
                          [&](std::span<const Event> next) { run.look_ahead(next); });
    return run.finish();
}

}  // namespace mmsim
