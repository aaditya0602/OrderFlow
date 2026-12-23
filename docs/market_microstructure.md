# Market microstructure: concepts and methods

This document defines the terms used by the analytics in `python/analytics`, gives
the formulas that are implemented, and states what the results can and cannot show.

```
orderflow replay FILE --samples samples.csv --levels 10 --every 1
cd python
python -m analytics.report ../samples.csv --out DIR --symbol SYM --source "where the data came from"
```

The report writes `report.html`, which works offline, and `summary.json`. Data from
`generate_events.py` must be labelled with `--synthetic` or the word "synthetic" in
`--source`. Its results describe the generator, not a market.

## Example book

The examples below all use this book. The tick size is $0.01.

| Bid price | Bid shares | Level | Ask price | Ask shares |
|---:|---:|:---:|---:|---:|
| 10.00 | 300 | 1 | 10.02 | 100 |
| 9.99 | 200 | 2 | 10.03 | 400 |

## Concepts

**Bid and ask.** A bid is a resting order to buy and an ask is a resting order to
sell. The best bid is the highest, here 10.00. The best ask is the lowest, here
10.02. Together they are the touch. The mid is their average, 10.01.

**Spread.** The best ask minus the best bid: 10.02 - 10.00 = $0.02, or 2 ticks. In
basis points of the mid it is 0.02 / 10.01 × 10,000 = 19.98 bps. Buying and then
immediately selling a small order costs one full spread, so one trade costs half.

**Depth.** The shares displayed at a price level, or up to a level. The ask has 100
shares at level 1 and a cumulative 500 shares over two levels.

**Liquidity.** How much can be traded quickly and at what cost. It has no single
measure. This project reports spread, depth, and the cost and fill rate of
hypothetical orders. Here a buyer of 100 shares pays 10.02, but a buyer of 300 must
also take shares at 10.03.

**Price-time priority.** Better prices trade first, and at one price the earlier
order trades first. Suppose the 300 shares bid at 10.00 are order A for 200 shares,
entered at 09:30:01, and order B for 100 shares, entered at 09:30:02. A market order
to sell 250 fills all 200 of A and then 50 of B, leaving B with 50.

**Slippage.** The difference between a reference price and the average price paid. A
market order to buy 300 takes 100 at 10.02 and 200 at 10.03, an average of
3,008 / 300 = 10.0267. Against the mid that is 0.01667 / 10.01 = 16.65 bps. Against
the best ask it is 0.00667 / 10.01 = 6.66 bps. The gap, 9.99 bps, is the half-spread.

**Imbalance.** How uneven the displayed shares are between the two sides, from -1
(only asks) to +1 (only bids). At level 1 it is (300 - 100) / (300 + 100) = 0.5. Over
two levels it is (500 - 500) / (500 + 500) = 0. The two depths can disagree.

## Which book states are used

| State | Definition | Treatment |
|---|---|---|
| Usable | both sides present, bid < ask | used |
| Locked | bid = ask | excluded |
| Crossed | bid > ask | excluded |
| One-sided | one side empty | excluded |
| Empty | both sides empty | excluded |

Replay applies the feed as reported and never matches, so locked and crossed states
can appear. They have no meaningful spread. A one-sided book has no mid. The report
gives the number of rows and the share of time in every state. Averages are therefore
conditional on a usable book, and overstate liquidity if one-sided periods are common.

On recorded data, use `--start 09:30 --end 16:00` to leave out pre-market and
after-hours trading. The state in force at the start time is carried into the session.

## Time weighting

A book state is in force from its own timestamp until the next one. For a value x_i in
force for d_i nanoseconds:

    average = sum(x_i d_i) / sum(d_i)      over usable states

Example: a spread of 1 tick for 1 s, 3 ticks for 3 s and 2 ticks for 6 s averages
(1 + 9 + 12) / 10 = 2.2 ticks. Averaging the three updates equally gives 2.0. Equal
weights describe busy moments rather than the session, because updates cluster.

- When several updates share a timestamp, only the last has a duration.
- States that span an intraday bucket edge are split there.
- The last state has no duration, because nothing says how long it lasted.
- With `--every K` above 1, changes between samples are not seen and each sampled
  state is assumed to last until the next sample. Use K = 1 for exact averages.

## Spread and depth

    spread_ticks = (ask_1 - bid_1) / tick
    spread_bps   = (ask_1 - bid_1) / mid × 10,000
    mid          = (ask_1 + bid_1) / 2

The spread distribution is the share of usable time at each value. Quantiles are the
smallest spread at or below which the book spent at least that share of time.

Level k is the k-th populated price, not the price k ticks away. A level that does not
exist counts as zero shares. Its distance from the mid is averaged only over the time
it existed.

## Imbalance and later price moves

For the top k levels:

    I = (Qbid - Qask) / (Qbid + Qask),   Q = shares summed over levels 1 to k

The question is whether I at time t is associated with the mid move from t to t + h.

**Sampling.** Intervals are placed back to back, so no two outcomes share any time.
Horizons are counted in sampled book updates or in clock time. The state at a clock
time is the last one at or before it. I uses only that state. An interval that would
run past the end of the session is dropped, not shortened. Intervals that start or end
in an unusable state are dropped too. All of these are counted. Dropping an interval
because of how it ends uses later information, so a large count there is a warning.

**Slope.** Ordinary least squares, with the move in ticks:

    move = a + b I + u

b is the difference in expected move between I = 0 and I = 1. Standard errors are
Newey-West with s_t = x_t u_t, where x_t = (1, I_t), and

    S   = G_0 + sum_{l=1..L} (1 - l / (L + 1)) (G_l + G_l'),   G_l = sum_t s_t s_{t-l}'
    Var = n / (n - 2) × (X'X)^-1 S (X'X)^-1
    L   = floor(4 (n / 100)^(2/9))

Intervals and p-values use the t distribution with n - 2 degrees of freedom. The
outcomes do not overlap, but imbalance and volatility are persistent, which is why
plain standard errors are not used. Lags count retained samples, so dropped intervals
shorten the gaps slightly.

In simulations with a persistent imbalance and an independent mid, the 5% test
rejected in 6.2% of 1,500 runs with 300 samples each, and in 5.5% of 400 runs with
3,000. The test is slightly too eager in small samples.

**Multiple tests.** The default is two depths and six horizons, so twelve tests. All
are shown, and the verdict uses Holm's correction across them at 5%. If nothing
passes, the report says so and calls it a null result. "No association detected" means
this sample cannot distinguish the slope from zero. It does not show the slope is zero.

**Undefined cases.** If I or the move never varies, the slope is undefined and is
reported that way. Below 30 samples the result is "insufficient data". Spearman's rank
correlation is shown as a description only, without an interval.

**Direction, out of sample.** The first 70% of samples, in time order, fix the sign of
the slope. On the last 30% the rule predicts sign(b) × sign(I). The baseline always
predicts the direction that was more common in the first part. Both are scored on the
same samples: those with a non-zero move and a non-zero imbalance. The interval on the
difference in hit rate is Newey-West.

Most short intervals have no move. They cannot be scored for direction, so they are
counted, and a second hit rate treats them as misses. A high hit rate among moves says
nothing about when a move will happen. The direction intervals are not corrected for
multiple tests.

**Reading the result.** An association is not a profit. Trading on it means crossing
the spread, so a predicted move below the half-spread does not cover its cost, before
fees and latency.

**Synthetic data.** The generator has a hidden reference price. New orders are placed
around it, and executions hit the side it has moved through. The displayed book takes
time to catch up, so imbalance partly reveals a move that has already been decided. A
strong association in synthetic data is expected and says nothing about real markets.

## Execution cost

Hypothetical market orders are decided at evenly spaced times. With quantity q_k and
price p_k at level k, an order of size Z takes from each level in turn:

    take_k  = min(q_k, max(0, Z - (q_1 + ... + q_{k-1})))
    filled  = sum(take_k)
    average = sum(take_k p_k) / filled

With sign +1 for a buy and -1 for a sell, positive values are costs:

    against mid   = sign × (average - mid) / mid × 10,000
    against touch = sign × (average - touch) / mid × 10,000
    fill rate     = total shares filled / total shares ordered

Both use the mid at the decision time as denominator, so without latency they differ by
exactly the half-spread.

**Unfilled shares.** In the example book an order for 800 shares fills 500, a fill rate
of 62.5%, at an average of 10.028, or 17.98 bps. The other 300 are reported as unfilled
and get no price. The slippage of a partly filled order understates the cost of the
whole order. Averages cover every order with some fill. A separate column covers only
fully filled orders, which are a selected group: the times when the book was deep.

**Fees.** A fee of f dollars per share adds f / mid × 10,000 bps. At $0.003 and a mid of
10.01 that is 3.00 bps. The default fees are illustrations, not any venue's prices.

**Latency.** An order decided at t is filled against the last state at or before
t + latency, but still measured against the mid and touch at t. In the example, if the
100 shares at 10.02 are gone on arrival, 300 shares fill at 10.03 and cost 19.98 bps
instead of 16.65. Every latency uses the same decision times, so the reported effect is
a paired difference, with a Newey-West interval. Decisions made from an unusable book
are excluded, as are those that meet a crossed or locked book at any tested latency. If
the needed side is empty on arrival, the order counts as unfilled.

Decision times are unrelated to any signal. The latency result therefore reflects drift
and changing depth. A strategy acting on a signal that others also see would usually
lose more to delay than this shows.

## Limits

- **Visible orders only.** Hidden and reserve shares are not in the book, and only the
  sampled levels are used. Real fills could be better than shown.
- **No market impact.** The orders do not remove liquidity, and nobody reacts to them.
  Real costs, especially for large orders, could be higher.
- **Replay is not a counterfactual.** Recorded history shows what happened without the
  order. It cannot show how the market would have responded to it.
- **One venue.** A single exchange feed is not the consolidated market. The best price
  elsewhere may be better.
- **One session.** Results from one security on one day do not establish that a pattern
  holds on other days or for other securities.
