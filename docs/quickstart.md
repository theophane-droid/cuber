# Quickstart

From a fresh clone to executing bytecode, in five minutes.

## 1. Build the runner

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

This produces `build/mbc`, the interpreter (a few tens of KB). Optional
feature flags are described in `build_and_linking.md`; none are needed here.

## 2. Run bytecode

```sh
./build/mbc examples/arith.bc
```

Arguably more interesting, a program that talks to the host:

```sh
./build/mbc examples/file_io.bc
```

Host features are on by default; `BCVM_ALLOW_FS=0` can re-disable them
(see `security_policy.md`). The `BCVM_ALLOW_FS=1` prefixes are kept for
compatibility with restricted hosts.

## 3. Write TLG (the fast way)

TLG is a Python subset compiled to `.bc`. One command compiles *and runs*:

```sh
python3 tools/taranis_lang.py wrappers/sysinfo.tlg --run
```

Compile only (place `<name>.bc` next to the source):

```sh
python3 tools/taranis_lang.py wrappers/fs_list.tlg
```

Arguments after the path (or after `--`) are passed to the program:

```sh
BCVM_ALLOW_FS=1 python3 tools/taranis_lang.py wrappers/file_peek.tlg --run -- /etc/hostname 16
# equivalent low-level form:
BCVM_ALLOW_FS=1 python3 tools/taranis_lang.py wrappers/file_peek.tlg -o /tmp/peek.bc
BCVM_ALLOW_FS=1 ./build/mbc /tmp/peek.bc /etc/hostname 16
```

Write your first program (`hello.tlg`):

```python
def main():
    print("hello from tlg")
    print("cwd is", sys.cwd())

main()
```

Run it (the compiler auto-calls `main` if you did not):

```sh
python3 tools/taranis_lang.py hello.tlg --run
```

## 4. Deploy a remotely-controlled runner (agent + server)

Terminal 1, the operator console:

```sh
python3 server/taranis_server.py --port 9001
```

Terminal 2, an agent (edit `SERVER_HOST`/`SERVER_PORT` at the top of
`agents/taranis_agent.tlg`, then compile it):

```sh
python3 tools/taranis_lang.py agents/taranis_agent.tlg -o agents/taranis_agent.bc --globals-base 128
./build/mbc -n agents/taranis_agent.bc
```

Back in the console:

```
taranis> agents
1: 127.0.0.1:54321  platform=linux  jobs=0
taranis> use 1
taranis(agent:1)> runbc wrappers/native_os_pid.bc
taranis(agent:1)> runbc wrappers/fs_list.bc /etc
taranis(agent:1)> download /etc/hostname ./hostname.txt
```

The agent is a bytecode program: poll the server, import the next job as a
procedure, run it, stream prints back to the operator, unload it, repeat.
Read `agent.md` for the protocol and conventions.

Prefer to run the server without a console attached (or drive it from
another machine)? Start it headless with a control socket and attach the
operator client:

```sh
python3 server/taranis_server.py --port 9001 --ctl 9000 --headless
python3 server/taranis_client.py --port 9000   # anywhere that reaches it
```

## 5. Run the test suites

```sh
bash tools/test_tlg_examples.sh
BCVM_ALLOW_FFI=1 bash tools/test_nativeffi_pack.sh
bash wrappers/build.sh
python3 tools/test_taranis_e2e.py
```

## Where to go next

- Language reference: `tlg_language.md` and the pseudo-module table it includes.
- Talking to native system APIs dynamically: `tlg_native_ffi.md`.
- The full hostcall surface: `host_api.md`.
- Policy model (what the runner may do): `security_policy.md`.
