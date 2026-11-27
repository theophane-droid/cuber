#!/usr/bin/env python3
"""Runtime debugger (REPL) for BCVM.

This tool loads the Debug-only shared library (bcvm_shared) via ctypes, runs a .bc
program, and allows interactive stepping, hostcalls, memory dumps, and in-place
struct manipulation.

Build:
  cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBCVM_ENABLE_DEBUG_API=ON
  cmake --build build

Run:
  python3 tools/bcdbg_rt.py program.bc
"""

from __future__ import annotations

import argparse
import code
import ctypes
import os
import shlex
import sys
from dataclasses import dataclass
from typing import Any, Dict, List, Optional, Tuple

from refparse import load_ref


class BcDbgVal(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int),
        ("b", ctypes.c_int),
        ("i", ctypes.c_int64),
        ("f", ctypes.c_double),
        ("s", ctypes.c_void_p),
        ("by", ctypes.c_void_p),
        ("len", ctypes.c_size_t),
    ]


BCDBG_NIL = 0
BCDBG_BOOL = 1
BCDBG_INT = 2
BCDBG_FLOAT = 3
BCDBG_STRING = 4
BCDBG_BYTES = 5


def _val_from_py(x: Any) -> BcDbgVal:
    v = BcDbgVal()
    if x is None:
        v.type = BCDBG_NIL
        return v
    if isinstance(x, bool):
        v.type = BCDBG_BOOL
        v.b = 1 if x else 0
        return v
    if isinstance(x, int):
        v.type = BCDBG_INT
        v.i = int(x)
        return v
    if isinstance(x, float):
        v.type = BCDBG_FLOAT
        v.f = float(x)
        return v
    if isinstance(x, (bytes, bytearray)):
        b = bytes(x)
        buf = ctypes.create_string_buffer(b)
        v.type = BCDBG_BYTES
        v.by = ctypes.cast(buf, ctypes.c_void_p)
        v.len = len(b)
        v._keep = buf  # keep alive
        return v
    if isinstance(x, str):
        b = x.encode("utf-8")
        buf = ctypes.create_string_buffer(b)
        v.type = BCDBG_STRING
        v.s = ctypes.cast(buf, ctypes.c_void_p)
        v.len = len(b)
        v._keep = buf
        return v
    raise TypeError(f"unsupported arg type: {type(x)}")


def _py_from_val(v: BcDbgVal) -> Any:
    if v.type == BCDBG_NIL:
        return None
    if v.type == BCDBG_BOOL:
        return bool(v.b)
    if v.type == BCDBG_INT:
        return int(v.i)
    if v.type == BCDBG_FLOAT:
        return float(v.f)
    if v.type == BCDBG_STRING:
        if not v.s or v.len == 0:
            return ""
        data = ctypes.string_at(v.s, v.len)
        return data.decode("utf-8", errors="replace")
    if v.type == BCDBG_BYTES:
        if not v.by or v.len == 0:
            return b""
        return ctypes.string_at(v.by, v.len)
    return None


def _hexdump(b: bytes, base: int = 0, width: int = 16) -> str:
    out: List[str] = []
    for i in range(0, len(b), width):
        chunk = b[i : i + width]
        hx = " ".join(f"{c:02x}" for c in chunk)
        asc = "".join(chr(c) if 32 <= c < 127 else "." for c in chunk)
        out.append(f"{base+i:08x}  {hx:<{width*3}}  {asc}")
    return "\n".join(out)


def _default_shared_lib(build_dir: str) -> str:
    # CMake builds the shared target with OUTPUT_NAME "cuber" (and no "lib"
    # prefix on Windows): libcuber.so / cuber.dll. Fall back to the older
    # bcvm_shared names for pre-rename builds.
    if sys.platform.startswith("win"):
        for name in ("cuber.dll", "bcvm_shared.dll"):
            p = os.path.join(build_dir, name)
            if os.path.exists(p):
                return p
        return os.path.join(build_dir, "cuber.dll")
    if sys.platform == "darwin":
        for name in ("libcuber.dylib", "libbcvm_shared.dylib"):
            p = os.path.join(build_dir, name)
            if os.path.exists(p):
                return p
        return os.path.join(build_dir, "libcuber.dylib")
    for name in ("libcuber.so", "libbcvm_shared.so"):
        p = os.path.join(build_dir, name)
        if os.path.exists(p):
            return p
    return os.path.join(build_dir, "libcuber.so")


@dataclass
class Field:
    name: str
    off: int
    kind: str  # u8/u16/u32/u64/i*/ptr
    count: int = 1


class StructLayout:
    def __init__(self, rt: "Runtime", name: str, endian: str, pack: int, fields: List[Field], size: int, align: int):
        self.rt = rt
        self.name = name
        self.endian = endian  # "le" or "be"
        self.pack = pack
        self.fields = {f.name: f for f in fields}
        self.size = size
        self.align = align

    def new(self) -> int:
        h = self.rt.host("MEM_NEW", self.size)
        return int(h[0])

    def zero(self, h: int) -> None:
        self.rt.host("MEM_FILL", int(h), 0, self.size, 0)

    def off(self, field: str) -> int:
        return self.fields[field].off

    def addr(self, h: int, field: str) -> int:
        p = int(self.rt.host("MEM_PTR", int(h))[0])
        return p + self.off(field)

    def get(self, h: int, field: str, idx: int = 0) -> int:
        f = self.fields[field]
        width = {"u8": 1, "i8": 1, "u16": 2, "i16": 2, "u32": 4, "i32": 4, "u64": 8, "i64": 8, "ptr": self.rt.ptr_size}[f.kind]
        off = f.off + idx * width
        fn = "MEM_GET_LE" if self.endian == "le" else "MEM_GET_BE"
        if fn == "MEM_GET_BE":
            # implemented in cube; for debugger we emulate using bytes
            b = self.rt.host("MEM_READ", int(h), int(off), int(width))[0]
            return int.from_bytes(b, "big", signed=f.kind.startswith("i"))
        return int(self.rt.host(fn, int(h), int(off), int(width))[0])

    def set(self, h: int, field: str, val: int, idx: int = 0) -> None:
        f = self.fields[field]
        width = {"u8": 1, "i8": 1, "u16": 2, "i16": 2, "u32": 4, "i32": 4, "u64": 8, "i64": 8, "ptr": self.rt.ptr_size}[f.kind]
        off = f.off + idx * width
        if self.endian == "be":
            b = int(val).to_bytes(width, "big", signed=f.kind.startswith("i"))
            self.rt.host("MEM_WRITE", int(h), int(off), b)
            return
        self.rt.host("MEM_SET_LE", int(h), int(off), int(width), int(val))


def parse_struct(rt: "Runtime", text: str) -> StructLayout:
    lines = [ln.strip() for ln in text.strip().splitlines() if ln.strip() and not ln.strip().startswith("#")]
    hdr = lines[0]
    # Example: "FOO le pack=8:"
    if not hdr.endswith(":"):
        raise ValueError("struct header must end with ':'")
    hdr = hdr[:-1]
    parts = hdr.split()
    name = parts[0]
    endian = "le"
    pack = 8
    for p in parts[1:]:
        if p in ("le", "be"):
            endian = p
        elif p.startswith("pack="):
            pack = int(p.split("=", 1)[1])
    off = 0
    max_align = 1
    fields: List[Field] = []

    def align_to(x: int, a: int) -> int:
        return (x + (a - 1)) & ~(a - 1)

    def kind_size(kind: str) -> int:
        if kind == "u8" or kind == "i8":
            return 1
        if kind == "u16" or kind == "i16":
            return 2
        if kind == "u32" or kind == "i32":
            return 4
        if kind == "u64" or kind == "i64":
            return 8
        if kind == "ptr":
            return rt.ptr_size
        raise ValueError(f"unknown kind: {kind}")

    for ln in lines[1:]:
        # "field u32" or "buf u16[260]" or "p ptr"
        name_f, type_f = ln.split(None, 1)
        count = 1
        if "[" in type_f and type_f.endswith("]"):
            base, arr = type_f[:-1].split("[", 1)
            type_f = base
            count = int(arr)
        sz = kind_size(type_f)
        a = min(pack, sz)
        max_align = max(max_align, a)
        off = align_to(off, a)
        fields.append(Field(name_f, off, type_f, count))
        off += sz * count
    size = align_to(off, max_align)
    return StructLayout(rt, name, endian, pack, fields, size, max_align)


class Runtime:
    def __init__(self, shared_lib: str, bc_path: str, build_dir: str):
        self._ref = load_ref(os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
        self.build_dir = build_dir
        self.lib = ctypes.CDLL(shared_lib)

        self.lib.bcdbg_create_from_file.restype = ctypes.c_void_p
        self.lib.bcdbg_create_from_file.argtypes = [ctypes.c_char_p]
        self.lib.bcdbg_destroy.argtypes = [ctypes.c_void_p]
        self.lib.bcdbg_step.argtypes = [ctypes.c_void_p]
        self.lib.bcdbg_step.restype = ctypes.c_int
        self.lib.bcdbg_run.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self.lib.bcdbg_run.restype = ctypes.c_int
        self.lib.bcdbg_ip_off.argtypes = [ctypes.c_void_p]
        self.lib.bcdbg_ip_off.restype = ctypes.c_size_t
        self.lib.bcdbg_next_opcode.argtypes = [ctypes.c_void_p]
        self.lib.bcdbg_next_opcode.restype = ctypes.c_int
        self.lib.bcdbg_last_error.argtypes = [ctypes.c_void_p]
        self.lib.bcdbg_last_error.restype = ctypes.c_int
        self.lib.bcdbg_stack_size.argtypes = [ctypes.c_void_p]
        self.lib.bcdbg_stack_size.restype = ctypes.c_int
        self.lib.bcdbg_stack_peek.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(BcDbgVal)]
        self.lib.bcdbg_stack_peek.restype = ctypes.c_int
        self.lib.bcdbg_hostcall.argtypes = [
            ctypes.c_void_p,
            ctypes.c_uint16,
            ctypes.c_int,
            ctypes.POINTER(BcDbgVal),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(BcDbgVal),
            ctypes.c_int,
        ]
        self.lib.bcdbg_hostcall.restype = ctypes.c_int
        self.lib.bcdbg_val_free.argtypes = [ctypes.POINTER(BcDbgVal)]

        self.rt = self.lib.bcdbg_create_from_file(bc_path.encode("utf-8"))
        if not self.rt:
            raise RuntimeError("failed to create runtime (bad .bc path or missing policies)")

        # Pointer size: expose via hostcall (SYS_PTR_SIZE). Fallback to 8.
        try:
            self.ptr_size = int(self.host("SYS_PTR_SIZE")[0])
        except Exception:
            self.ptr_size = 8

        self.structs: Dict[str, StructLayout] = {}

    def close(self) -> None:
        if self.rt:
            self.lib.bcdbg_destroy(self.rt)
            self.rt = None

    def ip(self) -> int:
        return int(self.lib.bcdbg_ip_off(self.rt))

    def opcode(self) -> int:
        return int(self.lib.bcdbg_next_opcode(self.rt))

    def opcode_name(self) -> str:
        op = self.opcode()
        return self._ref.op_code_to_name.get(op, f"0x{op:02x}")

    def last_error(self) -> int:
        return int(self.lib.bcdbg_last_error(self.rt))

    def ffi_last_error(self) -> int:
        try:
            r = self.host("FFI_LAST_ERR")
            return int(r[0]) if r else 0
        except Exception:
            return 0

    def step(self) -> int:
        return int(self.lib.bcdbg_step(self.rt))

    def run(self, max_steps: int = 0) -> int:
        return int(self.lib.bcdbg_run(self.rt, int(max_steps)))

    def stack(self, n: int = 8) -> List[Any]:
        out: List[Any] = []
        for i in range(n):
            v = BcDbgVal()
            if self.lib.bcdbg_stack_peek(self.rt, i, ctypes.byref(v)) != 0:
                break
            try:
                out.append(_py_from_val(v))
            finally:
                self.lib.bcdbg_val_free(ctypes.byref(v))
        return out

    def host(self, name_or_id: Any, *py_args: Any, max_rets: int = 8) -> List[Any]:
        if isinstance(name_or_id, str):
            host_id = self._ref.host_name_to_id.get(name_or_id.upper())
            if host_id is None:
                raise KeyError(f"unknown hostcall: {name_or_id}")
        else:
            host_id = int(name_or_id)

        args = [_val_from_py(a) for a in py_args]
        argc = len(args)
        ArgsArr = BcDbgVal * max(argc, 1)
        args_arr = ArgsArr(*args) if argc else ArgsArr()

        RetsArr = BcDbgVal * max(max_rets, 1)
        rets_arr = RetsArr()
        nrets = ctypes.c_int(0)
        rc = self.lib.bcdbg_hostcall(
            self.rt,
            ctypes.c_uint16(host_id),
            ctypes.c_int(argc),
            ctypes.cast(args_arr, ctypes.POINTER(BcDbgVal)),
            ctypes.byref(nrets),
            ctypes.cast(rets_arr, ctypes.POINTER(BcDbgVal)),
            ctypes.c_int(max_rets),
        )
        if rc != 0:
            raise RuntimeError("hostcall failed")

        out: List[Any] = []
        for i in range(min(int(nrets.value), max_rets)):
            v = rets_arr[i]
            try:
                out.append(_py_from_val(v))
            finally:
                self.lib.bcdbg_val_free(ctypes.byref(rets_arr[i]))
        return out

    def memdump(self, handle: int, off: int = 0, size: int = 64) -> str:
        b = self.host("MEM_READ", int(handle), int(off), int(size))[0]
        assert isinstance(b, (bytes, bytearray))
        return _hexdump(bytes(b), base=off)

    def struct(self, text: str) -> StructLayout:
        st = parse_struct(self, text)
        self.structs[st.name] = st
        return st


def _status(rt: Runtime) -> str:
    return f"ip={rt.ip()} op={rt.opcode_name()} vmerr={rt.last_error()} ffierr={rt.ffi_last_error()}"


def repl(rt: Runtime) -> None:
    # Provide Python locals.
    loc: Dict[str, Any] = {
        "rt": rt,
        "struct": rt.struct,
    }
    banner = (
        "bcdbg_rt: runtime debugger\n"
        "  :s            step\n"
        "  :r [N]        run (optional max steps)\n"
        "  :h NAME ...   hostcall\n"
        "  :m H O L      memdump(handle, off, len)\n"
        "  :k [N]        stack peek\n"
        "  :q            quit\n"
        "Python eval/exec is enabled for everything else (rt, struct(...)).\n"
    )
    print(banner)

    console = code.InteractiveConsole(locals=loc)

    while True:
        try:
            line = input(f"[{_status(rt)}] > ")
        except EOFError:
            print()
            break
        line = line.strip()
        if not line:
            continue
        if line.startswith(":"):
            cmd = line[1:].strip()
            if cmd in ("q", "quit", "exit"):
                break
            if cmd.startswith("s"):
                rc = rt.step()
                print(f"step -> {rc}")
                continue
            if cmd.startswith("r"):
                parts = shlex.split(cmd)
                n = int(parts[1]) if len(parts) > 1 else 0
                rc = rt.run(n)
                print(f"run -> {rc}")
                continue
            if cmd.startswith("k"):
                parts = shlex.split(cmd)
                n = int(parts[1]) if len(parts) > 1 else 8
                print(rt.stack(n))
                continue
            if cmd.startswith("m"):
                parts = shlex.split(cmd)
                if len(parts) != 4:
                    print(":m HANDLE OFF LEN")
                    continue
                h = int(parts[1], 0)
                o = int(parts[2], 0)
                l = int(parts[3], 0)
                print(rt.memdump(h, o, l))
                continue
            if cmd.startswith("h"):
                parts = shlex.split(cmd)
                if len(parts) < 2:
                    print(":h HOSTNAME [args...]  (args: int/float/str/bytes via b'..')")
                    continue
                host = parts[1]
                pyargs: List[Any] = []
                for p in parts[2:]:
                    # parse ints in base 0, floats, b'..', or strings.
                    if p.startswith("b'") or p.startswith('b"'):
                        pyargs.append(eval(p, {}, {}))
                    else:
                        try:
                            if "." in p:
                                pyargs.append(float(p))
                            else:
                                pyargs.append(int(p, 0))
                        except Exception:
                            pyargs.append(p)
                r = rt.host(host, *pyargs)
                print(r)
                continue
            print("unknown command")
            continue

        # Python mode
        try:
            more = console.push(line)
            while more:
                line2 = input("... ")
                more = console.push(line2)
        except SystemExit:
            break


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("bc", help="path to .bc")
    ap.add_argument("--build-dir", default="build", help="CMake build dir containing bcvm_shared")
    ap.add_argument("--lib", default=None, help="path to bcvm_shared (override)")
    args = ap.parse_args()

    build_dir = args.build_dir
    lib_path = args.lib or _default_shared_lib(build_dir)
    if not os.path.exists(lib_path):
        raise SystemExit(f"shared lib not found: {lib_path} (build Debug with -DBCVM_ENABLE_DEBUG_API=ON)")

    rt = Runtime(lib_path, args.bc, build_dir)
    try:
        repl(rt)
    finally:
        rt.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
