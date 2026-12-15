// Google Benchmark microbenchmarks for the matching engines (optimised vs v0).
//   bin\release\gbench_me.exe [--benchmark_repetitions=5 --benchmark_report_aggregates_only=true]
#include <benchmark/benchmark.h>

#include <memory>
#include <vector>

#include "mmsim/matching_engine.hpp"
#include "mmsim/me_flow.hpp"

using namespace mmsim;

namespace {
template <class E>
std::unique_ptr<E> make();
template <>
std::unique_ptr<MatchingEngine> make<MatchingEngine>() {
    MatchingEngine::Config c;
    c.max_orders = 1 << 20;
    return std::make_unique<MatchingEngine>(c);
}
template <>
std::unique_ptr<RefMatchingEngine> make<RefMatchingEngine>() {
    return std::make_unique<RefMatchingEngine>();
}

// Book with `depth` levels per side of `per` orders, around 1'000'000.
template <class E>
void seed_book(E& e, OrderId& id, int depth, int per) {
    for (int l = 1; l <= depth; ++l)
        for (int k = 0; k < per; ++k) {
            e.add_limit(id++, Side::Bid, 1'000'000 - l, 10);
            e.add_limit(id++, Side::Ask, 1'000'000 + l, 10);
        }
}

// Resting add + cancel of the same order into a populated book.
template <class E>
void BM_AddCancel(benchmark::State& st) {
    auto e = make<E>();
    OrderId id = 1;
    seed_book(*e, id, 100, 10);
    std::int64_t i = 0;
    for (auto _ : st) {
        const Px px = static_cast<Px>(1'000'000 - 1 - (i++ & 63));
        benchmark::DoNotOptimize(e->add_limit(id, Side::Bid, px, 5));
        benchmark::DoNotOptimize(e->cancel(id));
        ++id;
    }
    st.SetItemsProcessed(st.iterations() * 2);
}

// Aggressive limit that fully fills one maker, then the maker is replenished.
template <class E>
void BM_AggressiveMatch(benchmark::State& st) {
    auto e = make<E>();
    OrderId id = 1;
    seed_book(*e, id, 100, 10);
    for (auto _ : st) {
        benchmark::DoNotOptimize(e->add_limit(id++, Side::Bid, 1'000'001, 10));  // eats the head maker
        e->add_limit(id++, Side::Ask, 1'000'001, 10);                             // replenish at the back
    }
    st.SetItemsProcessed(st.iterations() * 2);
}

// Priority-keeping modify (reduce) then priority-losing modify (increase).
template <class E>
void BM_Modify(benchmark::State& st) {
    auto e = make<E>();
    OrderId id = 1;
    seed_book(*e, id, 100, 10);
    const OrderId target = 501;
    Qty q = 10;
    for (auto _ : st) {
        benchmark::DoNotOptimize(e->modify(target, e->best_bid() - 5, q - 1));
        benchmark::DoNotOptimize(e->modify(target, e->best_bid() - 5, q));
    }
    st.SetItemsProcessed(st.iterations() * 2);
}

// Full synthetic flow replay (1M ops per iteration).
template <class E>
void BM_SyntheticFlow(benchmark::State& st) {
    FlowConfig fc;
    fc.n_ops = 1'000'000;
    const auto ops = make_flow(fc);
    auto e = make<E>();
    for (auto _ : st) {
        st.PauseTiming();
        e->clear();
        st.ResumeTiming();
        std::int64_t s = 0;
        for (const MeOp& op : ops) s += apply_op(*e, op).filled;
        benchmark::DoNotOptimize(s);
    }
    st.SetItemsProcessed(st.iterations() * static_cast<std::int64_t>(ops.size()));
}
}  // namespace

BENCHMARK(BM_AddCancel<MatchingEngine>);
BENCHMARK(BM_AddCancel<RefMatchingEngine>);
BENCHMARK(BM_AggressiveMatch<MatchingEngine>);
BENCHMARK(BM_AggressiveMatch<RefMatchingEngine>);
BENCHMARK(BM_Modify<MatchingEngine>);
BENCHMARK(BM_Modify<RefMatchingEngine>);
BENCHMARK(BM_SyntheticFlow<MatchingEngine>)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_SyntheticFlow<RefMatchingEngine>)->Unit(benchmark::kMillisecond);
BENCHMARK_MAIN();
