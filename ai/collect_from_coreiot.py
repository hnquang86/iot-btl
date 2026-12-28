"""Tải dữ liệu cảm biến THẬT từ CoreIOT về file JSONL để huấn luyện lại mô hình (T05).

    python ai/collect_from_coreiot.py --user email --hours 6 --output ai/data/phien1.jsonl

Bước tiếp theo xem ai/HUONG_DAN.md.
"""
from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "coreiot"))
from provision import DEVICE, login, login_arguments  # noqa: E402

KEYS = ["temperature", "humidity", "boot_id", "sample_seq", "sampled_uptime_ms", "fan_on_at_sample"]


def fetch(api, device_id: str, start: int, end: int) -> dict[int, dict]:
    """Gom các khóa có cùng mốc thời gian thành một dòng."""
    rows: dict[int, dict] = {}
    step = 30 * 60 * 1000  # chia nhỏ để không vượt giới hạn số điểm mỗi lần gọi
    for begin in range(start, end, step):
        data = api("GET", f"/api/plugins/telemetry/DEVICE/{device_id}/values/timeseries", keys=",".join(KEYS),
                   startTs=begin, endTs=min(begin + step, end), limit=10000, agg="NONE")
        for key, points in data.items():
            for point in points:
                rows.setdefault(point["ts"], {})[key] = point["value"]
    return rows


def convert(rows: dict[int, dict], device_id: str) -> list[dict]:
    output = []
    for ts, row in sorted(rows.items()):
        if any(key not in row for key in KEYS):
            continue  # bản tin sự kiện hoặc lúc cảm biến lỗi
        seq, uptime = int(row["sample_seq"]), int(row["sampled_uptime_ms"])
        output.append({
            "device_id": device_id, "boot_id": row["boot_id"], "sample_seq": seq, "sampled_uptime_ms": uptime,
            "temperature": float(row["temperature"]), "humidity": float(row["humidity"]),
            "timestamp_real": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(ts / 1000)),
            # import_history.py đọc trạng thái quạt tại thời điểm lấy mẫu ở trường "ai".
            "ai": {"status": "ready", "sample_seq": seq, "sampled_uptime_ms": uptime,
                   "fan_on_at_sample": str(row["fan_on_at_sample"]).lower() == "true"},
        })
    return output


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    login_arguments(parser)
    parser.add_argument("--hours", type=float, default=6)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    api = login(args)
    device = api.find("/api/tenant/devices", DEVICE)
    if not device:
        raise RuntimeError(f"Không thấy thiết bị {DEVICE}")
    end = int(time.time() * 1000)
    rows = convert(fetch(api, device["id"]["id"], end - int(args.hours * 3600_000), end), DEVICE)
    if not rows:
        raise RuntimeError("Không có dữ liệu trong khoảng thời gian này")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", encoding="utf-8") as handle:
        handle.writelines(json.dumps(row) + "\n" for row in rows)
    print(f"Đã lưu {len(rows)} mẫu, {len({r['boot_id'] for r in rows})} phiên vào {args.output}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, OSError) as error:
        print("Lỗi:", error, file=sys.stderr)
        raise SystemExit(1)
