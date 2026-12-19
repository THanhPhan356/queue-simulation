#!/usr/bin/env python3
"""Generate clean 90-degree orthogonal topology diagram (SVG + high-DPI PNG) for the
6-router, 3-branch (1/2/3 routers) Open Jackson network with PCs, Cloud Server, queues,
branching probabilities, and Ethernet/Microwave/Fiber speeds.
"""
from __future__ import annotations

from pathlib import Path
import shutil
import subprocess
from typing import List, Tuple


def esc(text: str) -> str:
    return (
        text.replace("&", "&amp;")
        .replace("<", "&lt;")
        .replace(">", "&gt;")
        .replace('"', "&quot;")
    )


def draw_pc(cx: float, cy: float, name: str, sub: str) -> str:
    return f"""
    <g transform="translate({cx},{cy})">
      <rect x="-46" y="-34" width="92" height="56" rx="10" fill="#ecfdf5" stroke="#059669" stroke-width="2.4"/>
      <rect x="-34" y="-24" width="68" height="36" rx="4" fill="#10b981" fill-opacity="0.16" stroke="#047857" stroke-width="1.6"/>
      <line x1="-18" y1="-11" x2="18" y2="-11" stroke="#047857" stroke-width="2" stroke-linecap="round"/>
      <line x1="-18" y1="-2" x2="10" y2="-2" stroke="#047857" stroke-width="2" stroke-linecap="round"/>
      <path d="M -12 22 L -18 32 L 18 32 L 12 22 Z" fill="#059669"/>
      <rect x="-26" y="31" width="52" height="5" rx="2.5" fill="#047857"/>
      <text x="0" y="-44" text-anchor="middle" class="node-title" style="fill:#065f46">{esc(name)}</text>
      <text x="0" y="54" text-anchor="middle" class="node-sub" style="fill:#047857">{esc(sub)}</text>
    </g>
    """


def draw_cloud_server(cx: float, cy: float) -> str:
    return f"""
    <g transform="translate({cx},{cy})">
      <path d="M -46 20 C -62 20 -68 2 -54 -9 C -56 -26 -34 -39 -14 -30 C -2 -47 30 -43 36 -22 C 56 -22 64 0 50 15 C 47 18 42 20 37 20 Z"
            fill="#eef2ff" stroke="#4f46e5" stroke-width="2.5"/>
      <rect x="-25" y="-12" width="50" height="12" rx="3" fill="#4f46e5" fill-opacity="0.18" stroke="#4338ca" stroke-width="1.5"/>
      <rect x="-25" y="4" width="50" height="12" rx="3" fill="#4f46e5" fill-opacity="0.18" stroke="#4338ca" stroke-width="1.5"/>
      <circle cx="-16" cy="-6" r="2.2" fill="#10b981"/>
      <circle cx="-16" cy="10" r="2.2" fill="#10b981"/>
      <line x1="-8" y1="-6" x2="18" y2="-6" stroke="#4338ca" stroke-width="1.6"/>
      <line x1="-8" y1="10" x2="18" y2="10" stroke="#4338ca" stroke-width="1.6"/>
      <text x="0" y="-49" text-anchor="middle" class="node-title" style="fill:#3730a3">Cloud Server</text>
      <text x="0" y="41" text-anchor="middle" class="node-sub" style="fill:#4338ca">UDP Sink (6 IP)</text>
    </g>
    """


def draw_queue_router(
    cx: float,
    cy: float,
    name: str,
    lam_text: str,
    speed_text: str,
    media: str,
    bottleneck_tag: str = "",
) -> str:
    palette = {
        "ETH": ("#eff6ff", "#2563eb", "#1d4ed8"),
        "MW": ("#fff7ed", "#ea580c", "#c2410c"),
        "FIBER": ("#ecfeff", "#0891b2", "#0e7490"),
    }
    fill, stroke, text_col = palette[media]
    ring_extra = ""
    if bottleneck_tag:
        ring_extra = (
            f'<rect x="-66" y="-32" width="132" height="64" rx="12" fill="none" '
            f'stroke="#dc2626" stroke-width="2.2" stroke-dasharray="5,3"/>'
            f'<rect x="-58" y="55" width="116" height="19" rx="9" fill="#fef2f2" stroke="#dc2626" stroke-width="1.2"/>'
            f'<text x="0" y="68" text-anchor="middle" class="bn-tag">{esc(bottleneck_tag)}</text>'
        )

    return f"""
    <g transform="translate({cx},{cy})">
      {ring_extra}
      <rect x="-60" y="-24" width="68" height="48" rx="4" fill="{fill}" stroke="{stroke}" stroke-width="2.4"/>
      <line x1="-43" y1="-24" x2="-43" y2="24" stroke="{stroke}" stroke-width="1.5" stroke-opacity="0.7"/>
      <line x1="-26" y1="-24" x2="-26" y2="24" stroke="{stroke}" stroke-width="1.5" stroke-opacity="0.7"/>
      <line x1="-9" y1="-24" x2="-9" y2="24" stroke="{stroke}" stroke-width="1.5" stroke-opacity="0.7"/>
      <rect x="-40" y="-17" width="11" height="34" rx="2" fill="{stroke}" fill-opacity="0.22"/>
      <rect x="-23" y="-17" width="11" height="34" rx="2" fill="{stroke}" fill-opacity="0.34"/>
      <rect x="-6" y="-17" width="11" height="34" rx="2" fill="{stroke}" fill-opacity="0.46"/>
      <circle cx="34" cy="0" r="24" fill="#ffffff" stroke="{stroke}" stroke-width="2.5"/>
      <text x="34" y="-2" text-anchor="middle" class="router-id" style="fill:{text_col}">{esc(name)}</text>
      <text x="34" y="13" text-anchor="middle" class="mu-sub" style="fill:#475569">μ ({media})</text>
      <text x="0" y="{-40 if bottleneck_tag else -36}" text-anchor="middle" class="lam-label">{esc(lam_text)}</text>
      <rect x="-68" y="31" width="136" height="20" rx="10" fill="{fill}" stroke="{stroke}" stroke-width="1.2"/>
      <text x="0" y="45" text-anchor="middle" class="speed-pill" style="fill:{text_col}">{esc(speed_text)}</text>
    </g>
    """


def draw_prob_pill(x: float, y: float, text: str, color: str) -> str:
    w = max(40, len(text) * 7.6 + 14)
    return (
        f'<g transform="translate({x},{y})">'
        f'<rect x="{-w/2:.1f}" y="-11" width="{w:.1f}" height="22" rx="11" '
        f'fill="#ffffff" stroke="{color}" stroke-width="1.7"/>'
        f'<text x="0" y="4" text-anchor="middle" class="prob-text" style="fill:{color}">{esc(text)}</text>'
        f"</g>"
    )


def draw_edge_note(x: float, y: float, text: str, color: str) -> str:
    w = len(text) * 6.1 + 14
    return (
        f'<g transform="translate({x},{y})">'
        f'<rect x="{-w/2:.1f}" y="-9.5" width="{w:.1f}" height="19" rx="4" '
        f'fill="#ffffff" fill-opacity="0.96" stroke="{color}" stroke-width="0.95" stroke-opacity="0.55"/>'
        f'<text x="0" y="3.5" text-anchor="middle" class="edge-note" style="fill:{color}">{esc(text)}</text>'
        f"</g>"
    )


def build_topology_svg(out_svg: Path) -> None:
    W, H = 1600, 950

    C_ETH = "#2563eb"    # 100 Mbps Ethernet (200 m)
    C_MW = "#ea580c"     # 20 Mbps Microwave (25 km)
    C_FIBER = "#0891b2"  # 1 Gbps Fiber (100 km)

    edges_svg: List[str] = []

    def style_for(media: str) -> Tuple[str, float, str, str]:
        if media == "ETH":
            return C_ETH, 2.8, "arrow-eth", ""
        if media == "MW":
            return C_MW, 3.1, "arrow-mw", ' stroke-dasharray="10,4"'
        return C_FIBER, 3.8, "arrow-fiber", ""

    def add_seg(d: str, media: str, arrow: bool = True) -> None:
        color, width, marker, dash = style_for(media)
        m_attr = f' marker-end="url(#{marker})"' if arrow else ""
        edges_svg.append(
            f'<path d="{d}" fill="none" stroke="{color}" stroke-width="{width}" '
            f'stroke-linecap="square" stroke-linejoin="miter"{dash}{m_attr}/>'
        )

    def add_dot(x: float, y: float, media: str) -> None:
        color, _, _, _ = style_for(media)
        edges_svg.append(f'<circle cx="{x}" cy="{y}" r="4.8" fill="{color}" stroke="#ffffff" stroke-width="1.4"/>')

    # Strict 90-degree orthogonal grid:
    #   PC1 (95, 200) -> split (255, 200) -> R1 (800, 200) [30%] & R2 (480, 400) [70%]
    #   PC2 (95, 600) -> split (255, 600) -> R2 (480, 400) [30%] & R4 (480, 600) [70%]
    #   R1  (800, 200) -> (1315, 200) -> (1315, 382) -> Server (1475, 400) [100%, 1G Fiber]
    #   R2  (480, 400) -> split (640, 400) -> R3 (1120, 400) [50%] & R5 (800, 600) [50%]
    #   R4  (480, 600) -> R5 (800, 600) [100%, 100M Eth]
    #   R5  (800, 600) -> split (960, 600) -> R6 (1120, 600) [80%] & R3 (1120, 400) [20%]
    #   R3  (1120, 400) -> Server (1475, 400) [100%, 20M MW]
    #   R6  (1120, 600) -> (1315, 600) -> (1315, 418) -> Server (1475, 400) [100%, 20M MW]

    # --- PC1 access & orthogonal split (100 Mbps Ethernet) ---
    add_seg("M 142 200 H 255", "ETH", arrow=False)
    add_seg("M 255 200 H 734", "ETH", arrow=True)
    add_seg("M 255 200 V 386 H 414", "ETH", arrow=True)
    add_dot(255, 200, "ETH")
    edges_svg.append(draw_edge_note(198, 222, "100 Mbps Eth", C_ETH))
    edges_svg.append(draw_prob_pill(480, 200, "30%", C_ETH))
    edges_svg.append(draw_edge_note(480, 224, "100 Mbps Ethernet (200 m)", C_ETH))
    edges_svg.append(draw_prob_pill(255, 294, "70%", C_ETH))

    # --- PC2 access & orthogonal split (100 Mbps Ethernet) ---
    add_seg("M 142 600 H 255", "ETH", arrow=False)
    add_seg("M 255 600 V 414 H 414", "ETH", arrow=True)
    add_seg("M 255 600 H 414", "ETH", arrow=True)
    add_dot(255, 600, "ETH")
    edges_svg.append(draw_edge_note(198, 622, "100 Mbps Eth", C_ETH))
    edges_svg.append(draw_prob_pill(255, 506, "30%", C_ETH))
    edges_svg.append(draw_prob_pill(336, 600, "70%", C_ETH))
    edges_svg.append(draw_edge_note(336, 624, "100 Mbps Eth (200 m)", C_ETH))

    # --- Nhánh 1 (1 router): R1 -> Cloud Server (1 Gbps Fiber, 100 km) ---
    add_seg("M 860 200 H 1315 V 382 H 1412", "FIBER", arrow=True)
    edges_svg.append(draw_prob_pill(1120, 200, "100%", C_FIBER))
    edges_svg.append(draw_edge_note(1120, 225, "1 Gbps Fiber (100 km)", C_FIBER))

    # --- Nhánh 2 (2 routers): R2 -> R3 [50%] & R2 -> R5 [50%] (100 Mbps Eth) ---
    add_seg("M 540 400 H 640", "ETH", arrow=False)
    add_seg("M 640 400 H 1054", "ETH", arrow=True)
    add_seg("M 640 400 V 586 H 734", "ETH", arrow=True)
    add_dot(640, 400, "ETH")
    edges_svg.append(draw_prob_pill(800, 400, "50%", C_ETH))
    edges_svg.append(draw_edge_note(800, 424, "100 Mbps Ethernet (200 m)", C_ETH))
    edges_svg.append(draw_prob_pill(640, 484, "50%", C_ETH))

    # --- R3 -> Cloud Server (20 Mbps Microwave, 25 km) ---
    add_seg("M 1180 400 H 1412", "MW", arrow=True)
    edges_svg.append(draw_prob_pill(1254, 400, "100%", C_MW))
    edges_svg.append(draw_edge_note(1254, 426, "20 Mbps MW (25 km)", C_MW))

    # --- Nhánh 3 (3 routers): R4 -> R5 (100 Mbps Eth), R5 -> R6 [80%] & R3 [20%] (20 Mbps MW), R6 -> Server (20 Mbps MW) ---
    add_seg("M 540 600 H 734", "ETH", arrow=True)
    edges_svg.append(draw_prob_pill(638, 600, "100%", C_ETH))
    edges_svg.append(draw_edge_note(638, 624, "100 Mbps Eth", C_ETH))

    add_seg("M 860 600 H 960", "MW", arrow=False)
    add_seg("M 960 600 H 1054", "MW", arrow=True)
    add_seg("M 960 600 V 416 H 1054", "MW", arrow=True)
    add_dot(960, 600, "MW")
    edges_svg.append(draw_prob_pill(1008, 600, "80%", C_MW))
    edges_svg.append(draw_edge_note(960, 626, "20 Mbps MW (25 km)", C_MW))
    edges_svg.append(draw_prob_pill(960, 506, "20%", C_MW))

    add_seg("M 1180 600 H 1315 V 418 H 1412", "MW", arrow=True)
    edges_svg.append(draw_prob_pill(1254, 600, "100%", C_MW))
    edges_svg.append(draw_edge_note(1254, 626, "20 Mbps MW (25 km)", C_MW))

    svg = f"""<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">
  <style>
    text {{ font-family: 'DejaVu Sans', 'Liberation Sans', Arial, sans-serif; fill: #0f172a; }}
    .title {{ font-size: 24px; font-weight: 700; }}
    .subtitle {{ font-size: 14px; fill: #475569; }}
    .node-title {{ font-size: 16px; font-weight: 700; }}
    .node-sub {{ font-size: 12.5px; font-weight: 600; }}
    .router-id {{ font-size: 15px; font-weight: 700; }}
    .mu-sub {{ font-size: 8px; font-weight: 600; }}
    .lam-label {{ font-size: 13px; font-weight: 700; fill: #1e293b; }}
    .speed-pill {{ font-size: 11px; font-weight: 700; }}
    .bn-tag {{ font-size: 10.5px; font-weight: 700; fill: #b91c1c; }}
    .prob-text {{ font-size: 12px; font-weight: 700; }}
    .edge-note {{ font-size: 10.5px; font-weight: 600; }}
    .branch-band {{ font-size: 12px; font-weight: 700; letter-spacing: 0.4px; }}
    .card-title {{ font-size: 14px; font-weight: 700; fill: #0f172a; }}
    .card-body {{ font-size: 12.2px; fill: #334155; }}
    .card-mono {{ font-size: 12px; font-weight: 600; fill: #0f172a; }}
  </style>

  <defs>
    <marker id="arrow-eth" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
      <path d="M 0 1 L 10 5 L 0 9 z" fill="{C_ETH}"/>
    </marker>
    <marker id="arrow-mw" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
      <path d="M 0 1 L 10 5 L 0 9 z" fill="{C_MW}"/>
    </marker>
    <marker id="arrow-fiber" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
      <path d="M 0 1 L 10 5 L 0 9 z" fill="{C_FIBER}"/>
    </marker>
  </defs>

  <!-- White background -->
  <rect width="{W}" height="{H}" fill="#ffffff"/>

  <!-- Header -->
  <text x="36" y="42" class="title">Sơ đồ Mạng Hàng Đợi 6 Router — 3 Nhánh (1 / 2 / 3 Router): Ethernet / Microwave / Fiber</text>
  <text x="36" y="66" class="subtitle">Thiết kế phẳng vuông góc 90° (không giao cắt) | So sánh Lý thuyết M/M/1 (K = ∞) vs. DropTail (K = 20p) vs. RED (min_th = 5, max_th = 15, max_p = 0.1)</text>
  <line x1="36" y1="82" x2="{W - 36}" y2="82" stroke="#e2e8f0" stroke-width="1.5"/>

  <!-- Clean horizontal branch lanes -->
  <rect x="36" y="106" width="122" height="598" rx="12" fill="#f0fdf4" stroke="#bbf7d0" stroke-width="1.2"/>
  <text x="97" y="128" text-anchor="middle" class="branch-band" style="fill:#15803d">NGUỒN PHÁT</text>

  <rect x="372" y="106" width="846" height="170" rx="12" fill="#ecfeff" fill-opacity="0.45" stroke="#a5f3fc" stroke-width="1.2"/>
  <text x="392" y="128" class="branch-band" style="fill:#0e7490">NHÁNH 1 (1 ROUTER — TUYẾN QUANG): R1</text>

  <rect x="372" y="302" width="846" height="170" rx="12" fill="#eff6ff" fill-opacity="0.45" stroke="#bfdbfe" stroke-width="1.2"/>
  <text x="392" y="324" class="branch-band" style="fill:#1d4ed8">NHÁNH 2 (2 ROUTERS): R2 → R3</text>

  <rect x="372" y="498" width="846" height="206" rx="12" fill="#fff7ed" fill-opacity="0.55" stroke="#fed7aa" stroke-width="1.2"/>
  <text x="392" y="520" class="branch-band" style="fill:#c2410c">NHÁNH 3 (3 ROUTERS): R4 → R5 → R6</text>

  <rect x="1384" y="106" width="180" height="598" rx="12" fill="#eef2ff" fill-opacity="0.55" stroke="#c7d2fe" stroke-width="1.2"/>
  <text x="1474" y="128" text-anchor="middle" class="branch-band" style="fill:#4338ca">ĐÍCH (SERVER)</text>

  <!-- Orthogonal edges & probability pills -->
  {"".join(edges_svg)}

  <!-- PCs -->
  {draw_pc(95, 200, "PC1", "γ₁ (Poisson)")}
  {draw_pc(95, 600, "PC2", "γ₂ (Poisson)")}

  <!-- Branch 1: 1 router (R1) -->
  {draw_queue_router(800, 200, "R1", "λ₁ = 0.30γ₁", "1 Gbps Fiber (100 km)", "FIBER")}

  <!-- Branch 2: 2 routers (R2 -> R3) -->
  {draw_queue_router(480, 400, "R2", "λ₂ = 0.70γ₁ + 0.30γ₂", "100 Mbps Eth (200 m)", "ETH")}
  {draw_queue_router(1120, 400, "R3", "λ₃ = 0.42γ₁ + 0.32γ₂", "20 Mbps MW (25 km)", "MW")}

  <!-- Branch 3: 3 routers (R4 -> R5 -> R6) -->
  {draw_queue_router(480, 600, "R4", "λ₄ = 0.70γ₂", "100 Mbps Eth (200 m)", "ETH")}
  {draw_queue_router(800, 600, "R5", "λ₅ = 0.35γ₁ + 0.85γ₂", "20 Mbps MW (25 km)", "MW", "★ Nút cổ chai 1")}
  {draw_queue_router(1120, 600, "R6", "λ₆ = 0.28γ₁ + 0.68γ₂", "20 Mbps MW (25 km)", "MW", "★ Nút cổ chai 2")}

  <!-- Cloud Server -->
  {draw_cloud_server(1475, 400)}

  <!-- Bottom Legend & Equations Cards -->
  <g transform="translate(36, 728)">
    <rect x="0" y="0" width="760" height="190" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1.3"/>
    <text x="20" y="28" class="card-title">1. Đường truyền vật lý &amp; Tốc độ phục vụ (Kích thước gói L = 1000 B)</text>

    <line x1="20" y1="56" x2="72" y2="56" stroke="{C_ETH}" stroke-width="3" marker-end="url(#arrow-eth)"/>
    <text x="86" y="60" class="card-mono" style="fill:{C_ETH}">Ethernet 100 Mbps (200 m)</text>
    <text x="302" y="60" class="card-body">v = 2×10⁸ m/s ⇒ d_prop = 1 µs | μ ≈ 12,136 pps | PC1/PC2, R2, R4</text>

    <line x1="20" y1="96" x2="72" y2="96" stroke="{C_MW}" stroke-width="3.2" stroke-dasharray="10,4" marker-end="url(#arrow-mw)"/>
    <text x="86" y="100" class="card-mono" style="fill:{C_MW}">Microwave 20 Mbps (25 km)</text>
    <text x="302" y="100" class="card-body">v = 3×10⁸ m/s ⇒ d_prop = 83.3 µs | μ ≈ 2,427 pps | R3, R5, R6</text>

    <line x1="20" y1="136" x2="72" y2="136" stroke="{C_FIBER}" stroke-width="3.8" marker-end="url(#arrow-fiber)"/>
    <text x="86" y="140" class="card-mono" style="fill:{C_FIBER}">Fiber 1 Gbps (100 km)</text>
    <text x="302" y="140" class="card-body">v = 2×10⁸ m/s ⇒ d_prop = 0.50 ms | μ ≈ 121,359 pps | R1 → Server</text>

    <text x="20" y="172" class="card-body" style="fill:#64748b">Kiểm tra bảo toàn vào Server: λ₁ + λ₃ + λ₆ = (0.30 + 0.42 + 0.28)γ₁ + (0.32 + 0.68)γ₂ = γ₁ + γ₂.</text>

    <rect x="784" y="0" width="744" height="190" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1.3"/>
    <text x="804" y="28" class="card-title">2. Hệ phương trình cân bằng lưu lượng &amp; 3 kịch bản đối chiếu</text>

    <text x="804" y="56" class="card-body">• <tspan class="card-mono">λ₁ = 0.30γ₁</tspan>   |   <tspan class="card-mono">λ₂ = 0.70γ₁ + 0.30γ₂</tspan>   |   <tspan class="card-mono">λ₄ = 0.70γ₂</tspan></text>
    <text x="804" y="82" class="card-body">• <tspan class="card-mono">λ₅ = 0.35γ₁ + 0.85γ₂</tspan>   |   <tspan class="card-mono">λ₃ = 0.42γ₁ + 0.32γ₂</tspan>   |   <tspan class="card-mono">λ₆ = 0.28γ₁ + 0.68γ₂</tspan></text>
    <text x="804" y="112" class="card-body">• <tspan class="card-mono">Kịch bản 1 (M/M/1):</tspan> K = ∞, P_loss = 0  |  <tspan class="card-mono">Kịch bản 2 (DropTail):</tspan> FifoQueueDisc (K = 20p)</text>
    <text x="804" y="138" class="card-body">• <tspan class="card-mono">Kịch bản 3 (RED):</tspan> RedQueueDisc (K = 20p, min_th = 5, max_th = 15, max_p = 0.1, w_q = 0.02)</text>
    <text x="804" y="170" class="card-body">• <tspan class="card-mono" style="fill:#b91c1c">Nút cổ chai chính R5 (20 Mbps MW):</tspan> gánh <tspan class="card-mono" style="fill:#b91c1c">35% PC1 + 85% PC2</tspan>; ổn định khi λ₅ &lt; 2,427 pps.</text>
  </g>
</svg>
"""
    out_svg.parent.mkdir(parents=True, exist_ok=True)
    out_svg.write_text(svg, encoding="utf-8")
    rsvg = shutil.which("rsvg-convert")
    if rsvg:
        subprocess.run([rsvg, "-z", "2", "-o", str(out_svg.with_suffix(".png")), str(out_svg)], check=True)


if __name__ == "__main__":
    out = Path("results/plots/00_topology_diagram.svg")
    build_topology_svg(out)
    print(f"Wrote {out} and {out.with_suffix('.png')}")
