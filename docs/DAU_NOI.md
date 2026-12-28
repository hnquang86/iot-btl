# Đấu nối phần cứng

Ngắt nguồn trước khi nối dây. Nếu quạt dùng điện 220 V thì phải nhờ người có chuyên môn đấu;
khi demo nên dùng quạt 5 V hoặc 12 V.

## Node trung tâm

| Thiết bị | Chân thiết bị | YoloUNO | Ghi chú |
|---|---|---|---|
| DHT20 | SDA / SCL / VCC / GND | GPIO11 / GPIO12 / 3V3 / GND | I2C, địa chỉ 0x38 |
| LCD 1602 I2C | SDA / SCL / VCC / GND | GPIO11 / GPIO12 / 5V / GND | địa chỉ 0x27; không bắt buộc |
| Cảm biến độ ẩm đất | AO | GPIO2 | không bắt buộc |
| Module relay | IN | GPIO10 | kích mức cao |
| LED RGB, LED đơn | có sẵn trên mạch | GPIO45, GPIO48 | |

Quạt lấy nguồn riêng, đi qua tiếp điểm COM và NO của relay. Không cấp nguồn quạt từ chân GPIO.
Module LCD cấp 5 V có thể kéo SDA/SCL lên 5 V: nên dùng loại 3.3 V hoặc thêm mạch chuyển mức.

## Node cảm biến từ xa

| Thiết bị | Chân thiết bị | YoloUNO |
|---|---|---|
| DHT20 | SDA / SCL / VCC / GND | GPIO11 / GPIO12 / 3V3 / GND |

Đèn trên node cảm biến: xanh lá là bình thường, xanh dương là quạt đang chạy, đỏ là server yêu cầu
thông gió, vàng là lỗi cảm biến, tím là mất liên lạc.
