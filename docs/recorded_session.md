# A recorded session: NASDAQ, 30 December 2019

One full day of NASDAQ TotalView-ITCH 5.0, replayed on 2026-12-23. The data is not in this
repository; [data/README.md](../data/README.md) explains how to get it.

| | |
|---|---|
| File | `12302019.NASDAQ_ITCH50.gz`, 3,524,013,057 bytes, 8,251,407,909 decompressed |
| Integrity | gzip CRC passed. NASDAQ lists an MD5 file, but it returned 404 |
| End of data | the last message is the system event "end of messages"; there is no zero-length marker |

## Correctness

| Check | Result |
|---|---|
| Messages | 268,744,780, none malformed or unsupported |
| Book events | 263,241,937 across 8,892 securities, **none rejected** |
| End of day | every book is empty, as the feed deletes all remaining orders |
| Baseline against fast book, after 130M events | same hash for every book, 1,769,534 resting orders |
| Checkpoint at 130M events, resumed for 10M | same as an uninterrupted run |
| Python reference, AAN, ABCB, ABEO, ACOR | same hash after each of 131,030 events, both C++ books |
| Python reference, AAPL and KO | same at all 12 points checked, no rejections in 1,856,117 events |
| Crossed or locked books, 09:30 to 16:00, AAPL, KO, AAN | none |

A rejected event would mean that the feed referred to an order the engine did not have, or removed more
shares than it held, so zero rejections over a full day is strong evidence for the parser and the books.
The end-of-day comparison alone would prove little, because empty books always match. That is why the books
were also compared in the middle of the day.

## Speed

Reading the decompressed file from the WSL2 disk, on mains power, with the file's pages dropped from memory
before each run. Two alternating runs of each program, both shown.

| | Fast | Baseline |
|---|---:|---:|
| Wall time | 45 s, 46 s | 131 s, 138 s |
| Events per second | 5.8M, 5.7M | 2.0M, 1.9M |
| CPU time in user code | 40.5 s, 40.9 s | 127.6 s, 134.3 s |
| CPU time in the kernel, mostly reading the file | 4.1 s, 4.7 s | 3.6 s, 3.6 s |

Framing and parsing alone took 3.8 s of user time, about 14 ns per message. That leaves about 140 ns per event
for the fast book and 480 ns for the baseline, a ratio of 3.4.

**This is still much slower per event than the synthetic benchmarks**, where the fast book needs 25 to 80 ns. A
real day interleaves thousands of books with 1.8 million resting orders between them. The synthetic benchmarks
measure one busy book and should not be read as full-feed rates.

### What made it faster

The first version took 62 to 77 s with the fast book over three runs. Three changes brought it to 46 s, with the
same final state, the same state in the middle of the day and a byte-identical checkpoint:

- **Dropping pages after reading them.** The file is larger than the machine's memory. Once the page cache was
  full, the kernel spent most of its time making room. Reading the whole file, without processing it, went from
  15.0 s to 4.6 s. The baseline gains from this too: its one earlier run took 157 s.
- **Prefetching.** Consecutive events usually belong to different books. The replay engine now looks up to 15
  messages ahead and asks the processor to load what they will touch, in four steps: id index, order, price level,
  neighbouring orders. This never changes a book. Only the fast book supports it, because its data can be located
  without following pointers through a tree.
- **Searching for a price from the best price outwards**, instead of over the whole side.

On the first 60 million events, held in memory, the search alone reduced user time by about 6%, and search and
prefetching together by about 25%. In a sampling profile, the share of samples in the id lookup fell from 34% to
4%. Lookups were already short, 72% ending at the first slot, so that time was spent waiting for memory. This
fits cache misses as the main cost, but hardware counters are needed to confirm it.

Two further ideas made no measurable difference and were left out: prefetching more of the price ladder, and
prefetching the new price level of a replaced order. Huge pages (`GLIBC_TUNABLES=glibc.malloc.hugetlb=1`) gave a
few percent more without any code change, and are not used in the numbers above.

## Three securities, 09:30 to 16:00

Chosen for different liquidity before looking at any results.

| | AAPL | KO | AAN |
|---|---:|---:|---:|
| Book updates | 1,477,243 | 338,282 | 34,751 |
| Average spread, ticks | 2.64 | 1.02 | 6.10 |
| Average spread, bps | 0.91 | 1.85 | 10.86 |
| Average shares at best bid / ask | 248 / 223 | 1,703 / 1,558 | 111 / 73 |
| Cost of buying 100 shares, bps from mid | 0.49 | 0.95 | 11.48 |
| Cost of buying 1,000 shares, bps from mid | 1.14 | 1.21 | 40.20 |
| Shares filled for a 5,000 share buy, top 10 levels | 70% | 99.9% | 33% |

AAPL has the tightest spread in relative terms but little depth at each price. KO is held at the one-tick
minimum with a long queue. In AAN, ten times the size costs more than three times as much per share.
Partly filled orders are only priced for the part that fills.

### Does imbalance precede price moves?

Imbalance at the best prices, against the mid move that follows. Slopes are in ticks, for imbalance going from 0
to 1, with Newey-West 95% intervals. The hit rate is out of sample and counts only intervals with a move.

| Security | Horizon | Slope | 95% interval | Hit rate | Baseline | Intervals with no move |
|---|---|---:|---|---:|---:|---:|
| AAPL | 100 ms | 0.08 | 0.07 to 0.08 | 63.5% | 49.7% | 83% |
| AAPL | 1 s | 0.26 | 0.21 to 0.31 | 58.5% | 51.1% | 34% |
| AAPL | 10 s | 0.07 | -0.47 to 0.61 | 48.6% | 49.3% | 3% |
| KO | 100 ms | 0.01 | 0.01 to 0.01 | 89.8% | 52.5% | 99% |
| KO | 1 s | 0.09 | 0.08 to 0.10 | 89.2% | 47.3% | 95% |
| KO | 10 s | 0.30 | 0.25 to 0.35 | 73.8% | 47.0% | 72% |
| AAN | 100 ms | 0.01 | 0.01 to 0.01 | 59.9% | 51.1% | 99% |
| AAN | 1 s | 0.09 | 0.05 to 0.13 | 60.4% | 47.1% | 91% |
| AAN | 10 s | 0.40 | 0.23 to 0.56 | 59.8% | 51.6% | 51% |

- There is an association at short horizons in all three. In AAPL it is gone by 10 seconds.
- KO's high hit rate covers few cases: the price moved in only 5% of one-second intervals. With a one-tick
  spread and long queues, the price mostly moves when a queue empties, and imbalance shows which one is shorter.
- **This is not a trading result.** Every slope in the table is smaller than the half-spread (1.32, 0.51 and
  3.05 ticks), before fees, queue position and latency. The full report also has KO slopes above its half-spread,
  up to 1.98 ticks over 1,000 updates with five levels. Those describe the extreme case of a completely one-sided
  book, rest on 338 intervals, and the direction rule did not beat its baseline there.
- It is one day, just before a holiday, and three securities.

## Reproduce

```bash
F=12302019.NASDAQ_ITCH50
build/orderflow replay $F                                      # add --book baseline to compare
build/orderflow replay $F --max-events 130000000               # books compared mid-session

build/orderflow extract $F KO ko.itch
python python/spot_check.py ko.itch --cli build/orderflow --points 50000 330000
build/orderflow replay ko.itch --samples ko.csv --levels 10
cd python && python -m analytics.report ../ko.csv --out analytics/output \
    --source "NASDAQ TotalView-ITCH sample, 2019-12-30" --start 09:30 --end 16:00
```
