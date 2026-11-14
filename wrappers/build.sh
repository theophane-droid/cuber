#!/usr/bin/env bash
# Compile every job wrapper in wrappers/ into the management-server job
# namespace (pid 3000+, helpers 6000+, globals 0+), then smoke-test the ones
# that run without extra privileges.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

say(){ echo "[wrappers] $*"; }

NAMES=(sysinfo fs_list file_peek file_write net_probe exec_capture native_os_pid c2set ps whoami env hostname)

say "compile wrappers -> <name>.bc"
for n in "${NAMES[@]}"; do
  python3 tools/cube_lang.py "wrappers/$n.cube" -o "wrappers/$n.bc" \
      --pid-base 3000 --helper-base 6000
done
say "compile OK"

say "smoke: sysinfo"
./build/cuber wrappers/sysinfo.bc

say "smoke: fs_list (FS policy)"
BCVM_ALLOW_FS=1 ./build/cuber wrappers/fs_list.bc

say "smoke: file_peek /etc/hostname"
BCVM_ALLOW_FS=1 ./build/cuber wrappers/file_peek.bc /etc/hostname 32

say "smoke: file_write"
BCVM_ALLOW_FS=1 rm -f /tmp/cuber_wrapper_write.txt
BCVM_ALLOW_FS=1 ./build/cuber wrappers/file_write.bc /tmp/cuber_wrapper_write.txt hello from wrappers
grep -q "hello from wrappers" /tmp/cuber_wrapper_write.txt && echo "file_write content OK"

say "smoke: net_probe (expect a refused connect on a closed port)"
out="$(BCVM_ALLOW_NETWORK=1 ./build/cuber wrappers/net_probe.bc 127.0.0.1 1 || true)"
echo "$out" | grep -q "connect FAILED" && echo "net_probe correctly reported a failed connect"

say "smoke: exec_capture (PROCESS policy)"
BCVM_ALLOW_PROCESS=1 ./build/cuber wrappers/exec_capture.bc hostname

say "smoke: native_os_pid (FFI policy)"
BCVM_ALLOW_FFI=1 ./build/cuber wrappers/native_os_pid.bc

say "smoke: ps (zero-fork process list via /proc)"
out="$(./build/cuber wrappers/ps.bc)"
# pid 1 shows as "<cmdline>" when we own it / are root, else "[comm]"
echo "$out" | grep -qE "^1 (\[?systemd|/sbin/init|\[init\])" && echo "ps listed the init process"

say "smoke: whoami (no exec: /proc + /etc/passwd)"
out="$(./build/cuber wrappers/whoami.bc)"
[ -n "$out" ] && echo "whoami -> $out"

say "smoke: hostname (no exec: /proc/sys/kernel/hostname)"
out="$(./build/cuber wrappers/hostname.bc)"
[ -n "$out" ] && echo "hostname -> $out"

say "smoke: env (no exec: /proc/self/environ)"
out="$(./build/cuber wrappers/env.bc)"
echo "$out" | grep -q "SHELL" && echo "env dump OK"

say "done"
