"""Cost of hypothetical market orders against the displayed book.

Orders do not change the book, and only sampled levels can be filled. Shares
beyond them are reported as unfilled and never priced.
"""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from . import stats
from .book import CROSSED, LOCKED, PRICE_UNITS_PER_DOLLAR, Book

SIDES = ("buy", "sell")


def walk(price: np.ndarray, qty: np.ndarray, size: int) -> tuple[np.ndarray, np.ndarray]:
    """Shares filled and notional (price units) for each row of a (rows, levels) side."""
    ahead = np.cumsum(qty, axis=1) - qty
    take = np.clip(size - ahead, 0, qty)
    return take.sum(axis=1), (take * np.nan_to_num(price)).sum(axis=1)


@dataclass(frozen=True)
class Decisions:
    """Decision rows, and per latency the row the order meets on arrival."""

    decision: np.ndarray
    arrival: dict[int, np.ndarray]
    candidates: int
    unusable_at_decision: int
    crossed_or_locked_on_arrival: int


def decide(book: Book, latencies: list[int], samples: int) -> Decisions:
    """Evenly spaced decision times. Every latency keeps the same times, so
    differences between latencies are paired."""
    last = book.end - max(latencies)
    if last <= book.t[0]:
        raise ValueError("session is shorter than the largest latency")
    times = np.unique(np.linspace(book.t[0], last, samples).astype(np.int64))
    decision = book.as_of(times)
    arrival = {latency: book.as_of(times + latency) for latency in latencies}
    usable = book.usable[decision]
    state = book.state
    clean = np.all([~np.isin(state[row], (CROSSED, LOCKED)) for row in arrival.values()], axis=0)
    keep = usable & clean
    return Decisions(decision[keep], {k: v[keep] for k, v in arrival.items()}, len(times),
                     int((~usable).sum()), int((usable & ~clean).sum()))


def slippage(book: Book, decision: np.ndarray, arrival: np.ndarray, side: str,
             size: int) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Filled shares, and slippage of the filled part against the decision-time mid
    and touch, both in bps of that mid. Positive is a cost; NaN if nothing filled."""
    buy = side == "buy"
    price, qty = (book.ask_price, book.ask_qty) if buy else (book.bid_price, book.bid_qty)
    filled, notional = walk(price[arrival], qty[arrival], size)
    average = np.divide(notional, filled, out=np.full(len(filled), np.nan), where=filled > 0)
    mid, touch = book.mid[decision], price[decision, 0]
    sign = 1 if buy else -1
    return filled, sign * (average - mid) / mid * 1e4, sign * (average - touch) / mid * 1e4


def _mean(values: np.ndarray) -> float | None:
    return float(values.mean()) if len(values) else None


def study(book: Book, sizes: list[int], latencies: list[int], fees: list[float],
          samples: int) -> dict[str, object]:
    """Average cost per side, size and latency, plus the paired effect of latency.

    `fees` are dollars per share, added on top of slippage against the mid.
    """
    latencies = sorted(set(latencies) | {0})
    d = decide(book, latencies, samples)
    dollars = book.mid[d.decision] / PRICE_UNITS_PER_DOLLAR
    costs, effects = [], []
    for side in SIDES:
        for size in sizes:
            base = None
            for latency in latencies:
                filled, vs_mid, vs_touch = slippage(book, d.decision, d.arrival[latency], side, size)
                some, full = filled > 0, filled == size
                cost = _mean(vs_mid[some])
                fee_bps = _mean(1e4 / dollars[some])
                costs.append({
                    "side": side, "size": size, "latency_ns": latency, "orders": len(filled),
                    "fill_rate": float(filled.sum() / (size * len(filled))) if len(filled) else None,
                    "fully_filled_share": _mean(full.astype(float)),
                    "orders_with_no_fill": int((~some).sum()),
                    "slippage_mid_bps": cost,
                    "slippage_touch_bps": _mean(vs_touch[some]),
                    "slippage_mid_bps_fully_filled": _mean(vs_mid[full]),
                    "total_cost_bps_by_fee": {
                        f"{fee:g}": None if cost is None else cost + fee * fee_bps for fee in fees},
                })
                if latency == 0:
                    base = vs_mid
                    continue
                change = vs_mid - base
                change = change[np.isfinite(change)]
                fit = stats.mean(change)
                effects.append({
                    "side": side, "size": size, "latency_ns": latency, "orders": len(change),
                    "change_bps": _mean(change), "ci": [fit.low, fit.high] if fit else None,
                })
    return {
        "decision_times": d.candidates,
        "excluded_unusable_at_decision": d.unusable_at_decision,
        "excluded_crossed_or_locked_on_arrival": d.crossed_or_locked_on_arrival,
        "costs": costs,
        "latency_effects": effects,
    }
