"""So sánh chế độ AI và AUTO trên firmware mô phỏng, cùng điều kiện phòng, chu kỳ 5 giây như thật.

    python firmware/test/so_sanh_che_do.py --sim firmware/test/host/sim-1.0.0 --ket-qua ket_qua.json   (Linux)
"""
import argparse
import asyncio
import json
import os
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "gateway"))
from mqtt_server import DeviceServer  # noqa: E402

# Tên: nhiệt độ và độ ẩm mà phòng tiến tới khi quạt tắt
ROOMS = {"P1": (30.6, 74), "P2": (31.5, 74), "P3": (33.0, 72), "P4": (29.0, 78), "P5": (30.2, 71), "P6": (29.7, 73)}
CONFIG = {"fan_temp_on": 30, "fan_temp_off": 28, "fan_humi_on": 75, "fan_humi_off": 70, "fan_logic": "any"}


async def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sim", type=Path, required=True)
    parser.add_argument("--ket-qua", type=Path, required=True)
    parser.add_argument("--so-mau", type=int, default=100)
    parser.add_argument("--chu-ky", type=int, default=5000)
    args = parser.parse_args()
    runs = {f"{room}-{mode}": [] for room in ROOMS for mode in ("AUTO", "AI")}

    async def on_message(name, topic, payload):
        if topic.startswith("v1/devices/me/attributes/request/"):
            shared = {"shared": {**CONFIG, "fan_mode": name.split("-")[1]}}
            server.clients[name].publish(topic.replace("/request/", "/response/"), json.dumps(shared).encode())
        elif topic == "v1/devices/me/telemetry":
            item = json.loads(payload)
            if "values" in item:
                runs[name].append({"nhan": time.time(), "ts": item["ts"], **item["values"]})

    server = DeviceServer({name: name for name in runs}, on_message, lambda *_: None)
    listener = await server.start("127.0.0.1", 0)
    port = listener.sockets[0].getsockname()[1]
    processes = []
    for name in runs:
        hot, humid = ROOMS[name.split("-")[0]]
        env = {**os.environ, "SIM_PORT": str(port), "SIM_T_NONG": str(hot), "SIM_H_NONG": str(humid), "SIM_T0": "28.3", "SIM_H0": "70.5"}
        folder = args.ket_qua.parent / f"sim_{name}"
        folder.mkdir(parents=True, exist_ok=True)
        processes.append(await asyncio.create_subprocess_exec(str(args.sim.resolve()), "127.0.0.1", name, str(args.so_mau), str(args.chu_ky),
                                                              "on_dinh", env=env, cwd=folder, stdout=asyncio.subprocess.DEVNULL,
                                                              stderr=asyncio.subprocess.DEVNULL))
    await asyncio.gather(*(p.wait() for p in processes))
    args.ket_qua.write_text(json.dumps(runs, ensure_ascii=False), encoding="utf-8")
    print({name: len(rows) for name, rows in runs.items()})


asyncio.run(main())
