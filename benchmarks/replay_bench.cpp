// End-to-end cost over in-memory ITCH bytes, split into parsing and book
// updates, and scaling when instruments are partitioned across threads.

#include <algorithm>
#include <barrier>
#include <cstdio>
#include <cstdlib>
#include <istream>
#include <streambuf>
#include <thread>

#include "bench_common.hpp"
#include "orderflow/itch_parser.hpp"

namespace orderflow::bench {
namespace {

using Clock = std::chrono::steady_clock;

// Read-only stream over existing bytes, so no benchmark touches the file system.
class MemoryBuffer : public std::streambuf {
public:
    explicit MemoryBuffer(std::span<const std::byte> bytes) {
        char* begin = const_cast<char*>(reinterpret_cast<const char*>(bytes.data()));
        setg(begin, begin, begin + bytes.size());
    }
};

// Calls fn(event) for each decoded event and returns how many there were.
template <class Fn>
std::size_t decode(ItchFrameReader& reader, ItchParser& parser, Fn&& fn) {
    std::size_t count = 0;
    std::span<const std::byte> message;
    Event event;
    while (reader.next(message)) {
        if (parser.parse(message, event) != ParseStatus::Event) continue;
        fn(event);
        ++count;
    }
    return count;
}

struct Replay {
    Workload workload = makeWorkload({.events = 1'000'000, .seed = kSeed, .active_orders = 10'000});
    std::vector<std::byte> bytes = encodeItch(workload.events);

    Replay() {
        std::vector<Event> decoded;
        MemoryBuffer buffer(bytes);
        std::istream in(&buffer);
        ItchFrameReader reader(in);
        ItchParser parser;
        decode(reader, parser, [&decoded](const Event& e) { decoded.push_back(e); });
        if (decoded != workload.events) {
            std::fputs("encoded workload did not decode to the same events\n", stderr);
            std::exit(1);
        }
    }
};

const Replay& replayData() {
    static const Replay replay;
    return replay;
}

void setCounts(benchmark::State& state, std::size_t bytes_per_iteration) {
    const auto events = static_cast<std::int64_t>(replayData().workload.events.size());
    state.SetItemsProcessed(state.iterations() * events);
    if (bytes_per_iteration != 0)
        state.SetBytesProcessed(state.iterations() *
                                static_cast<std::int64_t>(bytes_per_iteration));
}

void BM_ParseOnly(benchmark::State& state) {
    const Replay& data = replayData();
    std::size_t decoded = 0;
    for (auto _ : state) {
        MemoryBuffer buffer(data.bytes);
        std::istream in(&buffer);
        ItchFrameReader reader(in);
        ItchParser parser;
        state.SetIterationTime(secondsFor([&] {
            decoded = decode(reader, parser, [](Event& e) { benchmark::DoNotOptimize(e); });
        }));
    }
    if (decoded != data.workload.events.size()) state.SkipWithError("events were lost");
    setCounts(state, data.bytes.size());
}

template <class Book>
void BM_BookOnly(benchmark::State& state) {
    const Workload& w = replayData().workload;
    std::size_t rejected = 0;
    for (auto _ : state) {
        auto books = makeBooks<Book>(1, w.peak_orders);
        rejected += applyAll(books[0], w.warmup);
        state.SetIterationTime(secondsFor([&] {
            rejected += applyAll(books[0], w.events);
            benchmark::DoNotOptimize(rejected);
            benchmark::ClobberMemory();
        }));
    }
    if (rejected != 0) state.SkipWithError("workload contained rejected events");
    setCounts(state, 0);
}

template <class Book>
void BM_ParseAndBook(benchmark::State& state) {
    const Replay& data = replayData();
    std::size_t rejected = 0;
    for (auto _ : state) {
        auto books = makeBooks<Book>(1, data.workload.peak_orders);
        rejected += applyAll(books[0], data.workload.warmup);
        MemoryBuffer buffer(data.bytes);
        std::istream in(&buffer);
        ItchFrameReader reader(in);
        ItchParser parser;
        state.SetIterationTime(secondsFor([&] {
            decode(reader, parser,
                   [&](const Event& e) { rejected += applyEvent(books[0], e) != BookStatus::Ok; });
            benchmark::DoNotOptimize(rejected);
            benchmark::ClobberMemory();
        }));
    }
    if (rejected != 0) state.SkipWithError("workload contained rejected events");
    setCounts(state, data.bytes.size());
}

constexpr InstrumentId kInstruments = 64;

const Workload& multiInstrumentWorkload() {
    static const Workload workload = makeWorkload({.events = 2'000'000,
                                                   .seed = kSeed,
                                                   .active_orders = 100'000,
                                                   .instruments = kInstruments});
    return workload;
}

std::vector<std::vector<Event>> partition(std::span<const Event> events, std::size_t parts) {
    std::vector<std::vector<Event>> out(parts);
    for (const Event& e : events) out[e.instrument % parts].push_back(e);
    return out;
}

template <class Book>
std::size_t applyByInstrument(std::vector<Book>& books, std::span<const Event> events) {
    std::size_t rejected = 0;
    for (const Event& e : events)
        rejected += applyEvent(books[e.instrument - 1U], e) != BookStatus::Ok;
    return rejected;
}

// State hash per instrument after a plain single-threaded run in feed order.
const std::vector<std::uint64_t>& expectedHashes() {
    static const std::vector<std::uint64_t> hashes = [] {
        const Workload& w = multiInstrumentWorkload();
        std::vector<OrderBook> books(kInstruments);
        applyByInstrument(books, w.warmup);
        applyByInstrument(books, w.events);
        std::vector<std::uint64_t> out;
        for (const OrderBook& book : books) out.push_back(stateHash(book));
        return out;
    }();
    return hashes;
}

// Each worker owns the books of its instruments, so nothing is shared while
// timed. The time runs from the first worker starting to the last one finishing.
template <class Book>
void BM_Partitioned(benchmark::State& state) {
    const auto threads = static_cast<std::size_t>(state.range(0));
    const Workload& w = multiInstrumentWorkload();
    const auto warmup = partition(w.warmup, threads);
    const auto events = partition(w.events, threads);
    const auto& expected = expectedHashes();
    bool matches = true;

    for (auto _ : state) {
        std::vector<Clock::time_point> starts(threads), ends(threads);
        std::vector<std::uint64_t> hashes(kInstruments);
        std::barrier ready(static_cast<std::ptrdiff_t>(threads));
        std::vector<std::thread> workers;
        for (std::size_t t = 0; t < threads; ++t) {
            workers.emplace_back([&, t] {
                // Unused books stay at their small default size.
                auto books = makeBooks<Book>(kInstruments, 0);
                applyByInstrument(books, warmup[t]);
                ready.arrive_and_wait();
                starts[t] = Clock::now();
                std::size_t rejected = applyByInstrument(books, events[t]);
                benchmark::DoNotOptimize(rejected);
                benchmark::ClobberMemory();
                ends[t] = Clock::now();
                for (std::size_t i = 0; i < kInstruments; ++i)
                    if ((i + 1) % threads == t) hashes[i] = stateHash(books[i]);
            });
        }
        for (std::thread& worker : workers) worker.join();
        matches = matches && hashes == expected;
        const auto elapsed = *std::max_element(ends.begin(), ends.end()) -
                             *std::min_element(starts.begin(), starts.end());
        state.SetIterationTime(std::chrono::duration<double>(elapsed).count());
    }
    if (!matches) state.SkipWithError("state differs from the single-threaded run");
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(w.events.size()));
}

BENCHMARK(BM_ParseOnly)->UseManualTime()->Unit(benchmark::kMillisecond);
BENCHMARK(BM_BookOnly<OrderBook>)->UseManualTime()->Unit(benchmark::kMillisecond);
BENCHMARK(BM_BookOnly<FastOrderBook>)->UseManualTime()->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ParseAndBook<OrderBook>)->UseManualTime()->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ParseAndBook<FastOrderBook>)->UseManualTime()->Unit(benchmark::kMillisecond);

void threadCounts(benchmark::internal::Benchmark* b) {
    b->ArgName("threads")->Arg(1)->Arg(2)->Arg(4)->Arg(8);
    b->UseManualTime()->Unit(benchmark::kMillisecond)->Iterations(5);
}
BENCHMARK(BM_Partitioned<OrderBook>)->Apply(threadCounts);
BENCHMARK(BM_Partitioned<FastOrderBook>)->Apply(threadCounts);

}  // namespace
}  // namespace orderflow::bench

int main(int argc, char** argv) { return orderflow::bench::runBenchmarks(argc, argv); }
