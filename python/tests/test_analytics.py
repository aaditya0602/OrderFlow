import json
import math
import re

import numpy as np
import pandas as pd
import pytest

from analytics import execution, imbalance, liquidity, report, stats
from analytics.book import NS_PER_SECOND as S
from analytics.book import Book, holding_times, load_samples, restrict, state_summary

TICK = 100.0
NAN = float("nan")


def make_book(seconds, bids, asks, end=None):
    """bids and asks: per row, a list of (price, quantity), padded to equal length."""
    def side(rows):
        width = max(len(r) for r in bids + asks)
        padded = [list(r) + [(NAN, 0)] * (width - len(r)) for r in rows]
        array = np.array(padded, dtype=float)
        return array[:, :, 0], array[:, :, 1].astype(np.int64)

    t = np.array([round(s * S) for s in seconds], dtype=np.int64)
    return Book(t, *side(bids), *side(asks), end=int(t[-1] if end is None else end * S))


def touch_book(mid_ticks, bid_qty, ask_qty):
    """One level, one row per second, spread of 2 ticks."""
    mid = np.asarray(mid_ticks, dtype=float) * TICK
    t = np.arange(len(mid), dtype=np.int64) * S
    return Book(t, (mid - TICK)[:, None], np.asarray(bid_qty, dtype=np.int64)[:, None],
                (mid + TICK)[:, None], np.asarray(ask_qty, dtype=np.int64)[:, None], int(t[-1]))


# Spreads of 1, 3, 2 and 10 ticks, in force for 1, 3, 6 and 0 seconds.
UNEVEN = make_book([0, 1, 4, 10], [[(9900, 10)]] * 4,
                   [[(10000, 10)], [(10200, 20)], [(10100, 40)], [(10900, 80)]])


def test_spread_is_weighted_by_time_in_force():
    summary = liquidity.spread_summary(UNEVEN, holding_times(UNEVEN, 100 * S), TICK)
    assert summary["mean_ticks"] == pytest.approx((1 * 1 + 3 * 3 + 2 * 6) / 10)
    assert summary["event_weighted_mean_ticks"] == pytest.approx(4.0)
    bps = [100 / 9950, 300 / 10050, 200 / 10000]
    assert summary["mean_bps"] == pytest.approx((bps[0] + 3 * bps[1] + 6 * bps[2]) / 10 * 1e4)
    assert (summary["median_ticks"], summary["p95_ticks"]) == (2, 3)


def test_spread_distribution_shares():
    dist = liquidity.spread_distribution(UNEVEN, holding_times(UNEVEN, 100 * S), TICK)
    assert dist["ticks"].tolist() == [1, 2, 3]
    assert dist["time_share"].tolist() == pytest.approx([0.1, 0.6, 0.3])


def test_states_are_split_at_bucket_edges():
    hold = holding_times(UNEVEN, 5 * S)
    assert hold.duration.sum() == 10 * S
    ticks, _ = liquidity.quoted_spread(UNEVEN, TICK)
    table = liquidity.by_bucket({"spread": ticks}, UNEVEN.usable, hold)
    assert table.index.tolist() == [0, 5 * S]
    assert table["spread"].tolist() == pytest.approx([(1 + 9 + 2) / 5, 2])


def test_burst_at_one_timestamp_only_counts_its_last_state():
    book = make_book([0, 0, 2], [[(9900, 10)]] * 3, [[(10900, 1)], [(10000, 1)], [(10900, 1)]])
    assert liquidity.spread_summary(book, holding_times(book, S), TICK)["mean_ticks"] == pytest.approx(1)


def test_depth_counts_a_missing_level_as_zero_shares():
    book = make_book([0, 1, 4], [[(9900, 100), (9800, 40)], [(9900, 200)], [(9900, 1)]],
                     [[(10100, 10), (10200, 10)]] * 3)
    depth = liquidity.depth_by_level(book, holding_times(book, S), TICK)
    assert depth["bid_shares"].tolist() == pytest.approx([(100 + 3 * 200) / 4, 40 / 4])
    assert depth["bid_cumulative"].tolist() == pytest.approx([175, 185])
    assert depth["bid_distance_ticks"].tolist() == pytest.approx([1, 2])
    assert depth["ask_distance_ticks"].tolist() == pytest.approx([1, 2])


def test_unusable_books_are_excluded_and_counted():
    book = make_book([0, 1, 3, 6, 10, 15],
                     [[(9900, 1)], [(10000, 1)], [(10100, 1)], [], [], [(9900, 1)]],
                     [[(10000, 1)], [(10000, 1)], [(10000, 1)], [(10000, 1)], [], [(10000, 1)]])
    summary = state_summary(book)
    assert {k: v["rows"] for k, v in summary.items()} == {
        "usable": 2, "locked": 1, "crossed": 1, "one_sided": 1, "empty": 1}
    assert [v["time_share"] for v in summary.values()] == pytest.approx([1 / 15, 2 / 15, 3 / 15, 4 / 15, 5 / 15])
    assert liquidity.spread_summary(book, holding_times(book, S), TICK)["mean_ticks"] == 1
    assert np.isfinite(book.mid).tolist() == [True, False, False, False, False, True]


def test_restrict_carries_the_state_in_force_at_the_start():
    cut = restrict(UNEVEN, 2 * S, 8 * S)
    assert cut.t.tolist() == [2 * S, 4 * S] and cut.end == 8 * S
    assert liquidity.spread_summary(cut, holding_times(cut, S), TICK)["mean_ticks"] == pytest.approx(
        (3 * 2 + 2 * 4) / 6)


def test_imbalance_by_hand():
    book = make_book([0, 1], [[(9900, 300), (9800, 100)], [(9900, 5)]],
                     [[(10000, 100), (10100, 300)], []])
    assert imbalance.imbalance(book, 1)[0] == pytest.approx((300 - 100) / 400)
    assert imbalance.imbalance(book, 2)[0] == 0
    assert math.isnan(imbalance.imbalance(book, 1)[1])


def test_as_of_takes_the_last_state_at_or_before_the_time():
    book = make_book([1, 2, 2, 5], [[(9900, 1)]] * 4, [[(10000, 1)]] * 4)
    times = np.array([0.5, 1, 1.999, 2, 4, 5, 9]) * S
    assert book.as_of(times.astype(np.int64)).tolist() == [-1, 0, 0, 2, 2, 3, 3]


def test_pairs_do_not_overlap_and_stop_at_the_session_end():
    book = touch_book([10, 11, 13, 16, 20, 25], [3] * 6, [1] * 6)
    signal = imbalance.imbalance(book, 1)
    for horizon in (imbalance.Horizon("rows", 2), imbalance.Horizon("clock", 2 * S)):
        pairs = imbalance.sample_pairs(book, signal, horizon)
        assert (pairs.move / TICK).tolist() == [3, 7]
        assert (pairs.candidates, pairs.past_session_end) == (3, 1)


def test_no_look_ahead():
    rng = np.random.default_rng(1)
    n, cut = 400, 250
    mid, bid, ask = 1000 + rng.integers(-1, 2, n).cumsum(), rng.integers(1, 99, n), rng.integers(1, 99, n)
    future = np.arange(n) > cut
    before = touch_book(mid, bid, ask)
    after = touch_book(mid + 50 * future, np.where(future, 7, bid), np.where(future, 90, ask))
    signals = [imbalance.imbalance(b, 1) for b in (before, after)]
    assert np.array_equal(signals[0][:cut + 1], signals[1][:cut + 1])
    for horizon in (imbalance.Horizon("rows", 10), imbalance.Horizon("clock", 10 * S)):
        a, b = (imbalance.sample_pairs(x, s, horizon) for x, s in zip((before, after), signals))
        assert np.array_equal(a.signal[:cut // 10 + 1], b.signal[:cut // 10 + 1])
        assert np.array_equal(a.move[:cut // 10], b.move[:cut // 10])
        assert a.move[cut // 10] != b.move[cut // 10]


def test_newey_west_by_hand():
    # Residuals -1.5 -0.5 0.5 1.5: G0 = 5, G1 = 1.25, S = 5 + 2 * 0.5 * 1.25 = 6.25,
    # variance = 6.25 / 4^2 * 4 / 3.
    beta, cov = stats.ols_hac(np.array([1.0, 2, 3, 4]), np.ones((4, 1)), lag=1)
    assert beta[0] == pytest.approx(2.5)
    assert cov[0, 0] == pytest.approx(6.25 / 16 * 4 / 3)
    # Lag 0 is the White estimator: S = 5.
    assert stats.ols_hac(np.array([1.0, 2, 3, 4]), np.ones((4, 1)), lag=0)[1][0, 0] == pytest.approx(5 / 16 * 4 / 3)


def test_newey_west_slope_by_hand():
    # x = -1 0 1 0, y = 0 1 3 0: slope 1.5, mean 1, u = 0.5 0 0.5 -1. The scores of x are
    # -0.5 0 0.5 0, so lag 0 gives variance 0.5 / 2^2 * 4 / 2.
    x, y = np.array([-1.0, 0, 1, 0]), np.array([0.0, 1, 3, 0])
    fit = stats.slope(y, x, lag=0)
    assert fit.value == pytest.approx(1.5)
    assert fit.se**2 == pytest.approx(0.25)


def test_holm_by_hand():
    assert stats.holm([0.01, 0.04, 0.03]) == pytest.approx([0.03, 0.06, 0.06])


def test_no_variation_is_undefined_rather_than_significant():
    flat = touch_book([100] * 200, np.arange(200) % 7 + 1, [3] * 200)
    constant = touch_book(100 + np.arange(200) % 3, [5] * 200, [5] * 200)
    for book in (flat, constant):
        result, = imbalance.analyse(book, [1], [imbalance.Horizon("rows", 1)], TICK)
        assert result["verdict"] == "undefined: no variation"
        assert result["p"] is None and result["direction"] is None
    assert result["samples"] == 199


def ar1(rng, n, phi=0.8):
    out, noise = np.zeros(n), rng.normal(size=n)
    for i in range(1, n):
        out[i] = phi * out[i - 1] + noise[i]
    return out


def test_rejection_rate_without_signal_is_near_nominal():
    # Persistent imbalance, independent mid. 95% of runs of 500 fall within 0.031 to 0.069 at the
    # nominal rate; the upper limit leaves room for the known small-sample excess of Newey-West.
    rng = np.random.default_rng(7)
    runs, rejected = 500, 0
    for _ in range(runs):
        bid = np.exp(4 + ar1(rng, 1500)).astype(int) + 1
        book = touch_book(1000 + rng.integers(-1, 2, 1500).cumsum(), bid, rng.integers(20, 90, 1500))
        result, = imbalance.analyse(book, [1], [imbalance.Horizon("rows", 5)], TICK)
        rejected += result["p"] < 0.05
    assert 0.02 <= rejected / runs <= 0.085


def test_planted_signal_is_detected():
    rng = np.random.default_rng(3)
    bid, ask = rng.integers(1, 100, 3000), rng.integers(1, 100, 3000)
    signal = (bid - ask) / (bid + ask)
    step = np.sign(signal + rng.normal(0, 1, 3000)).astype(int)
    mid = 1000 + np.concatenate([[0], step[:-1].cumsum()])
    result, = imbalance.analyse(touch_book(mid, bid, ask), [1], [imbalance.Horizon("rows", 1)], TICK)
    assert result["verdict"] == "positive association"
    assert result["direction"]["verdict"] == "better than baseline"
    reverse, = imbalance.analyse(touch_book(mid, ask, bid), [1], [imbalance.Horizon("rows", 1)], TICK)
    assert reverse["verdict"] == "negative association"
    assert reverse["direction"]["hit_rate"] == pytest.approx(result["direction"]["hit_rate"])


def test_direction_test_accounts_for_every_test_sample():
    rng = np.random.default_rng(5)
    x, move = rng.integers(-2, 3, 1000) / 2, rng.integers(-1, 2, 1000).astype(float)
    d = imbalance.direction_test(x, move)
    assert d["test_up"] + d["test_down"] + d["test_zero_move"] == d["test_samples"] == 300
    assert d["scored"] + d["test_zero_move"] + d["test_zero_imbalance"] == 300
    assert d["verdict"] == "not distinguishable from baseline"


def test_walk_leaves_undisplayed_shares_unfilled():
    price, qty = np.array([[10000.0, 10100, NAN]] * 2), np.array([[100, 200, 0]] * 2)
    filled, notional = execution.walk(price, qty, 250)
    assert filled.tolist() == [250, 250]
    assert notional[0] == 100 * 10000 + 150 * 10100
    filled, notional = execution.walk(price, qty, 1000)
    assert filled[0] == 300
    assert notional[0] == 100 * 10000 + 200 * 10100


LADDER = make_book([0, 10], [[(9900, 100), (9800, 100)]] * 2, [[(10100, 100), (10300, 100)]] * 2)


def test_slippage_fill_rate_and_fee_by_hand():
    result = execution.study(LADDER, [200, 400], [0], [0.01], samples=5)
    buy, buy_large, sell, _ = result["costs"]
    # Mid 10000, average buy 10200, average sell 9850.
    assert buy["slippage_mid_bps"] == pytest.approx(200)
    assert buy["slippage_touch_bps"] == pytest.approx(100)
    assert sell["slippage_mid_bps"] == pytest.approx(150)
    assert sell["slippage_touch_bps"] == pytest.approx(50)
    # One cent on a one dollar mid is 100 bps.
    assert buy["total_cost_bps_by_fee"]["0.01"] == pytest.approx(300)
    assert (buy_large["fill_rate"], buy_large["fully_filled_share"]) == (0.5, 0)
    assert buy_large["slippage_mid_bps"] == pytest.approx(200)
    assert buy_large["slippage_mid_bps_fully_filled"] is None


def test_latency_fills_against_the_book_in_force_on_arrival():
    # The ask rises one tick at 5 s, in the second of two updates at that time.
    book = make_book([0, 5, 5, 10], [[(9900, 100)]] * 4,
                     [[(10100, 100)], [(10900, 100)], [(10200, 100)], [(10200, 100)]])
    d = execution.decide(book, [0, 2 * S], samples=5)  # decisions at 0, 2, 4, 6, 8 s
    assert d.decision.tolist() == [0, 0, 0, 2, 2]
    assert d.arrival[2 * S].tolist() == [0, 0, 2, 2, 3]
    result = execution.study(book, [100], [0, 2 * S], [], samples=5)
    buy, sell = result["latency_effects"]
    # Only the 4 s decision sees a worse price: 100 / 10000 on one order in five.
    assert buy["change_bps"] == pytest.approx(100 / 5)
    assert sell["change_bps"] == 0 and sell["ci"] is None


def test_execution_exclusions():
    book = make_book([0, 2, 4, 6, 8], [[(9900, 5)], [], [(9900, 5)], [(10100, 5)], [(9900, 5)]],
                     [[(10100, 5)], [(10100, 5)], [], [(10100, 5)], [(10100, 5)]])
    result = execution.study(book, [5], [2 * S], [], samples=4)  # decisions at 0, 2, 4, 6 s
    assert result["decision_times"] == 4
    assert result["excluded_unusable_at_decision"] == 3
    # The order from 0 s arrives when there are no bids: the sell fills nothing.
    late = {c["side"]: c for c in result["costs"] if c["latency_ns"] == 2 * S}
    assert (late["buy"]["fill_rate"], late["sell"]["fill_rate"]) == (1, 0)
    assert late["sell"]["slippage_mid_bps"] is None


def samples_csv(path, symbols=("AAA",), n=3000):
    rng = np.random.default_rng(11)
    frames = []
    for i, symbol in enumerate(symbols, start=1):
        mid = 1_000_000 + 100 * rng.integers(-1, 2, n).cumsum()
        frame = pd.DataFrame({
            "timestamp": 34_200 * S + np.sort(rng.integers(0, 600 * S, n)), "instrument": i, "symbol": symbol,
            "type": "add", "side": "buy", "price": mid, "quantity": 100})
        for side, sign in (("bid", -1), ("ask", 1)):
            for level in (1, 2):
                frame[f"{side}_price_{level}"] = pd.Series(mid + sign * 100 * level, dtype="Int64")
                frame[f"{side}_quantity_{level}"] = rng.integers(1, 500, n)
        frame.loc[5, ["ask_price_1", "ask_price_2"]] = pd.NA
        frame.loc[5, ["ask_quantity_1", "ask_quantity_2"]] = 0
        frames.append(frame)
    pd.concat(frames).sort_values("timestamp", kind="stable").to_csv(path, index=False)
    return path


def test_load_selects_one_security(tmp_path):
    path = samples_csv(tmp_path / "s.csv", ("NA", "BBB"))  # "NA" must not be read as missing
    with pytest.raises(ValueError, match="--symbol"):
        load_samples(path)
    with pytest.raises(ValueError, match="no samples"):
        load_samples(path, "ZZZ")
    symbol, book = load_samples(path, "NA")
    assert symbol == "NA" and len(book.t) == 3000 and book.levels == 2
    assert state_summary(book)["one_sided"]["rows"] == 1
    assert load_samples(path, "2")[0] == "BBB"


def test_report_is_self_contained_and_labelled(tmp_path):
    path = samples_csv(tmp_path / "s.csv")
    report.main([str(path), "--out", str(tmp_path / "out"), "--source", "synthetic <test>"])
    html = (tmp_path / "out" / "report.html").read_text(encoding="utf-8")
    assert not re.search(r"<(script|link|img)[^>]*\b(src|href)=", html)
    assert html.count("plotly.js v") == 1
    assert "They are not market evidence" in html and "synthetic &lt;test&gt;" in html
    summary = json.loads((tmp_path / "out" / "summary.json").read_text(encoding="utf-8"))
    assert summary["settings"]["synthetic"] is True
    assert summary["spread"]["mean_ticks"] == pytest.approx(2)
    assert len(summary["imbalance"]) == 12
    report.main([str(path), "--out", str(tmp_path / "plain")])
    assert "source was not stated" in (tmp_path / "plain" / "report.html").read_text(encoding="utf-8")
