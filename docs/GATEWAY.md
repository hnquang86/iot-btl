# IoT Gateway cục bộ

Gateway chạy trên PC hoặc Raspberry Pi (Python 3.12 trở lên), đứng giữa các mạch và CoreIOT.

```mermaid
flowchart LR
  A["Node cảm biến"] -- ESP-NOW --> B["Node trung tâm"]
  B <-- "MQTT nội bộ :1883" --> G["Gateway<br/>SQLite, AI bất thường"]
  G <-- "Gateway API (MQTT)" --> C["CoreIOT"]
  W["Trình duyệt :8088"] <--> G
```

| Mã | Chức năng | File |
|---|---|---|
| T08 | Nhận MQTT từ nhiều thiết bị, chuyển lên CoreIOT, nhận RPC và phân phối về đúng thiết bị | `gateway.py`, `mqtt_server.py` |
| T09 | Isolation Forest phát hiện bất thường từ dữ liệu hai node | `detector.py`, `train_detector.py` |
| T10, N06 | Giao diện web giám sát, điều khiển, phát hiện và ghi sự kiện, xuất CSV | `web/index.html` |
| T15 | Đồng bộ danh sách thiết bị, telemetry, attribute, RPC với gateway trên CoreIOT; gửi bù khi mất mạng | `gateway.py`, `store.py` |

## Chạy

1. Trên CoreIOT, mở **Devices > IOT-ENV-GATEWAY** (đã bật *Là Gateway*), sao chép access token.
2. Nhấp đúp `CHAY_GATEWAY.bat`, dán token vào `config.toml`, lưu lại.
3. Chọn 1 nếu dùng mạch, hoặc 2–4 để dùng thiết bị giả lập. Giao diện mở tại http://127.0.0.1:8088.

Để mạch đi qua gateway: trên trang WiFi của mạch, đổi máy chủ CoreIOT thành địa chỉ IP của máy chạy gateway, và token thành
`token` của thiết bị trong `config.toml`. Không cần nạp lại firmware. Cho phép cổng 1883 trong tường lửa của máy (mạng riêng).

## Lưu ý

- Cấu hình trên CoreIOT là cấu hình gốc: khi nối lại, shared attribute của CoreIOT (kể cả chế độ quạt) ghi đè thay đổi cục bộ.
- OTA chỉ dùng khi mạch nối thẳng CoreIOT, gateway chưa chuyển tiếp firmware.
- Giao diện không có đăng nhập nên mặc định chỉ mở trên chính máy chạy gateway. MQTT nội bộ chưa mã hóa, chỉ dùng trong mạng tin cậy.
- Mô hình đi kèm học từ dữ liệu mô phỏng. Sau khi thu dữ liệu thật vài giờ, chạy lại:
  `python gateway/train_detector.py --db gateway/gateway.db --device IOT-ENV-MAIN`

Kiểm thử: `python -m unittest firmware/test/test_gateway.py`
