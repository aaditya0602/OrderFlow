#include <fcntl.h>
#include <unistd.h>

#include <charconv>
#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "orderflow/fast_order_book.hpp"
#include "orderflow/matching_engine.hpp"
#include "orderflow/order_book.hpp"
#include "orderflow/replay_engine.hpp"

namespace {

using namespace orderflow;

constexpr std::string_view kUsage =
    "usage: orderflow replay FILE [--book baseline|fast] [--symbol SYM] [--speed X]\n"
    "                             [--max-events N] [--trace OUT.csv] [--samples OUT.csv]\n"
    "                             [--levels N] [--every K] [--checkpoint-out FILE]\n"
    "                             [--resume FILE]\n"
    "       orderflow extract FILE SYM OUT    (messages of one security, still framed ITCH)\n"
    "       orderflow match    (commands on stdin)\n"
    "         limit buy|sell ID QTY PRICE | market buy|sell ID QTY | cancel ID | book\n";

struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Args {
    std::string file;
    bool baseline{};
    ReplayOptions replay;
    std::uint64_t max_events{std::numeric_limits<std::uint64_t>::max()};
    std::string trace, samples, checkpoint_out, resume;
    std::size_t levels{5};
    std::uint64_t every{1};
};

template <class T>
bool parseNumber(std::string_view text, T& value) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size();
}

// Dollars with up to four decimals to integer price units, without floating point.
bool parsePrice(std::string_view text, Price& price) {
    const auto dot = text.find('.');
    std::string fraction{dot == std::string_view::npos ? "" : text.substr(dot + 1)};
    if (dot != std::string_view::npos && (fraction.empty() || fraction.size() > 4)) return false;
    fraction.resize(4, '0');
    std::uint64_t dollars = 0;
    std::uint64_t units = 0;
    if (!parseNumber(text.substr(0, dot), dollars) || !parseNumber(fraction, units)) return false;
    constexpr auto kMaxDollars =
        static_cast<std::uint64_t>(std::numeric_limits<Price>::max() / kPriceScale) - 1;
    if (dollars > kMaxDollars) return false;
    price = static_cast<Price>(dollars) * kPriceScale + static_cast<Price>(units);
    return true;
}

std::string formatPrice(Price price) {
    const std::string fraction = std::to_string(price % kPriceScale + kPriceScale).substr(1);
    return std::to_string(price / kPriceScale) + "." + fraction;
}

std::string formatLevel(const std::optional<LevelView>& level) {
    if (!level) return "-";
    return formatPrice(level->price) + " x " + std::to_string(level->quantity);
}

std::string hex16(std::uint64_t value) {
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(value));
    return text;
}

std::string_view typeName(EventType type) {
    switch (type) {
        case EventType::Add: return "add";
        case EventType::Cancel: return "cancel";
        case EventType::Delete: return "delete";
        case EventType::Execute: return "execute";
        case EventType::Replace: return "replace";
    }
    return "?";
}

Args parseReplayArgs(const std::vector<std::string>& argv) {
    Args args;
    for (std::size_t i = 0; i < argv.size(); ++i) {
        const std::string& option = argv[i];
        if (!option.starts_with("--")) {
            if (!args.file.empty()) throw UsageError("unexpected argument: " + option);
            args.file = option;
            continue;
        }
        if (i + 1 == argv.size() || argv[i + 1].empty())
            throw UsageError("missing value for " + option);
        const std::string& value = argv[++i];
        bool ok = true;
        if (option == "--book") {
            ok = value == "baseline" || value == "fast";
            args.baseline = value == "baseline";
        } else if (option == "--symbol") {
            args.replay.symbol = value;
        } else if (option == "--speed") {
            ok = parseNumber(value, args.replay.speed);
        } else if (option == "--max-events") {
            ok = parseNumber(value, args.max_events);
        } else if (option == "--trace") {
            args.trace = value;
        } else if (option == "--samples") {
            args.samples = value;
        } else if (option == "--levels") {
            ok = parseNumber(value, args.levels) && args.levels >= 1 && args.levels <= 1000;
        } else if (option == "--every") {
            ok = parseNumber(value, args.every) && args.every >= 1;
        } else if (option == "--checkpoint-out") {
            args.checkpoint_out = value;
        } else if (option == "--resume") {
            args.resume = value;
        } else {
            throw UsageError("unknown option: " + option);
        }
        if (!ok) throw UsageError("invalid value for " + option + ": " + value);
    }
    if (args.file.empty()) throw UsageError("missing input file");
    return args;
}

std::ifstream openInput(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in || std::filesystem::is_directory(path)) throw std::runtime_error("cannot read " + path);
    return in;
}

// A file read once from start to end. Tells the kernel to drop pages that have been
// read: once a file larger than memory has filled the page cache, making room for
// each new page costs far more than reading it.
class SequentialFile : public std::filebuf {
public:
    explicit SequentialFile(const std::string& path) : fd_(::open(path.c_str(), O_RDONLY)) {
        if (fd_ < 0 || std::filesystem::is_directory(path) ||
            !open(path, std::ios::in | std::ios::binary)) {
            if (fd_ >= 0) ::close(fd_);
            throw std::runtime_error("cannot read " + path);
        }
    }
    ~SequentialFile() override { ::close(fd_); }

protected:
    std::streamsize xsgetn(char* out, std::streamsize count) override {
        const std::streamsize got = std::filebuf::xsgetn(out, count);
        const std::streamoff position = pubseekoff(0, std::ios::cur, std::ios::in);
#ifdef POSIX_FADV_DONTNEED
        if (position > 0) ::posix_fadvise(fd_, 0, position, POSIX_FADV_DONTNEED);
#endif
        return got;
    }

private:
    int fd_;  // the page cache belongs to the file, so a second descriptor is enough
};

// Refuses to truncate the file being replayed.
std::ofstream openOutput(const std::string& path, const std::string& input) {
    std::error_code error;
    if (std::filesystem::equivalent(path, input, error))
        throw std::runtime_error("refusing to overwrite the input file: " + path);
    std::ofstream out(path, std::ios::binary);
    if (!out) throw std::runtime_error("cannot write " + path);
    return out;
}

void closeOutput(std::ofstream& out, const std::string& path) {
    out.close();
    if (!out) throw std::runtime_error("error writing " + path);
}

// Writes the --samples CSV. Executions, cancels and deletes do not carry the side
// and price of the order they hit, and by the time the replay callback runs the
// order may be gone, so this keeps its own id -> (side, price) table. The plain
// replay path pays nothing for it.
template <OrderBookLike Book>
class Sampler {
public:
    Sampler(std::ostream& out, std::size_t levels, std::uint64_t every)
        : out_(out), levels_(levels), every_(every), orders_(1 << 16), counts_(1 << 16) {
        out_ << "timestamp,instrument,symbol,type,side,price,quantity";
        for (const char* side : {"bid", "ask"})
            for (std::size_t i = 1; i <= levels_; ++i)
                out_ << ',' << side << "_price_" << i << ',' << side << "_quantity_" << i;
        out_ << '\n';
    }

    // Picks up the orders already resting after a resume.
    void seed(InstrumentId instrument, const Book& book) {
        for (const Side side : {Side::Buy, Side::Sell})
            book.forEachOrder(
                side, [&](const Order& o) { orders_[instrument][o.id] = {o.side, o.price}; });
    }

    void onEvent(const Event& e, std::string_view symbol, const Book& book) {
        auto& orders = orders_[e.instrument];
        Resting order{e.side, e.price};
        if (e.type != EventType::Add) order = orders.at(e.id);
        Price price = order.price;
        switch (e.type) {
            case EventType::Add: orders[e.id] = order; break;
            case EventType::Cancel: break;
            case EventType::Execute:
                if (e.price != 0) price = e.price;
                if (!book.findOrder(e.id)) orders.erase(e.id);
                break;
            case EventType::Delete: orders.erase(e.id); break;
            case EventType::Replace:
                price = e.price;
                orders.erase(e.id);
                orders[e.new_id] = {order.side, e.price};
                break;
        }
        if (++counts_[e.instrument] % every_ != 0) return;
        out_ << e.timestamp << ',' << e.instrument << ',' << symbol << ',' << typeName(e.type)
             << ',' << (order.side == Side::Buy ? "buy" : "sell") << ',' << price << ','
             << e.quantity;
        for (const Side side : {Side::Buy, Side::Sell}) {
            const auto depth = book.getMarketDepth(side, levels_);
            for (std::size_t i = 0; i < levels_; ++i) {
                if (i < depth.size())
                    out_ << ',' << depth[i].price << ',' << depth[i].quantity;
                else
                    out_ << ",,0";
            }
        }
        out_ << '\n';
    }

private:
    struct Resting {
        Side side;
        Price price;
    };

    std::ostream& out_;
    std::size_t levels_;
    std::uint64_t every_;
    std::vector<std::unordered_map<OrderId, Resting>> orders_;  // by locate code
    std::vector<std::uint64_t> counts_;                         // ok events by locate code
};

template <OrderBookLike Book>
void printSummary(const ReplayEngine<Book>& engine) {
    const ReplayStats& stats = engine.stats();
    const ItchStats& parsed = engine.parser().stats();
    std::cout << "messages: " << stats.messages << "\nbook events: " << stats.book_events
              << "\nfiltered: " << stats.filtered << '\n';
    for (std::size_t i = 1; i < kBookStatusCount; ++i)
        std::cout << "rejected " << toString(static_cast<BookStatus>(i)) << ": "
                  << stats.by_status[i] << '\n';
    std::cout << "malformed: " << parsed.malformed << "\nunsupported: " << parsed.unsupported
              << '\n';
    for (std::size_t i = 0; i < (std::size_t{1} << 16); ++i) {
        const auto instrument = static_cast<InstrumentId>(i);
        const Book* book = engine.book(instrument);
        if (!book) continue;
        const std::string_view symbol = engine.parser().symbol(instrument);
        const auto spread = book->getSpread();
        std::cout << "instrument " << i << ' ' << (symbol.empty() ? "?" : symbol)
                  << ": orders=" << book->orderCount()
                  << " bid_levels=" << book->levelCount(Side::Buy)
                  << " ask_levels=" << book->levelCount(Side::Sell)
                  << " best_bid=" << formatLevel(book->getBestBid())
                  << " best_ask=" << formatLevel(book->getBestAsk()) << " spread="
                  << (!spread       ? "-"
                      : *spread < 0 ? "-" + formatPrice(-*spread)
                                    : formatPrice(*spread))
                  << " hash=" << hex16(stateHash(*book)) << '\n';
    }
}

template <OrderBookLike Book>
int replay(const Args& args) {
    SequentialFile file(args.file);
    std::istream in(&file);
    ReplayEngine<Book> engine(in, args.replay);
    if (!args.resume.empty()) {
        std::ifstream checkpoint = openInput(args.resume);
        engine.loadCheckpoint(checkpoint);
    }
    const std::uint64_t first_event = engine.stats().book_events;

    std::ofstream trace, samples;
    std::optional<Sampler<Book>> sampler;
    if (!args.trace.empty()) {
        trace = openOutput(args.trace, args.file);
        trace << "seq,instrument,type,status,hash,orders\n";
    }
    if (!args.samples.empty()) {
        samples = openOutput(args.samples, args.file);
        sampler.emplace(samples, args.levels, args.every);
        for (std::size_t i = 0; i < (std::size_t{1} << 16); ++i) {
            const auto instrument = static_cast<InstrumentId>(i);
            if (const Book* book = engine.book(instrument)) sampler->seed(instrument, *book);
        }
    }

    const auto start = std::chrono::steady_clock::now();
    if (trace.is_open() || sampler) {
        std::uint64_t seq = first_event;
        engine.run(
            [&](const Event& e, BookStatus status, const Book& book) {
                if (trace.is_open())
                    trace << seq << ',' << e.instrument << ',' << typeName(e.type) << ','
                          << toString(status) << ',' << hex16(stateHash(book)) << ','
                          << book.orderCount() << '\n';
                ++seq;
                if (sampler && status == BookStatus::Ok)
                    sampler->onEvent(e, engine.parser().symbol(e.instrument), book);
            },
            args.max_events);
    } else {
        engine.run([](const Event&, BookStatus, const Book&) {}, args.max_events);
    }
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;

    if (trace.is_open()) closeOutput(trace, args.trace);
    if (samples.is_open()) closeOutput(samples, args.samples);
    if (engine.truncated()) std::cerr << "warning: input is truncated: " << args.file << '\n';
    if (args.replay.symbol && !engine.parser().locate(*args.replay.symbol))
        throw std::runtime_error("unknown symbol: " + *args.replay.symbol);
    if (!args.checkpoint_out.empty()) {
        std::ofstream checkpoint = openOutput(args.checkpoint_out, args.file);
        engine.saveCheckpoint(checkpoint);
        closeOutput(checkpoint, args.checkpoint_out);
    }

    printSummary(engine);
    if (args.replay.speed == 0) {
        const auto events = static_cast<double>(engine.stats().book_events - first_event);
        std::cout << "elapsed: " << elapsed.count() << " s\nevents/s: "
                  << static_cast<std::uint64_t>(elapsed.count() > 0 ? events / elapsed.count() : 0)
                  << '\n';
    }
    return 0;
}

int extract(const std::string& input, const std::string& symbol, const std::string& output) {
    SequentialFile file(input);
    std::istream in(&file);
    std::ofstream out = openOutput(output, input);
    ItchFrameReader reader(in);
    ItchParser parser;
    Event event;
    std::uint64_t messages = 0;
    for (std::span<const std::byte> message; reader.next(message);) {
        if (parser.parse(message, event) == ParseStatus::Malformed) continue;
        if (message.size() < 3) continue;
        const auto locate = static_cast<InstrumentId>(std::to_integer<unsigned>(message[1]) << 8 |
                                                      std::to_integer<unsigned>(message[2]));
        if (parser.symbol(locate) != symbol) continue;
        out.put(static_cast<char>(message.size() >> 8)).put(static_cast<char>(message.size()));
        out.write(reinterpret_cast<const char*>(message.data()),
                  static_cast<std::streamsize>(message.size()));
        ++messages;
    }
    closeOutput(out, output);
    if (reader.truncated()) std::cerr << "warning: input is truncated: " << input << '\n';
    if (messages == 0) throw std::runtime_error("unknown symbol: " + symbol);
    std::cout << "messages: " << messages << '\n';
    return 0;
}

template <OrderBookLike Book>
void printBook(const Book& book) {
    constexpr std::size_t kDepth = 10;
    const auto asks = book.getMarketDepth(Side::Sell, kDepth);
    for (auto it = asks.rbegin(); it != asks.rend(); ++it)
        std::cout << "ask " << formatPrice(it->price) << " x " << it->quantity << '\n';
    for (const LevelView& level : book.getMarketDepth(Side::Buy, kDepth))
        std::cout << "bid " << formatPrice(level.price) << " x " << level.quantity << '\n';
}

template <OrderBookLike Book>
int match() {
    MatchingEngine<Book> engine;
    std::string line;
    int exit_code = 0;
    for (Timestamp time = 1; std::getline(std::cin, line); ++time) {
        std::istringstream words(line);
        std::vector<std::string> w;
        for (std::string word; words >> word;) w.push_back(word);
        if (w.empty()) continue;

        OrderId id = 0;
        Quantity quantity = 0;
        Price price = 0;
        const bool limit = w[0] == "limit" && w.size() == 5;
        const bool market = w[0] == "market" && w.size() == 4;
        if ((limit || market) && (w[1] == "buy" || w[1] == "sell") && parseNumber(w[2], id) &&
            parseNumber(w[3], quantity) && (market || parsePrice(w[4], price))) {
            const Side side = w[1] == "buy" ? Side::Buy : Side::Sell;
            const ExecutionReport report =
                limit ? engine.submitLimit(Order{id, time, price, quantity, side})
                      : engine.submitMarket(id, side, quantity, time);
            for (const Fill& fill : report.fills)
                std::cout << "fill " << fill.quantity << " @ " << formatPrice(fill.price)
                          << " maker=" << fill.maker_id << " taker=" << fill.taker_id << '\n';
            switch (report.status) {
                case OrderStatus::Filled: std::cout << "filled"; break;
                case OrderStatus::Resting: std::cout << "resting"; break;
                case OrderStatus::Cancelled: std::cout << "cancelled"; break;
                case OrderStatus::Rejected:
                    std::cout << "rejected " << toString(report.reason);
                    break;
            }
            std::cout << " filled=" << report.filled << " remaining=" << report.remaining;
            if (const auto average = report.averagePrice())
                std::cout << " average=" << std::setprecision(12)
                          << *average / static_cast<double>(kPriceScale);
            std::cout << '\n';
        } else if (w[0] == "cancel" && w.size() == 2 && parseNumber(w[1], id)) {
            std::cout << "cancel " << id << ' ' << toString(engine.cancel(id)) << '\n';
        } else if (w[0] == "book" && w.size() == 1) {
            printBook(engine.book());
        } else {
            std::cerr << "error: bad command: " << line << '\n';
            exit_code = 1;
        }
    }
    return exit_code;
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args(argv + (argc > 0 ? 1 : 0), argv + argc);
    try {
        if (args.size() == 1 && args[0] == "match") return match<OrderBook>();
        if (args.size() == 4 && args[0] == "extract") return extract(args[1], args[2], args[3]);
        if (args.empty() || args[0] != "replay")
            throw UsageError("expected replay, extract FILE SYM OUT, or match");
        const Args options = parseReplayArgs({args.begin() + 1, args.end()});
        return options.baseline ? replay<OrderBook>(options) : replay<FastOrderBook>(options);
    } catch (const UsageError& error) {
        std::cerr << "error: " << error.what() << '\n' << kUsage;
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
