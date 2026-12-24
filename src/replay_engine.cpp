#include "orderflow/replay_engine.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string_view>
#include <thread>

#include "orderflow/fast_order_book.hpp"
#include "orderflow/order_book.hpp"

namespace orderflow {
namespace {

// Checkpoint layout, all integers little-endian:
//   magic, u32 version, u64 stream offset, u8 has_symbol [+ string],
//   u64 messages, book_events, filtered, by_status[...], last_timestamp,
//   u32 symbols, {u16 locate, string}, u32 books,
//   {u16 locate, u64 orders, {u64 id, u64 timestamp, u64 price, u32 quantity, u8 side}},
//   u64 FNV-1a of everything above
// where string = u16 length + bytes.
constexpr std::string_view kMagic = "OFCKPT";
constexpr std::uint32_t kVersion = 1;
constexpr std::size_t kLocates = std::size_t{1} << 16;
constexpr std::size_t kMaxSymbol = 64;
constexpr std::uint64_t kHashSeed = 14695981039346656037ULL;

std::uint64_t fnv(std::uint64_t hash, unsigned char byte) {
    return (hash ^ byte) * 1099511628211ULL;
}

struct Writer {
    std::ostream& out;
    std::uint64_t hash{kHashSeed};

    void byte(unsigned char b) {
        hash = fnv(hash, b);
        out.put(static_cast<char>(b));
    }
    void number(std::uint64_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) byte(static_cast<unsigned char>((value >> (8 * i)) & 0xFF));
    }
    void text(std::string_view s) {
        number(s.size(), 2);
        for (const char c : s) byte(static_cast<unsigned char>(c));
    }
};

[[noreturn]] void fail(const char* what) {
    throw std::runtime_error(std::string("checkpoint: ") + what);
}

struct Reader {
    std::istream& in;
    std::uint64_t hash{kHashSeed};

    unsigned char byte() {
        const auto c = in.get();
        if (c == std::istream::traits_type::eof()) fail("truncated");
        hash = fnv(hash, static_cast<unsigned char>(c));
        return static_cast<unsigned char>(c);
    }
    std::uint64_t number(int bytes) {
        std::uint64_t value = 0;
        for (int i = 0; i < bytes; ++i) value |= std::uint64_t{byte()} << (8 * i);
        return value;
    }
    std::string text() {
        const std::uint64_t length = number(2);
        if (length > kMaxSymbol) fail("symbol too long");
        std::string s;
        for (std::uint64_t i = 0; i < length; ++i) s += static_cast<char>(byte());
        return s;
    }
};

}  // namespace

template <OrderBookLike Book>
ReplayEngine<Book>::ReplayEngine(std::istream& in, ReplayOptions options)
    : in_(in), reader_(in), options_(std::move(options)), books_(kLocates) {
    if (!std::isfinite(options_.speed) || options_.speed < 0)
        throw std::invalid_argument("replay speed must be a finite number >= 0");
}

template <OrderBookLike Book>
bool ReplayEngine<Book>::nextEvent(Event& event) {
    std::span<const std::byte> message;
    while (reader_.next(message)) {
        ++stats_.messages;
        prefetchUpcoming();
        if (parser_.parse(message, event) != ParseStatus::Event) continue;
        if (options_.symbol && parser_.symbol(event.instrument) != *options_.symbol) {
            ++stats_.filtered;
            continue;
        }
        ++stats_.book_events;
        stats_.last_timestamp = event.timestamp;
        if (options_.speed > 0) pace(event.timestamp);
        return true;
    }
    return false;
}

// Called once per message, right after it was taken from the reader.
template <OrderBookLike Book>
void ReplayEngine<Book>::prefetchUpcoming() {
    if constexpr (requires(const Book& book, const Event& e, std::uint32_t hint) {
                      book.prefetch(e, 0, hint);
                  }) {
        constexpr std::uint64_t kDistance = kPrefetchStep * (Book::kPrefetchStages + 1);
        static_assert(kDistance < kUpcoming);
        ++consumed_;
        peeked_ = std::max(peeked_, consumed_);
        std::span<const std::byte> message;
        while (peeked_ < consumed_ + kDistance && reader_.peek(message)) {
            Upcoming& next = upcoming_[peeked_++ % kUpcoming];
            next.book = nullptr;
            if (peek_parser_.parse(message, next.event) != ParseStatus::Event) continue;
            next.book = books_[next.event.instrument].get();
            if (!next.book) continue;
            for (std::size_t line = 0; line < sizeof(Book); line += 64)
                __builtin_prefetch(reinterpret_cast<const char*>(next.book) + line);
        }
        for (int stage = 0; stage < Book::kPrefetchStages; ++stage) {
            const std::uint64_t ahead =
                consumed_ +
                kPrefetchStep * static_cast<std::uint64_t>(Book::kPrefetchStages - stage) - 1;
            Upcoming& next = upcoming_[ahead % kUpcoming];
            if (ahead < peeked_ && next.book) next.book->prefetch(next.event, stage, next.hint);
        }
    }
}

template <OrderBookLike Book>
void ReplayEngine<Book>::pace(Timestamp timestamp) {
    if (!pace_origin_) {
        pace_origin_ = timestamp;
        pace_start_ = std::chrono::steady_clock::now();
    }
    if (timestamp <= *pace_origin_) return;
    // Capped so that a tiny speed cannot overflow the clock's integer duration.
    const double nanos =
        std::min(static_cast<double>(timestamp - *pace_origin_) / options_.speed, 1e18);
    std::this_thread::sleep_until(pace_start_ +
                                  std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      std::chrono::duration<double, std::nano>(nanos)));
}

template <OrderBookLike Book>
void ReplayEngine<Book>::saveCheckpoint(std::ostream& out) const {
    Writer w{out};
    for (const char c : kMagic) w.byte(static_cast<unsigned char>(c));
    w.number(kVersion, 4);
    w.number(reader_.offset(), 8);
    w.number(options_.symbol.has_value(), 1);
    if (options_.symbol) w.text(*options_.symbol);

    w.number(stats_.messages, 8);
    w.number(stats_.book_events, 8);
    w.number(stats_.filtered, 8);
    for (const std::uint64_t count : stats_.by_status) w.number(count, 8);
    w.number(stats_.last_timestamp, 8);

    std::uint32_t symbols = 0;
    std::uint32_t books = 0;
    for (std::size_t i = 0; i < kLocates; ++i) {
        symbols += !parser_.symbol(static_cast<InstrumentId>(i)).empty();
        books += books_[i] != nullptr;
    }
    w.number(symbols, 4);
    for (std::size_t i = 0; i < kLocates; ++i) {
        const std::string_view symbol = parser_.symbol(static_cast<InstrumentId>(i));
        if (symbol.empty()) continue;
        w.number(i, 2);
        w.text(symbol);
    }
    w.number(books, 4);
    for (std::size_t i = 0; i < kLocates; ++i) {
        const Book* book = books_[i].get();
        if (!book) continue;
        w.number(i, 2);
        w.number(book->orderCount(), 8);
        for (const Side side : {Side::Buy, Side::Sell}) {
            book->forEachOrder(side, [&w](const Order& o) {
                w.number(o.id, 8);
                w.number(o.timestamp, 8);
                w.number(static_cast<std::uint64_t>(o.price), 8);
                w.number(o.quantity, 4);
                w.number(static_cast<std::uint64_t>(o.side), 1);
            });
        }
    }
    w.number(w.hash, 8);
    out.flush();
    if (!out) fail("write failed");
}

template <OrderBookLike Book>
void ReplayEngine<Book>::loadCheckpoint(std::istream& in) {
    // Everything is read into locals and committed only once it has all been validated.
    Reader r{in};
    for (const char c : kMagic)
        if (r.byte() != static_cast<unsigned char>(c)) fail("not a checkpoint file");
    if (r.number(4) != kVersion) fail("unsupported version");
    const std::uint64_t offset = r.number(8);

    const std::uint64_t has_symbol = r.number(1);
    if (has_symbol > 1) fail("corrupt symbol filter");
    std::optional<std::string> filter;
    if (has_symbol) filter = r.text();
    if (filter != options_.symbol) fail("saved with a different symbol filter");

    ReplayStats stats;
    stats.messages = r.number(8);
    stats.book_events = r.number(8);
    stats.filtered = r.number(8);
    std::uint64_t statuses = 0;
    for (std::uint64_t& count : stats.by_status) statuses += count = r.number(8);
    stats.last_timestamp = r.number(8);
    if (statuses != stats.book_events || stats.book_events > stats.messages ||
        stats.filtered > stats.messages - stats.book_events)
        fail("inconsistent counters");

    ItchParser parser;
    const std::uint64_t symbols = r.number(4);
    if (symbols > kLocates) fail("too many symbols");
    for (std::uint64_t i = 0; i < symbols; ++i) {
        const auto locate = static_cast<InstrumentId>(r.number(2));
        const std::string symbol = r.text();
        parser.setSymbol(locate, symbol);
    }

    std::vector<std::unique_ptr<Book>> books(kLocates);
    const std::uint64_t book_count = r.number(4);
    if (book_count > kLocates) fail("too many instruments");
    for (std::uint64_t i = 0; i < book_count; ++i) {
        auto& slot = books[r.number(2)];
        if (slot) fail("duplicate instrument");
        slot = std::make_unique<Book>();
        // No reservation from this count: a bogus one just runs into the end of input.
        const std::uint64_t orders = r.number(8);
        for (std::uint64_t n = 0; n < orders; ++n) {
            Order order;
            order.id = r.number(8);
            order.timestamp = r.number(8);
            order.price = static_cast<Price>(r.number(8));
            order.quantity = static_cast<Quantity>(r.number(4));
            const std::uint64_t side = r.number(1);
            if (side > 1) fail("invalid side");
            order.side = static_cast<Side>(side);
            if (slot->addOrder(order) != BookStatus::Ok) fail("invalid order");
        }
    }
    const std::uint64_t expected = r.hash;
    if (r.number(8) != expected) fail("checksum mismatch");
    if (in.peek() != std::istream::traits_type::eof()) fail("trailing data");

    in_.clear();
    const auto position = in_.tellg();
    in_.seekg(0, std::ios::end);
    const auto size = in_.tellg();
    in_.seekg(position);
    if (!in_ || size < 0) fail("input stream is not seekable");
    if (offset > static_cast<std::uint64_t>(size)) fail("stream offset is beyond the input");

    reader_.seek(offset);
    parser_ = std::move(parser);
    books_ = std::move(books);
    stats_ = stats;
    pace_origin_.reset();
    consumed_ = peeked_ = 0;
}

template class ReplayEngine<OrderBook>;
template class ReplayEngine<FastOrderBook>;

}  // namespace orderflow
