// validate: replays .evt files through OrderBook and the naive RefBook and compares them.
//
//   validate [files|dirs|globs...] [--sample N] [--depth D] [--window W] [--max-report K]
//   Default input: data/bin/*.evt
//
// At every batch end (flag kBatchLast; with --sample N, every N-th batch end) compares
// best bid/ask, level counts and the top-D levels (price and qty) of both sides.
// Also reports per file: crossed books at book-batch ends (and crossed episodes),
// snapshot blocks, deletes of non-existent levels, recenters, far-store updates,
// invalid rows, non-monotonic local timestamps and snapshot blocks whose rows span
// several local timestamps.
// Exit code: 0 = all match, 1 = any OrderBook/RefBook mismatch, 2 = usage or I/O error.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "app_util.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/order_book.hpp"

using namespace mmsim;

namespace {
struct Counters {
    std::uint64_t events = 0, book = 0, trades = 0, batch_ends = 0, book_batch_ends = 0, compared = 0;
    std::uint64_t mismatches = 0, crossed_batch_ends = 0, crossed_episodes = 0, locked_batch_ends = 0;
    std::uint64_t one_sided_batch_ends = 0, snapshot_blocks = 0, snapshot_rows = 0, snapshot_ts_changes = 0;
    std::uint64_t deletes_missing = 0, recenters = 0, far_updates = 0, invalid = 0, ts_backwards = 0;
    std::int64_t max_cross_ticks = 0;

    void add(const Counters& o) {
        events += o.events; book += o.book; trades += o.trades; batch_ends += o.batch_ends;
        book_batch_ends += o.book_batch_ends; compared += o.compared; mismatches += o.mismatches;
        crossed_batch_ends += o.crossed_batch_ends; crossed_episodes += o.crossed_episodes;
        locked_batch_ends += o.locked_batch_ends; one_sided_batch_ends += o.one_sided_batch_ends;
        snapshot_blocks += o.snapshot_blocks; snapshot_rows += o.snapshot_rows;
        snapshot_ts_changes += o.snapshot_ts_changes; deletes_missing += o.deletes_missing;
        recenters += o.recenters; far_updates += o.far_updates; invalid += o.invalid;
        ts_backwards += o.ts_backwards; max_cross_ticks = std::max(max_cross_ticks, o.max_cross_ticks);
    }
};

void print_counters(const char* label, const Counters& c) {
    auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    std::printf("%s\n", label);
    std::printf("  events %llu (book %llu, trade %llu), batch ends %llu (book %llu), compared %llu\n", u(c.events),
                u(c.book), u(c.trades), u(c.batch_ends), u(c.book_batch_ends), u(c.compared));
    std::printf("  MISMATCHES %llu\n", u(c.mismatches));
    std::printf("  crossed at book-batch ends %llu (of which locked bid==ask %llu), crossed episodes %llu, "
                "max cross %lld ticks, one-sided %llu\n",
                u(c.crossed_batch_ends), u(c.locked_batch_ends), u(c.crossed_episodes),
                static_cast<long long>(c.max_cross_ticks), u(c.one_sided_batch_ends));
    std::printf("  snapshot blocks %llu (rows %llu, blocks spanning >1 local_ts: %llu)\n", u(c.snapshot_blocks),
                u(c.snapshot_rows), u(c.snapshot_ts_changes));
    std::printf("  deletes of non-existent levels %llu, invalid rows %llu, local_ts going backwards %llu\n",
                u(c.deletes_missing), u(c.invalid), u(c.ts_backwards));
    std::printf("  recenters %llu, far-store updates %llu\n", u(c.recenters), u(c.far_updates));
}

std::string fmt_levels(const Level* l, int n) {
    std::string s;
    char buf[64];
    for (int i = 0; i < n; ++i) {
        std::snprintf(buf, sizeof buf, "%s%d@%lld", i ? " " : "", l[i].px, static_cast<long long>(l[i].qty));
        s += buf;
    }
    return s;
}
}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> inputs;
    long long sample = 1, max_report = 10;
    int depth = 10, window = OrderBook::kDefaultWindow;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto need = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--sample") sample = app::parse_ll(need(), "--sample");
        else if (a == "--depth") depth = static_cast<int>(app::parse_ll(need(), "--depth"));
        else if (a == "--window") window = static_cast<int>(app::parse_ll(need(), "--window"));
        else if (a == "--max-report") max_report = app::parse_ll(need(), "--max-report");
        else if (a == "--help") {
            std::printf("usage: validate [files|dirs|globs...] [--sample N] [--depth D] [--window W] "
                        "[--max-report K]\n");
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        } else inputs.push_back(a);
    }
    if (inputs.empty()) inputs.push_back("data/bin/*.evt");
    if (sample < 1) sample = 1;
    if (depth < 1) depth = 1;
    const auto paths = app::expand_inputs(inputs);
    if (paths.empty()) {
        std::fprintf(stderr, "validate: no input files\n");
        return 2;
    }

    std::vector<Level> oa(static_cast<std::size_t>(depth)), ra(static_cast<std::size_t>(depth));
    Counters total;
    bool io_error = false;
    OrderBook ob(window);
    EventReader reader;
    for (const auto& path : paths) {
        if (!reader.open(path)) {
            std::fprintf(stderr, "validate: %s\n", reader.error().c_str());
            io_error = true;
            continue;
        }
        const std::string sym(reader.symbol());
        const unsigned date = reader.header().date;
        ob.reset();
        RefBook rb;
        Counters c;
        long long reported = 0;
        std::uint64_t batch_idx = 0;
        Ts last_ts = 0, snap_ts = 0;
        bool have_ts = false, was_crossed = false;
        for (auto chunk = reader.next_chunk(); !chunk.empty(); chunk = reader.next_chunk()) {
            for (const Event& e : chunk) {
                ++c.events;
                if (have_ts && e.local_ts_us < last_ts) ++c.ts_backwards;
                last_ts = e.local_ts_us;
                have_ts = true;
                if (e.is_book() && e.is_snapshot()) {
                    if (ob.in_snapshot() && e.local_ts_us != snap_ts) ++c.snapshot_ts_changes;
                    snap_ts = e.local_ts_us;
                }
                ob.apply(e);
                rb.apply(e);
                if (!e.is_batch_last()) continue;
                ++c.batch_ends;
                if (e.is_book()) {
                    ++c.book_batch_ends;
                    const Px b = ob.best_bid(), a = ob.best_ask();
                    const bool crossed = ob.crossed();
                    if (b == kNoBid || a == kNoAsk) ++c.one_sided_batch_ends;
                    if (crossed) {
                        ++c.crossed_batch_ends;
                        if (b == a) ++c.locked_batch_ends;
                        c.max_cross_ticks = std::max<std::int64_t>(c.max_cross_ticks, std::int64_t{b} - a);
                        if (!was_crossed) ++c.crossed_episodes;
                    }
                    was_crossed = crossed;
                }
                if (batch_idx++ % static_cast<std::uint64_t>(sample) != 0) continue;
                ++c.compared;
                bool ok = ob.best_bid() == rb.best_bid() && ob.best_ask() == rb.best_ask() &&
                          ob.level_count(Side::Bid) == rb.level_count(Side::Bid) &&
                          ob.level_count(Side::Ask) == rb.level_count(Side::Ask) && ob.crossed() == rb.crossed();
                for (Side s : {Side::Bid, Side::Ask}) {
                    const int no = ob.levels(s, depth, oa.data());
                    const int nr = rb.levels(s, depth, ra.data());
                    ok = ok && no == nr && std::equal(oa.begin(), oa.begin() + no, ra.begin());
                    if (!ok && reported < max_report) {
                        std::printf("MISMATCH %s ts=%lld side=%s\n  ob: %s\n  rb: %s\n", path.c_str(),
                                    static_cast<long long>(e.local_ts_us), s == Side::Bid ? "bid" : "ask",
                                    fmt_levels(oa.data(), no).c_str(), fmt_levels(ra.data(), nr).c_str());
                        ++reported;
                    }
                }
                if (!ok) ++c.mismatches;
            }
        }
        if (!reader.error().empty()) {
            std::fprintf(stderr, "validate: %s: %s\n", path.c_str(), reader.error().c_str());
            io_error = true;
        }
        const BookStats& st = ob.stats();
        c.book = st.book_events;
        c.trades = st.trade_events;
        c.snapshot_blocks = st.snapshot_blocks;
        c.snapshot_rows = st.snapshot_rows;
        c.deletes_missing = st.deletes_missing;
        c.recenters = st.recenters;
        c.far_updates = st.far_updates;
        c.invalid = st.invalid_events;
        const BookStats& rs = rb.stats();
        if (rs.deletes_missing != st.deletes_missing || rs.snapshot_blocks != st.snapshot_blocks ||
            rs.invalid_events != st.invalid_events) {
            std::printf("MISMATCH %s: stats differ (deletes_missing %llu vs %llu)\n", path.c_str(),
                        static_cast<unsigned long long>(st.deletes_missing),
                        static_cast<unsigned long long>(rs.deletes_missing));
            ++c.mismatches;
        }
        const std::string label = path + "  [" + sym + " " + std::to_string(date) + "]";
        print_counters(label.c_str(), c);
        std::fflush(stdout);
        total.add(c);
    }
    if (paths.size() > 1) print_counters("TOTAL", total);
    std::printf("%s\n", total.mismatches == 0 ? "RESULT: OK (OrderBook == RefBook at every compared batch end)"
                                              : "RESULT: FAIL (OrderBook/RefBook mismatch)");
    if (total.mismatches) return 1;
    return io_error ? 2 : 0;
}
