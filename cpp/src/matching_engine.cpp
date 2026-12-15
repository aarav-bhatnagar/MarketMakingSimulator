#include "mmsim/matching_engine.hpp"

namespace mmsim {

const char* to_string(Status s) noexcept {
    switch (s) {
        case Status::Ok: return "Ok";
        case Status::UnknownId: return "UnknownId";
        case Status::DuplicateId: return "DuplicateId";
        case Status::InvalidQty: return "InvalidQty";
        case Status::InvalidPrice: return "InvalidPrice";
        case Status::PoolFull: return "PoolFull";
    }
    return "?";
}

// ----------------------------------------------------------------- MatchingEngine
namespace {
int round_window(int w) noexcept {
    constexpr int kUnit = 4096;
    if (w < kUnit) w = kUnit;
    if (w > (1 << 28)) w = 1 << 28;
    return (w + kUnit - 1) / kUnit * kUnit;
}
std::size_t clamp_orders(std::size_t n) noexcept {
    if (n < 1) n = 1;
    if (n > 0xFFFFFFF0u) n = 0xFFFFFFF0u;
    return n;
}
}  // namespace

MatchingEngine::MatchingEngine(const Config& cfg)
    : w_(round_window(cfg.window_ticks)),
      margin_(w_ / 8),
      pool_(clamp_orders(cfg.max_orders)),
      ids_(clamp_orders(cfg.max_registered ? cfg.max_registered : cfg.max_orders)) {
    for (Book* b : {&bid_, &ask_}) {
        b->lv.assign(static_cast<std::size_t>(w_), kEmptyQueue);
        b->bits.init(w_);
        b->far.reserve(cfg.far_reserve);
        b->count = 0;
    }
    bid_.best = -1;
    ask_.best = w_;
    scratch_.reserve(cfg.far_reserve);
}

void MatchingEngine::clear() noexcept {
    for (Book* b : {&bid_, &ask_}) {
        b->bits.for_each_set([&](int i) { b->lv[static_cast<std::size_t>(i)] = kEmptyQueue; });
        b->bits.reset_all();
        b->far.clear();
        b->count = 0;
    }
    bid_.best = -1;
    ask_.best = w_;
    pool_.reset();
    ids_.clear();
    base_valid_ = false;
    dirty_ = false;
}

std::uint32_t MatchingEngine::level_order_count(Side side, Px px) const noexcept {
    const Queue* q = find_queue(side, px);
    return q ? q->count : 0u;
}
std::size_t MatchingEngine::level_count(Side side) const noexcept {
    const Book& b = book(side);
    return static_cast<std::size_t>(b.count) + b.far.size();
}

bool MatchingEngine::get(OrderId id, OrderInfo& out) const noexcept {
    const std::uint32_t n = ids_.find(id);
    if (n == IdMap::kEmpty) return false;
    out = info(pool_[n]);
    return true;
}

MatchingEngine::Queue* MatchingEngine::far_get_or_create(Book& b, Px px) noexcept {
    auto it = std::lower_bound(b.far.begin(), b.far.end(), px, [](const FarLevel& a, Px p) { return a.px < p; });
    if (it != b.far.end() && it->px == px) return &it->q;
    ++stats_.far_levels;
    it = b.far.insert(it, FarLevel{px, kEmptyQueue});  // allocates only beyond far_reserve
    return &it->q;
}

void MatchingEngine::maybe_recenter() noexcept {
    dirty_ = false;
    if (!base_valid_) return;
    const int lo = margin_, hi = w_ - margin_;
    const bool bid_ok = (bid_.best < 0 && bid_.far.empty()) ||
                        (bid_.best >= lo && bid_.best < hi &&
                         (bid_.far.empty() || static_cast<std::int64_t>(bid_.far.back().px) < base_));
    const bool ask_ok = (ask_.best >= w_ && ask_.far.empty()) ||
                        (ask_.best >= lo && ask_.best < hi &&
                         (ask_.far.empty() || static_cast<std::int64_t>(ask_.far.front().px) >= base_ + w_));
    if (bid_ok && ask_ok) return;
    const Px b = best_bid(), a = best_ask();
    std::int64_t center;
    if (b != kNoBid && a != kNoAsk)
        center = (static_cast<std::int64_t>(b) + static_cast<std::int64_t>(a)) / 2;
    else if (b != kNoBid)
        center = b;
    else if (a != kNoAsk)
        center = a;
    else
        return;
    const std::int64_t nb = center - w_ / 2;
    const std::int64_t d = nb > base_ ? nb - base_ : base_ - nb;
    if (d < margin_ / 2) return;  // hysteresis (e.g. spread wider than the inner window)
    recenter_to(nb);
}

void MatchingEngine::rebuild_side(Book& b, bool is_bid, std::int64_t new_base) noexcept {
    scratch_.clear();
    std::size_t j = 0;
    const std::size_t f = b.far.size();
    while (j < f && static_cast<std::int64_t>(b.far[j].px) < base_) scratch_.push_back(b.far[j++]);
    b.bits.for_each_set([&](int i) {
        scratch_.push_back(FarLevel{static_cast<Px>(base_ + i), b.lv[static_cast<std::size_t>(i)]});
        b.lv[static_cast<std::size_t>(i)] = kEmptyQueue;
    });
    while (j < f) scratch_.push_back(b.far[j++]);
    b.bits.reset_all();
    b.far.clear();
    b.count = 0;
    for (const FarLevel& fl : scratch_) {
        const std::int64_t i = static_cast<std::int64_t>(fl.px) - new_base;
        if (static_cast<std::uint64_t>(i) < static_cast<std::uint64_t>(w_)) {
            b.lv[static_cast<std::size_t>(i)] = fl.q;
            b.bits.set(static_cast<int>(i));
            ++b.count;
        } else {
            b.far.push_back(fl);  // ascending order preserved
        }
    }
    b.best = is_bid ? b.bits.highest_at_or_below(w_ - 1) : b.bits.lowest_at_or_above(0);
}

void MatchingEngine::recenter_to(std::int64_t new_base) noexcept {
    rebuild_side(bid_, true, new_base);
    rebuild_side(ask_, false, new_base);
    base_ = new_base;
    ++stats_.recenters;
}

}  // namespace mmsim
