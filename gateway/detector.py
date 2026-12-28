"""AI trên gateway (T09): phát hiện dữ liệu bất thường bằng Isolation Forest.

Mô hình học dữ liệu bình thường của HAI node cùng lúc, nên nhận ra cả những lỗi mà từng node riêng lẻ không thấy:
cảm biến bị kẹt giá trị, nhảy vọt, trôi dần hoặc hai node lệch nhau bất thường.
"""
from __future__ import annotations

from collections import deque
from pathlib import Path

import joblib
import numpy as np
from sklearn.ensemble import IsolationForest

WINDOW = 12  # 12 mẫu x 5 giây = 1 phút
FEATURES = ["nhiệt độ thay đổi nhanh", "độ ẩm thay đổi nhanh", "node từ xa: nhiệt độ thay đổi nhanh", "node từ xa: độ ẩm thay đổi nhanh",
            "hai node lệch nhiệt độ", "hai node lệch độ ẩm", "nhiệt độ gần như đứng yên", "node từ xa gần như đứng yên",
            "xu hướng lệch giữa hai node"]
MODEL_PATH = Path(__file__).with_name("model.joblib")


def features(window: np.ndarray) -> np.ndarray:
    """window: (WINDOW, 4) gồm nhiệt độ, độ ẩm của node trung tâm rồi của node từ xa."""
    step = np.diff(window, axis=0)
    gap = window[:, 0] - window[:, 2]
    spread = np.log10(np.abs(step[:, [0, 2]]).mean(axis=0) + 1e-3)
    return np.array([*np.abs(step[-3:]).max(axis=0), gap[-3:].mean(), (window[-3:, 1] - window[-3:, 3]).mean(),
                     *spread, gap[-3:].mean() - gap[:3].mean()])


def simulate(rng: np.random.Generator, length: int) -> np.ndarray:
    """Một phiên bình thường: nhiệt độ phòng thay đổi chậm, hai node lệch nhau ít, có nhiễu cảm biến."""
    minutes = np.arange(length) / 12
    base_t, base_h = rng.uniform(25, 33), rng.uniform(55, 80)
    phase, period = rng.uniform(0, 2 * np.pi), rng.uniform(8, 40)
    t = base_t + rng.uniform(.2, 1.5) * np.sin(2 * np.pi * minutes / period + phase)
    h = base_h - rng.uniform(1, 3) * (t - base_t) + rng.uniform(0, 2) * np.sin(2 * np.pi * minutes / (period * 1.7))
    lag = rng.uniform(.2, .8)
    remote_t, remote_h = t * 1.0, h * 1.0
    for i in range(1, length):
        remote_t[i] = remote_t[i - 1] + lag * (t[i] - remote_t[i - 1])
        remote_h[i] = remote_h[i - 1] + lag * (h[i] - remote_h[i - 1])
    clean = np.stack([t, h, remote_t + rng.normal(.3, .5), remote_h + rng.normal(-1, 1.5)], axis=1)
    return np.round(clean + rng.normal(0, [.04, .15, .04, .15], (length, 4)), 2)


def inject(rng: np.random.Generator, data: np.ndarray, kind: str, start: int) -> np.ndarray:
    data, node = data.copy(), int(rng.integers(2)) * 2
    if kind == "nhảy vọt":
        data[start:start + 3, node] += rng.choice([-1, 1]) * rng.uniform(2.5, 8)
    elif kind == "kẹt giá trị":
        data[start:, node:node + 2] = data[start, node:node + 2]
    elif kind == "trôi dần":
        data[start:, node] += np.arange(len(data) - start) * rng.uniform(.12, .3)
    elif kind == "nóng cục bộ":
        data[start:, node] += (1 - np.exp(-np.arange(len(data) - start) / 4)) * rng.uniform(4, 8)
    return data


def windows(data: np.ndarray) -> np.ndarray:
    return np.array([features(data[i - WINDOW:i]) for i in range(WINDOW, len(data) + 1)])


class Detector:
    """Báo khi hai mẫu liên tiếp vượt ngưỡng, chỉ hết báo sau một phút bình thường để cảnh báo không nhấp nháy."""

    def __init__(self, bundle: dict):
        self.bundle, self.window = bundle, deque(maxlen=WINDOW)
        self.reset()

    @staticmethod
    def load(path: Path = MODEL_PATH) -> "Detector":
        return Detector(joblib.load(path))

    def reset(self) -> None:
        self.window.clear()
        self.hits, self.calm, self.active, self.reason = 0, 0, False, ""

    def update(self, reading: tuple[float, float, float, float]) -> dict | None:
        self.window.append(reading)
        if len(self.window) < WINDOW:
            return None
        row = features(np.array(self.window))
        score = float(-self.bundle["forest"].score_samples(row[None])[0])
        self.hits = self.hits + 1 if score > self.bundle["threshold"] else 0
        self.calm = 0 if self.hits else self.calm + 1
        if self.hits >= 2:
            z = np.abs(row - self.bundle["center"]) / self.bundle["scale"]
            self.active, self.reason = True, FEATURES[int(z.argmax())]
        elif self.calm >= WINDOW:
            self.active = False
        return {"score": round(score, 3), "threshold": round(self.bundle["threshold"], 3), "anomaly": self.active,
                "reason": self.reason}


def train(rng: np.random.Generator, normal: list[np.ndarray]) -> dict:
    """normal: các phiên bình thường. Ngưỡng lấy từ phần dữ liệu không dùng để huấn luyện."""
    split = max(1, int(len(normal) * .8))
    fit = np.vstack([windows(s) for s in normal[:split]])
    held = np.vstack([windows(s) for s in normal[split:]])
    forest = IsolationForest(n_estimators=150, max_samples=512, random_state=int(rng.integers(1 << 31))).fit(fit)
    center = np.median(fit, axis=0)
    return {"forest": forest, "threshold": float(np.quantile(-forest.score_samples(held), .998)), "center": center,
            "scale": np.median(np.abs(fit - center), axis=0) * 1.4826 + 1e-6, "windows": len(fit)}
