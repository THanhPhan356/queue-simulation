# Mô phỏng Mạng Hàng Đợi Đa Nhánh (NS-3 + Animation)

Mô phỏng mạng hàng đợi **M/M/1/K** gồm 3 nhánh từ `PC` đến `Server` bằng **NS-3**:

- **Nhánh 1**: `PC -> Br1-R1 -> Br2-R2 -> Br2-R3 -> Server`
- **Nhánh 2**: `PC -> Br2-R1 -> Br2-R2 -> Br2-R3 -> Server`
- **Nhánh 3**: `PC -> Br3-R1 -> Br3-R2 -> Br2-R3 -> Server`
- **Luồng gói**: đến theo quá trình **Poisson** (thời gian giữa các gói phân bố mũ), kích thước gói phân bố mũ (thời gian phục vụ hàm mũ).
- **Liên kết**: Ethernet `100 Mbps`, Fiber `1 Gbps`, Microwave `20 Mbps` (chỉ liên kết `Br2-R2 -> Br2-R3` có lỗi bit `BER` và tuỳ chọn ARQ).

---

## Cấu trúc thư mục

```text
multipath-queue-package/
├── animation.html                  # Trình xem animation HTML5 (mở trực tiếp bằng trình duyệt)
├── multipath-queue.cc              # Mã nguồn mô phỏng NS-3
├── multipath-queue.xml             # File trace NetAnim dựng sẵn (3 giây)
├── multipath-routes.xml            # Trace bảng định tuyến IPv4 cho NetAnim
├── run-sim.ps1                     # Script chạy lại mô phỏng qua WSL (Windows)
├── netanim-icons/                  # Icon node cho NetAnim (queue, pc, server)
│   ├── queue.png
│   ├── pc.png
│   └── server.png
├── netanim-patch/                  # Patch để NetAnim vẽ gói tin thành hình lá thư
│   ├── netanim-envelope.patch
│   └── apply-envelope-patch.sh
└── results/                        # Kết quả chạy sẵn (duration = 3s, rate = 8Mbps/nhánh)
    ├── anim-data.js                # Dữ liệu cho animation.html
    ├── anim-trace.json             # Dữ liệu trace JSON đầy đủ
    ├── flow-results.csv            # Bảng tổng hợp FlowMonitor
    └── flowmon.xml
```

---

## Cách 1: Xem Animation ngay trên trình duyệt (Không cần cài NS-3)

1. Giải nén file `.zip`.
2. Nhấp đúp mở **`animation.html`** bằng Chrome / Edge / Firefox.
3. Trang web tự nạp sẵn kết quả từ `results/anim-data.js`:
   - **Phím `Space` / Nút Phát-Tạm dừng**: điều khiển phát.
   - **Tốc độ**: mặc định `0.02x` để nhìn rõ từng gói bay qua các hàng đợi.
   - **Lọc nhánh**: bật/tắt `Nhánh 1`, `Nhánh 2`, `Nhánh 3`.
   - **Biểu đồ bên dưới**: click vào bất kỳ thời điểm nào để tua nhanh; bảng bên phải đối chiếu lý thuyết **M/M/1** với kết quả thực đo.
   - **Nút `Tải anim-trace.json`** (hoặc kéo thả file `.json`): dùng khi muốn xem kết quả của một lần chạy khác.

---

## Cách 2: Xem bằng NetAnim chính thức của NS-3 (có icon hàng đợi + gói lá thư)

### 2.1. Cài và build NetAnim (trên Ubuntu / WSL)
```bash
sudo apt update && sudo apt install -y qtbase5-dev qt5-qmake qtchooser build-essential git cmake
git clone https://gitlab.com/nsnam/netanim.git ~/ns3/netanim
```

### 2.2. Áp patch đổi gói tin thành hình lá thư (không còn dòng chữ metadata bay theo)
Chạy trong thư mục đã giải nén:
```bash
bash netanim-patch/apply-envelope-patch.sh ~/ns3/netanim
```

### 2.3. Mở file mô phỏng trong NetAnim
**Quan trọng:** chạy NetAnim **từ bên trong thư mục đã giải nén** để NetAnim nhận đúng đường dẫn icon `netanim-icons/*.png`:
```bash
cd /duong/dan/toi/multipath-queue-package
~/ns3/netanim/build/netanim
```
Trong cửa sổ NetAnim:
1. Bấm biểu tượng **Open XML** (góc trên bên trái) → chọn `multipath-queue.xml`.
2. Kéo thanh **`fast ─── slow`** sang phía **`slow`**.
3. Bấm **Play** (▶ màu xanh). Gói tin bắt đầu chạy từ `t = 1.0 s`.

*(Mẹo: nếu muốn xem trên hệ thống chưa áp patch vẫn chạy bình thường, chỉ khác hình mũi tên mặc định thay vì lá thư.)*

---

## Cách 3: Chạy lại mô phỏng NS-3 với tham số tuỳ chỉnh

### Trên Windows + WSL (1 lệnh PowerShell)
Mở PowerShell tại thư mục đã giải nén:
```powershell
.\run-sim.ps1 -SimArgs "--rate2=18Mbps --arq=1 --duration=5 --pcap=0" -OpenBrowser
```
Tuỳ chọn script:
- `-Distro "Ubuntu-24.04"` (đổi tên distro WSL nếu khác)
- `-Ns3Dir '$HOME/ns3/ns-3.47'` (đổi đường dẫn thư mục NS-3 trong WSL)
- `-OpenBrowser` (chạy xong tự mở `animation.html`)

### Trực tiếp trên Ubuntu / Linux
```bash
cp multipath-queue.cc ~/ns3/ns-3.47/scratch/
cp -r netanim-icons ~/ns3/ns-3.47/
cd ~/ns3/ns-3.47
./ns3 run "multipath-queue --rate1=8Mbps --rate2=18Mbps --arq=1 --duration=5 --pcap=0"
```

### Các tham số dòng lệnh chính của `multipath-queue.cc`
| Tham số | Mặc định | Ý nghĩa |
|---|---|---|
| `--rate1`, `--rate2`, `--rate3` | `8Mbps` | Tải phát của nhánh 1, 2, 3 |
| `--meanPacketSize` | `1000` | Kích thước payload trung bình (byte, phân bố mũ) |
| `--queueSize` | `100p` | Dung lượng hàng đợi DropTail `K` (vd: `50p`, `100p`) |
| `--ber` | `1e-6` | Tỉ lệ lỗi bit trên link `Br2-R2 -> Br2-R3` |
| `--arq` | `0` | Bật mô hình ARQ gần đúng trên link lỗi (`0`/`1`) |
| `--maxRetries` | `3` | Số lần truyền lại tối đa khi bật `--arq=1` |
| `--duration` | `20` | Thời gian mô phỏng (giây; khuyên dùng `3`–`5` cho NetAnim nhẹ) |
| `--pcap` | `1` | Ghi file `.pcap` (`0` để tắt cho nhanh và nhẹ đĩa) |
| `--animation` | `1` | Xuất `multipath-queue.xml` cho NetAnim (`0`/`1`) |
| `--webAnim` | `1` | Xuất `results/anim-trace.json` và `anim-data.js` (`0`/`1`) |
| `--animWindowStart` | `1.0` | Thời điểm bắt đầu ghi chi tiết từng gói cho `animation.html` |
| `--animWindow` | `1.5` | Độ dài cửa sổ ghi chi tiết từng gói (giây) |
