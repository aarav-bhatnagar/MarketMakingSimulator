#include "mmsim/me_diff.hpp"

#include <memory>

namespace mmsim {

namespace {
struct Snap {
    std::vector<LevelView> levels;
    std::vector<OrderInfo> orders;
};

template <class E>
void snapshot(const E& e, Side s, Snap& out) {
    out.levels.clear();
    out.orders.clear();
    e.for_each_level(s, [&](const LevelView& lv) {
        out.levels.push_back(lv);
        return true;
    });
    for (const LevelView& lv : out.levels)
        e.for_each_order(s, lv.px, [&](const OrderInfo& o) {
            out.orders.push_back(o);
            return true;
        });
}

std::string fmt_level(const LevelView& l) {
    return "{px " + std::to_string(l.px) + " qty " + std::to_string(l.qty) + " own " + std::to_string(l.own_qty) +
           " n " + std::to_string(l.count) + "}";
}
}  // namespace

bool same_engine_state(const MatchingEngine& a, const RefMatchingEngine& b, std::string* why) {
    auto fail = [&](const std::string& m) {
        if (why) *why = m;
        return false;
    };
    if (a.best_bid() != b.best_bid())
        return fail("best_bid " + std::to_string(a.best_bid()) + " vs " + std::to_string(b.best_bid()));
    if (a.best_ask() != b.best_ask())
        return fail("best_ask " + std::to_string(a.best_ask()) + " vs " + std::to_string(b.best_ask()));
    if (a.order_count() != b.order_count())
        return fail("order_count " + std::to_string(a.order_count()) + " vs " + std::to_string(b.order_count()));
    Snap sa, sb;
    for (Side s : {Side::Bid, Side::Ask}) {
        const char* sn = s == Side::Bid ? "bid" : "ask";
        if (a.level_count(s) != b.level_count(s))
            return fail(std::string(sn) + " level_count " + std::to_string(a.level_count(s)) + " vs " +
                        std::to_string(b.level_count(s)));
        snapshot(a, s, sa);
        snapshot(b, s, sb);
        if (sa.levels.size() != sb.levels.size()) return fail(std::string(sn) + " walked level count differs");
        for (std::size_t i = 0; i < sa.levels.size(); ++i)
            if (!(sa.levels[i] == sb.levels[i]))
                return fail(std::string(sn) + " level " + std::to_string(i) + " " + fmt_level(sa.levels[i]) + " vs " +
                            fmt_level(sb.levels[i]));
        if (sa.orders.size() != sb.orders.size()) return fail(std::string(sn) + " walked order count differs");
        for (std::size_t i = 0; i < sa.orders.size(); ++i)
            if (!(sa.orders[i] == sb.orders[i]))
                return fail(std::string(sn) + " order #" + std::to_string(i) + " id " + std::to_string(sa.orders[i].id) +
                            " vs " + std::to_string(sb.orders[i].id));
    }
    return true;
}

DiffResult run_differential(std::span<const MeOp> ops, const MatchingEngine::Config& cfg, std::uint64_t check_every) {
    DiffResult res;
    auto a = std::make_unique<MatchingEngine>(cfg);
    auto b = std::make_unique<RefMatchingEngine>(RefMatchingEngine::Config{cfg.max_orders});
    std::vector<Fill> fa, fb;
    fa.reserve(4096);
    fb.reserve(4096);
    auto ca = [&](const Fill& f) { fa.push_back(f); };
    auto cb = [&](const Fill& f) { fb.push_back(f); };
    std::string why;
    auto diverge = [&](const std::string& m) {
        ++res.divergences;
        if (res.first_error.empty()) res.first_error = "op " + std::to_string(res.ops) + ": " + m;
    };
    for (const MeOp& op : ops) {
        fa.clear();
        fb.clear();
        const ExecResult ra = apply_op(*a, op, ca);
        const ExecResult rb = apply_op(*b, op, cb);
        if (!(ra == rb)) {
            diverge(std::string("result ") + to_string(ra.status) + "/" + std::to_string(ra.filled) + "/" +
                    std::to_string(ra.remaining) + " vs " + to_string(rb.status) + "/" + std::to_string(rb.filled) +
                    "/" + std::to_string(rb.remaining));
            break;
        }
        if (fa != fb) {
            diverge("fills differ (" + std::to_string(fa.size()) + " vs " + std::to_string(fb.size()) + ")");
            break;
        }
        if (ra.status != Status::Ok) ++res.rejects;
        res.fills += fa.size();
        ++res.ops;
        if (a->order_count() > res.max_live) res.max_live = a->order_count();
        if (check_every && res.ops % check_every == 0) {
            ++res.state_checks;
            if (!same_engine_state(*a, *b, &why)) {
                diverge("state: " + why);
                break;
            }
        }
    }
    if (res.divergences == 0) {
        ++res.state_checks;
        if (!same_engine_state(*a, *b, &why)) diverge("final state: " + why);
    }
    res.recenters = a->stats().recenters;
    res.far_levels = a->stats().far_levels;
    return res;
}

}  // namespace mmsim
