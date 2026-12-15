#pragma once
// Streaming reader for .evt files (SPEC §3.1). Portable standard C++ only:
// a buffered std::ifstream that reads events in large chunks into a reusable
// buffer. No per-event allocation; errors are reported as values (no exceptions).

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mmsim/types.hpp"

namespace mmsim {

class EventReader {
public:
    static constexpr std::size_t kDefaultChunkEvents = std::size_t{1} << 16;  // 2 MiB of events

    explicit EventReader(std::size_t chunk_events = kDefaultChunkEvents);
    EventReader(const EventReader&) = delete;
    EventReader& operator=(const EventReader&) = delete;

    // Opens the file, reads and validates the header (magic, version, and that the
    // file size equals 64 + 32 * n_events). Returns false and sets error() on failure.
    bool open(const std::string& path);
    void close();
    // Back to the first event of the open file; clears an earlier short read.
    void rewind();

    [[nodiscard]] bool is_open() const noexcept { return open_; }
    [[nodiscard]] const EvtHeader& header() const noexcept { return header_; }
    [[nodiscard]] std::string_view symbol() const noexcept;
    [[nodiscard]] std::uint64_t events_read() const noexcept { return read_; }
    [[nodiscard]] std::uint64_t events_remaining() const noexcept { return header_.n_events - read_; }
    [[nodiscard]] const std::string& error() const noexcept { return error_; }

    // Reads up to chunk_events events into the internal buffer. The span stays valid
    // until the next call. An empty span means end of file (or an error: check error()).
    std::span<const Event> next_chunk();

    // Reads up to max events into out. Returns the number read (0 at EOF or on error).
    std::size_t read(Event* out, std::size_t max);

private:
    std::ifstream in_;
    std::unique_ptr<char[]> iobuf_;
    std::vector<Event> chunk_;
    EvtHeader header_{};
    std::uint64_t read_ = 0;
    bool open_ = false;
    std::string error_;
};

// Fills a header with magic/version and the given fields (symbol truncated to 16 bytes).
[[nodiscard]] EvtHeader make_evt_header(std::uint32_t date, std::string_view symbol, double tick_size,
                                        double lot_size, std::uint64_t n_events) noexcept;

// Loads a whole file into memory (header + all events). Returns false and sets err on failure.
bool load_evt(const std::string& path, EvtHeader& header, std::vector<Event>& events, std::string& err);

// Writes a complete .evt file (header.n_events is overwritten with events.size()).
bool write_evt(const std::string& path, EvtHeader header, std::span<const Event> events, std::string& err);

}  // namespace mmsim
