#pragma once

#include <benchmark/benchmark.h>

#include <chrono>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "orderflow/fast_order_book.hpp"
#include "orderflow/order_book.hpp"
#include "workload.hpp"

namespace orderflow::bench {

inline constexpr std::uint64_t kSeed = 42;

// Books for instruments 1..count. The expected order count applies to the fast book only.
template <class Book>
std::vector<Book> makeBooks(std::size_t count, std::size_t expected_orders) {
    std::vector<Book> books;
    books.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        if constexpr (std::is_same_v<Book, FastOrderBook>) {
            books.emplace_back(expected_orders);
        } else {
            books.emplace_back();
        }
    }
    return books;
}

// Returns the number of rejected events, which also keeps the work observable.
template <class Book>
std::size_t applyAll(Book& book, std::span<const Event> events) {
    std::size_t rejected = 0;
    for (const Event& e : events) rejected += applyEvent(book, e) != BookStatus::Ok;
    return rejected;
}

template <class Fn>
double secondsFor(Fn&& fn) {
    const auto start = std::chrono::steady_clock::now();
    fn();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

template <class Book>
constexpr const char* bookName() {
    return std::is_same_v<Book, FastOrderBook> ? "fast" : "baseline";
}

inline int runBenchmarks(int argc, char** argv) {
    benchmark::AddCustomContext("compiler", ORDERFLOW_BENCH_COMPILER);
    benchmark::AddCustomContext("flags", ORDERFLOW_BENCH_FLAGS);
    benchmark::AddCustomContext("seed", std::to_string(kSeed));
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}

}  // namespace orderflow::bench
