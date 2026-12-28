"""Kiểm thử gateway không cần mạch: python -m unittest firmware/test/test_gateway.py"""
import asyncio
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np
import paho.mqtt.client as mqtt

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "gateway"))
from detector import WINDOW, Detector, inject, simulate  # noqa: E402
from mqtt_server import DeviceServer, encode_length, matches  # noqa: E402
from store import Store  # noqa: E402


class Protocol(unittest.TestCase):
    def test_topic_filters(self):
        self.assertTrue(matches("v1/devices/me/rpc/request/+", "v1/devices/me/rpc/request/7"))
        self.assertTrue(matches("v2/fw/response/#", "v2/fw/response/1/chunk/0"))
        self.assertFalse(matches("v1/devices/me/rpc/request/+", "v1/devices/me/rpc/request/7/x"))
        self.assertFalse(matches("v1/devices/me/attributes", "v1/devices/me/attributes/response/1"))

    def test_remaining_length(self):
        self.assertEqual([encode_length(n) for n in (0, 127, 128, 16384)], [b"\0", b"\x7f", b"\x80\x01", b"\x80\x80\x01"])


class Server(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.received, self.states = [], []

        async def on_message(name, topic, payload):
            self.received.append((name, topic, payload))
        self.devices = DeviceServer({"ta": "A", "tb": "B"}, on_message, lambda n, s: self.states.append((n, s)))
        self.server = await self.devices.start("127.0.0.1", 0)
        self.port = self.server.sockets[0].getsockname()[1]

    async def asyncTearDown(self):
        self.server.close()

    async def client(self, token):
        client, codes = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2), []
        client.username_pw_set(token)
        client.on_connect = lambda c, u, f, reason, p: codes.append(reason)
        client.connect_async("127.0.0.1", self.port)
        client.loop_start()
        self.addCleanup(client.loop_stop)
        self.addCleanup(client.disconnect)
        for _ in range(100):
            if codes:
                break
            await asyncio.sleep(.02)
        return client, codes[0]

    async def test_wrong_token_is_refused(self):
        _, code = await self.client("sai")
        self.assertTrue(code.is_failure)
        self.assertEqual(self.states, [])

    async def test_messages_stay_with_their_device(self):
        a, _ = await self.client("ta")
        b, _ = await self.client("tb")
        got = {"A": [], "B": []}
        for name, client in (("A", a), ("B", b)):
            client.on_message = lambda c, u, m, name=name: got[name].append(m.payload)
            client.subscribe("v1/devices/me/rpc/request/+")
        big = b"x" * 5000
        a.publish("v1/devices/me/telemetry", big, qos=1)
        await asyncio.sleep(.3)
        self.assertEqual(self.received, [("A", "v1/devices/me/telemetry", big)])
        self.assertTrue(self.devices.clients["B"].publish("v1/devices/me/rpc/request/1", b"{}"))
        await asyncio.sleep(.3)
        self.assertEqual(got, {"A": [], "B": [b"{}"]})

    async def test_garbage_does_not_stop_server(self):
        for junk in (b"GET / HTTP/1.1\r\n\r\n", b"\x10\xff\xff\xff\xff\xff", b"\x10\x02\x00"):
            _, writer = await asyncio.open_connection("127.0.0.1", self.port)
            writer.write(junk)
            await writer.drain()
            writer.close()
        _, code = await self.client("ta")
        self.assertFalse(code.is_failure)


class Storage(unittest.TestCase):
    def test_queue_survives_restart_in_order(self):
        with tempfile.TemporaryDirectory() as folder:
            path = str(Path(folder) / "x.db")
            first = Store(path)
            for i in range(3):
                first.queue("t", str(i))
            first.done(first.pending()[0][0])
            first.db.close()
            second = Store(path)
            self.assertEqual([p for _, _, p in second.pending()], ["1", "2"])
            second.db.close()


class Anomaly(unittest.TestCase):
    def test_detects_faults_and_recovers(self):
        rng = np.random.default_rng(3)
        for kind in ("nhảy vọt", "kẹt giá trị", "trôi dần", "nóng cục bộ"):
            found = 0
            for _ in range(10):
                detector = Detector.load()
                out = [detector.update(tuple(row)) for row in inject(rng, simulate(rng, 180), kind, 90)]
                self.assertIsNone(out[WINDOW - 2])
                found += any(o["anomaly"] for o in out[90:])
            self.assertGreaterEqual(found, 9, kind)


if __name__ == "__main__":
    unittest.main()
