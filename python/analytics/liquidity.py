"""Time-weighted spread and displayed depth."""

from __future__ import annotations

import numpy as np
import pandas as pd

from .book import Book, Holding, weighted_mean


def quoted_spread(book: Book, tick: float) -> tuple[np.ndarray, np.ndarray]:
    """Spread in ticks and in basis points of the mid; NaN where not usable."""
    spread = np.where(book.usable, book.ask_price[:, 0] - book.bid_price[:, 0], np.nan)
    return spread / tick, spread / book.mid * 1e4


def by_bucket(columns: dict[str, np.ndarray], usable: np.ndarray, hold: Holding) -> pd.DataFrame:
    """Time-weighted mean of each per-row column in each bucket, over usable time only.

    Buckets without usable time are present, with NaN.
    """
    weight = np.where(usable[hold.row], hold.duration, 0).astype(float)
    total = pd.Series(weight).groupby(hold.bucket).sum()
    out = pd.DataFrame({"usable_seconds": total / 1e9})
    for name, values in columns.items():
        weighted = np.where(weight > 0, values[hold.row], 0.0) * weight
        out[name] = pd.Series(weighted).groupby(hold.bucket).sum() / total.where(total > 0)
    out.index.name = "bucket_start_ns"
    return out


def spread_summary(book: Book, hold: Holding, tick: float) -> dict[str, float]:
    ticks, bps = quoted_spread(book, tick)
    dist = spread_distribution(book, hold, tick)
    cumulative = dist["time_share"].cumsum()

    def quantile(q: float) -> float:
        # Tolerance keeps rounding in the cumulative sum from skipping a value.
        reached = dist["ticks"][cumulative >= q - 1e-12]
        return float(reached.iloc[0]) if len(reached) else float("nan")

    return {
        "mean_ticks": weighted_mean(ticks[hold.row], hold.duration),
        "mean_bps": weighted_mean(bps[hold.row], hold.duration),
        "median_ticks": quantile(0.5),
        "p95_ticks": quantile(0.95),
        "event_weighted_mean_ticks": float(np.mean(ticks[book.usable])) if book.usable.any() else float("nan"),
    }


def spread_distribution(book: Book, hold: Holding, tick: float) -> pd.DataFrame:
    """Share of usable time at each spread."""
    ticks = quoted_spread(book, tick)[0][hold.row]
    ok = np.isfinite(ticks)
    time = pd.Series(hold.duration[ok].astype(float)).groupby(ticks[ok]).sum()
    return pd.DataFrame({"ticks": time.index.to_numpy(float), "time_share": (time / time.sum()).to_numpy()})


def depth_by_level(book: Book, hold: Holding, tick: float) -> pd.DataFrame:
    """Time-weighted displayed shares and distance from the mid, over usable time.

    A level that does not exist counts as zero shares. Its distance is undefined,
    so distances average only the time the level existed.
    """
    usable = book.usable[hold.row]
    row, weight = hold.row[usable], hold.duration[usable]
    mid = book.mid[row]
    rows = []
    for i in range(book.levels):
        rows.append({
            "level": i + 1,
            "bid_shares": weighted_mean(book.bid_qty[row, i].astype(float), weight),
            "ask_shares": weighted_mean(book.ask_qty[row, i].astype(float), weight),
            "bid_distance_ticks": weighted_mean((mid - book.bid_price[row, i]) / tick, weight),
            "ask_distance_ticks": weighted_mean((book.ask_price[row, i] - mid) / tick, weight),
        })
    out = pd.DataFrame(rows)
    out["bid_cumulative"] = out["bid_shares"].cumsum()
    out["ask_cumulative"] = out["ask_shares"].cumsum()
    return out
