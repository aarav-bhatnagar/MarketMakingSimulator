#pragma once
// A .evt day read from disk in chunks (native apps only). The file stays open from the scan
// to the last replay, and every pass reads it again from the first event.
#include <cstdint>
#include <limits>
#include <span>
#include <string>

#include "day_guard.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/event_source.hpp"

namespace app {

class EvtFileSource final : public mmsim::EventSource {
public:
    static constexpr std::size_t kChunkEvents = std::size_t{1} << 14;  // 512 KiB, fits the L2 cache

    explicit EvtFileSource(std::size_t chunk_events = kChunkEvents) : rd_(chunk_events) {}

    bool open(const std::string& path) { return rd_.open(path); }
    [[nodiscard]] const mmsim::EvtHeader& header() const noexcept { return rd_.header(); }
    [[nodiscard]] const std::string& error() const noexcept { return rd_.error(); }
    // Only the first `us` of local time after the first event (0 = the whole day).
    void limit(mmsim::Ts us) noexcept { limit_us_ = us; }

    void rewind() override {
        rd_.rewind();
        done_ = started_ = false;
    }
    std::span<const mmsim::Event> next_chunk() override {
        if (done_) return {};
        auto ch = rd_.next_chunk();
        if (limit_us_ <= 0 || ch.empty()) return ch;
        if (!started_) {
            started_ = true;
            t_end_ = ch.front().local_ts_us + limit_us_;
        }
        std::size_t n = 0;
        while (n < ch.size() && ch[n].local_ts_us <= t_end_) ++n;
        done_ = n < ch.size();
        return ch.first(n);
    }

private:
    mmsim::EventReader rd_;
    mmsim::Ts limit_us_ = 0, t_end_ = 0;
    bool done_ = false, started_ = false;
};

enum class ScanResult { Ok, ReadError, WrongDate };

// The pass before the replay: event count, first and last time, gaps, and the check that
// every event lies on the header date (SPEC §7.1).
inline ScanResult scan_day(EvtFileSource& src, mmsim::DayScan& out, std::string& err) {
    src.rewind();
    mmsim::DayScanner s;
    for (auto ch = src.next_chunk(); !ch.empty(); ch = src.next_chunk()) {
        if (!check_event_dates(ch, src.header().date, err)) return ScanResult::WrongDate;
        s.add(ch);
    }
    if (!src.error().empty()) {
        err = src.error();
        return ScanResult::ReadError;
    }
    out = s.finish();
    return ScanResult::Ok;
}

}  // namespace app
