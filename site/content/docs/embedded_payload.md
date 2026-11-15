---
title: "Embedded Payload Builds"
---


BCVM can be built as a **self-contained launcher** that runs a pre-loaded bytecode payload when executed with **no arguments**:

```bash
./cuber
```

This is useful when you want to ship a **single binary** that contains its program inside a dedicated binary section.

## How it works

- The runner (`cuber`) contains a tiny embedded **bootstrap** bytecode.
- At startup, if no `.bc` file is provided and an embedded payload exists, the runner:
  1. Loads the bootstrap bytecode.
  2. Imports the embedded payload as **procedure id 1** (argc 0).
  3. Executes the bootstrap, which calls `CALLP 1 0` and then `HALT`.

Because the payload is executed via `CALLP`, the embedded payload should
be a **module** ending with `RET`. A `HALT` inside the frame is also
tolerated (it returns from the module frame instead of stopping the VM),
but `RET` is the canonical form.

## Building an embedded launcher

Configure CMake with an embedded payload path:

```bash
cmake -S . -B build-embed \
  -DCMAKE_BUILD_TYPE=Release \
  -DBCVM_EMBED_PAYLOAD=ON \
  -DBCVM_EMBED_PAYLOAD_PATH=examples/payload_hello_module.bc
cmake --build build-embed
```

Now running the binary with no arguments executes the embedded payload:

```bash
./build-embed/cuber
```

You can still run an external program as usual:

```bash
./build-embed/cuber examples/lang_v1_hello.bc
```

Or override the embedded payload at runtime:

```bash
BCVM_ALLOW_FFI=1 ./build-embed/cuber --program my_payload.bc
```

## Creating a payload module

A payload module is bytecode intended to be imported as a proc and called with `CALLP`. It must:

- assume it is entered at IP=0
- end with `RET`

Example (CUBE, job-style module):

```python
# A payload module: imported as a proc and called with CALLP.
def proc_3000():
    print("Hello from payload module")
    return 0

proc_3000()
```

Then compile:

```bash
python3 tools/cube_lang.py examples/payload_hello_module.cube -o examples/payload_hello_module.bc --proc-id-base 3000
```
