#pragma once

#include <array>
#include <chrono>
#include <istream>
#include <limits>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "orderflow/book_common.hpp"
#include "orderflow/itch_parser.hpp"

namespace orderflow {

struct ReplayOptions {
    double speed{0.0};                  // 0 = as fast as possible, 1 = original pace, N = N times
    std::optional<std::string> symbol;  // only this security; matched through 'R' messages
};

struct ReplayStats {
    std::uint64_t messages{};
    std::uint64_t book_events{};  // events passed to a book, after filtering
    std::uint64_t filtered{};     // book events for other securities
    std::array<std::uint64_t, kBookStatusCount> by_status{};
    Timestamp last_timestamp{};

    friend bool operator==(const ReplayStats&, const ReplayStats&) = default;
};

// Reconstructs one book per instrument from a framed ITCH stream. Events are
// applied strictly in stream order; timestamps only control pacing. Rejected
// events are counted and skipped.
template <OrderBookLike Book>
class ReplayEngine {
public:
    explicit ReplayEngine(std::istream& in, ReplayOptions options = {});

    // Processes up to max_events book events, then stops cleanly between
    // messages so that run() can be called again. Calls
    // on_event(const Event&, BookStatus, const Book&) after each one.
    template <class Fn>
    void run(Fn&& on_event, std::uint64_t max_events = std::numeric_limits<std::uint64_t>::max()) {
        Event event;
        for (std::uint64_t n = 0; n < max_events && nextEvent(event); ++n) {
            Book& book = bookFor(event.instrument);
            const BookStatus status = applyEvent(book, event);
            ++stats_.by_status[static_cast<std::size_t>(status)];
            on_event(event, status, std::as_const(book));
        }
    }

    // Null if the instrument has had no book events.
    const Book* book(InstrumentId instrument) const { return books_[instrument].get(); }
    const ReplayStats& stats() const { return stats_; }
    const ItchParser& parser() const { return parser_; }
    bool truncated() const { return reader_.truncated(); }

    // A checkpoint holds the stream position, symbol directory, replay counters
    // and every resting order. Loading it into an engine on the same input with
    // the same options and continuing gives the state of an uninterrupted run.
    // Parser statistics are not restored. loadCheckpoint throws
    // std::runtime_error on a corrupt or incompatible checkpoint.
    void saveCheckpoint(std::ostream& out) const;
    void loadCheckpoint(std::istream& in);

private:
    // Next book event that passes the filter, after waiting for its time if paced.
    bool nextEvent(Event& event);
    void pace(Timestamp timestamp);
    void prefetchUpcoming();

    Book& bookFor(InstrumentId instrument) {
        auto& slot = books_[instrument];
        if (!slot) slot = std::make_unique<Book>();
        return *slot;
    }

    std::istream& in_;  // only to bounds-check a checkpoint's stream offset
    ItchFrameReader reader_;
    ItchParser parser_;
    ReplayOptions options_;
    ReplayStats stats_;
    std::vector<std::unique_ptr<Book>> books_;  // indexed by locate code

    // Consecutive events usually belong to different books, so most of them miss the
    // cache. For books that support it, the next messages are decoded early, only to
    // prefetch what they will touch.
    static constexpr std::uint64_t kPrefetchStep = 3;  // messages between two stages
    static constexpr std::size_t kUpcoming = 16;       // more than the distance looked ahead
    struct Upcoming {
        const Book* book{};  // null if there is nothing to prefetch
        Event event;
        std::uint32_t hint{};
    };
    std::array<Upcoming, kUpcoming> upcoming_{};  // ring, indexed by message number
    std::uint64_t consumed_{};
    std::uint64_t peeked_{};
    ItchParser peek_parser_;  // keeps the statistics of parser_ exact

    std::optional<Timestamp> pace_origin_;
    std::chrono::steady_clock::time_point pace_start_;
};

}  // namespace orderflow
