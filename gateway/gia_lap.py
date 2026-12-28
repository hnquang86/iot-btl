"""Thiết bị GIẢ LẬP để thử gateway khi chưa bật mạch.

    python gateway/gia_lap.py --kich-ban ket       # binh_thuong | nong | ket

Gửi cùng định dạng telemetry với firmware và nhận lệnh quạt. Số liệu do chương trình sinh ra, không phải số đo thật;
telemetry có trường simulated=true để phân biệt.
"""
from __future__ import annotations

import argparse
import json
import random
import time
import tomllib
from pathlib import Path

import paho.mqtt.client as mqtt


def main() -> None:
    here = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--config", type=Path, default=here / "config.toml")
    parser.add_argument("--kich-ban", choices=["binh_thuong", "nong", "ket"], default="binh_thuong")
    parser.add_argument("--chu-ky", type=float, default=5, help="giây giữa hai mẫu")
    parser.add_argument("--so-mau", type=int, default=0, help="0 là chạy đến khi bấm Ctrl+C")
    args = parser.parse_args()
    config = tomllib.loads(args.config.read_text(encoding="utf-8"))
    fan = {"on": False, "mode": "AUTO", "vent": False}
    limits = {"fan_temp_on": 30, "fan_temp_off": 28}

    def on_message(client, _, message):
        data = json.loads(message.payload)
        if "/attributes" in message.topic:
            shared = data.get("shared", data)
            limits.update({k: v for k, v in shared.items() if k in limits})
            if shared.get("fan_mode"):
                fan["mode"] = shared["fan_mode"]
            return
        method, value, reply = data["method"], data.get("params"), {"ok": True}
        if method == "setFan":
            fan.update(on=bool(value), mode="MANUAL", vent=False)
        elif method == "setFanMode":
            fan["mode"] = value
        elif method == "setCloudVent":
            if fan["mode"] == "MANUAL":
                reply = {"ok": False, "error": "manual_mode"}
            else:
                fan["vent"] = bool(value.get("on") if isinstance(value, dict) else value)
        else:
            reply = {"ok": False, "error": "unknown_method"}
        client.publish(message.topic.replace("/request/", "/response/"), json.dumps(reply))
        print("Lệnh", method, value, "->", reply)

    def on_connect(client, _, flags, reason, props):
        print("Kết nối gateway:", reason)
        for topic in ("v1/devices/me/rpc/request/+", "v1/devices/me/attributes", "v1/devices/me/attributes/response/+"):
            client.subscribe(topic)
        client.publish("v1/devices/me/attributes/request/1", json.dumps({"sharedKeys": "fan_temp_on,fan_temp_off,fan_mode"}))

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    client.username_pw_set(config["devices"][0]["token"])
    client.on_connect, client.on_message = on_connect, on_message
    client.connect("127.0.0.1", config["local"]["mqtt_port"])
    client.loop_start()
    t, h, boot, frozen, i = 28.8, 71.0, f"gialap{int(time.time()):x}", None, 0
    try:
        while not args.so_mau or i < args.so_mau:
            i += 1
            t += ((27.6 if fan["on"] else 30.8) - t) * .03
            h += ((68 if fan["on"] else 74) - h) * .03
            remote = [t + .6 + random.gauss(0, .04), h - 1.5 + random.gauss(0, .15)]
            event = 25 <= i % 90 < 60  # sự cố lặp lại sau mỗi 90 mẫu
            if args.kich_ban == "nong" and event:
                remote = [34.5 + random.gauss(0, .04), 70 + random.gauss(0, .15)]
            frozen = (frozen or remote) if args.kich_ban == "ket" and event else None
            remote = frozen or remote
            if fan["mode"] != "MANUAL":
                fan["on"] = fan["vent"] or (t >= limits["fan_temp_on"] or fan["on"] and t > limits["fan_temp_off"])
            client.publish("v1/devices/me/telemetry", json.dumps({
                "simulated": True, "boot_id": boot, "sample_seq": i, "sensor_ok": True,
                "temperature": round(t + random.gauss(0, .04), 2), "humidity": round(h + random.gauss(0, .15), 2),
                "remote_online": True, "remote_temperature": round(remote[0], 2), "remote_humidity": round(remote[1], 2),
                "fan_on": fan["on"], "fan_mode": fan["mode"], "cloud_vent": fan["vent"]}))
            time.sleep(args.chu_ky)
    except KeyboardInterrupt:
        pass
    client.disconnect()


if __name__ == "__main__":
    main()
