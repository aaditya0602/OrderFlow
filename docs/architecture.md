# Architecture

```
 ITCH 5.0 file
      |
 ItchFrameReader     splits the stream into length-prefixed messages
      |
 ItchParser          decodes one message into an Event, or classifies it
      |
 ReplayEngine        filters, paces, routes by instrument, checkpoints
      |
 applyEvent          applies what the feed reported, never matches
      |
 OrderBook  or  FastOrderBook          MatchingEngine
   one per instrument                    owns a separate, hypothetical book
      |
 CLI: summary, trace CSV, samples CSV  -->  python/analytics
```

## Reconstruction and matching are separate

A recorded feed already contains its executions. If replay also matched crossing
orders, each trade would be applied twice and the book would drift from the exchange's.
So `applyEvent` only applies reported changes, and a book that is briefly crossed stays
crossed. `MatchingEngine` owns its own book and is the only code that generates fills.

To price a hypothetical order against recorded data, use `estimateMarketOrder`. It
walks the displayed depth and cannot modify the book.

## One contract, three implementations

`book_common.hpp` defines the operations, the order in which invalid input is checked,
and a hash of the full book state (price, id and quantity of every order, in priority
order). `OrderBook`, `FastOrderBook` and `python/reference_engine.py` all implement it.
Comparing hashes after each event finds the first event at which two implementations
disagree, not only a wrong final state.

Rejected operations leave the book unchanged and return a reason. Replay counts them
and continues. On a complete recorded session the count should be zero, which makes it
a check on the parser and the book.

## Books

| | `OrderBook` | `FastOrderBook` |
|---|---|---|
| Price levels | `std::map` | sorted contiguous vector per side, best price at the back |
| Orders in a level | `std::list` | doubly linked list through a preallocated pool, 32-bit indices |
| Id lookup | `std::unordered_map` to a list iterator | open addressing, linear probing, backward-shift deletion |
| Allocation | about one per event | none until the expected order count is exceeded |
| New or emptied level | O(log levels) | O(levels), cheap near the touch |

The sorted vector is a deliberate trade. Activity concentrates at the best prices, where
only the last few entries move. With tens of thousands of price levels per side the tree
wins; the performance report shows where.

A full feed jumps between thousands of books, so most events touch memory that is not in
cache. `ReplayEngine` therefore decodes a few messages ahead and lets `FastOrderBook`
prefetch what they will need. This only reads: a prefetch based on outdated state is
wasted, never wrong. [recorded_session.md](recorded_session.md) has the measured effect.

`OrderBook` is move-only because its id index holds iterators into its own lists.

## Prices, time and order

- Prices are 64-bit integers in units of $0.0001, the ITCH resolution.
- Events are applied in stream order. Timestamps only control paced replay, so events
  with equal timestamps are never reordered.
- A replacement gets a new id and loses its time priority, as ITCH specifies.

## Parallelism

Order matters within an instrument and not between instruments. The unit of parallel
work is therefore the instrument: `replay_bench` partitions events by locate code, gives
each worker its own books, and checks that the final hashes equal a single-threaded run.
A single book is never shared between threads. The CLI is single-threaded.

## Checkpoints

A checkpoint stores the stream offset, symbol directory, counters and every resting order
in priority order, followed by a checksum. Everything is validated before the engine
changes, so a corrupt file leaves it as it was. Resuming needs a seekable, uncompressed input.

## Known limits

- Halts, auctions and the opening and closing crosses are parsed but not modelled.
- The matching simulator has no hidden orders, time-in-force options, fees or self-trade
  prevention.
- `ItchFrameReader` cannot tell a file cut exactly between two messages from one without
  an end marker, see [itch_messages.md](itch_messages.md).
- A notional value above about 9.2e14 dollars would overflow.
- The latency benchmark needs glibc, so the benchmarks build on Linux only.
