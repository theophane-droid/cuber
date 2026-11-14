#!/usr/bin/env python3
"""Taramis management server - entry point.

The server pieces live in sibling modules:
- taramis_core.py    agent protocol, shared state (ServerState/Agent/Job),
                     TLG job compilation, module resolution, thread stdout
- taramis_console.py the operator console commands (TaramisCLI, cmd.Cmd)
- taramis_ctl.py     control socket for remote operator clients (headless)
- taramis_beacon.py  HTTP/HTTPS beacon listeners (transport 'http(s)')

This module wires them together: listeners, the serve() lifecycle and the
command-line interface. See docs/management_server.md for the console
reference and the headless/client workflow.
"""

from __future__ import annotations

import argparse
import socket
import sys
import threading
import time
from pathlib import Path
from typing import List, Optional

from taramis_core import (C, ServerState, _ThreadOut, _THREAD_OUT, set_push_dir,
                          AgentThread)
from taramis_console import TaramisCLI
from taramis_ctl import start_control_listener
from taramis_beacon import (_ensure_tls_cert, start_beacon_listener,
                            start_beacon_listener_tls)

# Re-exports for programmatic users importing this module (e.g. tests).
from taramis_core import (Agent, Job, compile_tlg_source, process_agent_line)  # noqa: F401

import tempfile

def serve(host: str, port: int, http_port: Optional[int] = None,
          tls_port: Optional[int] = None,
          tls_cert: Optional[str] = None, tls_key: Optional[str] = None,
          commands: Optional[List[str]] = None, wait_agent: bool = False,
          ctl_port: Optional[int] = None, headless: bool = False) -> None:
    # From here on, sys.stdout is a per-thread router: control-socket threads
    # print to their own connection, everything else to the real stdout.
    if not isinstance(sys.stdout, _ThreadOut):
        _THREAD_OUT.default = sys.stdout
        sys.stdout = _THREAD_OUT
    set_push_dir(Path(tempfile.mkdtemp(prefix="taramis-push-")))

    st = ServerState()

    if http_port:
        start_beacon_listener(st, host, http_port)
        print(f"[server] HTTP beacon listener on {host}:{http_port} "
              f"(POST /beacon)")

    if tls_port:
        cert, key = _ensure_tls_cert(tls_cert, tls_key)
        if cert and key:
            if start_beacon_listener_tls(st, host, tls_port, cert, key):
                print(f"[server] HTTPS beacon listener on {host}:{tls_port} "
                      f"(agent transport 'https')")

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

    if commands:
        cli = TaramisCLI(st)
        if wait_agent:
            print(f"[server] waiting for the first agent ({' / '.join(commands)})")
            t0 = time.time()
            while not st.list_agents():
                if time.time() - t0 > 120.0:
                    print("[server] no agent showed up after 120s; running commands anyway")
                    break
                time.sleep(0.1)
        for cmdline in commands:
            print(f"{C.DIM}[cmd] {cmdline}{C.RESET}")
            cli.onecmd(cmdline)
        return

    if ctl_port:
        start_control_listener(st, host, ctl_port)

    if headless:
        print("[server] headless mode: no local console "
              f"(control socket: {' :' + str(ctl_port) if ctl_port else 'off'})")
        try:
            while True:
                time.sleep(3600.0)
        except KeyboardInterrupt:
            print("[server] shutting down")
        return

    TaramisCLI(st).cmdloop()


if __name__ == "__main__":
    import argparse

    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=9001)
    ap.add_argument("--http-port", type=int, default=None,
                    help="also serve HTTP beacons (agent transport 'http')")
    ap.add_argument("--tls-port", type=int, default=None,
                    help="also serve HTTPS beacons (agent transport 'https')")
    ap.add_argument("--tls-cert", default=None,
                    help="TLS certificate PEM for --tls-port (self-signed is generated otherwise)")
    ap.add_argument("--tls-key", default=None,
                    help="TLS private key PEM for --tls-port")
    ap.add_argument("-c", "--command", action="append", default=None,
                    help="run this command line after startup (repeatable); no interactive console")
    ap.add_argument("--wait-agent", action="store_true",
                    help="with -c: wait for the first agent to connect before running the commands")
    ap.add_argument("--ctl", type=int, default=None, metavar="PORT",
                    help="also listen for remote operator consoles on this TCP port "
                         "(see server/taramis_client.py)")
    ap.add_argument("--headless", action="store_true",
                    help="do not start the local interactive console (use --ctl to drive the server)")
    args = ap.parse_args()
    serve(args.host, args.port, args.http_port, args.tls_port,
          args.tls_cert, args.tls_key, args.command, args.wait_agent,
          ctl_port=args.ctl, headless=args.headless)

if __name__ == "__main__":
    import argparse

    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=9001)
    ap.add_argument("--http-port", type=int, default=None,
                    help="also serve HTTP beacons (agent transport 'http')")
    ap.add_argument("--tls-port", type=int, default=None,
                    help="also serve HTTPS beacons (agent transport 'https')")
    ap.add_argument("--tls-cert", default=None,
                    help="TLS certificate PEM for --tls-port (self-signed is generated otherwise)")
    ap.add_argument("--tls-key", default=None,
                    help="TLS private key PEM for --tls-port")
    ap.add_argument("-c", "--command", action="append", default=None,
                    help="run this command line after startup (repeatable); no interactive console")
    ap.add_argument("--wait-agent", action="store_true",
                    help="with -c: wait for the first agent to connect before running the commands")
    ap.add_argument("--ctl", type=int, default=None, metavar="PORT",
                    help="also listen for remote operator consoles on this TCP port "
                         "(see server/taramis_client.py)")
    ap.add_argument("--headless", action="store_true",
                    help="do not start the local interactive console (use --ctl to drive the server)")
    args = ap.parse_args()
    serve(args.host, args.port, args.http_port, args.tls_port,
          args.tls_cert, args.tls_key, args.command, args.wait_agent,
          ctl_port=args.ctl, headless=args.headless)
