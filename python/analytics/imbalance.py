"""Order book imbalance and the mid-price move that follows it."""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np
from scipy import stats as sps

from . import stats
from .book import Book

MIN_SAMPLES = 30
ALPHA = 0.05
TRAIN_FRACTION = 0.7


@dataclass(frozen=True)
class Horizon:
    kind: str  # "rows" (sampled book updates) or "clock" (nanoseconds)
    length: int

    @property
    def label(self) -> str:
        if self.kind == "rows":
            return f"{self.length:,} updates"
        if self.length % 1_000_000_000 == 0:
            return f"{self.length // 1_000_000_000:,} s"
        return f"{self.length / 1e6:g} ms"


@dataclass(frozen=True)
class Pairs:
    """Imbalance at the start of each interval and the mid move across it."""

    signal: np.ndarray
    move: np.ndarray
    candidates: int
    past_session_end: int
    unusable_at_start: int
    unusable_at_end: int


def imbalance(book: Book, k: int) -> np.ndarray:
    """(Qbid - Qask) / (Qbid + Qask) over the top k levels; NaN where not usable."""
    bid = book.bid_qty[:, :k].sum(axis=1).astype(float)
    ask = book.ask_qty[:, :k].sum(axis=1).astype(float)
    out = np.full(len(bid), np.nan)
    return np.divide(bid - ask, bid + ask, out=out, where=book.usable)


def sample_pairs(book: Book, signal: np.ndarray, horizon: Horizon) -> Pairs:
    """Back-to-back intervals, so no two outcomes share any time.

    An interval that would run past the session end is dropped, not truncated.
    """
    if horizon.length <= 0:
        raise ValueError("horizon must be positive")
    if horizon.kind == "rows":
        start = np.arange(0, len(book.t), horizon.length)
        inside = start + horizon.length < len(book.t)
        first, last = start[inside], start[inside] + horizon.length
    else:
        start = np.arange(book.t[0], book.end + 1, horizon.length)
        inside = start + horizon.length <= book.end
        first = book.as_of(start[inside])
        last = book.as_of(start[inside] + horizon.length)
    mid = book.mid
    x, before, after = signal[first], mid[first], mid[last]
    start_ok, end_ok = np.isfinite(x), np.isfinite(after)
    ok = start_ok & end_ok
    return Pairs(x[ok], after[ok] - before[ok], len(start), int((~inside).sum()),
                 int((~start_ok).sum()), int((start_ok & ~end_ok).sum()))


def direction_test(x: np.ndarray, move: np.ndarray) -> dict[str, object] | None:
    """Out-of-sample direction calls on the last 30% of the session.

    Rule: sign(imbalance), flipped if the training slope is negative. Baseline:
    always the more common direction of the training moves. Both are scored on
    the same test samples, those with a non-zero move and non-zero imbalance.
    """
    split = int(len(x) * TRAIN_FRACTION)
    fit = stats.slope(move[:split], x[:split])
    if fit is None or split == len(x):
        return None
    train_moves, test_x, test_move = move[:split], x[split:], move[split:]
    baseline = 1.0 if (train_moves > 0).sum() >= (train_moves < 0).sum() else -1.0
    scored = (test_move != 0) & (test_x != 0)
    direction = np.sign(test_move[scored])
    hit = np.sign(fit.value) * np.sign(test_x[scored]) == direction
    base_hit = baseline == direction
    gain = stats.mean(hit.astype(float) - base_hit)
    n = int(scored.sum())
    if n < MIN_SAMPLES or gain is None:
        verdict = "insufficient data"
    elif gain.low > 0:
        verdict = "better than baseline"
    elif gain.high < 0:
        verdict = "worse than baseline"
    else:
        verdict = "not distinguishable from baseline"
    return {
        "train_samples": split,
        "test_samples": len(test_x),
        "test_up": int((test_move > 0).sum()),
        "test_down": int((test_move < 0).sum()),
        "test_zero_move": int((test_move == 0).sum()),
        "test_zero_imbalance": int(((test_x == 0) & (test_move != 0)).sum()),
        "scored": n,
        "hit_rate": float(hit.mean()) if n else None,
        "baseline_direction": "up" if baseline > 0 else "down",
        "baseline_hit_rate": float(base_hit.mean()) if n else None,
        "hit_rate_zero_moves_as_misses": float(hit.sum() / len(test_x)),
        "gain_ci": [gain.low, gain.high] if gain else None,
        "verdict": verdict,
    }


def analyse(book: Book, depths: list[int], horizons: list[Horizon], tick: float) -> list[dict[str, object]]:
    """One result per depth and horizon. Holm's correction covers all of them."""
    results: list[dict[str, object]] = []
    for k in depths:
        signal = imbalance(book, k)
        for horizon in horizons:
            pairs = sample_pairs(book, signal, horizon)
            x, y = pairs.signal, pairs.move / tick
            n = len(x)
            fit = stats.slope(y, x) if n >= MIN_SAMPLES else None
            varies = n > 0 and np.ptp(x) > 0 and np.ptp(y) > 0
            results.append({
                "levels": k,
                "horizon": horizon.label,
                "horizon_kind": horizon.kind,
                "horizon_length": horizon.length,
                "candidates": pairs.candidates,
                "past_session_end": pairs.past_session_end,
                "unusable_at_start": pairs.unusable_at_start,
                "unusable_at_end": pairs.unusable_at_end,
                "samples": n,
                "zero_moves": int((y == 0).sum()),
                "slope_ticks": fit.value if fit else None,
                "slope_ci": [fit.low, fit.high] if fit else None,
                "p": fit.p if fit else None,
                "p_holm": None,
                "hac_lag": fit.lag if fit else None,
                "spearman": float(sps.spearmanr(x, y).statistic) if varies else None,
                "verdict": "insufficient data" if n < MIN_SAMPLES else "undefined: no variation",
                "direction": direction_test(x, y) if n >= MIN_SAMPLES else None,
            })
    tested = [r for r in results if r["p"] is not None]
    for r, p in zip(tested, stats.holm([r["p"] for r in tested])):
        r["p_holm"] = p
        sign = "positive" if r["slope_ticks"] > 0 else "negative"
        r["verdict"] = f"{sign} association" if p < ALPHA else "no association detected"
    return results
