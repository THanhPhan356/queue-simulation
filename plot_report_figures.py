#!/usr/bin/env python3
"""
Generate formal IEEE-style English figures from 5-seed ns-3 simulation CSVs.

Outputs 300-DPI PNG and vector SVG files to results/plots_en/:
  - fig01_mean_delay.(png|svg)
  - fig02_packet_loss.(png|svg)
  - fig03_goodput.(png|svg)
  - fig04_bottleneck_queues.(png|svg)
  - fig05_pc1_vs_pc2.(png|svg)
  - fig06_buffer_sensitivity.(png|svg)
  - fig07_red_thresholds.(png|svg)
"""
from __future__ import annotations

import csv
from pathlib import Path
from typing import Dict, List, Tuple

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import matplotlib.ticker as mticker


BASE_DIR = Path(__file__).resolve().parent
RESULTS_DIR = BASE_DIR / "results"
OUT_DIR = RESULTS_DIR / "plots_en"

# Okabe-Ito colorblind-safe palette
C_THEORY = "#111827"     # near-black
C_MM1_SIM = "#CC79A7"    # reddish purple
C_DROPTAIL = "#0072B2"   # blue
C_RED = "#009E73"        # bluish green
C_RELAXED = "#E69F00"    # orange
C_AGGRESSIVE = "#D55E00" # vermilion
C_OVERLOAD = "#B91C1C"   # muted crimson for overload boundary
C_OVERLOAD_BG = "#FEF2F2"
C_GRID = "#CBD5E1"

RHO_TICKS_FULL = [0.2, 0.4, 0.6, 0.8, 1.0, 1.2, 1.4]
RHO_TICKS_HIGH = [0.8, 1.0, 1.2, 1.4]


def apply_ieee_style() -> None:
    plt.rcParams.update(
        {
            "font.family": "serif",
            "font.serif": ["Times New Roman", "DejaVu Serif"],
            "mathtext.fontset": "stix",
            "font.size": 9.5,
            "axes.linewidth": 0.85,
            "axes.edgecolor": "#222222",
            "axes.labelsize": 10.0,
            "axes.titlesize": 10.0,
            "axes.titlepad": 6.0,
            "axes.grid": True,
            "axes.axisbelow": True,
            "grid.linestyle": "--",
            "grid.linewidth": 0.5,
            "grid.color": C_GRID,
            "grid.alpha": 0.75,
            "xtick.labelsize": 9.0,
            "ytick.labelsize": 9.0,
            "xtick.direction": "in",
            "ytick.direction": "in",
            "xtick.top": True,
            "ytick.right": True,
            "xtick.major.width": 0.8,
            "ytick.major.width": 0.8,
            "xtick.minor.width": 0.55,
            "ytick.minor.width": 0.55,
            "xtick.major.size": 4.0,
            "ytick.major.size": 4.0,
            "xtick.minor.size": 2.2,
            "ytick.minor.size": 2.2,
            "legend.fontsize": 8.4,
            "legend.frameon": True,
            "legend.facecolor": "white",
            "legend.edgecolor": "#94A3B8",
            "legend.framealpha": 0.94,
            "legend.borderpad": 0.45,
            "legend.handlelength": 2.2,
            "legend.labelspacing": 0.35,
            "lines.linewidth": 1.65,
            "svg.fonttype": "none",
            "figure.facecolor": "white",
            "axes.facecolor": "white",
            "savefig.facecolor": "white",
        }
    )


def load_csv(name: str) -> List[Dict[str, str]]:
    with (RESULTS_DIR / name).open(encoding="utf-8", newline="") as f:
        return list(csv.DictReader(f))


def save_fig(fig: plt.Figure, stem: str) -> None:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    fig.savefig(OUT_DIR / f"{stem}.png", dpi=300, facecolor="white")
    fig.savefig(OUT_DIR / f"{stem}.svg", facecolor="white")
    plt.close(fig)


def add_overload_region(
    ax: plt.Axes,
    xmax: float,
    y_frac: float = 0.94,
    x_pos: float = 1.02,
    ha: str = "left",
    show_label: bool = True,
) -> None:
    ax.axvspan(1.0, xmax, color=C_OVERLOAD_BG, alpha=0.82, zorder=0, lw=0)
    ax.axvline(1.0, color=C_OVERLOAD, linestyle="--", linewidth=1.0, zorder=1)
    if show_label:
        ymin, ymax = ax.get_ylim()
        ax.text(
            x_pos,
            ymin + y_frac * (ymax - ymin),
            r"Overload ($\rho_5 > 1$)",
            fontsize=8.0,
            color="#991B1B",
            ha=ha,
            va="top",
            zorder=2,
        )


def style_axes_minor(ax: plt.Axes, x_minor: bool = True, y_minor: bool = True) -> None:
    if x_minor:
        ax.xaxis.set_minor_locator(mticker.AutoMinorLocator(2))
    if y_minor:
        ax.yaxis.set_minor_locator(mticker.AutoMinorLocator(2))


def sorted_xy(rows: List[Tuple[float, float]]) -> Tuple[List[float], List[float]]:
    pts = sorted(rows, key=lambda p: p[0])
    return [p[0] for p in pts], [p[1] for p in pts]


def plot_fig01_mean_delay(
    sweep_rows: List[Dict[str, str]],
    rho_map: Dict[str, float],
) -> None:
    theory_pts = []
    mm1_pts = []
    dt_pts = []
    red_pts = []

    seen_theory = set()
    for r in sweep_rows:
        tid = r["testId"]
        rho = rho_map[tid]
        mode = r["queueMode"]
        th = float(r["meanDelayMM1TheoryMs"])
        if th > 0 and tid not in seen_theory:
            theory_pts.append((rho, th))
            seen_theory.add(tid)
        val = float(r["meanDelayFlowMonMs"])
        if mode == "mm1":
            mm1_pts.append((rho, val))
        elif mode == "droptail":
            dt_pts.append((rho, val))
        elif mode == "red":
            red_pts.append((rho, val))

    fig, ax = plt.subplots(figsize=(5.8, 3.5), layout="constrained")
    ax.set_xlim(0.15, 1.48)
    ax.set_ylim(0.0, 7.2)
    ax.set_xticks(RHO_TICKS_FULL)
    style_axes_minor(ax)
    add_overload_region(ax, xmax=1.48, y_frac=0.96, x_pos=1.24, ha="center")

    x, y = sorted_xy(theory_pts)
    ax.plot(x, y, color=C_THEORY, linestyle="--", linewidth=1.5, label=r"$M/M/1$ (Theory)", zorder=3)

    x, y = sorted_xy(mm1_pts)
    ax.plot(
        x, y,
        color=C_MM1_SIM, linestyle="none", marker="D", markersize=5.2,
        markeredgecolor="#6B2158", markeredgewidth=0.7,
        label=r"$M/M/1$ (ns-3)", zorder=4,
    )

    x, y = sorted_xy(dt_pts)
    ax.plot(
        x, y,
        color=C_DROPTAIL, linestyle="-", marker="o", markersize=5.2,
        markeredgecolor="white", markeredgewidth=0.6,
        label=r"DropTail ($K = 20$)", zorder=5,
    )

    x, y = sorted_xy(red_pts)
    ax.plot(
        x, y,
        color=C_RED, linestyle="-", marker="s", markersize=4.8,
        markeredgecolor="white", markeredgewidth=0.6,
        label=r"RED ($\mathrm{min_{th}} = 5$, $\mathrm{max_{th}} = 15$)", zorder=6,
    )

    ax.set_xlabel(r"Bottleneck Utilization, $\rho_5$")
    ax.set_ylabel("Mean End-to-End Delay (ms)")
    ax.legend(loc="upper left")
    save_fig(fig, "fig01_mean_delay")


def plot_fig02_packet_loss(
    sweep_rows: List[Dict[str, str]],
    rho_map: Dict[str, float],
) -> None:
    theory_pts = []
    dt_pts = []
    red_pts = []

    seen_theory = set()
    for r in sweep_rows:
        tid = r["testId"]
        rho = rho_map[tid]
        if rho < 1.0 and tid not in seen_theory:
            theory_pts.append((rho, 0.0))
            seen_theory.add(tid)
        val = float(r["lossPercent"])
        if r["queueMode"] == "droptail":
            dt_pts.append((rho, val))
        elif r["queueMode"] == "red":
            red_pts.append((rho, val))

    fig, ax = plt.subplots(figsize=(5.8, 3.5), layout="constrained")
    ax.set_xlim(0.15, 1.48)
    ax.set_ylim(-0.6, 24.0)
    ax.set_xticks(RHO_TICKS_FULL)
    style_axes_minor(ax)
    add_overload_region(ax, xmax=1.48, y_frac=0.96, x_pos=1.02, ha="left")

    x, y = sorted_xy(theory_pts)
    ax.plot(x, y, color=C_THEORY, linestyle="--", linewidth=1.5, label=r"$M/M/1$ (Theory, 0%)", zorder=3)

    x, y = sorted_xy(dt_pts)
    ax.plot(
        x, y,
        color=C_DROPTAIL, linestyle="-", marker="o", markersize=5.3,
        markeredgecolor="white", markeredgewidth=0.6,
        label=r"DropTail ($K = 20$)", zorder=4,
    )

    x, y = sorted_xy(red_pts)
    ax.plot(
        x, y,
        color=C_RED, linestyle="-", marker="s", markersize=4.8,
        markeredgecolor="white", markeredgewidth=0.6,
        label=r"RED ($\mathrm{min_{th}} = 5$, $\mathrm{max_{th}} = 15$)", zorder=5,
    )

    ax.set_xlabel(r"Bottleneck Utilization, $\rho_5$")
    ax.set_ylabel("Packet Loss Rate (%)")
    ax.legend(loc="upper left")
    save_fig(fig, "fig02_packet_loss")


def plot_fig03_goodput(
    sweep_rows: List[Dict[str, str]],
    rho_map: Dict[str, float],
) -> None:
    offered_pts = []
    dt_pts = []
    red_pts = []

    seen_off = set()
    for r in sweep_rows:
        tid = r["testId"]
        rho = rho_map[tid]
        if tid not in seen_off:
            offered_pts.append((rho, float(r["offeredMbps"])))
            seen_off.add(tid)
        val = float(r["goodputMbps"])
        if r["queueMode"] == "droptail":
            dt_pts.append((rho, val))
        elif r["queueMode"] == "red":
            red_pts.append((rho, val))

    fig, ax = plt.subplots(figsize=(5.8, 3.5), layout="constrained")
    ax.set_xlim(0.15, 1.48)
    ax.set_ylim(0.0, 50.0)
    ax.set_xticks(RHO_TICKS_FULL)
    style_axes_minor(ax)
    add_overload_region(ax, xmax=1.48, y_frac=0.96, x_pos=1.02, ha="left")

    x, y = sorted_xy(offered_pts)
    ax.plot(x, y, color=C_THEORY, linestyle="--", linewidth=1.5, label="Offered Load (Ideal)", zorder=3)

    x, y = sorted_xy(dt_pts)
    ax.plot(
        x, y,
        color=C_DROPTAIL, linestyle="-", marker="o", markersize=6.4,
        markerfacecolor="white", markeredgecolor=C_DROPTAIL, markeredgewidth=1.35,
        label=r"DropTail ($K = 20$)", zorder=4,
    )

    x, y = sorted_xy(red_pts)
    ax.plot(
        x, y,
        color=C_RED, linestyle="-", linewidth=1.35, marker="s", markersize=4.1,
        markeredgecolor="white", markeredgewidth=0.45,
        label=r"RED ($\mathrm{min_{th}} = 5$, $\mathrm{max_{th}} = 15$)", zorder=5,
    )

    ax.set_xlabel(r"Bottleneck Utilization, $\rho_5$")
    ax.set_ylabel("Aggregate Goodput (Mbps)")
    ax.legend(loc="upper left")
    save_fig(fig, "fig03_goodput")


def plot_fig04_bottleneck_queues(
    per_router_rows: List[Dict[str, str]],
    rho_map: Dict[str, float],
) -> None:
    def series_pts(mode: str, qname: str) -> List[Tuple[float, float]]:
        return [
            (rho_map[r["testId"]], float(r["lqMeas"]))
            for r in per_router_rows
            if r["queueMode"] == mode and r["queue"] == qname
        ]

    fig, ax = plt.subplots(figsize=(5.8, 3.6), layout="constrained")
    ax.set_xlim(0.15, 1.48)
    ax.set_ylim(-0.4, 22.8)
    ax.set_xticks(RHO_TICKS_FULL)
    style_axes_minor(ax)
    add_overload_region(ax, xmax=1.48, y_frac=0.975, x_pos=1.24, ha="center")

    # Reference threshold lines
    ref_specs = [
        (20.0, "#64748B", r"$K = 20$", 0.62, 20.35),
        (15.0, C_RELAXED, r"$\mathrm{max_{th}} = 15$", 0.62, 15.35),
        (5.0, C_RED, r"$\mathrm{min_{th}} = 5$", 0.18, 5.35),
    ]
    for yref, col, lbl, tx, ty in ref_specs:
        ax.axhline(yref, color=col, linestyle=":", linewidth=1.0, zorder=1)
        ax.text(tx, ty, lbl, fontsize=8.0, color="#334155" if col == "#64748B" else "#78350F" if col == C_RELAXED else "#065F46", ha="left", va="bottom", zorder=2)

    x, y = sorted_xy(series_pts("droptail", "R5"))
    ax.plot(
        x, y,
        color=C_DROPTAIL, linestyle="-", marker="o", markersize=5.2,
        markeredgecolor="white", markeredgewidth=0.6,
        label=r"DropTail — R5", zorder=5,
    )

    x, y = sorted_xy(series_pts("red", "R5"))
    ax.plot(
        x, y,
        color=C_RED, linestyle="-", marker="s", markersize=4.8,
        markeredgecolor="white", markeredgewidth=0.6,
        label=r"RED — R5", zorder=6,
    )

    x, y = sorted_xy(series_pts("droptail", "R3"))
    ax.plot(
        x, y,
        color=C_DROPTAIL, linestyle="--", linewidth=1.35, marker="o", markersize=5.0,
        markerfacecolor="white", markeredgecolor=C_DROPTAIL, markeredgewidth=1.25,
        label=r"DropTail — R3", zorder=3,
    )

    x, y = sorted_xy(series_pts("red", "R3"))
    ax.plot(
        x, y,
        color=C_RED, linestyle="--", linewidth=1.35, marker="s", markersize=4.5,
        markerfacecolor="white", markeredgecolor=C_RED, markeredgewidth=1.2,
        label=r"RED — R3", zorder=4,
    )

    ax.set_xlabel(r"Bottleneck Utilization, $\rho_5$")
    ax.set_ylabel(r"Mean Queue Length, $L_q$ (packets)")
    ax.legend(loc="upper left")
    save_fig(fig, "fig04_bottleneck_queues")


def plot_fig05_pc1_vs_pc2(
    per_source_rows: List[Dict[str, str]],
    rho_map: Dict[str, float],
) -> None:
    def series_pts(mode: str, src_id: str, key: str) -> List[Tuple[float, float]]:
        return [
            (rho_map[r["testId"]], float(r[key]))
            for r in per_source_rows
            if r["queueMode"] == mode and r["sourceId"] == src_id
        ]

    specs = [
        ("droptail", "2", "PC2 — DropTail", C_DROPTAIL, "-", "o", True, 5.1, 5),
        ("red", "2", "PC2 — RED", C_RED, "-", "s", True, 4.7, 6),
        ("droptail", "1", "PC1 — DropTail", C_DROPTAIL, "--", "o", False, 5.0, 3),
        ("red", "1", "PC1 — RED", C_RED, "--", "s", False, 4.6, 4),
    ]

    fig, axes = plt.subplots(1, 2, figsize=(6.5, 3.35), layout="constrained")
    panels = [
        (axes[0], "meanDelayMs", "Mean Delay (ms)", (0.0, 10.0), "(a) Mean End-to-End Delay"),
        (axes[1], "lossPercent", "Packet Loss Rate (%)", (-0.8, 33.0), "(b) Packet Loss Rate"),
    ]

    handles = []
    labels = []
    for p_idx, (ax, key, ylabel, ylim, ptitle) in enumerate(panels):
        ax.set_xlim(0.15, 1.48)
        ax.set_ylim(*ylim)
        ax.set_xticks(RHO_TICKS_FULL)
        style_axes_minor(ax)
        add_overload_region(ax, xmax=1.48, y_frac=0.96, x_pos=1.24, ha="center")

        for mode, sid, lbl, col, ls, mk, filled, ms, z in specs:
            x, y = sorted_xy(series_pts(mode, sid, key))
            kwargs = dict(
                color=col,
                linestyle=ls,
                linewidth=1.55 if filled else 1.35,
                marker=mk,
                markersize=ms,
                label=lbl,
                zorder=z,
            )
            if filled:
                kwargs.update(markeredgecolor="white", markeredgewidth=0.55)
            else:
                kwargs.update(markerfacecolor="white", markeredgecolor=col, markeredgewidth=1.25)
            (line,) = ax.plot(x, y, **kwargs)
            if p_idx == 0:
                handles.append(line)
                labels.append(lbl)

        ax.set_title(ptitle)
        ax.set_xlabel(r"Bottleneck Utilization, $\rho_5$")
        ax.set_ylabel(ylabel)

    fig.legend(handles, labels, loc="outside upper center", ncol=4, columnspacing=1.3, handletextpad=0.5)
    save_fig(fig, "fig05_pc1_vs_pc2")


def plot_fig06_buffer_sensitivity(
    buffer_rows: List[Dict[str, str]],
) -> None:
    def series_pts(mode: str, key: str) -> List[Tuple[float, float]]:
        return [
            (float(r["queueCap"]), float(r[key]))
            for r in buffer_rows
            if r["queueMode"] == mode
        ]

    fig, axes = plt.subplots(1, 2, figsize=(6.5, 3.35), layout="constrained")
    caps = [10, 20, 40, 60]

    # Panel (a): Mean delay
    ax = axes[0]
    ax.set_xlim(5, 65)
    ax.set_ylim(0.0, 17.5)
    ax.set_xticks(caps)
    style_axes_minor(ax, x_minor=False, y_minor=True)

    xd, yd = sorted_xy(series_pts("droptail", "meanDelayFlowMonMs"))
    xr, yr = sorted_xy(series_pts("red", "meanDelayFlowMonMs"))

    (l_dt,) = ax.plot(
        xd, yd,
        color=C_DROPTAIL, linestyle="-", marker="o", markersize=5.4,
        markeredgecolor="white", markeredgewidth=0.6,
        label=r"DropTail", zorder=4,
    )
    (l_red,) = ax.plot(
        xr, yr,
        color=C_RED, linestyle="-", marker="s", markersize=5.0,
        markeredgecolor="white", markeredgewidth=0.6,
        label=r"RED ($\mathrm{min_{th}} = 5, \mathrm{max_{th}} = 15$*)", zorder=5,
    )

    for xv, yv in zip(xd, yd):
        ax.annotate(
            f"{yv:.2f}",
            xy=(xv, yv),
            xytext=(0, 7),
            textcoords="offset points",
            ha="center",
            va="bottom",
            fontsize=7.6,
            color="#004C78",
        )
    for xv, yv in zip(xr, yr):
        dy = -11 if xv >= 20 else -11
        ax.annotate(
            f"{yv:.2f}",
            xy=(xv, yv),
            xytext=(0, dy),
            textcoords="offset points",
            ha="center",
            va="top",
            fontsize=7.6,
            color="#065F46",
        )

    ax.set_title("(a) Mean End-to-End Delay")
    ax.set_xlabel(r"Buffer Capacity, $K$ (packets)")
    ax.set_ylabel("Mean Delay (ms)")

    # Panel (b): Goodput (zero baseline)
    ax = axes[1]
    ax.set_xlim(5, 65)
    ax.set_ylim(0.0, 42.0)
    ax.set_xticks(caps)
    style_axes_minor(ax, x_minor=False, y_minor=True)

    xd, yd = sorted_xy(series_pts("droptail", "goodputMbps"))
    xr, yr = sorted_xy(series_pts("red", "goodputMbps"))

    ax.plot(
        xd, yd,
        color=C_DROPTAIL, linestyle="-", marker="o", markersize=6.6,
        markerfacecolor="white", markeredgecolor=C_DROPTAIL, markeredgewidth=1.4,
        zorder=4,
    )
    ax.plot(
        xr, yr,
        color=C_RED, linestyle="-", linewidth=1.35, marker="s", markersize=4.1,
        markeredgecolor="white", markeredgewidth=0.45,
        zorder=5,
    )

    # Subtle value indicator showing flat ~35 Mbps plateau
    ax.annotate(
        "~35.0 Mbps plateau\n(both schemes)",
        xy=(40, 34.95),
        xytext=(38, 22.0),
        ha="center",
        va="top",
        fontsize=7.8,
        color="#334155",
        arrowprops=dict(arrowstyle="->", color="#64748B", lw=0.75, shrinkA=2, shrinkB=6),
    )

    ax.set_title("(b) Aggregate Goodput")
    ax.set_xlabel(r"Buffer Capacity, $K$ (packets)")
    ax.set_ylabel("Goodput (Mbps)")

    fig.legend(
        [l_dt, l_red],
        [r"DropTail", r"RED ($\mathrm{min_{th}} = 5, \mathrm{max_{th}} = 15$ for $K \geq 20$; $2/8$ for $K = 10$)"],
        loc="outside upper center",
        ncol=2,
        columnspacing=1.5,
        handletextpad=0.5,
    )
    save_fig(fig, "fig06_buffer_sensitivity")


def plot_fig07_red_thresholds(
    red_rows: List[Dict[str, str]],
    rho_map: Dict[str, float],
) -> None:
    def series_pts(profile_id: str, key: str) -> List[Tuple[float, float]]:
        return [
            (rho_map[r["testId"]], float(r[key]))
            for r in red_rows
            if r["profileId"] == profile_id
        ]

    specs = [
        ("droptail", r"DropTail ($K = 20$)", C_DROPTAIL, "--", "o", 5.1, 4),
        ("relaxed", r"RED Relaxed ($10/18$, $0.05$)", C_RELAXED, "-", "D", 4.7, 5),
        ("standard", r"RED Standard ($5/15$, $0.1$)", C_RED, "-", "s", 4.8, 6),
        ("aggressive", r"RED Aggressive ($2/10$, $0.2$)", C_AGGRESSIVE, "-", "^", 5.4, 7),
    ]

    fig, axes = plt.subplots(1, 2, figsize=(6.5, 3.45), layout="constrained")
    panels = [
        (axes[0], "meanDelayFlowMonMs", "Mean Delay (ms)", (0.0, 7.2), "(a) Mean End-to-End Delay"),
        (axes[1], "lossPercent", "Packet Loss Rate (%)", (-0.6, 24.0), "(b) Packet Loss Rate"),
    ]

    handles = []
    labels = []
    for p_idx, (ax, key, ylabel, ylim, ptitle) in enumerate(panels):
        ax.set_xlim(0.70, 1.47)
        ax.set_ylim(*ylim)
        ax.set_xticks(RHO_TICKS_HIGH)
        style_axes_minor(ax)
        add_overload_region(ax, xmax=1.47, y_frac=0.96, x_pos=1.235, ha="center")

        for pid, lbl, col, ls, mk, ms, z in specs:
            x, y = sorted_xy(series_pts(pid, key))
            (line,) = ax.plot(
                x, y,
                color=col, linestyle=ls, linewidth=1.6,
                marker=mk, markersize=ms,
                markeredgecolor="white", markeredgewidth=0.55,
                label=lbl, zorder=z,
            )
            if p_idx == 0:
                handles.append(line)
                labels.append(lbl)

        ax.set_title(ptitle)
        ax.set_xlabel(r"Bottleneck Utilization, $\rho_5$")
        ax.set_ylabel(ylabel)

    fig.legend(handles, labels, loc="outside upper center", ncol=2, columnspacing=1.8, handletextpad=0.6)
    save_fig(fig, "fig07_red_thresholds")


def main() -> int:
    apply_ieee_style()
    sweep_rows = load_csv("sweep-results.csv")
    per_router_rows = load_csv("sweep-per-router.csv")
    per_source_rows = load_csv("sweep-per-source.csv")
    buffer_rows = load_csv("sensitivity-buffer-k.csv")
    red_rows = load_csv("sensitivity-red-thresholds.csv")

    rho_map: Dict[str, float] = {}
    for r in sweep_rows:
        rho_map[r["testId"]] = float(r["rhoMaxTheory"])

    plot_fig01_mean_delay(sweep_rows, rho_map)
    plot_fig02_packet_loss(sweep_rows, rho_map)
    plot_fig03_goodput(sweep_rows, rho_map)
    plot_fig04_bottleneck_queues(per_router_rows, rho_map)
    plot_fig05_pc1_vs_pc2(per_source_rows, rho_map)
    plot_fig06_buffer_sensitivity(buffer_rows)
    plot_fig07_red_thresholds(red_rows, rho_map)

    files = sorted(OUT_DIR.iterdir())
    print(f"Generated {len(files)} files in {OUT_DIR}:")
    for f in files:
        print(f"  {f.name} ({f.stat().st_size:,} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
