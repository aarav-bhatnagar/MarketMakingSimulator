// bench: replays .evt files through the L2 book and reports events/s.
//
//   bench [files|dirs|globs...] [--runs N] [--warmup N] [--window W] [--ref] [--no-io]
//         [--no-query] [--json out.json]
//   Default input: data/bin/*.evt
//
// Real symbol-days are 2-5 GB each, so files are preloaded ONE AT A TIME: for each file
// the events are loaded into memory, then every mode runs its warm-up and N timed
// repetitions on that file, then the file is freed. Run r's total time is the sum over
// files of that file's r-th timing; the reported number is
//   total events / median_r(total time of run r)
// i.e. the median of N full passes over all files, with load time excluded.
//
// Modes:
//   apply        : OrderBook::apply over every event of the preloaded file (I/O excluded)
//   apply+query  : as above, plus best bid/ask, top-of-book qty and depth-5 sums at every
//                  batch end (what a strategy reads)
//   apply+io     : streaming EventReader (buffered std::ifstream, 64k-event chunks) + apply.
//                  The OS cache may hold part of the file; this is not a cold-disk number.
//   ref          : (--ref) the naive std::map RefBook on the preloaded file ("before" baseline)
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app_util.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/order_book.hpp"
#include "mmsim/version.hpp"

using namespace mmsim;
using Clock = std::chrono::steady_clock;

namespace {
struct FileInfo {
    std::string path;
    std::string symbol;
    std::uint32_t date = 0;
    std::uint64_t events = 0, book = 0, batch_ends = 0;
    double load_s = 0;
    std::vector<std::vector<double>> mode_seconds;  // [mode][run]
};

volatile std::int64_t g_sink = 0;  // defeats dead-code elimination of queries

std::vector<double> time_runs(int warmup, int runs, const std::function<void()>& fn) {
    for (int i = 0; i < warmup; ++i) fn();
    std::vector<double> s;
    for (int i = 0; i < runs; ++i) {
        const auto t0 = Clock::now();
        fn();
        s.push_back(std::chrono::duration<double>(Clock::now() - t0).count());
    }
    return s;
}
}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> inputs;
    int runs = 5, warmup = 1, window = OrderBook::kDefaultWindow;
    bool ref = false, io = true, query = true;
    std::string json_out;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto need = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--runs") runs = static_cast<int>(app::parse_ll(need(), "--runs"));
        else if (a == "--warmup") warmup = static_cast<int>(app::parse_ll(need(), "--warmup"));
        else if (a == "--window") window = static_cast<int>(app::parse_ll(need(), "--window"));
        else if (a == "--ref") ref = true;
        else if (a == "--no-io") io = false;
        else if (a == "--no-query") query = false;
        else if (a == "--json") json_out = need();
        else if (a == "--help") {
            std::printf("usage: bench [files|dirs|globs...] [--runs N] [--warmup N] [--window W] [--ref] "
                        "[--no-io] [--no-query] [--json out]\n");
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        } else inputs.push_back(a);
    }
    if (inputs.empty()) inputs.push_back("data/bin/*.evt");
    if (runs < 1) runs = 1;
    if (warmup < 0) warmup = 0;
    const auto paths = app::expand_inputs(inputs);
    if (paths.empty()) {
        std::fprintf(stderr, "bench: no input files\n");
        return 2;
    }

    std::vector<std::string> modes = {"apply"};
    if (query) modes.push_back("apply+query");
    if (io) modes.push_back("apply+io");
    if (ref) modes.push_back("ref(std::map)");

    OrderBook book(window);
    EventReader reader;
    std::vector<Event> events;
    std::vector<FileInfo> files;
    std::printf("mmsim %.*s bench: %zu file(s), window %d ticks, %d warm-up + %d timed runs per mode\n",
                static_cast<int>(version().size()), version().data(), paths.size(), book.window_size(), warmup,
                runs);
    std::printf("%-44s %-8s %-8s %12s %8s", "file", "symbol", "date", "events", "load_s");
    for (const auto& m : modes) std::printf(" %14s", (m + " M/s").c_str());
    std::printf("\n");

    for (const auto& path : paths) {
        FileInfo fi;
        fi.path = path;
        EvtHeader h{};
        std::string err;
        const auto tl = Clock::now();
        if (!load_evt(path, h, events, err)) {
            std::fprintf(stderr, "bench: %s\n", err.c_str());
            return 2;
        }
        fi.load_s = std::chrono::duration<double>(Clock::now() - tl).count();
        fi.symbol.assign(h.symbol, std::find(h.symbol, h.symbol + sizeof h.symbol, '\0'));
        fi.date = h.date;
        fi.events = events.size();
        for (const Event& e : events) {
            fi.book += e.is_book();
            fi.batch_ends += e.is_batch_last();
        }
        const std::span<const Event> ev(events);
        for (const auto& m : modes) {
            std::function<void()> fn;
            if (m == "apply") {
                fn = [&] {
                    book.reset();
                    book.apply(ev);
                    g_sink = g_sink + book.best_bid() + book.best_ask();
                };
            } else if (m == "apply+query") {
                fn = [&] {
                    std::int64_t sink = 0;
                    book.reset();
                    for (const Event& e : ev) {
                        book.apply(e);
                        if (e.flags & kBatchLast) {
                            sink += book.best_bid() + book.best_ask() + book.best_bid_qty() + book.best_ask_qty();
                            sink += book.depth_qty(Side::Bid, 5) - book.depth_qty(Side::Ask, 5);
                        }
                    }
                    g_sink = g_sink + sink;
                };
            } else if (m == "apply+io") {
                fn = [&] {
                    book.reset();
                    if (!reader.open(path)) {
                        std::fprintf(stderr, "bench: %s\n", reader.error().c_str());
                        std::exit(2);
                    }
                    for (auto c = reader.next_chunk(); !c.empty(); c = reader.next_chunk()) book.apply(c);
                    g_sink = g_sink + book.best_bid();
                };
            } else {
                fn = [&] {
                    RefBook rb;
                    for (const Event& e : ev) rb.apply(e);
                    g_sink = g_sink + rb.best_bid();
                };
            }
            fi.mode_seconds.push_back(time_runs(warmup, runs, fn));
        }
        std::printf("%-44s %-8s %-8u %12llu %8.2f", path.c_str(), fi.symbol.c_str(), fi.date,
                    static_cast<unsigned long long>(fi.events), fi.load_s);
        for (const auto& s : fi.mode_seconds) std::printf(" %14.2f", static_cast<double>(fi.events) / app::median(s) / 1e6);
        std::printf("\n");
        std::fflush(stdout);
        files.push_back(std::move(fi));
    }
    events.clear();
    events.shrink_to_fit();

    std::uint64_t total = 0, total_book = 0, total_batches = 0;
    for (const auto& f : files) {
        total += f.events;
        total_book += f.book;
        total_batches += f.batch_ends;
    }
    std::printf("\nTOTAL: %zu file(s), %llu events (book %llu, trade %llu), %llu batch ends\n", files.size(),
                static_cast<unsigned long long>(total), static_cast<unsigned long long>(total_book),
                static_cast<unsigned long long>(total - total_book), static_cast<unsigned long long>(total_batches));
    nlohmann::json jm;
    for (std::size_t m = 0; m < modes.size(); ++m) {
        std::vector<double> run_tot(static_cast<std::size_t>(runs), 0.0);
        for (const auto& f : files)
            for (std::size_t r = 0; r < run_tot.size(); ++r) run_tot[r] += f.mode_seconds[m][r];
        const double med = app::median(run_tot);
        const double mn = *std::min_element(run_tot.begin(), run_tot.end());
        const double mx = *std::max_element(run_tot.begin(), run_tot.end());
        std::printf("%-14s median %8.2f M events/s   (pass time median %.3f s, min %.3f s, max %.3f s over %d runs)\n",
                    modes[m].c_str(), static_cast<double>(total) / med / 1e6, med, mn, mx, runs);
        jm[modes[m]] = {{"median_events_per_s", static_cast<double>(total) / med},
                        {"median_s", med}, {"min_s", mn}, {"max_s", mx}, {"run_seconds", run_tot}};
    }
    const BookStats& st = book.stats();
    std::printf("last-file book stats: snapshot_blocks %llu, recenters %llu, far_updates %llu, deletes_missing %llu; "
                "levels at end: bid %zu (far %zu), ask %zu (far %zu)\n",
                static_cast<unsigned long long>(st.snapshot_blocks), static_cast<unsigned long long>(st.recenters),
                static_cast<unsigned long long>(st.far_updates), static_cast<unsigned long long>(st.deletes_missing),
                book.level_count(Side::Bid), book.far_level_count(Side::Bid), book.level_count(Side::Ask),
                book.far_level_count(Side::Ask));

    if (!json_out.empty()) {
        nlohmann::json j;
        j["engine_version"] = std::string(version());
        j["window_ticks"] = book.window_size();
        j["runs"] = runs;
        j["warmup"] = warmup;
        j["method"] = "per-file preload; run total = sum of per-file times; median over runs";
        j["total_events"] = total;
        j["book_events"] = total_book;
        j["batch_ends"] = total_batches;
        j["modes"] = jm;
        for (const auto& f : files) {
            nlohmann::json jf = {{"path", f.path}, {"symbol", f.symbol}, {"date", f.date},
                                 {"events", f.events}, {"load_s", f.load_s}};
            for (std::size_t m = 0; m < modes.size(); ++m) jf["seconds"][modes[m]] = f.mode_seconds[m];
            j["files"].push_back(jf);
        }
        std::ofstream out(json_out, std::ios::binary);
        out << j.dump(2) << '\n';
        if (!out) {
            std::fprintf(stderr, "bench: cannot write %s\n", json_out.c_str());
            return 1;
        }
        std::printf("wrote %s\n", json_out.c_str());
    }
    return 0;
}
