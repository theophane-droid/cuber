"""Local SQLite state store for the Cube management server.

The server keeps every useful piece of operator state in one local file so a
restart (or a crash) does not forget the deployment:

- events:        one row per notable server event (listeners, errors, ...)
- agents:        every agent session ever seen (address, platform, transport,
                 beacon identity, first/last seen)
- jobs:          job history per agent session, including captured output
- listeners:     open listeners so they are REOPENED on the next start

The database is plain sqlite3 (stdlib), one connection guarded by a lock
(several agent threads write concurrently). `path="off"` disables storage and
makes every method a no-op.
"""

from __future__ import annotations

import os
import sqlite3
import threading
import time
from pathlib import Path
from typing import List, Optional, Tuple, Dict

_SCHEMA = """
CREATE TABLE IF NOT EXISTS events(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  t REAL NOT NULL,
  kind TEXT NOT NULL,
  detail TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS agents(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  first_seen REAL NOT NULL,
  last_seen REAL NOT NULL,
  platform TEXT NOT NULL DEFAULT 'unknown',
  addrs TEXT NOT NULL DEFAULT '',
  transport TEXT NOT NULL DEFAULT 'tcp',
  beacon_id TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS jobs(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  t REAL NOT NULL,
  aid INTEGER NOT NULL,
  jid INTEGER NOT NULL,
  descr TEXT NOT NULL DEFAULT '',
  state TEXT NOT NULL DEFAULT 'done',
  out_len INTEGER NOT NULL DEFAULT 0,
  output TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS listeners(
  port INTEGER PRIMARY KEY,
  host TEXT NOT NULL DEFAULT '0.0.0.0',
  transport TEXT NOT NULL DEFAULT 'tcp',
  params TEXT NOT NULL DEFAULT '',
  open INTEGER NOT NULL DEFAULT 1
);
"""


class StateDB:
    """SQLite-backed server state. All methods are safe to call from any
    thread; a disabled instance (path off) accepts every call silently."""

    def __init__(self, path: Optional[str]):
        self.enabled = bool(path) and path not in ("off", "none", ":memory:")
        self.path = str(path) if self.enabled else None
        self.lock = threading.Lock()
        self.conn: Optional[sqlite3.Connection] = None
        if not self.enabled:
            return
        Path(self.path).parent.mkdir(parents=True, exist_ok=True)
        # check_same_thread=False + our own lock: one writer at a time.
        self.conn = sqlite3.connect(self.path, check_same_thread=False)
        self.conn.execute("PRAGMA journal_mode=WAL")
        self.conn.executescript(_SCHEMA)
        self.conn.commit()

    # ---- helpers ------------------------------------------------------

    def _exec(self, sql: str, params: Tuple = ()) -> None:
        if not self.enabled:
            return
        with self.lock:
            assert self.conn is not None
            self.conn.execute(sql, params)
            self.conn.commit()

    def _query(self, sql: str, params: Tuple = ()) -> List[Tuple]:
        if not self.enabled:
            return []
        with self.lock:
            assert self.conn is not None
            return list(self.conn.execute(sql, params))

    # ---- events -------------------------------------------------------

    def log_event(self, kind: str, detail: str = "") -> None:
        self._exec("INSERT INTO events(t, kind, detail) VALUES (?, ?, ?)",
                   (time.time(), kind, detail[:2000]))

    # ---- agents --------------------------------------------------------

    def agent_seen(self, platform: str, addrs: str, transport: str,
                   beacon_id: str) -> None:
        now = time.time()
        with self.lock:
            if not self.enabled:
                return
            assert self.conn is not None
            row = self.conn.execute(
                "SELECT id FROM agents WHERE beacon_id=? AND platform=?",
                (beacon_id or "", platform)).fetchone()
            if row:
                self.conn.execute("UPDATE agents SET last_seen=?, addrs=?, transport=? "
                                  "WHERE id=?", (now, addrs, transport, row[0]))
            else:
                self.conn.execute(
                    "INSERT INTO agents(first_seen, last_seen, platform, addrs, "
                    "transport, beacon_id) VALUES (?,?,?,?,?,?)",
                    (now, now, platform, addrs, transport, beacon_id or ""))
            self.conn.commit()

    def agent_platform(self, beacon_id: str) -> str:
        """Last known platform for a beacon id ('' when unknown).

        Beacons reattach after a server restart without resending HELLO;
        the console uses this to restore the platform (and keep the
        per-platform command filtering working) on rebind."""
        if not beacon_id:
            return ""
        with self.lock:
            if not self.enabled:
                return ""
            assert self.conn is not None
            row = self.conn.execute(
                "SELECT platform FROM agents WHERE beacon_id=? "
                "AND platform NOT IN ('unknown','') "
                "ORDER BY last_seen DESC LIMIT 1",
                (beacon_id,)).fetchone()
            return row[0] if row and row[0] else ""

    # ---- jobs -----------------------------------------------------------

    def job_record(self, aid: int, jid: int, descr: str, state: str,
                   output: str = "") -> None:
        self._exec(
            "INSERT INTO jobs(t, aid, jid, descr, state, out_len, output) "
            "VALUES (?,?,?,?,?,?,?)",
            (time.time(), aid, jid, descr[:500], state, len(output), output))

    # ---- listeners ------------------------------------------------------

    def listener_set(self, host: str, port: int, transport: str,
                     params: str = "") -> None:
        self._exec(
            "INSERT INTO listeners(host, port, transport, params, open) "
            "VALUES (?,?,?,?,1) ON CONFLICT(port) DO UPDATE SET "
            "host=excluded.host, transport=excluded.transport, "
            "params=excluded.params, open=1",
            (host, port, transport, params))

    def listener_set_closed(self, port: int) -> None:
        self._exec("DELETE FROM listeners WHERE port=?", (port,))

    def listeners_config(self) -> List[Dict]:
        rows = self._query(
            "SELECT host, port, transport, params FROM listeners WHERE open=1")
        return [{"host": r[0], "port": r[1], "transport": r[2], "params": r[3]}
                for r in rows]

    # ---- misc -----------------------------------------------------------

    def stats(self) -> Dict[str, int]:
        if not self.enabled:
            return {"enabled": 0}
        out: Dict[str, int] = {"enabled": 1}
        for what in ("events", "agents", "jobs"):
            row = self._query(f"SELECT COUNT(*) FROM {what}")
            out[what] = row[0][0] if row else 0
        return out

    def close(self) -> None:
        with self.lock:
            if self.conn is not None:
                self.conn.close()
                self.conn = None
