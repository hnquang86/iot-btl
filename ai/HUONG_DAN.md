# Huấn luyện mô hình TinyML (T05)

Mô hình nhận 7 mẫu gần nhất (30 giây), rút thành 8 đặc trưng rồi dự báo môi trường **30 giây sau** thuộc vùng
OFF, HOLD hay ON của quạt. Mạng 8-64-32-3, lượng tử hóa INT8, dung lượng 5.536 byte.

> Mô hình đi kèm của dự án gốc được huấn luyện bằng **dữ liệu mô phỏng**. Muốn trình bày T05 đầy đủ,
> hãy thu dữ liệu thật và huấn luyện lại theo các bước dưới đây.

## 1. Thu dữ liệu

Để hệ thống chạy vài giờ, có lúc nóng lên, nguội đi, quạt bật và tắt. Cần **ít nhất 3 phiên**
(mỗi lần khởi động lại node trung tâm là một phiên), nên có 6 phiên trở lên, và mỗi phiên phải đi qua cả ba vùng
OFF, HOLD, ON, vì script chia tập train/validation/test theo phiên. Sau đó:

```
.venv\Scripts\python ai\collect_from_coreiot.py --user <email> --hours 6 --output ai\data\that.jsonl
```

## 2. Gán nhãn từ kết quả thật sau 30 giây

```
.venv\Scripts\pip install -r ai\requirements.txt
.venv\Scripts\python ai\import_history.py ai\data\that.jsonl --label-source observed-future --output ai\data\that.csv
```

## 3. Huấn luyện và xuất INT8

```
.venv\Scripts\python ai\train_export.py --csv ai\data\that.csv --label-source observed-future --output-dir ai\candidate
```

Nếu TensorFlow không cài được trên Windows, chạy bước 2 và 3 trên Google Colab.
Script dừng lại nếu thiếu dữ liệu hoặc thiếu một trong ba lớp: khi đó cần thu thêm.

## 4. Đưa lên mạch

Chép `ai/candidate/firmware/include/dht_fan_model.h` và `fan_model_metadata.h` vào `firmware/node_main/include/`,
`ai/candidate/ml/models/fan_model_manifest.json` vào `ai/models/`, rồi nạp lại hoặc cập nhật qua OTA.
Độ chính xác và ma trận nhầm lẫn nằm trong file manifest.
