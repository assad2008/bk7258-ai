"""Small SQLite session log for the WebSocket agent."""
from __future__ import annotations

import sqlite3
from contextlib import contextmanager
from datetime import datetime, timezone
from pathlib import Path
from typing import Iterator


def _now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


class SessionStore:
    def __init__(self, path: Path):
        self._path = Path(path)
        self._path.parent.mkdir(parents=True, exist_ok=True)

    @contextmanager
    def _connect(self) -> Iterator[sqlite3.Connection]:
        connection = sqlite3.connect(self._path, timeout=5)
        connection.row_factory = sqlite3.Row
        try:
            yield connection
            connection.commit()
        finally:
            connection.close()

    def init(self) -> None:
        with self._connect() as connection:
            connection.execute(
                """
                CREATE TABLE IF NOT EXISTS sessions (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    device_id TEXT NOT NULL,
                    started_at TEXT NOT NULL,
                    ended_at TEXT,
                    turns INTEGER NOT NULL DEFAULT 0,
                    last_text TEXT
                )
                """
            )

    def start(self, device_id: str) -> int:
        with self._connect() as connection:
            cursor = connection.execute(
                "INSERT INTO sessions (device_id, started_at) VALUES (?, ?)",
                (device_id, _now()),
            )
            return int(cursor.lastrowid)

    def end(self, row_id: int) -> None:
        with self._connect() as connection:
            connection.execute(
                "UPDATE sessions SET ended_at = ? WHERE id = ?", (_now(), row_id)
            )

    def turn(self, row_id: int, text: str) -> None:
        with self._connect() as connection:
            connection.execute(
                "UPDATE sessions SET turns = turns + 1, last_text = ? WHERE id = ?",
                (text[:200], row_id),
            )

    def list(self, limit: int = 50) -> list[dict]:
        with self._connect() as connection:
            rows = connection.execute(
                """
                SELECT id, device_id, started_at, ended_at, turns, last_text
                FROM sessions ORDER BY id DESC LIMIT ?
                """,
                (limit,),
            ).fetchall()
        return [dict(row) for row in rows]

    def count(self) -> int:
        with self._connect() as connection:
            row = connection.execute("SELECT COUNT(*) AS n FROM sessions").fetchone()
        return int(row["n"]) if row else 0

    def ping(self) -> bool:
        try:
            with self._connect() as connection:
                connection.execute("SELECT 1").fetchone()
            return True
        except sqlite3.Error:
            return False
