#!/usr/bin/env python3
"""End-to-end test: Cube management server + CUBER agent.

Spawns the real server CLI and the real agent bytecode, drives the CLI over
stdin, and checks that job output flows back and file transfer works.

Usage:  python3 tools/test_cube_e2e.py [--port 9077]

Exit code 0 = all checks passed.
"""
from __future__ import annotations

import argparse
import re
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]


def read_all(p, chunks: int = 8) -> str:
    """Read a text file, tolerating a not-yet-flushed writer."""
    for _ in range(chunks):
        try:
            return p.read_text(encoding="utf-8", errors="replace")
        except OSError:
            time.sleep(0.25)
    return ""


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def compile_agent(tmp: Path) -> Path:
    # Server host/port are placeholders in the agent source.
    return None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=None)
    ap.add_argument("--cuber", default=str(REPO / "build" / "cuber"))
    args = ap.parse_args()
    port = args.port or free_port()
    http_port = free_port()

    tmp = Path(tempfile.mkdtemp(prefix="cube_e2e_"))
    failures: list[str] = []
    procs: list[subprocess.Popen] = []

    try:
        # Compile a fresh agent bound to this port.
        agent_src = (REPO / "agents" / "cube_agent.cube").read_text(encoding="utf-8")
        agent_src = agent_src.replace('SERVER_HOST = "127.0.0.1"', 'SERVER_HOST = "127.0.0.1"')
        agent_src = agent_src.replace(
            'config.set("C2", "PORT", "9001")',
            f'config.set("C2", "PORT", "{port}")')
        agent_cube = tmp / "agent.cube"
        agent_cube.write_text(agent_src, encoding="utf-8")
        agent_bc = tmp / "agent.bc"
        r = subprocess.run(
            [sys.executable, str(REPO / "tools" / "cube_lang.py"),
             str(agent_cube), "-o", str(agent_bc),
             "--globals-base", "128"],
            capture_output=True, text=True)
        if r.returncode != 0:
            print("[e2e] agent compile failed:\n" + r.stdout + r.stderr)
            return 1
        print(f"[e2e] agent compiled ({agent_bc.stat().st_size} bytes)")

        # Start the server (always headless) + the operator client: the
        # whole main phase drives the console through the client, exactly
        # like a real engagement.
        ctl_port = free_port()
        server_log = tmp / "server.log"
        server_fh = open(server_log, "wb")
        server = subprocess.Popen(
            [sys.executable, "-u", str(REPO / "server" / "cube_server.py"),
             "--port", str(port), "--http-port", str(http_port),
             "--ctl", str(ctl_port),
             "--db", str(tmp / "state.db")],
            stdin=subprocess.PIPE, stdout=server_fh, stderr=subprocess.STDOUT)
        procs.append(server)

        client_log = tmp / "client.log"
        client_fh = open(client_log, "wb")
        cli_proc = subprocess.Popen(
            [sys.executable, "-u", str(REPO / "server" / "cube_client.py"),
             "--host", "127.0.0.1", "-p", str(ctl_port)],
            stdin=subprocess.PIPE, stdout=client_fh, stderr=subprocess.STDOUT)
        procs.append(cli_proc)

        # Start agent.
        agent_log = tmp / "agent.log"
        agent_fh = open(agent_log, "wb")
        agent = subprocess.Popen(
            [args.cuber, "-n", "-p", str(agent_bc)],
            stdout=agent_fh, stderr=subprocess.STDOUT)
        procs.append(agent)

        def send(line: str) -> None:
            assert cli_proc.stdin is not None
            cli_proc.stdin.write((line + "\n").encode())
            cli_proc.stdin.flush()

        # Wait for connection: the CLI prints nothing on connect, so probe
        # by asking for the agent list until it appears.
        ok_agent = False
        for _ in range(40):
            time.sleep(0.25)
            if agent.poll() is not None:
                failures.append("agent process exited early")
                break
            send("agents")
            log = read_all(client_log)
            if "platform=linux" in log or "platform=windows" in log:
                ok_agent = True
                break
        if not ok_agent and "agent process exited early" not in failures:
            failures.append("agent never registered")

        send("use 1")
        time.sleep(0.5)

        def run_job(cmd: str, wait: float) -> str:
            pos0 = len(client_log.read_bytes())
            send(cmd)
            time.sleep(wait)
            data = client_log.read_bytes()
            return data[pos0:].decode("utf-8", errors="replace")

        if not failures:
            out = run_job("pwd", 3.0)
            print("[e2e] pwd ->", out.strip().replace("\n", " | ")[:200])
            cwd = str(REPO)
            if cwd not in out:
                failures.append("pwd: expected cwd in output")

        if not failures:
            out = run_job("cd /tmp", 3.0)
            print("[e2e] cd ->", out.strip().replace("\n", " | ")[:120])
            out = run_job("pwd", 3.0)
            if "/tmp" not in out:
                failures.append("cd/pwd: cwd did not change to /tmp")

        if not failures:
            up_src = tmp / "upload_src.txt"
            up_src.write_text("e2e-upload-payload\n", encoding="utf-8")
            out = run_job(f'upload "{up_src}" "{tmp / "uploaded.txt"}"', 4.0)
            got = read_all(tmp / "uploaded.txt")
            if got != "e2e-upload-payload\n":
                failures.append(f"upload: file content mismatch ({got!r})")
            else:
                print("[e2e] upload ok")

        if not failures:
            dl_src = tmp / "download_src.txt"
            dl_src.write_text("e2e-download-payload\n", encoding="utf-8")
            out = run_job(f'download "{dl_src}" "{tmp / "downloaded.txt"}"', 4.0)
            got = read_all(tmp / "downloaded.txt")
            if got != "e2e-download-payload\n":
                failures.append(f"download: file content mismatch ({got!r})")
            else:
                print("[e2e] download ok")

        if not failures:
            # New TUI conveniences: bare wrapper name, `last`, typo hints.
            out = run_job("runbc sysinfo", 5.0)
            if "platform" not in out or "ptr size" not in out:
                failures.append(f"runbc sysinfo (bare wrapper name): {out!r}")
            else:
                print("[e2e] runbc bare wrapper name ok")

            out = run_job("", 3.0)   # empty line: does nothing now
            # (the next shell prompt is the only expected output)
            if "repeat" in out or "job" in out or "ptr size" in out:
                failures.append(f"empty line should be a no-op: {out!r}")
            else:
                print("[e2e] empty line is a no-op ok")

            out = run_job("jobs", 1.0)
            if "done" not in out:
                failures.append(f"jobs table: {out!r}")
            else:
                print("[e2e] jobs table ok")

            out = run_job("last", 5.0)
            if "ptr size" not in out or "re-run" not in out:
                failures.append(f"last (re-run): {out!r}")
            else:
                print("[e2e] last re-run ok")

            out = run_job("runbx sysinfo", 2.0)
            if "did you mean" not in out:
                failures.append(f"typo hint missing: {out!r}")
            else:
                print("[e2e] typo hint ok")

        if not failures:
            out = run_job("ls /etc", 4.0)
            if "hostname" not in out:
                failures.append(f"ls: expected 'hostname' entry in output: {out!r}")
            else:
                print("[e2e] ls ok")

        if not failures:
            # Zero-fork introspection wrappers (no system command spawned).
            out = run_job("runbc ps", 6.0)
            if "job failed" in out or "1 " not in out:
                failures.append(f"runbc ps (zero-fork /proc walk): {out[:120]!r}")
            else:
                print("[e2e] runbc ps ok (no exec)")

            out = run_job("runbc whoami", 6.0)
            if "job failed" in out or ("theo" not in out and "uid=" not in out):
                failures.append(f"runbc whoami (/proc + /etc/passwd): {out[:120]!r}")
            else:
                print("[e2e] runbc whoami ok (no exec)")

            out = run_job("runbc env", 6.0)
            if "job failed" in out or "SHELL" not in out:
                failures.append(f"runbc env (/proc/self/environ): {out[:120]!r}")
            else:
                print("[e2e] runbc env ok (no exec)")

            out = run_job("runbc hostname", 6.0)
            if "job failed" in out or "done in" not in out:
                failures.append(f"runbc hostname: {out[:120]!r}")
            else:
                print("[e2e] runbc hostname ok (no exec)")

            # New builtins: id / uptime / netstat / modules / cat / grep
            out = run_job("id", 6.0)
            if "job failed" in out or "uid=" not in out:
                failures.append(f"id builtin: {out[:120]!r}")
            else:
                print("[e2e] id ok (no exec)")

            out = run_job("uptime", 6.0)
            if "job failed" in out or "uptime" not in out:
                failures.append(f"uptime builtin: {out[:120]!r}")
            else:
                print("[e2e] uptime ok (no exec)")

            out = run_job("netstat", 8.0)
            if "job failed" in out or "LISTEN" not in out:
                failures.append(f"netstat builtin: {out[:120]!r}")
            else:
                print("[e2e] netstat ok (zero fork, some LISTEN sockets)")

            out = run_job("cat /etc/hostname", 6.0)
            if "job failed" in out or not out.strip():
                failures.append(f"cat builtin: {out[:120]!r}")
            else:
                print("[e2e] cat ok")

            out = run_job("grep root /etc/passwd", 7.0)
            if "job failed" in out or "root" not in out:
                failures.append(f"grep builtin: {out[:120]!r}")
            else:
                print("[e2e] grep ok (RE_MATCH)")

            out = run_job("modules", 8.0)
            if "job failed" in out:
                failures.append(f"modules builtin: {out[:120]!r}")
            else:
                print("[e2e] modules ok")

        if not failures:
            # Directory / DNS builtins: dns (raw UDP query), ad (linux
            # domain-join inventory), ldap (only if a local OpenLDAP test
            # server answers on 3890).
            out = run_job("dns example.com a", 6.0)
            if "job failed" in out:
                failures.append(f"dns builtin: {out[:120]!r}")
            elif "dns:" not in out and "answers:" not in out:
                failures.append(f"dns builtin: no report: {out[:120]!r}")
            else:
                print("[e2e] dns ok")

            out = run_job("ad", 6.0)
            if "job failed" in out:
                failures.append(f"ad builtin: {out[:120]!r}")
            elif "ad (linux)" not in out:
                failures.append(f"ad builtin: unexpected output: {out[:120]!r}")
            else:
                print("[e2e] ad (linux inventory) ok")

            ldap_up = False
            try:
                probe = socket.socket()
                probe.settimeout(1.0)
                probe.connect(("127.0.0.1", 3890))
                ldap_up = True
            except OSError:
                pass
            finally:
                probe.close()
            if ldap_up:
                out = run_job(
                    "ldap dc=corp,dc=purple host=127.0.0.1:3890 "
                    "bind=cn=admin,dc=corp,dc=purple pass=admin123", 8.0)
                if "job failed" in out:
                    failures.append(f"ldap builtin: {out[:120]!r}")
                elif "dn: dc=corp,dc=purple" not in out:
                    failures.append(f"ldap builtin: no tree: {out[:120]!r}")
                else:
                    print("[e2e] ldap ok (openldap test server on 3890)")
            else:
                print("[e2e] ldap skipped (no test LDAP on 127.0.0.1:3890)")

            # VM introspection: stat line exposes live VM counters, and the
            # proc table lists the agent's compiled procs.
            out = run_job("vm stat", 6.0)
            if "job failed" in out:
                failures.append(f"vm stat: {out[:120]!r}")
            elif "stack=" not in out or "procs=" not in out:
                failures.append(f"vm stat: unexpected output: {out[:120]!r}")
            else:
                print("[e2e] vm stat ok")

            out = run_job("vm procs", 8.0)
            if "job failed" in out:
                failures.append(f"vm procs: {out[:120]!r}")
            elif "proc " not in out or "argc=" not in out or "name=" not in out:
                failures.append(f"vm procs: unexpected output: {out[:120]!r}")
            elif "name=main" not in out:
                failures.append(f"vm procs: proc names missing: {out[:120]!r}")
            else:
                print("[e2e] vm procs ok (with names)")

        if not failures:
            # A crashing job must not kill the agent nor block the console:
            # the agent reports the error line and still sends DONE.
            fail_src = tmp / "failjob.cube"
            fail_src.write_text(
                "def main():\n"
                "    z = args.count()\n"
                "    print(10 / z)\n"
                "    return 0\n",
                encoding="utf-8")
            out = run_job(f"runbc {fail_src}", 6.0)
            if "job failed" not in out or "division by zero" not in out:
                failures.append(f"failing job report missing: {out!r}")
            else:
                print("[e2e] failing job error report ok")
            # The agent must survive the crashing job.
            out = run_job("pwd", 3.0)
            if str(REPO) not in out and "/tmp" not in out:
                failures.append(f"agent unhealthy after crashing job: {out!r}")
            else:
                print("[e2e] agent alive after crashing job")

        if not failures:
            # ---- FFI dispatch hooks -------------------------------------
            # A job installs a hook on libc getpid, has its own ffi call
            # redirected to a bytecode proc (rewrite + chain to __orig), and
            # removes it. The vm introspection must list the hook while it
            # is installed - from a second job, so we check the listing
            # within the same payload.
            hook_src = tmp / "hookjob.cube"
            hook_src.write_text(
                "def proc_3500():\n"
                "    return ffi.call(ffi.import_(\"libc.so.6\", "
                "\"__orig.getpid\")) + 1000\n"
                "\n"
                "def main():\n"
                "    f = ffi.import_(\"libc.so.6\", \"getpid\")\n"
                "    hid = hook.install(f, 3500)\n"
                "    print(\"hook id:\", hid)\n"
                "    print(vm.introspect(7))\n"
                "    r = ffi.call(f)\n"
                "    print(\"hooked getpid ->\", r)\n"
                "    native = ffi.call(f)\n"
                "    # both calls are intercepted, so both carry the +1000\n"
                "    # rewrite and their difference must be exactly 0\n"
                "    print(\"sanity: still hooked ->\", native - r)\n"
                "    hook.remove(hid)\n"
                "    print(\"native getpid ->\", ffi.call(f))\n"
                "    return 0\n",
                encoding="utf-8")
            out = run_job(f"runbc {hook_src}", 12.0)
            if "job failed" in out:
                failures.append(f"hook job failed: {out[:200]!r}")
            elif "hooked getpid ->" not in out or "-> proc 3500" not in out:
                failures.append(f"hook job: unexpected output: {out[:300]!r}")
            elif "sanity: still hooked -> 0" not in out:
                failures.append(f"hook not persistent within job: {out[:300]!r}")
            else:
                print("[e2e] FFI dispatch hook ok (install/intercept/list/remove)")

        if not failures:
            # ---- C2 profile + transports --------------------------------
            out = run_job("c2 show", 4.0)
            if "transport : tcp" not in out:
                failures.append(f"c2 show: expected tcp profile: {out!r}")
            else:
                print("[e2e] c2 show (tcp) ok")

            out = run_job("c2 set poll 300", 4.0)
            out = run_job("c2 jitter 50", 4.0)
            out = run_job("c2 show", 4.0)
            if "poll ms   : 300" not in out or "jitter ms : 50" not in out:
                failures.append(f"c2 set poll/jitter: profile not applied: {out!r}")
            else:
                print("[e2e] c2 set poll/jitter ok")

            # Switch the LIVE agent to HTTP beacons (server's http port).
            out = run_job(f"c2 set transport http {http_port}", 8.0)
            out = run_job("c2 show", 6.0)
            if "transport : http" not in out:
                failures.append(f"transport switch to http failed: {out!r}")
            else:
                print("[e2e] transport switch to http ok")

            # Jobs must still flow over pure HTTP beacons.
            out = run_job("runbc sysinfo", 6.0)
            if "platform" not in out:
                failures.append(f"runbc over http: no output: {out!r}")
            else:
                print("[e2e] runbc over http ok")

            # And back to TCP (the console session must survive both ways).
            out = run_job(f"c2 set transport tcp {port}", 8.0)
            out = run_job("c2 show", 6.0)
            if "transport : tcp" not in out:
                failures.append(f"transport switch back to tcp failed: {out!r}")
            else:
                print("[e2e] transport switch back to tcp ok")

            out = run_job("pwd", 4.0)
            if str(REPO) not in out and "/tmp" not in out:
                failures.append(f"agent unhealthy after transport round-trip: {out!r}")
            else:
                print("[e2e] agent alive after transport round-trip")

        if not failures:
            # ---- headless server + remote operator client ----------------
            # Second server instance driven entirely through its control
            # socket: no local console, CUBE jobs pushed client-side.
            ctl_port = free_port()
            srv2_port = free_port()
            srv2 = subprocess.Popen(
                [sys.executable, "-u", str(REPO / "server" / "cube_server.py"),
                 "--port", str(srv2_port), "--ctl", str(ctl_port), "--headless",
                "--db", str(tmp / "state2.db")],
                stdout=open(tmp / "srv2.log", "wb"), stderr=subprocess.STDOUT)
            procs.append(srv2)

            client = [sys.executable, "-u",
                      str(REPO / "server" / "cube_client.py"),
                      "-p", str(ctl_port)]

            # Wait until a client can see the agent on the second server.
            def compile_variant2(name: str, src: str) -> Path:
                cube = tmp / name
                cube.write_text(src, encoding="utf-8")
                bc = tmp / (name + ".bc")
                r = subprocess.run(
                    [sys.executable, str(REPO / "tools" / "cube_lang.py"),
                     str(cube), "-o", str(bc), "--globals-base", "128"],
                    capture_output=True, text=True)
                if r.returncode != 0:
                    failures.append(f"{name} compile failed")
                return bc

            agent2_bc = compile_variant2(
                "agent2.cube",
                agent_src.replace(f'config.set("C2", "PORT", "{port}")',
                                  f'config.set("C2", "PORT", "{srv2_port}")'))
            if not failures:
                agent2 = subprocess.Popen(
                    [args.cuber, agent2_bc],
                    stdout=open(tmp / "agent2.log", "wb"), stderr=subprocess.STDOUT)
                procs.append(agent2)

                ok_ctl = False
                for _ in range(20):
                    time.sleep(0.5)
                    r = subprocess.run(client + ["-c", "agents"],
                                       capture_output=True, text=True, timeout=10)
                    if "platform=" in r.stdout:
                        ok_ctl = True
                        break
                if not ok_ctl:
                    failures.append("headless: agent never visible through the client")
                else:
                    print("[e2e] headless server + client: agent visible")

            if not failures:
                # A CUBE job whose source only exists on the operator's side:
                # the client pushes it, the server compiles and dispatches.
                good_src = tmp / "ctl_job.cube"
                good_src.write_text('print("cube-over-ctl-ok")\n', encoding="utf-8")
                bad_src = tmp / "ctl_broken.cube"
                bad_src.write_text('def broken(:\n    pass\n', encoding="utf-8")
                r = subprocess.run(
                    client + ["-c", "use 1",
                               "-c", "pwd",
                               "-c", f"runbc {good_src}",
                               "-c", f"runbc {bad_src}"],
                    capture_output=True, text=True, timeout=30)
                out = r.stdout
                if "unknown agent" in out or "use:" in out or "not in an agent session" in out:
                    print("[e2e] headless: no agent session:", out[:400])
                    failures.append("headless: client lost the agent session")
                elif str(REPO) not in out and "/tmp" not in out:
                    failures.append(f"headless: pwd via client: {out[:200]!r}")
                elif "cube-over-ctl-ok" not in out:
                    failures.append(f"headless: pushed CUBE job output missing: {out[:300]!r}")
                elif "cube-push-" not in out:
                    # The job must reference the server-side push dir copy,
                    # proving the file went through the control-socket push.
                    failures.append(f"headless: CUBE not routed through the push dir: {out[:300]!r}")
                else:
                    print("[e2e] headless: pushed CUBE ran on the agent through the client")
                if "syntax error" not in out or "line 1" not in out:
                    failures.append(f"headless: broken CUBE error report missing: {out[:300]!r}")
                else:
                    print("[e2e] headless: broken CUBE reported with a source location")

            if not failures:
                # File transfers through the client: push/round-trip via the
                # control socket, not via server-visible paths.
                up_src = tmp / "ctl_up.txt"
                up_src.write_text("ctl-transfer-through-client\n", encoding="utf-8")
                r = subprocess.run(
                    client + ["-c", "use 1",
                               "-c", f"upload {up_src} {tmp}/ctl_up_remote.txt",
                               "-c", f"download {tmp}/ctl_up_remote.txt {tmp}/ctl_up_back.txt"],
                    capture_output=True, text=True, timeout=40)
                out = r.stdout
                got = read_all(tmp / "ctl_up_back.txt")
                if got != "ctl-transfer-through-client\n":
                    failures.append(
                        f"headless: client upload/download round-trip mismatch ({got!r}); "
                        f"client output: {out[:300]!r}")
                else:
                    print("[e2e] headless: upload/download through the client ok")

        if not failures:
            # ---- agent chaining: relay a second agent through the first ----
            link_port = free_port()

            def compile_variant(name: str, src: str) -> Path:
                cube = tmp / name
                cube.write_text(src, encoding="utf-8")
                bc = tmp / (name + ".bc")
                r = subprocess.run(
                    [sys.executable, str(REPO / "tools" / "cube_lang.py"),
                     str(cube), "-o", str(bc), "--globals-base", "128"],
                    capture_output=True, text=True)
                if r.returncode != 0:
                    failures.append(f"{name} compile failed")
                    return bc
                return bc

            relay_bc = compile_variant(
                "relay.cube",
                agent_src.replace('config.set("C2", "LNKP", "")',
                                   f'config.set("C2", "LNKP", "{link_port}")'))
            child_bc = compile_variant(
                "child.cube",
                agent_src.replace(f'config.set("C2", "PORT", "{port}")',
                                  f'config.set("C2", "PORT", "{link_port}")'))
            if not failures:
                relay = subprocess.Popen(
                    [args.cuber, relay_bc],
                    stdout=open(tmp / "relay.log", "wb"), stderr=subprocess.STDOUT)
                procs.append(relay)
                time.sleep(1.0)
                child = subprocess.Popen(
                    [args.cuber, child_bc],
                    stdout=open(tmp / "child.log", "wb"), stderr=subprocess.STDOUT)
                procs.append(child)

                ok_link = False
                link_id = "0"
                for _ in range(40):
                    send("agents")
                    time.sleep(0.3)
                    log_tail = read_all(client_log)
                    if "transport=link" in log_tail:
                        for ln in log_tail.splitlines():
                            if "transport=link" in ln:
                                m = re.search(r"^\s*(?:[*\s])(\d+)\s", ln)
                                if m:
                                    link_id = m.group(1)
                                    ok_link = True
                        break
                if not ok_link:
                    failures.append("chained agent never appeared (relay link)")
                else:
                    print(f"[e2e] chained agent registered (aid={link_id})")
                    out = run_job(f"use {link_id}", 1.0)
                    out = run_job("runbc whoami", 8.0)
                    if "job failed" in out or ("theo" not in out and "uid=" not in out):
                        failures.append(f"chained job through relay: {out[:120]!r}")
                    else:
                        print("[e2e] agent chaining ok (job + output through the relay)")
                    out = run_job("use 1", 1.0)
            # chained processes get killed by the finally block

        send("exit")
        cli_proc.stdin.close()
        cli_proc.wait(timeout=5)
        server.terminate()
        server.wait(timeout=5)
        client_fh.close()
        server_fh.close()
        agent_fh.close()

        print(f"[e2e] logs kept in {tmp}")
        if failures:
            print("[e2e] FAILURES:")
            for f in failures:
                print("  -", f)
            print("[e2e] client tail:")
            print("\n".join(read_all(client_log).splitlines()[-30:]))
            print("[e2e] server tail:")
            print("\n".join(read_all(server_log).splitlines()[-30:]))
            print("[e2e] agent log:")
            print(read_all(agent_log))
            return 1
        print("[e2e] all checks passed")
        shutil.rmtree(tmp, ignore_errors=True)
        return 0
    finally:
        for p in procs:
            if p.poll() is None:
                p.kill()


if __name__ == "__main__":
    raise SystemExit(main())
