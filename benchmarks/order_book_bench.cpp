// Book throughput on pre-decoded events. Building the starting state and
// destroying the book are never timed.
//
// Benchmarks are registered from main so that both books run back to back on the
// same workload. Pass --large to add the 10M event runs.

#include <map>
#include <string>
#include <tuple>

#include "bench_common.hpp"

namespace orderflow::bench {
namespace {

// Keeps only the latest workload: the large ones take hundreds of megabytes.
const Workload& workloadFor(const WorkloadParams& p) {
    static std::tuple<std::size_t, std::size_t, Mix, std::uint32_t> key;
    static Workload workload;
    const std::tuple wanted{p.events, p.active_orders, p.mix, p.depth_ticks};
    if (workload.events.empty() || key != wanted) {
        workload = {};
        workload = makeWorkload(p);
        key = wanted;
    }
    return workload;
}

// Applies `timed` to a book on which `setup` has been applied.
template <class Book>
void runTimed(benchmark::State& state, std::span<const Event> setup, std::span<const Event> timed,
              std::size_t expected_orders) {
    std::size_t rejected = 0;
    for (auto _ : state) {
        auto books = makeBooks<Book>(1, expected_orders);
        rejected += applyAll(books[0], setup);
        state.SetIterationTime(secondsFor([&] {
            rejected += applyAll(books[0], timed);
            benchmark::DoNotOptimize(rejected);
            benchmark::ClobberMemory();
        }));
        state.counters["levels"] =
            static_cast<double>(books[0].levelCount(Side::Buy) + books[0].levelCount(Side::Sell));
    }
    if (rejected != 0) state.SkipWithError("workload contained rejected events");
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(timed.size()));
}

template <class Book>
void steadyState(benchmark::State& state, const WorkloadParams& params) {
    const Workload& w = workloadFor(params);
    runTimed<Book>(state, w.warmup, w.events, w.peak_orders);
}

// Prefills an empty book, so the cold variant has to grow while timed.
void prefill(benchmark::State& state, const WorkloadParams& params, bool reserve) {
    const Workload& w = workloadFor(params);
    const std::size_t expected = reserve ? w.peak_orders : 0;
    runTimed<FastOrderBook>(state, {}, w.warmup, expected);
    // The reserved variant pays here instead.
    state.counters["construct_us"] =
        secondsFor([&] { benchmark::DoNotOptimize(FastOrderBook(expected)); }) * 1e6;
}

// Steady state after growing on demand or after reserving everything up front.
void steadyStateReserve(benchmark::State& state, const WorkloadParams& params, bool reserve) {
    const Workload& w = workloadFor(params);
    runTimed<FastOrderBook>(state, w.warmup, w.events, reserve ? w.peak_orders : 0);
}

template <class Fn, class... Args>
void add(const std::string& name, int iterations, Fn fn, Args... args) {
    benchmark::RegisterBenchmark(name, [=](benchmark::State& s) { fn(s, args...); })
        ->UseManualTime()
        ->Unit(benchmark::kMillisecond)
        ->Iterations(iterations);
}

void addBothBooks(const std::string& name, int iterations, const WorkloadParams& params) {
    add(name + "/baseline", iterations, steadyState<OrderBook>, params);
    add(name + "/fast", iterations, steadyState<FastOrderBook>, params);
}

void registerAll(bool large) {
    const std::map<std::size_t, int> sizes =
        large ? std::map<std::size_t, int>{{10'000'000, 1}}
              : std::map<std::size_t, int>{{100'000, 10}, {1'000'000, 3}};
    for (const auto& [events, iterations] : sizes) {
        for (const std::size_t active : {1'000U, 10'000U, 100'000U, 1'000'000U}) {
            for (const Mix mix : {Mix::Balanced, Mix::CancelBurst}) {
                addBothBooks(
                    "throughput/" + std::string(toString(mix)) +
                        "/events:" + std::to_string(events) + "/active:" + std::to_string(active),
                    iterations,
                    {.events = events, .seed = kSeed, .active_orders = active, .mix = mix});
            }
        }
    }
    if (large) return;

    // The sorted ladder costs O(levels) away from the touch; this looks for the
    // point where the baseline's tree wins.
    for (const std::uint32_t depth : {64U, 1'000U, 10'000U, 45'000U}) {
        addBothBooks(
            "depth/ticks:" + std::to_string(depth), 5,
            {.events = 200'000, .seed = kSeed, .active_orders = 100'000, .depth_ticks = depth});
    }

    for (const std::size_t active : {10'000U, 100'000U, 1'000'000U}) {
        const WorkloadParams params{.events = 100'000, .seed = kSeed, .active_orders = active};
        const std::string suffix = "/active:" + std::to_string(active);
        add("prefill" + suffix + "/growing", 5, prefill, params, false);
        add("prefill" + suffix + "/reserved", 5, prefill, params, true);
        add("after_prefill" + suffix + "/growing", 5, steadyStateReserve, params, false);
        add("after_prefill" + suffix + "/reserved", 5, steadyStateReserve, params, true);
    }
}

}  // namespace
}  // namespace orderflow::bench

int main(int argc, char** argv) {
    bool large = false;
    int kept = 1;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--large") {
            large = true;
        } else {
            argv[kept++] = argv[i];
        }
    }
    orderflow::bench::registerAll(large);
    return orderflow::bench::runBenchmarks(kept, argv);
}
