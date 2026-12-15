#pragma once
// Search for the fill-matched control arm (SPEC §8, A1-B6): the extra half-spread at which
// plain AS gets about the same number of maker fills as the ML arm. Standard C++ only; the
// caller supplies run(extra) -> fill count (one whole-day simulation per call).
//
// Fills should fall as the quotes widen, so the target is bracketed by doubling and then
// bisected. The search stops at the first count within tolerance. Only a Matched result is
// a valid control; every other status must be reported as a failure.
#include <algorithm>
#include <cstdint>
#include <vector>

namespace mmsim {

enum class FillMatchStatus : std::uint8_t {
    Matched = 0,
    AsAtOrBelowTarget,  // unwidened AS already has <= target fills: widening cannot match
    Capped,             // still above the target at max_extra
    NonMonotone,        // no match, and fills did not fall monotonically with the widening
    IterLimit,          // no match within max_iter bisection steps
};

[[nodiscard]] constexpr const char* to_string(FillMatchStatus s) noexcept {
    switch (s) {
        case FillMatchStatus::Matched: return "matched";
        case FillMatchStatus::AsAtOrBelowTarget: return "as_at_or_below_target";
        case FillMatchStatus::Capped: return "capped";
        case FillMatchStatus::NonMonotone: return "non_monotone";
        case FillMatchStatus::IterLimit: return "iter_limit";
    }
    return "?";
}

struct FillMatchConfig {
    std::uint64_t target = 0;
    double tolerance = 0.01;  // matched when |fills - target| <= max(1, tolerance * target)
    double start_extra = 0.0, max_extra = 4096.0;
    int max_iter = 12;        // bisection steps after the bracket
};

struct FillMatchEval {
    double extra;
    std::uint64_t fills;
};

struct FillMatchResult {
    FillMatchStatus status = FillMatchStatus::IterLimit;
    double extra = 0;         // closest evaluation
    std::uint64_t fills = 0;  // its fill count
    std::uint64_t allowed_diff = 0;
    bool monotone = true;
    std::vector<FillMatchEval> evals;  // in run order
    [[nodiscard]] bool matched() const noexcept { return status == FillMatchStatus::Matched; }
};

template <class Run>
[[nodiscard]] FillMatchResult match_fills(const FillMatchConfig& c, Run&& run) {
    FillMatchResult r;
    r.allowed_diff = std::max<std::uint64_t>(1, static_cast<std::uint64_t>(c.tolerance * static_cast<double>(c.target)));
    const auto dist = [&](std::uint64_t f) { return f > c.target ? f - c.target : c.target - f; };
    const auto eval = [&](double x) {
        const std::uint64_t f = run(x);
        if (r.evals.empty() || dist(f) < dist(r.fills)) {
            r.extra = x;
            r.fills = f;
        }
        r.evals.push_back({x, f});
        return f;
    };
    const auto finish = [&](FillMatchStatus s) {
        auto v = r.evals;
        std::sort(v.begin(), v.end(), [](const FillMatchEval& a, const FillMatchEval& b) { return a.extra < b.extra; });
        for (std::size_t i = 1; i < v.size(); ++i)
            if (v[i].fills > v[i - 1].fills) r.monotone = false;
        r.status = s != FillMatchStatus::Matched && !r.monotone ? FillMatchStatus::NonMonotone : s;
        return r;
    };

    double lo = c.start_extra, hi = lo, step = 1.0;
    std::uint64_t f = eval(lo);
    if (f <= c.target) return finish(FillMatchStatus::AsAtOrBelowTarget);
    if (dist(f) <= r.allowed_diff) return finish(FillMatchStatus::Matched);
    for (;;) {  // f(lo) > target
        if (lo >= c.max_extra) return finish(FillMatchStatus::Capped);
        hi = std::min(lo + step, c.max_extra);
        step *= 2;
        f = eval(hi);
        if (dist(f) <= r.allowed_diff) return finish(FillMatchStatus::Matched);
        if (f < c.target) break;
        lo = hi;
    }
    for (int it = 0; it < c.max_iter; ++it) {
        const double m = 0.5 * (lo + hi);
        f = eval(m);
        if (dist(f) <= r.allowed_diff) return finish(FillMatchStatus::Matched);
        (f > c.target ? lo : hi) = m;
    }
    return finish(FillMatchStatus::IterLimit);
}

}  // namespace mmsim
