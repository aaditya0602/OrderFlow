#include <gtest/gtest.h>

#include <bit>
#include <limits>
#include <random>
#include <vector>

#include "../benchmarks/workload.hpp"
#include "orderflow/fast_order_book.hpp"
#include "orderflow/order_book.hpp"

namespace orderflow {
namespace {

Order makeOrder(OrderId id, Side side, Price price, Quantity quantity = 100) {
    return {id, id * 10, price, quantity, side};
}

std::vector<OrderId> ids(const FastOrderBook& book, Side side) {
    std::vector<OrderId> out;
    book.forEachOrder(side, [&out](const Order& o) { out.push_back(o.id); });
    return out;
}

template <class Book>
std::vector<Order> orders(const Book& book, Side side) {
    std::vector<Order> out;
    book.forEachOrder(side, [&out](const Order& o) { out.push_back(o); });
    return out;
}

// Applies every operation to both books and requires them to agree.
class Lockstep {
public:
    explicit Lockstep(std::size_t expected_orders) : fast_(expected_orders) {}

    BookStatus apply(const Event& event) {
        const BookStatus status = applyEvent(slow_, event);
        EXPECT_EQ(applyEvent(fast_, event), status);
        EXPECT_EQ(fast_.getBestBid(), slow_.getBestBid());
        EXPECT_EQ(fast_.getBestAsk(), slow_.getBestAsk());
        EXPECT_EQ(fast_.orderCount(), slow_.orderCount());
        for (const Side side : {Side::Buy, Side::Sell})
            EXPECT_EQ(fast_.levelCount(side), slow_.levelCount(side));
        return status;
    }

    void compareFully() const {
        EXPECT_TRUE(fast_.checkInvariants());
        EXPECT_TRUE(slow_.checkInvariants());
        EXPECT_EQ(stateHash(fast_), stateHash(slow_));
        EXPECT_EQ(fast_.getSpread(), slow_.getSpread());
        for (const Side side : {Side::Buy, Side::Sell}) {
            EXPECT_EQ(fast_.bestOrder(side), slow_.bestOrder(side));
            EXPECT_EQ(fast_.getMarketDepth(side, 5), slow_.getMarketDepth(side, 5));
            EXPECT_EQ(fast_.getMarketDepth(side, 1'000'000), slow_.getMarketDepth(side, 1'000'000));
            EXPECT_EQ(orders(fast_, side), orders(slow_, side));  // includes timestamps
        }
    }

    const FastOrderBook& fast() const { return fast_; }
    const OrderBook& slow() const { return slow_; }

private:
    FastOrderBook fast_;
    OrderBook slow_;
};

TEST(FastOrderBook, EmptyBook) {
    const FastOrderBook book(0);
    EXPECT_FALSE(book.getBestBid());
    EXPECT_FALSE(book.getBestAsk());
    EXPECT_FALSE(book.getSpread());
    EXPECT_FALSE(book.bestOrder(Side::Buy));
    EXPECT_FALSE(book.findOrder(0));
    EXPECT_TRUE(book.getMarketDepth(Side::Sell, 10).empty());
    EXPECT_TRUE(book.checkInvariants());
}

TEST(FastOrderBook, StatusPrecedence) {
    FastOrderBook book;
    ASSERT_EQ(book.addOrder(makeOrder(1, Side::Buy, 100)), BookStatus::Ok);
    ASSERT_EQ(book.addOrder(makeOrder(2, Side::Buy, 100)), BookStatus::Ok);
    const std::uint64_t before = stateHash(book);

    EXPECT_EQ(book.addOrder(makeOrder(1, Side::Buy, 0, 0)), BookStatus::InvalidQuantity);
    EXPECT_EQ(book.addOrder(makeOrder(1, Side::Buy, -5)), BookStatus::InvalidPrice);
    EXPECT_EQ(book.addOrder(makeOrder(1, Side::Sell, 100)), BookStatus::DuplicateOrderId);
    EXPECT_EQ(book.cancelOrder(9, 0), BookStatus::UnknownOrderId);
    EXPECT_EQ(book.cancelOrder(1, 0), BookStatus::InvalidQuantity);
    EXPECT_EQ(book.executeOrder(1, 101), BookStatus::InvalidQuantity);
    EXPECT_EQ(book.deleteOrder(9), BookStatus::UnknownOrderId);
    EXPECT_EQ(book.replaceOrder(9, 1, 0, 0, 0), BookStatus::UnknownOrderId);
    EXPECT_EQ(book.replaceOrder(1, 2, 0, 0, 0), BookStatus::InvalidQuantity);
    EXPECT_EQ(book.replaceOrder(1, 2, 0, 1, 0), BookStatus::InvalidPrice);
    EXPECT_EQ(book.replaceOrder(1, 2, 1, 1, 0), BookStatus::DuplicateOrderId);

    EXPECT_EQ(stateHash(book), before);
    EXPECT_TRUE(book.checkInvariants());
}

TEST(FastOrderBook, FifoSurvivesRemovalAndReplace) {
    FastOrderBook book;
    for (OrderId id = 1; id <= 5; ++id) book.addOrder(makeOrder(id, Side::Sell, 100));
    book.deleteOrder(3);                      // middle
    book.deleteOrder(1);                      // head
    book.cancelOrder(2, 50);                  // keeps priority
    book.replaceOrder(4, 4, 100, 100, 7);     // same id and price, loses priority
    book.replaceOrder(2, 1000, 100, 100, 8);  // new id
    EXPECT_EQ(ids(book, Side::Sell), (std::vector<OrderId>{5, 4, 1000}));
    EXPECT_EQ(book.findOrder(4)->timestamp, 7U);
    EXPECT_TRUE(book.checkInvariants());
}

TEST(FastOrderBook, GrowsPastExpectedOrders) {
    FastOrderBook book(1);
    const std::size_t initial = book.capacity();
    for (OrderId id = 0; id < 10'000; ++id) {
        const Side side = id % 2 == 0 ? Side::Buy : Side::Sell;
        const Price price = (side == Side::Buy ? 1'000 : 2'000) + static_cast<Price>(id % 97);
        ASSERT_EQ(book.addOrder(makeOrder(id, side, price)), BookStatus::Ok);
        if (std::has_single_bit(id)) {
            ASSERT_TRUE(book.checkInvariants());
        }
    }
    EXPECT_GT(book.capacity(), initial);
    EXPECT_TRUE(book.checkInvariants());
    for (OrderId id = 0; id < 10'000; ++id) ASSERT_EQ(book.findOrder(id)->id, id);
}

TEST(FastOrderBook, DuplicateAddOnFullPoolDoesNotGrow) {
    FastOrderBook book(16);
    for (OrderId id = 0; id < book.capacity(); ++id) book.addOrder(makeOrder(id, Side::Buy, 100));
    const std::size_t full = book.capacity();
    ASSERT_EQ(book.orderCount(), full);
    EXPECT_EQ(book.addOrder(makeOrder(0, Side::Buy, 100)), BookStatus::DuplicateOrderId);
    EXPECT_EQ(book.replaceOrder(0, 999, 100, 1, 0), BookStatus::Ok);
    EXPECT_EQ(book.capacity(), full);
    EXPECT_TRUE(book.checkInvariants());
}

TEST(FastOrderBook, ReusesSlots) {
    FastOrderBook book(64);
    const std::size_t capacity = book.capacity();
    OrderId next = 0;
    for (int round = 0; round < 200; ++round) {
        const OrderId first = next;
        for (; next < first + capacity; ++next)
            ASSERT_EQ(book.addOrder(makeOrder(next, Side::Buy, 1 + static_cast<Price>(next % 7))),
                      BookStatus::Ok);
        for (OrderId id = first; id < next; ++id) ASSERT_EQ(book.deleteOrder(id), BookStatus::Ok);
    }
    EXPECT_EQ(book.capacity(), capacity);
    EXPECT_EQ(book.orderCount(), 0U);
    EXPECT_TRUE(book.checkInvariants());
}

TEST(FastOrderBook, CopyIsIndependent) {
    FastOrderBook book;
    for (OrderId id = 1; id <= 50; ++id)
        book.addOrder(makeOrder(id, Side::Buy, static_cast<Price>(id)));
    FastOrderBook copy = book;
    const std::uint64_t before = stateHash(book);
    for (OrderId id = 1; id <= 50; id += 2) copy.deleteOrder(id);
    EXPECT_EQ(stateHash(book), before);
    EXPECT_TRUE(book.checkInvariants());
    EXPECT_TRUE(copy.checkInvariants());
}

// Ids whose hashes share the top bits share a home slot in every table up to
// 1024 slots, including one at the very end so that probing wraps around.
std::vector<OrderId> collidingIds(std::uint32_t top_bits, std::size_t count) {
    std::vector<OrderId> out;
    for (OrderId id = 0; out.size() < count; ++id)
        if (FastOrderBook::hashId(id) >> 22 == top_bits) out.push_back(id);
    return out;
}

TEST(FastOrderBook, AdversarialIds) {
    std::vector<std::vector<OrderId>> sets = {collidingIds(0, 300), collidingIds(1023, 300)};
    // Two adjacent home slots, interleaved: backward shift must respect homes.
    std::vector<OrderId> mixed;
    const auto a = collidingIds(1022, 150);
    const auto b = collidingIds(1023, 150);
    for (std::size_t i = 0; i < a.size(); ++i) mixed.insert(mixed.end(), {a[i], b[i]});
    sets.push_back(mixed);

    std::vector<OrderId> sequential, huge, strided;
    for (OrderId i = 0; i < 300; ++i) {
        sequential.push_back(i);
        huge.push_back(std::numeric_limits<OrderId>::max() - i);
        strided.push_back(i << 48);
    }
    sets.insert(sets.end(), {sequential, huge, strided});

    std::mt19937_64 rng(7);
    for (auto& set : sets) {
        Lockstep books(16);
        for (const OrderId id : set)
            books.apply({.id = id, .price = 100, .quantity = 5, .type = EventType::Add});
        books.compareFully();
        // Remove and reinsert in random order so holes open anywhere in the cluster.
        for (int i = 0; i < 2'000; ++i) {
            const OrderId id = set[rng() % set.size()];
            if (books.fast().findOrder(id)) {
                books.apply({.id = id, .type = EventType::Delete});
            } else {
                books.apply({.id = id, .price = 100, .quantity = 5, .type = EventType::Add});
            }
            if (i % 50 == 0) books.compareFully();
        }
        books.compareFully();
        if (HasFailure()) return;
    }
}

TEST(FastOrderBook, LevelsInsertedAndRemovedAnywhere) {
    for (const Side side : {Side::Buy, Side::Sell}) {
        Lockstep books(16);
        OrderId id = 0;
        const auto add = [&](Price price) {
            books.apply(
                {.id = ++id, .price = price, .quantity = 1, .type = EventType::Add, .side = side});
        };
        for (Price p = 0; p < 40; ++p) add(1'000 + 10 * p);  // ascending
        for (Price p = 0; p < 40; ++p) add(990 - 10 * p);    // descending
        for (Price p = 0; p < 80; ++p) add(605 + 10 * p);    // between existing ones
        add(1);
        add(std::numeric_limits<Price>::max());
        books.compareFully();
        for (const OrderId first : {1U, 60U, 120U, 161U})
            for (OrderId i = first; i < first + 20 && i <= id; ++i)
                books.apply({.id = i, .type = EventType::Delete});
        books.compareFully();
    }
}

struct FuzzParams {
    const char* name;
    std::uint64_t seed;
    std::size_t target;     // active orders the mix hovers around
    std::uint64_t prices;   // distinct prices per side
    std::uint64_t invalid;  // percent of operations made invalid on purpose
    bool bursts;            // alternate long runs of adds and removals
    int operations;
};

class FastOrderBookFuzz : public testing::TestWithParam<FuzzParams> {};

TEST_P(FastOrderBookFuzz, MatchesBaseline) {
    const FuzzParams& p = GetParam();
    std::mt19937_64 rng(p.seed);
    const auto below = [&rng](std::uint64_t n) { return rng() % n; };
    Lockstep books(16);
    std::vector<OrderId> known;  // may contain dead ids, which are then invalid operations
    bool filling = true;
    std::size_t rejected = 0;
    // Events in flight between prefetch stages while the book changes under them.
    struct Upcoming {
        Event event;
        std::uint32_t hint{};
    };
    Upcoming upcoming[FastOrderBook::kPrefetchStages];

    for (int i = 0; i < p.operations; ++i) {
        const std::size_t active = books.slow().orderCount();
        if (active >= p.target) filling = false;
        if (active <= p.target / 10) filling = true;
        const std::uint64_t add_percent = p.bursts ? (filling ? 90 : 5) : (filling ? 60 : 20);

        // Ranges overlap in the middle, so the books are often crossed.
        const Side side = below(2) == 0 ? Side::Buy : Side::Sell;
        const Price price =
            static_cast<Price>(1 + below(p.prices) + (side == Side::Sell ? p.prices / 2 : 0));
        Event e{.timestamp = static_cast<Timestamp>(i),
                .id = known.empty() ? 0 : known[below(known.size())],
                .new_id = rng(),
                .price = price,
                .quantity = static_cast<Quantity>(1 + below(50)),
                .side = side};
        if (known.empty() || below(100) < add_percent) {
            e.type = EventType::Add;
            e.id = rng();
        } else {
            constexpr EventType kTypes[] = {EventType::Cancel, EventType::Delete, EventType::Delete,
                                            EventType::Execute, EventType::Replace};
            e.type = kTypes[below(std::size(kTypes))];
            if (e.type == EventType::Replace && below(4) == 0) e.new_id = e.id;
        }
        if (below(100) < p.invalid) {
            switch (below(4)) {
                case 0: e.quantity = 0; break;
                case 1: e.price = -static_cast<Price>(below(3)); break;
                case 2: e.id = known.empty() ? e.id : known[below(known.size())]; break;
                case 3: e.new_id = known.empty() ? e.id : known[below(known.size())]; break;
            }
        }

        upcoming[i % FastOrderBook::kPrefetchStages] = {e};
        for (int stage = 0; stage < FastOrderBook::kPrefetchStages && stage <= i; ++stage) {
            Upcoming& next = upcoming[(i - stage) % FastOrderBook::kPrefetchStages];
            books.fast().prefetch(next.event, stage, next.hint);
        }

        const BookStatus status = books.apply(e);
        rejected += status != BookStatus::Ok;
        if (status == BookStatus::Ok && e.type == EventType::Add) known.push_back(e.id);
        if (status == BookStatus::Ok && e.type == EventType::Replace) known.push_back(e.new_id);
        if (known.size() > books.slow().orderCount() * 5 / 4 + 16) {
            std::erase_if(known, [&](OrderId id) { return !books.slow().findOrder(id); });
        }
        if (i % 512 == 0) books.compareFully();
        if (HasFailure()) FAIL() << p.name << " diverged at operation " << i;
    }
    books.compareFully();
    EXPECT_GT(rejected, 0U);
    EXPECT_LT(rejected, static_cast<std::size_t>(p.operations) * 3 / 4);
}

INSTANTIATE_TEST_SUITE_P(
    Mixes, FastOrderBookFuzz,
    testing::Values(FuzzParams{"tiny", 1, 12, 4, 10, false, 60'000},
                    FuzzParams{"one_level", 2, 200, 1, 5, false, 40'000},
                    FuzzParams{"few_levels", 3, 500, 10, 5, false, 60'000},
                    FuzzParams{"many_levels", 4, 1'000, 100'000, 5, false, 60'000},
                    FuzzParams{"cancel_bursts", 5, 1'500, 200, 2, true, 60'000},
                    FuzzParams{"mostly_invalid", 6, 300, 50, 70, false, 60'000}),
    [](const auto& test) { return test.param.name; });

TEST(Workload, EveryEventIsAcceptedAndSeedIsReproducible) {
    for (const bench::Mix mix : {bench::Mix::Balanced, bench::Mix::CancelBurst}) {
        for (const std::uint32_t depth : {64U, 20'000U}) {
            const bench::WorkloadParams params{.events = 20'000,
                                               .active_orders = 1'000,
                                               .instruments = 3,
                                               .mix = mix,
                                               .depth_ticks = depth};
            const bench::Workload workload = bench::makeWorkload(params);
            EXPECT_EQ(workload.warmup.size(), params.active_orders);
            EXPECT_EQ(workload.events.size(), params.events);
            EXPECT_EQ(workload.events, bench::makeWorkload(params).events);

            std::vector<Lockstep> books;
            for (int i = 0; i < params.instruments; ++i) books.emplace_back(16);
            for (const auto* events : {&workload.warmup, &workload.events})
                for (const Event& e : *events)
                    ASSERT_EQ(books[e.instrument - 1U].apply(e), BookStatus::Ok);
            std::size_t active = 0;
            for (const Lockstep& book : books) {
                book.compareFully();
                active += book.fast().orderCount();
                const auto spread = book.fast().getSpread();
                EXPECT_TRUE(!spread || *spread > 0);
            }
            EXPECT_GT(active, params.active_orders / 3);
            EXPECT_LT(active, params.active_orders * 2);
        }
    }
}

}  // namespace
}  // namespace orderflow
