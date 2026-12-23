"""Sampled book states and the time they were in force."""

from __future__ import annotations

import re
from dataclasses import dataclass
from pathlib import Path

import numpy as np
import pandas as pd

PRICE_UNITS_PER_DOLLAR = 10_000
NS_PER_SECOND = 1_000_000_000

# A state is usable when it has both sides and bid < ask.
STATES = ("usable", "locked", "crossed", "one_sided", "empty")
USABLE, LOCKED, CROSSED, ONE_SIDED, EMPTY = range(5)


@dataclass(frozen=True)
class Book:
    """Row i is the displayed book from t[i] until t[i + 1]; the last row until `end`.

    Price and quantity arrays are (rows, levels), best level first. A missing
    level has price NaN and quantity 0.
    """

    t: np.ndarray
    bid_price: np.ndarray
    bid_qty: np.ndarray
    ask_price: np.ndarray
    ask_qty: np.ndarray
    end: int

    def __post_init__(self) -> None:
        if len(self.t) == 0:
            raise ValueError("no book samples")
        if np.any(np.diff(self.t) < 0):
            raise ValueError("timestamps decrease; samples must be in stream order")

    @property
    def levels(self) -> int:
        return self.bid_price.shape[1]

    @property
    def state(self) -> np.ndarray:
        bid, ask = self.bid_price[:, 0], self.ask_price[:, 0]
        no_bid, no_ask = np.isnan(bid), np.isnan(ask)
        return np.select(
            [no_bid & no_ask, no_bid | no_ask, bid > ask, bid == ask],
            [EMPTY, ONE_SIDED, CROSSED, LOCKED],
            USABLE,
        )

    @property
    def usable(self) -> np.ndarray:
        return self.state == USABLE

    @property
    def mid(self) -> np.ndarray:
        """Mid in price units, NaN where the state is not usable."""
        return np.where(self.usable, (self.bid_price[:, 0] + self.ask_price[:, 0]) / 2, np.nan)

    def as_of(self, times: np.ndarray) -> np.ndarray:
        """Row of the last state at or before each time; -1 before the first."""
        return np.searchsorted(self.t, times, side="right") - 1


def from_frame(frame: pd.DataFrame) -> Book:
    levels = sum(bool(re.fullmatch(r"bid_price_\d+", c)) for c in frame.columns)
    if levels == 0:
        raise ValueError("no bid_price_N columns")

    def side(name: str) -> tuple[np.ndarray, np.ndarray]:
        price = frame[[f"{name}_price_{i}" for i in range(1, levels + 1)]].to_numpy(float)
        qty = frame[[f"{name}_quantity_{i}" for i in range(1, levels + 1)]].to_numpy(np.int64)
        return np.where(qty > 0, price, np.nan), np.where(np.isnan(price), 0, qty)

    t = frame["timestamp"].to_numpy(np.int64)
    return Book(t, *side("bid"), *side("ask"), end=int(t[-1]) if len(t) else 0)


def load_samples(path: Path, symbol: str | None = None) -> tuple[str, Book]:
    """Reads one security. `symbol` may also be an instrument number."""
    wanted = re.compile(r"timestamp|instrument|symbol|(bid|ask)_(price|quantity)_\d+")
    frame = pd.read_csv(path, usecols=lambda c: bool(wanted.fullmatch(c)),
                        dtype={"symbol": "str"}, keep_default_na=False,
                        na_values={c: [""] for c in _price_columns(path)})
    name = frame["symbol"].str.strip()
    name = name.where(name != "", frame["instrument"].astype(str))
    if symbol is None:
        found = sorted(name.unique())
        if len(found) != 1:
            raise ValueError(f"choose one security with --symbol; found {found[:20]}")
        symbol = found[0]
    chosen = (name == symbol) | (frame["instrument"].astype(str) == symbol)
    if not chosen.any():
        raise ValueError(f"no samples for {symbol!r}")
    if frame.loc[chosen, "instrument"].nunique() != 1:
        raise ValueError(f"{symbol!r} matches more than one instrument")
    return name[chosen].iloc[0], from_frame(frame[chosen])


def _price_columns(path: Path) -> list[str]:
    return [c for c in pd.read_csv(path, nrows=0).columns if "_price_" in c]


def restrict(book: Book, start: int | None, end: int | None) -> Book:
    """Limits the session, carrying the state in force at `start` into it."""
    start = max(book.t[0], start) if start is not None else book.t[0]
    end = min(book.end, end) if end is not None else book.end
    if end <= start:
        raise ValueError("the requested session contains no data")
    first = int(book.as_of(np.array([start]))[0])
    rows = slice(first, int(np.searchsorted(book.t, end, side="right")))
    t = np.maximum(book.t[rows], start)
    return Book(t, book.bid_price[rows], book.bid_qty[rows],
                book.ask_price[rows], book.ask_qty[rows], int(end))


@dataclass(frozen=True)
class Holding:
    """Intervals of constant state: row index, bucket start and duration in ns."""

    row: np.ndarray
    bucket: np.ndarray
    duration: np.ndarray


def holding_times(book: Book, bucket_ns: int) -> Holding:
    """Splits each state's lifetime at bucket edges.

    Rows sharing a timestamp have zero lifetime except the last of them, so
    intermediate states of a burst carry no time weight.
    """
    edges = np.arange(book.t[0] // bucket_ns + 1, book.end // bucket_ns + 1) * bucket_ns
    points = np.unique(np.concatenate([book.t, edges, [book.end]]))
    start, duration = points[:-1], np.diff(points)
    return Holding(book.as_of(start), start // bucket_ns * bucket_ns, duration)


def weighted_mean(values: np.ndarray, weights: np.ndarray) -> float:
    """Mean over finite values; NaN when they carry no weight."""
    ok = np.isfinite(values) & (weights > 0)
    return float(np.average(values[ok], weights=weights[ok])) if ok.any() else float("nan")


def state_summary(book: Book) -> dict[str, dict[str, float]]:
    """Rows and share of session time in each state, including the excluded ones."""
    hold = holding_times(book, NS_PER_SECOND * 3600)
    state = book.state
    total = hold.duration.sum()
    return {
        label: {
            "rows": int((state == code).sum()),
            "time_share": float(hold.duration[state[hold.row] == code].sum() / total) if total else 0.0,
        }
        for code, label in enumerate(STATES)
    }
