#pragma once
// Compact lossless container for a short .evt slice (browser demo, SPEC §10 C), written by
// python/mmml/synth_market.py. Standard C++ only; errors are values, every read is bounds
// checked, and a decoded slice is byte-identical to the original events.
//
//   char[8]  magic "MMSLC001"
//   64 bytes .evt header (n_events = events in the slice)
//   uint32 x 5  byte length of each column, then the columns:
//     local_ts (delta), local_ts - exch_ts, qty_lots, price_ticks (delta): zigzag LEB128
//     type | side << 1 | flags << 2: one byte per event
// The file is gzip-compressed on top of this by the exporter.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

#include "mmsim/types.hpp"

namespace mmsim {

inline constexpr char kSliceMagic[8] = {'M', 'M', 'S', 'L', 'C', '0', '0', '1'};

namespace detail {
struct VarintReader {
    const std::uint8_t* p;
    const std::uint8_t* end;
    bool ok = true;
    std::int64_t next() noexcept {
        std::uint64_t u = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            if (p == end) break;
            const std::uint8_t b = *p++;
            u |= static_cast<std::uint64_t>(b & 0x7Fu) << shift;
            if (!(b & 0x80u)) return static_cast<std::int64_t>((u >> 1) ^ (~(u & 1) + 1));
        }
        ok = false;
        return 0;
    }
};
}  // namespace detail

// Returns an empty string on success, else what is wrong (hdr and ev are then unusable).
[[nodiscard]] inline std::string_view decode_slice(std::span<const std::uint8_t> buf, EvtHeader& hdr,
                                                   std::vector<Event>& ev) {
    constexpr std::size_t kHead = 8 + sizeof(EvtHeader) + 5 * 4;
    ev.clear();
    if (buf.size() < kHead || std::memcmp(buf.data(), kSliceMagic, 8) != 0) return "bad slice header";
    std::memcpy(&hdr, buf.data() + 8, sizeof hdr);
    if (std::memcmp(hdr.magic, kEvtMagic, 8) != 0 || hdr.version != kEvtVersion) return "bad .evt header in slice";
    std::uint32_t len[5];
    std::memcpy(len, buf.data() + 8 + sizeof hdr, sizeof len);
    std::uint64_t total = kHead;
    for (const std::uint32_t n : len) total += n;
    if (total != buf.size() || hdr.n_events != len[4]) return "slice column sizes do not match";
    const std::uint8_t* c = buf.data() + kHead;
    detail::VarintReader col[4];
    for (int i = 0; i < 4; ++i) {
        col[i] = detail::VarintReader{c, c + len[i]};
        c += len[i];
    }
    ev.resize(len[4]);
    // Unsigned accumulators: a corrupt file may wrap, which must not be undefined.
    std::uint64_t ts = 0, px = 0;
    for (std::size_t i = 0; i < ev.size(); ++i) {
        Event& e = ev[i];
        ts += static_cast<std::uint64_t>(col[0].next());
        e.local_ts_us = static_cast<Ts>(ts);
        e.exch_ts_us = static_cast<Ts>(ts - static_cast<std::uint64_t>(col[1].next()));
        e.qty_lots = col[2].next();
        px += static_cast<std::uint64_t>(col[3].next());
        e.price_ticks = static_cast<Px>(static_cast<std::uint32_t>(px));
        e.type = c[i] & 1u;
        e.side = (c[i] >> 1) & 1u;
        e.flags = static_cast<std::uint8_t>(c[i] >> 2);
        e.reserved = 0;
    }
    for (const auto& r : col)
        if (!r.ok || r.p != r.end) return "slice column is truncated or too long";
    return {};
}

}  // namespace mmsim
