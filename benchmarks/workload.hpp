#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "orderflow/book_common.hpp"
#include "orderflow/event.hpp"
#include "orderflow/order_book.hpp"

namespace orderflow::bench {

enum class Mix : std::uint8_t {
    Balanced,     // adds and removals interleaved at random around the target size
    CancelBurst,  // long runs of removals, half of them at the touch, then refills
};

constexpr std::string_view toString(Mix mix) {
    return mix == Mix::Balanced ? "balanced" : "cancel_burst";
}

struct WorkloadParams {
    std::size_t events = 100'000;
    std::uint64_t seed = 42;
    std::size_t active_orders = 10'000;  // across all instruments
    InstrumentId instruments = 1;
    Mix mix = Mix::Balanced;
    std::uint32_t depth_ticks = 64;  // furthest new order from the touch
};

struct Workload {
    std::vector<Event> warmup;  // adds that build the book up to active_orders
    std::vector<Event> events;  // the part to measure
    std::size_t peak_orders{};  // most orders active at once, across all instruments
};

// Produces events that are all valid when applied in order.
//
// Distances from the touch are the product of two uniforms, so they concentrate
// at the touch with a long tail. Order ids increase across all instruments, as in
// ITCH. Removals pick a uniformly random live order, except executions and half
// of a cancel burst, which take the best one. Uses only integer arithmetic on
// mt19937_64, so a seed gives the same events on every platform.
class WorkloadGenerator {
public:
    explicit WorkloadGenerator(const WorkloadParams& params)
        : params_(params), rng_(params.seed), instruments_(params.instruments) {
        if (params.instruments == 0 || params.active_orders < 2 || params.depth_ticks == 0)
            throw std::invalid_argument("invalid workload parameters");
        position_.reserve(params.active_orders + params.events + 1);
        position_.push_back(0);  // ids start at 1
    }

    Workload generate() {
        Workload workload;
        workload.warmup.reserve(params_.active_orders);
        workload.events.reserve(params_.events);
        out_ = &workload.warmup;
        while (live_.size() < params_.active_orders) add();
        out_ = &workload.events;
        while (workload.events.size() < params_.events)
            params_.mix == Mix::Balanced ? balancedStep() : burstStep();
        workload.peak_orders = peak_;
        return workload;
    }

private:
    static constexpr Price kTick = 100;         // one cent
    static constexpr Price kBaseTick = 50'000;  // $500

    struct Instrument {
        OrderBook book;
        Price mid = kBaseTick;
    };
    struct Live {
        OrderId id;
        InstrumentId instrument;  // index, the locate code is one more
    };

    std::uint64_t below(std::uint64_t n) { return rng_() % n; }
    Quantity randomQuantity() { return static_cast<Quantity>((1 + below(10)) * 100); }

    void balancedStep() {
        const std::uint64_t roll = below(100);
        if (roll < 10) return replace(randomLive());
        if (roll < 14) return cancelPart(randomLive());
        // Drift back to the target size without making the sequence predictable.
        const auto live = static_cast<std::int64_t>(live_.size());
        const auto target = static_cast<std::int64_t>(params_.active_orders);
        const std::int64_t bias = std::clamp<std::int64_t>((target - live) * 500 / target, -25, 25);
        if (static_cast<std::int64_t>(below(100)) < 50 + bias) return add();
        if (live_.empty()) return add();
        if (roll < 28) return executeBest();
        remove(randomLive());
    }

    void burstStep() {
        const std::size_t burst = std::min<std::size_t>(params_.active_orders / 2, 10'000);
        if (live_.size() >= params_.active_orders) draining_ = true;
        if (live_.size() <= params_.active_orders - burst) draining_ = false;
        if (!draining_) return add();
        const std::uint64_t roll = below(100);
        if (roll < 10) return cancelPart(randomLive());
        if (roll < 55) return remove(randomLive());
        remove(bestLive());
    }

    void add() {
        const auto instrument = static_cast<InstrumentId>(below(instruments_.size()));
        const Side side = below(2) == 0 ? Side::Buy : Side::Sell;
        emit({.id = nextId(),
              .price = randomPrice(instrument, side),
              .quantity = randomQuantity(),
              .type = EventType::Add,
              .side = side},
             instrument);
        track(instrument);
    }

    void remove(std::size_t index) {
        const Live order = live_[index];
        untrack(index);
        emit({.id = order.id, .type = EventType::Delete}, order.instrument);
    }

    void cancelPart(std::size_t index) {
        const Live order = live_[index];
        const Quantity quantity = instruments_[order.instrument].book.findOrder(order.id)->quantity;
        if (quantity == 1) return remove(index);
        const auto part = static_cast<Quantity>(1 + below(quantity - 1));
        emit({.id = order.id, .quantity = part, .type = EventType::Cancel}, order.instrument);
    }

    // Half of the executions fill the order completely.
    void executeBest() {
        const std::size_t index = bestLive();
        const Live order = live_[index];
        Quantity quantity = instruments_[order.instrument].book.findOrder(order.id)->quantity;
        if (quantity > 1 && below(2) == 0) {
            quantity = static_cast<Quantity>(1 + below(quantity - 1));
        } else {
            untrack(index);
        }
        emit({.id = order.id, .quantity = quantity, .type = EventType::Execute}, order.instrument);
    }

    void replace(std::size_t index) {
        const Live order = live_[index];
        const Side side = instruments_[order.instrument].book.findOrder(order.id)->side;
        untrack(index);
        emit({.id = order.id,
              .new_id = nextId(),
              .price = randomPrice(order.instrument, side),
              .quantity = randomQuantity(),
              .type = EventType::Replace},
             order.instrument);
        track(order.instrument);
    }

    // Never crosses the opposite side: a real feed would report executions instead.
    Price randomPrice(InstrumentId index, Side side) {
        Instrument& instrument = instruments_[index];
        const std::uint64_t move = below(40);
        if (move == 0 && instrument.mid < kBaseTick + 50) ++instrument.mid;
        if (move == 1 && instrument.mid > kBaseTick - 50) --instrument.mid;

        const std::uint64_t depth = params_.depth_ticks;
        const auto distance = static_cast<Price>(1 + below(depth) * below(depth) / depth);
        if (side == Side::Buy) {
            Price price = std::max<Price>(instrument.mid - distance, 1) * kTick;
            if (const auto ask = instrument.book.getBestAsk())
                price = std::min(price, ask->price - kTick);
            return price;
        }
        Price price = (instrument.mid + distance) * kTick;
        if (const auto bid = instrument.book.getBestBid())
            price = std::max(price, bid->price + kTick);
        return price;
    }

    std::size_t randomLive() { return below(live_.size()); }

    // Position in live_ of the best order on a random side of a random live order's book.
    std::size_t bestLive() {
        const OrderBook& book = instruments_[live_[randomLive()].instrument].book;
        const Side side = below(2) == 0 ? Side::Buy : Side::Sell;
        const auto best = book.bestOrder(side);
        return position_[(best ? best : book.bestOrder(opposite(side)))->id];
    }

    OrderId nextId() const { return position_.size(); }

    void track(InstrumentId instrument) {
        live_.push_back({nextId(), instrument});
        position_.push_back(live_.size() - 1);
        peak_ = std::max(peak_, live_.size());
    }

    void untrack(std::size_t index) {
        live_[index] = live_.back();
        position_[live_[index].id] = index;
        live_.pop_back();
    }

    void emit(Event event, InstrumentId instrument) {
        clock_ += 1 + below(1'000);
        event.timestamp = clock_;
        event.instrument = static_cast<InstrumentId>(instrument + 1);
        if (applyEvent(instruments_[instrument].book, event) != BookStatus::Ok)
            throw std::logic_error("workload generator produced an invalid event");
        out_->push_back(event);
    }

    WorkloadParams params_;
    std::mt19937_64 rng_;
    std::vector<Instrument> instruments_;
    std::vector<Live> live_;
    std::vector<std::size_t> position_;  // order id -> index in live_
    std::vector<Event>* out_{};
    std::size_t peak_{};
    Timestamp clock_ = 34'200'000'000'000;  // 09:30
    bool draining_{};
};

inline Workload makeWorkload(const WorkloadParams& params) {
    return WorkloadGenerator(params).generate();
}

// Encodes events as length-prefixed ITCH 5.0, the format ItchFrameReader reads.
inline std::vector<std::byte> encodeItch(std::span<const Event> events) {
    std::vector<std::byte> out;
    out.reserve(events.size() * 38);
    const auto put = [&out](std::uint64_t value, int bytes) {
        for (int shift = (bytes - 1) * 8; shift >= 0; shift -= 8)
            out.push_back(static_cast<std::byte>(value >> shift));
    };
    const auto header = [&put](const Event& e, char type, int length) {
        put(static_cast<std::uint64_t>(length), 2);
        put(static_cast<std::uint8_t>(type), 1);
        put(e.instrument, 2);
        put(0, 2);  // tracking number
        put(e.timestamp, 6);
        put(e.id, 8);
    };
    for (const Event& e : events) {
        switch (e.type) {
            case EventType::Add:
                header(e, 'A', 36);
                put(e.side == Side::Buy ? 'B' : 'S', 1);
                put(e.quantity, 4);
                for (const char c : std::string_view("BENCH   "))
                    put(static_cast<std::uint8_t>(c), 1);
                put(static_cast<std::uint64_t>(e.price), 4);
                break;
            case EventType::Cancel:
                header(e, 'X', 23);
                put(e.quantity, 4);
                break;
            case EventType::Delete: header(e, 'D', 19); break;
            case EventType::Execute:
                header(e, 'E', 31);
                put(e.quantity, 4);
                put(0, 8);  // match number
                break;
            case EventType::Replace:
                header(e, 'U', 35);
                put(e.new_id, 8);
                put(e.quantity, 4);
                put(static_cast<std::uint64_t>(e.price), 4);
                break;
        }
    }
    return out;
}

}  // namespace orderflow::bench
