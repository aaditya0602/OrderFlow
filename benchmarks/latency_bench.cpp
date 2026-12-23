// Per-event latency distribution, allocations and heap use. Prints JSON.
//
// usage: latency_bench [--events N] [--active N] [--seed N] [--reps N]
//                      [--mix balanced|cancel_burst]
//
// Two phases are measured separately:
//   prefill  from an empty book up to the target number of orders. Tables grow here.
//   steady   after the prefill, which then serves as the untimed warmup.
//
// Each event is timed on its own between serializing timestamps, so the numbers
// include the timer (reported as timer_overhead_ns, not subtracted) and lose the
// overlap between neighbouring events that throughput runs benefit from.

#include <malloc.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <new>
#include <string>
#include <string_view>

#include "orderflow/fast_order_book.hpp"
#include "orderflow/order_book.hpp"
#include "workload.hpp"

#if defined(__x86_64__)
#include <x86intrin.h>
#endif

namespace {

// Active only during the separate counting pass; the timed passes pay one
// predictable branch per allocation. Single-threaded program, so plain globals.
struct HeapStats {
    bool enabled{};
    std::uint64_t allocations{};
    std::int64_t live_bytes{};
    std::int64_t peak_bytes{};
};
HeapStats g_heap;

}  // namespace

// Not inlined: GCC otherwise sees malloc paired with delete and warns.
[[gnu::noinline]] void* operator new(std::size_t size) {
    void* p = std::malloc(size == 0 ? 1 : size);
    if (p == nullptr) throw std::bad_alloc();
    if (g_heap.enabled) {
        ++g_heap.allocations;
        g_heap.live_bytes += static_cast<std::int64_t>(malloc_usable_size(p));
        g_heap.peak_bytes = std::max(g_heap.peak_bytes, g_heap.live_bytes);
    }
    return p;
}

[[gnu::noinline]] void operator delete(void* p) noexcept {
    if (g_heap.enabled && p != nullptr)
        g_heap.live_bytes -= static_cast<std::int64_t>(malloc_usable_size(p));
    std::free(p);
}

[[gnu::noinline]] void operator delete(void* p, std::size_t) noexcept { operator delete(p); }

namespace orderflow::bench {
namespace {

using Clock = std::chrono::steady_clock;

#if defined(__x86_64__)
constexpr const char* kTimer = "rdtsc";

std::uint64_t tickBegin() {
    _mm_lfence();
    const std::uint64_t t = __rdtsc();
    _mm_lfence();
    return t;
}

std::uint64_t tickEnd() {
    unsigned aux = 0;
    const std::uint64_t t = __rdtscp(&aux);
    _mm_lfence();
    return t;
}

double calibrateNsPerTick() {
    const auto start = Clock::now();
    const std::uint64_t first = tickBegin();
    while (Clock::now() - start < std::chrono::milliseconds(200)) {
    }
    const std::uint64_t last = tickEnd();
    const std::chrono::duration<double, std::nano> elapsed = Clock::now() - start;
    return elapsed.count() / static_cast<double>(last - first);
}
#else
constexpr const char* kTimer = "steady_clock";

std::uint64_t tickBegin() {
    return static_cast<std::uint64_t>(Clock::now().time_since_epoch().count());
}
std::uint64_t tickEnd() { return tickBegin(); }
double calibrateNsPerTick() { return 1e9 * Clock::period::num / Clock::period::den; }
#endif

struct Percentiles {
    double p50{}, p99{}, p999{}, max{};
};

// Reorders the samples.
Percentiles percentiles(std::vector<std::uint64_t>& ticks, double ns_per_tick) {
    std::sort(ticks.begin(), ticks.end());
    const auto at = [&](std::size_t per_mille) {
        const std::size_t i = std::min(ticks.size() * per_mille / 1000, ticks.size() - 1);
        return static_cast<double>(ticks[i]) * ns_per_tick;
    };
    return {at(500), at(990), at(999), at(1000)};
}

Percentiles timerOverhead(double ns_per_tick) {
    std::vector<std::uint64_t> ticks(1'000'000);
    for (std::uint64_t& t : ticks) {
        const std::uint64_t begin = tickBegin();
        t = tickEnd() - begin;
    }
    return percentiles(ticks, ns_per_tick);
}

template <class Book>
void timeEvents(Book& book, std::span<const Event> events, std::vector<std::uint64_t>& ticks) {
    ticks.assign(events.size(), 0);  // touches the memory before timing
    std::size_t rejected = 0;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const std::uint64_t begin = tickBegin();
        const BookStatus status = applyEvent(book, events[i]);
        ticks[i] = tickEnd() - begin;
        rejected += status != BookStatus::Ok;
    }
    if (rejected != 0) {
        std::fputs("workload contained rejected events\n", stderr);
        std::exit(1);
    }
}

struct Variant {
    std::string name;
    std::vector<Percentiles> prefill;
    std::vector<Percentiles> steady;
    std::uint64_t construct_allocations{};
    double prefill_allocations_per_event{};
    double steady_allocations_per_event{};
    std::int64_t peak_heap_bytes{};
    std::function<void(Variant&, const Workload&, double)> time;
    std::function<void(Variant&, const Workload&)> count;
};

template <class MakeBook>
Variant makeVariant(std::string name, MakeBook make) {
    Variant variant;
    variant.name = std::move(name);
    variant.time = [make](Variant& v, const Workload& w, double ns_per_tick) {
        std::vector<std::uint64_t> ticks;
        auto book = make();
        timeEvents(book, w.warmup, ticks);
        v.prefill.push_back(percentiles(ticks, ns_per_tick));
        timeEvents(book, w.events, ticks);
        v.steady.push_back(percentiles(ticks, ns_per_tick));
    };
    variant.count = [make](Variant& v, const Workload& w) {
        const auto perEvent = [](std::uint64_t since, std::size_t events) {
            return static_cast<double>(g_heap.allocations - since) / static_cast<double>(events);
        };
        g_heap = {.enabled = true};
        {
            auto book = make();
            v.construct_allocations = g_heap.allocations;
            for (const Event& e : w.warmup) applyEvent(book, e);
            v.prefill_allocations_per_event = perEvent(v.construct_allocations, w.warmup.size());
            const std::uint64_t before = g_heap.allocations;
            for (const Event& e : w.events) applyEvent(book, e);
            v.steady_allocations_per_event = perEvent(before, w.events.size());
        }
        g_heap.enabled = false;
        v.peak_heap_bytes = g_heap.peak_bytes;
    };
    return variant;
}

std::string cpuModel() {
    std::ifstream in("/proc/cpuinfo");
    for (std::string line; std::getline(in, line);)
        if (line.starts_with("model name")) return line.substr(line.find(':') + 2);
    return "unknown";
}

double median(const std::vector<Percentiles>& reps, double Percentiles::* field) {
    std::vector<double> values;
    for (const Percentiles& p : reps) values.push_back(p.*field);
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

void printPercentiles(const Percentiles& p) {
    std::printf("{\"p50\": %.1f, \"p99\": %.1f, \"p99_9\": %.1f, \"max\": %.1f}", p.p50, p.p99,
                p.p999, p.max);
}

void printPhase(const char* name, const std::vector<Percentiles>& reps) {
    std::printf("      \"%s_ns\": {\n        \"median_of_repetitions\": ", name);
    printPercentiles({median(reps, &Percentiles::p50), median(reps, &Percentiles::p99),
                      median(reps, &Percentiles::p999), median(reps, &Percentiles::max)});
    std::printf(",\n        \"repetitions\": [");
    for (std::size_t i = 0; i < reps.size(); ++i) {
        std::printf(i == 0 ? "\n          " : ",\n          ");
        printPercentiles(reps[i]);
    }
    std::printf("\n        ]\n      },\n");
}

int run(int argc, char** argv) {
    WorkloadParams params{.events = 1'000'000, .active_orders = 100'000};
    std::size_t reps = 5;
    for (int i = 1; i < argc; i += 2) {
        const std::string_view flag = argv[i];
        const std::string value = i + 1 < argc ? argv[i + 1] : "";
        const bool is_mix = value == "balanced" || value == "cancel_burst";
        const std::uint64_t number = is_mix ? 0 : std::strtoull(value.c_str(), nullptr, 10);
        if (flag == "--events" && number > 0) {
            params.events = number;
        } else if (flag == "--active" && number > 1) {
            params.active_orders = number;
        } else if (flag == "--seed" && !value.empty()) {
            params.seed = number;
        } else if (flag == "--reps" && number > 0) {
            reps = number;
        } else if (flag == "--mix" && is_mix) {
            params.mix = value == "balanced" ? Mix::Balanced : Mix::CancelBurst;
        } else {
            std::fprintf(stderr,
                         "usage: %s [--events N] [--active N] [--seed N] [--reps N] "
                         "[--mix balanced|cancel_burst]\n",
                         argv[0]);
            return 1;
        }
    }

    const Workload workload = makeWorkload(params);
    const double ns_per_tick = calibrateNsPerTick();
    const Percentiles overhead = timerOverhead(ns_per_tick);

    std::vector<Variant> variants;
    variants.push_back(makeVariant("baseline", [] { return OrderBook(); }));
    variants.push_back(makeVariant("fast_reserved",
                                   [peak = workload.peak_orders] { return FastOrderBook(peak); }));
    variants.push_back(makeVariant("fast_growing", [] { return FastOrderBook(0); }));

    // Interleaved, so slow drift of the machine affects every variant alike.
    for (std::size_t rep = 0; rep < reps; ++rep)
        for (Variant& v : variants) v.time(v, workload, ns_per_tick);
    for (Variant& v : variants) v.count(v, workload);

    std::printf("{\n  \"context\": {\n");
    std::printf("    \"cpu\": \"%s\",\n    \"compiler\": \"%s\",\n    \"flags\": \"%s\",\n",
                cpuModel().c_str(), ORDERFLOW_BENCH_COMPILER, ORDERFLOW_BENCH_FLAGS);
    std::printf("    \"timer\": \"%s\",\n    \"ns_per_tick\": %.6f,\n", kTimer, ns_per_tick);
    std::printf("    \"timer_overhead_ns\": ");
    printPercentiles(overhead);
    std::printf(",\n    \"seed\": %llu,\n    \"repetitions\": %zu,\n",
                static_cast<unsigned long long>(params.seed), reps);
    std::printf("    \"mix\": \"%s\",\n    \"prefill_events\": %zu,\n",
                std::string(toString(params.mix)).c_str(), workload.warmup.size());
    std::printf("    \"steady_events\": %zu,\n    \"peak_orders\": %zu\n  },\n  \"books\": [\n",
                workload.events.size(), workload.peak_orders);
    for (std::size_t i = 0; i < variants.size(); ++i) {
        const Variant& v = variants[i];
        std::printf("    {\n      \"name\": \"%s\",\n", v.name.c_str());
        printPhase("prefill", v.prefill);
        printPhase("steady", v.steady);
        std::printf("      \"construct_allocations\": %llu,\n",
                    static_cast<unsigned long long>(v.construct_allocations));
        std::printf("      \"prefill_allocations_per_event\": %.6f,\n",
                    v.prefill_allocations_per_event);
        std::printf("      \"steady_allocations_per_event\": %.6f,\n",
                    v.steady_allocations_per_event);
        std::printf("      \"peak_heap_bytes\": %lld\n    }%s\n",
                    static_cast<long long>(v.peak_heap_bytes), i + 1 < variants.size() ? "," : "");
    }
    std::printf("  ]\n}\n");
    return 0;
}

}  // namespace
}  // namespace orderflow::bench

int main(int argc, char** argv) { return orderflow::bench::run(argc, argv); }
