#pragma once

#include <array>
#include <cstddef>
#include <istream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "orderflow/event.hpp"

namespace orderflow {

enum class ParseStatus : std::uint8_t {
    Event,        // `out` holds a book-mutating event: A F E C X D U
    NonBook,      // known ITCH 5.0 message that does not change the displayed book
    Unsupported,  // unknown message type
    Malformed,    // known type, but wrong length or an invalid field
};

struct ItchStats {
    std::array<std::uint64_t, 256> by_type{};  // indexed by message type byte
    std::uint64_t events{};
    std::uint64_t non_book{};
    std::uint64_t unsupported{};
    std::uint64_t malformed{};
    std::uint64_t non_printable_executions{};  // 'C' with printable == 'N'
};

// Decodes single NASDAQ TotalView-ITCH 5.0 messages (big-endian, fixed layout).
class ItchParser {
public:
    ParseStatus parse(std::span<const std::byte> message, Event& out);

    // Stock directory ('R'), empty / nullopt if not seen yet.
    std::string_view symbol(InstrumentId locate) const;
    std::optional<InstrumentId> locate(std::string_view symbol) const;
    void setSymbol(InstrumentId locate, std::string_view symbol);

    const ItchStats& stats() const { return stats_; }

private:
    std::vector<std::string> symbols_;  // indexed by locate code
    ItchStats stats_;
};

// Splits a NASDAQ sample file into messages. Each is preceded by a 2-byte
// big-endian length; a zero length marks the end of the session.
class ItchFrameReader {
public:
    explicit ItchFrameReader(std::istream& in, std::size_t buffer_size = std::size_t{1} << 20);

    // Next message, valid until the following call. False at end of input.
    bool next(std::span<const std::byte>& message);

    // Walks ahead of next() through messages that are already buffered, without
    // consuming them or reading input. False if there are none for now.
    bool peek(std::span<const std::byte>& message);

    // Stream offset of the next unread frame, for checkpoints.
    std::uint64_t offset() const { return offset_; }
    void seek(std::uint64_t offset);

    // True if the input ended inside a frame.
    bool truncated() const { return truncated_; }

private:
    bool ensure(std::size_t bytes);

    std::istream& in_;
    std::vector<std::byte> buffer_;
    std::size_t begin_{};
    std::size_t peek_{};  // never before begin_
    std::size_t end_{};
    std::uint64_t offset_{};
    bool truncated_{};
};

}  // namespace orderflow
