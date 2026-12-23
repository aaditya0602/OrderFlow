"""Plotly figures. Bid is blue and ask is orange throughout; aqua is neither side."""

from __future__ import annotations

import numpy as np
import pandas as pd
import plotly.graph_objects as go
from plotly.subplots import make_subplots

BID, ASK, NEUTRAL = "#257de0", "#f47230", "#00b894"
INK, MUTED, GRID, AXIS, SURFACE = "#191919", "#666666", "#e7e7e7", "#c2c2c2", "#ffffff"
FONT = 'system-ui, -apple-system, "Segoe UI", sans-serif'
ORDER_COLOUR = {"buy": ASK, "sell": BID}  # the side of the book the order consumes
ORDER_LABEL = {"buy": "Buy (takes asks)", "sell": "Sell (takes bids)"}


def _style(fig: go.Figure, title: str, note: str, height: int = 380) -> go.Figure:
    fig.update_layout(
        title={"text": f"{title}<br><span style='font-size:12px;color:{MUTED}'>{note}</span>",
               "x": 0, "xref": "paper", "y": 1, "yref": "container",
               "yanchor": "top", "pad": {"t": 24}, "font": {"size": 16, "color": INK}},
        font={"family": FONT, "size": 12, "color": MUTED},
        paper_bgcolor=SURFACE, plot_bgcolor=SURFACE, height=height,
        margin={"l": 70, "r": 30, "t": 90, "b": 60}, barcornerradius=4,
        legend={"orientation": "h", "x": 0, "y": 1.02, "yanchor": "bottom"},
        hoverlabel={"font": {"family": FONT}},
    )
    fig.update_xaxes(showgrid=False, linecolor=AXIS, zeroline=False)
    fig.update_yaxes(gridcolor=GRID, zerolinecolor=AXIS)
    return fig


def clock(ns: np.ndarray) -> pd.DatetimeIndex:
    return pd.to_datetime(np.asarray(ns, dtype=np.int64), unit="ns")


def _steps(table: pd.DataFrame, column: str, bucket_ns: int, end: int) -> tuple[pd.DatetimeIndex, np.ndarray]:
    """Bucket means as steps, holding the last one to the end of the session."""
    x = np.append(table.index.to_numpy(), min(table.index[-1] + bucket_ns, end))
    return clock(x), np.append(table[column].to_numpy(), table[column].iloc[-1])


def _time_axis(fig: go.Figure, bucket_ns: int, **where: int) -> None:
    fmt = "%H:%M" if bucket_ns >= 60_000_000_000 else "%H:%M:%S"
    fig.update_xaxes(tickformat=fmt, hoverformat="%H:%M:%S", title_text="Time of day", **where)


def _line(x, y, colour: str, name: str, unit: str, **kwargs) -> go.Scatter:
    return go.Scatter(x=x, y=y, name=name, mode=kwargs.pop("mode", "lines"),
                      line={"color": colour, "width": 2, "shape": kwargs.pop("shape", "linear")},
                      marker={"size": 8, "color": colour},
                      hovertemplate=f"{name}: %{{y:,.4~g}} {unit}<extra></extra>", **kwargs)


def spread_over_time(table: pd.DataFrame, bucket_ns: int, end: int, note: str) -> go.Figure:
    fig = make_subplots(rows=2, cols=1, shared_xaxes=True, vertical_spacing=0.1)
    for row, (column, unit) in enumerate([("spread_ticks", "ticks"), ("spread_bps", "bps")], start=1):
        x, y = _steps(table, column, bucket_ns, end)
        fig.add_trace(_line(x, y, NEUTRAL, "Spread", unit, shape="hv", showlegend=False), row, 1)
        fig.update_yaxes(title_text=f"Spread ({unit})", rangemode="tozero", row=row, col=1)
    _style(fig, "Quoted spread by time of day", note, 480)
    _time_axis(fig, bucket_ns, row=2, col=1)
    return fig.update_layout(hovermode="x unified")


def spread_distribution(dist: pd.DataFrame, note: str, bars: int = 30) -> go.Figure:
    label = [f"{v:g}" for v in dist["ticks"]]
    share = (dist["time_share"] * 100).tolist()
    if len(label) > bars:
        label, share = label[:bars - 1] + [f"≥ {label[bars - 1]}"], share[:bars - 1] + [sum(share[bars - 1:])]
    fig = go.Figure(go.Bar(x=label, y=share, marker_color=NEUTRAL, width=0.6,
                           hovertemplate="%{x} ticks: %{y:.2f}% of time<extra></extra>"))
    _style(fig, "Share of time at each spread", note)
    fig.update_xaxes(title_text="Quoted spread (ticks)", type="category")
    return fig.update_yaxes(title_text="Share of usable time (%)")


def depth_profile(depth: pd.DataFrame, note: str) -> go.Figure:
    fig = make_subplots(rows=1, cols=2, horizontal_spacing=0.12,
                        subplot_titles=("At each level", "Cumulative from the best price"))
    for side, colour in (("bid", BID), ("ask", ASK)):
        name = side.capitalize()
        fig.add_trace(go.Bar(x=depth["level"], y=depth[f"{side}_shares"], name=name, marker_color=colour,
                             legendgroup=side,
                             hovertemplate=f"{name} level %{{x}}: %{{y:,.0f}} shares<extra></extra>"), 1, 1)
        fig.add_trace(_line(depth["level"], depth[f"{side}_cumulative"], colour, name, "shares",
                            mode="lines+markers", legendgroup=side, showlegend=False), 1, 2)
    _style(fig, "Average displayed depth", note, 420)
    fig.update_layout(bargap=0.35, bargroupgap=0.08, legend_y=1.08, margin_t=115)
    fig.update_annotations(font={"size": 12, "color": MUTED})
    fig.update_xaxes(title_text="Price level (1 = best)", dtick=1)
    fig.update_yaxes(title_text="Shares", rangemode="tozero")
    return fig


def depth_over_time(table: pd.DataFrame, bucket_ns: int, end: int, levels: int, note: str) -> go.Figure:
    fig = go.Figure()
    for side, colour in (("bid", BID), ("ask", ASK)):
        x, y = _steps(table, f"{side}_depth", bucket_ns, end)
        fig.add_trace(_line(x, y, colour, side.capitalize(), "shares", shape="hv"))
    _style(fig, f"Displayed depth in the top {levels} levels by time of day", note)
    fig.update_yaxes(title_text="Shares", rangemode="tozero")
    _time_axis(fig, bucket_ns)
    return fig.update_layout(hovermode="x unified")


def imbalance_slopes(results: list[dict], note: str) -> go.Figure | None:
    """One panel per depth: slope and interval at every horizon that has one."""
    shown = [r for r in results if r["slope_ticks"] is not None]
    if not shown:
        return None
    depths = sorted({r["levels"] for r in shown})
    fig = make_subplots(rows=1, cols=len(depths), shared_yaxes=True, horizontal_spacing=0.06,
                        subplot_titles=[f"Top {k} level{'s' if k > 1 else ''}" for k in depths])
    for col, k in enumerate(depths, start=1):
        part = [r for r in shown if r["levels"] == k]
        value = np.array([r["slope_ticks"] for r in part])
        low, high = np.array([r["slope_ci"] for r in part]).T
        fig.add_trace(go.Scatter(
            x=value, y=[r["horizon"] for r in part], mode="markers", showlegend=False,
            marker={"size": 9, "color": NEUTRAL},
            error_x={"type": "data", "symmetric": False, "array": high - value,
                     "arrayminus": value - low, "color": MUTED, "thickness": 1.5},
            customdata=np.column_stack([low, high]),
            hovertemplate="%{y}: %{x:.3g} ticks (95% CI %{customdata[0]:.3g} to "
                          "%{customdata[1]:.3g})<extra></extra>"), 1, col)
        fig.add_vline(x=0, line={"color": MUTED, "width": 1.5, "dash": "6px,4px"}, row=1, col=col)
    _style(fig, "Later mid-price move per unit of imbalance", note, 400)
    fig.update_annotations(font={"size": 12, "color": MUTED})
    fig.update_xaxes(title_text="Slope (ticks), 95% interval", showgrid=True, gridcolor=GRID)
    fig.update_yaxes(autorange="reversed", showgrid=False, automargin=True)
    return fig.update_yaxes(title_text="Horizon", col=1)


def cost_by_size(costs: list[dict], note: str) -> go.Figure:
    """Zero-latency slippage, with the fill rate in its own panel."""
    fig = make_subplots(rows=1, cols=2, horizontal_spacing=0.12,
                        subplot_titles=("Slippage of the filled part", "Shares filled"))
    for side, colour in ORDER_COLOUR.items():
        rows = [c for c in costs if c["side"] == side and c["latency_ns"] == 0]
        size = [f"{c['size']:,}" for c in rows]
        fill = [None if c["fill_rate"] is None else c["fill_rate"] * 100 for c in rows]
        label, dash = ORDER_LABEL[side], "solid" if side == "buy" else "dot"
        fig.add_trace(_line(size, [c["slippage_mid_bps"] for c in rows], colour, label, "bps",
                            mode="lines+markers", legendgroup=side), 1, 1)
        fig.add_trace(_line(size, fill, colour, label, "%", mode="lines+markers",
                            legendgroup=side, showlegend=False), 1, 2)
        fig.update_traces(line_dash=dash, selector={"legendgroup": side})
    _style(fig, "Cost of a hypothetical market order", note, 420)
    fig.update_layout(legend_y=1.08, margin_t=115, hovermode="x unified")
    fig.update_annotations(font={"size": 12, "color": MUTED})
    fig.update_xaxes(title_text="Order size (shares)", type="category")
    fig.update_yaxes(title_text="Slippage against mid (bps)", rangemode="tozero", col=1)
    return fig.update_yaxes(title_text="Shares filled (%)", range=[0, 105], col=2)


def latency_effect(effects: list[dict], size: int, note: str) -> go.Figure | None:
    fig = go.Figure()
    for side, colour in ORDER_COLOUR.items():
        rows = [e for e in effects
                if e["side"] == side and e["size"] == size and e["change_bps"] is not None]
        value = np.array([e["change_bps"] for e in rows])
        low, high = (np.array([(e["ci"] or [v, v])[i] for e, v in zip(rows, value)]) for i in (0, 1))
        fig.add_trace(go.Scatter(
            x=[f"{e['latency_ns'] / 1e6:g} ms" for e in rows], y=value, name=ORDER_LABEL[side],
            mode="markers", marker={"size": 9, "color": colour,
                                    "symbol": "circle" if side == "buy" else "diamond"},
            error_y={"type": "data", "symmetric": False, "array": high - value,
                     "arrayminus": value - low, "color": colour, "thickness": 1.5},
            hovertemplate=f"{ORDER_LABEL[side]}, %{{x}}: %{{y:.3g}} bps<extra></extra>"))
    if not any(len(trace.x) for trace in fig.data):
        return None
    _style(fig, f"Change in slippage with latency, {size:,} shares", note)
    fig.update_layout(scattermode="group", scattergap=0.8)
    fig.update_xaxes(title_text="Latency between decision and arrival", type="category")
    return fig.update_yaxes(title_text="Change against zero latency (bps)")
