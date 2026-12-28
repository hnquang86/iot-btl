"""Huấn luyện và đánh giá mô hình phát hiện bất thường.

    python gateway/train_detector.py                    # dữ liệu mô phỏng
    python gateway/train_detector.py --db gateway/gateway.db --device IOT-ENV-MAIN   # thêm dữ liệu thật đã thu
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path

import joblib
import numpy as np

from detector import MODEL_PATH, WINDOW, inject, simulate, train, windows

KINDS = ["nhảy vọt", "kẹt giá trị", "trôi dần", "nóng cục bộ"]


def real_sessions(path: str, device: str) -> list[np.ndarray]:
    from store import Store
    keys, sessions, current, last = ("temperature", "humidity", "remote_temperature", "remote_humidity"), [], [], None
    for row in Store(path).samples(device, 0, 1_000_000):
        if any(key not in row for key in keys):
            continue
        if last and row["ts"] - last > 15000:
            sessions.append(np.array(current))
            current = []
        current.append([row[key] for key in keys])
        last = row["ts"]
    sessions.append(np.array(current))
    return [s for s in sessions if len(s) >= 5 * WINDOW]


def flags(bundle: dict, sessions: list[np.ndarray]) -> np.ndarray:
    """Cờ bất thường của mọi phiên (cùng độ dài), tính theo lô cho nhanh; cùng quy tắc báo với Detector."""
    rows = np.vstack([windows(s) for s in sessions])
    over = (-bundle["forest"].score_samples(rows) > bundle["threshold"]).reshape(len(sessions), -1)
    return over & np.pad(over[:, :-1], ((0, 0), (1, 0)))


def evaluate(bundle: dict, rng: np.random.Generator, episodes: int = 200) -> dict:
    length, start = 180, 90
    normal = flags(bundle, [simulate(rng, length) for _ in range(episodes)])
    result = {"bình thường": {"mau": normal.size, "bao_nham_phan_tram": round(100 * normal.mean(), 3)}}
    for kind in KINDS:
        hit = flags(bundle, [inject(rng, simulate(rng, length), kind, start) for _ in range(episodes)])[:, start - WINDOW + 1:]
        found = hit.any(axis=1)
        result[kind] = {"phien": episodes, "phat_hien_phan_tram": round(100 * found.mean(), 1),
                        "tre_trung_vi_giay": float(np.median(hit[found].argmax(axis=1)) * 5) if found.any() else None}
    return result


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--db")
    parser.add_argument("--device", default="IOT-ENV-MAIN")
    parser.add_argument("--seed", type=int, default=7)
    args = parser.parse_args()
    rng = np.random.default_rng(args.seed)
    normal = [simulate(rng, 240) for _ in range(150)]
    real = real_sessions(args.db, args.device) if args.db else []
    rng.shuffle(normal)
    bundle = train(rng, real + normal)
    joblib.dump(bundle, MODEL_PATH, compress=3)
    report = {"cua_so_huan_luyen": bundle["windows"], "phien_that": len(real), "nguong": round(bundle["threshold"], 4),
              "danh_gia_tren_du_lieu_mo_phong": evaluate(bundle, np.random.default_rng(args.seed + 1000))}
    Path(__file__).with_name("model_report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
