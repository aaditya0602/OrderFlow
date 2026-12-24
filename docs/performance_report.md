# Performance report

Measured on 2026-12-23 at commit `0dccb2d`. Raw output is in
[`benchmarks/results`](../benchmarks/results), and
[`benchmarks/README.md`](../benchmarks/README.md) explains the workloads and how to rerun them.

## Summary

- The optimized book is **2.1 to 3.7 times faster** than the baseline on the main workloads, with
  about half the median latency. Tail latency is also lower in every run, but by an amount that varies.
- It **loses by 2.6 times** with about 48,000 price levels. The baseline's tree suits that case better.
- Preallocation speeds up filling a book but makes no measurable difference once it is full.
- A **recorded full day is far slower per event** than these synthetic workloads: about 140 ns in the fast book
  and 480 ns in the baseline. See [recorded_session.md](recorded_session.md).
- Parsing accounts for roughly 25% to 40% of synthetic replay time with the fast book.

## Setup

| | |
|---|---|
| CPU | Intel Core Ultra 7 256V, 8 cores (4 performance, 4 low-power), laptop |
| System | Windows 11, WSL2 kernel 6.6.87.2, Ubuntu 26.04 |
| Power | On battery, Balanced plan; repeated on mains, see below |
| Compiler | GCC 15.2.0, `-O3 -DNDEBUG`, no `-march=native` |
| Seed | 42 |
| Repetitions | 5 (3 for 10M events); tables show medians |

Treat the ratios between books as the result, not the absolute rates. WSL2 is a virtual machine
on a hybrid laptop CPU, so absolute rates will differ elsewhere. All
data is synthetic. Order removals are uniformly random, which is harder on caches than a real feed.

## Throughput on pre-decoded events

Million events per second, baseline → fast. Building the starting book is not timed.

| Events | Active orders | Balanced | Ratio | Cancel burst | Ratio |
|---:|---:|---|---:|---|---:|
| 100k | 1,000 | 17.9 → 40.3 | 2.3 | 16.0 → 41.6 | 2.6 |
| 100k | 10,000 | 16.4 → 41.1 | 2.5 | 16.0 → 50.8 | 3.2 |
| 100k | 100,000 | 14.3 → 36.9 | 2.6 | 15.2 → 49.2 | 3.2 |
| 100k | 1,000,000 | 5.9 → 12.0 | 2.1 | 6.6 → 15.2 | 2.3 |
| 1M | 1,000 | 17.2 → 39.5 | 2.3 | 15.7 → 41.6 | 2.6 |
| 1M | 10,000 | 15.8 → 39.4 | 2.5 | 15.6 → 43.7 | 2.8 |
| 1M | 100,000 | 12.4 → 35.8 | 2.9 | 11.6 → 41.1 | 3.5 |
| 1M | 1,000,000 | 5.3 → 12.3 | 2.3 | 6.4 → 16.1 | 2.5 |
| 10M | 10,000 | 15.8 → 40.1 | 2.5 | 15.5 → 47.4 | 3.1 |
| 10M | 100,000 | 11.3 → 30.2 | 2.7 | 10.7 → 39.0 | 3.7 |

The coefficient of variation was below 5% in most rows and at most 13%.

## Latency per event

Nanoseconds, 100,000 active orders, 1M events after warmup. The numbers include the timer, whose own
median is 14.5 ns.

| Workload | Book | P50 | P99 | P99.9 |
|---|---|---:|---:|---:|
| Balanced | baseline | 96 | 390 | 567 |
| Balanced | fast | 49 | 183 | 305 |
| Cancel burst | baseline | 84 | 482 | 895 |
| Cancel burst | fast | 44 | 127 | 204 |

Maxima are not compared. They reached 175 to 435 µs for every book, and the empty timer loop alone
reached 154 µs, so they show host scheduling rather than the book.

## Repeat on mains power

The suite was run again on mains power, with a download of about 0.5 MB/s in the background
([raw output](../benchmarks/results/mains)). Power was not the limiting factor: the median throughput
change was under 1%, with single rows between -20% and +18%. The fast book was 2.2 to 3.5 times faster.

Tail latency was less stable than throughput:

| Workload | Book | P99.9, first run | P99.9, second run |
|---|---|---:|---:|
| Balanced | baseline | 567 | 667 |
| Balanced | fast | 305 | 506 |
| Cancel burst | baseline | 895 | 1,236 |
| Cancel burst | fast | 204 | 296 |

The order of the two books is the same in both runs. The size of the P99.9 gap is not reliable on this machine.

## Memory

At 100,000 active orders, balanced workload:

| | Baseline | Fast, reserved | Fast, growing |
|---|---:|---:|---:|
| Allocations per event, steady state | 1.02 | 0 | 0 |
| Peak heap | 9.5 MB | 6.6 MB | 9.4 MB |

## Questions

**Does preallocation reduce tail latency?** Not in steady state. The growing variant's P99 and P99.9
were the same as the reserved variant's or slightly lower, within run-to-run variation. During
the initial fill, reserving cut the worst event from about 500 µs to 50-75 µs, because the pool no
longer doubles, but its P99 was worse (144 against 120 ns, and 147 against 67 ns).

For filling the book, reserving raised throughput by 35% to 37% at 10,000 and 100,000 orders. At one
million it saved 6 ms and cost 15 ms up front, a net loss.

**Does contiguous storage improve cache locality?** Probably, but this is not proven here. The
advantage grows from 2.3 to 2.9 times as the balanced book goes from 1,000 to 100,000 orders, which
fits fewer cache misses. It also comes from removing allocations, and the two were not separated.
Hardware counters are not available in this WSL2 setup.

**How does performance change with active orders?** Both books slow down slowly up to 100,000 orders
and by 45% to 70% from there to one million, where the data no longer fits in cache.

**Parsing or updating?** For 1M events: parsing alone takes 13.3 ms, updating the fast book 25.0 ms,
and both together 33.2 ms. The stages overlap in the processor, so they do not add up. Parsing is
40% of the combined time measured alone, and 25% measured as the time it adds. With the baseline
the same figures are 19% and 13%. End to end, replay from memory runs at 14.0M events per second with
the baseline and 30.1M with the fast book.

**What happens during cancel bursts?** The fast book runs faster than on the balanced mix at every size,
by 3% to 34%. The baseline changes by -11% to +20%. Removing an order from the fast book is an index lookup and a few link updates.

**Does parallel processing help?** Yes, across 64 equally active instruments, 2M events:

| Threads | Baseline, M/s | Speedup | Fast, M/s | Speedup |
|---:|---:|---:|---:|---:|
| 1 | 7.6 | 1.0 | 21.4 | 1.0 |
| 2 | 14.8 | 1.9 | 45.2 | 2.1 |
| 4 | 36.5 | 4.8 | 84.9 | 4.0 |
| 8 | 52.4 | 6.9 | 115.5 | 5.4 |

Final books match the single-threaded run. Speedups above the thread count are likely
because each core then holds fewer books in its own cache, but that was not verified. A real feed has very uneven
activity per instrument and would scale worse.

## Later change to the price search

The results in this report predate a change to how the fast book finds a price level: it now searches from the
best price outwards. Six alternating repetitions per version of the 1M event and depth benchmarks showed medians
between -4% and +10%, and 45,000 ticks of depth at -2%. The tables were not replaced, as no conclusion changes.
Prefetching is part of the replay engine and does not affect these benchmarks.

## Where the fast book loses

200,000 events, 100,000 active orders, spread over more and more price levels:

| Price levels, both sides | Baseline, M/s | Fast, M/s | Ratio |
|---:|---:|---:|---:|
| 203 | 14.4 | 36.6 | 2.5 |
| 1,977 | 10.1 | 26.2 | 2.6 |
| 16,714 | 5.5 | 11.6 | 2.1 |
| 47,702 | 3.6 | 1.4 | 0.4 |

Adding or removing a level shifts every better level in a sorted array. That is cheap when activity is near
the best price and expensive when it is spread evenly over tens of thousands of levels.

## Not yet measured

- Native Linux with `perf`: cache misses, branch misses, and pinned cores.
- A fixed clock.
