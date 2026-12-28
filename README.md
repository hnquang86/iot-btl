# Hệ thống giám sát môi trường và điều khiển quạt thông gió dự báo

Bài tập lớn môn Internet of Things. Hai mạch YoloUNO (ESP32-S3) đo nhiệt độ, độ ẩm ở hai vị trí,
liên lạc bằng ESP-NOW. Node trung tâm chạy TinyML dự báo trước 30 giây để bật quạt, gửi dữ liệu lên
CoreIOT; RuleChain tính chỉ số nóng, cảnh báo và ra lệnh thông gió ngược về mạch. Một IoT Gateway trên PC tổng hợp
dữ liệu, gửi bù khi mất Internet, phát hiện dữ liệu bất thường bằng AI và cho điều khiển trong mạng nội bộ.

```mermaid
flowchart LR
  A["Node cảm biến từ xa<br/>YoloUNO + DHT20"] -- "ESP-NOW" --> B["Node trung tâm<br/>YoloUNO + DHT20 + TinyML"]
  B -- "ACK, trạng thái quạt" --> A
  B -- "GPIO10" --> C["Relay + quạt"]
  B <-- "MQTT nội bộ" --> G["IoT Gateway trên PC<br/>AI bất thường, SQLite, web"]
  G <-- "Gateway API" --> D["CoreIOT<br/>RuleChain, dashboard, cảnh báo"]
  B <-. "nối thẳng: MQTT, OTA" .-> D
  E["Trình duyệt cùng Wi-Fi"] <-- "HTTP, WebSocket" --> B
```

> **Trạng thái:** firmware biên dịch được cho ESP32-S3 và đã chạy đúng trong mô phỏng trên máy tính.
> RuleChain, dashboard và cảnh báo đã chạy trên app.coreiot.io với **dữ liệu mô phỏng**.
> Các số liệu đều là mô phỏng, **chưa phải số đo trên mạch YoloUNO**.

**[Dashboard CoreIOT công khai](https://app.coreiot.io/dashboard/ac3b77e0-027e-11f2-8fe6-7156cc51e5cc?publicId=261d8a30-d29b-11f1-9298-f795494fee72)**

![Giao diện gateway với dữ liệu mô phỏng](docs/anh/gateway.png)

![Dashboard CoreIOT với dữ liệu mô phỏng](docs/anh/dashboard-coreiot.png)
![RuleChain](docs/anh/rulechain-coreiot.png)

## Yếu tố công nghệ

| Mã | Nội dung | Nơi hiện thực |
|---|---|---|
| T04 | TinyML INT8 trên ESP32-S3 | `firmware/node_main/src/tinyml.cpp` |
| T05 | Thu dữ liệu, huấn luyện, export | `ai/` |
| T06 | ESP-NOW hai chiều | `firmware/shared/espnow_protocol.h`, `firmware/node_sensor/`, `espnow_link.cpp` |
| T07 | Webserver trên thiết bị | `firmware/node_main/src/web_server.cpp`, `data/` |
| T08, T09, T10, T15 | IoT Gateway: tổng hợp, AI bất thường, giao diện, đồng bộ CoreIOT | `gateway/`, xem [docs/GATEWAY.md](docs/GATEWAY.md) |
| N06 | Dashboard riêng, phát hiện và ghi nhận sự kiện | `gateway/web/index.html`, `gateway/gateway.py` |
| T11 | Dashboard, giám sát, điều khiển | `coreiot/dashboard.json` |
| T12 | RuleChain | `coreiot/rulechain.json` |
| T13 | Cảnh báo notification | `coreiot/provision.py` |
| T14 | OTA qua CoreIOT | `firmware/node_main/src/coreiot_client.cpp` |

## Cài đặt trên Windows

1. Giải nén vào thư mục có đường dẫn ngắn, không dấu, ví dụ `C:\iot-btl`.
2. Nhấp đúp `CAI_DAT.bat` (cài Git, Python, VS Code, PlatformIO).
3. Tạo cấu hình CoreIOT theo [docs/COREIOT.md](docs/COREIOT.md) và lấy access token.
4. Mở `firmware/node_main/include/secrets.h`, điền token và đổi hai mật khẩu mặc định.
5. Đấu nối theo [docs/DAU_NOI.md](docs/DAU_NOI.md).
6. Cắm từng mạch, chạy `NAP_CODE.bat`: chọn 1 cho node trung tâm, 2 cho node cảm biến. Lần đầu tải bộ biên dịch khá lâu.

## Vận hành

1. Bật node trung tâm. Lần đầu mạch phát Wi-Fi `IOT-ENV-SETUP`; kết nối rồi mở `http://192.168.4.1`,
   vào Settings > WiFi để nhập Wi-Fi 2.4 GHz.
2. Xem địa chỉ IP trên Serial Monitor (`NAP_CODE.bat`, chọn 4), mở `http://<IP>` bằng tài khoản trong `secrets.h`.
3. Bật node cảm biến. Mạch tự dò kênh Wi-Fi của node trung tâm; đèn xanh lá là đã liên lạc được.

Dấu hiệu chạy đúng trên Serial: `[COREIOT] Da ket noi`, `[ESPNOW] node=... seq=...`, `[AI] ... status=ready`.
Giữ nút BOOT hơn 2 giây để xóa toàn bộ cấu hình.

## Chạy IoT Gateway

Nhấp đúp `CHAY_GATEWAY.bat`, dán token của thiết bị `IOT-ENV-GATEWAY`, chọn dùng mạch hoặc thiết bị giả lập.
Giao diện: http://127.0.0.1:8088. Chi tiết: [docs/GATEWAY.md](docs/GATEWAY.md).

## Kiểm thử và đo đạc

- Kiểm thử giao thức: `cd firmware/test && g++ -std=c++17 -I../shared test_protocol.cpp -o test_protocol && ./test_protocol`
- Kiểm thử gateway: `python -m unittest firmware/test/test_gateway.py`
- Mô phỏng (Linux): `firmware/test/host/` chạy mã CoreIOT, bộ điều khiển quạt và mô hình thật với cảm biến giả lập.
- So sánh chế độ AI và AUTO (Linux): `python firmware/test/so_sanh_che_do.py --sim firmware/test/host/sim-1.0.0 --ket-qua kq/r.json`
- Đo số liệu cho báo cáo: `.venv\Scripts\python tools\do_dac.py --user <email>`
- Huấn luyện lại mô hình: [ai/HUONG_DAN.md](ai/HUONG_DAN.md)

## Dự án nền

Bài tập lớn phát triển tiếp từ [SangNguyen-232/IoT-Env-Monitor](https://github.com/SangNguyen-232/IoT-Env-Monitor)
do Văn Sang và Hồ Nhật Quảng cùng thực hiện trước đó (MIT License, xem [LICENSE](LICENSE)).

- **Đã có:** đọc cảm biến, LCD, điều khiển quạt, webserver nội bộ, mô hình TinyML và script huấn luyện.
- **Bổ sung:** kết nối CoreIOT (MQTT, RPC, attribute, gửi bù), OTA qua CoreIOT, node cảm biến ESP-NOW,
  IoT Gateway, RuleChain, dashboard, cảnh báo, công cụ thu dữ liệu và đo đạc.
- **Loại bỏ:** server Node.js, PostgreSQL và Cloudflare của dự án gốc.
- Thư viện TensorFlow Lite đi kèm được sửa hai chỗ để biên dịch với GCC 14
  (`flatbuffers/stl_emulation.h`, `micro/compatibility.h`).
