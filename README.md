# Mạng hàng đợi hai nguồn — NS-3 / NetAnim

Mô hình theo sơ đồ hai PC, tám hàng đợi chính, hai liên kết BER và hai vòng báo lỗi để truyền lại:

```mermaid
flowchart LR
    PC1 --> R1
    PC1 --> R4
    PC1 --> R5
    PC2 --> R5
    R1 -->|BER| R2
    R2 --> R3
    R2 --> R7
    R4 --> R6
    R5 -->|BER| R6
    R6 --> R7
    R3 --> R8
    R7 --> R8
    R8 --> Server
    R2 -. NACK .-> R1
    R6 -. NACK .-> R5
```

- PC1 chọn nhánh trên / giữa / dưới; mỗi gói chỉ đi một nhánh. Mặc định chia đều.
- PC2 vào R5. R4 nhập vào R6. R2 chia sang R3 hoặc R7, mặc định 50/50.
- R3 và R7 nhập vào R8 rồi đến Server.
- BER nằm trên R1 → R2 và R5 → R6. Có thể đặt riêng hai BER.
- Khi PHY nhận phát hiện lỗi, NACK đi quanh đường vòng về bên gửi; bản dữ liệu lưu tại bên gửi được đưa lại vào **cùng FIFO** rồi truyền lại. Các vòng không hồi tiếp dữ liệu ngẫu nhiên.

ARQ dùng NACK, truyền theo kiểu pipelined, tối đa `maxRetries` lần truyền lại cho mỗi gói. Timeout xử lý NACK bị mất; NACK cũ được loại theo UID và số lần truyền. Khi nhận thành công, simulator giải phóng bản lưu trực tiếp, không mô phỏng ACK. Đây không phải stop-and-wait; không có cơ chế ACK hoặc lỗi phát hiện BER riêng. Gói hết lượt hoặc bị loại do FIFO đầy có thể mất.

Tám biểu tượng hàng đợi là tám tầng phục vụ chính, mỗi tầng có một FIFO dữ liệu đầu ra. Các chấm nhỏ là nút chia/nhập hoặc uốn cáp, với liên kết chuyển tiếp nhanh. `queueSize` là số gói **đang chờ**, chưa tính gói đang phát. Các cáp phụ vẫn có bộ đệm thiết bị NS-3.

Đầu vào Poisson; kích thước payload có phân bố mũ cắt tại 60.000 byte và giữ nguyên qua các hop/lần truyền lại. Vì bộ đệm hữu hạn, kích thước phục vụ tương quan và có ARQ, **không coi đây là mạng Jackson/M/M/1 chính xác**. Bảng lý thuyết của topology cũ đã được bỏ khỏi dữ liệu xuất.

## Chạy bằng Windows + WSL

Cần Ubuntu-24.04 với NS-3 tại `~/ns3/ns-3.47` và NetAnim đã build tại `~/ns3/netanim/build/netanim`.

Trong PowerShell tại thư mục repo:

```powershell
.\run-sim.ps1 -SimArgs "--duration=5 --topBer=1e-5 --bottomBer=1e-6 --arq=1 --pcap=0"
```

Script cập nhật mã trong `scratch`, chạy NS-3 rồi chép trace và CSV về repo. Đổi `-Distro` hoặc `-Ns3Dir` nếu môi trường khác.

Mở NetAnim từ thư mục repo để nạp trace mới:

```powershell
wsl -d Ubuntu-24.04 --cd "$PWD" -- /home/phan_thanh/ns3/netanim/build/netanim
```

Trong NetAnim, chọn **Open XML → multipath-queue.xml**, giảm tốc độ và bấm **Play**. Nguồn bắt đầu phát ở giây 1; mô phỏng mặc định dừng nguồn trước khi kết thúc 1 giây để mạng thoát gói. Khi chạy lại mô phỏng, cần mở lại XML trong NetAnim.

Để đường nối có màu xanh dương đậm, nét 2,2 px thay cho đường mờ mặc định, chạy trong WSL rồi mở lại NetAnim:

```bash
bash netanim-patch/apply-link-contrast-patch.sh ~/ns3/netanim
```

## Tham số chính

| Tham số | Mặc định | Ý nghĩa |
|---|---|---|
| `rate1`, `rate2` | `8Mbps` mỗi PC | Tải tổng của PC1 và PC2 |
| `splitTop`, `splitMiddle` | `1/3`, `1/3` | Tỷ lệ PC1 vào nhánh trên và giữa; phần còn lại vào dưới |
| `topToTop` | `0.5` | Tỷ lệ luồng trên đi qua R3; phần còn lại nhập R7 |
| `ber` | `1e-6` | BER mặc định cho cả hai liên kết |
| `topBer`, `bottomBer` | Theo `ber` | Ghi đè BER của từng nhánh |
| `arq`, `maxRetries` | `1`, `3` | Bật ARQ và giới hạn truyền lại |
| `arqTimeout` | `0.25` s | Timeout dự phòng cho NACK mất; phải lớn hơn thời gian truyền khung tối đa và đường vòng |
| `meanPacketSize` | `1000` byte | Tham số trung bình của phân bố payload trước cắt |
| `mwRate` | `20Mbps` | Tốc độ hai liên kết BER |
| `serviceRate` | `20Mbps` | Tốc độ sáu tầng phục vụ còn lại |
| `ethRate`, `fiberRate` | `100Mbps`, `1Gbps` | Cáp nguồn và cáp phụ/NACK |
| `queueSize` | `100p` | Số gói chờ trong FIFO thiết bị |
| `nodeScale` | `1.0` | Hệ số kích thước biểu tượng trong NetAnim |
| `layoutScale` | `1.5` | Hệ số giãn khoảng cách giữa các nút, độc lập với cỡ biểu tượng |
| `duration`, `drainTime` | `5`, `1` s | Thời lượng mô phỏng và khoảng thoát gói cuối |
| `animation`, `webAnim`, `pcap` | `1`, `1`, `0` | Xuất XML, JSON/JS và PCAP |

Ví dụ ép toàn bộ PC1 đi nhánh trên và so sánh khi tắt ARQ:

```powershell
.\run-sim.ps1 -SimArgs "--splitTop=1 --splitMiddle=0 --topBer=1e-4 --bottomBer=0 --arq=0"
```

`rate3` của phiên bản một PC/ba nguồn cũ đã được thay bằng các xác suất chia nhánh. `rate1` hiện là tải tổng của PC1, không phải tải riêng của một nhánh.

## Kết quả

- `multipath-queue.xml`, `multipath-routes.xml`: topology, gói tin, bộ đếm hàng đợi và route cho NetAnim.
- `results/source-results.csv`: tổng hợp đầu cuối theo PC, không cộng NACK/truyền lại vào số gói nguồn.
- `results/flow-results.csv`: từng luồng dữ liệu/địa chỉ đích.
- `results/link-results.csv`: số lần phát/nhận, loại do FIFO và BER trên từng đoạn cáp.
- `results/arq-results.csv`: lỗi, NACK, truyền lại, hết lượt và timeout của từng liên kết BER.
- `results/flowmon.xml`: FlowMonitor đầy đủ, gồm cả luồng NACK.
- `results/anim-trace.json`, `results/anim-data.js`: dữ liệu trace mới. Giao diện `animation.html` cũ còn tên nhánh, chỉ số biểu đồ và sơ đồ hàng đợi cố định của topology cũ; dùng **NetAnim** cho mô hình này.

`lostPackets` trong CSV đầu cuối là `TX - RX` ở lúc kết thúc, gồm cả gói còn trong mạng nếu khoảng thoát gói không đủ. Throughput tính trên khoảng từ giây 1 đến hết mô phỏng, gồm khoảng thoát gói; lambda nguồn tính trong khoảng nguồn hoạt động.

## Kiểm tra mô hình

Sau khi build, trong WSL:

```bash
python3 "/mnt/d/Cử nhân/CSTSL/queue-simulation/tests/check-model.py" \
  --binary ~/ns3/ns-3.47/build/scratch/ns3.47-multipath-queue-default
```

Kiểm tra tích hợp chạy binary NS-3 thật trong thư mục tạm: bảo toàn gói ở các chỗ chia/nhập, đường đi PC2, BER=0/1, NACK trên cả hai vòng, giới hạn truyền lại, BER độc lập từng nhánh, khả năng phục hồi bằng ARQ và loại gói khi FIFO đầy. Không cần thư viện Python ngoài.
