"""HTTP/HTTPS beacon transport for the Taramis server.

POST /beacon: one HTTP exchange = one agent poll cycle. The request body
carries the same line protocol as the TCP transport; agents created here
are persistent, keyed by their beacon identity and appear in `agents` like
TCP sessions.
"""

from __future__ import annotations

import socket
import ssl
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import List, Optional, Tuple

from taramis_core import (REPO_ROOT, _hex, _readline, _sendall, _unhex,
                          C, process_agent_line, ServerState)

class BeaconHandler(BaseHTTPRequestHandler):
    """POST /beacon: one HTTP exchange = one agent poll cycle.

    The request body carries the same line protocol as the TCP transport
    (HELLO/ID/OUT/DONE/POLL); the response body carries the replies
    (NOOP or JOB + bytecode hex). Agents created here are persistent and
    keyed by their beacon identity, so they appear in `agents` like TCP
    sessions.
    """
    server_version = "Taramis"

    def log_message(self, fmt: str, *args) -> None:  # silence per-request spam
        pass

    def do_POST(self) -> None:
        st: "ServerState" = self.server.st  # type: ignore[attr-defined]
        if self.path not in ("/beacon", "/b", "/"):
            self.send_error(404)
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            length = 0
        body = self.rfile.read(length).decode("utf-8", errors="replace") if length else ""

        # Split keeping the trailing newline on each line.
        lines = body.splitlines(keepends=True)

        # Identify the beacon: the ID line (present on every beacon body
        # from our agent). Unknown/blank id -> anonymous, answered but not
        # attached to a persistent session.
        bid = ""
        for ln in lines:
            if ln.startswith("ID "):
                bid = ln[3:].strip()
                break

        agent = None
        if bid and len(bid) <= 64:
            addr = (self.client_address[0], self.client_address[1])
            transport = getattr(self.server, "transport_label", "http")
            agent = st.beacon_agent(bid, addr, transport)

        resp: List[str] = []
        for ln in lines:
            if agent is not None:
                process_agent_line(st, agent, ln, None, resp)
            elif ln == "POLL\n":
                resp.append("NOOP\n")

        payload = "".join(resp).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.close_connection = True


def start_beacon_listener(st: ServerState, host: str, port: int):
    """Serve HTTP beacons on `port` (also answers GET / with a plain 200).

    Returns the server object (stop it via .shutdown()), or None on failure.
    """
    class Srv(ThreadingHTTPServer):
        daemon_threads = True
        allow_reuse_address = True

        def __init__(self, addr) -> None:
            super().__init__(addr, BeaconHandler)
            self.st = st

    def serve_get(self) -> None:  # type: ignore[misc]
        try:
            length = int(self.headers.get("Content-Length", "0"))  # type: ignore[attr-defined]
            if length:
                self.rfile.read(length)
        except Exception:
            pass
        payload = b"taramis beacon endpoint\nPOST /beacon with agent line protocol\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.close_connection = True

    BeaconHandler.do_GET = serve_get  # type: ignore[assignment]

    try:
        srv = Srv((host, port))
    except OSError as e:
        print(f"[server] HTTP listener on {host}:{port} failed: {e}")
        return None
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def _ensure_tls_cert(cert: Optional[str], key: Optional[str]
                     ) -> Tuple[Optional[str], Optional[str]]:
    """Return (cert, key) paths, generating a self-signed pair if missing."""
    if cert and key:
        return cert, key
    if not cert and not key:
        d = Path.home() / ".taramis"
        cert, key = str(d / "tls.pem"), str(d / "tls.key")
        if Path(cert).exists() and Path(key).exists():
            return cert, key
        d.mkdir(parents=True, exist_ok=True)
        print("[server] generating a self-signed TLS certificate "
              f"({cert}; agents must run with --insecure-tls or the lab policy)")
        r = subprocess.run(
            ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
             "-days", "3650", "-subj", "/CN=taramis",
             "-keyout", key, "-out", cert],
            capture_output=True)
        if r.returncode != 0:
            print("[server] openssl failed to generate a certificate; "
                  "pass --tls-cert/--tls-key explicitly")
            return None, None
        return cert, key
    print("--tls-cert and --tls-key must be given together")
    return None, None


def start_beacon_listener_tls(st: "ServerState", host: str, port: int,
                              cert: str, key: str):
    """Serve the same beacon endpoint as HTTP but wrapped in TLS (HTTPS).

    Returns the server object (can be stopped via .shutdown()), or None on
    failure (cert load error, port in use, ...).
    """
    import ssl
    class Srv(ThreadingHTTPServer):
        daemon_threads = True
        allow_reuse_address = True
        transport_label = "https"

        def __init__(self, addr) -> None:
            super().__init__(addr, BeaconHandler)
            self.st = st

    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    try:
        ctx.load_cert_chain(cert, key)
    except (OSError, ssl.SSLError) as e:
        print(f"[server] failed to load TLS cert/key: {e}")
        return None
    try:
        srv = Srv((host, port))
    except OSError as e:
        print(f"[server] HTTPS listener on {host}:{port} failed: {e}")
        return None
    srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv
