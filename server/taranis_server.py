#!/usr/bin/env python3
"""Taranis management server - entry point.

The server pieces live in sibling modules:
- taranis_core.py     agent protocol, shared state (ServerState/Agent/Job),
                      TLG job compilation, module resolution, thread stdout
- taranis_console.py  the operator console commands (TaranisCLI, cmd.Cmd)
- taranis_commands.py listen / bake / db operator commands (TaranisCLI mixin)
- taranis_ctl.py      control socket for remote operator clients (headless)
- taranis_listen.py   dynamic listeners (tcp/http/https, open-close runtime)
- taranis_beacon.py   HTTP/HTTPS beacon transport for the listeners
- taranis_db.py       the local sqlite state store (listeners, agents, jobs)

This module wires them together: listeners, the serve() lifecycle and the
command-line interface. Nothing is preconfigured at startup unless asked: the
usual deployment is a headless server plus a control socket, and the operator
opens listeners with `listen open ...` (they are remembered in the state db
and reopened on the next start).

See docs/management_server.md for the console reference and the
headless/client workflow.
"""

from __future__ import annotations

import argparse
import socket
import sys
import tempfile
import time
from pathlib import Path
from typing import List, Optional

from taranis_core import (C, ServerState, _ThreadOut, _THREAD_OUT, set_push_dir,
                          AgentThread)
from taranis_console import TaranisCLI
from taranis_ctl import start_control_listener
from taranis_listen import open_listener, restore_listeners
from taranis_db import StateDB

# Re-exports for programmatic users importing this module (e.g. tests).
from taranis_core import (Agent, Job, compile_tlg_source, process_agent_line)  # noqa: F401

DEFAULT_DB_PATH = "taranis_state.db"


def serve(host: str, port: Optional[int] = None,
          http_port: Optional[int] = None,
          tls_port: Optional[int] = None,
          tls_cert: Optional[str] = None, tls_key: Optional[str] = None,
          commands: Optional[List[str]] = None, wait_agent: bool = False,
          ctl_port: Optional[int] = None, headless: bool = False,
          db_path: str = DEFAULT_DB_PATH, restore: bool = True) -> None:
    # From here on, sys.stdout is a per-thread router: control-socket threads
    # print to their own connection, everything else to the real stdout.
    if not isinstance(sys.stdout, _ThreadOut):
        _THREAD_OUT.default = sys.stdout
        sys.stdout = _THREAD_OUT
    set_push_dir(Path(tempfile.mkdtemp(prefix="taranis-push-")))

    db = None if db_path in ("off", "none") else StateDB(db_path or "off")
    st = ServerState(db=db)
    if db is not None and db.enabled:
        db.log_event("server_start", f"headless={headless}")
        print(f"[server] state db: {db.path}")

    # Listeners to open now: nothing is prechosen; this order is
    # 1. the listeners remembered by the state db (reopen, best effort),
    # 2. then the explicit --port/--http-port/--tls-port requests.
    if restore and db is not None and db.enabled:
        n = restore_listeners(st, db)
        if n:
            print(f"[server] restored {n} listener(s) from the state db")
    for kind, p, cert, key in (
            ("tcp", port, None, None),
            ("http", http_port, None, None),
            ("https", tls_port, tls_cert, tls_key)):
        if not p:
            continue
        ok, msg = open_listener(st, kind, host, p, cert=cert, key=key)
        print(f"[server] {msg}" if ok else f"[server] {msg}")

    if commands:
        cli = TaranisCLI(st)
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
        print(f"[server] headless mode: no local console "
              f"(control socket: {' :' + str(ctl_port) if ctl_port else 'off'})")
        try:
            while True:
                time.sleep(3600.0)
        except KeyboardInterrupt:
            print("[server] shutting down")
        return

    TaranisCLI(st).cmdloop()


if __name__ == "__main__":
    import argparse

    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=None,
                    help="open a TCP agent listener on this port "
                         "(all listeners are otherwise opened at runtime "
                         "with: listen open ...)")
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
                         "(see server/taranis_client.py)")
    ap.add_argument("--headless", action="store_true",
                    help="do not start the local interactive console (use --ctl to drive the server)")
    ap.add_argument("--db", default=DEFAULT_DB_PATH, metavar="PATH",
                    help="sqlite state file (listeners, agent sessions, job history); "
                         "default: taranis_state.db in the working directory; "
                         "'off' disables persistence")
    ap.add_argument("--no-restore", action="store_true",
                    help="do not reopen the listeners remembered in the state db")
    args = ap.parse_args()
    serve(args.host, args.port, args.http_port, args.tls_port,
          args.tls_cert, args.tls_key, args.command, args.wait_agent,
          ctl_port=args.ctl, headless=args.headless,
          db_path=args.db, restore=not args.no_restore)

