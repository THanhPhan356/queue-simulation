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

Bộ 9 bài test được cấu hình khai báo trong [test-cases.json](test-cases.json) với các cặp $(\gamma_1, \gamma_2)$ khác nhau và tăng dần (xen kẽ tải cân bằng, lệch `PC1 > PC2` và lệch `PC2 > PC1`), chạy trung bình qua **5 seed**, thời lượng `14 s` (bỏ `1 s` đầu warmup):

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
| **TC1** | (400, 400) | 0.20 | 1.07 | 1.15 | 1.15 | 1.15 | 0.00 | 0.00 | 6.39 / 6.40 | 0.06 / 0.05 |
| **TC2** | (1000, 600) | 0.35 | 1.16 | 1.26 | 1.26 | 1.26 | 0.00 | 0.00 | 12.75 / 12.83 | 0.21 / 0.21 |
| **TC3** | (800, 1400) | 0.61 | 1.69 | 1.78 | 1.78 | 1.79 | 0.00 | 0.00 | 17.54 / 17.68 | 0.98 / 0.99 |
| **TC4** | (1500, 1500) | 0.74 | 2.08 | 2.11 | 2.11 | 2.12 | 0.02 | 0.04 | 23.93 / 24.00 | 2.16 / 2.19 |
| **TC5** | (1400, 1900) | 0.87 | 3.32 | 3.17 | 2.96 | 2.92 | 0.39 | 0.63 | 26.22 / 26.33 | 4.90 / 4.69 |
| **TC6** | (2200, 1800) | 0.95 | 6.08 | 5.90 | 3.54 | 3.38 | 1.38 | 1.76 | 31.49 / 31.54 | 7.96 / 7.23 |
| **TC7** | (2000, 2400) | 1.13 | $\infty$ | — | 5.43 | 4.62 | 8.54 | 8.30 | 32.53 / 32.49 | 15.39 / 12.25 |
| **TC8** | (2400, 2600) | 1.26 | $\infty$ | — | 5.83 | 4.90 | 14.23 | 13.38 | 34.98 / 34.95 | 17.74 / 13.91 |
| **TC9** | (2600, 3000) | 1.43 | $\infty$ | — | 6.15 | 5.09 | 21.08 | 19.22 | 36.56 / 36.52 | 19.11 / 14.87 |

### 3.2. Độ trễ trung bình toàn mạng

![So sánh độ trễ trung bình toàn mạng](results/plots/01_mean_delay.png)

- `TC1–TC4`: Lý thuyết M/M/1, NS-3 M/M/1, DropTail và RED trùng sát nhau (`1.07–2.12 ms`), xác nhận mô phỏng khớp giải tích.
- `TC5–TC6`: M/M/1 tăng dựng đứng lên `6.08 ms`, trong khi đệm hữu hạn $K=20$ giữ trễ ở mức `3.38–3.54 ms`.
- `TC7–TC9`: M/M/1 phân kỳ ($\to \infty$); **RED giảm ~15–17% độ trễ so với DropTail** (`5.09 ms` so với `6.15 ms` tại `TC9`).
- **Nguyên nhân sai số giữa lý thuyết M/M/1 và NS-3 (`TC1–TC6`):** Trên NS-3, mỗi gói tin **giữ nguyên kích thước qua mọi hop** (ví dụ `R2 → R5 → R6`), nên thời gian phục vụ giữa các router nối tiếp có tương quan — vi phạm nhẹ giả định độc lập kích thước gói (**Kleinrock Independence**) của định lý Jackson lý tưởng. Kết hợp với thời lượng mô phỏng hữu hạn và dao động mẫu qua 5 seed, độ trễ M/M/1 trên NS-3 lệch nhẹ so với giải tích (~1–8% ở `TC1–TC6`, ví dụ `5.90 ms` vs `6.08 ms` tại `TC6`), trong khi vẫn bám sát xu hướng lý thuyết.

### 3.3. Tỉ lệ mất gói (Packet Loss Ratio)

![So sánh tỉ lệ mất gói](results/plots/02_packet_loss.png)

- `TC1–TC4`: Hầu như không mất gói (`~0%`).
- `TC5–TC6`: **RED chủ động hủy sớm** khi hàng đợi vượt `min_th = 5`, nên tỉ lệ rớt của RED nhỉnh hơn DropTail (`0.63%` vs `0.39%` ở `TC5`; `1.76%` vs `1.38%` ở `TC6`).
- `TC7–TC9`: Với nguồn UDP không hồi tiếp tốc độ, khi quá tải cả DropTail và RED đều rớt mạnh (`~8.3% → 21.1%`) do bị ràng buộc bởi cân bằng lưu lượng tại nút cổ chai `R5` ($(\lambda_5 - \mu_5)/\lambda_5$). Dù Goodput theo byte gần như bằng nhau (`36.56` vs `36.52 Mbps` tại `TC9`), tỉ lệ rớt *theo số gói* của RED thấp hơn nhẹ (`19.22%` vs `21.08%`, tức `4523` vs `4414 pps` qua được) vì `RedQueueDisc` của NS-3 đánh trọng số xác suất hủy theo kích thước gói (ưu tiên hủy gói lớn); lợi ích cốt lõi của RED ở vùng này vẫn là **giảm ~15–17% độ trễ nhờ ghìm $L_q < max_{th}$ mà không đánh đổi Goodput**.

### 3.4. Thông lượng hữu ích (Goodput)

![So sánh thông lượng hữu ích](results/plots/03_goodput.png)

- Đường **DropTail** và **RED** gần như **trùng khít hoàn toàn** qua cả 9 bài test (`36.56` vs `36.52 Mbps` tại `TC9`) $\Rightarrow$ RED giảm sâu độ trễ mà **không đánh đổi thông lượng**.
- Sau `TC6`, Goodput tách khỏi đường tải phát lý tưởng do `R5` bão hòa 20 Mbps; tuy nhiên vẫn tăng nhẹ từ `32.5` lên `36.56 Mbps` nhờ nhánh quang `R1` (1 Gbps) và nhánh `R2 → R3` còn dư băng thông.

### 3.5. Chiều dài hàng đợi trung bình $L_q$ tại nút cổ chai `R5` (& `R3`)

![Chiều dài hàng đợi tại nút cổ chai R5 và R3](results/plots/04_bottleneck_queues.png)

- `R3` luôn thấp (`< 2.3 gói`), xác nhận **`R5` là nút cổ chai chi phối toàn mạng**.
- Khi quá tải (`TC7–TC9`), **DropTail** để hàng đợi `R5` đầy sát trần `K = 20` (`15.4 → 19.1 gói`), còn **RED** ghìm hàng đợi trung bình nằm dưới ngưỡng `max_th = 15` (`12.3 → 14.9 gói`) — nguyên nhân trực tiếp giúp RED giảm trễ.

### 3.6. So sánh riêng 2 nguồn `PC1` ($\gamma_1$) và `PC2` ($\gamma_2$)

![So sánh riêng PC1 và PC2 dưới DropTail và RED](results/plots/05_pc1_vs_pc2.png)

- Do **85% lưu lượng của `PC2`** đổ vào nút cổ chai `R5` (so với chỉ **35% từ `PC1`**), `PC2` chịu trễ và mất gói nặng gấp **~2.3–2.4 lần `PC1`** khi quá tải (`TC9` DropTail: `PC2` trễ `8.70 ms` / mất `29.05%` vs `PC1` trễ `3.78 ms` / mất `11.87%`).
- `PC2` cũng là nguồn hưởng lợi rõ rệt nhất từ RED (giảm trễ từ `8.70 ms` xuống `7.00 ms` tại `TC9`, tiết kiệm `1.70 ms`).

### 3.7. Khảo sát dung lượng bộ đệm $K$ (Bufferbloat — `TC8`)

![Khảo sát dung lượng bộ đệm K tại TC8](results/plots/06_buffer_sensitivity.png)

| $K$ (gói) | Delay DT / RED (ms) | Loss DT / RED (%) | Goodput DT / RED (Mbps) | $L_q$ R5 DT / RED |
|---:|---:|---:|---:|---:|
| **10** | 3.60 / 3.45 | 15.10 / 14.88 | 34.71 / 34.72 | 8.19 / 7.56 |
| **20** | 5.83 / 4.90 | 14.23 / 13.38 | 34.98 / 34.95 | 17.74 / 13.91 |
| **40** | 10.50 / 4.80 | 14.19 / 13.10 | 35.00 / 34.89 | 37.74 / 13.56 |
| **60** | 15.11 / 4.80 | 14.05 / 13.10 | 35.02 / 34.89 | 57.74 / 13.56 |

- Minh họa rõ hiện tượng **bufferbloat**: tăng $K$ từ `10 → 60` khiến độ trễ DropTail tăng vọt **4.2×** (`3.60 → 15.11 ms`, `Lq R5` từ `8.19 → 57.74`), trong khi Goodput gần như đi ngang (`34.71 → 35.02 Mbps`, chỉ +`0.31 Mbps`).
- **RED** ghìm chặt `Lq R5 ≈ 13.6–13.9 gói` bất chấp kích thước đệm lớn (`K = 20, 40, 60`), giữ độ trễ ổn định ở `4.80–4.90 ms` (**giảm 68% độ trễ** so với DropTail tại `K = 60`).

### 3.8. Khảo sát ngưỡng RED (`TC6` & `TC8`, $K = 20\text{ gói}$)

![Khảo sát tham số ngưỡng RED](results/plots/07_red_thresholds.png)

| Bài test | Cấu hình | Delay (ms) | Loss (%) | Goodput (Mbps) | $L_q$ R5 | Early / Overflow Drops R5 |
|---|---|---:|---:|---:|---:|---:|
| **TC6** | RED gắt (2/10, 0.2) | 2.93 | 2.80 | 31.17 | 5.47 | 1213 / 40 |
| **TC6** | RED chuẩn (5/15, 0.1) | 3.38 | 1.76 | 31.54 | 7.23 | 478 / 316 |
| **TC6** | RED lỏng (10/18, 0.05) | 3.56 | 1.46 | 31.65 | 7.99 | 74 / 585 |
| **TC6** | DropTail (K=20p) | 3.54 | 1.38 | 31.49 | 7.96 | 0 / 628 |
| **TC8** | RED gắt (2/10, 0.2) | 3.78 | 13.64 | 34.66 | 9.08 | 7360 / 127 |
| **TC8** | RED chuẩn (5/15, 0.1) | 4.90 | 13.38 | 34.95 | 13.91 | 5779 / 1604 |
| **TC8** | RED lỏng (10/18, 0.05) | 5.68 | 14.08 | 35.03 | 17.13 | 2512 / 5253 |
| **TC8** | DropTail (K=20p) | 5.83 | 14.23 | 34.98 | 17.74 | 0 / 7872 |

- **RED gắt (`2/10, 0.2`)** cho trễ thấp nhất (`2.93 / 3.78 ms`) nhưng hủy sớm quá mạnh ở cận bão hòa `TC6` (`2.80%` loss, giảm nhẹ Goodput); **RED lỏng (`10/18, 0.05`)** can thiệp rất muộn (chỉ `74` early drop tại `TC6`) nên hành xử gần giống DropTail.
- **RED chuẩn (`5/15, 0.1`)** là điểm cân bằng hợp lý nhất: giữ loss `TC6` thấp (`1.76%`), Goodput cao (`31.54 / 34.95 Mbps`) và vẫn giảm rõ độ trễ ở vùng quá tải (`4.90 ms` vs `5.83 ms` tại `TC8`).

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
├── test-cases.json              # Cấu hình 9 bài test (γ₁, γ₂) và khảo sát độ nhạy (K, ngưỡng RED)
├── run_experiment.py            # Tự động chạy sweep 5 seed + khảo sát độ nhạy, tính M/M/1 & vẽ 7 biểu đồ
├── draw_topology.py             # Sinh sơ đồ mạng vuông góc 90° (SVG + PNG)
├── run-sim.sh / run-sim.ps1     # Script biên dịch & chạy nhanh 1 kịch bản đơn lẻ
├── tests/check-model.py         # Bộ kiểm thử tích hợp (5/5 test: cân bằng lưu lượng, M/M/1, DropTail, RED, tải lệch)
├── sim-mm1.xml                  # File hoạt ảnh NetAnim riêng cho kịch bản M/M/1 (ổn định, không nghẽn)
├── sim-droptail.xml             # File hoạt ảnh NetAnim riêng cho DropTail (hiển thị gói DROP TAIL)
├── sim-red.xml                  # File hoạt ảnh NetAnim riêng cho RED (hiển thị gói RED DROP)
├── netanim-icons/               # Icon PC, Server và trạng thái hàng đợi (bình thường / cảnh báo / rớt gói)
├── netanim-patch/               # Bản vá NetAnim (nền sáng mặc định, chuyển động gói mượt, hoạt ảnh rớt gói)
└── results/
    ├── experiment-summary.md    # Bảng tổng hợp Markdown (9 bài test + khảo sát K & ngưỡng RED)
    ├── sweep-results.csv        # Dữ liệu toàn mạng (9 bài test × 3 chế độ, 5 seed)
    ├── sweep-per-router.csv     # Dữ liệu chi tiết từng router R1–R6
    ├── sweep-per-source.csv     # Dữ liệu tách riêng nguồn PC1 và PC2
    ├── sensitivity-buffer-k.csv # Khảo sát dung lượng bộ đệm K (bufferbloat tại TC8)
    ├── sensitivity-red-thresholds.csv # Khảo sát ngưỡng RED tại TC6 & TC8 (K = 20p)
    ├── theory-mm1-*.csv         # Bảng giải tích lý thuyết M/M/1
    └── plots/                   # Ảnh sơ đồ topo (00_) và 7 biểu đồ so sánh (01_..07_, PNG + SVG)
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

# 3. Chạy toàn bộ 9 bài test + khảo sát K/ngưỡng RED (5 seed, xuất CSV + summary + 7 biểu đồ)
python3 run_experiment.py --config test-cases.json --outDir results

#    Hoặc chỉ vẽ lại 7 biểu đồ từ CSV đã có:
python3 run_experiment.py --config test-cases.json --outDir results --plotsOnly

# 4. Chạy kiểm thử tích hợp (5/5 test)
python3 tests/check-model.py --binary ~/ns3/ns-3.47/build/scratch/multipath-queue/ns3.47-multipath-queue-default

# 5. Mở hoạt ảnh trực quan trên NetAnim (nạp sim-mm1.xml, sim-droptail.xml hoặc sim-red.xml)
~/ns3/netanim/build/netanim
```

> **Ghi chú về NetAnim:** Để NetAnim mặc định nền sáng, vẽ gói di chuyển mượt qua các nút chia nhánh và hiển thị biểu tượng rớt gói `DROP TAIL` / `RED DROP`, áp dụng bản vá trong [netanim-patch/apply-light-and-drops-patch.sh](netanim-patch/apply-light-and-drops-patch.sh) trước khi build NetAnim.
