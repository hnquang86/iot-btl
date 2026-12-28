# Cấu hình CoreIOT

## Cách 1: tự động (khuyên dùng)

```
.venv\Scripts\python coreiot\provision.py --user email-cua-ban
```

Script tạo RuleChain, device profile `IOT-ENV`, thiết bị `IOT-ENV-MAIN`, các ngưỡng, dashboard và cảnh báo.
Nếu đăng nhập CoreIOT bằng Google thì thêm `--jwt` và dán JWT token (avatar > Security > Copy JWT token).
Script đã được thử trên ThingsBoard CE 4.0.1; các file JSON đã được tạo thành công trên CoreIOT (4.3.1.9).
CoreIOT giới hạn tần suất bản tin của mỗi thiết bị, không nên giảm chu kỳ gửi xuống dưới 5 giây.

Sau đó vào **Devices > IOT-ENV-MAIN > Copy access token** và dán vào `secrets.h`.

## Cách 2: làm bằng tay

1. **Rule chains > + > Import**: chọn `coreiot/rulechain.json`, bấm lưu.
2. **Device profiles > +**: tên `IOT-ENV`, Default rule chain là `IOT-ENV RuleChain`.
3. **Devices > +**: tên đúng là `IOT-ENV-MAIN`, profile `IOT-ENV`.
4. Mở thiết bị > **Attributes**:
   - Server attributes: `hi_on` = 41, `hi_off` = 39 (số), `auto_vent` = true (boolean).
   - Shared attributes: `fan_temp_on` = 30, `fan_temp_off` = 28, `fan_humi_on` = 75, `fan_humi_off` = 70,
     `fan_logic` = any, `fan_mode` = AI.
5. **Dashboards > + > Import**: chọn `coreiot/dashboard.json`.
6. **Notification center**: tạo Recipient, Template loại Alarm (Web), rồi Rule có Trigger là Alarm.

## Ý nghĩa các ngưỡng

| Khóa | Phạm vi | Tác dụng |
|---|---|---|
| `hi_on`, `hi_off` | Server | Chỉ số nóng (°C) để bật và tắt cảnh báo |
| `auto_vent` | Server | Cho phép server tự bật quạt khi quá nóng |
| `fan_temp_*`, `fan_humi_*`, `fan_logic`, `fan_mode` | Shared | Đẩy xuống mạch, lưu trong flash |

Chế độ AI chỉ dùng mô hình khi ngưỡng đúng bằng 30/28 °C, 75/70 %, `any`, vì mô hình được huấn luyện với bộ
ngưỡng này. Đổi ngưỡng thì mạch tự dùng luật ngưỡng thường.

Khi demo, có thể hạ `hi_on` và `hi_off` xuống sát chỉ số nóng hiện tại để kích hoạt cảnh báo mà không cần làm nóng cảm biến.

## Cập nhật firmware OTA (T14)

1. Sửa `FW_VERSION` trong `firmware/node_main/include/version.h`, ví dụ `1.1.0`.
2. Chạy `NAP_CODE.bat`, chọn 3 để tạo `firmware.bin`.
3. CoreIOT > **Advanced features > OTA updates > +**: Title `IOT_ENV_MAIN`, Version `1.1.0`
   (phải trùng `FW_VERSION`), profile `IOT-ENV`, Checksum algorithm `SHA-256`, chọn file `firmware.bin`.
4. **Devices > IOT-ENV-MAIN > Edit > Assigned firmware**: chọn gói vừa tạo.
5. Theo dõi `fw_state` trong Latest telemetry: DOWNLOADING, DOWNLOADED, VERIFIED, UPDATING, UPDATED.

`firmware.bin` chứa token và mật khẩu trong `secrets.h`: không đưa lên GitHub, không gửi cho người khác.
