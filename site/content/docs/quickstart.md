---
title: "Quickstart"
---


From a fresh clone to executing bytecode, in five minutes.

## 1. Build the runner

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

This produces `build/cuber`, the interpreter (a few tens of KB). Optional
feature flags are described in `build_and_linking.md`; none are needed here.

## 2. Run bytecode

```sh
./build/cuber examples/arith.bc
```

Arguably more interesting, a program that talks to the host:

```sh
./build/cuber examples/file_io.bc
```

Host features are on by default; `BCVM_ALLOW_FS=0` can re-disable them
(see `security_policy.md`). The `BCVM_ALLOW_FS=1` prefixes are kept for
compatibility with restricted hosts.

## 3. Write CUBE (the fast way)

CUBE is a Python subset compiled to `.bc`. One command compiles *and runs*:

```sh
python3 tools/cube_lang.py wrappers/sysinfo.cube --run
```

Compile only (place `<name>.bc` next to the source):

```sh
python3 tools/cube_lang.py wrappers/fs_list.cube
```

Arguments after the path (or after `--`) are passed to the program:

```sh
BCVM_ALLOW_FS=1 python3 tools/cube_lang.py wrappers/file_peek.cube --run -- /etc/hostname 16
# equivalent low-level form:
BCVM_ALLOW_FS=1 python3 tools/cube_lang.py wrappers/file_peek.cube -o /tmp/peek.bc
BCVM_ALLOW_FS=1 ./build/cuber /tmp/peek.bc /etc/hostname 16
```

Write your first program (`hello.cube`):

```python
def main():
    print("hello from cube")
    print("cwd is", sys.cwd())

main()
```

Run it (the compiler auto-calls `main` if you did not):

```sh
python3 tools/cube_lang.py hello.cube --run
```

## 4. Deploy a remotely-controlled runner (agent + server)

Terminal 1, the server (always headless; it prints its control port):

```sh
python3 server/cube_server.py --port 9001
python3 server/cube_client.py -p <ctl-port>   # the operator console
```

Terminal 2, an agent (edit `SERVER_HOST`/`SERVER_PORT` at the top of
`agents/cube_agent.cube`, then compile it):

```sh
python3 tools/cube_lang.py agents/cube_agent.cube -o agents/cube_agent.bc --globals-base 128
./build/cuber -n agents/cube_agent.bc
```

Back in the console:

```
cube> agents
1: 127.0.0.1:54321  platform=linux  jobs=0
cube> use 1
cube(agent:1)> runbc wrappers/native_os_pid.bc
cube(agent:1)> runbc wrappers/fs_list.bc /etc
cube(agent:1)> download /etc/hostname ./hostname.txt
```

The agent is a bytecode program: poll the server, import the next job as a
procedure, run it, stream prints back to the operator, unload it, repeat.
Read `agent.md` for the protocol and conventions.

The server is always headless: it prints its control socket at startup and
is driven with the operator client from anywhere:

```sh
python3 server/cube_client.py --port <ctl-port>   # anywhere that reaches it
```

## 5. Run the test suites

```sh
bash tools/test_cube_examples.sh
BCVM_ALLOW_FFI=1 bash tools/test_nativeffi_pack.sh
bash wrappers/build.sh
python3 tools/test_cube_e2e.py
```

## Where to go next

- Language reference: `cube_language.md` and the pseudo-module table it includes.
- Talking to native system APIs dynamically: `cube_native_ffi.md`.
- The full hostcall surface: `host_api.md`.
- Policy model (what the runner may do): `security_policy.md`.
