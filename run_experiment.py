#!/usr/bin/env python3
"""
Configurable Asymmetric (gamma1, gamma2) Experiment Suite for the 6-Router (1/2/3 Branches)
Open Jackson Queueing Network (M/M/1 Theory vs. NS-3 M/M/1 vs. DropTail vs. RED).

Reads test-cases.json, solves analytical M/M/1 equations for arbitrary (gamma1, gamma2),
runs NS-3 simulations across all test cases & queue disciplines, aggregates CSV/Markdown
reports, and generates 5 publication-quality SVG + high-DPI PNG comparison charts.
Zero external Python dependencies (uses stdlib + rsvg-convert for PNG output).
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import csv
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Tuple


DEFAULT_MEAN_PAYLOAD_BYTES = 1000.0
HEADER_BYTES = 30.0  # IPv4 (20) + UDP (8) + PPP (2)
ACCESS_ETH_MBPS = 100.0
ACCESS_ETH_PROP_SEC = 1e-6

DEFAULT_ROUTER_RATES_MBPS = {
    "R1": 1000.0,  # Branch 1 (1 router) : 1 Gbps Fiber (100 km)
    "R2": 100.0,   # Branch 2 (router 1) : 100 Mbps Ethernet (200 m)
    "R3": 20.0,    # Branch 2 (router 2) : 20 Mbps Microwave (25 km)
    "R4": 100.0,   # Branch 3 (router 1) : 100 Mbps Ethernet (200 m)
    "R5": 20.0,    # Branch 3 (router 2) : 20 Mbps Microwave (25 km) — Bottleneck 1
    "R6": 20.0,    # Branch 3 (router 3) : 20 Mbps Microwave (25 km) — Bottleneck 2
}
DEFAULT_ROUTER_PROP_SEC = {
    "R1": 100e3 / 2e8,
    "R2": 200.0 / 2e8,
    "R3": 25e3 / 3e8,
    "R4": 200.0 / 2e8,
    "R5": 25e3 / 3e8,
    "R6": 25e3 / 3e8,
}
ROUTER_ORDER = ["R1", "R2", "R3", "R4", "R5", "R6"]

BRANCH_PROBS = dict(
    pc1ToR1=0.30,
    pc2ToR4=0.70,
    r2ToR3=0.50,
    r5ToR6=0.80,
)


def solve_jackson_mm1(
    gamma1: float,
    gamma2: float,
    router_rates_mbps: Dict[str, float] = DEFAULT_ROUTER_RATES_MBPS,
    mean_payload_bytes: float = DEFAULT_MEAN_PAYLOAD_BYTES,
    probs: Dict[str, float] = BRANCH_PROBS,
) -> Dict[str, object]:
    """Solve exact open Jackson M/M/1 flow balance for arbitrary (gamma1, gamma2)."""
    gamma_total = gamma1 + gamma2
    pc1_r1 = probs["pc1ToR1"]
    pc1_r2 = 1.0 - pc1_r1
    pc2_r4 = probs["pc2ToR4"]
    pc2_r2 = 1.0 - pc2_r4
    r2_r3 = probs["r2ToR3"]
    r2_r5 = 1.0 - r2_r3
    r5_r6 = probs["r5ToR6"]
    r5_r3 = 1.0 - r5_r6

    lam = {}
    lam["R1"] = gamma1 * pc1_r1
    lam["R2"] = gamma1 * pc1_r2 + gamma2 * pc2_r2
    lam["R4"] = gamma2 * pc2_r4
    lam["R5"] = lam["R4"] + lam["R2"] * r2_r5
    lam["R3"] = lam["R2"] * r2_r3 + lam["R5"] * r5_r3
    lam["R6"] = lam["R5"] * r5_r6

    mean_frame_bits = 8.0 * (mean_payload_bytes + HEADER_BYTES)
    routers = []
    stable = True
    rho_max = 0.0
    total_n = 0.0
    total_lq = 0.0
    expected_prop_sec = ACCESS_ETH_PROP_SEC + (mean_frame_bits / (ACCESS_ETH_MBPS * 1e6))

    for name in ROUTER_ORDER:
        mu = (router_rates_mbps[name] * 1e6) / mean_frame_bits
        rho = lam[name] / mu
        rho_max = max(rho_max, rho)
        expected_prop_sec += (lam[name] / gamma_total) * DEFAULT_ROUTER_PROP_SEC[name]
        if rho < 1.0:
            n_i = rho / (1.0 - rho)
            lq_i = (rho * rho) / (1.0 - rho)
            wq_ms = 1000.0 * rho / (mu * (1.0 - rho))
            t_ms = 1000.0 / (mu - lam[name])
            total_n += n_i
            total_lq += lq_i
        else:
            stable = False
            n_i = math.inf
            lq_i = math.inf
            wq_ms = math.inf
            t_ms = math.inf
        routers.append(
            dict(
                queue=name,
                rateMbps=router_rates_mbps[name],
                lambdaPps=lam[name],
                muPps=mu,
                rho=rho,
                N=n_i,
                Lq=lq_i,
                WqMs=wq_ms,
                TMs=t_ms,
            )
        )

    t_queue_ms = (1000.0 * total_n / gamma_total) if stable else math.inf
    t_total_ms = (t_queue_ms + 1000.0 * expected_prop_sec) if stable else math.inf
    offered_mbps = (gamma_total * mean_payload_bytes * 8.0) / 1e6

    return dict(
        gamma1Pps=gamma1,
        gamma2Pps=gamma2,
        gammaTotalPps=gamma_total,
        offeredMbps=offered_mbps,
        rhoMax=rho_max,
        rhoR5=lam["R5"] / ((router_rates_mbps["R5"] * 1e6) / mean_frame_bits),
        stable=stable,
        totalLq=total_lq if stable else math.inf,
        totalN=total_n if stable else math.inf,
        meanQueueDelayMs=t_queue_ms,
        expectedPropMs=1000.0 * expected_prop_sec,
        meanDelayMs=t_total_ms,
        lossPercent=0.0,
        goodputMbps=offered_mbps,
        routers=routers,
    )


def run_ns3_single(
    binary: Path,
    env: Dict[str, str],
    queue_mode: str,
    gamma1: float,
    gamma2: float,
    queue_size: str,
    red_min_th: float,
    red_max_th: float,
    red_max_p: float,
    red_qw: float,
    duration: float,
    drain_time: float,
    warmup: float,
    rng_run: int,
) -> Tuple[Dict[str, str], List[Dict[str, str]], List[Dict[str, str]]]:
    """Run one NS-3 simulation in a temporary directory and return parsed CSV rows."""
    cmd = [
        str(binary),
        f"--queueMode={queue_mode}",
        f"--queueSize={queue_size}",
        f"--redMinTh={red_min_th}",
        f"--redMaxTh={red_max_th}",
        f"--redMaxP={red_max_p}",
        f"--redQw={red_qw}",
        f"--gamma1={gamma1}",
        f"--gamma2={gamma2}",
        f"--duration={duration}",
        f"--drainTime={drain_time}",
        f"--warmup={warmup}",
        "--animation=0",
        "--webAnim=0",
        "--pcap=0",
        f"--RngRun={rng_run}",
    ]
    with tempfile.TemporaryDirectory(prefix=f"ns3-{queue_mode}-") as tmp:
        proc = subprocess.run(cmd, cwd=tmp, env=env, text=True, capture_output=True, timeout=180)
        if proc.returncode != 0:
            raise RuntimeError(
                f"NS-3 failed ({queue_mode}, g1={gamma1}, g2={gamma2}, seed={rng_run}):\n"
                f"{proc.stdout}\n{proc.stderr}"
            )
        with (Path(tmp) / "results" / "network-summary.csv").open() as f:
            net_row = next(csv.DictReader(f))
        with (Path(tmp) / "results" / "queue-results.csv").open() as f:
            q_rows = list(csv.DictReader(f))
        with (Path(tmp) / "results" / "source-results.csv").open() as f:
            src_rows = list(csv.DictReader(f))
        return net_row, q_rows, src_rows


def avg_dict_rows(rows: List[Dict[str, str]], float_keys: List[str]) -> Dict[str, float]:
    out = {}
    for k in float_keys:
        out[k] = sum(float(r[k]) for r in rows) / len(rows)
    return out


# ---------------------------------------------------------------------------
# Pure-Python publication-quality SVG chart renderer (+ rsvg-convert to PNG)
# ---------------------------------------------------------------------------
def xml_escape(text: str) -> str:
    return (
        text.replace("&", "&amp;")
        .replace("<", "&lt;")
        .replace(">", "&gt;")
        .replace('"', "&quot;")
    )


def nice_ticks(vmin: float, vmax: float, count: int = 6) -> List[float]:
    if vmax <= vmin:
        return [vmin]
    span = vmax - vmin
    raw_step = span / max(1, count - 1)
    mag = 10.0 ** math.floor(math.log10(raw_step))
    norm = raw_step / mag
    if norm <= 1.0:
        step = 1.0 * mag
    elif norm <= 2.0:
        step = 2.0 * mag
    elif norm <= 2.5:
        step = 2.5 * mag
    elif norm <= 5.0:
        step = 5.0 * mag
    else:
        step = 10.0 * mag
    start = math.floor(vmin / step) * step
    ticks = []
    val = start
    while val <= vmax + 1e-9 * step:
        if val >= vmin - 1e-9 * step:
            ticks.append(round(val, 10))
        val += step
    return ticks


def format_tick(val: float) -> str:
    if abs(val) < 1e-9:
        return "0"
    if abs(val - round(val)) < 1e-6:
        return str(int(round(val)))
    if abs(val) >= 10:
        return f"{val:.1f}"
    return f"{val:.2f}".rstrip("0").rstrip(".")


def render_svg_to_png(svg_path: Path) -> None:
    """Render an SVG file to a 2x PNG using rsvg-convert (or PyMuPDF fallback)."""
    png_path = svg_path.with_suffix(".png")
    rsvg = shutil.which("rsvg-convert")
    if rsvg:
        subprocess.run([rsvg, "-z", "2", "-o", str(png_path), str(svg_path)], check=True)
        return
    try:
        import pymupdf  # type: ignore[import-not-found]
    except ImportError:
        return
    doc = pymupdf.open(str(svg_path))
    try:
        pix = doc[0].get_pixmap(matrix=pymupdf.Matrix(2, 2))
        pix.save(str(png_path))
    finally:
        doc.close()


def write_categorical_svg_chart(
    svg_path: Path,
    title: str,
    subtitle: str,
    xlabel: str,
    ylabel: str,
    x_labels: List[Tuple[str, str]],
    series: List[Dict[str, object]],
    ylim: Tuple[float, float],
    vsplit_idx: Optional[float] = None,
    vsplit_label: str = "",
    hlines: Optional[List[Dict[str, object]]] = None,
    legend_pos: str = "top-left",
) -> None:
    """Render a clean chart indexed by discrete test cases TC1..TCn with 2-line X labels."""
    width, height = 1040, 610
    ml, mr, mt, mb = 88, 36, 84, 96
    pw = width - ml - mr
    ph = height - mt - mb

    n = len(x_labels)
    ymin, ymax = ylim

    def sx(idx: float) -> float:
        return ml + ((idx + 0.5) / max(1, n)) * pw

    def sy(y: float) -> float:
        return mt + ph - (y - ymin) / (ymax - ymin) * ph

    yticks = nice_ticks(ymin, ymax, 6)

    parts: List[str] = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
        f'viewBox="0 0 {width} {height}">',
        "<style>",
        "  text { font-family: 'DejaVu Sans', 'Liberation Sans', Arial, sans-serif; fill: #1e293b; }",
        "  .title { font-size: 19px; font-weight: 700; }",
        "  .subtitle { font-size: 12.5px; fill: #475569; }",
        "  .axis-label { font-size: 13.5px; font-weight: 600; fill: #0f172a; }",
        "  .tick { font-size: 11.5px; fill: #334155; font-weight: 600; }",
        "  .tick-sub { font-size: 10px; fill: #64748b; }",
        "  .legend { font-size: 12px; fill: #1e293b; }",
        "  .annot { font-size: 11px; font-weight: 700; }",
        "</style>",
        f'<rect width="{width}" height="{height}" fill="#ffffff"/>',
        f'<defs><clipPath id="plot-clip"><rect x="{ml}" y="{mt}" width="{pw}" height="{ph}"/></clipPath></defs>',
        f'<rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1.2"/>',
        f'<text x="{ml}" y="34" class="title">{xml_escape(title)}</text>',
        f'<text x="{ml}" y="56" class="subtitle">{xml_escape(subtitle)}</text>',
    ]

    # Subtle shaded overload zone to the right of vsplit_idx
    if vsplit_idx is not None:
        vx = sx(vsplit_idx)
        parts.append(
            f'<rect x="{vx:.2f}" y="{mt}" width="{ml + pw - vx:.2f}" height="{ph}" '
            f'fill="#fef2f2" fill-opacity="0.55"/>'
        )

    # Grid lines & ticks
    for idx, (top_lbl, sub_lbl) in enumerate(x_labels):
        px = sx(idx)
        parts.append(
            f'<line x1="{px:.2f}" y1="{mt}" x2="{px:.2f}" y2="{mt + ph}" '
            f'stroke="#e2e8f0" stroke-width="1"/>'
        )
        parts.append(
            f'<line x1="{px:.2f}" y1="{mt + ph}" x2="{px:.2f}" y2="{mt + ph + 5}" '
            f'stroke="#64748b" stroke-width="1.2"/>'
        )
        parts.append(
            f'<text x="{px:.2f}" y="{mt + ph + 20}" text-anchor="middle" class="tick">'
            f"{xml_escape(top_lbl)}</text>"
        )
        parts.append(
            f'<text x="{px:.2f}" y="{mt + ph + 35}" text-anchor="middle" class="tick-sub">'
            f"{xml_escape(sub_lbl)}</text>"
        )

    for y in yticks:
        py = sy(y)
        parts.append(
            f'<line x1="{ml}" y1="{py:.2f}" x2="{ml + pw}" y2="{py:.2f}" '
            f'stroke="#e2e8f0" stroke-width="1"/>'
        )
        parts.append(
            f'<line x1="{ml - 5}" y1="{py:.2f}" x2="{ml}" y2="{py:.2f}" '
            f'stroke="#64748b" stroke-width="1.2"/>'
        )
        parts.append(
            f'<text x="{ml - 10}" y="{py + 4:.2f}" text-anchor="end" class="tick">'
            f"{format_tick(y)}</text>"
        )

    if vsplit_idx is not None:
        vx = sx(vsplit_idx)
        parts.append(
            f'<line x1="{vx:.2f}" y1="{mt}" x2="{vx:.2f}" y2="{mt + ph}" '
            f'stroke="#dc2626" stroke-width="1.6" stroke-dasharray="6,4"/>'
        )
        if vsplit_label:
            parts.append(
                f'<text x="{vx + 8:.2f}" y="{mt + 20}" text-anchor="start" '
                f'class="annot" style="fill:#dc2626">{xml_escape(vsplit_label)}</text>'
            )

    for hl in hlines or []:
        py = sy(float(hl["y"]))
        color = str(hl.get("color", "#94a3b8"))
        dash = str(hl.get("dash", "5,4"))
        label = str(hl.get("label", ""))
        parts.append(
            f'<line x1="{ml}" y1="{py:.2f}" x2="{ml + pw}" y2="{py:.2f}" '
            f'stroke="{color}" stroke-width="1.3" stroke-dasharray="{dash}"/>'
        )
        if label:
            lx = ml + pw - 8 if hl.get("align", "right") == "right" else ml + 8
            anchor = "end" if hl.get("align", "right") == "right" else "start"
            parts.append(
                f'<text x="{lx:.2f}" y="{py - 5:.2f}" text-anchor="{anchor}" '
                f'class="annot" style="fill:{color}">{xml_escape(label)}</text>'
            )

    # Series
    parts.append('<g clip-path="url(#plot-clip)">')
    for s in series:
        pts: List[Tuple[float, float]] = list(s["points"])  # type: ignore[arg-type]
        if not pts:
            continue
        color = str(s["color"])
        sw = float(s.get("width", 2.6))
        dash = str(s.get("dash", ""))
        marker = str(s.get("marker", "circle"))
        dash_attr = f' stroke-dasharray="{dash}"' if dash else ""
        if not s.get("scatterOnly", False):
            path_d = " ".join(
                f"{'M' if idx == 0 else 'L'} {sx(x):.2f} {sy(y):.2f}"
                for idx, (x, y) in enumerate(pts)
            )
            parts.append(
                f'<path d="{path_d}" fill="none" stroke="{color}" stroke-width="{sw}" '
                f'stroke-linejoin="round" stroke-linecap="round"{dash_attr}/>'
            )
        if marker != "none":
            r = float(s.get("markerSize", 4.8))
            for x, y in pts:
                px, py = sx(x), sy(y)
                if marker == "circle":
                    parts.append(
                        f'<circle cx="{px:.2f}" cy="{py:.2f}" r="{r}" fill="{color}" '
                        f'stroke="#ffffff" stroke-width="1.4"/>'
                    )
                elif marker == "square":
                    parts.append(
                        f'<rect x="{px - r:.2f}" y="{py - r:.2f}" width="{2 * r:.2f}" '
                        f'height="{2 * r:.2f}" fill="{color}" stroke="#ffffff" stroke-width="1.4"/>'
                    )
                elif marker == "diamond":
                    d = r * 1.25
                    pts_str = (
                        f"{px:.2f},{py - d:.2f} {px + d:.2f},{py:.2f} "
                        f"{px:.2f},{py + d:.2f} {px - d:.2f},{py:.2f}"
                    )
                    parts.append(
                        f'<polygon points="{pts_str}" fill="{color}" stroke="#ffffff" stroke-width="1.2"/>'
                    )
                elif marker == "triangle":
                    d = r * 1.3
                    pts_str = (
                        f"{px:.2f},{py - d:.2f} {px + d:.2f},{py + d * 0.85:.2f} "
                        f"{px - d:.2f},{py + d * 0.85:.2f}"
                    )
                    parts.append(
                        f'<polygon points="{pts_str}" fill="{color}" stroke="#ffffff" stroke-width="1.2"/>'
                    )
    parts.append("</g>")

    # Borders & labels
    parts.append(
        f'<rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="none" stroke="#475569" stroke-width="1.4"/>'
    )
    parts.append(
        f'<text x="{ml + pw / 2:.2f}" y="{height - 16}" text-anchor="middle" class="axis-label">'
        f"{xml_escape(xlabel)}</text>"
    )
    parts.append(
        f'<text x="24" y="{mt + ph / 2:.2f}" text-anchor="middle" '
        f'transform="rotate(-90 24 {mt + ph / 2:.2f})" class="axis-label">'
        f"{xml_escape(ylabel)}</text>"
    )

    # Legend
    leg_items = [s for s in series if s.get("label")]
    leg_h = 18 + 23 * len(leg_items)
    max_label_len = max((len(str(s["label"])) for s in leg_items), default=12)
    leg_w = max(230, int(max_label_len * 6.6 + 60))
    if legend_pos == "top-left":
        lx, ly = ml + 14, mt + 14
    elif legend_pos == "bottom-right":
        lx, ly = ml + pw - leg_w - 14, mt + ph - leg_h - 14
    else:
        lx, ly = ml + pw - leg_w - 14, mt + 14

    parts.append(
        f'<rect x="{lx}" y="{ly}" width="{leg_w}" height="{leg_h}" rx="6" '
        f'fill="#ffffff" fill-opacity="0.94" stroke="#cbd5e1" stroke-width="1.1"/>'
    )
    for idx, s in enumerate(leg_items):
        cy = ly + 20 + idx * 23
        color = str(s["color"])
        dash = str(s.get("dash", ""))
        dash_attr = f' stroke-dasharray="{dash}"' if dash else ""
        if not s.get("scatterOnly", False):
            parts.append(
                f'<line x1="{lx + 12}" y1="{cy}" x2="{lx + 40}" y2="{cy}" '
                f'stroke="{color}" stroke-width="2.6"{dash_attr}/>'
            )
        marker = str(s.get("marker", "circle"))
        mx = lx + 26
        if marker == "circle":
            parts.append(f'<circle cx="{mx}" cy="{cy}" r="4.2" fill="{color}" stroke="#fff" stroke-width="1.1"/>')
        elif marker == "square":
            parts.append(f'<rect x="{mx - 4.2}" y="{cy - 4.2}" width="8.4" height="8.4" fill="{color}" stroke="#fff" stroke-width="1.1"/>')
        elif marker == "diamond":
            parts.append(f'<polygon points="{mx},{cy-5} {mx+5},{cy} {mx},{cy+5} {mx-5},{cy}" fill="{color}" stroke="#fff" stroke-width="1"/>')
        elif marker == "triangle":
            parts.append(f'<polygon points="{mx},{cy-5} {mx+5},{cy+4} {mx-5},{cy+4}" fill="{color}" stroke="#fff" stroke-width="1"/>')
        parts.append(
            f'<text x="{lx + 48}" y="{cy + 4}" class="legend">{xml_escape(str(s["label"]))}</text>'
        )

    parts.append("</svg>")
    svg_path.parent.mkdir(parents=True, exist_ok=True)
    svg_path.write_text("\n".join(parts), encoding="utf-8")

    render_svg_to_png(svg_path)


def write_pc1_vs_pc2_chart(
    svg_path: Path,
    test_cases: List[Dict[str, object]],
    per_source_rows: List[Dict[str, object]],
    vsplit_idx: Optional[float],
) -> None:
    """Two-panel side-by-side comparison of PC1 (gamma1) vs PC2 (gamma2): Delay & Packet Loss."""
    width, height = 1360, 590
    mt, mb = 88, 92
    ph = height - mt - mb
    panels = [
        dict(ml=76, pw=550, title="A. Độ trễ trung bình: PC1 (γ₁) vs. PC2 (γ₂)", ylabel="Độ trễ trung bình (ms)", key="meanDelayMs"),
        dict(ml=756, pw=550, title="B. Tỉ lệ mất gói: PC1 (γ₁) vs. PC2 (γ₂)", ylabel="Tỉ lệ mất gói (%)", key="lossPercent"),
    ]
    n = len(test_cases)
    id_to_idx = {str(tc["id"]): idx for idx, tc in enumerate(test_cases)}

    def get_pts(mode: str, src_id: int, key: str) -> List[Tuple[float, float]]:
        pts = []
        for r in per_source_rows:
            if r["queueMode"] == mode and int(r["sourceId"]) == src_id:
                pts.append((float(id_to_idx[str(r["testId"])]), float(r[key])))
        return sorted(pts)

    parts: List[str] = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">',
        "<style>",
        "  text { font-family: 'DejaVu Sans', 'Liberation Sans', Arial, sans-serif; fill: #1e293b; }",
        "  .title { font-size: 20px; font-weight: 700; }",
        "  .subtitle { font-size: 12.5px; fill: #475569; }",
        "  .panel-title { font-size: 14.5px; font-weight: 700; fill: #0f172a; }",
        "  .axis-label { font-size: 12.5px; font-weight: 600; fill: #0f172a; }",
        "  .tick { font-size: 10.5px; fill: #334155; font-weight: 600; }",
        "  .tick-sub { font-size: 9.2px; fill: #64748b; }",
        "  .legend { font-size: 11.5px; fill: #1e293b; }",
        "</style>",
        f'<rect width="{width}" height="{height}" fill="#ffffff"/>',
        '<text x="76" y="34" class="title">So sánh riêng 2 nguồn PC1 (γ₁) và PC2 (γ₂) qua 9 bài test: DropTail vs. RED</text>',
        '<text x="76" y="56" class="subtitle">PC2 chịu trễ và mất gói nặng hơn PC1 rõ rệt vì 85% lưu lượng PC2 đi qua nút cổ chai R5 (so với chỉ 35% từ PC1)</text>',
    ]

    for p_idx, panel in enumerate(panels):
        ml, pw, key = int(panel["ml"]), int(panel["pw"]), str(panel["key"])
        series = [
            dict(label="PC2 — DropTail", points=get_pts("droptail", 2, key), color="#1d4ed8", width=2.8, marker="circle"),
            dict(label="PC2 — RED", points=get_pts("red", 2, key), color="#047857", width=2.8, marker="square"),
            dict(label="PC1 — DropTail", points=get_pts("droptail", 1, key), color="#60a5fa", width=2.3, dash="6,3", marker="triangle"),
            dict(label="PC1 — RED", points=get_pts("red", 1, key), color="#34d399", width=2.3, dash="6,3", marker="diamond"),
        ]
        max_v = max(y for s in series for _, y in s["points"])  # type: ignore[misc]
        step = 2.0 if key == "meanDelayMs" else 5.0
        ymax = max(step * 4, math.ceil((max_v * 1.18) / step) * step)
        yticks = nice_ticks(0.0, ymax, 6)

        def sx(idx: float) -> float:
            return ml + ((idx + 0.5) / max(1, n)) * pw

        def sy(y: float) -> float:
            return mt + ph - (y / ymax) * ph

        parts.append(f'<text x="{ml}" y="{mt - 10}" class="panel-title">{xml_escape(str(panel["title"]))}</text>')
        parts.append(f'<rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1.2"/>')

        if vsplit_idx is not None:
            vx = sx(vsplit_idx)
            parts.append(f'<rect x="{vx:.2f}" y="{mt}" width="{ml + pw - vx:.2f}" height="{ph}" fill="#fef2f2" fill-opacity="0.55"/>')

        for idx, tc in enumerate(test_cases):
            px = sx(idx)
            parts.append(f'<line x1="{px:.2f}" y1="{mt}" x2="{px:.2f}" y2="{mt + ph}" stroke="#e2e8f0" stroke-width="1"/>')
            parts.append(f'<text x="{px:.2f}" y="{mt + ph + 18}" text-anchor="middle" class="tick">{tc["id"]}</text>')
            parts.append(f'<text x="{px:.2f}" y="{mt + ph + 32}" text-anchor="middle" class="tick-sub">{tc["gamma1"]}/{tc["gamma2"]}</text>')

        for y in yticks:
            py = sy(y)
            parts.append(f'<line x1="{ml}" y1="{py:.2f}" x2="{ml + pw}" y2="{py:.2f}" stroke="#e2e8f0" stroke-width="1"/>')
            parts.append(f'<text x="{ml - 8}" y="{py + 4:.2f}" text-anchor="end" class="tick">{format_tick(y)}</text>')

        if vsplit_idx is not None:
            vx = sx(vsplit_idx)
            parts.append(f'<line x1="{vx:.2f}" y1="{mt}" x2="{vx:.2f}" y2="{mt + ph}" stroke="#dc2626" stroke-width="1.5" stroke-dasharray="6,4"/>')

        for s in series:
            pts = s["points"]  # type: ignore[assignment]
            color = str(s["color"])
            dash = str(s.get("dash", ""))
            dash_attr = f' stroke-dasharray="{dash}"' if dash else ""
            d = " ".join(f"{'M' if i == 0 else 'L'} {sx(x):.2f} {sy(y):.2f}" for i, (x, y) in enumerate(pts))
            parts.append(f'<path d="{d}" fill="none" stroke="{color}" stroke-width="{s["width"]}"{dash_attr}/>')
            for x, y in pts:
                px, py = sx(x), sy(y)
                if s["marker"] == "circle":
                    parts.append(f'<circle cx="{px:.2f}" cy="{py:.2f}" r="4.3" fill="{color}" stroke="#fff" stroke-width="1.2"/>')
                elif s["marker"] == "square":
                    parts.append(f'<rect x="{px-4.2:.2f}" y="{py-4.2:.2f}" width="8.4" height="8.4" fill="{color}" stroke="#fff" stroke-width="1.2"/>')
                elif s["marker"] == "triangle":
                    parts.append(f'<polygon points="{px:.2f},{py-5.2:.2f} {px+5.2:.2f},{py+4.2:.2f} {px-5.2:.2f},{py+4.2:.2f}" fill="{color}" stroke="#fff" stroke-width="1"/>')
                else:
                    parts.append(f'<polygon points="{px:.2f},{py-5.2:.2f} {px+5.2:.2f},{py:.2f} {px:.2f},{py+5.2:.2f} {px-5.2:.2f},{py:.2f}" fill="{color}" stroke="#fff" stroke-width="1"/>')

        parts.append(f'<rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="none" stroke="#475569" stroke-width="1.3"/>')
        parts.append(f'<text x="{ml + pw / 2:.2f}" y="{height - 18}" text-anchor="middle" class="axis-label">Bài test (γ₁ / γ₂ gói/giây)</text>')
        parts.append(f'<text x="{ml - 50}" y="{mt + ph / 2:.2f}" text-anchor="middle" transform="rotate(-90 {ml - 50} {mt + ph / 2:.2f})" class="axis-label">{xml_escape(str(panel["ylabel"]))}</text>')

        # Legend in top-left of each panel
        lx, ly, lw, lh = ml + 12, mt + 12, 168, 108
        parts.append(f'<rect x="{lx}" y="{ly}" width="{lw}" height="{lh}" rx="6" fill="#ffffff" fill-opacity="0.93" stroke="#cbd5e1" stroke-width="1.1"/>')
        for idx, s in enumerate(series):
            cy = ly + 20 + idx * 22
            color = str(s["color"])
            dash = str(s.get("dash", ""))
            dash_attr = f' stroke-dasharray="{dash}"' if dash else ""
            parts.append(f'<line x1="{lx+10}" y1="{cy}" x2="{lx+36}" y2="{cy}" stroke="{color}" stroke-width="2.5"{dash_attr}/>')
            parts.append(f'<text x="{lx+44}" y="{cy+4}" class="legend">{xml_escape(str(s["label"]))}</text>')

    parts.append("</svg>")
    svg_path.parent.mkdir(parents=True, exist_ok=True)
    svg_path.write_text("\n".join(parts), encoding="utf-8")
    render_svg_to_png(svg_path)


def write_buffer_sensitivity_chart(
    svg_path: Path,
    buffer_rows: List[Dict[str, object]],
    test_id: str,
    gamma1: float,
    gamma2: float,
) -> None:
    """Two-panel chart showing Bufferbloat: Delay & Goodput vs buffer capacity K."""
    caps = sorted({int(float(r["queueCap"])) for r in buffer_rows})
    width, height = 1360, 560
    mt, mb = 88, 86
    ph = height - mt - mb
    panels = [
        dict(ml=78, pw=548, title="A. Độ trễ đầu-cuối trung bình theo K", ylabel="Độ trễ trung bình (ms)", key="meanDelayFlowMonMs", step=2.0),
        dict(ml=756, pw=548, title="B. Thông lượng hữu ích (Goodput) theo K", ylabel="Goodput (Mbps)", key="goodputMbps", step=5.0),
    ]
    n = len(caps)
    cap_to_idx = {c: idx for idx, c in enumerate(caps)}

    def get_pts(mode: str, key: str) -> List[Tuple[float, float]]:
        pts = [
            (float(cap_to_idx[int(float(r["queueCap"]))]), float(r[key]))
            for r in buffer_rows
            if str(r["queueMode"]) == mode
        ]
        return sorted(pts)

    parts: List[str] = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">',
        "<style>",
        "  text { font-family: 'DejaVu Sans', 'Liberation Sans', Arial, sans-serif; fill: #1e293b; }",
        "  .title { font-size: 20px; font-weight: 700; }",
        "  .subtitle { font-size: 12.5px; fill: #475569; }",
        "  .panel-title { font-size: 14.5px; font-weight: 700; fill: #0f172a; }",
        "  .axis-label { font-size: 12.5px; font-weight: 600; fill: #0f172a; }",
        "  .tick { font-size: 10.5px; fill: #334155; font-weight: 600; }",
        "  .legend { font-size: 11.5px; fill: #1e293b; }",
        "  .val-label { font-size: 10px; font-weight: 600; }",
        "</style>",
        f'<rect width="{width}" height="{height}" fill="#ffffff"/>',
        f'<text x="78" y="34" class="title">Khảo sát dung lượng bộ đệm K tại {xml_escape(test_id)} (γ₁={int(gamma1)}, γ₂={int(gamma2)} pps — Hiện tượng Bufferbloat)</text>',
        '<text x="78" y="56" class="subtitle">Tăng K khiến độ trễ DropTail tăng mạnh trong khi Goodput gần như đi ngang; RED ghìm độ trễ dưới ngưỡng max_th</text>',
    ]

    for panel in panels:
        ml, pw, key, step = int(panel["ml"]), int(panel["pw"]), str(panel["key"]), float(panel["step"])
        series = [
            dict(label="DropTail (FifoQueueDisc)", points=get_pts("droptail", key), color="#2563eb", marker="circle"),
            dict(label="RED (RedQueueDisc)", points=get_pts("red", key), color="#059669", marker="square"),
        ]
        all_y = [y for s in series for _, y in s["points"]]  # type: ignore[misc]
        ymax = max(step * 4, math.ceil((max(all_y) * 1.22) / step) * step)
        ymin = 0.0
        if key == "goodputMbps":
            ymin = max(0.0, math.floor((min(all_y) - 3.0) / 5.0) * 5.0)
            ymax = max(ymin + 10.0, math.ceil((max(all_y) + 3.0) / 5.0) * 5.0)
        yticks = nice_ticks(ymin, ymax, 6)

        def sx(idx: float) -> float:
            return ml + ((idx + 0.5) / max(1, n)) * pw

        def sy(y: float) -> float:
            return mt + ph - ((y - ymin) / max(1e-9, ymax - ymin)) * ph

        parts.append(f'<text x="{ml}" y="{mt - 10}" class="panel-title">{xml_escape(str(panel["title"]))}</text>')
        parts.append(f'<rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1.2"/>')

        for idx, cap in enumerate(caps):
            px = sx(idx)
            parts.append(f'<line x1="{px:.2f}" y1="{mt}" x2="{px:.2f}" y2="{mt + ph}" stroke="#e2e8f0" stroke-width="1"/>')
            parts.append(f'<text x="{px:.2f}" y="{mt + ph + 20}" text-anchor="middle" class="tick">{cap}p</text>')

        for y in yticks:
            py = sy(y)
            parts.append(f'<line x1="{ml}" y1="{py:.2f}" x2="{ml + pw}" y2="{py:.2f}" stroke="#e2e8f0" stroke-width="1"/>')
            parts.append(f'<text x="{ml - 8}" y="{py + 4:.2f}" text-anchor="end" class="tick">{format_tick(y)}</text>')

        for s_idx, s in enumerate(series):
            pts = s["points"]  # type: ignore[assignment]
            color = str(s["color"])
            d = " ".join(f"{'M' if i == 0 else 'L'} {sx(x):.2f} {sy(y):.2f}" for i, (x, y) in enumerate(pts))
            parts.append(f'<path d="{d}" fill="none" stroke="{color}" stroke-width="2.9"/>')
            for x, y in pts:
                px, py = sx(x), sy(y)
                if s["marker"] == "circle":
                    parts.append(f'<circle cx="{px:.2f}" cy="{py:.2f}" r="5.0" fill="{color}" stroke="#fff" stroke-width="1.2"/>')
                else:
                    parts.append(f'<rect x="{px - 4.6:.2f}" y="{py - 4.6:.2f}" width="9.2" height="9.2" fill="{color}" stroke="#fff" stroke-width="1.2"/>')
                dy = -10 if s_idx == 0 else 18
                parts.append(f'<text x="{px:.2f}" y="{py + dy:.2f}" text-anchor="middle" fill="{color}" class="val-label">{y:.2f}</text>')

        parts.append(f'<rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="none" stroke="#475569" stroke-width="1.3"/>')
        parts.append(f'<text x="{ml + pw / 2:.2f}" y="{height - 20}" text-anchor="middle" class="axis-label">Dung lượng bộ đệm K (gói)</text>')
        parts.append(f'<text x="{ml - 52}" y="{mt + ph / 2:.2f}" text-anchor="middle" transform="rotate(-90 {ml - 52} {mt + ph / 2:.2f})" class="axis-label">{xml_escape(str(panel["ylabel"]))}</text>')

        lx, ly, lw, lh = ml + 12, mt + 12, 200, 58
        parts.append(f'<rect x="{lx}" y="{ly}" width="{lw}" height="{lh}" rx="6" fill="#ffffff" fill-opacity="0.93" stroke="#cbd5e1" stroke-width="1.1"/>')
        for idx, s in enumerate(series):
            cy = ly + 20 + idx * 22
            color = str(s["color"])
            parts.append(f'<line x1="{lx + 10}" y1="{cy}" x2="{lx + 36}" y2="{cy}" stroke="{color}" stroke-width="2.7"/>')
            parts.append(f'<text x="{lx + 44}" y="{cy + 4}" class="legend">{xml_escape(str(s["label"]))}</text>')

    parts.append("</svg>")
    svg_path.parent.mkdir(parents=True, exist_ok=True)
    svg_path.write_text("\n".join(parts), encoding="utf-8")
    render_svg_to_png(svg_path)


def write_red_threshold_chart(
    svg_path: Path,
    red_rows: List[Dict[str, object]],
    queue_cap: int,
    test_cases: Optional[List[Dict[str, object]]] = None,
) -> None:
    """Two-panel chart comparing RED threshold profiles vs DropTail (line chart for >=3 load levels, grouped bars otherwise)."""
    categories = [
        ("aggressive", "RED gắt", "(2/10, 0.2)"),
        ("standard", "RED chuẩn", "(5/15, 0.1)"),
        ("relaxed", "RED lỏng", "(10/18, 0.05)"),
        ("droptail", "DropTail", f"(K={queue_cap}p)"),
    ]
    cat_ids = [c[0] for c in categories]
    test_ids: List[str] = []
    for r in red_rows:
        tid = str(r["testId"])
        if tid not in test_ids:
            test_ids.append(tid)

    lookup = {(str(r["testId"]), str(r["profileId"])): r for r in red_rows}

    if len(test_ids) >= 3:
        tc_map = {str(tc["id"]): tc for tc in (test_cases or [])}
        rho_map: Dict[str, float] = {}
        for tid in test_ids:
            sample = next(r for r in red_rows if str(r["testId"]) == tid)
            if "gamma1Pps" in sample and "gamma2Pps" in sample:
                g1, g2 = float(sample["gamma1Pps"]), float(sample["gamma2Pps"])
            else:
                tc = tc_map[tid]
                g1, g2 = float(tc["gamma1"]), float(tc["gamma2"])
            rho_map[tid] = float(solve_jackson_mm1(g1, g2)["rhoMax"])  # type: ignore[arg-type]

        vsplit_idx: Optional[float] = None
        for idx, tid in enumerate(test_ids):
            if rho_map[tid] >= 1.0:
                if idx > 0:
                    vsplit_idx = idx - 0.5
                break

        first_rho = rho_map[test_ids[0]]
        last_rho = rho_map[test_ids[-1]]
        width, height = 1360, 590
        mt, mb = 88, 92
        ph = height - mt - mb
        n = len(test_ids)
        panels = [
            dict(ml=76, pw=550, title="A. Độ trễ đầu-cuối trung bình (ms)", ylabel="Độ trễ trung bình (ms)", key="meanDelayFlowMonMs", step=1.0),
            dict(ml=756, pw=550, title="B. Tỉ lệ mất gói (%)", ylabel="Tỉ lệ mất gói (%)", key="lossPercent", step=5.0),
        ]
        curve_specs = [
            dict(id="droptail", label=f"DropTail (K={queue_cap}p)", color="#2563eb", width=2.6, dash="6,3", marker="circle"),
            dict(id="relaxed", label="RED lỏng (10/18, 0.05)", color="#d97706", width=2.5, dash="", marker="diamond"),
            dict(id="standard", label="RED chuẩn (5/15, 0.1)", color="#059669", width=2.7, dash="", marker="square"),
            dict(id="aggressive", label="RED gắt (2/10, 0.2)", color="#dc2626", width=2.7, dash="", marker="triangle"),
        ]

        parts: List[str] = [
            f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">',
            "<style>",
            "  text { font-family: 'DejaVu Sans', 'Liberation Sans', Arial, sans-serif; fill: #1e293b; }",
            "  .title { font-size: 20px; font-weight: 700; }",
            "  .subtitle { font-size: 12.5px; fill: #475569; }",
            "  .panel-title { font-size: 14.5px; font-weight: 700; fill: #0f172a; }",
            "  .axis-label { font-size: 12.5px; font-weight: 600; fill: #0f172a; }",
            "  .tick { font-size: 10.5px; fill: #334155; font-weight: 600; }",
            "  .tick-sub { font-size: 9.5px; fill: #64748b; }",
            "  .legend { font-size: 11.2px; fill: #1e293b; }",
            "  .split-label { font-size: 10px; font-weight: 600; fill: #b91c1c; }",
            "</style>",
            f'<rect width="{width}" height="{height}" fill="#ffffff"/>',
            f'<text x="76" y="34" class="title">Khảo sát tham số ngưỡng RED (min_th / max_th / max_p) theo tải tại K = {queue_cap}p</text>',
            f'<text x="76" y="56" class="subtitle">So sánh 3 bộ ngưỡng RED (gắt / chuẩn / lỏng) với DropTail qua dải tải {xml_escape(test_ids[0])}–{xml_escape(test_ids[-1])} (ρ₅ = {first_rho:.2f} → {last_rho:.2f})</text>',
        ]

        for panel in panels:
            ml, pw, key, step = int(panel["ml"]), int(panel["pw"]), str(panel["key"]), float(panel["step"])
            all_y = [float(r[key]) for r in red_rows]
            ymax = max(step * 4, math.ceil((max(all_y) * 1.18) / step) * step)
            yticks = nice_ticks(0.0, ymax, 6)

            def sx(idx: float) -> float:
                return ml + ((idx + 0.5) / max(1, n)) * pw

            def sy(y: float) -> float:
                return mt + ph - (y / ymax) * ph

            parts.append(f'<text x="{ml}" y="{mt - 10}" class="panel-title">{xml_escape(str(panel["title"]))}</text>')
            parts.append(f'<rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1.2"/>')

            if vsplit_idx is not None:
                vx = sx(vsplit_idx)
                parts.append(f'<rect x="{vx:.2f}" y="{mt}" width="{ml + pw - vx:.2f}" height="{ph}" fill="#fef2f2" fill-opacity="0.55"/>')

            for idx, tid in enumerate(test_ids):
                px = sx(idx)
                parts.append(f'<line x1="{px:.2f}" y1="{mt}" x2="{px:.2f}" y2="{mt + ph}" stroke="#e2e8f0" stroke-width="1"/>')
                parts.append(f'<text x="{px:.2f}" y="{mt + ph + 18}" text-anchor="middle" class="tick">{xml_escape(tid)}</text>')
                parts.append(f'<text x="{px:.2f}" y="{mt + ph + 32}" text-anchor="middle" class="tick-sub">ρ₅={rho_map[tid]:.2f}</text>')

            for y in yticks:
                py = sy(y)
                parts.append(f'<line x1="{ml}" y1="{py:.2f}" x2="{ml + pw}" y2="{py:.2f}" stroke="#e2e8f0" stroke-width="1"/>')
                parts.append(f'<text x="{ml - 8}" y="{py + 4:.2f}" text-anchor="end" class="tick">{format_tick(y)}</text>')

            if vsplit_idx is not None:
                vx = sx(vsplit_idx)
                parts.append(f'<line x1="{vx:.2f}" y1="{mt}" x2="{vx:.2f}" y2="{mt + ph}" stroke="#dc2626" stroke-width="1.5" stroke-dasharray="6,4"/>')
                parts.append(f'<text x="{vx + 6:.2f}" y="{mt + 16}" class="split-label">Quá tải (ρ₅ &gt; 1)</text>')

            for s in curve_specs:
                cid = str(s["id"])
                pts = [
                    (float(idx), float(lookup[(tid, cid)][key]))
                    for idx, tid in enumerate(test_ids)
                    if (tid, cid) in lookup
                ]
                if not pts:
                    continue
                color = str(s["color"])
                dash = str(s["dash"])
                dash_attr = f' stroke-dasharray="{dash}"' if dash else ""
                d = " ".join(f"{'M' if i == 0 else 'L'} {sx(x):.2f} {sy(y):.2f}" for i, (x, y) in enumerate(pts))
                parts.append(f'<path d="{d}" fill="none" stroke="{color}" stroke-width="{s["width"]}"{dash_attr}/>')
                for x, y in pts:
                    px, py = sx(x), sy(y)
                    if s["marker"] == "circle":
                        parts.append(f'<circle cx="{px:.2f}" cy="{py:.2f}" r="4.4" fill="{color}" stroke="#fff" stroke-width="1.2"/>')
                    elif s["marker"] == "square":
                        parts.append(f'<rect x="{px-4.2:.2f}" y="{py-4.2:.2f}" width="8.4" height="8.4" fill="{color}" stroke="#fff" stroke-width="1.2"/>')
                    elif s["marker"] == "triangle":
                        parts.append(f'<polygon points="{px:.2f},{py-5.3:.2f} {px+5.3:.2f},{py+4.2:.2f} {px-5.3:.2f},{py+4.2:.2f}" fill="{color}" stroke="#fff" stroke-width="1"/>')
                    else:
                        parts.append(f'<polygon points="{px:.2f},{py-5.3:.2f} {px+5.3:.2f},{py:.2f} {px:.2f},{py+5.3:.2f} {px-5.3:.2f},{py:.2f}" fill="{color}" stroke="#fff" stroke-width="1"/>')

            parts.append(f'<rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="none" stroke="#475569" stroke-width="1.3"/>')
            parts.append(f'<text x="{ml + pw / 2:.2f}" y="{height - 18}" text-anchor="middle" class="axis-label">Mức tải (hệ số sử dụng nút cổ chai ρ₅)</text>')
            parts.append(f'<text x="{ml - 50}" y="{mt + ph / 2:.2f}" text-anchor="middle" transform="rotate(-90 {ml - 50} {mt + ph / 2:.2f})" class="axis-label">{xml_escape(str(panel["ylabel"]))}</text>')

            lx, ly, lw, lh = ml + 12, mt + 12, 210, 108
            parts.append(f'<rect x="{lx}" y="{ly}" width="{lw}" height="{lh}" rx="6" fill="#ffffff" fill-opacity="0.93" stroke="#cbd5e1" stroke-width="1.1"/>')
            for idx, s in enumerate(curve_specs):
                cy = ly + 20 + idx * 22
                color = str(s["color"])
                dash = str(s["dash"])
                dash_attr = f' stroke-dasharray="{dash}"' if dash else ""
                parts.append(f'<line x1="{lx+10}" y1="{cy}" x2="{lx+38}" y2="{cy}" stroke="{color}" stroke-width="2.5"{dash_attr}/>')
                mx = lx + 24
                if s["marker"] == "circle":
                    parts.append(f'<circle cx="{mx:.2f}" cy="{cy:.2f}" r="3.8" fill="{color}" stroke="#fff" stroke-width="1.0"/>')
                elif s["marker"] == "square":
                    parts.append(f'<rect x="{mx-3.6:.2f}" y="{cy-3.6:.2f}" width="7.2" height="7.2" fill="{color}" stroke="#fff" stroke-width="1.0"/>')
                elif s["marker"] == "triangle":
                    parts.append(f'<polygon points="{mx:.2f},{cy-4.6:.2f} {mx+4.6:.2f},{cy+3.5:.2f} {mx-4.6:.2f},{cy+3.5:.2f}" fill="{color}" stroke="#fff" stroke-width="0.9"/>')
                else:
                    parts.append(f'<polygon points="{mx:.2f},{cy-4.6:.2f} {mx+4.6:.2f},{cy:.2f} {mx:.2f},{cy+4.6:.2f} {mx-4.6:.2f},{cy:.2f}" fill="{color}" stroke="#fff" stroke-width="0.9"/>')
                parts.append(f'<text x="{lx+46}" y="{cy+4}" class="legend">{xml_escape(str(s["label"]))}</text>')

        parts.append("</svg>")
        svg_path.parent.mkdir(parents=True, exist_ok=True)
        svg_path.write_text("\n".join(parts), encoding="utf-8")
        render_svg_to_png(svg_path)
        return

    width, height = 1360, 570
    mt, mb = 88, 92
    ph = height - mt - mb
    panels = [
        dict(ml=78, pw=548, title="A. Độ trễ đầu-cuối trung bình (ms)", ylabel="Độ trễ trung bình (ms)", key="meanDelayFlowMonMs", step=2.0),
        dict(ml=756, pw=548, title="B. Tỉ lệ mất gói (%)", ylabel="Tỉ lệ mất gói (%)", key="lossPercent", step=5.0),
    ]
    t_colors = ["#0ea5e9", "#dc2626"]
    t_labels = {
        "TC6": "TC6 (ρ₅ = 0.95 — Cận bão hòa)",
        "TC8": "TC8 (ρ₅ = 1.26 — Quá tải cao)",
    }

    parts = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">',
        "<style>",
        "  text { font-family: 'DejaVu Sans', 'Liberation Sans', Arial, sans-serif; fill: #1e293b; }",
        "  .title { font-size: 20px; font-weight: 700; }",
        "  .subtitle { font-size: 12.5px; fill: #475569; }",
        "  .panel-title { font-size: 14.5px; font-weight: 700; fill: #0f172a; }",
        "  .axis-label { font-size: 12.5px; font-weight: 600; fill: #0f172a; }",
        "  .tick { font-size: 10.5px; fill: #334155; font-weight: 600; }",
        "  .tick-sub { font-size: 9.5px; fill: #64748b; }",
        "  .legend { font-size: 11.5px; fill: #1e293b; }",
        "  .val-label { font-size: 9.5px; font-weight: 700; fill: #1e293b; }",
        "</style>",
        f'<rect width="{width}" height="{height}" fill="#ffffff"/>',
        f'<text x="78" y="34" class="title">Khảo sát tham số ngưỡng RED (min_th / max_th / max_p) tại K = {queue_cap}p</text>',
        '<text x="78" y="56" class="subtitle">Cấu hình chuẩn (5/15, 0.1) cân bằng giữa độ trễ thấp và tỉ lệ mất gói ổn định so với RED gắt (2/10) và lỏng (10/18)</text>',
    ]

    for panel in panels:
        ml, pw, key, step = int(panel["ml"]), int(panel["pw"]), str(panel["key"]), float(panel["step"])
        all_y = [float(r[key]) for r in red_rows]
        ymax = max(step * 4, math.ceil((max(all_y) * 1.28) / step) * step)
        yticks = nice_ticks(0.0, ymax, 6)

        def sy(y: float) -> float:
            return mt + ph - (y / ymax) * ph

        parts.append(f'<text x="{ml}" y="{mt - 10}" class="panel-title">{xml_escape(str(panel["title"]))}</text>')
        parts.append(f'<rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1.2"/>')

        for y in yticks:
            py = sy(y)
            parts.append(f'<line x1="{ml}" y1="{py:.2f}" x2="{ml + pw}" y2="{py:.2f}" stroke="#e2e8f0" stroke-width="1"/>')
            parts.append(f'<text x="{ml - 8}" y="{py + 4:.2f}" text-anchor="end" class="tick">{format_tick(y)}</text>')

        group_w = pw / len(cat_ids)
        bar_w = min(44.0, (group_w * 0.68) / max(1, len(test_ids)))
        for c_idx, (cid, lbl1, lbl2) in enumerate(categories):
            cx = ml + (c_idx + 0.5) * group_w
            total_bw = bar_w * len(test_ids) + (len(test_ids) - 1) * 6.0
            start_x = cx - total_bw / 2.0
            for t_idx, tid in enumerate(test_ids):
                row = lookup.get((tid, cid))
                if not row:
                    continue
                val = float(row[key])
                bx = start_x + t_idx * (bar_w + 6.0)
                by = sy(val)
                bh = max(0.0, mt + ph - by)
                color = t_colors[t_idx % len(t_colors)]
                parts.append(f'<rect x="{bx:.2f}" y="{by:.2f}" width="{bar_w:.2f}" height="{bh:.2f}" rx="2" fill="{color}" fill-opacity="0.88"/>')
                parts.append(f'<text x="{bx + bar_w / 2:.2f}" y="{by - 5:.2f}" text-anchor="middle" class="val-label">{val:.2f}</text>')
            parts.append(f'<text x="{cx:.2f}" y="{mt + ph + 19}" text-anchor="middle" class="tick">{xml_escape(lbl1)}</text>')
            parts.append(f'<text x="{cx:.2f}" y="{mt + ph + 33}" text-anchor="middle" class="tick-sub">{xml_escape(lbl2)}</text>')

        parts.append(f'<rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="none" stroke="#475569" stroke-width="1.3"/>')
        parts.append(f'<text x="{ml + pw / 2:.2f}" y="{height - 18}" text-anchor="middle" class="axis-label">Cấu hình hàng đợi</text>')
        parts.append(f'<text x="{ml - 52}" y="{mt + ph / 2:.2f}" text-anchor="middle" transform="rotate(-90 {ml - 52} {mt + ph / 2:.2f})" class="axis-label">{xml_escape(str(panel["ylabel"]))}</text>')

        lx, ly, lw, lh = ml + 12, mt + 10, 255, 58
        parts.append(f'<rect x="{lx}" y="{ly}" width="{lw}" height="{lh}" rx="6" fill="#ffffff" fill-opacity="0.93" stroke="#cbd5e1" stroke-width="1.1"/>')
        for t_idx, tid in enumerate(test_ids):
            cy = ly + 20 + t_idx * 22
            color = t_colors[t_idx % len(t_colors)]
            parts.append(f'<rect x="{lx + 10}" y="{cy - 7}" width="18" height="12" rx="2" fill="{color}" fill-opacity="0.88"/>')
            parts.append(f'<text x="{lx + 36}" y="{cy + 4}" class="legend">{xml_escape(t_labels.get(tid, tid))}</text>')

    parts.append("</svg>")
    svg_path.parent.mkdir(parents=True, exist_ok=True)
    svg_path.write_text("\n".join(parts), encoding="utf-8")
    render_svg_to_png(svg_path)


def generate_all_plots(
    plots_dir: Path,
    test_cases: List[Dict[str, object]],
    sweep_rows: List[Dict[str, object]],
    per_router_rows: List[Dict[str, object]],
    per_source_rows: List[Dict[str, object]],
    queue_cap: int,
    red_min_th: float,
    red_max_th: float,
    red_max_p: float,
) -> None:
    id_to_idx = {str(tc["id"]): idx for idx, tc in enumerate(test_cases)}
    x_labels = [(str(tc["id"]), f'{tc["gamma1"]}/{tc["gamma2"]}') for tc in test_cases]

    # Find first unstable test case index (rho_R5 >= 1)
    first_overload = None
    for idx, tc in enumerate(test_cases):
        th = solve_jackson_mm1(float(tc["gamma1"]), float(tc["gamma2"]))
        if not th["stable"]:
            first_overload = idx - 0.5
            break

    def by_mode(mode: str, key: str) -> List[Tuple[float, float]]:
        pts = []
        for r in sweep_rows:
            if r["queueMode"] == mode:
                val = float(r[key])
                if val >= 0:
                    pts.append((float(id_to_idx[str(r["testId"])]), val))
        return sorted(pts)

    theory_delay_pts: List[Tuple[float, float]] = []
    theory_loss_pts: List[Tuple[float, float]] = []
    offered_pts: List[Tuple[float, float]] = []
    for idx, tc in enumerate(test_cases):
        th = solve_jackson_mm1(float(tc["gamma1"]), float(tc["gamma2"]))
        offered_pts.append((float(idx), float(th["offeredMbps"])))
        if th["stable"]:
            theory_delay_pts.append((float(idx), float(th["meanDelayMs"])))
            theory_loss_pts.append((float(idx), 0.0))

    # 1. Mean Delay across TC1..TC9
    dt_delay = by_mode("droptail", "meanDelayFlowMonMs")
    red_delay = by_mode("red", "meanDelayFlowMonMs")
    mm1_delay = by_mode("mm1", "meanDelayFlowMonMs")
    max_d = max([y for _, y in dt_delay + red_delay + mm1_delay + theory_delay_pts])
    delay_ymax = max(10.0, math.ceil((max_d * 1.2) / 2.0) * 2.0)

    write_categorical_svg_chart(
        plots_dir / "01_mean_delay.svg",
        title="So sánh Độ trễ trung bình toàn mạng qua 9 bài test (γ₁, γ₂ tăng dần)",
        subtitle=(
            f"Mạng 6 router (1/2/3 nhánh) | Lý thuyết M/M/1 (K=∞) vs. DropTail (K={queue_cap}p) "
            f"vs. RED ({int(red_min_th)}/{int(red_max_th)}, max_p={red_max_p})"
        ),
        xlabel="Bài test — Tốc độ phát của 2 nguồn PC1 / PC2: γ₁ / γ₂ (gói/giây)",
        ylabel="Độ trễ trung bình đầu-cuối (ms)",
        x_labels=x_labels,
        ylim=(0.0, delay_ymax),
        vsplit_idx=first_overload,
        vsplit_label="Vùng quá tải (ρ_R5 > 1, M/M/1 → ∞)",
        series=[
            dict(label="Lý thuyết M/M/1 + Prop. (K = ∞, ổn định)", points=theory_delay_pts, color="#dc2626", width=2.7, dash="7,4", marker="diamond", markerSize=4.6),
            dict(label="Kiểm chứng NS-3 M/M/1 (ρ_R5 < 1)", points=mm1_delay, color="#7c3aed", scatterOnly=True, marker="diamond", markerSize=5.8),
            dict(label=f"Mô phỏng DropTail (FifoQueueDisc, K = {queue_cap}p)", points=dt_delay, color="#2563eb", width=2.9, marker="circle", markerSize=5.0),
            dict(label=f"Mô phỏng RED (min_th={int(red_min_th)}, max_th={int(red_max_th)}, K={queue_cap}p)", points=red_delay, color="#059669", width=2.9, marker="square", markerSize=4.8),
        ],
        legend_pos="top-left",
    )

    # 2. Packet Loss Ratio across TC1..TC9
    dt_loss = by_mode("droptail", "lossPercent")
    red_loss = by_mode("red", "lossPercent")
    max_l = max(y for _, y in dt_loss + red_loss)
    loss_ymax = max(25.0, math.ceil((max_l * 1.2) / 5.0) * 5.0)

    write_categorical_svg_chart(
        plots_dir / "02_packet_loss.svg",
        title="So sánh Tỉ lệ mất gói (Packet Loss Ratio) qua 9 bài test (γ₁, γ₂ tăng dần)",
        subtitle=(
            f"M/M/1 không mất gói (0%); RED chủ động hủy sớm từ TC5–TC6 (ρ_R5 ≈ 0.87–0.95); "
            f"cả DropTail và RED cùng rớt mạnh khi quá tải UDP (TC7–TC9)"
        ),
        xlabel="Bài test — Tốc độ phát của 2 nguồn PC1 / PC2: γ₁ / γ₂ (gói/giây)",
        ylabel="Tỉ lệ mất gói (%)",
        x_labels=x_labels,
        ylim=(0.0, loss_ymax),
        vsplit_idx=first_overload,
        vsplit_label="Vùng quá tải (ρ_R5 > 1)",
        series=[
            dict(label="Lý thuyết M/M/1 (P_loss = 0%)", points=theory_loss_pts, color="#dc2626", width=2.6, dash="7,4", marker="none"),
            dict(label=f"Mô phỏng DropTail (K = {queue_cap}p)", points=dt_loss, color="#2563eb", width=2.9, marker="circle", markerSize=5.0),
            dict(label=f"Mô phỏng RED (min_th={int(red_min_th)}, max_th={int(red_max_th)}, max_p={red_max_p})", points=red_loss, color="#059669", width=2.9, marker="square", markerSize=4.8),
        ],
        legend_pos="top-left",
    )

    # 3. Goodput across TC1..TC9
    dt_gp = by_mode("droptail", "goodputMbps")
    red_gp = by_mode("red", "goodputMbps")
    gp_ymax = math.ceil((max(y for _, y in offered_pts) * 1.1) / 5.0) * 5.0

    write_categorical_svg_chart(
        plots_dir / "03_goodput.svg",
        title="So sánh Thông lượng hữu ích (Goodput) qua 9 bài test (γ₁, γ₂ tăng dần)",
        subtitle="Lưu lượng payload UDP nhận được tại Cloud Server (Mbps) — DropTail và RED đạt Goodput tương đương",
        xlabel="Bài test — Tốc độ phát của 2 nguồn PC1 / PC2: γ₁ / γ₂ (gói/giây)",
        ylabel="Thông lượng hữu ích — Goodput (Mbps)",
        x_labels=x_labels,
        ylim=(0.0, gp_ymax),
        vsplit_idx=first_overload,
        vsplit_label="Nút cổ chai R5 bão hòa (ρ_R5 > 1)",
        series=[
            dict(label="Tổng tải phát lý tưởng (Offered Load, P_loss = 0)", points=offered_pts, color="#dc2626", width=2.5, dash="7,4", marker="none"),
            dict(label=f"Mô phỏng DropTail (K = {queue_cap}p)", points=dt_gp, color="#2563eb", width=2.9, marker="circle", markerSize=5.0),
            dict(label=f"Mô phỏng RED (min_th={int(red_min_th)}, max_th={int(red_max_th)})", points=red_gp, color="#059669", width=2.9, marker="square", markerSize=4.8),
        ],
        legend_pos="top-left",
    )

    # 4. Bottleneck Queue Length (R5 & R3) across TC1..TC9
    def router_pts(mode: str, qname: str) -> List[Tuple[float, float]]:
        pts = [
            (float(id_to_idx[str(r["testId"])]), float(r["lqMeas"]))
            for r in per_router_rows
            if r["queueMode"] == mode and r["queue"] == qname
        ]
        return sorted(pts)

    write_categorical_svg_chart(
        plots_dir / "04_bottleneck_queues.svg",
        title="Chiều dài hàng đợi trung bình L_q tại nút cổ chai R5 (& R3) qua 9 bài test",
        subtitle=(
            f"DropTail để hàng đợi R5 (20 Mbps MW) đầy sát trần K={queue_cap} gói; "
            f"RED ghìm hàng đợi trung bình dưới max_th={int(red_max_th)} gói"
        ),
        xlabel="Bài test — Tốc độ phát của 2 nguồn PC1 / PC2: γ₁ / γ₂ (gói/giây)",
        ylabel="Số gói chờ trung bình trong hàng đợi L_q (gói)",
        x_labels=x_labels,
        ylim=(0.0, float(queue_cap) + 4.0),
        vsplit_idx=first_overload,
        hlines=[
            dict(y=float(queue_cap), color="#dc2626", dash="4,4", label=f"K = {queue_cap} gói (trần đệm)", align="right"),
            dict(y=red_max_th, color="#d97706", dash="4,4", label=f"max_th = {int(red_max_th)} gói", align="left"),
            dict(y=red_min_th, color="#059669", dash="4,4", label=f"min_th = {int(red_min_th)} gói", align="left"),
        ],
        series=[
            dict(label="DropTail — R5 (20 Mbps MW, cổ chai 1)", points=router_pts("droptail", "R5"), color="#1d4ed8", width=2.9, marker="circle"),
            dict(label="DropTail — R3 (20 Mbps MW, nhánh 2)", points=router_pts("droptail", "R3"), color="#60a5fa", width=2.4, dash="6,3", marker="triangle"),
            dict(label="RED — R5 (20 Mbps MW, cổ chai 1)", points=router_pts("red", "R5"), color="#047857", width=2.9, marker="square"),
            dict(label="RED — R3 (20 Mbps MW, nhánh 2)", points=router_pts("red", "R3"), color="#34d399", width=2.4, dash="6,3", marker="diamond"),
        ],
        legend_pos="top-left",
    )

    # 5. Per-Source PC1 vs PC2 comparison (Delay & Loss)
    write_pc1_vs_pc2_chart(plots_dir / "05_pc1_vs_pc2.svg", test_cases, per_source_rows, first_overload)


def write_markdown_summary(
    out_md: Path,
    test_cases: List[Dict[str, object]],
    sweep_rows: List[Dict[str, object]],
    per_source_rows: List[Dict[str, object]],
    per_router_rows: List[Dict[str, object]],
    buffer_rows: Optional[List[Dict[str, object]]] = None,
    red_rows: Optional[List[Dict[str, object]]] = None,
) -> None:
    by_key = {(str(r["testId"]), str(r["queueMode"])): r for r in sweep_rows}
    src_key = {(str(r["testId"]), str(r["queueMode"]), int(r["sourceId"])): r for r in per_source_rows}
    r5_key = {(str(r["testId"]), str(r["queueMode"])): r for r in per_router_rows if r["queue"] == "R5"}

    lines = [
        "# Tổng hợp kết quả mô phỏng 9 bài test (γ₁, γ₂ khác nhau và tăng dần)",
        "",
        "## 1. Cấu hình các bài test",
        "",
        "| Bài test | γ₁ — PC1 (pps) | γ₂ — PC2 (pps) | Tổng γ₁+γ₂ (pps) | Tải phát (Mbps) | λ₅ nút cổ chai (pps) | ρ₅ lý thuyết | Trạng thái M/M/1 | Đặc điểm kịch bản |",
        "|---|---:|---:|---:|---:|---:|---:|:---:|---|",
    ]
    for tc in test_cases:
        th = solve_jackson_mm1(float(tc["gamma1"]), float(tc["gamma2"]))
        lam5 = 0.35 * float(tc["gamma1"]) + 0.85 * float(tc["gamma2"])
        st = "Ổn định" if th["stable"] else "Quá tải"
        lines.append(
            f'| **{tc["id"]}** | {tc["gamma1"]} | {tc["gamma2"]} | {int(th["gammaTotalPps"])} | '
            f'{float(th["offeredMbps"]):.2f} | {lam5:.0f} | {float(th["rhoR5"]):.3f} | {st} | {tc["profile"]} |'
        )

    lines += [
        "",
        "## 2. Bảng so sánh toàn mạng: M/M/1 vs. DropTail vs. RED",
        "",
        "| Test | (γ₁, γ₂) | ρ₅ | T_MM1 LT (ms) | T_MM1 NS-3 (ms) | T_DropTail (ms) | T_RED (ms) | Loss DT (%) | Loss RED (%) | Goodput DT / RED (Mbps) | Lq R5 (DT / RED) |",
        "|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|",
    ]
    for tc in test_cases:
        tid = str(tc["id"])
        th = solve_jackson_mm1(float(tc["gamma1"]), float(tc["gamma2"]))
        dt = by_key[(tid, "droptail")]
        rd = by_key[(tid, "red")]
        m1 = by_key.get((tid, "mm1"))
        t_th = f'{float(th["meanDelayMs"]):.2f}' if th["stable"] else "∞"
        t_m1 = f'{float(m1["meanDelayFlowMonMs"]):.2f}' if m1 else "—"
        lq_dt = float(r5_key[(tid, "droptail")]["lqMeas"])
        lq_rd = float(r5_key[(tid, "red")]["lqMeas"])
        lines.append(
            f'| **{tid}** | ({tc["gamma1"]}, {tc["gamma2"]}) | {float(th["rhoR5"]):.2f} | '
            f'{t_th} | {t_m1} | {float(dt["meanDelayFlowMonMs"]):.2f} | {float(rd["meanDelayFlowMonMs"]):.2f} | '
            f'{float(dt["lossPercent"]):.2f} | {float(rd["lossPercent"]):.2f} | '
            f'{float(dt["goodputMbps"]):.2f} / {float(rd["goodputMbps"]):.2f} | {lq_dt:.2f} / {lq_rd:.2f} |'
        )

    lines += [
        "",
        "## 3. So sánh riêng 2 nguồn PC1 (γ₁) và PC2 (γ₂) — DropTail vs. RED",
        "",
        "| Test | (γ₁, γ₂) | Delay PC1 DT / RED (ms) | Delay PC2 DT / RED (ms) | Loss PC1 DT / RED (%) | Loss PC2 DT / RED (%) |",
        "|---|---|---:|---:|---:|---:|",
    ]
    for tc in test_cases:
        tid = str(tc["id"])
        d1, d2 = src_key[(tid, "droptail", 1)], src_key[(tid, "droptail", 2)]
        r1, r2 = src_key[(tid, "red", 1)], src_key[(tid, "red", 2)]
        lines.append(
            f'| **{tid}** | ({tc["gamma1"]}, {tc["gamma2"]}) | '
            f'{float(d1["meanDelayMs"]):.2f} / {float(r1["meanDelayMs"]):.2f} | '
            f'{float(d2["meanDelayMs"]):.2f} / {float(r2["meanDelayMs"]):.2f} | '
            f'{float(d1["lossPercent"]):.2f} / {float(r1["lossPercent"]):.2f} | '
            f'{float(d2["lossPercent"]):.2f} / {float(r2["lossPercent"]):.2f} |'
        )

    if buffer_rows:
        buf_key = {(int(float(r["queueCap"])), str(r["queueMode"])): r for r in buffer_rows}
        caps = sorted({int(float(r["queueCap"])) for r in buffer_rows})
        lines += [
            "",
            "## 4. Khảo sát dung lượng bộ đệm K (Bufferbloat — TC8)",
            "",
            "| K (gói) | Delay DT / RED (ms) | Loss DT / RED (%) | Goodput DT / RED (Mbps) | Lq R5 DT / RED |",
            "|---:|---:|---:|---:|---:|",
        ]
        for cap in caps:
            dt_b, rd_b = buf_key[(cap, "droptail")], buf_key[(cap, "red")]
            lines.append(
                f'| **{cap}** | {float(dt_b["meanDelayFlowMonMs"]):.2f} / {float(rd_b["meanDelayFlowMonMs"]):.2f} | '
                f'{float(dt_b["lossPercent"]):.2f} / {float(rd_b["lossPercent"]):.2f} | '
                f'{float(dt_b["goodputMbps"]):.2f} / {float(rd_b["goodputMbps"]):.2f} | '
                f'{float(dt_b["r5LqMeas"]):.2f} / {float(rd_b["r5LqMeas"]):.2f} |'
            )

    if red_rows:
        red_tids: List[str] = []
        for r in red_rows:
            tid = str(r["testId"])
            if tid not in red_tids:
                red_tids.append(tid)
        qcap = int(float(red_rows[0]["queueCap"]))
        tid_range = f"{red_tids[0]}–{red_tids[-1]}" if len(red_tids) > 2 else " & ".join(red_tids)
        lines += [
            "",
            f"## 5. Khảo sát ngưỡng RED ({tid_range}, K = {qcap}p)",
            "",
            "| Bài test | Cấu hình | Delay (ms) | Loss (%) | Goodput (Mbps) | Lq R5 | Early / Overflow Drops R5 |",
            "|---|---|---:|---:|---:|---:|---:|",
        ]
        for r in red_rows:
            lines.append(
                f'| **{r["testId"]}** | {r["profileLabel"]} | {float(r["meanDelayFlowMonMs"]):.2f} | '
                f'{float(r["lossPercent"]):.2f} | {float(r["goodputMbps"]):.2f} | '
                f'{float(r["r5LqMeas"]):.2f} | {float(r["r5EarlyDrops"]):.0f} / {float(r["r5OverflowDrops"]):.0f} |'
            )

    out_md.write_text("\n".join(lines) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--config",
        type=Path,
        default=Path("test-cases.json"),
        help="JSON configuration file defining (gamma1, gamma2) test cases",
    )
    parser.add_argument(
        "--binary",
        type=Path,
        default=Path("~/ns3/ns-3.47/build/scratch/multipath-queue/ns3.47-multipath-queue-default"),
        help="Path to compiled NS-3 multipath-queue binary",
    )
    parser.add_argument("--outDir", type=Path, default=Path("results"), help="Output directory")
    parser.add_argument("--seeds", type=int, default=0, help="Override RNG seeds count from config")
    parser.add_argument("--duration", type=float, default=0.0, help="Override duration from config")
    parser.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1), help="Parallel NS-3 workers")
    parser.add_argument("--plotsOnly", action="store_true", help="Regenerate plots from existing CSVs")
    parser.add_argument("--redSweepOnly", action="store_true", help="Reuse existing main/buffer CSVs and run only RED threshold sensitivity simulations")
    args = parser.parse_args()

    cfg = json.loads(args.config.read_text(encoding="utf-8"))
    sim_cfg = cfg["simulation"]
    q_cfg = cfg["queue"]
    test_cases: List[Dict[str, object]] = cfg["testCases"]

    duration = args.duration if args.duration > 0 else float(sim_cfg["duration"])
    drain_time = float(sim_cfg["drainTime"])
    warmup = float(sim_cfg["warmup"])
    seeds = args.seeds if args.seeds > 0 else int(sim_cfg["seeds"])

    queue_size = str(q_cfg["queueSize"])
    queue_cap = int(queue_size.rstrip("p"))
    red_min_th = float(q_cfg["redMinTh"])
    red_max_th = float(q_cfg["redMaxTh"])
    red_max_p = float(q_cfg["redMaxP"])
    red_qw = float(q_cfg["redQw"])

    out_dir = args.outDir.resolve()
    plots_dir = out_dir / "plots"
    out_dir.mkdir(parents=True, exist_ok=True)
    plots_dir.mkdir(parents=True, exist_ok=True)

    # ---- Step 1: Analytical M/M/1 tables for all (gamma1, gamma2) test cases ----
    theory_sweep_rows = []
    theory_router_rows = []
    for tc in test_cases:
        g1, g2 = float(tc["gamma1"]), float(tc["gamma2"])
        res = solve_jackson_mm1(g1, g2)
        theory_sweep_rows.append(
            dict(
                testId=tc["id"],
                profile=tc["profile"],
                gamma1Pps=g1,
                gamma2Pps=g2,
                gammaTotalPps=g1 + g2,
                offeredMbps=res["offeredMbps"],
                rhoMax=res["rhoMax"],
                stable=1 if res["stable"] else 0,
                totalLq=res["totalLq"] if res["stable"] else -1.0,
                totalN=res["totalN"] if res["stable"] else -1.0,
                meanQueueDelayMs=res["meanQueueDelayMs"] if res["stable"] else -1.0,
                meanDelayMs=res["meanDelayMs"] if res["stable"] else -1.0,
                lossPercent=0.0,
                goodputMbps=res["goodputMbps"],
            )
        )
        for rr in res["routers"]:  # type: ignore[union-attr]
            theory_router_rows.append(
                dict(
                    testId=tc["id"],
                    gamma1Pps=g1,
                    gamma2Pps=g2,
                    gammaTotalPps=g1 + g2,
                    queue=rr["queue"],
                    rateMbps=rr["rateMbps"],
                    lambdaPps=rr["lambdaPps"],
                    muPps=rr["muPps"],
                    rho=rr["rho"],
                    N=rr["N"] if math.isfinite(rr["N"]) else -1.0,
                    Lq=rr["Lq"] if math.isfinite(rr["Lq"]) else -1.0,
                    WqMs=rr["WqMs"] if math.isfinite(rr["WqMs"]) else -1.0,
                    TMs=rr["TMs"] if math.isfinite(rr["TMs"]) else -1.0,
                )
            )

    with (out_dir / "theory-mm1-sweep.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(theory_sweep_rows[0].keys()))
        w.writeheader()
        w.writerows(theory_sweep_rows)

    with (out_dir / "theory-mm1-per-router.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(theory_router_rows[0].keys()))
        w.writeheader()
        w.writerows(theory_router_rows)

    sweep_csv = out_dir / "sweep-results.csv"
    per_router_csv = out_dir / "sweep-per-router.csv"
    per_source_csv = out_dir / "sweep-per-source.csv"
    buffer_csv = out_dir / "sensitivity-buffer-k.csv"
    red_csv = out_dir / "sensitivity-red-thresholds.csv"
    sens_cfg: Dict[str, object] = cfg.get("sensitivity", {})
    buffer_rows: List[Dict[str, object]] = []
    red_rows: List[Dict[str, object]] = []

    if args.plotsOnly:
        with sweep_csv.open() as f:
            sweep_rows = list(csv.DictReader(f))
        with per_router_csv.open() as f:
            per_router_rows = list(csv.DictReader(f))
        with per_source_csv.open() as f:
            per_source_rows = list(csv.DictReader(f))
        if buffer_csv.exists():
            with buffer_csv.open() as f:
                buffer_rows = list(csv.DictReader(f))
        if red_csv.exists():
            with red_csv.open() as f:
                red_rows = list(csv.DictReader(f))
    else:
        binary = args.binary.expanduser().resolve()
        if not binary.exists():
            print(f"ERROR: NS-3 binary not found at {binary}", file=sys.stderr)
            return 1
        env = dict(os.environ)
        lib_dir = next((p / "lib" for p in binary.parents if (p / "lib").is_dir()), binary.parent.parent / "lib")
        env["LD_LIBRARY_PATH"] = str(lib_dir) + ":" + env.get("LD_LIBRARY_PATH", "")
        jobs = max(1, args.jobs)

        if args.redSweepOnly:
            with sweep_csv.open() as f:
                sweep_rows = list(csv.DictReader(f))
            with per_router_csv.open() as f:
                per_router_rows = list(csv.DictReader(f))
            with per_source_csv.open() as f:
                per_source_rows = list(csv.DictReader(f))
            if buffer_csv.exists():
                with buffer_csv.open() as f:
                    buffer_rows = list(csv.DictReader(f))
        else:
            net_float_keys = [
                "offeredMbps",
                "rhoMaxTheory",
                "txPackets",
                "rxPackets",
                "lostPackets",
                "lossPercent",
                "goodputPps",
                "goodputMbps",
                "meanDelayFlowMonMs",
                "meanDelayLittleMs",
                "meanDelayMM1TheoryMs",
                "totalNTheory",
                "totalNMeas",
                "windowQueueDrops",
                "windowEarlyDrops",
                "windowOverflowDrops",
            ]
            q_float_keys = [
                "rateMbps",
                "lambdaTheoryPps",
                "lambdaInMeasPps",
                "lambdaAccMeasPps",
                "muTheoryPps",
                "rhoTheory",
                "rhoMeas",
                "nTheory",
                "nMeas",
                "lqTheory",
                "lqMeas",
                "wqTheoryMs",
                "wqMeasMs",
                "tTheoryMs",
                "tMeasMs",
                "maxQ",
                "queueDrops",
                "earlyDrops",
                "overflowDrops",
                "dropPercent",
            ]
            src_float_keys = [
                "txPackets",
                "rxPackets",
                "lostPackets",
                "lossPercent",
                "measuredLambdaPps",
                "goodputPps",
                "goodputMbps",
                "meanDelayMs",
            ]

            sweep_rows: List[Dict[str, object]] = []
            per_router_rows: List[Dict[str, object]] = []
            per_source_rows: List[Dict[str, object]] = []

            stable_cases = [
                tc for tc in test_cases if solve_jackson_mm1(float(tc["gamma1"]), float(tc["gamma2"]))["rhoMax"] < 0.97  # type: ignore[operator]
            ]
            modes_schedule: List[Tuple[str, List[Dict[str, object]]]] = [
                ("mm1", stable_cases),
                ("droptail", test_cases),
                ("red", test_cases),
            ]
            main_tasks: List[Tuple[int, str, Dict[str, object], int]] = []
            task_idx = 0
            for mode, mode_cases in modes_schedule:
                for tc in mode_cases:
                    for seed in range(1, seeds + 1):
                        main_tasks.append((task_idx, mode, tc, seed))
                        task_idx += 1

            total_runs = len(main_tasks)
            print(f"Running {total_runs} main sweep simulations across {jobs} worker(s)...", flush=True)

            def _exec_main(task: Tuple[int, str, Dict[str, object], int]):
                idx, mode, tc, seed = task
                g1, g2 = float(tc["gamma1"]), float(tc["gamma2"])
                res = run_ns3_single(
                    binary=binary,
                    env=env,
                    queue_mode=mode,
                    gamma1=g1,
                    gamma2=g2,
                    queue_size=queue_size,
                    red_min_th=red_min_th,
                    red_max_th=red_max_th,
                    red_max_p=red_max_p,
                    red_qw=red_qw,
                    duration=duration,
                    drain_time=drain_time,
                    warmup=warmup,
                    rng_run=seed,
                )
                return idx, mode, str(tc["id"]), seed, res

            grouped_results: Dict[Tuple[str, str], List[Tuple[Dict[str, str], List[Dict[str, str]], List[Dict[str, str]]]]] = {}
            done = 0
            with ThreadPoolExecutor(max_workers=jobs) as pool:
                for idx, mode, tid, seed, res in pool.map(_exec_main, main_tasks):
                    done += 1
                    grouped_results.setdefault((mode, tid), []).append(res)
                    if done % max(1, jobs) == 0 or done == total_runs:
                        print(f"  Main sweep progress: {done}/{total_runs} (last: {tid} {mode} s={seed})", flush=True)

            for mode, mode_cases in modes_schedule:
                for tc in mode_cases:
                    tid = str(tc["id"])
                    g1, g2 = float(tc["gamma1"]), float(tc["gamma2"])
                    net_samples = []
                    q_samples_by_router: Dict[str, List[Dict[str, str]]] = {r: [] for r in ROUTER_ORDER}
                    src_samples_by_id: Dict[int, List[Dict[str, str]]] = {1: [], 2: []}

                    for net_row, q_rows, src_rows in grouped_results[(mode, tid)]:
                        net_samples.append(net_row)
                        for qr in q_rows:
                            q_samples_by_router[qr["queue"]].append(qr)
                        for sr in src_rows:
                            src_samples_by_id[int(sr["sourceId"])].append(sr)

                    avg_net = avg_dict_rows(net_samples, net_float_keys)
                    row_out: Dict[str, object] = {
                        "testId": tid,
                        "profile": tc["profile"],
                        "queueMode": mode,
                        "queueCap": 0 if mode == "mm1" else queue_cap,
                        "gamma1Pps": g1,
                        "gamma2Pps": g2,
                        "gammaTotalPps": g1 + g2,
                        "seeds": seeds,
                    }
                    row_out.update(avg_net)
                    sweep_rows.append(row_out)

                    for rname in ROUTER_ORDER:
                        avg_q = avg_dict_rows(q_samples_by_router[rname], q_float_keys)
                        q_out: Dict[str, object] = {
                            "testId": tid,
                            "queueMode": mode,
                            "gamma1Pps": g1,
                            "gamma2Pps": g2,
                            "gammaTotalPps": g1 + g2,
                            "queue": rname,
                        }
                        q_out.update(avg_q)
                        per_router_rows.append(q_out)

                    for sid in (1, 2):
                        avg_s = avg_dict_rows(src_samples_by_id[sid], src_float_keys)
                        s_out: Dict[str, object] = {
                            "testId": tid,
                            "queueMode": mode,
                            "gamma1Pps": g1,
                            "gamma2Pps": g2,
                            "sourceId": sid,
                        }
                        s_out.update(avg_s)
                        per_source_rows.append(s_out)

            with sweep_csv.open("w", newline="") as f:
                w = csv.DictWriter(f, fieldnames=list(sweep_rows[0].keys()))
                w.writeheader()
                w.writerows(sweep_rows)

            with per_router_csv.open("w", newline="") as f:
                w = csv.DictWriter(f, fieldnames=list(per_router_rows[0].keys()))
                w.writeheader()
                w.writerows(per_router_rows)

            with per_source_csv.open("w", newline="") as f:
                w = csv.DictWriter(f, fieldnames=list(per_source_rows[0].keys()))
                w.writeheader()
                w.writerows(per_source_rows)

            # ---- Step 1b: Optional Sensitivity Sweeps (Buffer K & RED Thresholds) ----
            if "bufferSweep" in sens_cfg:
                bs = sens_cfg["bufferSweep"]  # type: ignore[assignment]
                b_tid = str(bs["testId"])
                b_g1, b_g2 = float(bs["gamma1"]), float(bs["gamma2"])
                b_caps = [int(c) for c in bs["capacities"]]
                b_overrides: Dict[str, Dict[str, float]] = bs.get("redOverrides", {})
                buf_tasks = []
                for cap in b_caps:
                    for mode in ("droptail", "red"):
                        ov = b_overrides.get(str(cap), {}) if mode == "red" else {}
                        r_min = float(ov.get("minTh", red_min_th))
                        r_max = float(ov.get("maxTh", red_max_th))
                        r_p = float(ov.get("maxP", red_max_p))
                        for seed in range(1, seeds + 1):
                            buf_tasks.append((cap, mode, r_min, r_max, r_p, seed))

                print(f"Running {len(buf_tasks)} buffer-K sensitivity simulations...", flush=True)

                def _exec_buf(t):
                    cap, mode, r_min, r_max, r_p, seed = t
                    res = run_ns3_single(
                        binary=binary,
                        env=env,
                        queue_mode=mode,
                        gamma1=b_g1,
                        gamma2=b_g2,
                        queue_size=f"{cap}p",
                        red_min_th=r_min,
                        red_max_th=r_max,
                        red_max_p=r_p,
                        red_qw=red_qw,
                        duration=duration,
                        drain_time=drain_time,
                        warmup=warmup,
                        rng_run=seed,
                    )
                    return cap, mode, r_min, r_max, r_p, res

                buf_grouped: Dict[Tuple[int, str], Tuple[float, float, float, List[Tuple[Dict[str, str], Dict[str, str]]]]] = {}
                with ThreadPoolExecutor(max_workers=jobs) as pool:
                    for cap, mode, r_min, r_max, r_p, (net_row, q_rows, _) in pool.map(_exec_buf, buf_tasks):
                        r5 = next(q for q in q_rows if q["queue"] == "R5")
                        entry = buf_grouped.setdefault((cap, mode), (r_min, r_max, r_p, []))
                        entry[3].append((net_row, r5))

                for cap in b_caps:
                    for mode in ("droptail", "red"):
                        r_min, r_max, r_p, samples = buf_grouped[(cap, mode)]
                        n_s = len(samples)
                        buffer_rows.append(
                            dict(
                                testId=b_tid,
                                gamma1Pps=b_g1,
                                gamma2Pps=b_g2,
                                queueMode=mode,
                                queueCap=cap,
                                redMinTh=r_min if mode == "red" else 0.0,
                                redMaxTh=r_max if mode == "red" else 0.0,
                                redMaxP=r_p if mode == "red" else 0.0,
                                seeds=n_s,
                                meanDelayFlowMonMs=sum(float(n["meanDelayFlowMonMs"]) for n, _ in samples) / n_s,
                                lossPercent=sum(float(n["lossPercent"]) for n, _ in samples) / n_s,
                                goodputMbps=sum(float(n["goodputMbps"]) for n, _ in samples) / n_s,
                                r5LqMeas=sum(float(q["lqMeas"]) for _, q in samples) / n_s,
                                r5EarlyDrops=sum(float(q["earlyDrops"]) for _, q in samples) / n_s,
                                r5OverflowDrops=sum(float(q["overflowDrops"]) for _, q in samples) / n_s,
                            )
                        )
                with buffer_csv.open("w", newline="") as f:
                    w = csv.DictWriter(f, fieldnames=list(buffer_rows[0].keys()))
                    w.writeheader()
                    w.writerows(buffer_rows)

        if "redThresholdSweep" in sens_cfg:
            rs = sens_cfg["redThresholdSweep"]  # type: ignore[assignment]
            rs_qsize = str(rs["queueSize"])
            rs_qcap = int(rs_qsize.rstrip("p"))
            tc_map = {str(tc["id"]): tc for tc in test_cases}
            rs_profiles = list(rs["profiles"]) + [
                dict(id="droptail", label=f"DropTail (K={rs_qsize})", mode="droptail", minTh=0.0, maxTh=0.0, maxP=0.0)
            ]
            rs_tasks = []
            for tid in rs["testIds"]:
                tc = tc_map[str(tid)]
                g1, g2 = float(tc["gamma1"]), float(tc["gamma2"])
                for prof in rs_profiles:
                    pmode = str(prof.get("mode", "red"))
                    for seed in range(1, seeds + 1):
                        rs_tasks.append((str(tid), g1, g2, prof, pmode, seed))

            print(f"Running {len(rs_tasks)} RED threshold sensitivity simulations...", flush=True)

            def _exec_red(t):
                tid, g1, g2, prof, pmode, seed = t
                r_min = float(prof["minTh"]) if pmode == "red" else red_min_th
                r_max = float(prof["maxTh"]) if pmode == "red" else red_max_th
                r_p = float(prof["maxP"]) if pmode == "red" else red_max_p
                res = run_ns3_single(
                    binary=binary,
                    env=env,
                    queue_mode=pmode,
                    gamma1=g1,
                    gamma2=g2,
                    queue_size=rs_qsize,
                    red_min_th=r_min,
                    red_max_th=r_max,
                    red_max_p=r_p,
                    red_qw=red_qw,
                    duration=duration,
                    drain_time=drain_time,
                    warmup=warmup,
                    rng_run=seed,
                )
                return tid, g1, g2, prof, pmode, res

            red_grouped: Dict[Tuple[str, str], List[Tuple[Dict[str, str], Dict[str, str]]]] = {}
            with ThreadPoolExecutor(max_workers=jobs) as pool:
                for tid, g1, g2, prof, pmode, (net_row, q_rows, _) in pool.map(_exec_red, rs_tasks):
                    r5 = next(q for q in q_rows if q["queue"] == "R5")
                    red_grouped.setdefault((tid, str(prof["id"])), []).append((net_row, r5))

            for tid in rs["testIds"]:
                tc = tc_map[str(tid)]
                g1, g2 = float(tc["gamma1"]), float(tc["gamma2"])
                for prof in rs_profiles:
                    pmode = str(prof.get("mode", "red"))
                    samples = red_grouped[(str(tid), str(prof["id"]))]
                    n_s = len(samples)
                    red_rows.append(
                        dict(
                            testId=str(tid),
                            gamma1Pps=g1,
                            gamma2Pps=g2,
                            profileId=str(prof["id"]),
                            profileLabel=str(prof["label"]),
                            queueMode=pmode,
                            queueCap=rs_qcap,
                            redMinTh=float(prof["minTh"]) if pmode == "red" else 0.0,
                            redMaxTh=float(prof["maxTh"]) if pmode == "red" else 0.0,
                            redMaxP=float(prof["maxP"]) if pmode == "red" else 0.0,
                            seeds=n_s,
                            meanDelayFlowMonMs=sum(float(n["meanDelayFlowMonMs"]) for n, _ in samples) / n_s,
                            lossPercent=sum(float(n["lossPercent"]) for n, _ in samples) / n_s,
                            goodputMbps=sum(float(n["goodputMbps"]) for n, _ in samples) / n_s,
                            r5LqMeas=sum(float(q["lqMeas"]) for _, q in samples) / n_s,
                            r5EarlyDrops=sum(float(q["earlyDrops"]) for _, q in samples) / n_s,
                            r5OverflowDrops=sum(float(q["overflowDrops"]) for _, q in samples) / n_s,
                        )
                    )
            with red_csv.open("w", newline="") as f:
                w = csv.DictWriter(f, fieldnames=list(red_rows[0].keys()))
                w.writeheader()
                w.writerows(red_rows)

    # ---- Step 2: Generate comparison plots + Markdown summary report ----
    generate_all_plots(
        plots_dir=plots_dir,
        test_cases=test_cases,
        sweep_rows=sweep_rows,
        per_router_rows=per_router_rows,
        per_source_rows=per_source_rows,
        queue_cap=queue_cap,
        red_min_th=red_min_th,
        red_max_th=red_max_th,
        red_max_p=red_max_p,
    )
    if buffer_rows:
        write_buffer_sensitivity_chart(
            plots_dir / "06_buffer_sensitivity.svg",
            buffer_rows,
            str(buffer_rows[0]["testId"]),
            float(buffer_rows[0]["gamma1Pps"]),
            float(buffer_rows[0]["gamma2Pps"]),
        )
    if red_rows:
        write_red_threshold_chart(
            plots_dir / "07_red_thresholds.svg",
            red_rows,
            int(float(red_rows[0]["queueCap"])),
            test_cases=test_cases,
        )
    write_markdown_summary(
        out_dir / "experiment-summary.md",
        test_cases,
        sweep_rows,
        per_source_rows,
        per_router_rows,
        buffer_rows=buffer_rows or None,
        red_rows=red_rows or None,
    )
    n_plots = 5 + (1 if buffer_rows else 0) + (1 if red_rows else 0)
    print(f"\nSaved CSVs + experiment-summary.md to {out_dir}/ and {n_plots} plots to {plots_dir}/")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
