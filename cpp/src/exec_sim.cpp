#include "mmsim/exec_sim.hpp"

#include <algorithm>
#include <cmath>

namespace mmsim {

const char* to_string(RejectReason r) noexcept {
    switch (r) {
        case RejectReason::None: return "none";
        case RejectReason::PostOnly: return "post_only";
        case RejectReason::InventoryLimit: return "inventory_limit";
        case RejectReason::Gap: return "gap";
        case RejectReason::TableFull: return "table_full";
        case RejectReason::Invalid: return "invalid";
        case RejectReason::UnknownId: return "unknown_id";
        case RejectReason::Liquidating: return "liquidating";
    }
    return "?";
}

const char* to_string(FillSource s) noexcept {
    switch (s) {
        case FillSource::None: return "none";
        case FillSource::Trade: return "trade";
        case FillSource::Cross: return "cross";
        case FillSource::Reflected: return "reflected";
        case FillSource::Liquidation: return "liquidation";
    }
    return "?";
}

void find_reconnect_gaps(std::span<const Event> ev, std::vector<GapRange>& out) {
    out.clear();
    bool seen_book = false, in_snap = false, mid_day = false;
    Ts last_book_ts = 0, last_snap_ts = 0, begin = 0;
    for (const Event& e : ev) {
        if (!e.is_book()) continue;
        if (e.is_snapshot()) {
            if (!in_snap) {
                in_snap = true;
                mid_day = seen_book;
                begin = last_book_ts;
            }
            last_snap_ts = e.local_ts_us;
        } else {
            if (in_snap) {
                in_snap = false;
                if (mid_day) out.push_back(GapRange{begin, last_snap_ts});
            }
            seen_book = true;
            last_book_ts = e.local_ts_us;
        }
    }
    if (in_snap && mid_day) out.push_back(GapRange{begin, last_snap_ts});
}

namespace {
L3SynthConfig synth_cfg(const ExecConfig& c) {
    L3SynthConfig s;
    s.cancel_model = c.cancel_model;
    s.seed = c.seed;
    s.day = c.day;
    return s;
}
constexpr Side opposite(Side s) noexcept { return s == Side::Bid ? Side::Ask : Side::Bid; }
// Is price a at least as aggressive as b for a resting order on side s?
constexpr bool better(Side s, Px a, Px b) noexcept { return s == Side::Bid ? a > b : a < b; }
}  // namespace

ExecSim::ExecSim(const ExecConfig& cfg)
    : cfg_(cfg), eng_(cfg.engine), synth_(eng_, synth_cfg(cfg)), lat_(cfg.latency),
      pf_(cfg.tick_size, cfg.lot_size, cfg.series_reserve) {
    reports_.reserve(4 * kMaxOwn);
    gaps_.reserve(64);
}

void ExecSim::reset_day(std::uint32_t day, std::span<const GapRange> gaps) {
    cfg_.day = day;
    synth_.reset();
    synth_.set_day(day);
    lat_.reset(day);
    pf_.reset();
    st_ = ExecStats{};
    own_.fill(Own{});
    n_live_ = 0;
    recs_.fill(Rec{});
    ghosts_.fill(Ghost{});
    ghost_next_ = 0;
    liquidating_ = false;
    next_own_id_ = 0;  // ids and the jitter sequence restart every day (day-independent draws)
    msg_seq_ = 0;
    reports_.clear();
    gaps_.assign(gaps.begin(), gaps.end());
    gap_i_ = 0;
    in_gap_ = false;
    min_pending_arrive_ = min_zombie_deadline_ = kNever;
    prev_batch_e_ = cur_batch_e_ = 0;
    for (const GapRange& g : gaps_) {
        ++st_.gaps;
        st_.gap_us += g.end_incl - g.begin_excl;
        st_.gap_minutes += static_cast<std::uint64_t>(g.end_incl / 60'000'000 - g.begin_excl / 60'000'000 + 1);
    }
}

// ------------------------------------------------------------------ own-order table
int ExecSim::find_slot(OrderId id) const noexcept {
    for (int i = 0; i < n_live_; ++i)
        if (own_[static_cast<std::size_t>(live_[static_cast<std::size_t>(i)])].id == id) return live_[static_cast<std::size_t>(i)];
    return -1;
}

int ExecSim::alloc_slot() noexcept {
    if (n_live_ >= kMaxOwn) return -1;
    for (int s = 0; s < kMaxOwn; ++s)
        if (own_[static_cast<std::size_t>(s)].st == St::Free) {
            live_[static_cast<std::size_t>(n_live_++)] = s;
            return s;
        }
    return -1;
}

void ExecSim::free_slot(int s) noexcept {
    own_[static_cast<std::size_t>(s)] = Own{};
    int j = 0;
    for (int i = 0; i < n_live_; ++i)
        if (live_[static_cast<std::size_t>(i)] != s) live_[static_cast<std::size_t>(j++)] = live_[static_cast<std::size_t>(i)];
    n_live_ = j;
}

void ExecSim::recompute_bounds() noexcept {
    min_pending_arrive_ = min_zombie_deadline_ = kNever;
    for (int i = 0; i < n_live_; ++i) {
        const Own& o = own_[static_cast<std::size_t>(live_[static_cast<std::size_t>(i)])];
        if (o.st == St::Pending) min_pending_arrive_ = std::min(min_pending_arrive_, o.arrive);
        if (o.st == St::Active && o.cancel_arrive != kNever)
            min_zombie_deadline_ = std::min(min_zombie_deadline_, o.cancel_arrive + cfg_.cancel_hold_us);
    }
}

void ExecSim::add_ghost(const Own& o) noexcept {
    ghosts_[static_cast<std::size_t>(ghost_next_)] = Ghost{o.arrive, o.cancel_arrive, o.px, o.side, true};
    ghost_next_ = (ghost_next_ + 1) % static_cast<int>(ghosts_.size());
}

// A print at p (maker side, exch T) that would have reached a removed order while it
// was still eligible: the order is gone, so the print is dropped for it. Counted once.
void ExecSim::count_dropped(Side maker, Px p, Ts T, Qty q) noexcept {
    for (const Ghost& g : ghosts_) {
        if (!g.valid || g.side != maker || better(maker, p, g.px) || T < g.arrive || T >= g.cancel_arrive) continue;
        ++st_.dropped_prints;
        st_.dropped_print_qty += q;
        return;
    }
}

void ExecSim::report(const Own& o, ReportType t, RejectReason r, FillSource src, Qty qty, double fee) {
    reports_.push_back(ExecReport{o.id, cur_local_, cur_exch_, qty, o.qty, fee, o.px, o.side, t, r, src});
}

Qty ExecSim::working_qty(Side side) const noexcept {
    Qty s = 0;
    for (int i = 0; i < n_live_; ++i) {
        const Own& o = own_[static_cast<std::size_t>(live_[static_cast<std::size_t>(i)])];
        if (o.side == side) s += o.qty;
    }
    return s;
}

// ------------------------------------------------------------------ strategy side
SubmitResult ExecSim::submit(Ts t, Side side, Px px, Qty qty) {
    ++st_.submits;
    SubmitResult r;
    if (liquidating_) {
        r.reason = RejectReason::Liquidating;
        return r;
    }
    if (in_gap_) {
        ++st_.rej_gap;
        r.reason = RejectReason::Gap;
        return r;
    }
    if (qty <= 0 || !valid_px(px)) {
        ++st_.rej_invalid;
        r.reason = RejectReason::Invalid;
        return r;
    }
    const Qty pos = pf_.position();
    const bool over = side == Side::Bid ? pos + working_qty(Side::Bid) + qty > cfg_.q_max
                                        : pos - working_qty(Side::Ask) - qty < -cfg_.q_max;
    if (over) {
        ++st_.rej_inventory;
        r.reason = RejectReason::InventoryLimit;
        return r;
    }
    const int s = alloc_slot();
    if (s < 0) {
        ++st_.rej_full;
        r.reason = RejectReason::TableFull;
        return r;
    }
    Own& o = own_[static_cast<std::size_t>(s)];
    o.id = ++next_own_id_;
    o.arrive = lat_.arrival(t, ++msg_seq_, false);
    o.cancel_arrive = kNever;
    o.qty = qty;
    o.px = px;
    o.side = side;
    o.st = St::Pending;
    ++st_.accepted;
    min_pending_arrive_ = std::min(min_pending_arrive_, o.arrive);
    r.id = o.id;
    r.arrive_exch_ts = o.arrive;
    return r;
}

bool ExecSim::cancel(Ts t, OrderId id) {
    const int s = find_slot(id);
    if (s < 0) return false;
    Own& o = own_[static_cast<std::size_t>(s)];
    if (o.cancel_arrive != kNever) return false;
    ++st_.cancel_requests;
    o.cancel_arrive = lat_.arrival(t, ++msg_seq_, true);
    if (o.st == St::Active) min_zombie_deadline_ = std::min(min_zombie_deadline_, o.cancel_arrive + cfg_.cancel_hold_us);
    return true;
}

void ExecSim::cancel_all(Ts t) {
    for (int i = 0; i < n_live_; ++i) {
        const Own& o = own_[static_cast<std::size_t>(live_[static_cast<std::size_t>(i)])];
        if (o.cancel_arrive == kNever) cancel(t, o.id);
    }
}

// ------------------------------------------------------------------ market side
void ExecSim::enter_gap() {
    in_gap_ = true;
    while (n_live_ > 0) {
        const int s = live_[0];
        Own& o = own_[static_cast<std::size_t>(s)];
        if (o.st == St::Active && eng_.cancel(o.id) != Status::Ok) ++st_.engine_errors;
        report(o, ReportType::Cancelled, RejectReason::Gap, FillSource::None, 0, 0);
        ++st_.gap_cancels;
        free_slot(s);
    }
    recompute_bounds();
}

void ExecSim::expire_zombies(Ts local) {
    if (min_zombie_deadline_ > local) return;
    for (int i = 0; i < n_live_;) {
        const int s = live_[static_cast<std::size_t>(i)];
        Own& o = own_[static_cast<std::size_t>(s)];
        if (o.st == St::Active && o.cancel_arrive != kNever && o.cancel_arrive + cfg_.cancel_hold_us <= local) {
            if (eng_.cancel(o.id) != Status::Ok) ++st_.engine_errors;
            report(o, ReportType::Cancelled, RejectReason::None, FillSource::None, 0, 0);
            ++st_.cancels_done;
            add_ghost(o);
            free_slot(s);
            continue;
        }
        ++i;
    }
    recompute_bounds();
}

void ExecSim::activate(Ts exch) {
    if (min_pending_arrive_ > exch) return;
    for (int i = 0; i < n_live_;) {
        const int s = live_[static_cast<std::size_t>(i)];
        Own& o = own_[static_cast<std::size_t>(s)];
        if (o.st != St::Pending || o.arrive > exch) {
            ++i;
            continue;
        }
        if (o.cancel_arrive <= exch) {  // cancel reached the exchange before any eligible event
            report(o, ReportType::Cancelled, RejectReason::None, FillSource::None, 0, 0);
            ++st_.cancels_done;
            ++st_.cancels_before_arrival;
            add_ghost(o);
            free_slot(s);
            continue;
        }
        const bool cross = o.side == Side::Bid ? o.px >= eng_.best_ask() : o.px <= eng_.best_bid();
        if (cross) {  // post-only (GTX) reject, A1-S3
            ++st_.rej_post_only;
            report(o, ReportType::Rejected, RejectReason::PostOnly, FillSource::None, 0, 0);
            free_slot(s);
            continue;
        }
        const ExecResult r = eng_.add_limit(o.id, o.side, o.px, o.qty, NoFill{}, kOwnerSelf);
        if (r.status != Status::Ok || r.filled != 0) {
            ++st_.engine_errors;
            free_slot(s);
            continue;
        }
        o.st = St::Active;
        o.split_done = false;
        ++st_.activations;
        ++i;
    }
    recompute_bounds();
}

void ExecSim::own_engine_fill(const Fill& f) {
    const int s = find_slot(f.maker_id);
    if (s < 0) {
        ++st_.engine_errors;
        return;
    }
    Own& o = own_[static_cast<std::size_t>(s)];
    if (!eligible(o, cur_exch_)) ++st_.ineligible_fills;
    o.qty = f.maker_remaining;
    const double fee = pf_.on_fill(o.side, f.px, f.qty, true, cfg_.fees);
    ++st_.fills;
    st_.fill_qty += f.qty;
    (cur_source_ == FillSource::Trade ? st_.fill_qty_trade : st_.fill_qty_cross) += f.qty;
    if (o.split_dep) st_.fill_qty_split += f.qty;
    report(o, ReportType::Fill, RejectReason::None, cur_source_, f.qty, fee);
    if (o.qty == 0) free_slot(s);  // no engine call from inside a fill callback
}

void ExecSim::own_manual_fill(int s, Qty q, Px px, FillSource src) {
    Own& o = own_[static_cast<std::size_t>(s)];
    if (q <= 0) return;
    if (q > o.qty) q = o.qty;
    if (q == o.qty) {
        if (eng_.cancel(o.id) != Status::Ok) ++st_.engine_errors;
    } else if (eng_.modify(o.id, o.px, o.qty - q).status != Status::Ok) {
        ++st_.engine_errors;
    }
    o.qty -= q;
    const double fee = pf_.on_fill(o.side, px, q, true, cfg_.fees);
    ++st_.fills;
    st_.fill_qty += q;
    st_.fill_qty_reflected += q;
    if (o.split_dep) st_.fill_qty_split += q;
    report(o, ReportType::Fill, RejectReason::None, src, q, fee);
    if (o.qty == 0) free_slot(s);
}

Qty ExecSim::phantom_ahead(const Own& o) const {
    Qty a = 0;
    eng_.for_each_order(o.side, o.px, [&](const OrderInfo& x) {
        if (x.id == o.id) return false;
        if (x.owner == kOwnerExchange) a += x.qty;
        return true;
    });
    return a;
}

void ExecSim::on_event(const Event& e) {
    reports_.clear();
    cur_local_ = e.local_ts_us;
    cur_exch_ = e.exch_ts_us;
    // Reconnect gaps (A1-S4).
    while (gap_i_ < gaps_.size() && e.local_ts_us > gaps_[gap_i_].end_incl) {
        ++gap_i_;
        in_gap_ = false;
    }
    if (gap_i_ < gaps_.size() && e.local_ts_us > gaps_[gap_i_].begin_excl) {
        if (!in_gap_) enter_gap();
        synth_.on_event(e);
        return;
    }
    in_gap_ = false;
    if (n_live_ > 0) {
        expire_zombies(e.local_ts_us);
        activate(e.exch_ts_us);
    }
    if (e.is_trade())
        on_trade(e);
    else
        on_book(e);
}

void ExecSim::on_trade(const Event& e) {
    auto fw = [this](const Fill& f) {
        if (f.maker_owner != kOwnerExchange) own_engine_fill(f);
    };
    cur_source_ = FillSource::Trade;
    if (e.side > 1 || e.qty_lots <= 0 || !valid_px(e.price_ticks)) {
        synth_.on_event(e, fw);
        return;
    }
    const Side maker = e.side == 0 ? Side::Ask : Side::Bid;
    const Px p = e.price_ticks;
    const Ts T = e.exch_ts_us;
    count_dropped(maker, p, T, e.qty_lots);
    const Ts last_depth = synth_.last_depth_exch_ts(maker, p);
    if (last_depth != 0 && T <= last_depth) {  // already reflected in the depth (A1-B2)
        ++st_.reflected_trades;
        if (n_live_ > 0) on_reflected(e, maker, p, e.qty_lots);
        synth_.apply_trade(e, 0, fw);
        return;
    }
    if (n_live_ == 0) {
        synth_.on_event(e, fw);
        return;
    }
    // Pull out own orders the print could reach but that are not eligible for it; each
    // goes back ahead of its successor (the next order behind it that is not pulled),
    // or ahead of the new head if the print consumed the successor, so the queue
    // position is unchanged by a print that could not touch it.
    std::array<Pulled, kMaxOwn> pulled;
    int np = 0;
    for (int i = 0; i < n_live_; ++i) {
        const int s = live_[static_cast<std::size_t>(i)];
        const Own& o = own_[static_cast<std::size_t>(s)];
        if (o.st != St::Active || o.side != maker || better(maker, p, o.px) || eligible(o, T)) continue;
        pulled[static_cast<std::size_t>(np++)] = Pulled{s, 0};
    }
    if (np == 0) {
        synth_.on_event(e, fw);
        return;
    }
    auto is_pulled = [&](OrderId id) {
        for (int k = 0; k < np; ++k)
            if (own_[static_cast<std::size_t>(pulled[static_cast<std::size_t>(k)].slot)].id == id) return true;
        return false;
    };
    for (int k = 0; k < np; ++k) {
        Pulled& pk = pulled[static_cast<std::size_t>(k)];
        const Own& o = own_[static_cast<std::size_t>(pk.slot)];
        bool after = false;
        eng_.for_each_order(o.side, o.px, [&](const OrderInfo& x) {
            if (!after) {
                after = x.id == o.id;
                return true;
            }
            if (is_pulled(x.id)) return true;
            pk.anchor = x.id;
            return false;
        });
    }
    for (int k = 0; k < np; ++k) {
        const Own& o = own_[static_cast<std::size_t>(pulled[static_cast<std::size_t>(k)].slot)];
        if (eng_.cancel(o.id) != Status::Ok) ++st_.engine_errors;
        ++st_.pullouts;
    }
    synth_.on_event(e, fw);
    for (int k = 0; k < np; ++k) {  // successor gone -> it and everything ahead traded
        Pulled& pk = pulled[static_cast<std::size_t>(k)];
        const Own& o = own_[static_cast<std::size_t>(pk.slot)];
        OrderInfo info{};
        if (pk.anchor != 0 && eng_.get(pk.anchor, info) && info.side == o.side && info.px == o.px) continue;
        pk.anchor = 0;
        eng_.for_each_order(o.side, o.px, [&](const OrderInfo& x) {
            pk.anchor = x.id;
            return false;
        });
    }
    // Re-insert in id order (FIFO order among our orders at one level).
    std::sort(pulled.begin(), pulled.begin() + np, [&](const Pulled& x, const Pulled& y) {
        return own_[static_cast<std::size_t>(x.slot)].id < own_[static_cast<std::size_t>(y.slot)].id;
    });
    for (int k = 0; k < np; ++k) {
        const Pulled& pk = pulled[static_cast<std::size_t>(k)];
        const Own& o = own_[static_cast<std::size_t>(pk.slot)];
        const Status st = pk.anchor != 0 ? eng_.add_before(o.id, pk.anchor, o.qty, kOwnerSelf)
                                         : eng_.add_limit(o.id, o.side, o.px, o.qty, NoFill{}, kOwnerSelf).status;
        if (st != Status::Ok) ++st_.engine_errors;
    }
}

// Already-reflected trade (A1-B2): no phantom volume is consumed again; our queue
// position moves as if the print had consumed the front of the queue.
void ExecSim::on_reflected(const Event& e, Side maker, Px p, Qty t) {
    const Ts T = e.exch_ts_us;
    // 1) trade-through: our eligible orders at strictly better prices fill first.
    std::array<int, kMaxOwn> thr;
    int nt = 0;
    int at_level = 0;
    for (int i = 0; i < n_live_; ++i) {
        const int s = live_[static_cast<std::size_t>(i)];
        const Own& o = own_[static_cast<std::size_t>(s)];
        if (o.st != St::Active || o.side != maker || !eligible(o, T)) continue;
        if (o.px == p)
            ++at_level;
        else if (better(maker, o.px, p))
            thr[static_cast<std::size_t>(nt++)] = s;
    }
    if (nt == 0 && at_level == 0) return;
    std::sort(thr.begin(), thr.begin() + nt, [&](int a, int b) {
        const Own& x = own_[static_cast<std::size_t>(a)];
        const Own& y = own_[static_cast<std::size_t>(b)];
        return x.px != y.px ? better(maker, x.px, y.px) : x.id < y.id;
    });
    Qty rem = t;
    for (int k = 0; k < nt && rem > 0; ++k) {
        const int s = thr[static_cast<std::size_t>(k)];
        const Qty f = std::min(rem, own_[static_cast<std::size_t>(s)].qty);
        own_manual_fill(s, f, own_[static_cast<std::size_t>(s)].px, FillSource::Reflected);
        rem -= f;
    }
    if (rem <= 0 || at_level == 0) return;
    // 2) record path: the covering depth update was a decrease recorded while our order
    //    rested at p. Replace the uniform cancel's ahead share by front consumption.
    //    Records are matched earliest-first among those with exch >= T (a later depth
    //    update at the level does not hide the decrease that reflected the print).
    bool used = false;
    while (rem > 0) {
        Rec* best = nullptr;
        for (Rec& x : recs_)
            if (x.valid && x.side == maker && x.px == p && x.exch >= T && x.d_rem > 0 && (!best || x.exch < best->exch))
                best = &x;
        if (!best) break;
        Rec& r = *best;
        const int s = find_slot(r.own);
        if (s < 0 || own_[static_cast<std::size_t>(s)].st != St::Active || own_[static_cast<std::size_t>(s)].px != p ||
            !eligible(own_[static_cast<std::size_t>(s)], T)) {
            r.valid = false;
            continue;
        }
        used = true;
        ++st_.recon_records_used;
        const Qty x = std::min(rem, r.d_rem);
        const Qty cf = std::min(r.a_before, x);
        const Qty f = std::min(own_[static_cast<std::size_t>(s)].qty, x - cf);
        const Qty c_new = r.c_ahead * (r.d_rem - x) / r.d_rem;
        const Qty desired = std::max<Qty>(0, r.a_before - cf - c_new);
        const Qty now = phantom_ahead(own_[static_cast<std::size_t>(s)]);
        if (now > desired) st_.reflected_rotated_qty += synth_.rotate_front_phantom(maker, p, now - desired);
        r.a_before -= cf;
        r.c_ahead = c_new;
        r.d_rem -= x;
        rem -= x;
        if (f > 0) own_manual_fill(s, f, p, FillSource::Reflected);
    }
    if (rem <= 0) return;
    // A covering decrease exists but its record is gone: the cancel share already
    // applied stands; rotating the full print on top would be optimistic.
    if (!used && synth_.last_decrease_exch_ts(maker, p) >= T) {
        ++st_.reflected_no_record;
        return;
    }
    // 3) virtual FIFO walk over the level: phantom ahead is consumed (rotated to the
    //    back), eligible own orders fill when reached, ineligible ones are skipped.
    std::array<std::pair<int, Qty>, kMaxOwn> fills;
    int nf = 0;
    at_level = 0;
    for (int i = 0; i < n_live_; ++i) {
        const Own& o = own_[static_cast<std::size_t>(live_[static_cast<std::size_t>(i)])];
        if (o.st == St::Active && o.side == maker && o.px == p && eligible(o, T)) ++at_level;
    }
    if (at_level == 0) return;
    Qty rotate = 0;  // phantom consumed by the walk: all of it lies ahead of an order of ours
    eng_.for_each_order(maker, p, [&](const OrderInfo& x) {
        if (x.owner == kOwnerExchange) {
            const Qty c = std::min(rem, x.qty);
            rotate += c;
            rem -= c;
            return rem > 0;
        }
        const int s = find_slot(x.id);
        if (s < 0 || !eligible(own_[static_cast<std::size_t>(s)], T)) return true;  // skipped
        const Qty f = std::min(rem, x.qty);
        if (f > 0) fills[static_cast<std::size_t>(nf++)] = {s, f};
        rem -= f;
        return rem > 0 && --at_level > 0;  // stop after our last eligible order
    });
    if (rotate > 0) st_.reflected_rotated_qty += synth_.rotate_front_phantom(maker, p, rotate);
    for (int k = 0; k < nf; ++k) {
        const auto [s, f] = fills[static_cast<std::size_t>(k)];
        own_manual_fill(s, f, p, FillSource::Reflected);
    }
}

void ExecSim::on_book(const Event& e) {
    auto fw = [this](const Fill& f) {
        if (f.maker_owner != kOwnerExchange) own_engine_fill(f);
    };
    cur_source_ = FillSource::Cross;
    const Ts E = e.exch_ts_us;
    if (E != cur_batch_e_) {
        prev_batch_e_ = cur_batch_e_;
        cur_batch_e_ = E;
    }
    if (n_live_ == 0 || e.side > 1 || e.qty_lots < 0 || !valid_px(e.price_ticks)) {
        synth_.on_event(e, fw);
        return;
    }
    const Side s = static_cast<Side>(e.side);
    const Px px = e.price_ticks;
    const Qty X = e.qty_lots;
    const Qty V = synth_.phantom_qty(s, px);
    // 1) ineligible own orders that a phantom add on the other side would cross.
    if (X > V) {
        const Side o = opposite(s);
        for (int i = 0; i < n_live_;) {
            const int sl = live_[static_cast<std::size_t>(i)];
            Own& w = own_[static_cast<std::size_t>(sl)];
            const bool crossed = w.side == o && (o == Side::Bid ? w.px >= px : w.px <= px);
            if (w.st != St::Active || !crossed || eligible(w, E)) {
                ++i;
                continue;
            }
            if (eng_.cancel(w.id) != Status::Ok) ++st_.engine_errors;
            if (E < w.arrive) {  // not yet at the exchange: re-check post-only on arrival
                w.st = St::Pending;
                ++st_.cross_requeues;
                ++i;
            } else {  // cancel already arrived: done
                report(w, ReportType::Cancelled, RejectReason::None, FillSource::None, 0, 0);
                ++st_.cross_finalised;
                ++st_.cancels_done;
                free_slot(sl);
            }
        }
        recompute_bounds();
    }
    // 2) time-weighted split of an increase at our level (A1-B3), one placement per order.
    std::array<std::pair<OrderId, Qty>, kMaxOwn> want;
    int nw = 0;
    int rec_slot = -1;
    for (int i = 0; i < n_live_; ++i) {
        const int sl = live_[static_cast<std::size_t>(i)];
        Own& w = own_[static_cast<std::size_t>(sl)];
        if (w.st != St::Active || w.side != s || w.px != px) continue;
        if (rec_slot < 0 && eligible(w, E)) rec_slot = sl;
        if (w.split_done) continue;
        // fraction of this batch's window (prev_batch_e_, E] that elapsed before arrival
        Ts num = 0, den = 1;
        if (E < w.arrive) {
            num = den = 1;  // the whole update happened before we arrived
        } else {
            w.split_done = true;
            if (prev_batch_e_ > 0 && w.arrive > prev_batch_e_ && E > prev_batch_e_) {
                num = w.arrive - prev_batch_e_;
                den = E - prev_batch_e_;
                if (cfg_.split_model == SplitModel::Pessimistic) num = den;
            }
        }
        if (X > V && num > 0) {
            const Qty inc = X - V;
            const Qty ahead = num == den ? inc : static_cast<Qty>((static_cast<double>(inc) * static_cast<double>(num)) / static_cast<double>(den));
            if (ahead > 0) {
                want[static_cast<std::size_t>(nw++)] = {w.id, ahead};
                w.split_dep = true;
                ++st_.splits;
                st_.split_inc_qty += inc;
                st_.split_ahead_qty += ahead;
            }
        }
    }
    // FIFO among our orders at one level = id order. Cumulative ahead c_k = max(a_1..a_k);
    // c_k - c_{k-1} goes directly ahead of order k.
    std::array<Placement, kMaxOwn> pls;
    int np = 0;
    if (nw > 1)
        std::sort(want.begin(), want.begin() + nw, [](const auto& a, const auto& b) { return a.first < b.first; });
    Qty cum = 0;
    for (int k = 0; k < nw; ++k) {
        const auto [id, a] = want[static_cast<std::size_t>(k)];
        if (a <= cum) continue;
        pls[static_cast<std::size_t>(np++)] = Placement{id, a - cum};
        cum = a;
    }
    // 3) decrease at a level where our order rests: record the ahead/behind split of the
    //    cancel so a later already-reflected trade can be re-attributed (A1-B2).
    Qty a_before = -1;
    if (X < V && rec_slot >= 0) a_before = phantom_ahead(own_[static_cast<std::size_t>(rec_slot)]);
    const OrderId rec_id = rec_slot >= 0 ? own_[static_cast<std::size_t>(rec_slot)].id : 0;
    synth_.apply_book(e, std::span<const Placement>(pls.data(), static_cast<std::size_t>(np)), fw);
    if (a_before >= 0) {
        const int sl = find_slot(rec_id);
        if (sl >= 0) {
            const Qty a_after = phantom_ahead(own_[static_cast<std::size_t>(sl)]);
            // One record per decrease. Free slots: invalid, consumed, older than
            // rec_horizon_us of exchange time, or whose order is no longer resting at the
            // record's level. Otherwise evict the oldest (counted: rec_overflow).
            Rec* r = nullptr;
            for (Rec& x : recs_) {
                if (x.valid && x.d_rem > 0 && x.exch + cfg_.rec_horizon_us >= E) {
                    const int xs = find_slot(x.own);
                    if (xs >= 0 && own_[static_cast<std::size_t>(xs)].st == St::Active &&
                        own_[static_cast<std::size_t>(xs)].px == x.px && own_[static_cast<std::size_t>(xs)].side == x.side)
                        continue;
                }
                r = &x;
                break;
            }
            if (!r) {
                r = &recs_[0];
                for (Rec& x : recs_)
                    if (x.exch < r->exch) r = &x;
                ++st_.rec_overflow;
            }
            *r = Rec{rec_id, E, a_before, a_before - a_after, V - X, px, s, true};
        }
    }
}

void ExecSim::begin_liquidation(Ts local_ts) {
    if (liquidating_) return;
    liquidating_ = true;
    cancel_all(local_ts);
}

void ExecSim::liquidate(Ts local_ts) {
    reports_.clear();
    begin_liquidation(local_ts);
    cur_local_ = local_ts;
    cur_source_ = FillSource::Liquidation;
    while (n_live_ > 0) {
        const int s = live_[0];
        Own& o = own_[static_cast<std::size_t>(s)];
        if (o.st == St::Active && eng_.cancel(o.id) != Status::Ok) ++st_.engine_errors;
        report(o, ReportType::Cancelled, RejectReason::None, FillSource::None, 0, 0);
        ++st_.cancels_done;
        free_slot(s);
    }
    recompute_bounds();
    const Qty q = pf_.position();
    if (q == 0) return;
    const Px bb = exch_best_bid(), ba = exch_best_ask();
    if (bb == kNoBid || ba == kNoAsk) {
        ++st_.engine_errors;
        return;
    }
    const double mid = 0.5 * (static_cast<double>(bb) + static_cast<double>(ba));
    const Side hit = q > 0 ? Side::Bid : Side::Ask;     // book side we trade against
    const Side ours = q > 0 ? Side::Ask : Side::Bid;    // our taker side (sell / buy)
    Qty rem = q > 0 ? q : -q;
    Px last = hit == Side::Bid ? bb : ba;
    const double unit = cfg_.tick_size * cfg_.lot_size;
    std::array<std::pair<Px, Qty>, 257> takes;  // <= 256 levels + the shortfall
    int nt = 0;
    eng_.for_each_level(hit, [&](const LevelView& lv) {
        const Qty avail = lv.qty - lv.own_qty;
        if (avail <= 0) return true;
        const Qty x = std::min(rem, avail);
        takes[static_cast<std::size_t>(nt++)] = {lv.px, x};
        last = lv.px;
        rem -= x;
        return rem > 0 && nt < static_cast<int>(takes.size()) - 1;
    });
    if (rem > 0) {  // beyond the walked levels: worst price seen, plus a penalty
        st_.liq_shortfall_qty += rem;
        const double f = cfg_.liq_shortfall_penalty_bps * 1e-4;
        const double lp = static_cast<double>(last);
        Px pen = hit == Side::Bid ? static_cast<Px>(std::floor(lp * (1.0 - f))) : static_cast<Px>(std::ceil(lp * (1.0 + f)));
        if (pen < 1) pen = 1;
        st_.liq_penalty += std::fabs(lp - static_cast<double>(pen)) * static_cast<double>(rem) * unit;
        takes[static_cast<std::size_t>(nt++)] = {pen, rem};
    }
    for (int k = 0; k < nt; ++k) {
        const auto [px, x] = takes[static_cast<std::size_t>(k)];
        const double fee = pf_.on_fill(ours, px, x, false, cfg_.fees);
        st_.liq_qty += x;
        st_.liq_fees += fee;
        st_.liq_cost += (q > 0 ? mid - static_cast<double>(px) : static_cast<double>(px) - mid) * static_cast<double>(x) * unit;
        reports_.push_back(ExecReport{0, local_ts, cur_exch_, x, 0, fee, px, ours, ReportType::Fill, RejectReason::None,
                                      FillSource::Liquidation});
    }
}

Px ExecSim::exch_best_bid() const {
    Px b = kNoBid;
    eng_.for_each_level(Side::Bid, [&](const LevelView& lv) {
        if (lv.qty > lv.own_qty) {
            b = lv.px;
            return false;
        }
        return true;
    });
    return b;
}

Px ExecSim::exch_best_ask() const {
    Px a = kNoAsk;
    eng_.for_each_level(Side::Ask, [&](const LevelView& lv) {
        if (lv.qty > lv.own_qty) {
            a = lv.px;
            return false;
        }
        return true;
    });
    return a;
}

bool ExecSim::consistent() const {
    Qty own_total = 0;
    for (int i = 0; i < n_live_; ++i) {
        const Own& o = own_[static_cast<std::size_t>(live_[static_cast<std::size_t>(i)])];
        if (o.st != St::Active) continue;
        OrderInfo info{};
        if (!eng_.get(o.id, info) || info.qty != o.qty || info.px != o.px || info.side != o.side || info.owner != kOwnerSelf)
            return false;
        own_total += o.qty;
    }
    // every own order in the engine belongs to an active slot
    Qty eng_own = 0;
    for (Side sd : {Side::Bid, Side::Ask})
        eng_.for_each_level(sd, [&](const LevelView& lv) {
            eng_own += lv.own_qty;
            return true;
        });
    return eng_own == own_total;
}

}  // namespace mmsim
