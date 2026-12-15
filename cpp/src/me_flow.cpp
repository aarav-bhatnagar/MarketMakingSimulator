#include "mmsim/me_flow.hpp"

#include <cmath>
#include <utility>

#include "mmsim/synth.hpp"  // Rng

namespace mmsim {

namespace {
struct Tracked {
    OrderId id;
    Px px;
    Qty qty;
    Side side;
};

struct FlowGen {
    const FlowConfig& c;
    Rng rng;
    std::vector<MeOp> out;
    std::vector<Tracked> live;
    std::int64_t mid;
    OrderId next_id = 1;
    double cum_add, cum_cancel, cum_modify, cum_market, total;

    explicit FlowGen(const FlowConfig& cfg) : c(cfg), rng(cfg.seed), mid(cfg.start_px) {
        cum_add = c.w_add;
        cum_cancel = cum_add + c.w_cancel;
        cum_modify = cum_cancel + c.w_modify;
        cum_market = cum_modify + c.w_market;
        total = cum_market + c.w_ioc;
    }

    Qty rand_qty() { return static_cast<Qty>(1 + rng.below(rng.chance(0.1) ? 1000 : 100)); }
    std::int64_t offset() { return static_cast<std::int64_t>(-c.mean_offset * std::log(1.0 - rng.uniform())); }
    Px clamp_px(std::int64_t p) const {
        if (p < 1) p = 1;
        if (p > 2'000'000'000) p = 2'000'000'000;
        return static_cast<Px>(p);
    }
    Side rand_side() { return rng.chance(0.5) ? Side::Bid : Side::Ask; }

    void push(OpType t, OrderId id, Side s, Px px, Qty q, std::uint8_t owner = 0) {
        out.push_back(MeOp{id, q, 0, px, t, s, owner, 0});
    }

    // Passive or aggressive price for a new order on side s.
    Px price_for(Side s) {
        if (c.p_far > 0 && rng.chance(c.p_far)) {
            const std::int64_t d = rng.range(1, c.far_offset);
            return clamp_px(s == Side::Bid ? mid - d : mid + d);
        }
        if (rng.chance(c.p_cross)) {  // through the opposite side
            const std::int64_t d = rng.range(0, 6);
            return clamp_px(s == Side::Bid ? mid + d : mid - d);
        }
        const std::int64_t d = 1 + offset();
        return clamp_px(s == Side::Bid ? mid - d : mid + d);
    }

    void invalid_op() {
        switch (rng.below(5)) {
            case 0: push(OpType::Add, next_id++, rand_side(), clamp_px(mid), -static_cast<Qty>(rng.below(3))); break;
            case 1: push(OpType::Add, next_id++, rand_side(), static_cast<Px>(-static_cast<Px>(rng.below(3))), 5); break;
            case 2:  // duplicate of a tracked (possibly live) id
                if (!live.empty()) {
                    const Tracked& t = live[rng.below(live.size())];
                    push(OpType::Add, t.id, t.side, t.px, 5);
                    break;
                }
                [[fallthrough]];
            case 3: push(OpType::Cancel, (OrderId{1} << 60) + rng.below(1000), Side::Bid, 0, 0); break;
            default: push(OpType::Modify, (OrderId{1} << 60) + rng.below(1000), Side::Bid, clamp_px(mid), 1); break;
        }
    }

    void step() {
        if (rng.chance(c.p_mid_step)) mid += rng.chance(0.5) ? 1 : -1;
        if (c.p_jump > 0 && rng.chance(c.p_jump)) mid += rng.chance(0.5) ? c.jump_ticks : -c.jump_ticks;
        if (mid < 100'000) mid = 100'000;
        if (c.p_invalid > 0 && rng.chance(c.p_invalid)) {
            invalid_op();
            return;
        }
        double u = rng.uniform() * total;
        // Bias toward cancels when too many IDs are tracked (keeps the book bounded).
        if (live.size() > c.target_live && u < cum_add && rng.chance(0.5)) u = cum_add;
        if (u < cum_add || live.empty()) {
            const Side s = rand_side();
            const Px px = price_for(s);
            const Qty q = rand_qty();
            const std::uint8_t owner = rng.chance(c.p_own) ? kOwnerSelf : kOwnerExchange;
            const OrderId id = next_id++;
            push(OpType::Add, id, s, px, q, owner);
            live.push_back(Tracked{id, px, q, s});
        } else if (u < cum_cancel) {
            const std::size_t k = rng.below(live.size());
            push(OpType::Cancel, live[k].id, live[k].side, 0, 0);
            live[k] = live.back();
            live.pop_back();
        } else if (u < cum_modify) {
            Tracked& t = live[rng.below(live.size())];
            if (rng.chance(0.5)) {  // reduce in place (keeps priority if the order still has >= qty)
                t.qty = static_cast<Qty>(1 + rng.below(static_cast<std::uint64_t>(t.qty)));
            } else if (rng.chance(0.5)) {  // reprice
                t.px = price_for(t.side);
            } else {  // increase
                t.qty += rand_qty();
            }
            push(OpType::Modify, t.id, t.side, t.px, t.qty);
        } else if (u < cum_market) {
            push(OpType::Market, next_id++, rand_side(), 0, rand_qty() * 2);
        } else {
            const Side s = rand_side();
            const std::int64_t d = rng.range(0, 10);
            push(OpType::Ioc, next_id++, s, clamp_px(s == Side::Bid ? mid + d : mid - d), rand_qty());
        }
    }
};
}  // namespace

std::vector<MeOp> make_flow(const FlowConfig& cfg) {
    FlowGen g(cfg);
    g.out.reserve(cfg.n_ops);
    while (g.out.size() < cfg.n_ops) g.step();
    return std::move(g.out);
}

}  // namespace mmsim
