# OrderFlow

[![CI](https://github.com/aaditya0602/OrderFlow/actions/workflows/ci.yml/badge.svg)](https://github.com/aaditya0602/OrderFlow/actions/workflows/ci.yml)

A C++20 engine that reconstructs limit order books from NASDAQ TotalView-ITCH 5.0
data, simulates exchange matching, and measures its own correctness and speed.

- **Reconstruction**: parses the binary feed and maintains one order-level book per security.
- **Matching**: a price-time priority simulator for limit and market orders, kept
  separate from reconstruction so that recorded executions are never matched twice.
- **Two books, one contract**: a `std::map` baseline and a cache-friendly
  implementation with no steady-state allocation, checked against each other and
  against an independent Python reference after every event.
- **Analytics**: spread, depth, order book imbalance and execution cost, in Python.

Performance results, including the cases where the optimized book loses, are in
[docs/performance_report.md](docs/performance_report.md).

## Quick start

Needs Linux or WSL, a C++20 compiler (CI uses GCC 13 and Clang 18), CMake 3.24+, Ninja and
Python 3.12+. GoogleTest and Google Benchmark are downloaded by CMake.

```bash
pip install -r python/requirements.txt
scripts/check.sh build            # configure, build, run the C++ tests
python -m pytest python           # Python tests

# Generate a synthetic session and replay it
python python/generate_events.py data/synthetic/demo.itch --events 1000000 --seed 1
build/orderflow replay data/synthetic/demo.itch
```

Compare the C++ books with the Python reference on random streams:

```bash
python python/differential_test.py --cli build/orderflow
```

Produce the analytics report for one security:

```bash
build/orderflow replay data/synthetic/demo.itch --symbol AAA --samples data/synthetic/demo.csv --levels 10
cd python && python -m analytics.report ../data/synthetic/demo.csv --out analytics/output --synthetic
```

Try the matching simulator:

```console
$ printf 'limit sell 1 300 100.03\nlimit sell 2 450 100.05\nmarket buy 3 450\n' | build/orderflow match
resting filled=0 remaining=300
resting filled=0 remaining=450
fill 300 @ 100.0300 maker=1 taker=3
fill 150 @ 100.0500 maker=2 taker=3
filled filled=450 remaining=0 average=100.036666667
```

`orderflow replay` also supports paced replay (`--speed 1` for original speed, `--speed 100`
for 100 times faster), per-event traces (`--trace`), and checkpoints (`--checkpoint-out`,
`--resume`).

## How correctness is checked

| Check | What it covers |
|---|---|
| Unit tests | Every operation, rejection reason, message layout and matching rule |
| Lockstep fuzzing | Both C++ books after every operation, including invalid ones and id collisions |
| Differential test | Both C++ books against a Python reference written from the interface contract only, comparing a hash of the full book after every event |
| Recorded day | 263M real events with no rejections, both books equal mid-session, six securities checked against Python |
| Checkpoints | Stopping and resuming gives the same state as an uninterrupted run |
| Sanitizers | All C++ tests under AddressSanitizer and UndefinedBehaviorSanitizer in CI |

## Layout

```
include/orderflow/  public headers; book_common.hpp defines the shared contract
src/  apps/         implementation and command line tool
tests/  benchmarks/ GoogleTest and Google Benchmark
python/             reference engine, event generator, differential test, analytics
docs/               architecture, ITCH messages, microstructure, performance, roadmap
data/               how to obtain market data; none is stored here
```

## Status

The engine has replayed a full recorded NASDAQ day: 263 million book events across 8,892
securities with none rejected, see [docs/recorded_session.md](docs/recorded_session.md).
Hardware-counter profiling on native Linux is still open, see the [roadmap](docs/roadmap.md).
Analytics results on synthetic data describe the generator, not a market.

## License

[MIT](LICENSE). Market data is not included and is subject to its provider's terms.
