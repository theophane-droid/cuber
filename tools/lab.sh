#!/usr/bin/env bash
# One-command purple-team lab: build the engine, start the management console
# in this terminal, launch local agents against it, clean up on exit.
#
# Usage:
#   bash tools/lab.sh                 # engine + console + one agent on 127.0.0.1
#   bash tools/lab.sh --port 9123     # pick the port
#   bash tools/lab.sh --agents 2      # start two agents
#   bash tools/lab.sh --http 9080     # also serve HTTP beacons on 9080 (transport='http')
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

PORT=9001
AGENTS=1
HTTP_PORT=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --port)   PORT="$2"; shift 2 ;;
    --agents) AGENTS="$2"; shift 2 ;;
    --http)   HTTP_PORT="$2"; shift 2 ;;
    *) echo "unknown option: $1" >&2; exit 1 ;;
  esac
done

BUILD="$ROOT/build_lab"
say(){ echo "[lab] $*"; }

# ---- 1. Build the bytecode engine (size-optimized Release) ----
say "building cuber..."
if command -v clang >/dev/null 2>&1; then
  CC=clang cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null
else
  cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null
fi
cmake --build "$BUILD" -j"$(nproc)" >/dev/null
say "cuber: $BUILD/cuber ($(stat -c%s "$BUILD/cuber") bytes)"

# ---- 2. Compile the agent bound to this port ----
mkdir -p /tmp/lab_logs
say "compiling agent for 127.0.0.1:$PORT ..."
port="$PORT" python3 - <<'PY'
import os, subprocess, sys
port = os.environ["port"]
src = open("agents/cube_agent.cube", encoding="utf-8").read()
src = src.replace('config.set("C2", "PORT", "9001")', f'config.set("C2", "PORT", "{port}")')
open("/tmp/lab_agent.cube", "w", encoding="utf-8").write(src)
r = subprocess.run([sys.executable, "tools/cube_lang.py",
                    "/tmp/lab_agent.cube", "-o", "/tmp/lab_agent.bc",
                    "--globals-base", "128"], capture_output=True, text=True)
if r.returncode != 0:
    print(r.stdout + r.stderr); sys.exit(1)
PY
say "agent bytecode: /tmp/lab_agent.bc"

# ---- 3. Agents in the background, console in this terminal ----
HTTP_ARGS=()
if [[ -n "$HTTP_PORT" ]]; then
  HTTP_ARGS=(--http-port "$HTTP_PORT")
fi

cleanup(){ [[ -n "${AGENT_PIDS:-}" ]] && kill ${AGENT_PIDS[@]} 2>/dev/null || true; }
trap cleanup EXIT

# Start agents first: they reconnect until the server listens.
AGENT_PIDS=()
for i in $(seq 1 "$AGENTS"); do
  "$BUILD/cuber" -n -p /tmp/lab_agent.bc > "/tmp/lab_logs/agent-$i.log" 2>&1 &
  AGENT_PIDS+=($!)
done
say "started $AGENTS agent(s) (logs in /tmp/lab_logs/agent-*.log)"

say ""
say "starting the operator console (type 'exit' to shut the lab down)."
say "good first commands: agents | use 1 | sysinfo | runbc sysinfo | help"
say ""
exec_out=0
python3 -u server/cube_server.py --port "$PORT" "${HTTP_ARGS[@]}" || exec_out=$?
exit $exec_out
