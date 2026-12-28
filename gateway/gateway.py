"""IoT Gateway cục bộ cho PC hoặc Raspberry Pi (T08, T09, T10, T15).

    python gateway/gateway.py --config gateway/config.toml

- Nhận MQTT từ các mạch trong mạng nội bộ. Firmware không cần sửa, chỉ đổi địa chỉ máy chủ thành IP của gateway.
- Gửi dữ liệu mọi thiết bị lên CoreIOT qua Gateway API; mất Internet thì lưu SQLite rồi gửi bù.
- Nhận RPC, shared attribute từ CoreIOT và chuyển đúng thiết bị; điều khiển được cả khi mất Internet.
- Phát hiện bất thường bằng AI, ghi nhận sự kiện, có giao diện web.
"""
from __future__ import annotations

import argparse
import asyncio
import csv
import io
import json
import logging
import time
import tomllib
from pathlib import Path

import paho.mqtt.client as mqtt
from aiohttp import WSMsgType, web

from detector import MODEL_PATH, Detector
from mqtt_server import DeviceServer
from store import Store

HERE = Path(__file__).resolve().parent
log = logging.getLogger("gateway")
REMOTE_SUFFIX = "-REMOTE"
MODES = ("AUTO", "SHADOW", "AI", "MANUAL")


def now_ms() -> int:
    return int(time.time() * 1000)


class Gateway:
    def __init__(self, config: dict):
        self.config = config
        self.devices = {d["name"]: d for d in config["devices"]}
        self.store = Store(str(HERE / config["local"]["database"]))
        self.server = DeviceServer({d["token"]: d["name"] for d in config["devices"]}, self.on_device, self.on_device_state)
        self.state = {name: {"online": False, "values": {}, "ts": 0, "ai": None, "shared": {}} for name in self.devices}
        self.detectors = {name: Detector.load(MODEL_PATH) for name in self.devices}
        self.anomalous: dict[str, bool] = {}
        self.last_sample: dict[str, tuple] = {}
        self.remote_online: dict[str, bool] = {}
        self.waiting: dict[int, asyncio.Future] = {}
        self.rpc_id = int(time.time()) % 1_000_000
        self.sockets: set[web.WebSocketResponse] = set()
        self.upstream: mqtt.Client | None = None
        self.cloud = False
        self.counters = {"received": 0, "forwarded": 0}
        self.loop = asyncio.get_running_loop()

    # ------------------------------------------------------------ sự kiện, giao diện

    def event(self, device: str, kind: str, level: str, message: str) -> None:
        log.info("[%s] %s: %s", level, device, message)
        self.broadcast({"type": "event", "event": self.store.add_event(device, kind, level, message)})

    def broadcast(self, message: dict) -> None:
        for socket in list(self.sockets):
            if not socket.closed:
                asyncio.ensure_future(self._send(socket, message))

    async def _send(self, socket: web.WebSocketResponse, message: dict) -> None:
        try:
            await socket.send_json(message)
        except (ConnectionError, RuntimeError):
            self.sockets.discard(socket)

    def summary(self) -> dict:
        return {"cloud": self.cloud, "cloud_enabled": bool(self.config["coreiot"]["token"]), "backlog": self.store.backlog(),
                **self.counters}

    # ------------------------------------------------------------ thiết bị cục bộ

    def on_device_state(self, name: str, online: bool) -> None:
        self.state[name]["online"] = online
        self.event(name, "ket_noi", "info" if online else "warning", "Thiết bị đã kết nối gateway" if online else "Thiết bị mất kết nối gateway")
        if online:
            self.announce(name)
        elif self.cloud:
            self.publish("v1/gateway/disconnect", {"device": name})
        self.broadcast({"type": "state", "device": name, "state": self.state[name], "summary": self.summary()})

    def to_device(self, name: str, topic: str, message) -> bool:
        client = self.server.clients.get(name)
        return bool(client and client.publish(topic, json.dumps(message).encode()))

    async def on_device(self, name: str, topic: str, payload: bytes) -> None:
        try:
            message = json.loads(payload)
        except ValueError:
            return  # ví dụ yêu cầu chunk firmware: OTA chỉ dùng khi mạch nối thẳng CoreIOT
        if topic == "v1/devices/me/telemetry":
            for item in message if isinstance(message, list) else [message]:
                self.on_telemetry(name, item)
        elif topic == "v1/devices/me/attributes":
            self.enqueue("v1/gateway/attributes", {name: message})
        elif topic.startswith("v1/devices/me/attributes/request/"):
            keys = str(message.get("sharedKeys", "")).split(",")
            shared = {k: v for k, v in self.state[name]["shared"].items() if k in keys}
            self.to_device(name, topic.replace("/request/", "/response/"), {"shared": shared})
        elif topic.startswith("v1/devices/me/rpc/response/"):
            future = self.waiting.pop(int(topic.rsplit("/", 1)[1]), None)
            if future and not future.done():
                future.set_result(message)

    def on_telemetry(self, name: str, item: dict) -> None:
        ts, values = (item["ts"], item["values"]) if "values" in item and "ts" in item else (now_ms(), item)
        if not isinstance(values, dict):
            return
        self.counters["received"] += 1
        state = self.state[name]
        old = state["values"]
        self.enqueue("v1/gateway/telemetry", {name: [{"ts": ts, "values": values}]})
        if "sample_seq" not in values:
            state["values"] = {**old, **values}
            return
        self.store.add_sample(name, ts, values)
        state["values"], state["ts"] = {**{k: v for k, v in old.items() if k.startswith(("fw_", "current_fw"))}, **values}, ts
        self.detect_changes(name, old, values)
        self.forward_remote(name, ts, values)
        # Sự kiện quạt gửi lại cùng một mẫu cảm biến, nên AI chỉ nhận mẫu mới.
        sample, previous = (values.get("boot_id"), values["sample_seq"]), self.last_sample.get(name)
        if sample != previous:
            if previous and previous[0] != sample[0]:
                self.detectors[name].reset()  # mạch khởi động lại
            self.last_sample[name] = sample
            self.analyse(name, ts, values)
        self.broadcast({"type": "state", "device": name, "state": state, "summary": self.summary()})

    def forward_remote(self, name: str, ts: int, values: dict) -> None:
        """Node cảm biến ESP-NOW được đăng ký thành một thiết bị riêng trên CoreIOT."""
        remote = name + REMOTE_SUFFIX
        online = bool(values.get("remote_online"))
        if online != self.remote_online.get(name):
            if online or name in self.remote_online:
                self.event(remote, "ket_noi", "info" if online else "warning", "Node từ xa đã liên lạc" if online else "Node từ xa mất liên lạc")
            self.remote_online[name] = online
        if online and "remote_temperature" in values:
            data = {k.removeprefix("remote_"): v for k, v in values.items() if k.startswith("remote_") and k != "remote_online"}
            self.enqueue("v1/gateway/telemetry", {remote: [{"ts": ts, "values": data}]})

    def detect_changes(self, name: str, old: dict, new: dict) -> None:
        if "fan_on" in old and old["fan_on"] != new.get("fan_on"):
            why = "theo yêu cầu của server" if new.get("cloud_vent") else f"chế độ {new.get('fan_mode', '?')}"
            self.event(name, "quat", "info", f"Quạt {'bật' if new.get('fan_on') else 'tắt'} ({why})")
        if old.get("sensor_ok") is not False and new.get("sensor_ok") is False:
            self.event(name, "cam_bien", "critical", "Cảm biến của node trung tâm không đọc được")
        if old.get("sensor_ok") is False and new.get("sensor_ok"):
            self.event(name, "cam_bien", "info", "Cảm biến của node trung tâm hoạt động lại")

    def analyse(self, name: str, ts: int, values: dict) -> None:
        keys = ("temperature", "humidity", "remote_temperature", "remote_humidity")
        if any(not isinstance(values.get(k), (int, float)) for k in keys):
            self.detectors[name].reset()  # thiếu một node thì cửa sổ không còn liên tục
            self.state[name]["ai"] = None
            return
        result = self.detectors[name].update(tuple(float(values[k]) for k in keys))
        self.state[name]["ai"] = result
        if result is None:
            return
        self.enqueue("v1/gateway/telemetry", {name: [{"ts": ts, "values": {
            "anomaly": result["anomaly"], "anomaly_score": result["score"],
            **({"anomaly_reason": result["reason"]} if result["anomaly"] else {})}}]})
        if result["anomaly"] != self.anomalous.get(name, False):
            self.anomalous[name] = result["anomaly"]
            if result["anomaly"]:
                self.event(name, "ai", "critical", f"AI phát hiện bất thường: {result['reason']} (điểm {result['score']:.2f})")
            else:
                self.event(name, "ai", "info", "Dữ liệu trở lại bình thường")

    async def call_device(self, name: str, method: str, params, timeout: float = 5):
        """Gửi RPC xuống thiết bị và chờ trả lời."""
        self.rpc_id += 1
        ident, future = self.rpc_id, self.loop.create_future()
        self.waiting[ident] = future
        try:
            if not self.to_device(name, f"v1/devices/me/rpc/request/{ident}", {"method": method, "params": params}):
                return {"ok": False, "error": "thiết bị không kết nối"}
            return await asyncio.wait_for(future, timeout)
        except asyncio.TimeoutError:
            return {"ok": False, "error": "thiết bị không trả lời"}
        finally:
            self.waiting.pop(ident, None)

    # ------------------------------------------------------------ CoreIOT (Gateway API)

    def start_upstream(self) -> None:
        settings = self.config["coreiot"]
        if not settings["token"]:
            log.warning("Chưa có token CoreIOT: gateway chạy độc lập")
            return
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="iot-env-gateway")
        client.username_pw_set(settings["token"])
        client.reconnect_delay_set(1, 30)
        client.on_connect = lambda c, u, f, reason, p: self.loop.call_soon_threadsafe(self.on_cloud, not reason.is_failure, str(reason))
        client.on_disconnect = lambda c, u, f, reason, p: self.loop.call_soon_threadsafe(self.on_cloud, False, str(reason))
        client.on_message = lambda c, u, m: self.loop.call_soon_threadsafe(self.on_cloud_message, m.topic, m.payload)
        client.connect_async(settings["host"], settings["port"], keepalive=30)
        client.loop_start()
        self.upstream = client

    def publish(self, topic: str, message) -> mqtt.MQTTMessageInfo:
        return self.upstream.publish(topic, message if isinstance(message, str) else json.dumps(message, ensure_ascii=False), qos=1)

    def enqueue(self, topic: str, message: dict) -> None:
        if self.upstream:
            self.store.queue(topic, json.dumps(message, ensure_ascii=False))

    def on_cloud(self, connected: bool, reason: str) -> None:
        if connected == self.cloud:
            if not connected:
                log.warning("Chưa nối được CoreIOT: %s", reason)
            return
        self.cloud = connected
        self.event("GATEWAY", "coreiot", "info" if connected else "warning",
                   f"Đã nối CoreIOT, còn {self.store.backlog()} bản tin chờ gửi" if connected else "Mất kết nối CoreIOT, dữ liệu được lưu lại")
        if connected:
            for topic in ("v1/gateway/rpc", "v1/gateway/attributes", "v1/gateway/attributes/response"):
                self.upstream.subscribe(topic, qos=1)
            for name in self.devices:
                if self.state[name]["online"]:
                    self.announce(name)
        self.broadcast({"type": "summary", "summary": self.summary()})

    def announce(self, name: str) -> None:
        if not self.cloud:
            return
        self.publish("v1/gateway/connect", {"device": name, "type": self.devices[name]["profile"]})
        self.publish("v1/gateway/connect", {"device": name + REMOTE_SUFFIX, "type": "IOT-ENV-REMOTE"})
        self.publish("v1/gateway/attributes/request", {"id": 1, "device": name, "client": False, "keys": [
            "fan_temp_on", "fan_temp_off", "fan_humi_on", "fan_humi_off", "fan_logic", "fan_mode"]})

    def on_cloud_message(self, topic: str, payload: bytes) -> None:
        try:
            message = json.loads(payload)
        except ValueError:
            return
        name = message.get("device")
        if name not in self.devices:
            return
        if topic == "v1/gateway/rpc":
            asyncio.ensure_future(self.relay_rpc(name, message["data"]))
        else:
            values = message.get("data") or message.get("values") or {}
            values = {k: v for k, v in values.items() if not k.startswith(("fw_", "sw_")) and k != "deleted"}
            if values:
                self.state[name]["shared"].update(values)
                self.to_device(name, "v1/devices/me/attributes", values)
                self.event(name, "cau_hinh", "info", "Đồng bộ cấu hình từ CoreIOT: " + ", ".join(f"{k}={v}" for k, v in values.items()))

    async def relay_rpc(self, name: str, request: dict) -> None:
        reply = await self.call_device(name, request["method"], request.get("params"))
        self.event(name, "dieu_khien", "info", f"Lệnh {request['method']} từ CoreIOT")
        if self.cloud:
            self.publish("v1/gateway/rpc", {"device": name, "id": request["id"], "data": reply})

    async def confirmed(self, info: mqtt.MQTTMessageInfo, timeout: float = 10) -> bool:
        """Chờ server xác nhận. paho ném RuntimeError nếu mất mạng đúng lúc đang gửi."""
        deadline = self.loop.time() + timeout
        try:
            while not info.is_published():
                if not self.cloud or self.loop.time() > deadline:
                    return False
                await asyncio.sleep(.005)
            return True
        except RuntimeError:
            return False

    async def flush(self) -> None:
        """Gửi lần lượt hàng đợi; chỉ xóa sau khi server xác nhận (QoS 1)."""
        while True:
            batch = self.store.pending() if self.cloud else []
            for ident, topic, payload in batch:
                if not await self.confirmed(self.publish(topic, payload)):
                    await asyncio.sleep(1)  # giữ lại trong hàng đợi, thử lại sau
                    break
                self.store.done(ident)
                self.counters["forwarded"] += 1
                await asyncio.sleep(.1)  # CoreIOT giới hạn tần suất bản tin mỗi thiết bị
            if not batch:
                await asyncio.sleep(.1)

    async def heartbeat(self) -> None:
        while True:
            if self.cloud:
                self.publish("v1/devices/me/telemetry", {"devices_online": sum(s["online"] for s in self.state.values()),
                                                          "backlog": self.store.backlog(), **self.counters})
            self.broadcast({"type": "summary", "summary": self.summary()})
            await asyncio.sleep(15)

    # ------------------------------------------------------------ Web (T10)

    def app(self) -> web.Application:
        @web.middleware
        async def same_origin(request, handler):
            # Chặn trang web khác gửi lệnh điều khiển qua trình duyệt của người dùng.
            origin = request.headers.get("Origin")
            if origin and origin.split("://", 1)[-1] != request.host:
                raise web.HTTPForbidden()
            return await handler(request)

        app = web.Application(middlewares=[same_origin])
        app.add_routes([web.get("/", lambda r: web.FileResponse(HERE / "web" / "index.html")),
                        web.get("/api/history", self.http_history), web.get("/api/events.csv", self.http_events),
                        web.post("/api/control", self.http_control), web.get("/ws", self.http_ws)])
        return app

    async def http_ws(self, request: web.Request) -> web.WebSocketResponse:
        socket = web.WebSocketResponse(heartbeat=20)
        await socket.prepare(request)
        await socket.send_json({"type": "init", "devices": self.state, "summary": self.summary(), "events": self.store.events()})
        self.sockets.add(socket)
        async for message in socket:
            if message.type == WSMsgType.ERROR:
                break
        self.sockets.discard(socket)
        return socket

    async def http_history(self, request: web.Request) -> web.Response:
        name = request.query.get("device", "")
        minutes = min(1440, max(1, int(request.query.get("minutes", "15"))))
        if name not in self.devices:
            raise web.HTTPNotFound()
        return web.json_response(self.store.samples(name, now_ms() - minutes * 60000))

    async def http_events(self, _: web.Request) -> web.Response:
        out = io.StringIO()
        writer = csv.writer(out)
        writer.writerow(["thoi_gian", "thiet_bi", "loai", "muc_do", "noi_dung"])
        for e in reversed(self.store.events(100000)):
            writer.writerow([time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(e["ts"] / 1000)), e["device"], e["kind"], e["level"], e["message"]])
        return web.Response(body=out.getvalue().encode("utf-8-sig"), content_type="text/csv",
                            headers={"Content-Disposition": "attachment; filename=su_kien.csv"})

    async def http_control(self, request: web.Request) -> web.Response:
        body = await request.json()
        name, action, value = body.get("device"), body.get("action"), body.get("value")
        if name not in self.devices:
            raise web.HTTPNotFound()
        if action == "fan" and isinstance(value, bool):
            reply = await self.call_device(name, "setFan", value)
            label = f"{'Bật' if value else 'Tắt'} quạt"
        elif action == "mode" and value in MODES:
            reply = await self.call_device(name, "setFanMode", value)
            label = f"Chuyển chế độ {value}"
        else:
            raise web.HTTPBadRequest()
        ok = isinstance(reply, dict) and bool(reply.get("ok"))
        self.event(name, "dieu_khien", "info" if ok else "warning", f"{label} từ giao diện gateway{'' if ok else ': ' + str(reply.get('error', 'lỗi'))}")
        return web.json_response(reply)


async def run(config: dict) -> None:
    gateway = Gateway(config)
    local = config["local"]
    server = await gateway.server.start(local["mqtt_host"], local["mqtt_port"])
    runner = web.AppRunner(gateway.app(), access_log=None)
    await runner.setup()
    await web.TCPSite(runner, local["web_host"], local["web_port"]).start()
    gateway.start_upstream()
    log.info("MQTT cục bộ %s:%s, giao diện http://%s:%s", local["mqtt_host"], local["mqtt_port"], local["web_host"], local["web_port"])
    try:
        async with server:
            await asyncio.gather(gateway.flush(), gateway.heartbeat())
    finally:
        if gateway.upstream:
            gateway.upstream.loop_stop()
        await runner.cleanup()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--config", type=Path, default=HERE / "config.toml")
    args = parser.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(message)s", datefmt="%H:%M:%S")
    if not args.config.exists():
        raise SystemExit(f"Chưa có {args.config}. Hãy sao chép config.example.toml thành config.toml rồi điền token.")
    try:
        asyncio.run(run(tomllib.loads(args.config.read_text(encoding="utf-8"))))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
