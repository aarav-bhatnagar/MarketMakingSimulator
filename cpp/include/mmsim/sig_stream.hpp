#pragma once
// Signal stream reader for .sig files (SPEC §3.2, v1, v2 and v3). Header-only, standard C++20.
//
// A record (ts_us, value) holds the unshifted feature snapshot time T. It becomes visible
// at T + model_latency_us, where the latency is the consumer's (mmsim's) configured value,
// so one file serves a whole latency sweep. advance_to(t) consumes only records with
// visible_ts <= t: nothing is ever applied early.
//
// Version 3 carries fill-quality predictions instead of a mid forecast: per record, the mid at
// T and, for each side, the expected net result (bp) of a fill at each of K quote distances.
// fill_net_bp() interpolates at the distance actually quoted. value() is 0 for such a file.
//
// load() validates and copies the records once (the only allocation); advance_to() and the
// accessors do not allocate and do not throw. Errors are reported as values.

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

namespace mmsim {

static_assert(std::endian::native == std::endian::little, ".sig parsing assumes a little-endian host");

inline constexpr char kSigMagic[8] = {'M', 'M', 'S', 'I', 'G', '0', '0', '1'};
inline constexpr std::size_t kSigV1HeaderBytes = 32;
inline constexpr std::size_t kSigV2HeaderBytes = 128;
inline constexpr std::size_t kSigRecordBytes = 16;
inline constexpr std::uint32_t kSigMaxNodes = 64;  // v3: largest number of distance nodes
inline constexpr std::int64_t kSigDefaultGridUs = 100'000;  // featdump grid (SPEC §6.1)

// Default staleness gate (SPEC §3.2): one grid step plus the model latency. With a live
// stream a new record becomes visible every grid step, so an older value means a gap.
[[nodiscard]] constexpr std::int64_t sig_default_max_age_us(std::int64_t model_latency_us,
                                                            std::int64_t grid_us = kSigDefaultGridUs) noexcept {
    return grid_us + model_latency_us;
}

struct SigMeta {
    std::uint32_t version = 0;
    std::uint32_t date = 0;  // YYYYMMDD
    char symbol[17] = {};    // NUL-terminated
    std::int64_t horizon_us = 0;
    std::int64_t model_latency_us = 0;  // producer's nominal value (v2); 0 for v1
    char model_id[33] = {};             // NUL-terminated; empty for v1
    std::uint8_t model_sha256[32] = {};
    std::uint64_t n_records = 0;
    std::uint32_t n_nodes = 0;  // v3: distance nodes per side; else 0
};

struct SigRecord {
    std::int64_t ts_us;  // feature snapshot time T (unshifted)
    float value;
};

class SigStream {
public:
    static constexpr std::int64_t kNoTs = INT64_MIN;

    // Backtests (mmsim) must use this overload: it also fails unless the header's date and
    // symbol equal the day being simulated, so a wrong-day or wrong-symbol file cannot load.
    bool load(std::span<const std::byte> buf, std::int64_t model_latency_us, std::uint32_t expected_date,
              std::string_view expected_symbol) {
        if (!load(buf, model_latency_us)) return false;
        if (meta_.date != expected_date) return fail_meta(".sig date does not match the simulated day");
        if (std::string_view(meta_.symbol) != expected_symbol) return fail_meta(".sig symbol does not match");
        return true;
    }

    // Parses and validates a whole .sig file image; the buffer is not referenced afterwards.
    // model_latency_us is the latency this consumer applies (>= 0). No date/symbol check:
    // for tools and tests only; backtests use the overload above.
    bool load(std::span<const std::byte> buf, std::int64_t model_latency_us) {
        records_.clear();
        nodes_.clear();
        fill_.clear();
        meta_ = SigMeta{};
        latency_ = 0;
        reset();
        error_ = {};
        if (model_latency_us < 0) return fail("negative model latency");
        if (buf.size() < kSigV1HeaderBytes) return fail("truncated .sig header");
        if (std::memcmp(buf.data(), kSigMagic, 8) != 0) return fail("bad .sig magic");
        SigMeta m{};
        m.version = rd<std::uint32_t>(buf, 8);
        m.date = rd<std::uint32_t>(buf, 12);
        std::memcpy(m.symbol, buf.data() + 16, 16);
        std::size_t hsize = kSigV1HeaderBytes;
        std::size_t rsize = kSigRecordBytes;
        if (m.version == 2 || m.version == 3) {
            if (buf.size() < kSigV2HeaderBytes) return fail("truncated .sig v2 header");
            hsize = kSigV2HeaderBytes;
            m.horizon_us = rd<std::int64_t>(buf, 32);
            m.model_latency_us = rd<std::int64_t>(buf, 40);
            m.n_records = rd<std::uint64_t>(buf, 48);
            std::memcpy(m.model_id, buf.data() + 56, 32);
            std::memcpy(m.model_sha256, buf.data() + 88, 32);
            if (m.version == 3) {
                m.n_nodes = rd<std::uint32_t>(buf, 120);
                if (m.n_nodes == 0 || m.n_nodes > kSigMaxNodes) return fail("bad .sig v3 node count");
                hsize += 4 * std::size_t{m.n_nodes};
                rsize = 16 + 8 * std::size_t{m.n_nodes};
                if (buf.size() < hsize) return fail("truncated .sig v3 header");
                for (std::uint32_t k = 0; k < m.n_nodes; ++k) {
                    const float d = rd<float>(buf, kSigV2HeaderBytes + 4 * std::size_t{k});
                    if (!std::isfinite(d) || (k > 0 && !(d > nodes_.back())))
                        return fail(".sig v3 distances must be finite and increasing");
                    nodes_.push_back(d);
                }
            }
        } else if (m.version != 1) {
            return fail("unsupported .sig version");
        }
        const std::size_t body = buf.size() - hsize;
        if (body % rsize != 0) return fail(".sig body is not a whole number of records");
        const std::uint64_t n = body / rsize;
        if (m.version >= 2 && m.n_records != n) return fail(".sig n_records does not match file size");
        m.n_records = n;
        const std::size_t width = m.version == 3 ? 1 + 2 * std::size_t{m.n_nodes} : 0;  // mid, bid[K], ask[K]
        records_.reserve(static_cast<std::size_t>(n));
        fill_.reserve(static_cast<std::size_t>(n) * width);
        std::int64_t prev = 0;
        for (std::uint64_t i = 0; i < n; ++i) {
            const std::size_t off = hsize + static_cast<std::size_t>(i) * rsize;
            SigRecord r{rd<std::int64_t>(buf, off), width ? 0.0f : rd<float>(buf, off + 8)};
            if (r.ts_us < 0 || r.ts_us < prev) return fail(".sig timestamps must be non-negative and non-decreasing");
            if (!std::isfinite(r.value)) return fail(".sig value is not finite");
            if (r.ts_us > INT64_MAX - model_latency_us) return fail(".sig timestamp overflows with latency");
            for (std::size_t k = 0; k < width; ++k) {
                const float v = rd<float>(buf, off + (k == 0 ? 8 : 12 + 4 * k));  // bytes 12-15 are reserved
                if (!std::isfinite(v) || (k == 0 && !(v > 0))) return fail(".sig v3 value is not finite or mid <= 0");
                fill_.push_back(v);
            }
            prev = r.ts_us;
            records_.push_back(r);
        }
        meta_ = m;
        latency_ = model_latency_us;
        return true;
    }

    // Consumes every record with ts_us + latency <= t. Returns true if at least one new
    // record became visible (the current value changed or was refreshed). Time never goes
    // backwards: a t earlier than a previous call consumes nothing.
    bool advance_to(std::int64_t t) noexcept {
        bool moved = false;
        while (next_ < records_.size() && records_[next_].ts_us + latency_ <= t) {
            cur_ = next_++;
            moved = true;
        }
        return moved;
    }

    void reset() noexcept {
        next_ = 0;
        cur_ = kNone;
    }

    [[nodiscard]] bool valid() const noexcept { return cur_ != kNone; }
    [[nodiscard]] double value() const noexcept { return valid() ? static_cast<double>(records_[cur_].value) : 0.0; }
    // v3: expected net result (bp) of a fill of our bid (side 0) or ask (side 1) at px_ticks,
    // from the current record: linear in the distance to the record's mid, constant outside the
    // nodes. Call only when valid() and has_fill_net().
    [[nodiscard]] bool has_fill_net() const noexcept { return meta_.n_nodes > 0; }
    [[nodiscard]] double fill_net_bp(int side, double px_ticks) const noexcept {
        const std::size_t n = nodes_.size();
        const float* rec = fill_.data() + cur_ * (1 + 2 * n);
        const double gap = side == 0 ? static_cast<double>(rec[0]) - px_ticks : px_ticks - static_cast<double>(rec[0]);
        const double d = gap / px_ticks * 1e4;
        const float* y = rec + 1 + (side == 0 ? 0 : n);
        if (!(d > static_cast<double>(nodes_[0]))) return static_cast<double>(y[0]);
        std::size_t k = 1;
        while (k < n && d > static_cast<double>(nodes_[k])) ++k;
        if (k == n) return static_cast<double>(y[n - 1]);
        const double a = static_cast<double>(nodes_[k - 1]), b = static_cast<double>(nodes_[k]);
        const double w = (d - a) / (b - a);
        return (1.0 - w) * static_cast<double>(y[k - 1]) + w * static_cast<double>(y[k]);
    }
    // Feature time of the current value, and the time it became visible.
    [[nodiscard]] std::int64_t feature_ts() const noexcept { return valid() ? records_[cur_].ts_us : kNoTs; }
    [[nodiscard]] std::int64_t visible_ts() const noexcept { return valid() ? records_[cur_].ts_us + latency_ : kNoTs; }
    // Staleness: age of the information (t - feature_ts) exceeds max_age_us, or no value yet.
    // fresh(t, sig_default_max_age_us(latency)) is the gate AS+ML must pass before using
    // value(); otherwise it quotes as plain AS (SPEC §3.2, §6).
    [[nodiscard]] bool stale(std::int64_t t, std::int64_t max_age_us) const noexcept {
        return !valid() || t - records_[cur_].ts_us > max_age_us;
    }
    [[nodiscard]] bool fresh(std::int64_t t, std::int64_t max_age_us) const noexcept { return !stale(t, max_age_us); }

    [[nodiscard]] const SigMeta& meta() const noexcept { return meta_; }
    [[nodiscard]] std::int64_t latency_us() const noexcept { return latency_; }
    [[nodiscard]] std::size_t size() const noexcept { return records_.size(); }
    [[nodiscard]] std::size_t consumed() const noexcept { return next_; }
    [[nodiscard]] const SigRecord& record(std::size_t i) const noexcept { return records_[i]; }
    [[nodiscard]] std::string_view error() const noexcept { return error_; }

private:
    static constexpr std::size_t kNone = static_cast<std::size_t>(-1);

    template <class T>
    static T rd(std::span<const std::byte> b, std::size_t off) noexcept {
        T v;
        std::memcpy(&v, b.data() + off, sizeof(T));
        return v;
    }
    bool fail(std::string_view msg) noexcept {
        records_.clear();
        error_ = msg;
        return false;
    }

    bool fail_meta(std::string_view msg) noexcept {
        meta_ = SigMeta{};
        reset();
        return fail(msg);
    }

    std::vector<SigRecord> records_;
    std::vector<float> nodes_, fill_;  // v3: distances (bp); per record mid, bid[K], ask[K]
    SigMeta meta_{};
    std::int64_t latency_ = 0;
    std::size_t next_ = 0;
    std::size_t cur_ = kNone;
    std::string_view error_{};  // always points at a string literal
};

}  // namespace mmsim
