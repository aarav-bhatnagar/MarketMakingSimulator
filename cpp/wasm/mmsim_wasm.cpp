// Browser build of the simulator (SPEC §10 C, M11): a small C ABI over the same portable
// core and the same day loop (mmsim/backtest.hpp) as the native mmsim app. Built by
// scripts/build_wasm.sh; called from site/src/sim/engine.ts.
//
// Protocol: mm_alloc + copy + mm_load_slice (and optionally mm_load_signal), then any
// number of mm_run(params). Results stay valid until the next mm_run. Parameter, summary,
// fill and trace columns are named by mm_names() so the caller never hard-codes an index.
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mmsim/backtest.hpp"
#include "mmsim/evt_slice.hpp"
#include "mmsim/l3_synth.hpp"

using namespace mmsim;

namespace {

constexpr int kParams = 9;
constexpr const char* kNames[4] = {
    // params
    "gamma,latency_us,maker_bps,order_notional,q_max_units,cancel_model,alpha,warmup_min,extra_half_spread_bps",
    // summary
    "started,start_ts_us,end_ts_us,pnl_net,spread_capture,inventory_pnl,maker_fees,eod_walk_cost,eod_taker_fee,"
    "adverse_1s,fills,fill_qty_lots,max_abs_q_lots,order_size_lots,q_max_lots,k_fit,k_used,k_fit_ok,var_at_start,"
    "median_touch_lots,mid_start_ticks,decisions,signal_decisions,quotes_placed,rej_post_only,fees_total,"
    "final_position_lots,liq_shortfall_lots,gaps,ledger_ok,engine_ok,qmax_ok",
    // fills
    "local_ts_us,exch_ts_us,order_id,side,px_ticks,qty_lots,fee,source,mid_ticks,mid_after_ticks,position_after_lots",
    // trace
    "ts_us,mid_ticks,equity,position_lots,bid_ticks,ask_ticks",
};

EvtHeader g_hdr{};
std::vector<Event> g_ev;
std::vector<GapRange> g_gaps;
SigStream g_sig;
bool g_has_sig = false;
std::string g_err;
std::vector<double> g_summary, g_fills, g_trace;

int fail(std::string_view msg) {
    g_err = msg;
    return 1;
}

double num(bool b) { return b ? 1.0 : 0.0; }
template <class T>
double num(T v) {
    return static_cast<double>(v);
}

}  // namespace

extern "C" {

std::uint8_t* mm_alloc(std::size_t n) { return static_cast<std::uint8_t*>(std::malloc(n)); }
void mm_free(std::uint8_t* p) { std::free(p); }
const char* mm_error() { return g_err.c_str(); }
// 0 params, 1 summary, 2 fills, 3 trace: comma-separated column names.
const char* mm_names(int which) { return which >= 0 && which < 4 ? kNames[which] : ""; }

// Decoded slice (gzip already removed). Returns 0 on success, else see mm_error().
int mm_load_slice(const std::uint8_t* p, std::size_t n) {
    g_has_sig = false;
    g_gaps.clear();
    const std::string_view err = decode_slice({p, n}, g_hdr, g_ev);
    if (!err.empty()) {
        g_ev.clear();
        return fail(err);
    }
    if (g_ev.empty()) return fail("slice has no events");
    // Only the generated market: no recorded day may be simulated or shown here (SPEC §7.1).
    if (std::string_view(g_hdr.symbol, strnlen(g_hdr.symbol, sizeof g_hdr.symbol)) != "SYNTHETIC") {
        g_ev.clear();
        return fail("only the SYNTHETIC market can be loaded");
    }
    find_reconnect_gaps(g_ev, g_gaps);
    return 0;
}

// .sig image of the slice's own day and symbol (checked against the slice header).
int mm_load_signal(const std::uint8_t* p, std::size_t n) {
    const std::string_view sym(g_hdr.symbol, strnlen(g_hdr.symbol, sizeof g_hdr.symbol));
    g_has_sig = !g_ev.empty() &&
                g_sig.load(std::as_bytes(std::span(p, n)), LatencyConfig{}.model_us, g_hdr.date, sym);
    return g_has_sig ? 0 : fail(g_ev.empty() ? "load the slice first" : g_sig.error());
}

// Runs the loaded slice. Every setting that is not a parameter keeps the mmsim default
// (configs/as_default.json). Returns 0 on success.
int mm_run(const double* p) {
    g_summary.clear();
    g_fills.clear();
    g_trace.clear();
    if (g_ev.empty()) return fail("no slice loaded");
    for (int i = 0; i < kParams; ++i)
        if (!std::isfinite(p[i])) return fail("parameter is not finite");
    const double gamma = p[0], lat = p[1], maker = p[2], notional = p[3], qmax = p[4], cancel = p[5], alpha = p[6],
                 warm = p[7], extra = p[8];
    if (gamma < 0 || gamma > 10 || lat < 0 || lat > 1e6 || std::fabs(maker) > 100 || notional <= 0 || notional > 1e7 ||
        qmax < 1 || qmax > 1000 || cancel < 0 || cancel > 2 || std::fabs(alpha) > 100 || warm < 0 || warm > 60 ||
        extra < 0 || extra > 1000)
        return fail("parameter out of range");
    if (alpha != 0 && !g_has_sig) return fail("alpha is non-zero but no signal is loaded");

    DayConfig c;
    c.warmup_us = static_cast<Ts>(warm) * kMinuteUs;
    c.as.gamma = gamma;
    c.as.order_notional = notional;
    c.as.q_max_units = qmax;
    c.as.alpha = alpha;
    c.bp.extra = true;  // the widening is in bp, as as.extra_half_spread_bps of mmsim; 0 is the AS width
    c.exec.latency.entry_us = c.exec.latency.cancel_us = static_cast<Ts>(lat);
    c.exec.fees.maker_bps = maker;
    c.exec.cancel_model = static_cast<CancelModel>(static_cast<int>(cancel));

    static std::vector<FillRow> fills;
    static std::vector<TraceRow> trace;
    const DayResult r = run_day(c, g_hdr, g_ev, g_gaps, extra, false, alpha != 0 ? &g_sig : nullptr, fills, &trace);
    if (!r.started) return fail("the warm-up is longer than the slice");

    const double pnl = r.eq_final - r.eq_start;
    g_summary = {num(r.started), num(r.start_ts), num(r.end_ts), pnl, r.spread_capture, r.inventory_pnl, r.maker_fees,
                 r.liq_cost, r.liq_fees, r.adverse, num(r.maker_fills), num(r.maker_qty),
                 num(r.pf.max_abs_position()), num(r.size), num(r.q_max), r.kfit.k, r.k_used, num(r.kfit.ok),
                 r.var_at_start, r.median_touch, r.mid_start, num(r.decisions), num(r.signal_decisions),
                 num(r.quotes_placed), num(r.st.rej_post_only), r.pf.fees(), num(r.pf.position()),
                 num(r.st.liq_shortfall_qty), num(r.st.gaps), num(r.ledger_ok), num(r.engine_ok), num(r.qmax_ok)};
    g_fills.reserve(fills.size() * 11);
    for (const FillRow& f : fills)
        g_fills.insert(g_fills.end(), {num(f.local_ts), num(f.exch_ts), num(f.id), num(static_cast<int>(f.side)),
                                       num(f.px), num(f.qty), f.fee, num(static_cast<int>(f.src)), f.mid, f.mid_after,
                                       num(f.pos_after)});
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    g_trace.reserve(trace.size() * 6);
    for (const TraceRow& t : trace)
        g_trace.insert(g_trace.end(), {num(t.ts), t.mid, t.equity, num(t.position), t.bid == kNoBid ? nan : num(t.bid),
                                       t.ask == kNoAsk ? nan : num(t.ask)});
    return 0;
}

// Result blocks: 0 summary, 1 fills, 2 trace (row-major doubles), 3 raw events (32-byte
// .evt records, for the round-trip hash). mm_size is in doubles (bytes for block 3).
const void* mm_data(int which) {
    switch (which) {
        case 0: return g_summary.data();
        case 1: return g_fills.data();
        case 2: return g_trace.data();
        case 3: return g_ev.data();
        default: return nullptr;
    }
}
std::size_t mm_size(int which) {
    switch (which) {
        case 0: return g_summary.size();
        case 1: return g_fills.size();
        case 2: return g_trace.size();
        case 3: return g_ev.size() * sizeof(Event);
        default: return 0;
    }
}

}  // extern "C"
