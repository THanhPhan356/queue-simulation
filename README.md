# Mô hình hóa & Mô phỏng Mạng Hàng Đợi Nhiều Nhánh (6 Router — M/M/1, DropTail & RED)

Dự án mô hình hóa và mô phỏng một **mạng hàng đợi Jackson mở gồm 6 router chia 3 nhánh (1 / 2 / 3 router)** trên **NS-3 (v3.47)** theo thiết kế phẳng vuông góc 90° (không giao cắt), sử dụng hệ thống đường truyền vật lý 3 tầng (**100 Mbps Ethernet**, **20 Mbps Microwave**, **1 Gbps Fiber**) nhằm khảo sát và so sánh 3 chế độ hàng đợi:

1. **Lý thuyết M/M/1** ($K = \infty$, $P_{\text{loss}} = 0$): Giải tích cân bằng lưu lượng $\lambda_i = \gamma_i + \sum_j \lambda_j P_{ji}$ kết hợp trễ truyền lan vật lý và kiểm chứng lại trên NS-3 với bộ đệm rất lớn.
2. **Mô phỏng DropTail (M/M/1/K)** trên NS-3: `FifoQueueDisc` với bộ đệm hữu hạn $K = 20\text{ gói}$ tại mỗi router (đầy đệm thì rớt đuôi).
3. **Mô phỏng RED (Random Early Detection)** trên NS-3: `RedQueueDisc` với $K = 20\text{ gói}$, $min_{th} = 5$, $max_{th} = 15$, $\max_p = 0.1$ (`LInterm = 10`), $w_q = 0.02$ (chủ động hủy sớm xác suất trước khi đệm tràn).

---

## 1. Sơ đồ Topology & Mô tả Hệ thống

![Sơ đồ mạng hàng đợi 6 router — 3 nhánh Ethernet / Microwave / Fiber](results/plots/00_topology_diagram.png)

### 1.1. Kiến trúc mạng (3 nhánh: 1 / 2 / 3 router)

- **Hai nguồn phát Poisson (`PC1`, `PC2`):** Phát gói tin UDP theo tiến trình Poisson với tốc độ độc lập $\gamma_1$ (`PC1`) và $\gamma_2$ (`PC2`, đơn vị gói/giây), kích thước gói phân phối mũ trung bình $L = 1000\text{ Bytes}$ (khung trên dây $1030\text{ Bytes}$ gồm IP/UDP/PPP header).
  - `PC1` $\to$ `R1` (`30%`), `R2` (`70%`)
  - `PC2` $\to$ `R2` (`30%`), `R4` (`70%`)
- **Nhánh 1 (1 Router — Tuyến quang tốc độ cao):**
  - `R1` (`1 Gbps Fiber, 100 km`) $\to$ `Cloud Server` (`100%`)
- **Nhánh 2 (2 Routers):**
  - `R2` (`100 Mbps Ethernet, 200 m`) $\to$ `R3` (`50%`), rẽ xuống `R5` (`50%`)
  - `R3` (`20 Mbps Microwave, 25 km`) $\to$ `Cloud Server` (`100%`)
- **Nhánh 3 (3 Routers — Microwave Backhaul):**
  - `R4` (`100 Mbps Ethernet, 200 m`) $\to$ `R5` (`100%`)
  - **`R5` (Nút cổ chai chính)** (`20 Mbps Microwave, 25 km`) $\to$ `R6` (`80%`), rẽ lên `R3` (`20%`)
  - **`R6` (Nút cổ chai phụ)** (`20 Mbps Microwave, 25 km`) $\to$ `Cloud Server` (`100%`)

### 1.2. Đường truyền vật lý & tốc độ phục vụ

| Loại liên kết | Băng thông | Chiều dài | Tốc độ truyền sóng $v$ | Trễ truyền lan $d_{\text{prop}}$ | Tốc độ phục vụ $\mu$ (NS-3) | Áp dụng tại |
|---|---:|---:|---:|---:|---:|---|
| **Ethernet** | `100 Mbps` | `200 m` | $2 \times 10^8\text{ m/s}$ | `1.00 µs` | `12,135.9 pps` | `PC1/PC2`, `R2`, `R4` |
| **Microwave** | `20 Mbps` | `25 km` | $3 \times 10^8\text{ m/s}$ | `83.33 µs` | `2,427.2 pps` | `R3`, `R5`, `R6` |
| **Fiber** | `1 Gbps` | `100 km` | $2 \times 10^8\text{ m/s}$ | `0.50 ms` | `121,359.2 pps` | `R1 → Cloud Server` |

### 1.3. Hệ phương trình cân bằng lưu lượng & Nút cổ chai

Giải hệ cân bằng lưu lượng tổng quát theo $(\gamma_1, \gamma_2)$:

| Router | Nhánh | Phương trình $\lambda_i$ | $\mu_i$ (pps) | Vai trò trong mạng |
|---|---|---|---:|---|
| `R1` | Nhánh 1 | $\lambda_1 = 0.30\,\gamma_1$ | `121,359.2` | Tuyến quang 1 Gbps, gần như không xếp hàng |
| `R2` | Nhánh 2 | $\lambda_2 = 0.70\,\gamma_1 + 0.30\,\gamma_2$ | `12,135.9` | Nút chia tải 50/50 sang `R3` và `R5` |
| `R3` | Nhánh 2 | $\lambda_3 = 0.42\,\gamma_1 + 0.32\,\gamma_2$ | `2,427.2` | Hội tụ từ `R2` và `R5` ra Server |
| `R4` | Nhánh 3 | $\lambda_4 = 0.70\,\gamma_2$ | `12,135.9` | Nối tiếp 100% sang `R5` |
| **`R5`** | **Nhánh 3** | **$\lambda_5 = 0.35\,\gamma_1 + 0.85\,\gamma_2$** | **`2,427.2`** | **Nút cổ chai chính** (gánh 85% `PC2` + 35% `PC1`) |
| **`R6`** | **Nhánh 3** | **$\lambda_6 = 0.28\,\gamma_1 + 0.68\,\gamma_2$** | **`2,427.2`** | **Nút cổ chai phụ** ($\lambda_6 = 0.80\,\lambda_5$) |

- **Kiểm tra bảo toàn lưu lượng vào Cloud Server:**
  $$\lambda_1 + \lambda_3 + \lambda_6 = (0.30 + 0.42 + 0.28)\,\gamma_1 + (0.32 + 0.68)\,\gamma_2 = \gamma_1 + \gamma_2$$
- **Điều kiện ổn định của mạng M/M/1:** Toàn mạng ổn định khi và chỉ khi nút cổ chai `R5` thỏa $\rho_5 = \lambda_5 / \mu_5 < 1 \iff 0.35\,\gamma_1 + 0.85\,\gamma_2 < 2427.18\text{ gói/s}$.

---

## 2. Cấu hình 9 Bài Test (`test-cases.json`)

Bộ 9 bài test được cấu hình khai báo trong [test-cases.json](test-cases.json) với các cặp $(\gamma_1, \gamma_2)$ khác nhau và tăng dần (xen kẽ tải cân bằng, lệch `PC1 > PC2` và lệch `PC2 > PC1`), chạy trung bình qua **2 seed**, thời lượng `14 s` (bỏ `3 s` đầu warmup):

| Bài test | $\gamma_1$ — PC1 (pps) | $\gamma_2$ — PC2 (pps) | Tổng $\gamma_1 + \gamma_2$ (pps) | Tải phát (Mbps) | $\lambda_5$ nút cổ chai (pps) | $\rho_5$ lý thuyết | Trạng thái M/M/1 | Đặc điểm kịch bản |
|---|---:|---:|---:|---:|---:|---:|:---:|---|
| **TC1** | 400 | 400 | 800 | 6.40 | 480 | 0.198 | Ổn định | Tải nhẹ (cân bằng) |
| **TC2** | 1000 | 600 | 1600 | 12.80 | 860 | 0.354 | Ổn định | Tải thấp–TB (lệch PC1 > PC2) |
| **TC3** | 800 | 1400 | 2200 | 17.60 | 1470 | 0.606 | Ổn định | Tải trung bình (lệch PC2 > PC1) |
| **TC4** | 1500 | 1500 | 3000 | 24.00 | 1800 | 0.742 | Ổn định | Tải chuẩn ổn định (cân bằng) |
| **TC5** | 1400 | 1900 | 3300 | 26.40 | 2105 | 0.867 | Ổn định | Tải cao ổn định (lệch PC2 > PC1) |
| **TC6** | 2200 | 1800 | 4000 | 32.00 | 2300 | 0.948 | Ổn định | Cận bão hòa (lệch PC1 > PC2) |
| **TC7** | 2000 | 2400 | 4400 | 35.20 | 2740 | 1.129 | Quá tải | Quá tải vừa (lệch PC2 > PC1) |
| **TC8** | 2400 | 2600 | 5000 | 40.00 | 3050 | 1.257 | Quá tải | Quá tải cao (lệch nhẹ PC2) |
| **TC9** | 2600 | 3000 | 5600 | 44.80 | 3460 | 1.426 | Quá tải | Quá tải nặng (lệch PC2 > PC1) |

---

## 3. Kết quả Tổng hợp & Biểu đồ So sánh

### 3.1. Bảng kết quả toàn mạng: M/M/1 vs. DropTail vs. RED

| Test | ($\gamma_1, \gamma_2$) | $\rho_5$ | $T_{\text{MM1}}$ LT (ms) | $T_{\text{MM1}}$ NS-3 (ms) | $T_{\text{DropTail}}$ (ms) | $T_{\text{RED}}$ (ms) | Loss DT (%) | Loss RED (%) | Goodput DT / RED (Mbps) | $L_q$ R5 (DT / RED) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **TC1** | (400, 400) | 0.20 | 1.07 | 1.14 | 1.14 | 1.14 | 0.00 | 0.00 | 6.35 / 6.32 | 0.05 / 0.05 |
| **TC2** | (1000, 600) | 0.35 | 1.16 | 1.25 | 1.25 | 1.25 | 0.00 | 0.00 | 12.71 / 12.73 | 0.21 / 0.21 |
| **TC3** | (800, 1400) | 0.61 | 1.69 | 1.76 | 1.76 | 1.78 | 0.00 | 0.00 | 17.41 / 17.56 | 0.94 / 1.00 |
| **TC4** | (1500, 1500) | 0.74 | 2.08 | 2.10 | 2.09 | 2.10 | 0.02 | 0.03 | 23.77 / 23.89 | 2.14 / 2.20 |
| **TC5** | (1400, 1900) | 0.87 | 3.32 | 3.11 | 2.90 | 2.90 | 0.36 | 0.68 | 26.08 / 26.19 | 4.80 / 4.74 |
| **TC6** | (2200, 1800) | 0.95 | 6.08 | 5.73 | 3.49 | 3.34 | 1.32 | 1.70 | 31.32 / 31.41 | 7.78 / 7.22 |
| **TC7** | (2000, 2400) | 1.13 | $\infty$ | — | 5.43 | 4.59 | 8.37 | 8.18 | 32.44 / 32.36 | 15.41 / 12.21 |
| **TC8** | (2400, 2600) | 1.26 | $\infty$ | — | 5.83 | 4.88 | 14.20 | 13.30 | 34.90 / 34.83 | 17.79 / 13.90 |
| **TC9** | (2600, 3000) | 1.43 | $\infty$ | — | 6.15 | 5.07 | 21.09 | 19.20 | 36.48 / 36.48 | 19.10 / 14.88 |

### 3.2. Độ trễ trung bình toàn mạng

![So sánh độ trễ trung bình toàn mạng](results/plots/01_mean_delay.png)

- `TC1–TC4`: Lý thuyết M/M/1, NS-3 M/M/1, DropTail và RED trùng sát nhau (`1.07–2.10 ms`), xác nhận mô phỏng khớp giải tích.
- `TC5–TC6`: M/M/1 tăng dựng đứng lên `6.08 ms`, trong khi đệm hữu hạn $K=20$ giữ trễ ở mức `3.34–3.49 ms`.
- `TC7–TC9`: M/M/1 phân kỳ ($\to \infty$); **RED giảm ~16–18% độ trễ so với DropTail** (`5.07 ms` so với `6.15 ms` tại `TC9`).
- **Nguyên nhân sai số giữa lý thuyết M/M/1 và NS-3 (`TC1–TC6`):** Trên NS-3, mỗi gói tin **giữ nguyên kích thước qua mọi hop** (ví dụ `R2 → R5 → R6`), nên thời gian phục vụ giữa các router nối tiếp có tương quan — vi phạm nhẹ giả định độc lập kích thước gói (**Kleinrock Independence**) của định lý Jackson lý tưởng. Kết hợp với thời lượng mô phỏng hữu hạn và dao động mẫu qua 2 seed, độ trễ M/M/1 trên NS-3 lệch nhẹ so với giải tích (~1–8% ở `TC1–TC6`, ví dụ `5.73 ms` vs `6.08 ms` tại `TC6`), trong khi vẫn bám sát xu hướng lý thuyết.

### 3.3. Tỉ lệ mất gói (Packet Loss Ratio)

![So sánh tỉ lệ mất gói](results/plots/02_packet_loss.png)

- `TC1–TC4`: Hầu như không mất gói (`~0%`).
- `TC5–TC6`: **RED chủ động hủy sớm** khi hàng đợi vượt `min_th = 5`, nên tỉ lệ rớt của RED nhỉnh hơn DropTail (`0.68%` vs `0.36%` ở `TC5`; `1.70%` vs `1.32%` ở `TC6`).
- `TC7–TC9`: Với nguồn UDP không hồi tiếp tốc độ, khi quá tải cả DropTail và RED đều rớt mạnh (`~8% → 21%`) do bị ràng buộc bởi cân bằng lưu lượng tại nút cổ chai `R5` ($(\lambda_5 - \mu_5)/\lambda_5$). Mức chênh nhẹ (`19.20%` vs `21.09%` tại `TC9`, trong khi Goodput bằng nhau `36.48 Mbps`) chủ yếu do dao động kích thước gói hàm mũ với 2 seed; lợi ích cốt lõi của RED ở vùng này là **giảm ~16–18% độ trễ nhờ ghìm $L_q < max_{th}$ mà không đánh đổi Goodput**, không phải giảm tỉ lệ mất gói.

### 3.4. Thông lượng hữu ích (Goodput)

![So sánh thông lượng hữu ích](results/plots/03_goodput.png)

- Đường **DropTail** và **RED** gần như **trùng khít hoàn toàn** qua cả 9 bài test (`36.48 Mbps` tại `TC9`) $\Rightarrow$ RED giảm sâu độ trễ mà **không đánh đổi thông lượng**.
- Sau `TC6`, Goodput tách khỏi đường tải phát lý tưởng do `R5` bão hòa 20 Mbps; tuy nhiên vẫn tăng nhẹ từ `32.4` lên `36.48 Mbps` nhờ nhánh quang `R1` (1 Gbps) và nhánh `R2 → R3` còn dư băng thông.

### 3.5. Chiều dài hàng đợi trung bình $L_q$ tại nút cổ chai `R5` (& `R3`)

![Chiều dài hàng đợi tại nút cổ chai R5 và R3](results/plots/04_bottleneck_queues.png)

- `R3` luôn thấp (`< 2.3 gói`), xác nhận **`R5` là nút cổ chai chi phối toàn mạng**.
- Khi quá tải (`TC7–TC9`), **DropTail** để hàng đợi `R5` đầy sát trần `K = 20` (`15.4 → 19.1 gói`), còn **RED** ghìm hàng đợi trung bình nằm dưới ngưỡng `max_th = 15` (`12.2 → 14.9 gói`) — nguyên nhân trực tiếp giúp RED giảm trễ.

### 3.6. So sánh riêng 2 nguồn `PC1` ($\gamma_1$) và `PC2` ($\gamma_2$)

![So sánh riêng PC1 và PC2 dưới DropTail và RED](results/plots/05_pc1_vs_pc2.png)

- Do **85% lưu lượng của `PC2`** đổ vào nút cổ chai `R5` (so với chỉ **35% từ `PC1`**), `PC2` chịu trễ và mất gói nặng gấp **~2.3 lần `PC1`** khi quá tải (`TC9` DropTail: `PC2` trễ `8.70 ms` / mất `28.97%` vs `PC1` trễ `3.78 ms` / mất `11.97%`).
- `PC2` cũng là nguồn hưởng lợi rõ rệt nhất từ RED (giảm trễ từ `8.70 ms` xuống `6.99 ms` tại `TC9`, tiết kiệm `1.71 ms`).

---

## 4. Cấu trúc Dự án

```text
queue-simulation/
├── src/                         # Kịch bản mô phỏng NS-3.47 đã tách module (6 router, M/M/1, DropTail, RED)
│   ├── multipath-queue.cc       # Điểm vào main() điều phối toàn bộ mô phỏng
│   ├── sim-config.h / .cc       # Tham số CLI, kiểm tra hợp lệ và biến dẫn xuất
│   ├── traffic.h / .cc          # BranchTag, PoissonUdpSource và cài đặt ứng dụng phát/nhận
│   ├── topology.h / .cc         # Dựng topo 6 router, đường truyền, QueueDisc và định tuyến tĩnh
│   ├── metrics.h / .cc          # QueueMetricsTracker, giải tích M/M/1 và xuất CSV/FlowMonitor
│   └── animation.h / .cc        # AnimRecorder (JSON/JS) và NetAnimSession (icon, drop burst)
├── test-cases.json              # Cấu hình 9 bài test (γ₁, γ₂ tăng dần & lệch tải)
├── run_experiment.py            # Tự động chạy sweep 9 bài test × 3 chế độ, tính M/M/1 & vẽ 5 biểu đồ
├── draw_topology.py             # Sinh sơ đồ mạng vuông góc 90° (SVG + PNG)
├── run-sim.sh / run-sim.ps1     # Script biên dịch & chạy nhanh 1 kịch bản đơn lẻ
├── tests/check-model.py         # Bộ kiểm thử tích hợp (4/4 test: cân bằng lưu lượng, M/M/1, DropTail, RED)
├── sim-mm1.xml                  # File hoạt ảnh NetAnim riêng cho kịch bản M/M/1 (ổn định, không nghẽn)
├── sim-droptail.xml             # File hoạt ảnh NetAnim riêng cho DropTail (hiển thị gói DROP TAIL)
├── sim-red.xml                  # File hoạt ảnh NetAnim riêng cho RED (hiển thị gói RED DROP)
├── netanim-icons/               # Icon PC, Server và trạng thái hàng đợi (bình thường / cảnh báo / rớt gói)
├── netanim-patch/               # Bản vá NetAnim (nền sáng mặc định, chuyển động gói mượt, hoạt ảnh rớt gói)
└── results/
    ├── experiment-summary.md    # Bảng tổng hợp Markdown cho 9 bài test
    ├── sweep-results.csv        # Dữ liệu toàn mạng (9 bài test × 3 chế độ)
    ├── sweep-per-router.csv     # Dữ liệu chi tiết từng router R1–R6
    ├── sweep-per-source.csv     # Dữ liệu tách riêng nguồn PC1 và PC2
    ├── theory-mm1-*.csv         # Bảng giải tích lý thuyết M/M/1
    └── plots/                   # Ảnh sơ đồ topo (00_) và 5 biểu đồ so sánh (01_..05_, PNG + SVG)
```

---

## 5. Hướng dẫn Chạy Nhanh (Linux + NS-3.47)

```bash
cd /path/to/queue-simulation

# 1. Vẽ lại sơ đồ mạng vuông góc 90° (results/plots/00_topology_diagram.png)
python3 draw_topology.py

# 2. Chạy riêng lẻ từng chế độ để xuất file hoạt ảnh NetAnim tương ứng
./run-sim.sh "--queueMode=mm1 --gamma1=1500 --gamma2=1500 --duration=6"       # -> sim-mm1.xml
./run-sim.sh "--queueMode=droptail --gamma1=2400 --gamma2=2400 --duration=6"  # -> sim-droptail.xml
./run-sim.sh "--queueMode=red --gamma1=2400 --gamma2=2400 --duration=6"       # -> sim-red.xml

# 3. Chạy toàn bộ 9 bài test trong test-cases.json (xuất CSV + experiment-summary.md + 5 biểu đồ)
python3 run_experiment.py --config test-cases.json --outDir results

#    Hoặc chỉ vẽ lại 5 biểu đồ từ CSV đã có:
python3 run_experiment.py --config test-cases.json --outDir results --plotsOnly

# 4. Chạy kiểm thử tích hợp (4/4 test)
python3 tests/check-model.py --binary ~/ns3/ns-3.47/build/scratch/multipath-queue/ns3.47-multipath-queue-default

# 5. Mở hoạt ảnh trực quan trên NetAnim (nạp sim-mm1.xml, sim-droptail.xml hoặc sim-red.xml)
~/ns3/netanim/build/netanim
```

> **Ghi chú về NetAnim:** Để NetAnim mặc định nền sáng, vẽ gói di chuyển mượt qua các nút chia nhánh và hiển thị biểu tượng rớt gói `DROP TAIL` / `RED DROP`, áp dụng bản vá trong [netanim-patch/apply-light-and-drops-patch.sh](netanim-patch/apply-light-and-drops-patch.sh) trước khi build NetAnim.
