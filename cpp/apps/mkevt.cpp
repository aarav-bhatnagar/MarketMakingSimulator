// mkevt: writes a synthetic .evt file (random-walk L2 book with snapshots, updates,
// deletes, trades, reconnect snapshots, far levels and rare jumps).
//   mkevt <out.evt> [--events N] [--seed S] [--symbol SYM] [--date YYYYMMDD]
//         [--start-px TICKS] [--tick T] [--lot L] [--p-jump P] [--p-reconnect P]
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

#include "app_util.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/synth.hpp"

int main(int argc, char** argv) {
    if (argc < 2 || std::strcmp(argv[1], "--help") == 0) {
        std::fprintf(stderr,
                     "usage: mkevt <out.evt> [--events N] [--seed S] [--symbol SYM] [--date YYYYMMDD]\n"
                     "             [--start-px TICKS] [--tick T] [--lot L] [--p-jump P] [--p-reconnect P]\n");
        return 2;
    }
    const std::string out = argv[1];
    mmsim::SynthConfig cfg;
    std::string symbol = "SYNTH";
    unsigned date = 20241201;
    double tick = 0.1, lot = 0.001;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if (i + 1 >= argc) {
            std::fprintf(stderr, "missing value for %s\n", a.c_str());
            return 2;
        }
        const char* v = argv[++i];
        if (a == "--events") cfg.n_events = static_cast<std::size_t>(app::parse_ll(v, a.c_str()));
        else if (a == "--seed") cfg.seed = static_cast<std::uint64_t>(app::parse_ll(v, a.c_str()));
        else if (a == "--symbol") symbol = v;
        else if (a == "--date") date = static_cast<unsigned>(app::parse_ll(v, a.c_str()));
        else if (a == "--start-px") cfg.start_px = static_cast<mmsim::Px>(app::parse_ll(v, a.c_str()));
        else if (a == "--tick") tick = app::parse_double(v, a.c_str());
        else if (a == "--lot") lot = app::parse_double(v, a.c_str());
        else if (a == "--p-jump") cfg.p_jump = app::parse_double(v, a.c_str());
        else if (a == "--p-reconnect") cfg.p_reconnect = app::parse_double(v, a.c_str());
        else {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }
    // Timestamps start at midnight of the header date (the apps check that they agree).
    using namespace std::chrono;
    const year_month_day ymd{year{static_cast<int>(date / 10000)}, month{date / 100 % 100}, day{date % 100}};
    if (!ymd.ok()) {
        std::fprintf(stderr, "--date is not a calendar date\n");
        return 2;
    }
    cfg.start_ts_us = duration_cast<microseconds>(sys_days{ymd}.time_since_epoch()).count();
    const auto evs = mmsim::make_synthetic_events(cfg);
    std::string err;
    if (!mmsim::write_evt(out, mmsim::make_evt_header(date, symbol, tick, lot, 0), evs, err)) {
        std::fprintf(stderr, "mkevt: %s\n", err.c_str());
        return 1;
    }
    std::printf("wrote %s: %zu events (seed %llu)\n", out.c_str(), evs.size(),
                static_cast<unsigned long long>(cfg.seed));
    return 0;
}
