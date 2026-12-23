"""Regression with Newey-West standard errors, and the Holm correction."""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np
from scipy import stats

CONFIDENCE = 0.95


@dataclass(frozen=True)
class Estimate:
    value: float
    se: float
    low: float
    high: float
    p: float
    n: int
    lag: int


def default_lag(n: int) -> int:
    """The common rule of thumb floor(4 (n / 100)^(2/9))."""
    return min(int(4 * (n / 100) ** (2 / 9)), n - 1)


def ols_hac(y: np.ndarray, x: np.ndarray, lag: int) -> tuple[np.ndarray, np.ndarray]:
    """OLS coefficients and Newey-West covariance with an n / (n - k) correction.

    S = G0 + sum_l (1 - l / (lag + 1)) (Gl + Gl'), Gl = sum_t s_t s_{t-l}', s_t = x_t u_t.
    """
    n, k = x.shape
    bread = np.linalg.inv(x.T @ x)
    beta = bread @ (x.T @ y)
    score = x * (y - x @ beta)[:, None]
    meat = score.T @ score
    for i in range(1, lag + 1):
        gamma = score[i:].T @ score[:-i]
        meat += (1 - i / (lag + 1)) * (gamma + gamma.T)
    return beta, bread @ meat @ bread * n / (n - k)


def _estimate(y: np.ndarray, x: np.ndarray, column: int, lag: int | None) -> Estimate | None:
    n, k = x.shape
    if n <= k + 1:
        return None
    lag = default_lag(n) if lag is None else lag
    beta, cov = ols_hac(y, x, lag)
    value, se = float(beta[column]), float(np.sqrt(max(cov[column, column], 0.0)))
    # Identical observations or an exact fit leave no residual to estimate from.
    if se <= 1e-12 * max(1.0, abs(value)):
        return None
    half = float(stats.t.ppf((1 + CONFIDENCE) / 2, n - k)) * se
    p = float(2 * stats.t.sf(abs(value) / se, n - k))
    return Estimate(value, se, value - half, value + half, p, n, lag)


def slope(y: np.ndarray, x: np.ndarray, lag: int | None = None) -> Estimate | None:
    """Slope of y on x with an intercept; None if either has no variation."""
    if len(y) == 0 or np.ptp(x) == 0 or np.ptp(y) == 0:
        return None
    return _estimate(y, np.column_stack([np.ones(len(x)), x]), 1, lag)


def mean(y: np.ndarray, lag: int | None = None) -> Estimate | None:
    """Mean with a Newey-West interval; None without variation."""
    if len(y) == 0 or np.ptp(y) == 0:
        return None
    return _estimate(y, np.ones((len(y), 1)), 0, lag)


def holm(p_values: list[float]) -> list[float]:
    """Holm step-down adjusted p-values (family-wise error control)."""
    m = len(p_values)
    adjusted = [0.0] * m
    running = 0.0
    for rank, i in enumerate(np.argsort(p_values, kind="stable")):
        running = max(running, min(1.0, (m - rank) * p_values[i]))
        adjusted[i] = running
    return adjusted
