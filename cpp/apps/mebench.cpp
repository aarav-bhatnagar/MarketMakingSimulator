// mebench: matching-engine benchmarks (SPEC §4.1, §4.2) and the long differential run.
//
//   mebench [files...] [--synthetic N] [--max-events N] [--runs R] [--warmup W]
//           [--window W] [--model uniform|back|front] [--no-v0] [--no-check]
//   mebench --diff N        long randomized differential test (N ops, optimised vs v0)
//
// (a) synthetic flow: make_flow(), N ops (default 2M).
// (b) real L3 flow: each .evt file is streamed (one at a time) through l3_synth driving
//     the optimised engine; the issued engine ops are recorded (first --max-events
//     events, default 30M) and the recorded op stream is replayed on both engines.
//     l3_synth reconciliation stats are printed, and v0 vs optimised are checked for
//     identical results/fills/final state on the real flow.
// Throughput: orders(ops)/s over the whole op stream, W warm-up + R timed runs, median.
// Latency: per-op __rdtsc (lfence-serialised), TSC calibrated against steady_clock,
// median empty-timer overhead subtracted; p50/p99/p99.9 in ns per op class
// (add = resting add, cancel, modify = no-fill modify, match = any op that filled);
// the reported percentile is the median over the R runs.
#include <intrin.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "app_util.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/l3_synth.hpp"
#include "mmsim/matching_engine.hpp"
#include "mmsim/me_diff.hpp"
#include "mmsim/me_flow.hpp"

using namespace mmsim;
using Clock = std::chrono::steady_clock;

namespace {
volatile std::int64_t g_sink = 0;
double g_ns_per_tick = 0;
double g_overhead_ticks = 0;

inline std::uint64_t tsc_begin() {
    _mm_lfence();
    const std::uint64_t t = __rdtsc();
    _mm_lfence();
    return t;
}
inline std::uint64_t tsc_end() {
    unsigned aux;
    const std::uint64_t t = __rdtscp(&aux);
    _mm_lfence();
    return t;
}

void calibrate() {
    const auto c0 = Clock::now();
    const std::uint64_t t0 = __rdtsc();
    while (Clock::now() - c0 < std::chrono::milliseconds(300)) {
    }
    const std::uint64_t t1 = __rdtsc();
    const double ns = std::chrono::duration<double, std::nano>(Clock::now() - c0).count();
    g_ns_per_tick = ns / static_cast<double>(t1 - t0);
    std::vector<double> v(1'000'000);
    for (double& x : v) {
        const std::uint64_t a = tsc_begin();
        const std::uint64_t b = tsc_end();
        x = static_cast<double>(b - a);
    }
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
    g_overhead_ticks = v[v.size() / 2];
    std::printf("TSC: %.3f GHz, empty-timer overhead %.0f ticks (%.1f ns) subtracted\n", 1.0 / g_ns_per_tick,
                g_overhead_ticks, g_overhead_ticks * g_ns_per_tick);
}

enum Cls { kAdd = 0, kCancel, kModify, kMatch, kNumCls };
const char* kClsName[kNumCls] = {"add", "cancel", "modify", "match"};

struct Pcts {
    double p50 = 0, p99 = 0, p999 = 0;
    std::size_t n = 0;
};
Pcts percentiles(std::vector<float>& v) {
    Pcts p;
    p.n = v.size();
    if (v.empty()) return p;
    auto at = [&](double q) {
        const std::size_t k = std::min(v.size() - 1, static_cast<std::size_t>(q * static_cast<double>(v.size())));
        std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
        return static_cast<double>(v[k]);
    };
    p.p50 = at(0.50);
    p.p99 = at(0.99);
    p.p999 = at(0.999);
    return p;
}

struct EngineResult {
    std::string name;
    std::vector<double> secs;
    std::vector<Pcts> lat[kNumCls];
};

template <class E>
double run_throughput(E& e, const std::vector<MeOp>& ops) {
    e.clear();
    std::int64_t sink = 0;
    auto cb = [&sink](const Fill& f) { sink += f.qty; };
    const auto t0 = Clock::now();
    for (const MeOp& op : ops) sink += apply_op(e, op, cb).filled;
    const double s = std::chrono::duration<double>(Clock::now() - t0).count();
    g_sink = g_sink + sink + e.best_bid();
    return s;
}

template <class E>
void run_latency(E& e, const std::vector<MeOp>& ops, std::vector<float> (&samples)[kNumCls]) {
    e.clear();
    for (auto& s : samples) s.clear();
    std::int64_t sink = 0;
    auto cb = [&sink](const Fill& f) { sink += f.qty; };
    for (const MeOp& op : ops) {
        const std::uint64_t a = tsc_begin();
        const ExecResult r = apply_op(e, op, cb);
        const std::uint64_t b = tsc_end();
        if (r.status != Status::Ok) continue;
        int c;
        if (r.filled > 0)
            c = kMatch;
        else if (op.type == OpType::Add || op.type == OpType::AddBefore)
            c = kAdd;
        else if (op.type == OpType::Cancel)
            c = kCancel;
        else if (op.type == OpType::Modify)
            c = kModify;
        else
            c = kMatch;  // market/IOC that found nothing
        const double ns = (static_cast<double>(b - a) - g_overhead_ticks) * g_ns_per_tick;
        samples[c].push_back(static_cast<float>(ns < 0 ? 0 : ns));
    }
    g_sink = g_sink + sink;
}

template <class E>
EngineResult bench_engine(const char* name, E& e, const std::vector<MeOp>& ops, int warmup, int runs) {
    EngineResult res;
    res.name = name;
    for (int i = 0; i < warmup; ++i) run_throughput(e, ops);
    for (int i = 0; i < runs; ++i) res.secs.push_back(run_throughput(e, ops));
    std::vector<float> samples[kNumCls];
    for (auto& s : samples) s.reserve(ops.size() / 2);
    for (int i = 0; i < runs; ++i) {
        run_latency(e, ops, samples);
        for (int c = 0; c < kNumCls; ++c) res.lat[c].push_back(percentiles(samples[c]));
    }
    return res;
}

void report(const char* flow, std::size_t nops, const std::vector<EngineResult>& rs) {
    std::printf("\n== %s: %zu ops ==\n", flow, nops);
    std::printf("%-10s %12s %10s %10s |", "engine", "Mops/s", "min s", "max s");
    for (int c = 0; c < kNumCls; ++c) std::printf(" %-6s p50/p99/p99.9 ns (n)      |", kClsName[c]);
    std::printf("\n");
    for (const EngineResult& r : rs) {
        const double med = app::median(r.secs);
        std::printf("%-10s %12.2f %10.3f %10.3f |", r.name.c_str(), static_cast<double>(nops) / med / 1e6,
                    *std::min_element(r.secs.begin(), r.secs.end()), *std::max_element(r.secs.begin(), r.secs.end()));
        for (int c = 0; c < kNumCls; ++c) {
            std::vector<double> a, b, d;
            for (const Pcts& p : r.lat[c]) {
                a.push_back(p.p50);
                b.push_back(p.p99);
                d.push_back(p.p999);
            }
            std::printf(" %6.0f/%6.0f/%7.0f (%9zu) |", app::median(a), app::median(b), app::median(d),
                        r.lat[c].empty() ? std::size_t{0} : r.lat[c][0].n);
        }
        std::printf("\n");
    }
    std::fflush(stdout);
}

void bench_flow(const char* flow, const std::vector<MeOp>& ops, const MatchingEngine::Config& cfg, bool v0, int warmup,
                int runs) {
    std::vector<EngineResult> rs;
    {
        auto e = std::make_unique<MatchingEngine>(cfg);
        rs.push_back(bench_engine("optimised", *e, ops, warmup, runs));
    }
    if (v0) {
        auto e = std::make_unique<RefMatchingEngine>(RefMatchingEngine::Config{cfg.max_orders});
        rs.push_back(bench_engine("v0", *e, ops, warmup, runs));
    }
    report(flow, ops.size(), rs);
}

int long_diff(std::uint64_t n) {
    std::uint64_t done = 0, fills = 0, checks = 0, div = 0, rec = 0, far = 0, rej = 0;
    const auto t0 = Clock::now();
    for (std::uint64_t seed = 1000; done < n; ++seed) {
        FlowConfig fc;
        fc.seed = seed;
        fc.n_ops = static_cast<std::size_t>(std::min<std::uint64_t>(2'000'000, n - done));
        MatchingEngine::Config ec;
        ec.max_orders = 1 << 18;
        switch (seed % 3) {
            case 0: fc.p_invalid = 0.01; break;
            case 1:
                fc.p_far = 0.02;
                fc.far_offset = 20'000;
                fc.p_jump = 1e-4;
                fc.jump_ticks = 5'000;
                ec.window_ticks = 4096;
                break;
            default:
                fc.p_invalid = 0.05;
                fc.target_live = 2'000;
                ec.max_orders = 1024;
                ec.window_ticks = 1 << 14;
                break;
        }
        const auto ops = make_flow(fc);
        const DiffResult r = run_differential(ops, ec, 50'000);
        done += r.ops;
        fills += r.fills;
        checks += r.state_checks;
        div += r.divergences;
        rec += r.recenters;
        far += r.far_levels;
        rej += r.rejects;
        if (r.divergences) {
            std::printf("DIVERGENCE (seed %llu): %s\n", static_cast<unsigned long long>(seed), r.first_error.c_str());
            break;
        }
    }
    std::printf("differential: %llu ops, %llu fills, %llu rejects, %llu full-state checks, %llu recenters, "
                "%llu far levels, divergences %llu (%.1f s)\n",
                static_cast<unsigned long long>(done), static_cast<unsigned long long>(fills),
                static_cast<unsigned long long>(rej), static_cast<unsigned long long>(checks),
                static_cast<unsigned long long>(rec), static_cast<unsigned long long>(far),
                static_cast<unsigned long long>(div), std::chrono::duration<double>(Clock::now() - t0).count());
    return div ? 1 : 0;
}

void print_synth(const L3SynthStats& s, std::size_t ops, double secs, const MatchingEngine& e) {
    auto u = [](std::uint64_t x) { return static_cast<unsigned long long>(x); };
    auto q = [](Qty x) { return static_cast<long long>(x); };
    std::printf("l3_synth: %llu book + %llu trade events -> %zu engine ops in %.2f s (%.2f M events/s)\n",
                u(s.book_events), u(s.trade_events), ops, secs,
                static_cast<double>(s.book_events + s.trade_events) / secs / 1e6);
    std::printf("  phantom adds %llu, full cancels %llu, partial cancels %llu, uniform picks %llu, max live orders %zu, "
                "engine recenters %llu, far levels %llu\n",
                u(s.phantom_adds), u(s.cancels_full), u(s.cancels_partial), u(s.uniform_picks), s.max_live_orders,
                u(e.stats().recenters), u(e.stats().far_levels));
    std::printf("  trades: qty %lld, filled %lld, unfilled %lld (%llu prints), through better levels %lld\n",
                q(s.trade_qty), q(s.trade_filled_qty), q(s.trade_unfilled_qty), u(s.trades_unfilled),
                q(s.trade_through_qty));
    std::printf("  uncross purges %llu levels / %lld qty; snapshot blocks %llu, levels cleared %llu\n",
                u(s.uncross_levels), q(s.uncross_qty), u(s.snapshot_blocks), u(s.snapshot_levels_cleared));
    const std::uint64_t rc = s.recon_exact + s.recon_readd + s.recon_extra_cancel;
    std::printf("  first L2 update after fills: %llu (exact %.1f%%, re-add %.1f%% / %lld qty, extra cancel %.1f%% / %lld qty)\n",
                u(rc), rc ? 100.0 * static_cast<double>(s.recon_exact) / static_cast<double>(rc) : 0.0,
                rc ? 100.0 * static_cast<double>(s.recon_readd) / static_cast<double>(rc) : 0.0, q(s.recon_readd_qty),
                rc ? 100.0 * static_cast<double>(s.recon_extra_cancel) / static_cast<double>(rc) : 0.0,
                q(s.recon_extra_cancel_qty));
    std::printf("  decrease-before-trade (maker-level decrease with exch_ts >= trade exch_ts arrived first): %llu of "
                "%llu trades at known levels (%.1f%%), qty %lld (%.1f%% of trade qty)\n",
                u(s.dec_before_trade), u(s.trades_at_known_level),
                s.trades_at_known_level ? 100.0 * static_cast<double>(s.dec_before_trade) / static_cast<double>(s.trades_at_known_level) : 0.0,
                q(s.dec_before_trade_qty),
                s.trade_qty ? 100.0 * static_cast<double>(s.dec_before_trade_qty) / static_cast<double>(s.trade_qty) : 0.0);
    std::printf("  drift at batch ends: %llu batch ends, with drift %llu (%.1f%%), mean drift %.1f lots, max %lld lots / "
                "%llu levels; UNEXPLAINED %llu batch ends (max %lld); engine errors %llu, V mismatches %llu\n",
                u(s.batch_ends), u(s.batch_ends_drift),
                s.batch_ends ? 100.0 * static_cast<double>(s.batch_ends_drift) / static_cast<double>(s.batch_ends) : 0.0,
                s.batch_ends_drift ? s.sum_drift_qty / static_cast<double>(s.batch_ends_drift) : 0.0, q(s.max_drift_qty),
                u(s.max_drift_levels), u(s.batch_ends_unexplained), q(s.max_unexplained_qty), u(s.engine_errors),
                u(s.v_mismatch));
}
}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> inputs;
    std::size_t synthetic = 2'000'000;
    std::uint64_t max_events = 30'000'000, diff = 0;
    int runs = 5, warmup = 1;
    MatchingEngine::Config cfg;
    cfg.max_orders = std::size_t{1} << 22;
    CancelModel model = CancelModel::Uniform;
    bool v0 = true, check = true;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto need = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--synthetic") synthetic = static_cast<std::size_t>(app::parse_ll(need(), a.c_str()));
        else if (a == "--max-events") max_events = static_cast<std::uint64_t>(app::parse_ll(need(), a.c_str()));
        else if (a == "--runs") runs = static_cast<int>(app::parse_ll(need(), a.c_str()));
        else if (a == "--warmup") warmup = static_cast<int>(app::parse_ll(need(), a.c_str()));
        else if (a == "--window") cfg.window_ticks = static_cast<int>(app::parse_ll(need(), a.c_str()));
        else if (a == "--diff") diff = static_cast<std::uint64_t>(app::parse_ll(need(), a.c_str()));
        else if (a == "--no-v0") v0 = false;
        else if (a == "--no-check") check = false;
        else if (a == "--model") {
            if (!parse_cancel_model(need(), model)) {
                std::fprintf(stderr, "bad --model\n");
                return 2;
            }
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "unknown option %s (see source header)\n", a.c_str());
            return 2;
        } else inputs.push_back(a);
    }
    if (diff) return long_diff(diff);
    if (runs < 1) runs = 1;
    calibrate();
    std::printf("config: window %d ticks, max_orders %zu, warm-up %d + %d timed runs (median), cancel model %s\n",
                cfg.window_ticks, cfg.max_orders, warmup, runs, to_string(model));

    if (synthetic) {
        FlowConfig fc;
        fc.n_ops = synthetic;
        const auto ops = make_flow(fc);
        bench_flow("synthetic flow (make_flow seed 1)", ops, cfg, v0, warmup, runs);
    }

    const auto paths = app::expand_inputs(inputs);
    EventReader reader;
    for (const auto& path : paths) {
        if (!reader.open(path)) {
            std::fprintf(stderr, "mebench: %s\n", reader.error().c_str());
            return 2;
        }
        std::vector<MeOp> ops;
        ops.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(max_events, reader.header().n_events)) * 11 / 10);
        auto eng = std::make_unique<MatchingEngine>(cfg);
        L3SynthConfig sc;
        sc.cancel_model = model;
        sc.day = reader.header().date;
        L3Synth<MatchingEngine> synth(*eng, sc);
        synth.set_recorder(&ops);
        std::uint64_t n = 0;
        const auto t0 = Clock::now();
        for (auto c = reader.next_chunk(); !c.empty() && n < max_events; c = reader.next_chunk()) {
            const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(c.size(), max_events - n));
            for (std::size_t k = 0; k < take; ++k) synth.on_event(c[k]);
            n += take;
        }
        synth.finish();
        const double secs = std::chrono::duration<double>(Clock::now() - t0).count();
        std::printf("\n%s: %.*s %u, first %llu events\n", path.c_str(), static_cast<int>(reader.symbol().size()),
                    reader.symbol().data(), reader.header().date, static_cast<unsigned long long>(n));
        reader.close();
        print_synth(synth.stats(), ops.size(), secs, *eng);
        eng.reset();
        if (check && v0) {
            const DiffResult r = run_differential(ops, cfg, 0);
            std::printf("  v0 vs optimised on this real flow: %llu ops, %llu fills, divergences %llu %s\n",
                        static_cast<unsigned long long>(r.ops), static_cast<unsigned long long>(r.fills),
                        static_cast<unsigned long long>(r.divergences), r.first_error.c_str());
        }
        const std::string name = "real L3 flow " + path;
        bench_flow(name.c_str(), ops, cfg, v0, warmup, runs);
    }
    return 0;
}
