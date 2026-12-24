# Scope and phases

OrderFlow reconstructs limit order books from order-level market data, simulates
exchange matching, and measures both correctness and performance.

Each phase ends with a check that can be run, not with a feature list.

| Phase | Deliverable | Done when | Status |
|---|---|---|---|
| 0. Foundation | Build, CI, frozen interfaces, this document | A clean checkout builds on Linux | Done |
| 1. Baseline book and matching | `OrderBook`, `MatchingEngine` | Unit tests pass under ASan and UBSan | Done |
| 2. Market data | ITCH 5.0 parser, frame reader | Every supported message decodes to the documented layout | Done |
| 3. Independent validation | Python reference engine, event generator | C++ and Python agree after every event on randomized streams | Done |
| 4. Replay | Replay engine, CLI, checkpoints | Repeated and resumed runs reach the same state hash | Done |
| 5. Performance | `FastOrderBook`, benchmarks, report | Fast book matches the baseline on every differential test, and results are reproducible | Done on WSL2 |
| 6. Analytics | Spread, depth, imbalance, execution cost | Reports regenerate from a single command | Done, on synthetic and recorded data |
| 7. Real data | Full-day NASDAQ sample file, `perf` analysis | Zero rejected events on a recorded day; the performance report is updated with native Linux numbers | Recorded day done, see [recorded_session.md](recorded_session.md); `perf` on native Linux open |

## Ground rules

- **Reconstruction and matching are separate.** Replay applies what the feed
  reports. It never generates a match, even when the book is crossed.
- **Prices are integers**, in units of $0.0001.
- **Rejected operations change nothing**, and all implementations report the same reason.
- **The wire format is the only file format.** Synthetic data is written as
  length-prefixed ITCH 5.0, so tests exercise the same path as recorded data.
- **No measured claim without its context**: hardware, compiler, flags, seed and workload.

## Out of scope for now

Event-driven backtesting, `pybind11` bindings, networking, hidden order modelling,
auctions, self-trade prevention, and any message broker or service infrastructure.
