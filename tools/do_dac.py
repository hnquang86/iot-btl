"""Đo đạc hệ thống thật để điền bảng kết quả đo (Chương 4) của báo cáo.

    python tools/do_dac.py --user email --samples 50 --hours 1

Kết quả ghi ra tools/ket_qua/: so_lieu_tho.csv (từng lần đo) và bang_ket_qua.md (trung bình, min, max).
Độ trễ cảm biến -> CoreIOT so giờ mạch (NTP) với giờ máy tính: hãy đồng bộ giờ Windows trước khi đo.
"""
from __future__ import annotations

import argparse
import csv
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "coreiot"))
from provision import DEVICE, login, login_arguments  # noqa: E402


def measure_uplink(api, device_id: str, count: int, poll: float = 0.15) -> list[float]:
    """Thời điểm đọc được mẫu trên server trừ thời điểm lấy mẫu trên mạch."""
    path = f"/api/plugins/telemetry/DEVICE/{device_id}/values/timeseries"
    last, delays, deadline = None, [], time.time() + count * 15 + 30
    while len(delays) < count and time.time() < deadline:
        point = api("GET", path, keys="sample_seq").get("sample_seq", [{}])[0]
        now = time.time() * 1000
        if point.get("ts") and point["ts"] != last:
            if last is not None:
                delays.append(now - point["ts"])
            last = point["ts"]
        time.sleep(poll)
    return delays


def measure_rpc(api, device_id: str, count: int) -> tuple[list[float], int]:
    delays, failed = [], 0
    for _ in range(count):
        start = time.perf_counter()
        try:
            api("POST", f"/api/rpc/twoway/{device_id}", {"method": "ping", "params": {}, "timeout": 5000})
            delays.append((time.perf_counter() - start) * 1000)
        except RuntimeError:
            failed += 1
        time.sleep(0.5)
    return delays, failed


def history(api, device_id: str, key: str, hours: float) -> list[float]:
    end = int(time.time() * 1000)
    data = api("GET", f"/api/plugins/telemetry/DEVICE/{device_id}/values/timeseries", keys=key,
               startTs=end - int(hours * 3600_000), endTs=end, limit=50000, agg="NONE")
    return [float(p["value"]) for p in data.get(key, [])]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    login_arguments(parser)
    parser.add_argument("--samples", type=int, default=50, help="số lần đo độ trễ")
    parser.add_argument("--hours", type=float, default=1, help="khoảng dữ liệu dùng cho các chỉ số lấy từ telemetry")
    args = parser.parse_args()
    api = login(args)
    device = api.find("/api/tenant/devices", DEVICE)
    if not device:
        raise RuntimeError(f"Không thấy thiết bị {DEVICE}")
    device_id = device["id"]["id"]

    print("Đo độ trễ điều khiển (RPC)...")
    rpc, failed = measure_rpc(api, device_id, args.samples)
    if not rpc:
        raise RuntimeError("Thiết bị không trả lời: hãy kiểm tra mạch đang nối CoreIOT")
    print("Đo độ trễ cảm biến -> CoreIOT (khoảng", args.samples * 5, "giây)...")
    results = {
        "Độ trễ cảm biến → CoreIOT (ms)": measure_uplink(api, device_id, args.samples),
        "Độ trễ điều khiển khứ hồi, RPC (ms)": rpc,
        "RTT ESP-NOW (ms)": [v for v in history(api, device_id, "remote_rtt_ms", args.hours) if v > 0],
        "RSSI ESP-NOW (dBm)": history(api, device_id, "remote_rssi", args.hours),
        "Thời gian suy luận TinyML (ms)": history(api, device_id, "ai_inference_ms", args.hours),
        "Thời gian tải OTA (s)": [v / 1000 for v in history(api, device_id, "ota_download_ms", 24 * 7)],
    }

    folder = ROOT / "tools" / "ket_qua"
    folder.mkdir(parents=True, exist_ok=True)
    with (folder / "so_lieu_tho.csv").open("w", newline="", encoding="utf-8-sig") as handle:
        writer = csv.writer(handle)
        writer.writerow(["chi_so", "lan_do", "gia_tri"])
        for name, values in results.items():
            writer.writerows([name, i, round(v, 3)] for i, v in enumerate(values, 1))
    lines = ["| Chỉ số đo | Số lần đo | Trung bình | Min | Max |", "|---|---|---|---|---|"]
    for name, values in results.items():
        lines.append(f"| {name} | {len(values)} | {sum(values) / len(values):.2f} | {min(values):.2f} | {max(values):.2f} |"
                     if values else f"| {name} | 0 | chưa có dữ liệu | | |")
    # Bộ đếm mất gói là số cộng dồn từ lúc node trung tâm khởi động nên lấy giá trị mới nhất.
    latest = api("GET", f"/api/plugins/telemetry/DEVICE/{device_id}/values/timeseries",
                 keys="remote_received,remote_lost,remote_tx_total,remote_ack_total")
    value = {k: int(float(v[0]["value"])) for k, v in latest.items() if v and v[0]["value"] is not None}
    total = value.get("remote_received", 0) + value.get("remote_lost", 0)
    if total:
        lines.append(f"\nMất mẫu ESP-NOW sau khi gửi lại: {value['remote_lost']}/{total} = {100 * value['remote_lost'] / total:.2f}%")
    if value.get("remote_tx_total"):
        sent, acked = value["remote_tx_total"], value["remote_ack_total"]
        lines.append(f"\nLần phát không nhận được ACK: {sent - acked}/{sent} = {100 * (sent - acked) / sent:.2f}%")
    lines.append(f"\nRPC không trả lời: {failed}/{args.samples}")
    report = "\n".join(lines) + "\n"
    (folder / "bang_ket_qua.md").write_text(report, encoding="utf-8")
    print("\n" + report + "\nĐã lưu vào", folder)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, OSError) as error:
        print("Lỗi:", error, file=sys.stderr)
        raise SystemExit(1)
