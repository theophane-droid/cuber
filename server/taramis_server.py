#!/usr/bin/env python3
"""Taramis management server (interactive CLI).

Design goals
------------
- Multiple agents can connect concurrently.
- Operator can "enter" an agent (like ssh) with `use <id>`.
- Commands can be run in foreground or background:
    - `runbc <file.bc>` / `bgbc <file.bc>`
    - Convenience commands: `cd`, `ls`, `os_info`, `upload`, `download`
- Agent polls every ~2s. If there is no queued command, server replies `NOOP`.

Wire protocol (TCP, line-oriented)
---------------------------------
Client -> Server:
  POLL\n
  OUT <hex_utf8>\n
  DONE\n
Server -> Client (in response to POLL):
  NOOP\n
  <hex_bytecode>\n    # bytecode module blob hex; whitespace is allowed

Notes:
- The agent treats any reply other than `NOOP` as bytecode hex.
- Output from the agent is streamed via OUT lines (UTF-8, hex-encoded).
"""

from __future__ import annotations

import cmd
import os
import queue
import socket
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Optional, List, Tuple


def _readline(sock: socket.socket) -> Optional[bytes]:
    buf = bytearray()
    while True:
        try:
            chunk = sock.recv(1)
        except OSError:
            return None
        if not chunk:
            return None
        buf += chunk
        if chunk == b"\n":
            return bytes(buf)


def _sendall(sock: socket.socket, data: bytes) -> None:
    view = memoryview(data)
    while view:
        n = sock.send(view)
        view = view[n:]


def _hex(data: bytes) -> str:
    return data.hex()


def _unhex(hex_s: str) -> bytes:
    return bytes.fromhex(hex_s)


@dataclass
class Job:
    jid: int
    desc: str
    bc_hex: str
    state: str = "queued"  # queued|running|done


@dataclass
class Agent:
    aid: int
    sock: socket.socket
    addr: Tuple[str, int]
    jobs: List[Job] = field(default_factory=list)
    out_q: "queue.Queue[str]" = field(default_factory=queue.Queue)
    lock: threading.Lock = field(default_factory=threading.Lock)
    next_jid: int = 1

    def enqueue_bc(self, bc_blob: bytes, desc: str) -> int:
        with self.lock:
            jid = self.next_jid
            self.next_jid += 1
            j = Job(jid=jid, desc=desc, bc_hex=_hex(bc_blob) + "\n")
            self.jobs.append(j)
            return jid

    def _pop_next_queued(self) -> Optional[Job]:
        with self.lock:
            for j in self.jobs:
                if j.state == "queued":
                    j.state = "running"
                    return j
        return None

    def mark_done(self) -> None:
        with self.lock:
            for j in self.jobs:
                if j.state == "running":
                    j.state = "done"
                    return


class ServerState:
    def __init__(self) -> None:
        self.agents: Dict[int, Agent] = {}
        self._aid = 1
        self.lock = threading.Lock()

    def add_agent(self, sock: socket.socket, addr: Tuple[str, int]) -> Agent:
        with self.lock:
            aid = self._aid
            self._aid += 1
            a = Agent(aid=aid, sock=sock, addr=addr)
            self.agents[aid] = a
            return a

    def remove_agent(self, aid: int) -> None:
        with self.lock:
            self.agents.pop(aid, None)

    def get(self, aid: int) -> Optional[Agent]:
        with self.lock:
            return self.agents.get(aid)

    def list_agents(self) -> List[Agent]:
        with self.lock:
            return list(self.agents.values())


class AgentThread(threading.Thread):
    def __init__(self, st: ServerState, agent: Agent):
        super().__init__(daemon=True)
        self.st = st
        self.agent = agent
        self._stop = threading.Event()

    def run(self) -> None:
        sock = self.agent.sock
        while not self._stop.is_set():
            line_b = _readline(sock)
            if line_b is None:
                break
            line = line_b.decode("utf-8", errors="replace")
            if line == "POLL\n":
                j = self.agent._pop_next_queued()
                if j is None:
                    _sendall(sock, b"NOOP\n")
                else:
                    _sendall(sock, j.bc_hex.encode("utf-8"))
            elif line.startswith("OUT "):
                hex_payload = line[4:].strip()
                try:
                    msg = _unhex(hex_payload).decode("utf-8", errors="replace")
                except Exception:
                    msg = "[bad OUT payload]"
                self.agent.out_q.put(msg)
            elif line == "DONE\n":
                self.agent.mark_done()
            else:
                # ignore unknown lines
                pass
        try:
            sock.close()
        except OSError:
            pass
        self.st.remove_agent(self.agent.aid)


class TaramisCLI(cmd.Cmd):
    intro = "Taramis server CLI. Type help or ? to list commands."

    def __init__(self, st: ServerState):
        super().__init__()
        self.st = st
        self.cur_agent: Optional[int] = None
        self._tail_thread = threading.Thread(target=self._tail_loop, daemon=True)
        self._tail_thread.start()

    @property
    def prompt(self) -> str:
        if self.cur_agent is None:
            return "taramis> "
        return f"taramis(agent:{self.cur_agent})> "

    def _tail_loop(self) -> None:
        # Prints agent outputs opportunistically without blocking the CLI.
        while True:
            time.sleep(0.05)
            a = self.st.get(self.cur_agent) if self.cur_agent else None
            if not a:
                continue
            try:
                msg = a.out_q.get_nowait()
            except queue.Empty:
                continue
            # render without altering the prompt too much
            print(msg, end="")

    # ---- top-level navigation

    def do_agents(self, arg: str) -> None:
        """agents

List connected agents."""
        agents = self.st.list_agents()
        if not agents:
            print("(no agents)")
            return
        for a in agents:
            print(f"{a.aid}: {a.addr[0]}:{a.addr[1]}  jobs={len(a.jobs)}")

    def do_use(self, arg: str) -> None:
        """use <agent_id>

Enter an agent session."""
        try:
            aid = int(arg.strip())
        except ValueError:
            print("usage: use <agent_id>")
            return
        if not self.st.get(aid):
            print("unknown agent")
            return
        self.cur_agent = aid

    def do_back(self, arg: str) -> None:
        """back

Leave current agent session."""
        self.cur_agent = None

    def do_exit(self, arg: str) -> bool:
        """exit

Quit the server CLI."""
        return True

    do_quit = do_exit

    # ---- agent session helpers

    def _require_agent(self) -> Optional[Agent]:
        if self.cur_agent is None:
            print("not in an agent session; use: use <id>")
            return None
        a = self.st.get(self.cur_agent)
        if not a:
            print("agent disconnected")
            self.cur_agent = None
            return None
        return a

    def do_jobs(self, arg: str) -> None:
        """jobs

List jobs for the current agent."""
        a = self._require_agent()
        if not a:
            return
        with a.lock:
            if not a.jobs:
                print("(no jobs)")
                return
            for j in a.jobs:
                print(f"[{j.jid}] {j.state:7s}  {j.desc}")

    def do_fg(self, arg: str) -> None:
        """fg <job_id>

Follow agent output until the specified job is done."""
        a = self._require_agent()
        if not a:
            return
        try:
            jid = int(arg.strip())
        except ValueError:
            print("usage: fg <job_id>")
            return
        while True:
            # show outputs as they arrive
            try:
                msg = a.out_q.get(timeout=0.1)
                print(msg, end="")
            except queue.Empty:
                pass
            with a.lock:
                done = any(j.jid == jid and j.state == "done" for j in a.jobs)
            if done:
                return

    def do_runbc(self, arg: str) -> None:
        """runbc <path.bc>

Send an arbitrary .bc module to the agent and wait for completion."""
        a = self._require_agent()
        if not a:
            return
        p = arg.strip().strip('"')
        if not p:
            print("usage: runbc <path.bc>")
            return
        blob = Path(p).read_bytes()
        jid = a.enqueue_bc(blob, f"runbc {p}")
        print(f"queued job [{jid}]")
        self.do_fg(str(jid))

    def do_bgbc(self, arg: str) -> None:
        """bgbc <path.bc>

Send an arbitrary .bc module to the agent in background."""
        a = self._require_agent()
        if not a:
            return
        p = arg.strip().strip('"')
        if not p:
            print("usage: bgbc <path.bc>")
            return
        blob = Path(p).read_bytes()
        jid = a.enqueue_bc(blob, f"bgbc {p}")
        print(f"queued job [{jid}]")


def serve(host: str, port: int) -> None:
    st = ServerState()

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((host, port))
    srv.listen(64)

    def accept_loop() -> None:
        while True:
            c, addr = srv.accept()
            c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            a = st.add_agent(c, addr)
            t = AgentThread(st, a)
            t.start()

    threading.Thread(target=accept_loop, daemon=True).start()

    TaramisCLI(st).cmdloop()


if __name__ == "__main__":
    import argparse

    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=9001)
    args = ap.parse_args()
    serve(args.host, args.port)
