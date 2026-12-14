#include "mmsim/synth.hpp"

#include <cmath>
#include <map>
#include <utility>

namespace mmsim {

namespace {
struct Gen {
    const SynthConfig& cfg;
    Rng rng;
    std::vector<Event> out;
    std::map<Px, Qty> bids, asks;
    std::int64_t mid;
    Ts ts;

    explicit Gen(const SynthConfig& c) : cfg(c), rng(c.seed), mid(c.start_px), ts(c.start_ts_us) {}

    Qty rand_qty() { return static_cast<Qty>(1 + rng.below(rng.chance(0.1) ? 5000 : 200)); }

    void push(std::uint8_t type, std::uint8_t side, Px px, Qty q, std::uint8_t flags) {
        Event e{};
        e.local_ts_us = ts;
        e.exch_ts_us = ts - static_cast<Ts>(1000 + rng.below(5000));
        e.qty_lots = q;
        e.price_ticks = px;
        e.type = type;
        e.side = side;
        e.flags = flags;
        out.push_back(e);
    }
    void end_batch(std::size_t first) {
        if (out.size() > first) out.back().flags |= kBatchLast;
        ts += static_cast<Ts>(1 + rng.below(2000));
    }
    std::int64_t near_offset() {
        // geometric-ish distance from the touch
        const double u = rng.uniform();
        return static_cast<std::int64_t>(-cfg.mean_offset * std::log(1.0 - u));
    }
    void book_row(bool bid, Px px, Qty q, std::uint8_t flags = 0) {
        auto& m = bid ? bids : asks;
        if (q == 0)
            m.erase(px);
        else
            m[px] = q;
        push(static_cast<std::uint8_t>(EventType::Book), bid ? 0 : 1, px, q, flags);
    }
    void snapshot(bool initial) {
        const std::size_t first = out.size();
        if (initial) {
            for (int d = 0; d < cfg.snapshot_depth; ++d) {
                if (rng.chance(0.8)) bids[static_cast<Px>(mid - 1 - d)] = rand_qty();
                if (rng.chance(0.8)) asks[static_cast<Px>(mid + 1 + d)] = rand_qty();
            }
        } else {
            // A reconnect: the true book has diverged (drop ~10% of levels, resize some).
            for (auto* m : {&bids, &asks}) {
                for (auto it = m->begin(); it != m->end();) {
                    if (rng.chance(0.1))
                        it = m->erase(it);
                    else {
                        if (rng.chance(0.2)) it->second = rand_qty();
                        ++it;
                    }
                }
            }
        }
        // asks far-to-near then bids near-to-far (exercises snapshot-time recentering)
        for (auto it = asks.rbegin(); it != asks.rend(); ++it)
            push(static_cast<std::uint8_t>(EventType::Book), 1, it->first, it->second, kSnapshot);
        for (auto it = bids.rbegin(); it != bids.rend(); ++it)
            push(static_cast<std::uint8_t>(EventType::Book), 0, it->first, it->second, kSnapshot);
        end_batch(first);
    }
    void uncross() {
        while (!bids.empty() && bids.rbegin()->first >= mid) book_row(true, bids.rbegin()->first, 0);
        while (!asks.empty() && asks.begin()->first <= mid) book_row(false, asks.begin()->first, 0);
    }
    void book_batch() {
        const std::size_t first = out.size();
        if (rng.chance(cfg.p_jump))
            mid += rng.chance(0.5) ? cfg.jump_ticks : -cfg.jump_ticks;
        else if (rng.chance(0.3))
            mid += rng.range(-2, 2);
        if (mid < 10) mid = 10;
        uncross();
        const int k = static_cast<int>(1 + rng.below(8));
        for (int u = 0; u < k; ++u) {
            const bool bid = rng.chance(0.5);
            auto& m = bid ? bids : asks;
            std::int64_t off;
            if (rng.chance(cfg.p_far))
                off = 500 * rng.range(1, cfg.far_offset / 500);  // few distinct far prices
            else
                off = near_offset();
            std::int64_t px64 = bid ? mid - 1 - off : mid + 1 + off;
            if (px64 < 1) px64 = 1;
            const Px px = static_cast<Px>(px64);
            if (rng.chance(cfg.p_delete_missing)) {
                if (m.find(px) == m.end()) {
                    book_row(bid, px, 0);  // delete of a non-existent level
                    continue;
                }
            }
            const bool exists = m.find(px) != m.end();
            if (exists && rng.chance(0.35))
                book_row(bid, px, 0);
            else
                book_row(bid, px, rand_qty());
        }
        end_batch(first);
    }
    void trade_batch() {
        const std::size_t first = out.size();
        const int k = static_cast<int>(1 + rng.below(3));
        for (int u = 0; u < k; ++u) {
            const bool buy = rng.chance(0.5);
            const auto& m = buy ? asks : bids;
            Px px = static_cast<Px>(mid);
            if (!m.empty()) px = buy ? asks.begin()->first : bids.rbegin()->first;
            push(static_cast<std::uint8_t>(EventType::Trade), buy ? 0 : 1, px, static_cast<Qty>(1 + rng.below(50)), 0);
        }
        end_batch(first);
    }
};
}  // namespace

std::vector<Event> make_synthetic_events(const SynthConfig& cfg) {
    Gen g(cfg);
    g.out.reserve(cfg.n_events + 4 * static_cast<std::size_t>(cfg.snapshot_depth) + 64);
    g.snapshot(true);
    while (g.out.size() < cfg.n_events) {
        if (g.rng.chance(cfg.p_reconnect))
            g.snapshot(false);
        else if (g.rng.chance(cfg.p_trade_batch))
            g.trade_batch();
        else
            g.book_batch();
    }
    return std::move(g.out);
}

}  // namespace mmsim
