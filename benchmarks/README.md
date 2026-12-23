# Benchmarks

Three programs compare `OrderBook` (baseline) with `FastOrderBook` (fast). Both books get the
same events through the same code. Measured results belong in `docs/performance_report.md`.

## Running

```bash
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --target order_book_bench replay_bench latency_bench

build-release/order_book_bench --benchmark_repetitions=5 --benchmark_out=order_book.json
build-release/order_book_bench --large          # 10M events, needs about 600 MB of memory
build-release/replay_bench --benchmark_repetitions=5 --benchmark_out=replay.json
build-release/latency_bench --reps 5 > latency.json
```

Use `--benchmark_filter=<regex>` to select runs, for example `'balanced/events:1000000/'`.
`latency_bench` accepts `--events`, `--active`, `--seed`, `--reps` and
`--mix balanced|cancel_burst`. Every program records compiler and flags in its output.

## Workloads

`workload.hpp` generates events from a seed. It applies each one to a baseline book as it goes, so
every event is valid; the benchmarks fail if a book rejects one.

- New orders land close to the touch with a long tail, at most `depth_ticks` away, and never cross.
- **balanced**: 10% replaces, 4% partial cancels, about 16% of the remaining removals are executions, and
  the rest is adds and deletes that keep the book near its target size.
- **cancel_burst**: runs of up to 10,000 net removals, half of them at the best price, then refills.
- Removed orders are chosen uniformly from the live ones. Real cancels favour recent orders, so
  this is harder on the caches than a real feed.

## What is measured

| Benchmark | Question |
|---|---|
| `order_book_bench` `throughput/*` | Events per second by event count, active orders and mix |
| `order_book_bench` `depth/*` | Effect of the number of price levels, including the range that is bad for the fast book |
| `order_book_bench` `prefill/*` | Filling an empty fast book, growing on demand or reserved. `construct_us` is the untimed cost of reserving |
| `order_book_bench` `after_prefill/*` | Whether that choice still matters once the book is full |
| `replay_bench` `BM_ParseOnly`, `BM_BookOnly`, `BM_ParseAndBook` | Share of parsing in end-to-end replay of in-memory ITCH bytes |
| `replay_bench` `BM_Partitioned` | Scaling with 64 instruments split over 1 to 8 threads. Fails unless all books match a single-threaded run |
| `latency_bench` | P50, P99, P99.9 and maximum per event, allocations per event, peak heap bytes |

Building the starting book, partitioning events, starting threads and destroying books are not
timed.

## Reading the results

- **WSL2 is a virtual machine.** The host decides which physical core runs a virtual CPU, so pinning
  with `taskset` inside WSL2 does not select a performance or an efficiency core. On a hybrid laptop,
  runs can differ for that reason alone. Use repetitions, compare medians, and look at the spread.
- **Hardware counters** (`perf stat -e cycles,cache-misses`) are not available in WSL2 by default.
- **Power and heat**: use mains power, close other programs, and expect clocks to drop in long runs.
- **Thread scaling** on a hybrid CPU is not linear even for independent work, because the cores are
  not equal and the slowest worker sets the time. Instruments here are equally active; in a real feed
  they are not, which makes partitions uneven.
- **Latency numbers include the timer.** `timer_overhead_ns` reports its cost and nothing is
  subtracted. The serializing timestamps also prevent overlap between neighbouring events, so the
  median is higher than the inverse of throughput.
- **The maximum** mostly shows interrupts and host scheduling. Compare P99.9 across repetitions before
  drawing conclusions about the book.
- **Peak heap** is the usable size of live blocks, without allocator headers or untouched pages.
- A debug or sanitizer build says nothing about performance. Check `flags` in the output.
