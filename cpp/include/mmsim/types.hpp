#pragma once
// Core fixed-point types and the binary .evt layout (SPEC §3.1).
// The structs below are a byte-for-byte contract with python/mmml/data/evt.py
// (header '<8sII16sddQ8x', event dtype with offsets 0/8/16/24/28/29/30/31).

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace mmsim {

static_assert(std::endian::native == std::endian::little,
              ".evt files are little-endian; big-endian hosts need byte swapping");

using Px = std::int32_t;   // price in integer ticks
using Qty = std::int64_t;  // quantity in integer lots
using Ts = std::int64_t;   // timestamp in microseconds since the Unix epoch

inline constexpr Px kNoBid = std::numeric_limits<Px>::min();  // best_bid() of an empty side
inline constexpr Px kNoAsk = std::numeric_limits<Px>::max();  // best_ask() of an empty side

enum class Side : std::uint8_t { Bid = 0, Ask = 1 };
// For trades the side byte is the aggressor: 0 = buy aggressor, 1 = sell aggressor.
enum class Aggressor : std::uint8_t { Buy = 0, Sell = 1 };
enum class EventType : std::uint8_t { Book = 0, Trade = 1 };

inline constexpr std::uint8_t kSnapshot = 1u << 0;   // row belongs to a snapshot block (book only)
inline constexpr std::uint8_t kBatchLast = 1u << 1;  // last row of a run of equal (local_ts, type)

inline constexpr char kEvtMagic[8] = {'M', 'M', 'E', 'V', 'T', '0', '0', '1'};
inline constexpr std::uint32_t kEvtVersion = 1;

struct EvtHeader {
    char magic[8];
    std::uint32_t version;
    std::uint32_t date;  // YYYYMMDD
    char symbol[16];     // NUL-padded ASCII
    double tick_size;
    double lot_size;
    std::uint64_t n_events;
    std::uint8_t reserved[8];
};

struct Event {
    Ts local_ts_us;
    Ts exch_ts_us;
    Qty qty_lots;  // book: new absolute level size (0 = delete); trade: traded qty
    Px price_ticks;
    std::uint8_t type;  // EventType
    std::uint8_t side;  // book: Side; trade: Aggressor
    std::uint8_t flags; // kSnapshot | kBatchLast
    std::uint8_t reserved;

    [[nodiscard]] constexpr bool is_book() const noexcept { return type == static_cast<std::uint8_t>(EventType::Book); }
    [[nodiscard]] constexpr bool is_trade() const noexcept { return type == static_cast<std::uint8_t>(EventType::Trade); }
    [[nodiscard]] constexpr bool is_snapshot() const noexcept { return (flags & kSnapshot) != 0; }
    [[nodiscard]] constexpr bool is_batch_last() const noexcept { return (flags & kBatchLast) != 0; }
};

static_assert(sizeof(EvtHeader) == 64);
static_assert(offsetof(EvtHeader, magic) == 0);
static_assert(offsetof(EvtHeader, version) == 8);
static_assert(offsetof(EvtHeader, date) == 12);
static_assert(offsetof(EvtHeader, symbol) == 16);
static_assert(offsetof(EvtHeader, tick_size) == 32);
static_assert(offsetof(EvtHeader, lot_size) == 40);
static_assert(offsetof(EvtHeader, n_events) == 48);
static_assert(offsetof(EvtHeader, reserved) == 56);

static_assert(sizeof(Event) == 32);
static_assert(alignof(Event) == 8);
static_assert(offsetof(Event, local_ts_us) == 0);
static_assert(offsetof(Event, exch_ts_us) == 8);
static_assert(offsetof(Event, qty_lots) == 16);
static_assert(offsetof(Event, price_ticks) == 24);
static_assert(offsetof(Event, type) == 28);
static_assert(offsetof(Event, side) == 29);
static_assert(offsetof(Event, flags) == 30);
static_assert(offsetof(Event, reserved) == 31);

// One price level as returned by depth queries.
struct Level {
    Px px;
    Qty qty;
    friend constexpr bool operator==(const Level&, const Level&) = default;
};

}  // namespace mmsim
