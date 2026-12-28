"""Lưu mẫu đo, sự kiện và hàng đợi gửi bù bằng SQLite."""
from __future__ import annotations

import json
import sqlite3
import time


class Store:
    def __init__(self, path: str):
        self.db = sqlite3.connect(path)
        self.db.executescript("""
            PRAGMA journal_mode=WAL;
            CREATE TABLE IF NOT EXISTS samples(ts INTEGER, device TEXT, data TEXT);
            CREATE INDEX IF NOT EXISTS samples_ts ON samples(device, ts);
            CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY, ts INTEGER, device TEXT, kind TEXT, level TEXT, message TEXT);
            CREATE TABLE IF NOT EXISTS outbox(id INTEGER PRIMARY KEY, topic TEXT, payload TEXT);
        """)

    def add_sample(self, device: str, ts: int, values: dict) -> None:
        with self.db:
            self.db.execute("INSERT INTO samples VALUES(?,?,?)", (ts, device, json.dumps(values)))

    def samples(self, device: str, since: int, limit: int = 2000) -> list[dict]:
        rows = self.db.execute("SELECT ts, data FROM samples WHERE device=? AND ts>=? ORDER BY ts DESC LIMIT ?",
                               (device, since, limit)).fetchall()
        return [{"ts": ts, **json.loads(data)} for ts, data in reversed(rows)]

    def add_event(self, device: str, kind: str, level: str, message: str, ts: int | None = None) -> dict:
        event = {"ts": ts or int(time.time() * 1000), "device": device, "kind": kind, "level": level, "message": message}
        with self.db:
            event["id"] = self.db.execute("INSERT INTO events(ts,device,kind,level,message) VALUES(:ts,:device,:kind,:level,:message)",
                                          event).lastrowid
        return event

    def events(self, limit: int = 200) -> list[dict]:
        rows = self.db.execute("SELECT id,ts,device,kind,level,message FROM events ORDER BY id DESC LIMIT ?", (limit,))
        return [dict(zip(("id", "ts", "device", "kind", "level", "message"), row)) for row in rows]

    def queue(self, topic: str, payload: str) -> None:
        with self.db:
            self.db.execute("INSERT INTO outbox(topic,payload) VALUES(?,?)", (topic, payload))
            self.db.execute("DELETE FROM outbox WHERE id <= (SELECT MAX(id) FROM outbox) - 20000")

    def pending(self, limit: int = 20) -> list[tuple[int, str, str]]:
        return self.db.execute("SELECT id,topic,payload FROM outbox ORDER BY id LIMIT ?", (limit,)).fetchall()

    def done(self, ident: int) -> None:
        with self.db:
            self.db.execute("DELETE FROM outbox WHERE id=?", (ident,))

    def backlog(self) -> int:
        return self.db.execute("SELECT COUNT(*) FROM outbox").fetchone()[0]
