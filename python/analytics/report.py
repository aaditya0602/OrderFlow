"""Writes an offline HTML report and a JSON summary from sampled book states.

    python -m analytics.report SAMPLES.csv --out DIR [--symbol SYM] [--source TEXT]
"""

from __future__ import annotations

import argparse
import json
import math
from dataclasses import asdict, dataclass
from html import escape
from pathlib import Path

import numpy as np
import pandas as pd
import plotly.graph_objects as go
from plotly.offline import get_plotlyjs

from . import charts, execution, imbalance, liquidity
from .book import (NS_PER_SECOND, PRICE_UNITS_PER_DOLLAR, Book, holding_times, load_samples, restrict,
                   state_summary)

BUCKET_SECONDS = (1, 2, 5, 10, 30, 60, 120, 300, 600, 900, 1800, 3600)
MAX_BUCKETS = 26  # 15-minute buckets over a 6.5 hour session


@dataclass(frozen=True)
class Settings:
    source: str
    synthetic: bool
    tick_dollars: float
    bucket_seconds: int
    imbalance_levels: list[int]
    row_horizons: list[int]
    clock_horizons_ms: list[float]
    sizes: list[int]
    latencies_ms: list[float]
    fees_per_share: list[float]
    execution_samples: int


def default_bucket_seconds(book: Book) -> int:
    seconds = (book.end - int(book.t[0])) / NS_PER_SECOND
    return next((b for b in BUCKET_SECONDS if seconds / b <= MAX_BUCKETS), BUCKET_SECONDS[-1])


def analyse(symbol: str, book: Book, settings: Settings) -> dict[str, object]:
    """Every number in the report, as JSON-ready values except the DataFrames."""
    if book.end <= book.t[0]:
        raise ValueError("the samples span no time")
    tick = settings.tick_dollars * PRICE_UNITS_PER_DOLLAR
    bucket_ns = settings.bucket_seconds * NS_PER_SECOND
    hold = holding_times(book, bucket_ns)
    ticks, bps = liquidity.quoted_spread(book, tick)
    prices = np.concatenate([book.bid_price[:, 0], book.ask_price[:, 0]])
    horizons = [imbalance.Horizon("rows", n) for n in settings.row_horizons]
    horizons += [imbalance.Horizon("clock", round(ms * 1e6)) for ms in settings.clock_horizons_ms]
    depths = sorted({min(k, book.levels) for k in settings.imbalance_levels})
    buckets = liquidity.by_bucket({
        "spread_ticks": ticks, "spread_bps": bps,
        "bid_depth": book.bid_qty.sum(axis=1), "ask_depth": book.ask_qty.sum(axis=1),
    }, book.usable, hold)
    return {
        "symbol": symbol,
        "settings": asdict(settings),
        "session": {"start_ns": int(book.t[0]), "end_ns": book.end, "rows": len(book.t),
                    "levels": book.levels,
                    "best_prices_off_tick": int((np.nan_to_num(prices) % tick != 0).sum())},
        "states": state_summary(book),
        "spread": liquidity.spread_summary(book, hold, tick),
        "spread_distribution": liquidity.spread_distribution(book, hold, tick),
        "depth": liquidity.depth_by_level(book, hold, tick),
        "by_time": buckets,
        "imbalance": imbalance.analyse(book, depths, horizons, tick),
        "execution": execution.study(book, settings.sizes, [round(ms * 1e6) for ms in settings.latencies_ms],
                                     settings.fees_per_share, settings.execution_samples),
    }


def to_json(value: object) -> object:
    """Plain JSON types; undefined numbers become null."""
    if isinstance(value, pd.DataFrame):
        return to_json((value if value.index.name is None else value.reset_index()).to_dict("records"))
    if isinstance(value, dict):
        return {k: to_json(v) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [to_json(v) for v in value]
    if isinstance(value, np.generic):
        value = value.item()
    return None if isinstance(value, float) and not math.isfinite(value) else value


def number(value: object, digits: int = 2) -> str:
    if value is None or (isinstance(value, float) and not math.isfinite(value)):
        return "–"
    if isinstance(value, (int, np.integer)):
        return f"{value:,}"
    if isinstance(value, str):
        return value
    return "0" if value == 0 else f"{value:,.{digits}f}" if abs(value) >= 10**-digits else f"{value:.1e}"


def percent(value: float | None) -> str:
    if value is None or not math.isfinite(value):
        return "–"
    return "< 0.1%" if 0 < value < 0.0005 else f"{value:.1%}"


def interval(ci: list[float] | None) -> str:
    return "–" if ci is None else f"{number(ci[0], 3)} to {number(ci[1], 3)}"


def p_value(p: float | None) -> str:
    return "–" if p is None else "< 0.001" if p < 0.001 else f"{p:.3f}"


def clock_text(ns: int) -> str:
    return charts.clock(np.array([ns]))[0].strftime("%H:%M:%S")


def html_table(headers: list[str], rows: list[list[str]]) -> str:
    head = "".join(f"<th>{escape(h)}</th>" for h in headers)
    body = "".join("<tr>" + "".join(f"<td>{escape(c)}</td>" for c in row) + "</tr>" for row in rows)
    return f"<div class='scroll'><table><thead><tr>{head}</tr></thead><tbody>{body}</tbody></table></div>"


def details(summary: str, content: str) -> str:
    return f"<details><summary>{escape(summary)}</summary>{content}</details>"


def figure(fig: go.Figure | None) -> str:
    if fig is None:
        return "<p>No chart: no result was defined.</p>"
    return fig.to_html(full_html=False, include_plotlyjs=False,
                       config={"displaylogo": False, "responsive": True})


def imbalance_text(r: dict) -> str:
    results = r["imbalance"]
    tested = [x for x in results if x["p_holm"] is not None]
    if not tested:
        return "No depth and horizon combination had enough varying data to test."
    found = [x for x in tested if x["p_holm"] < imbalance.ALPHA]
    lead = (f"{len(tested)} of {len(results)} combinations could be tested. After Holm's correction "
            f"for {len(tested)} tests, ")
    if not found:
        return lead + "none shows an association between imbalance and the later mid move. This is a null result."
    largest = max(found, key=lambda x: abs(x["slope_ticks"]))
    better = sum(1 for x in results if x["direction"] and x["direction"]["verdict"] == "better than baseline")
    return (lead + f"{len(found)} show an association. The largest slope is {number(largest['slope_ticks'], 3)} "
            f"ticks per unit of imbalance ({largest['horizon']}, top {largest['levels']}), against an average "
            f"half-spread of {number(r['spread']['mean_ticks'] / 2, 3)} ticks. A predicted move smaller than the "
            "half-spread does not cover the cost of crossing it. Out of sample, the direction rule beat its "
            f"baseline in {better} of {len(results)} combinations (95% intervals, not corrected for the number tested).")


def data_note(settings: Settings) -> tuple[str, str]:
    """Banner for the page and a short tag repeated on every chart."""
    if settings.synthetic:
        return ("Synthetic data. These numbers describe the event generator, not any market. "
                "They are not market evidence.", "SYNTHETIC DATA, not market evidence")
    if settings.source == "unspecified":
        return ("The data source was not stated. Do not read these numbers as market evidence.",
                "Data source unspecified")
    return "", f"Source: {settings.source}"


STYLE = """
:root { color-scheme: light; }
body { font: 15px/1.5 system-ui, -apple-system, "Segoe UI", sans-serif; color: #191919;
       background: #f9f9f9; margin: 0 auto; max-width: 1160px; padding: 24px; }
h1 { font-size: 24px; margin-bottom: 4px; } h2 { font-size: 19px; margin-top: 40px; }
.meta, .label { color: #666; } .label { font-size: 13px; }
.banner { background: #fff4d6; border: 1px solid #c2c2c2; padding: 12px 16px; border-radius: 6px;
          font-weight: 600; }
.tiles { display: grid; grid-template-columns: repeat(auto-fit, minmax(190px, 1fr)); gap: 12px;
         margin: 20px 0; }
.tile, .chart { background: #fff; border: 1px solid #e7e7e7; border-radius: 6px; padding: 14px; }
.chart { margin: 14px 0; } .value { font-size: 24px; font-weight: 600; }
.scroll { overflow-x: auto; } table { border-collapse: collapse; font-size: 13px; margin: 10px 0;
         font-variant-numeric: tabular-nums; background: #fff; }
th, td { padding: 5px 10px; border-bottom: 1px solid #e7e7e7; text-align: right; }
td { white-space: nowrap; }
th { color: #666; font-weight: 500; vertical-align: bottom; }
th:first-child, td:first-child { text-align: left; }
summary { cursor: pointer; color: #666; margin: 8px 0; }
"""


def render(r: dict, settings: Settings) -> str:
    banner, tag = data_note(settings)
    note = escape(tag)
    bucket_ns = settings.bucket_seconds * NS_PER_SECOND
    session, spread, depth, trades = r["session"], r["spread"], r["depth"], r["execution"]
    reference = min(settings.sizes)
    base = [c for c in trades["costs"] if c["latency_ns"] == 0]
    at_reference = {c["side"]: c["slippage_mid_bps"] for c in base if c["size"] == reference}
    excluded = 1 - r["states"]["usable"]["time_share"]
    tiles = [
        ("Average quoted spread", f"{number(spread['mean_ticks'])} ticks"),
        ("Average quoted spread", f"{number(spread['mean_bps'])} bps"),
        ("Average best bid / ask (shares)", f"{number(depth['bid_shares'][0], 0)} / {number(depth['ask_shares'][0], 0)}"),
        (f"Slippage, {reference:,} shares, buy / sell",
         f"{number(at_reference['buy'])} / {number(at_reference['sell'])} bps"),
        ("Session time excluded", percent(excluded)),
    ]
    tile_html = "".join(f"<div class='tile'><div class='label'>{escape(k)}</div>"
                        f"<div class='value'>{escape(v)}</div></div>" for k, v in tiles)
    state_table = html_table(["Book state", "Rows", "Share of time", "Treatment"], [
        [name.replace("_", "-"), number(s["rows"]), percent(s["time_share"]),
         "used" if name == "usable" else "excluded"] for name, s in r["states"].items()])
    time_table = html_table(
        ["From", "Usable seconds", "Spread (ticks)", "Spread (bps)", "Bid depth (shares)", "Ask depth (shares)"],
        [[clock_text(i), number(b.usable_seconds, 1), number(b.spread_ticks), number(b.spread_bps),
          number(b.bid_depth, 0), number(b.ask_depth, 0)] for i, b in r["by_time"].iterrows()])
    depth_table = html_table(
        ["Level", "Bid shares", "Ask shares", "Bid cumulative", "Ask cumulative",
         "Bid distance from mid (ticks)", "Ask distance from mid (ticks)"],
        [[str(int(d.level))] + [number(v, 1) for v in (d.bid_shares, d.ask_shares, d.bid_cumulative,
          d.ask_cumulative, d.bid_distance_ticks, d.ask_distance_ticks)] for d in depth.itertuples()])
    slope_table = html_table(
        ["Levels", "Horizon", "Samples", "Zero moves", "Dropped: session end", "Dropped: unusable start",
         "Dropped: unusable end", "Slope (ticks)", "95% interval", "p", "p (Holm)", "Spearman", "Result"],
        [[str(x["levels"]), x["horizon"], number(x["samples"]), number(x["zero_moves"]),
          number(x["past_session_end"]), number(x["unusable_at_start"]), number(x["unusable_at_end"]),
          number(x["slope_ticks"], 3), interval(x["slope_ci"]), p_value(x["p"]), p_value(x["p_holm"]),
          number(x["spearman"], 3), x["verdict"]] for x in r["imbalance"]])
    direction_table = html_table(
        ["Levels", "Horizon", "Test samples", "Up", "Down", "No move", "Zero imbalance", "Scored", "Hit rate",
         "Baseline", "Difference, 95% interval", "Hit rate, no move = miss", "Result"],
        [[str(x["levels"]), x["horizon"], number(d["test_samples"]), number(d["test_up"]),
          number(d["test_down"]), number(d["test_zero_move"]), number(d["test_zero_imbalance"]),
          number(d["scored"]), percent(d["hit_rate"]),
          f"{percent(d['baseline_hit_rate'])} (always {d['baseline_direction']})", interval(d["gain_ci"]),
          percent(d["hit_rate_zero_moves_as_misses"]), d["verdict"]]
         for x in r["imbalance"] if (d := x["direction"])])
    spread_table = html_table(["Spread (ticks)", "Share of usable time"], [
        [f"{d.ticks:g}", percent(d.time_share)] for d in r["spread_distribution"].itertuples()])
    fees = [f"{f:g}" for f in settings.fees_per_share]
    cost_table = html_table(
        ["Order", "Size", "Shares filled", "Orders fully filled", "Orders with no fill", "Against mid (bps)",
         "Against touch (bps)", "Against mid, full fills only (bps)"]
        + [f"Against mid + ${f}/share (bps)" for f in fees],
        [[c["side"], number(c["size"]), percent(c["fill_rate"]), percent(c["fully_filled_share"]),
          number(c["orders_with_no_fill"]), number(c["slippage_mid_bps"]), number(c["slippage_touch_bps"], 3),
          number(c["slippage_mid_bps_fully_filled"])]
         + [number(c["total_cost_bps_by_fee"][f]) for f in fees] for c in base])
    latency_table = html_table(
        ["Order", "Size", "Latency", "Paired orders", "Change (bps)", "95% interval"],
        [[e["side"], number(e["size"]), f"{e['latency_ns'] / 1e6:g} ms", number(e["orders"]),
          number(e["change_bps"], 3), interval(e["ci"])] for e in trades["latency_effects"]])

    def chart(fig: go.Figure | None) -> str:
        return f"<div class='chart'>{figure(fig)}</div>"

    off_tick = session["best_prices_off_tick"]
    parts = [
        f"<h1>Market quality report: {escape(r['symbol'])}</h1>",
        f"<p class='meta'>Data source: {escape(settings.source)}. {clock_text(session['start_ns'])} to "
        f"{clock_text(session['end_ns'])}, {session['rows']:,} sampled book states, top {session['levels']} "
        f"levels, tick ${settings.tick_dollars:g}.</p>",
        f"<p class='banner'>{escape(banner)}</p>" if banner else "",
        f"<div class='tiles'>{tile_html}</div>",
        "<p>Averages are weighted by time in force. Only two-sided books with bid below ask are used. "
        "If the replay sampled every K-th event with K above 1, changes between samples are not seen.</p>",
        f"<p><strong>{off_tick:,} best prices are not multiples of the tick size; check --tick.</strong></p>"
        if off_tick else "",
        state_table,
        "<h2>Spread</h2>",
        f"<p>Median {number(spread['median_ticks'])} ticks, 95th percentile {number(spread['p95_ticks'])} ticks, "
        f"by time. The unweighted average over updates would be "
        f"{number(spread['event_weighted_mean_ticks'])} ticks.</p>",
        chart(charts.spread_over_time(r["by_time"], bucket_ns, session["end_ns"], note)),
        chart(charts.spread_distribution(r["spread_distribution"], note)),
        details("Table: share of time at each spread", spread_table),
        "<h2>Depth</h2>",
        "<p>Levels are populated prices, not ticks from the best price. A missing level counts as zero shares.</p>",
        chart(charts.depth_profile(depth, note)),
        chart(charts.depth_over_time(r["by_time"], bucket_ns, session["end_ns"], session["levels"], note)),
        details("Table: depth by level", depth_table), details("Table: spread and depth by time", time_table),
        "<h2>Order book imbalance</h2>",
        f"<p>{escape(imbalance_text(r))}</p>",
        "<p>Imbalance is measured at the start of back-to-back intervals and compared with the mid move across "
        "each interval. Intervals use Newey-West standard errors. Spearman's rank correlation is descriptive "
        "and has no interval here.</p>",
        chart(charts.imbalance_slopes(r["imbalance"], note)),
        slope_table,
        "<p>Direction out of sample: the sign of the slope is fitted on the first 70% of samples and scored on "
        "the last 30%. The baseline always calls the direction that was more common in training. Samples with "
        "no move cannot be scored for direction; they are counted here, and the last rate treats them as misses.</p>",
        direction_table,
        "<h2>Execution cost</h2>",
        f"<p>Hypothetical market orders at {trades['decision_times']:,} evenly spaced times. Excluded: "
        f"{trades['excluded_unusable_at_decision']:,} where the book was not usable at the decision, and "
        f"{trades['excluded_crossed_or_locked_on_arrival']:,} where it was crossed or locked on arrival at some "
        "latency.</p>",
        "<p>Limits: the orders have no market impact, so nobody reacts to them and the book is not depleted. Only "
        "displayed shares in the sampled levels can be filled. The rest is reported as unfilled and is not priced, "
        "so where the fill rate is below 100% the slippage understates the cost of the whole order.</p>",
        chart(charts.cost_by_size(trades["costs"], note)),
        cost_table,
        "<p>Latency: decided at t, filled against the book in force at t + latency, still measured against the mid "
        "at t. Decision times are unrelated to any signal, so this shows price drift and changing depth, not the "
        "loss on a fading signal. A trend moves buys and sells in opposite directions.</p>",
        chart(charts.latency_effect(trades["latency_effects"], reference, note)),
        details("Table: latency effect for every size", latency_table),
        "<p class='meta'>Formulas and limits: docs/market_microstructure.md.</p>",
    ]
    return ("<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
            "<meta name='viewport' content='width=device-width, initial-scale=1'>"
            f"<title>Market quality report: {escape(r['symbol'])}</title><style>{STYLE}</style>"
            f"<script>{get_plotlyjs()}</script></head><body>{''.join(parts)}</body></html>")


def clock_ns(text: str) -> int:
    return pd.Timedelta(text if text.count(":") == 2 else f"{text}:00").value


def parse_args(argv: list[str] | None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(prog="analytics.report", description=__doc__.splitlines()[0])
    parser.add_argument("samples", type=Path, help="CSV from `orderflow replay --samples`")
    parser.add_argument("--out", type=Path, required=True, help="output directory")
    parser.add_argument("--symbol", help="required if the file has several securities")
    parser.add_argument("--source", default="unspecified", help="where the data came from")
    parser.add_argument("--synthetic", action="store_true",
                        help="label as synthetic; implied if --source contains the word")
    parser.add_argument("--start", type=clock_ns, metavar="HH:MM[:SS]", help="ignore time before this")
    parser.add_argument("--end", type=clock_ns, metavar="HH:MM[:SS]", help="ignore time after this")
    parser.add_argument("--tick", type=float, default=0.01, help="tick size in dollars")
    parser.add_argument("--bucket-seconds", type=int, help="intraday bucket; default depends on the session")
    parser.add_argument("--imbalance-levels", type=int, nargs="+", default=[1, 5])
    parser.add_argument("--row-horizons", type=int, nargs="+", default=[10, 100, 1000],
                        help="in sampled book updates")
    parser.add_argument("--clock-horizons-ms", type=float, nargs="+", default=[100, 1000, 10000])
    parser.add_argument("--sizes", type=int, nargs="+", default=[100, 500, 1000, 5000], help="shares")
    parser.add_argument("--latencies-ms", type=float, nargs="+", default=[0, 0.1, 1, 10, 100])
    parser.add_argument("--fees", type=float, nargs="+", default=[0.001, 0.003], help="dollars per share")
    parser.add_argument("--execution-samples", type=int, default=2000)
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> None:
    args = parse_args(argv)
    symbol, book = load_samples(args.samples, args.symbol)
    book = restrict(book, args.start, args.end)
    settings = Settings(
        source=args.source, synthetic=args.synthetic or "synthetic" in args.source.lower(),
        tick_dollars=args.tick, bucket_seconds=args.bucket_seconds or default_bucket_seconds(book),
        imbalance_levels=args.imbalance_levels, row_horizons=args.row_horizons,
        clock_horizons_ms=args.clock_horizons_ms, sizes=sorted(set(args.sizes)),
        latencies_ms=args.latencies_ms, fees_per_share=args.fees, execution_samples=args.execution_samples)
    results = analyse(symbol, book, settings)
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / "report.html").write_text(render(results, settings), encoding="utf-8")
    (args.out / "summary.json").write_text(
        json.dumps(to_json(results), indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(f"wrote {args.out / 'report.html'} and {args.out / 'summary.json'}")


if __name__ == "__main__":
    main()
