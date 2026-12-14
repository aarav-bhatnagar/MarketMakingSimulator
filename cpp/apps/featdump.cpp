// featdump: computes the feature matrix of one .evt symbol-day on a fixed local-time grid.
//
//   featdump <in.evt> <out_prefix> [--grid-ms 100] [--rv-half-life-s 30] [--quiet]
//
// Writes <out_prefix>.npy (float64, shape (n_samples, n_cols), C order) and
// <out_prefix>.json (sidecar: symbol, date, tick/lot size, grid, columns, warm-up end, notes).
// Feature definitions: cpp/include/mmsim/features.hpp and SPEC §6.1.
// Exit code: 0 ok, 1 data/I-O error, 2 usage.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app_util.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/features.hpp"
#include "mmsim/npy.hpp"
#include "mmsim/version.hpp"

using namespace mmsim;
using Clock = std::chrono::steady_clock;

namespace {
constexpr const char* kNotes =
    "Rows at t = k*grid_ms of local time (UTC-aligned), state after all events with local_ts <= t. "
    "valid = both book sides non-empty and best_bid < best_ask; mid is NaN when a side is empty. "
    "Book features (obi_*, microprice_minus_mid_ticks, spread_ticks) are NaN when a side is empty. "
    "obi_n = (bid_n - ask_n)/(bid_n + ask_n) over the best n levels (lots). "
    "microprice_minus_mid_ticks = (ask-bid)*(qb-qa)/(2*(qa+qb)). "
    "ofi_W: Cont-Kukanov-Stoikov L1 order-flow imbalance evaluated at every book batch end "
    "(e = [b'>=b]qb' - [b'<=b]qb - [a'<=a]qa' + [a'>=a]qa), summed over batch ends with local_ts in (t-W, t] "
    "and divided by the mean L1 depth (qb'+qa')/2 over those batch ends (scale-free); 0 if none. "
    "tfi_W = (buy - sell aggressor lots)/(buy + sell) over trades in (t-W, t]; 0 if no trades. "
    "trade_count_W / trade_vol_W are totals (trades, lots) over (t-W, t]. "
    "rv_ewma = sqrt(debiased EWMA of squared grid-step mid log-returns * 1000/grid_ms), i.e. per-sqrt-second "
    "vol, half-life rv_half_life_s; updated only when consecutive samples are valid; NaN before the first update. "
    "ret_W = log(mid_t / mid_{t-W}) from grid samples; NaN unless both samples are valid. "
    "tod_* use seconds since UTC midnight / 86400. "
    "Trades before the first book snapshot are ignored. At the start of every snapshot block ALL windowed state "
    "is cleared (OFI and trade-flow windows, OFI baseline, mid history for ret_*, rv_ewma), so nothing mixes the "
    "pre-gap book with the new snapshot; windows refill from post-reset events (see reset_refill_end_ts_us). "
    "gaps_us: one [start,end] per mid-day snapshot block, start = last non-snapshot book row before the block, "
    "end = last row of the block. Rows with start < ts < end have valid = 0; this mask is applied OFFLINE after "
    "the pass (it needs the later snapshot), so it is a data-hygiene flag, not a real-time feature. Drop labels "
    "whose (T, T+h] intersects a gap. "
    "warmup_end_ts_us = first snapshot local_ts + 30 s (longest lookback), rounded up to the grid; rows before "
    "it have partially filled windows. This is NOT the 30-min strategy warm-up of SPEC §7.";
}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> pos;
    FeatureConfig cfg;
    bool quiet = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto need = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--grid-ms") cfg.grid_ms = static_cast<int>(app::parse_ll(need(), "--grid-ms"));
        else if (a == "--rv-half-life-s") cfg.rv_half_life_s = app::parse_double(need(), "--rv-half-life-s");
        else if (a == "--quiet") quiet = true;
        else if (a == "--help" || a == "-h") {
            std::printf("usage: featdump <in.evt> <out_prefix> [--grid-ms 100] [--rv-half-life-s 30] [--quiet]\n");
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        } else pos.push_back(a);
    }
    if (pos.size() != 2) {
        std::fprintf(stderr, "usage: featdump <in.evt> <out_prefix> [--grid-ms 100] [--rv-half-life-s 30]\n");
        return 2;
    }
    const std::string in_path = pos[0], prefix = pos[1];

    const auto t0 = Clock::now();
    EventReader reader;
    if (!reader.open(in_path)) {
        std::fprintf(stderr, "featdump: %s\n", reader.error().c_str());
        return 1;
    }
    const EvtHeader& h = reader.header();
    cfg.tick_size = h.tick_size;
    if (const auto why = FeatureEngine::check_config(cfg); !why.empty()) {
        std::fprintf(stderr, "featdump: bad config: %.*s\n", static_cast<int>(why.size()), why.data());
        return 2;
    }

    FeatureEngine fe(cfg);
    std::vector<double> rows;
    rows.reserve(static_cast<std::size_t>(86'400'000 / cfg.grid_ms + 16) * kNumCols);
    auto sink = [&rows](const double* r) { rows.insert(rows.end(), r, r + kNumCols); };
    for (auto chunk = reader.next_chunk(); !chunk.empty(); chunk = reader.next_chunk()) fe.process(chunk, sink);
    if (!reader.error().empty()) {
        std::fprintf(stderr, "featdump: %s: %s\n", in_path.c_str(), reader.error().c_str());
        return 1;
    }
    fe.finish(sink);
    // Offline post-pass (A1-S4): rows strictly inside a reconnect gap get valid = 0.
    fe.apply_gap_mask(rows);
    const auto t1 = Clock::now();

    const std::uint64_t n = rows.size() / kNumCols;
    const FeatureStats& st = fe.stats();
    if (st.ts_backwards != 0 || st.samples_mid_batch != 0) {
        std::fprintf(stderr, "featdump: %s: input order violated (ts_backwards %llu, samples_mid_batch %llu)\n",
                     in_path.c_str(), static_cast<unsigned long long>(st.ts_backwards),
                     static_cast<unsigned long long>(st.samples_mid_batch));
        return 1;
    }

    namespace fs = std::filesystem;
    const fs::path out_dir = fs::path(prefix).parent_path();
    std::error_code ec;
    if (!out_dir.empty()) fs::create_directories(out_dir, ec);
    const std::string npy_path = prefix + ".npy", json_path = prefix + ".json";
    if (!write_npy_f8(npy_path + ".tmp", rows.data(), n, kNumCols)) {
        std::fprintf(stderr, "featdump: cannot write %s\n", npy_path.c_str());
        return 1;
    }
    fs::rename(npy_path + ".tmp", npy_path, ec);
    if (ec) {
        std::fprintf(stderr, "featdump: rename to %s failed: %s\n", npy_path.c_str(), ec.message().c_str());
        return 1;
    }
    const auto t2 = Clock::now();

    std::string symbol(reader.symbol());
    nlohmann::ordered_json j;
    j["symbol"] = symbol;
    j["date"] = h.date;
    j["tick_size"] = h.tick_size;
    j["lot_size"] = h.lot_size;
    j["grid_ms"] = cfg.grid_ms;
    j["n_samples"] = n;
    j["columns"] = nlohmann::json::array();
    for (auto c : kColumnNames) j["columns"].push_back(std::string(c));
    j["warmup_end_ts_us"] = fe.warmup_end_ts();
    j["featdump_version"] = kFeatureVersion;
    j["notes"] = kNotes;
    j["rv_half_life_s"] = cfg.rv_half_life_s;
    j["engine_version"] = std::string(mmsim::version());
    j["input"] = fs::absolute(in_path, ec).string();
    j["n_events"] = st.events;
    j["n_valid"] = st.valid_samples - st.rows_masked_by_gap;
    j["first_book_ts_us"] = st.first_book_ts_us;
    j["snapshot_blocks"] = st.snapshot_blocks;
    j["snapshot_block_ts_us"] = fe.snapshot_block_ts();
    {
        auto gaps = nlohmann::json::array();
        double gap_s = 0.0;
        for (const auto& g : fe.gaps()) {
            gaps.push_back({g.first, g.second});
            gap_s += static_cast<double>(g.second - g.first) / 1e6;
        }
        j["gaps_us"] = gaps;
        j["gap_total_s"] = gap_s;
    }
    j["reset_refill_end_ts_us"] = fe.reset_refill_end_ts();
    j["rows_masked_by_gap"] = st.rows_masked_by_gap;
    j["window_resets"] = st.window_resets;
    j["dup_snapshot_blocks"] = st.dup_snapshot_blocks;
    j["dup_snapshot_rows"] = st.dup_snapshot_rows;
    j["trades_skipped_pre_book"] = st.trades_skipped_pre_book;
    j["ofi_updates"] = st.ofi_updates;
    j["bucket_gap_resets"] = st.bucket_gap_resets;
    j["compute_s"] = std::chrono::duration<double>(t1 - t0).count();
    j["write_s"] = std::chrono::duration<double>(t2 - t1).count();
    {
        std::ofstream f(json_path + ".tmp", std::ios::trunc);
        f << j.dump(2) << "\n";
        f.close();
        if (f.fail()) {
            std::fprintf(stderr, "featdump: cannot write %s\n", json_path.c_str());
            return 1;
        }
    }
    fs::rename(json_path + ".tmp", json_path, ec);
    if (ec) {
        std::fprintf(stderr, "featdump: rename to %s failed: %s\n", json_path.c_str(), ec.message().c_str());
        return 1;
    }
    if (!quiet) {
        std::printf("featdump %s %u: %llu events -> %llu rows (%llu valid, %llu gap-masked), %llu snapshot blocks "
                    "(%llu with duplicate rows), compute %.2f s, write %.2f s\n",
                    symbol.c_str(), h.date, static_cast<unsigned long long>(st.events),
                    static_cast<unsigned long long>(n), static_cast<unsigned long long>(st.valid_samples - st.rows_masked_by_gap),
                    static_cast<unsigned long long>(st.rows_masked_by_gap),
                    static_cast<unsigned long long>(st.snapshot_blocks),
                    static_cast<unsigned long long>(st.dup_snapshot_blocks), std::chrono::duration<double>(t1 - t0).count(),
                    std::chrono::duration<double>(t2 - t1).count());
    }
    return 0;
}
