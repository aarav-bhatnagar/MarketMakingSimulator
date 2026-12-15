#include "mmsim/event_source.hpp"

#include <utility>

namespace mmsim {

void DayScanner::add(std::span<const Event> ev) {
    if (ev.empty()) return;
    if (d_.n_events == 0) d_.first_ts = ev.front().local_ts_us;
    d_.n_events += ev.size();
    d_.last_ts = ev.back().local_ts_us;
    for (const Event& e : ev) {
        if (!e.is_book()) continue;
        if (e.is_snapshot()) {
            if (!in_snap_) {
                in_snap_ = true;
                mid_day_ = seen_book_;
                begin_ = last_book_ts_;
            }
            last_snap_ts_ = e.local_ts_us;
        } else {
            if (in_snap_) {
                in_snap_ = false;
                if (mid_day_) d_.gaps.push_back(GapRange{begin_, last_snap_ts_});
            }
            seen_book_ = true;
            last_book_ts_ = e.local_ts_us;
        }
    }
}

DayScan DayScanner::finish() {
    if (in_snap_ && mid_day_) d_.gaps.push_back(GapRange{begin_, last_snap_ts_});
    in_snap_ = false;
    return std::move(d_);
}

void find_reconnect_gaps(std::span<const Event> ev, std::vector<GapRange>& out) {
    DayScanner s;
    s.add(ev);
    out = s.finish().gaps;
}

}  // namespace mmsim
