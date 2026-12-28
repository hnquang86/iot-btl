"""MQTT 3.1.1 server tối giản cho thiết bị trong mạng nội bộ.

Mọi thiết bị theo chuẩn ThingsBoard đều dùng chung topic v1/devices/me/..., chỉ khác token ở username. Broker
thông thường không cho biết bản tin đến từ token nào, nên gateway tự nhận kết nối để gắn đúng thiết bị.
Hỗ trợ QoS 0 và 1, đủ cho firmware của dự án.
"""
from __future__ import annotations

import asyncio
import hmac
from typing import Awaitable, Callable

MAX_PACKET = 256 * 1024


def encode_length(value: int) -> bytes:
    out = bytearray()
    while True:
        value, byte = divmod(value, 128)
        out.append(byte | (0x80 if value else 0))
        if not value:
            return bytes(out)


def text(value: str) -> bytes:
    raw = value.encode()
    return len(raw).to_bytes(2, "big") + raw


def matches(pattern: str, topic: str) -> bool:
    p, t = pattern.split("/"), topic.split("/")
    for i, part in enumerate(p):
        if part == "#":
            return True
        if i >= len(t) or part not in ("+", t[i]):
            return False
    return len(p) == len(t)


class Reader:
    def __init__(self, data: bytes):
        self.data, self.pos = data, 0

    def take(self, count: int) -> bytes:
        if self.pos + count > len(self.data):
            raise ValueError("gói MQTT bị cắt")
        self.pos += count
        return self.data[self.pos - count:self.pos]

    def u16(self) -> int:
        return int.from_bytes(self.take(2), "big")

    def string(self) -> str:
        return self.take(self.u16()).decode()

    def rest(self) -> bytes:
        return self.take(len(self.data) - self.pos)


class Client:
    def __init__(self, name: str, writer: asyncio.StreamWriter):
        self.name, self.writer, self.filters = name, writer, set()

    def publish(self, topic: str, payload: bytes) -> bool:
        """Gửi QoS 0 nếu thiết bị đã đăng ký topic."""
        if self.writer.is_closing() or not any(matches(f, topic) for f in self.filters):
            return False
        body = text(topic) + payload
        self.writer.write(b"\x30" + encode_length(len(body)) + body)
        return True


class DeviceServer:
    def __init__(self, tokens: dict[str, str], on_message: Callable[[str, str, bytes], Awaitable[None]],
                 on_state: Callable[[str, bool], None]):
        self.tokens, self.on_message, self.on_state = tokens, on_message, on_state
        self.clients: dict[str, Client] = {}

    async def start(self, host: str, port: int) -> asyncio.Server:
        return await asyncio.start_server(self._serve, host, port)

    def _authenticate(self, token: str) -> str | None:
        found = None
        for known, name in self.tokens.items():
            if hmac.compare_digest(known.encode(), token.encode()):
                found = name
        return found

    @staticmethod
    async def _packet(reader: asyncio.StreamReader, timeout: float) -> tuple[int, Reader]:
        async def read():
            head = (await reader.readexactly(1))[0]
            length = shift = 0
            for _ in range(4):
                byte = (await reader.readexactly(1))[0]
                length |= (byte & 0x7F) << shift
                shift += 7
                if not byte & 0x80:
                    break
            else:
                raise ValueError("độ dài gói không hợp lệ")
            if length > MAX_PACKET:
                raise ValueError("gói quá lớn")
            return head, Reader(await reader.readexactly(length))
        return await asyncio.wait_for(read(), timeout)

    async def _serve(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        client = None
        try:
            head, packet = await self._packet(reader, 10)
            if head >> 4 != 1 or packet.string() != "MQTT" or packet.take(1) != b"\x04":
                return
            flags, keepalive = packet.take(1)[0], packet.u16()
            packet.string()  # client id
            if flags & 0x04:
                packet.string()
                packet.take(packet.u16())
            name = self._authenticate(packet.string()) if flags & 0x80 else None
            writer.write(b"\x20\x02\x00" + (b"\x00" if name else b"\x05"))
            await writer.drain()
            if not name:
                return
            client = Client(name, writer)
            previous = self.clients.get(name)
            self.clients[name] = client
            if previous:
                previous.writer.close()
            self.on_state(name, True)
            timeout = keepalive * 1.5 if keepalive else 3600
            while True:
                head, packet = await self._packet(reader, timeout)
                kind = head >> 4
                if kind == 3:
                    topic, qos = packet.string(), head >> 1 & 3
                    ident = packet.take(2) if qos else b""
                    if qos == 1:
                        writer.write(b"\x40\x02" + ident)
                    elif qos == 2:
                        return
                    await self.on_message(name, topic, packet.rest())
                elif kind == 8:
                    ident, granted = packet.take(2), bytearray()
                    while packet.pos < len(packet.data):
                        client.filters.add(packet.string())
                        packet.take(1)
                        granted.append(0)
                    writer.write(b"\x90" + encode_length(2 + len(granted)) + ident + bytes(granted))
                elif kind == 10:
                    ident = packet.take(2)
                    while packet.pos < len(packet.data):
                        client.filters.discard(packet.string())
                    writer.write(b"\xb0\x02" + ident)
                elif kind == 12:
                    writer.write(b"\xd0\x00")
                elif kind == 14:
                    return
                await writer.drain()
        except (asyncio.IncompleteReadError, asyncio.TimeoutError, ConnectionError, ValueError, UnicodeDecodeError):
            pass
        finally:
            writer.close()
            if client and self.clients.get(client.name) is client:
                del self.clients[client.name]
                self.on_state(client.name, False)
