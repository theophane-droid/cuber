"""Dynamic listeners for the Taranis server.

Listeners are not fixed at startup: the operator opens and closes them at
runtime from the console (local or through the client control socket):

  listen                        list open listeners
  listen open tcp   <port> [host]
  listen open http   <port> [host]
  listen open https  <port> [host] [cert=<pem> key=<pem>]
  listen close <port>

Every open/close is persisted in the state database, so a restarted server
reopens the listeners its state file remembers (see taranis_db.py).
"""

from __future__ import annotations

import socket
import threading
import time
from typing import Dict, Optional, Tuple

from taranis_beacon import (_ensure_tls_cert, start_beacon_listener,
                            start_beacon_listener_tls)
from taranis_core import ServerState, AgentThread, REPO_ROOT

_KINDS = ("tcp", "http", "https")


def _bind_with_retry(binder, attempts: int = 10, delay: float = 0.2):
    """Call binder() retrying EADDRINUSE for ~2s.

    A listener closed a moment ago keeps its bind for a short moment (the
    accept/poll teardown is asynchronous), so close-then-reopen on the same
    port needs a small window before the kernel releases it.
    """
    last = None
    for _ in range(attempts):
        try:
            binder()
            return None
        except OSError as e:
            last = e
            time.sleep(delay)
    return last


class Listener:
    """One open listener: transport, bind address and its stop handle."""

    def __init__(self, transport: str, host: str, port: int, stopper, params: str = ""):
        self.transport = transport
        self.host = host
        self.port = port
        self.params = params
        self._stopper = stopper

    def stop(self) -> None:
        if self._stopper is not None:
            try:
                self._stopper()
            except Exception:
                pass
            self._stopper = None


def open_listener(st: ServerState, kind: str, host: str, port: int,
                  cert: Optional[str] = None, key: Optional[str] = None
                  ) -> Tuple[bool, str]:
    """Open a listener. Returns (ok, human message)."""
    if kind not in _KINDS:
        return False, f"unknown transport {kind!r} (tcp | http | https)"
    if not (0 < port < 65536):
        return False, f"invalid port {port}"
    if port in st.listeners:
        return False, f"port {port} is already open ({st.listeners[port].transport})"

    if kind == "tcp":
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        err = _bind_with_retry(lambda: (srv.bind((host, port)), srv.listen(64)))
        if err is not None:
            srv.close()
            return False, f"bind {host}:{port} failed: {err}"

        # Poll instead of blocking in accept(): a blocked accept() keeps the
        # fd (and the bind) alive, so a close from another thread would not
        # actually release the port (verified on Linux).
        stop_event = threading.Event()

        def accept_loop() -> None:
            srv.settimeout(0.4)
            while not stop_event.is_set():
                try:
                    c, addr = srv.accept()
                except socket.timeout:
                    continue
                except OSError:
                    return
                c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                a = st.add_agent(c, addr)
                AgentThread(st, a).start()

        def stop_tcp() -> None:
            stop_event.set()
            try:
                srv.close()
            except OSError:
                pass

        threading.Thread(target=accept_loop, daemon=True).start()
        lis = Listener("tcp", host, port, stop_tcp)
    elif kind == "http":
        holder = {}

        def make_http():
            s = start_beacon_listener(st, host, port)
            if s is None:
                raise OSError("bind failed")
            holder["srv"] = s

        err = _bind_with_retry(make_http)
        if err is not None:
            return False, f"bind {host}:{port} failed ({err})"
        srv = holder["srv"]
        lis = Listener("http", host, port, srv.shutdown)
    else:  # https
        params = ""
        if cert and key:
            c, k = cert, key
            params = f"cert={cert} key={key}"
        else:
            c, k = _ensure_tls_cert(None, None)
            if not (c and k):
                return False, ("no cert given and openssl self-signing failed "
                               "(pass cert=<pem> key=<pem>)")
        holder = {}

        def make_https():
            s = start_beacon_listener_tls(st, host, port, c, k)
            if s is None:
                raise OSError("bind failed")
            holder["srv"] = s

        err = _bind_with_retry(make_https)
        if err is not None:
            return False, f"bind {host}:{port} failed ({err})"
        srv = holder["srv"]
        lis = Listener("https", host, port, srv.shutdown, params)

    with st.lock:
        st.listeners[port] = lis
    if st.db is not None:
        st.db.log_event("listener_open", f"{kind} {host}:{port}")
        st.db.listener_set(host, port, kind, lis.params)
    return True, f"{kind} listener open on {host}:{port}"


def close_listener(st: ServerState, port: int) -> Tuple[bool, str]:
    """Close the listener bound to `port`."""
    with st.lock:
        lis = st.listeners.pop(port, None)
    if lis is None:
        return False, f"no listener on port {port}"
    lis.stop()
    if st.db is not None:
        st.db.log_event("listener_close", f"{lis.transport} {lis.port}")
        st.db.listener_set_closed(port)
    return True, f"{lis.transport} listener on {lis.port} closed"


def list_listeners(st: ServerState):
    with st.lock:
        return sorted(st.listeners.values(), key=lambda l: l.port)


def restore_listeners(st: ServerState, db) -> int:
    """Reopen the listeners remembered by the state database."""
    n = 0
    if db is None:
        return 0
    for cfg in db.listeners_config():
        host = cfg["host"] or "0.0.0.0"
        params = dict(kv.split("=", 1) for kv in cfg["params"].split() if "=" in kv)
        ok, _msg = open_listener(st, cfg["transport"], host, cfg["port"],
                                 cert=params.get("cert"), key=params.get("key"))
        if ok:
            n += 1
        else:
            db.listener_set_closed(cfg["port"])
            print(f"[server] could not reopen {cfg['transport']} listener "
                  f"on {host}:{cfg['port']}; dropping it from the state db")
    return n
