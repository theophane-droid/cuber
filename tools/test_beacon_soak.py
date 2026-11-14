#!/usr/bin/env python3
"""Long-duration beacon soak: agent reliability + resource bounds.

Spawns a chaos server (accepts, replies NOOP, periodically goes silent /
floods garbage / closes) against the real agent bytecode compiled with a
short poll. For ~4 minutes it samples the agent's RSS and open fds and
verifies at the end:

  - the agent is alive and jobs still complete (DONE received recently)
  - fd count stable (socket handles must not leak across reconnects)
  - RSS flat after VM warmup (no per-cycle or per-job memory leak)

The per-run baseline is taken AFTER 15 s of warmup cycles: the VM has a
one-time init ramp, what matters for a long-duration beacon is the slope
afterwards.

Chaos schedule on the global poll count:
  every 37th poll  -> silent close (no reply at all; agent must time out,
                     reconnect, and NOT leak the socket handle)
  every 211th poll -> 300 KiB without a newline then close (rx_buf cap)
  every 23rd poll   -> a job module to execute (default: a churn job
                     exercising strings + mem handles)

Usage:
  python3 tools/test_beacon_soak.py                # full 240 s
  SOAK_DUR=60 python3 tools/test_beacon_soak.py    # quick pass (warn: the
                     polls>... criterion assumes the full duration)

Exit 0 = PASS. This test is the regression gate for the long-duration
audit guarantees (see docs/agent.md, "Long-run reliability").
"""
import os
import socket
import subprocess
import sys
import threading
import time
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
DUR = Path(tempfile.mkdtemp(prefix="cuber_soak_"))

# The default churn job: exercises string concat, mem handles and OUT
# framing - the value paths that historically leaked.
CHURN_JOB_SRC = """
def main():
    s = ""
    i = 0
    while i < 400:
        s = s + "0123456789abcdef"
        i = i + 1
    print("churn len " + str(host("STRLEN", s)))
    b = mem.new(65536)
    host("MEM_FILL", b, 0, 65536, 65)
    print("mem read " + str(bytes.len(mem.read(b, 0, 1024))))
    return 0


main()
"""


def compile_job_hex() -> str:
    src_path = DUR / "churn_job.cube"
    src_path.write_text(CHURN_JOB_SRC, encoding="utf-8")
    bc_path = DUR / "churn_job.bc"
    r = subprocess.run(
        [sys.executable, str(REPO / "tools" / "cube_lang.py"),
         str(src_path), "-o", str(bc_path),
         "--proc-id-base", "3000", "--helper-base", "6000"],
        capture_output=True, text=True)
    if r.returncode != 0:
        print("[soak] churn job compile failed:\n" + r.stdout + r.stderr)
        sys.exit(1)
    return bc_path.read_bytes().hex()


JOB_HEX = compile_job_hex()

stats = {
    "polls": 0, "jobs_sent": 0, "done": 0, "out": 0,
    "conn_accepted": 0, "silent_closes": 0, "garbage_sends": 0,
    "last_done_age_monotonic": 0,
}
lock = threading.Lock()
stop = False


def handle(conn):
    with lock:
        stats["conn_accepted"] += 1
    conn.settimeout(10)
    buf = b""
    try:
        while not stop:
            try:
                chunk = conn.recv(65536)
            except socket.timeout:
                return
            if not chunk:
                return
            buf += chunk
            if len(buf) > 8 * 1024 * 1024:
                return
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                txt = raw.decode(errors="replace").strip()
                if txt.startswith(("HELLO", "ID")) or txt.startswith("OUT"):
                    if txt.startswith("OUT"):
                        with lock:
                            stats["out"] += 1
                    continue
                if txt.startswith("DONE"):
                    with lock:
                        stats["done"] += 1
                        stats["last_done_age_monotonic"] = time.monotonic()
                    continue
                if not txt.startswith("POLL"):
                    continue
                with lock:
                    stats["polls"] += 1
                    n = stats["polls"]
                # deterministic chaos schedule on the global poll count
                import os as _os
                havoc = int(_os.environ.get("SOAK_HAVOC", "1"))
                jobrate = int(_os.environ.get("SOAK_JOBRATE", "23"))
                if havoc and n % 37 == 0:   # silent close: no reply at all
                    with lock:
                        stats["silent_closes"] += 1
                    return
                if havoc and n % 211 == 0: # garbage without newline then close
                    with lock:
                        stats["garbage_sends"] += 1
                    conn.sendall(b"Z" * 300 * 1024)
                    return
                if n % jobrate == 0:        # a job to execute
                    with lock:
                        stats["jobs_sent"] += 1
                    conn.sendall((JOB_HEX + "\n").encode())
                else:
                    conn.sendall(b"NOOP\n")
    finally:
        conn.close()


def free_port() -> int:
    sk = socket.socket()
    sk.bind(("127.0.0.1", 0))
    port = sk.getsockname()[1]
    sk.close()
    return port


PORT = free_port()


def serve():
    global stop
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", PORT))
    srv.listen(64)
    srv.settimeout(1.0)
    while not stop:
        try:
            c, _ = srv.accept()
        except socket.timeout:
            continue
        threading.Thread(target=handle, args=(c,), daemon=True).start()
    srv.close()


def main():
    global stop
    # agent: fast poll, tcp, pointing at the chaos server
    src = (REPO / "agents" / "cube_agent.cube").read_text()
    src = src.replace('config.set("C2", "PORT", "9001")', f'config.set("C2", "PORT", "{PORT}")')
    src = src.replace("config.set(\"C2\", \"POLL\", 200)", "config.set(\"C2\", \"POLL\", 25)")
    cube = DUR / "soak_agent.cube"
    cube.write_text(src)
    bc = DUR / "soak_agent.bc"
    r = subprocess.run([sys.executable, str(REPO / "tools" / "cube_lang.py"),
                        str(cube), "-o", str(bc), "--globals-base", "128"],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stderr

    threading.Thread(target=serve, daemon=True).start()
    agent = subprocess.Popen([str(REPO / "build" / "cuber"), "-n", "-p", str(bc)],
                             stdout=subprocess.DEVNULL,
                             stderr=open(DUR / "agent.err", "wb"))

    def sample():
        st = Path(f"/proc/{agent.pid}/status")
        if not st.exists():
            return -1, -1
        rss = int(st.read_text().split("VmRSS:")[1].split()[0])
        fds = len(list(Path(f"/proc/{agent.pid}/fd").iterdir()))
        return rss, fds

    t0 = time.monotonic()
    base_rss, base_fds = sample()
    print(f"[soak] start pid={agent.pid} rss={base_rss} kB fds={base_fds}")
    time.sleep(15)
    base_rss, base_fds = sample()
    print(f"[soak] warmup baseline rss={base_rss} kB fds={base_fds}")
    import os as _ose
    DUR_S = int(_ose.environ.get("SOAK_DUR", "240"))
    checks = []
    while time.monotonic() - t0 < DUR_S:
        time.sleep(15)
        rss, fds = sample()
        polls = stats["polls"]
        print(f"[soak] t={time.monotonic()-t0:4.0f}s rss={rss:5d} kB fds={fds} polls={polls} jobs={stats['jobs_sent']} done={stats['done']} out={stats['out']} resets={stats['conn_accepted']} silent={stats['silent_closes']} garbage={stats['garbage_sends']}")
        checks.append((rss, fds, polls))
    stop = True
    time.sleep(1)
    final_rss, final_fds = sample()
    alive = agent.poll() is None
    polls = stats["polls"]
    jobs = stats["jobs_sent"]
    done_recent = (stats["done"] > 0 and
                   time.monotonic() - stats["last_done_age_monotonic"] < 30)
    print(f"[soak] END rss {base_rss} -> {final_rss} kB, fds {base_fds} -> {final_fds}")
    print(f"[soak] cycles~{polls} jobs={jobs} done={stats['done']} out={stats['out']} reconnects={stats['conn_accepted']} silent_closes={stats['silent_closes']} garbage={stats['garbage_sends']}")
    ok = (alive and polls > min(5000, DUR_S * 25) and done_recent
          and final_fds <= base_fds + 3
          and final_rss <= base_rss + 512)
    print("[soak] VERDICT:", "PASS" if ok else "FAIL",
          f"(alive={alive} polls={polls} done_recent={done_recent} "
          f"fds_delta={final_fds-base_fds} rss_delta={final_rss-base_rss})")
    agent.kill()
    return 0 if ok else 1


sys.exit(main())
