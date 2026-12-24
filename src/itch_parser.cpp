#include "orderflow/itch_parser.hpp"

#include <algorithm>
#include <bit>
#include <cstring>

namespace orderflow {
namespace {

// Message length in bytes, including the type byte; 0 for unknown types.
constexpr auto kLengths = [] {
    std::array<std::uint8_t, 256> t{};
    t['S'] = 12, t['R'] = 39, t['H'] = 25, t['Y'] = 20, t['L'] = 26, t['V'] = 35;
    t['W'] = 12, t['K'] = 28, t['J'] = 35, t['h'] = 21, t['A'] = 36, t['F'] = 40;
    t['E'] = 31, t['C'] = 36, t['X'] = 23, t['D'] = 19, t['U'] = 35, t['P'] = 44;
    t['Q'] = 40, t['B'] = 19, t['I'] = 50, t['N'] = 20, t['O'] = 48;
    return t;
}();

// Big-endian load from a possibly unaligned address.
template <class T>
inline T load(const std::byte* p) {
    T value;
    std::memcpy(&value, p, sizeof value);
    if constexpr (std::endian::native == std::endian::little) {
        if constexpr (sizeof(T) == 2) value = __builtin_bswap16(value);
        if constexpr (sizeof(T) == 4) value = __builtin_bswap32(value);
        if constexpr (sizeof(T) == 8) value = __builtin_bswap64(value);
    }
    return value;
}

constexpr auto load16 = load<std::uint16_t>;
constexpr auto load32 = load<std::uint32_t>;
constexpr auto load64 = load<std::uint64_t>;

}  // namespace

ParseStatus ItchParser::parse(std::span<const std::byte> message, Event& out) {
    const auto malformed = [this] {
        ++stats_.malformed;
        return ParseStatus::Malformed;
    };
    if (message.empty()) return malformed();

    const std::byte* p = message.data();
    const auto type = std::to_integer<std::uint8_t>(p[0]);
    ++stats_.by_type[type];
    if (kLengths[type] == 0) {
        ++stats_.unsupported;
        return ParseStatus::Unsupported;
    }
    if (message.size() != kLengths[type]) return malformed();

    Event event;
    switch (type) {
        case 'A':
        case 'F': {
            const auto side = static_cast<char>(p[19]);
            if (side != 'B' && side != 'S') return malformed();
            event.type = EventType::Add;
            event.side = side == 'B' ? Side::Buy : Side::Sell;
            event.quantity = load32(p + 20);
            event.price = load32(p + 32);
            break;
        }
        case 'C':
            if (static_cast<char>(p[31]) == 'N') ++stats_.non_printable_executions;
            event.price = load32(p + 32);
            [[fallthrough]];
        case 'E':
            event.type = EventType::Execute;
            event.quantity = load32(p + 19);
            break;
        case 'X':
            event.type = EventType::Cancel;
            event.quantity = load32(p + 19);
            break;
        case 'D': event.type = EventType::Delete; break;
        case 'U':
            event.type = EventType::Replace;
            event.new_id = load64(p + 19);
            event.quantity = load32(p + 27);
            event.price = load32(p + 31);
            break;
        case 'R': {
            std::string_view name(reinterpret_cast<const char*>(p + 11), 8);
            name = name.substr(0, name.find_last_not_of(' ') + 1);
            setSymbol(load16(p + 1), name);
            [[fallthrough]];
        }
        default: ++stats_.non_book; return ParseStatus::NonBook;
    }

    event.instrument = load16(p + 1);
    event.timestamp = (Timestamp{load16(p + 5)} << 32) | load32(p + 7);
    event.id = load64(p + 11);
    out = event;
    ++stats_.events;
    return ParseStatus::Event;
}

std::string_view ItchParser::symbol(InstrumentId locate) const {
    return locate < symbols_.size() ? std::string_view(symbols_[locate]) : std::string_view();
}

std::optional<InstrumentId> ItchParser::locate(std::string_view symbol) const {
    if (symbol.empty()) return std::nullopt;
    const auto it = std::find(symbols_.begin(), symbols_.end(), symbol);
    if (it == symbols_.end()) return std::nullopt;
    return static_cast<InstrumentId>(it - symbols_.begin());
}

void ItchParser::setSymbol(InstrumentId locate, std::string_view symbol) {
    // Reserve every locate code up front so views returned by symbol() are not moved.
    if (symbols_.empty()) symbols_.reserve(std::size_t{1} << 16);
    if (locate >= symbols_.size()) symbols_.resize(std::size_t{locate} + 1);
    symbols_[locate] = symbol;
}

ItchFrameReader::ItchFrameReader(std::istream& in, std::size_t buffer_size)
    : in_(in), buffer_(std::max<std::size_t>(buffer_size, 2)) {}

bool ItchFrameReader::ensure(std::size_t bytes) {
    if (end_ - begin_ >= bytes) return true;
    std::memmove(buffer_.data(), buffer_.data() + begin_, end_ - begin_);
    end_ -= begin_;
    peek_ -= begin_;
    begin_ = 0;
    if (buffer_.size() < bytes) buffer_.resize(bytes);
    while (end_ < bytes && in_) {
        in_.read(reinterpret_cast<char*>(buffer_.data() + end_),
                 static_cast<std::streamsize>(buffer_.size() - end_));
        end_ += static_cast<std::size_t>(in_.gcount());
    }
    return end_ >= bytes;
}

bool ItchFrameReader::next(std::span<const std::byte>& message) {
    if (!ensure(2)) {
        truncated_ = end_ != begin_;
        return false;
    }
    const std::size_t length = load16(buffer_.data() + begin_);
    if (length == 0) return false;
    if (!ensure(2 + length)) {
        truncated_ = true;
        return false;
    }
    message = {buffer_.data() + begin_ + 2, length};
    begin_ += 2 + length;
    peek_ = std::max(peek_, begin_);
    offset_ += 2 + length;
    return true;
}

bool ItchFrameReader::peek(std::span<const std::byte>& message) {
    if (end_ - peek_ < 2) return false;
    const std::size_t length = load16(buffer_.data() + peek_);
    if (length == 0 || end_ - peek_ < 2 + length) return false;
    message = {buffer_.data() + peek_ + 2, length};
    peek_ += 2 + length;
    return true;
}

void ItchFrameReader::seek(std::uint64_t offset) {
    in_.clear();
    in_.seekg(static_cast<std::streamoff>(offset));
    begin_ = peek_ = end_ = 0;
    offset_ = offset;
    truncated_ = false;
}

}  // namespace orderflow
