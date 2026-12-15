#include "mmsim/event_reader.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <system_error>

namespace mmsim {

namespace {
constexpr std::size_t kIoBufBytes = std::size_t{1} << 20;

bool validate_header(const EvtHeader& h, std::uint64_t file_size, std::string& err) {
    if (std::memcmp(h.magic, kEvtMagic, sizeof h.magic) != 0) {
        err = "bad .evt magic";
        return false;
    }
    if (h.version != kEvtVersion) {
        err = "unsupported .evt version " + std::to_string(h.version);
        return false;
    }
    const std::uint64_t expected = sizeof(EvtHeader) + h.n_events * sizeof(Event);
    if (file_size != expected) {
        err = "file size " + std::to_string(file_size) + " != header-implied " + std::to_string(expected);
        return false;
    }
    return true;
}

bool file_size_of(const std::string& path, std::uint64_t& size, std::string& err) {
    std::error_code ec;
    const auto s = std::filesystem::file_size(path, ec);
    if (ec) {
        err = "cannot stat " + path + ": " + ec.message();
        return false;
    }
    size = static_cast<std::uint64_t>(s);
    return true;
}
}  // namespace

EventReader::EventReader(std::size_t chunk_events)
    : iobuf_(new char[kIoBufBytes]), chunk_(std::max<std::size_t>(chunk_events, 1)) {}

std::string_view EventReader::symbol() const noexcept {
    std::size_t n = 0;
    while (n < sizeof header_.symbol && header_.symbol[n] != '\0') ++n;
    return {header_.symbol, n};
}

bool EventReader::open(const std::string& path) {
    close();
    error_.clear();
    std::uint64_t size = 0;
    if (!file_size_of(path, size, error_)) return false;
    in_.open(path, std::ios::binary);
    if (!in_) {
        error_ = "cannot open " + path;
        return false;
    }
    // Large stream buffer. Set after open and before any I/O: MSVC's filebuf ignores
    // setbuf on a closed file. Bulk reads of whole chunks bypass it anyway.
    in_.rdbuf()->pubsetbuf(iobuf_.get(), static_cast<std::streamsize>(kIoBufBytes));
    if (!in_.read(reinterpret_cast<char*>(&header_), sizeof header_)) {
        error_ = "truncated .evt header in " + path;
        in_.close();
        return false;
    }
    if (!validate_header(header_, size, error_)) {
        error_ = path + ": " + error_;
        in_.close();
        return false;
    }
    open_ = true;
    return true;
}

void EventReader::close() {
    if (in_.is_open()) in_.close();
    in_.clear();
    open_ = false;
    read_ = 0;
    header_ = EvtHeader{};
}

void EventReader::rewind() {
    if (!in_.is_open()) return;
    in_.clear();
    error_.clear();
    read_ = 0;
    open_ = static_cast<bool>(in_.seekg(static_cast<std::streamoff>(sizeof header_)));
    if (!open_) error_ = "cannot seek in the .evt file";
}

std::size_t EventReader::read(Event* out, std::size_t max) {
    if (!open_) return 0;
    const std::uint64_t want64 = std::min<std::uint64_t>(max, events_remaining());
    const auto want = static_cast<std::size_t>(want64);
    if (want == 0) return 0;
    in_.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(want * sizeof(Event)));
    const auto got_bytes = static_cast<std::size_t>(in_.gcount());
    const std::size_t got = got_bytes / sizeof(Event);
    read_ += got;
    if (got != want) {
        error_ = "short read: file truncated while reading events";
        open_ = false;
    }
    return got;
}

std::span<const Event> EventReader::next_chunk() {
    const std::size_t n = read(chunk_.data(), chunk_.size());
    return {chunk_.data(), n};
}

EvtHeader make_evt_header(std::uint32_t date, std::string_view symbol, double tick_size, double lot_size,
                          std::uint64_t n_events) noexcept {
    EvtHeader h{};
    std::memcpy(h.magic, kEvtMagic, sizeof h.magic);
    h.version = kEvtVersion;
    h.date = date;
    std::memcpy(h.symbol, symbol.data(), std::min(symbol.size(), sizeof h.symbol));
    h.tick_size = tick_size;
    h.lot_size = lot_size;
    h.n_events = n_events;
    return h;
}

bool load_evt(const std::string& path, EvtHeader& header, std::vector<Event>& events, std::string& err) {
    EventReader r(1);
    if (!r.open(path)) {
        err = r.error();
        return false;
    }
    header = r.header();
    events.resize(static_cast<std::size_t>(header.n_events));
    const std::size_t got = r.read(events.data(), events.size());
    if (got != events.size()) {
        err = path + ": " + r.error();
        events.clear();
        return false;
    }
    return true;
}

bool write_evt(const std::string& path, EvtHeader header, std::span<const Event> events, std::string& err) {
    header.n_events = events.size();
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        err = "cannot create " + path;
        return false;
    }
    out.write(reinterpret_cast<const char*>(&header), sizeof header);
    if (!events.empty())
        out.write(reinterpret_cast<const char*>(events.data()),
                  static_cast<std::streamsize>(events.size() * sizeof(Event)));
    out.close();
    if (!out) {
        err = "write failed: " + path;
        return false;
    }
    return true;
}

}  // namespace mmsim
