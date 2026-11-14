#!/usr/bin/env python3
"""taramis_lang.py: TLG (Taramis Language) compiler (Python-subset -> .bc)

The language name is TLG, files use the .tlg extension. Legacy .mbc1
sources keep compiling (the compiler never enforced the extension).

This compiler turns a **restricted subset of Python** into BCVM bytecode.

Key properties (V1):
- No VM changes required.
- Variables are **globals only** (plus function parameters via `ARG`).
- Supported statements: assignment, expression statement, if/else, while, return, function defs.
- Supported expressions: literals (int/float/str/bool), names, binary ops (+-*/), comparisons,
  unary minus, function calls.

Function calls
--------------
BCVM `CALLP` returns `(status:int, result:any)`.

In the language, calling a user function:
- raises (`RAISE`) if status != 0
- leaves the result on the stack (status is popped)

Builtins
--------
- print(*args)  -> HOST PRINT <argc>
- host(name:str, *args) -> HOST <name> <argc>
  `name` must be a **string literal** known at compile-time.

Usage
-----
  python3 tools/taramis_lang.py path/to/program.tlg -o examples/program.bc

Optional:
  -S/--emit-asm   also write a `.bcasm` alongside for debugging
  --globals N     override global slot count (otherwise computed)

Notes
-----
This is a V1 compiler. A V2 would ideally add true locals (LOADL/STOREL) in the VM.
"""

from __future__ import annotations

import argparse
import ast
import os
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple


# ---- Hostcall signatures for the MBC1 surface language
#
# BCVM hostcalls are not uniform: most push exactly one return value, some push
# none ("void"), and a few push multiple values. In the MBC1 language model,
# every expression must leave exactly one value on the stack.
#
# Therefore:
# - void hostcalls synthesize a dummy 0 return value
# - multi-return hostcalls are rejected in V1 (no tuples yet)
HOSTCALLS_VOID = {
    "PRINT",       # prints and returns no value
    "SLEEP_MS",    # sleeps and returns no value
    "NET_CLOSE",   # closes socket and returns no value
    "WS_CLOSE",    # closes websocket and returns no value
}

HOSTCALLS_MULTI_RET = {
    "HTTP_REQUEST": 2,  # pushes status then body
}


# ---- Pseudo-modules exposed by the MBC1 language
#
# These are *compile-time* conveniences; they do not exist at runtime.
# They compile to VM opcodes or hostcalls.
#
# Design goal: make it easy to build native-compatible layouts (BYTES + MEM)
# and to do dynamic procedure imports.

_MOD_HOSTCALLS: Dict[str, Dict[str, Tuple[str, Tuple[int, ...]]]] = {
    "mem": {
        "scope_push": ("MEM_SCOPE_PUSH", (0,)),
        "scope_pop": ("MEM_SCOPE_POP", (0,)),
        "new": ("MEM_NEW", (1,)),
        "pin": ("MEM_PIN", (1,)),
        "pin_persist": ("MEM_PIN_PERSIST", (1,)),
        "unpin": ("MEM_UNPIN", (1,)),
        "promote": ("MEM_PROMOTE", (1,)),
        "ptr": ("MEM_PTR", (1,)),
        "size": ("MEM_SIZE", (1,)),
        "slice": ("MEM_SLICE", (3,)),
        "to_bytes": ("MEM_TO_BYTES", (1,)),
        "read": ("MEM_READ", (3,)),
        "write": ("MEM_WRITE", (3,)),
        "get_le": ("MEM_GET_LE", (3,)),
        "set_le": ("MEM_SET_LE", (4,)),
        "fill": ("MEM_FILL", (4,)),
        "copy": ("MEM_COPY", (5,)),
        "compare": ("MEM_COMPARE", (5,)),
        "find_byte": ("MEM_FIND_BYTE", (2, 3)),
    },
    "bytes": {
        "new": ("BYTES_NEW", (1,)),
        "len": ("BYTES_LEN", (1,)),
        "slice": ("BYTES_SLICE", (3,)),
        "resize": ("BYTES_RESIZE", (2,)),
        "fill": ("BYTES_FILL", (4,)),
        "copy": ("BYTES_COPY", (5,)),
        "concat": ("BYTES_CONCAT", (2,)),
        "to_hex": ("BYTES_TO_HEX", (1,)),
        "from_hex": ("BYTES_FROM_HEX", (1,)),
        "get_le": ("BYTES_GET_LE", (3,)),
        "set_le": ("BYTES_SET_LE", (4,)),
        # helpers
        "eq": ("BYTES_EQ", (2,)),
        "cmp": ("BYTES_CMP", (2,)),
        "find": ("BYTES_FIND", (2, 3)),
        "find_byte": ("BYTES_FIND_BYTE", (2, 3)),
        "xor": ("BYTES_XOR", (2,)),
        "and_": ("BYTES_AND", (2,)),
        "or_": ("BYTES_OR", (2,)),
        "pack_le": ("BYTES_PACK_LE", (2,)),
        "append_le": ("BYTES_APPEND_LE", (3,)),
    },
    "enc": {
        "cstrz": ("STR_TO_CSTRZ", (1,)),
        "cstrz_to_str": ("BYTES_CSTRZ_TO_STR", (1, 2)),
        "utf16lez": ("STR_TO_UTF16LEZ", (1,)),
        "utf16lez_to_str": ("BYTES_UTF16LEZ_TO_STR", (1, 2, 3)),
        "utf8_bytes": ("STR_TO_UTF8_BYTES", (1,)),
        "utf8_to_str": ("BYTES_UTF8_TO_STR", (1, 2, 3)),
    },
    "ffi": {
        "import_": ("FFI_IMPORT", (2,)),
        "call": ("FFI_CALL", tuple(range(1, 1 + 16))),  # 1..16 args allowed by VM (host limit)
        "last_err": ("FFI_LAST_ERR", (0,)),
        "clear_err": ("FFI_CLEAR_ERR", (0,)),
        "close_lib": ("FFI_CLOSE_LIB", (1,)),
    },
    "proc": {
        "import": ("PROC_IMPORT", (3,)),
        # import_file(proc_id, argc, path) and import_http(...) are compiled as
        # higher-level sequences (see compile_module_call).
    },
    "args": {
        # Runtime arguments set by the host (management agent) via ARGS_SET_HEX.
        "count": ("ARGC", (0,)),
        "get": ("ARGV", (1,)),
        "get_int": ("ARGV_INT", (2,)),
    },
    "fs": {
        "read": ("FILE_READ", (1, 2)),        # (path [, soft]) -> bytes
        "write": ("FILE_WRITE", (2,)),        # (path, bytes|string) -> written
        "create": ("FILE_CREATE", (1,)),       # (path) -> status
        "exists": ("FILE_EXISTS", (1,)),      # (path) -> bool
        "list": ("DIR_LIST", (1,)),            # (path) -> string listing
    },
    "net": {
        "connect": ("NET_CONNECT_TRY", (2,)), # (host, port) -> sock handle or -1
        "send": ("NET_SEND_TRY", (2,)),       # (sock, data) -> sent or -1
        "recv": ("NET_RECV_TRY", (2,)),        # (sock, maxlen) -> data or ""
        "close": ("NET_CLOSE", (1,)),          # (sock)
        "poll": ("NET_POLL", (2,)),            # (sock, timeout_ms) -> 1/0
        "accept": ("NET_ACCEPT", (1,)),        # (listener) -> sock or -1
        "listen": ("NET_LISTEN", (2,)),        # (host, port) -> listener
    },
    "process": {
        # Both gated by the PROCESS policy (BCVM_ALLOW_PROCESS=1 / -p).
        "exec": ("PROC_EXEC", tuple(range(1, 17))),        # (cmd, [args...]) -> exit code
        "capture": ("PROC_RUN_CAPTURE", tuple(range(1, 17))), # (cmd, [args...]) -> output
    },
    "sys": {
        "ptr_size": ("SYS_PTR_SIZE", (0,)),
        "os_name": ("SYS_OS_NAME", (0,)),
        "time_ms": ("TIME_MS", (0,)),
        "rand_int": ("RANDOM_INT", (2,)),
        "rand_f01": ("RANDOM_F01", (0,)),
        "platform": ("SYS_PLATFORM", (0,)),  # "linux" | "windows"
        "cwd": ("CWD", (0,)),
        "chdir": ("CHDIR", (1,)),
        "errstr": ("ERRSTR", (1,)),  # (code) -> human-readable error name
    },
    "vm": {
        "introspect": ("VM_INTROSPECT", (1,)),
        "ckpt_push": ("VM_CKPT_PUSH", (0, 1)),
        "ckpt_commit": ("VM_CKPT_COMMIT", (0, 1)),
        "ckpt_rollback": ("VM_CKPT_ROLLBACK", (0, 1)),
    },
    "hook": {
        # install(ffi_symbol_handle, proc_id) -> hook_id (int) or nil
        "install": ("HOOK_INSTALL", (2,)),
        # remove(hook_id) -> 1 if a hook was removed, else 0
        "remove": ("HOOK_REMOVE", (1,)),
    },
}


# ---- Struct support (compile-time)

_PRIM_SIZES = {
    "u8": 1, "i8": 1,
    "u16": 2, "i16": 2,
    "u32": 4, "i32": 4, "f32": 4,
    "u64": 8, "i64": 8, "f64": 8,
}


@dataclass
class StructField:
    name: str
    base: str                 # e.g. u32, ptr, AnotherStruct
    count: int                # 1 for scalar, N for arrays
    size: int                 # total bytes (base_size * count)
    align: int                # alignment
    offset: int               # byte offset
    endian: str               # "le" or "be" for numeric/pointer scalars


@dataclass
class StructDef:
    name: str
    endian: str               # default endian for scalars
    pack: int                 # 0 means natural
    size: int
    align: int
    fields: Dict[str, StructField]


def _align_up(x: int, a: int) -> int:
    if a <= 1:
        return x
    r = x % a
    return x if r == 0 else x + (a - r)


_TYPE_RE = re.compile(r"^(?P<base>[A-Za-z_][A-Za-z0-9_]*)(?P<end>(?:_?be|_?le)?)\s*(?:\[(?P<count>[0-9]+)\])?$")


def _parse_type(tok: str) -> Tuple[str, int, str]:
    """Return (base, count, endian_override_or_empty)."""
    tok = tok.strip()
    m = _TYPE_RE.match(tok)
    if not m:
        die(f"Bad type syntax: '{tok}'")
    base = m.group("base")
    end = (m.group("end") or "").replace("_", "")
    if end not in ("", "be", "le"):
        die(f"Bad endian suffix in type '{tok}'")
    cnt_s = m.group("count")
    cnt = int(cnt_s) if cnt_s else 1
    if cnt <= 0:
        die(f"Bad array count in type '{tok}'")
    return base, cnt, end


def _parse_struct_blocks(spec: str) -> List[Tuple[str, str, int, List[Tuple[str, str]]]]:
    """Parse one or more struct blocks.

    Returns list of (name, endian, pack, fields) where fields is list of (fname, type_str).
    """
    lines = spec.splitlines()
    out: List[Tuple[str, str, int, List[Tuple[str, str]]]] = []
    cur_name: Optional[str] = None
    cur_endian = "le"
    cur_pack = 0
    cur_fields: List[Tuple[str, str]] = []

    def flush() -> None:
        nonlocal cur_name, cur_endian, cur_pack, cur_fields
        if cur_name is None:
            return
        if not cur_fields:
            die(f"Struct '{cur_name}' has no fields")
        out.append((cur_name, cur_endian, cur_pack, cur_fields))
        cur_name = None
        cur_endian = "le"
        cur_pack = 0
        cur_fields = []

    hdr_re = re.compile(r"^(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*(?P<opts>[^:]*)\s*:\s*$")
    for raw in lines:
        # strip comments
        s = raw.split("#", 1)[0].rstrip()
        if not s.strip():
            continue
        m = hdr_re.match(s.strip())
        if m:
            flush()
            cur_name = m.group("name")
            opts = m.group("opts").strip()
            if opts:
                for t in opts.split():
                    if t in ("le", "be"):
                        cur_endian = t
                    elif t.startswith("pack="):
                        try:
                            cur_pack = int(t.split("=", 1)[1])
                        except Exception:
                            die(f"Bad pack option: '{t}'")
                        if cur_pack < 0:
                            die("pack must be >= 0")
                    else:
                        die(f"Unknown struct option '{t}'")
            continue
        if cur_name is None:
            die("struct(): expected a header like 'NAME le pack=8:'")
        parts = s.strip().split()
        if len(parts) < 2:
            die(f"Bad field line: '{s.strip()}'")
        fname = parts[0]
        ftype = parts[1]
        cur_fields.append((fname, ftype))

    flush()
    return out




def fourcc(s: str) -> int:
    """Convert a 4-char ASCII string to a 32-bit integer (e.g. 'POLY' -> 0x504F4C59)."""
    if len(s) != 4:
        raise ValueError("fourcc expects exactly 4 characters")
    # Big-endian packing: s[0] is the most-significant byte.
    return (
        (ord(s[0]) & 0xFF) << 24
        | (ord(s[1]) & 0xFF) << 16
        | (ord(s[2]) & 0xFF) << 8
        | (ord(s[3]) & 0xFF)
    )


_CUR_LINE: Optional[int] = None  # last source line entered by the compiler walk


class TlgError(Exception):
    """Compile-time error with source location (when known).

    str(e) already contains the location prefix (e.g. "line 3, col 5: ..."),
    so callers can print it as-is. `line`/`col`/`msg` carry the parts for
    callers that want a structured report.
    """

    def __init__(self, msg: str, line: Optional[int] = None, col: Optional[int] = None):
        self.msg = msg
        self.line = line
        self.col = col
        loc = f"line {line}, col {col}: " if (line and col) else (f"line {line}: " if line else "")
        super().__init__(loc + msg)


def _set_cur_line(node: ast.AST) -> None:
    global _CUR_LINE
    n = getattr(node, "lineno", None)
    if n:
        _CUR_LINE = n


def die(msg: str, line: Optional[int] = None, col: Optional[int] = None) -> None:
    """Abort compilation with an error.

    Called from anywhere in the compiler (deep expression walks included),
    so the current source line is tracked globally by the compile_stmt /
    compile_expr entry points and folded in here when the caller did not
    provide a location.
    """
    global _CUR_LINE
    if "(line" not in msg:
        line = line if line is not None else _CUR_LINE
    raise TlgError(msg, line, col)


def qstr(s: str) -> str:
    """Quote a string for .bcasm (double-quoted)."""
    esc = (
        s.replace("\\", "\\\\")
        .replace("\n", "\\n")
        .replace("\t", "\\t")
        .replace("\r", "\\r")
        .replace('"', '\\"')
    )
    return f'"{esc}"'


@dataclass
class FuncSig:
    proc_id: int
    argc: int
    params: List[str]


class AsmBuilder:
    def __init__(self) -> None:
        self.lines: List[str] = []
        self._lbl_counter = 0

    def emit(self, line: str) -> None:
        self.lines.append(line)

    def label(self, name: str) -> None:
        self.lines.append(f"{name}:")

    def new_label(self, prefix: str = "L") -> str:
        self._lbl_counter += 1
        return f"{prefix}{self._lbl_counter}"


class Compiler:
    def __init__(self, ptr_size: int = 8, proc_id_base: int = 300, helper_base: int = 65000,
                 globals_base: int = 0) -> None:
        self.globals: Dict[str, int] = {}
        self.funcs: Dict[str, FuncSig] = {}
        # Auto-assigned procedure IDs start above the system (0-99) and
        # management-agent (100-299) reserved ranges, so imported job modules
        # can never collide with the agent's internal procedures.
        # `proc_id_base` can be moved (e.g. 3000) when compiling a module that is
        # dynamically imported into a running program (see docs/agent.md).
        self.next_proc_id = proc_id_base
        # Global-slot relocation. Imported modules share the host's global
        # table, so a base/host program must be compiled with a nonzero base
        # (e.g. 128) to keep its globals away from job modules (base 0).
        self.globals_base = globals_base
        self.asm = AsmBuilder()

        # Struct registry (compile-time)
        self.structs: Dict[str, StructDef] = {}

        # Pointer width used for `ptr` in struct layouts.
        if ptr_size not in (4, 8):
            die("ptr_size must be 4 or 8")
        self.ptr_size = ptr_size

        # Internal helper procs (reserved PIDs)
        self._init_helpers(base=helper_base)

    def _init_helpers(self, base: int = 65000) -> None:
        # These helpers implement BE <-> LE conversions using BYTES_SET/GET_LE.
        # They are always registered so we can reference them during compilation.
        helpers = {
            "__mbc_bytes_get_be": (0, 3, ["b", "off", "width"]),
            "__mbc_bytes_set_be": (1, 4, ["b", "off", "width", "val"]),
            "__mbc_mem_get_be": (2, 3, ["h", "off", "width"]),
            "__mbc_mem_set_be": (3, 4, ["h", "off", "width", "val"]),
        }
        for name, (off, argc, params) in helpers.items():
            self.funcs[name] = FuncSig(proc_id=base + off, argc=argc, params=params)

    # ---- globals
    def gidx(self, name: str) -> int:
        if name not in self.globals:
            self.globals[name] = self.globals_base + len(self.globals)
        return self.globals[name]

    # ---- structs (compile-time)
    def compile_struct_decl(self, call: ast.Call) -> None:
        """Handle struct(...) declarations as compile-time macros.

        Supported forms:
          struct("NAME ..."  # multi-line string literal)
          struct(name:str, body:str)
          struct(name:str, header:str, body:str)
        """
        if call.keywords:
            die("struct(): keyword args are not supported")
        if len(call.args) == 1:
            if not (isinstance(call.args[0], ast.Constant) and isinstance(call.args[0].value, str)):
                die("struct(spec): spec must be a string literal")
            spec = str(call.args[0].value)
        elif len(call.args) == 2:
            if not all(isinstance(a, ast.Constant) and isinstance(a.value, str) for a in call.args):
                die("struct(name, body): args must be string literals")
            name = str(call.args[0].value)
            body = str(call.args[1].value)
            spec = f"{name}:\n{body}"
        elif len(call.args) == 3:
            if not all(isinstance(a, ast.Constant) and isinstance(a.value, str) for a in call.args):
                die("struct(name, header, body): args must be string literals")
            name = str(call.args[0].value)
            header = str(call.args[1].value).strip()
            body = str(call.args[2].value)
            spec = f"{name} {header}:\n{body}"
        else:
            die("struct(...) expects 1, 2, or 3 args")

        for (sname, endian, pack, fields) in _parse_struct_blocks(spec):
            self.define_struct(sname, endian=endian, pack=pack, fields=fields)

    def define_struct(self, name: str, endian: str, pack: int, fields: List[Tuple[str, str]]) -> None:
        if name in self.structs:
            die(f"Struct '{name}' already defined")
        if endian not in ("le", "be"):
            die("struct endian must be 'le' or 'be'")
        if pack not in (0, 1, 2, 4, 8, 16):
            # allow 0 (natural), common pack values
            die("pack must be 0,1,2,4,8,16")

        cur = 0
        max_align = 1
        out_fields: Dict[str, StructField] = {}

        for fname, ftype in fields:
            if fname in out_fields:
                die(f"Duplicate field '{fname}' in struct '{name}'")
            base, count, end_override = _parse_type(ftype)
            if base == "ptr":
                base_sz = self.ptr_size
                base_al = self.ptr_size
            elif base in _PRIM_SIZES:
                base_sz = _PRIM_SIZES[base]
                base_al = base_sz
            elif base in self.structs:
                base_sz = self.structs[base].size
                base_al = self.structs[base].align
            else:
                die(f"Unknown type '{base}' in struct '{name}'")

            al = base_al
            if pack:
                al = min(al, pack)
            cur = _align_up(cur, al)
            total_sz = base_sz * count
            fld_end = (end_override or endian)
            out_fields[fname] = StructField(
                name=fname,
                base=base,
                count=count,
                size=total_sz,
                align=al,
                offset=cur,
                endian=fld_end,
            )
            cur += total_sz
            max_align = max(max_align, al)

        struct_align = max_align
        if pack:
            struct_align = min(struct_align, pack)
        total_size = _align_up(cur, struct_align)

        self.structs[name] = StructDef(
            name=name,
            endian=endian,
            pack=pack,
            size=total_size,
            align=struct_align,
            fields=out_fields,
        )

    # ---- function registry
    def register_functions(self, mod: ast.Module) -> None:
        # Two-pass registration so that explicit proc_XXX ids never collide with
        # auto-assigned ids, regardless of definition order.
        fdefs = [n for n in mod.body if isinstance(n, ast.FunctionDef)]

        # First pass: validate + register explicit proc ids
        for node in fdefs:
            if node.name in self.funcs:
                die(f"Duplicate function '{node.name}'")
            if node.decorator_list:
                die(f"Decorators not supported (function {node.name})")
            params = [a.arg for a in node.args.args]
            if node.args.vararg or node.args.kwarg or node.args.kwonlyargs:
                die(f"Only positional args supported (function {node.name})")

            m = re.match(r"^proc_?(\d+)$", node.name)
            if not m:
                continue
            proc_id = int(m.group(1))
            if proc_id < 0 or proc_id > 0xFFFF:
                die(f"Bad proc id in function name '{node.name}'")
            if proc_id in (fs.proc_id for fs in self.funcs.values()):
                die(f"Duplicate proc id {proc_id} (function '{node.name}')")
            self.funcs[node.name] = FuncSig(proc_id=proc_id, argc=len(params), params=params)
            if proc_id >= self.next_proc_id:
                self.next_proc_id = proc_id + 1

        # Second pass: assign ids to everything else
        used = set(fs.proc_id for fs in self.funcs.values())
        for node in fdefs:
            if node.name in self.funcs:
                continue
            params = [a.arg for a in node.args.args]
            # find next free proc_id
            while self.next_proc_id in used:
                self.next_proc_id += 1
            proc_id = self.next_proc_id
            self.next_proc_id += 1
            used.add(proc_id)
            self.funcs[node.name] = FuncSig(proc_id=proc_id, argc=len(params), params=params)

    # ---- top-level compile
    def compile_module(self, mod: ast.Module) -> Tuple[str, int]:
        self.register_functions(mod)

        # PROCSET for all functions
        for name, fs in self.funcs.items():
            self.asm.emit(f"PROCSET {fs.proc_id} {fs.argc} fn_{name}")

        # compile top-level statements (excluding function defs)
        user_called_main = False
        for node in mod.body:
            if isinstance(node, ast.FunctionDef):
                continue
            # A bare `main()` expression statement at top level means the user
            # already invokes the entry point: skip the implicit call below.
            if (isinstance(node, ast.Expr)
                    and isinstance(node.value, ast.Call)
                    and isinstance(node.value.func, ast.Name)
                    and node.value.func.id == "main"
                    and not node.value.args):
                user_called_main = True
            self.compile_stmt(node, cur_func=None)

        # If a function named 'main' exists and the user has not called it,
        # emit the implicit entry-point call.
        if "main" in self.funcs and not user_called_main:
            self.emit_call_user_func("main", [], cur_func=None)
            # discard return value
            self.asm.emit("POP")

        self.asm.emit("HALT")

        # compile function bodies
        for node in mod.body:
            if isinstance(node, ast.FunctionDef):
                self.compile_function(node)

        # internal helper procedure bodies
        self.emit_helper_bodies()

        return "\n".join(self.asm.lines) + "\n", len(self.globals)

    def compile_function(self, fn: ast.FunctionDef) -> None:
        fs = self.funcs[fn.name]
        self.asm.label(f"fn_{fn.name}")

        # Body
        for st in fn.body:
            self.compile_stmt(st, cur_func=fs)

        # implicit return
        self.asm.emit("RET")

    # ---- helper procs
    def emit_helper_bodies(self) -> None:
        """Emit bodies for internal helper procedures registered in _init_helpers()."""
        # Shared globals for helpers
        g_tmp = self.gidx("__tlg$tmp")
        g_tmp2 = self.gidx("__tlg$tmp2")
        g_i = self.gidx("__tlg$i")
        g_byte = self.gidx("__tlg$byte")
        g_b = self.gidx("__tlg$b")

        # ---- bytes get_be(b, off, width) -> int
        self.asm.label("fn___mbc_bytes_get_be")
        # tmp = bytes.new(width)
        self.asm.emit("ARG 2")
        self.asm.emit("HOST BYTES_NEW 1")
        self.asm.emit(f"STOREG {g_tmp}")
        # i = 0
        self.asm.emit("PUSHI #0")
        self.asm.emit(f"STOREG {g_i}")
        loop = self.asm.new_label("BE_BGET")
        end = self.asm.new_label("BE_BGET_END")
        self.asm.label(loop)
        self.asm.emit(f"LOADG {g_i}")
        self.asm.emit("ARG 2")
        self.asm.emit("LT")
        self.asm.emit(f"JF {end}")
        # byte = bytes.get_le(b, off + (width-1-i), 1)
        self.asm.emit("ARG 0")
        self.asm.emit("ARG 1")
        self.asm.emit("ARG 2")
        self.asm.emit("PUSHI #1")
        self.asm.emit("SUB")
        self.asm.emit(f"LOADG {g_i}")
        self.asm.emit("SUB")
        self.asm.emit("ADD")
        self.asm.emit("PUSHI #1")
        self.asm.emit("HOST BYTES_GET_LE 3")
        self.asm.emit(f"STOREG {g_byte}")
        # bytes.set_le(tmp, i, 1, byte)
        self.asm.emit(f"LOADG {g_tmp}")
        self.asm.emit(f"LOADG {g_i}")
        self.asm.emit("PUSHI #1")
        self.asm.emit(f"LOADG {g_byte}")
        self.asm.emit("HOST BYTES_SET_LE 4")
        self.asm.emit(f"STOREG {g_tmp}")
        # i += 1
        self.asm.emit(f"LOADG {g_i}")
        self.asm.emit("PUSHI #1")
        self.asm.emit("ADD")
        self.asm.emit(f"STOREG {g_i}")
        self.asm.emit(f"JMP {loop}")
        self.asm.label(end)
        # return bytes.get_le(tmp, 0, width)
        self.asm.emit(f"LOADG {g_tmp}")
        self.asm.emit("PUSHI #0")
        self.asm.emit("ARG 2")
        self.asm.emit("HOST BYTES_GET_LE 3")
        self.asm.emit("RET")

        # ---- bytes set_be(b, off, width, val) -> bytes
        self.asm.label("fn___mbc_bytes_set_be")
        # cur = b
        self.asm.emit("ARG 0")
        self.asm.emit(f"STOREG {g_b}")
        # le = bytes.new(width)
        self.asm.emit("ARG 2")
        self.asm.emit("HOST BYTES_NEW 1")
        self.asm.emit(f"STOREG {g_tmp}")
        # bytes.set_le(le, 0, width, val)
        self.asm.emit(f"LOADG {g_tmp}")
        self.asm.emit("PUSHI #0")
        self.asm.emit("ARG 2")
        self.asm.emit("ARG 3")
        self.asm.emit("HOST BYTES_SET_LE 4")
        self.asm.emit(f"STOREG {g_tmp}")
        # i = 0
        self.asm.emit("PUSHI #0")
        self.asm.emit(f"STOREG {g_i}")
        loop2 = self.asm.new_label("BE_BSET")
        end2 = self.asm.new_label("BE_BSET_END")
        self.asm.label(loop2)
        self.asm.emit(f"LOADG {g_i}")
        self.asm.emit("ARG 2")
        self.asm.emit("LT")
        self.asm.emit(f"JF {end2}")
        # byte = bytes.get_le(le, (width-1-i), 1)
        self.asm.emit(f"LOADG {g_tmp}")
        self.asm.emit("ARG 2")
        self.asm.emit("PUSHI #1")
        self.asm.emit("SUB")
        self.asm.emit(f"LOADG {g_i}")
        self.asm.emit("SUB")
        self.asm.emit("PUSHI #1")
        self.asm.emit("HOST BYTES_GET_LE 3")
        self.asm.emit(f"STOREG {g_byte}")
        # bytes.set_le(b, off+i, 1, byte)
        self.asm.emit(f"LOADG {g_b}")
        self.asm.emit("ARG 1")
        self.asm.emit(f"LOADG {g_i}")
        self.asm.emit("ADD")
        self.asm.emit("PUSHI #1")
        self.asm.emit(f"LOADG {g_byte}")
        self.asm.emit("HOST BYTES_SET_LE 4")
        self.asm.emit(f"STOREG {g_b}")
        # i += 1
        self.asm.emit(f"LOADG {g_i}")
        self.asm.emit("PUSHI #1")
        self.asm.emit("ADD")
        self.asm.emit(f"STOREG {g_i}")
        self.asm.emit(f"JMP {loop2}")
        self.asm.label(end2)
        # return updated bytes
        self.asm.emit(f"LOADG {g_b}")
        self.asm.emit("RET")

        # ---- mem get_be(h, off, width) -> int
        self.asm.label("fn___mbc_mem_get_be")
        # b = mem.read(h, off, width)
        self.asm.emit("ARG 0")
        self.asm.emit("ARG 1")
        self.asm.emit("ARG 2")
        self.asm.emit("HOST MEM_READ 3")
        self.asm.emit(f"STOREG {g_b}")
        # return __mbc_bytes_get_be(b, 0, width)
        self.asm.emit(f"LOADG {g_b}")
        self.asm.emit("PUSHI #0")
        self.asm.emit("ARG 2")
        self.asm.emit("CALLP 65000 3")
        self.unwrap_callp_result()
        self.asm.emit("RET")

        # ---- mem set_be(h, off, width, val) -> int
        self.asm.label("fn___mbc_mem_set_be")
        # tmp = bytes.new(width)
        self.asm.emit("ARG 2")
        self.asm.emit("HOST BYTES_NEW 1")
        self.asm.emit(f"STOREG {g_tmp2}")
        # __mbc_bytes_set_be(tmp, 0, width, val)
        self.asm.emit(f"LOADG {g_tmp2}")
        self.asm.emit("PUSHI #0")
        self.asm.emit("ARG 2")
        self.asm.emit("ARG 3")
        self.asm.emit("CALLP 65001 4")
        self.unwrap_callp_result()
        self.asm.emit(f"STOREG {g_tmp2}")
        # mem.write(h, off, tmp)
        self.asm.emit("ARG 0")
        self.asm.emit("ARG 1")
        self.asm.emit(f"LOADG {g_tmp2}")
        self.asm.emit("HOST MEM_WRITE 3")
        self.asm.emit("RET")

    # ---- statements
    def compile_stmt(self, st: ast.stmt, cur_func: Optional[FuncSig]) -> None:
        _set_cur_line(st)
        if isinstance(st, ast.Assign):
            if len(st.targets) != 1 or not isinstance(st.targets[0], ast.Name):
                die("Only simple assignments like `x = expr` are supported in V1")
            name = st.targets[0].id
            if cur_func and name in cur_func.params:
                die(f"Cannot assign to parameter '{name}' in V1")
            self.compile_expr(st.value, cur_func)
            self.asm.emit(f"STOREG {self.gidx(name)}")
            return

        if isinstance(st, ast.Expr):
            # Compile-time struct declarations: struct(""" ... """)
            if isinstance(st.value, ast.Call) and isinstance(st.value.func, ast.Name) and st.value.func.id == "struct":
                self.compile_struct_decl(st.value)
                return
            self.compile_expr(st.value, cur_func)
            self.asm.emit("POP")
            return

        if isinstance(st, ast.Return):
            if st.value is not None:
                self.compile_expr(st.value, cur_func)
            self.asm.emit("RET")
            return

        if isinstance(st, ast.If):
            else_lbl = self.asm.new_label("ELSE")
            end_lbl = self.asm.new_label("ENDIF")
            self.compile_expr(st.test, cur_func)
            self.asm.emit(f"JF {else_lbl}")
            for s in st.body:
                self.compile_stmt(s, cur_func)
            self.asm.emit(f"JMP {end_lbl}")
            self.asm.label(else_lbl)
            for s in st.orelse:
                self.compile_stmt(s, cur_func)
            self.asm.label(end_lbl)
            return

        if isinstance(st, ast.While):
            start_lbl = self.asm.new_label("WHILE")
            end_lbl = self.asm.new_label("ENDWH")
            self.asm.label(start_lbl)
            self.compile_expr(st.test, cur_func)
            self.asm.emit(f"JF {end_lbl}")
            for s in st.body:
                self.compile_stmt(s, cur_func)
            self.asm.emit(f"JMP {start_lbl}")
            self.asm.label(end_lbl)
            return

        if isinstance(st, ast.Pass):
            return

        die(f"Unsupported statement: {st.__class__.__name__} (line {getattr(st, 'lineno', '?')})")

    # ---- expressions
    def compile_expr(self, e: ast.expr, cur_func: Optional[FuncSig]) -> None:
        _set_cur_line(e)
        if isinstance(e, ast.Constant):
            v = e.value
            if isinstance(v, bool):
                # V1: represent bool as int 0/1 (VM truthiness works)
                self.asm.emit(f"PUSHI #{1 if v else 0}")
                return
            if isinstance(v, int):
                self.asm.emit(f"PUSHI #{v}")
                return
            if isinstance(v, float):
                self.asm.emit(f"PUSHF #{v}")
                return
            if isinstance(v, str):
                self.asm.emit(f"PUSHS {qstr(v)}")
                return
            if v is None:
                die("None/null is not supported in V1 (no PUSH_NIL opcode yet)")
            die(f"Unsupported literal: {type(v)}")

        if isinstance(e, ast.Name):
            name = e.id
            if cur_func and name in cur_func.params:
                idx = cur_func.params.index(name)
                self.asm.emit(f"ARG {idx}")
                return
            # global
            self.asm.emit(f"LOADG {self.gidx(name)}")
            return

        if isinstance(e, ast.UnaryOp) and isinstance(e.op, ast.USub):
            self.asm.emit("PUSHI #0")
            self.compile_expr(e.operand, cur_func)
            self.asm.emit("SUB")
            return

        if isinstance(e, ast.BinOp):
            self.compile_expr(e.left, cur_func)
            self.compile_expr(e.right, cur_func)
            if isinstance(e.op, ast.Add):
                # Convenience: make `+` practical.
                # - string + string -> CONCAT
                # - bytes + bytes   -> HOST BYTES_CONCAT 2
                # - otherwise       -> ADD (numeric)
                if isinstance(e.left, ast.Constant) and isinstance(e.right, ast.Constant) and \
                   isinstance(e.left.value, str) and isinstance(e.right.value, str):
                    self.asm.emit("CONCAT")
                    return

                end_lbl = self.asm.new_label("ADD_END")
                not_str_lbl = self.asm.new_label("ADD_NOT_STR")
                not_str_left_lbl = self.asm.new_label("ADD_NOT_STR_L")
                not_bytes_lbl = self.asm.new_label("ADD_NOT_BYTES")
                not_bytes_left_lbl = self.asm.new_label("ADD_NOT_BYTES_L")

                # stack: L, R
                # Check R is string
                self.asm.emit("DUP")
                self.asm.emit("PUSHI #3")
                self.asm.emit("ISTYPE")
                self.asm.emit(f"JF {not_str_lbl}")
                # Check L is string
                self.asm.emit("SWAP")
                self.asm.emit("DUP")
                self.asm.emit("PUSHI #3")
                self.asm.emit("ISTYPE")
                self.asm.emit(f"JF {not_str_left_lbl}")
                self.asm.emit("SWAP")
                self.asm.emit("CONCAT")
                self.asm.emit(f"JMP {end_lbl}")
                # L not string (R was string)
                self.asm.label(not_str_left_lbl)
                self.asm.emit("SWAP")
                # R not string
                self.asm.label(not_str_lbl)
                # Check R is bytes
                self.asm.emit("DUP")
                self.asm.emit("PUSHI #5")
                self.asm.emit("ISTYPE")
                self.asm.emit(f"JF {not_bytes_lbl}")
                # Check L is bytes
                self.asm.emit("SWAP")
                self.asm.emit("DUP")
                self.asm.emit("PUSHI #5")
                self.asm.emit("ISTYPE")
                self.asm.emit(f"JF {not_bytes_left_lbl}")
                self.asm.emit("SWAP")
                self.asm.emit("HOST BYTES_CONCAT 2")
                self.asm.emit(f"JMP {end_lbl}")
                self.asm.label(not_bytes_left_lbl)
                self.asm.emit("SWAP")
                self.asm.label(not_bytes_lbl)
                self.asm.emit("ADD")
                self.asm.label(end_lbl)
                return
            if isinstance(e.op, ast.Sub):
                self.asm.emit("SUB"); return
            if isinstance(e.op, ast.Mult):
                self.asm.emit("MUL"); return
            if isinstance(e.op, ast.Div):
                self.asm.emit("DIV"); return
            die(f"Unsupported binary op: {e.op.__class__.__name__}")

        if isinstance(e, ast.Compare):
            if len(e.ops) != 1 or len(e.comparators) != 1:
                die("Chained comparisons are not supported in V1")
            self.compile_expr(e.left, cur_func)
            self.compile_expr(e.comparators[0], cur_func)
            op = e.ops[0]
            if isinstance(op, ast.Eq): self.asm.emit("EQ"); return
            if isinstance(op, ast.NotEq): self.asm.emit("NEQ"); return
            if isinstance(op, ast.Lt): self.asm.emit("LT"); return
            if isinstance(op, ast.LtE): self.asm.emit("LE"); return
            if isinstance(op, ast.Gt): self.asm.emit("GT"); return
            if isinstance(op, ast.GtE): self.asm.emit("GE"); return
            die(f"Unsupported comparison: {op.__class__.__name__}")

        if isinstance(e, ast.Call):
            self.compile_call(e, cur_func)
            return

        if isinstance(e, ast.Subscript):
            # Convenience for bytes: b[i] -> BYTES_GET_LE(b,i,1)
            # (No slice syntax in V1; use bytes.slice(off,len) instead.)
            if isinstance(e.slice, ast.Slice):
                die("Slice syntax is not supported in V1; use bytes.slice(b, off, len)")
            self.compile_expr(e.value, cur_func)
            # ast.Index was removed in py3.9; slice is directly an expr.
            self.compile_expr(e.slice, cur_func)  # type: ignore[arg-type]
            self.asm.emit("PUSHI #1")
            self.asm.emit("HOST BYTES_GET_LE 3")
            return

        die(f"Unsupported expression: {e.__class__.__name__} (line {getattr(e, 'lineno', '?')})")

    def compile_call(self, call: ast.Call, cur_func: Optional[FuncSig]) -> None:
        if call.keywords:
            die("Keyword arguments are not supported in V1")

        # Attribute calls: pseudo-modules (config/mem/bytes/enc/ffi/proc/http/sys)
        if isinstance(call.func, ast.Attribute) and isinstance(call.func.value, ast.Name):
            modname = call.func.value.id
            method = call.func.attr
            if modname == "config":
                self.compile_config_call(call, cur_func)
                return
            if modname in self.structs:
                self.compile_struct_call(modname, method, call.args, cur_func)
                return
            self.compile_module_call(modname, method, call.args, cur_func)
            return

        # Simple name calls
        if not isinstance(call.func, ast.Name):
            die("Only calls like f(...) or module.func(...) are supported in V1")

        fname = call.func.id

        # Builtin: geterr() -> last VM error code (0 = ok). See OP_GETERR.
        if fname == "geterr":
            if call.args:
                die("geterr() takes no arguments")
            self.asm.emit("GETERR")
            return

        # Builtin: str(x) -> render int/float/bool/nil/bytes to a string.
        if fname == "str":
            if len(call.args) != 1:
                die("str(x) takes exactly one argument")
            self.compile_expr(call.args[0], cur_func)
            self.asm.emit("TOSTR")
            return

        # Builtin: print(*args)
        if fname == "print":
            for a in call.args:
                self.compile_expr(a, cur_func)
            self.asm.emit(f"HOST PRINT {len(call.args)}")
            # Push a dummy result for expression context
            self.asm.emit("PUSHI #0")
            return

        # Builtin: calltry(proc_id, *args)
        # Like callp, but never raises when the procedure reports a nonzero
        # status: the status is discarded and the result value is returned
        # (nil when the call failed). Use this for supervision code that must
        # keep running when a dynamically imported module errors out.
        if fname == "calltry":
            if not call.args:
                die("calltry(proc_id, *args) needs at least proc_id")
            if not (isinstance(call.args[0], ast.Constant) and isinstance(call.args[0].value, int)):
                die("calltry(proc_id, *args): proc_id must be an int literal")
            proc_id = int(call.args[0].value)
            argc = len(call.args) - 1
            if argc > 255:
                die("calltry: too many args")
            for a in call.args[1:]:
                self.compile_expr(a, cur_func)
            self.asm.emit(f"CALLP {proc_id} {argc}")
            # (status, result) on the stack -> drop status, keep result.
            self.asm.emit("SWAP")
            self.asm.emit("POP")
            return

        # Builtin: callp(PID, *args)
        # Useful for calling dynamically imported procedures with fixed ids.
        if fname == "callp":
            if not call.args:
                die("callp(proc_id, *args) needs at least proc_id")
            if not (isinstance(call.args[0], ast.Constant) and isinstance(call.args[0].value, int)):
                die("callp(proc_id, *args): proc_id must be an int literal")
            proc_id = int(call.args[0].value)
            argc = len(call.args) - 1
            if argc > 255:
                die("callp: too many args")
            for a in call.args[1:]:
                self.compile_expr(a, cur_func)
            self.asm.emit(f"CALLP {proc_id} {argc}")
            self.unwrap_callp_result()
            return

        # Builtin: host("HOSTNAME", *args)
        if fname == "host":
            if not call.args:
                die("host(name, *args) needs at least a name")
            if not (isinstance(call.args[0], ast.Constant) and isinstance(call.args[0].value, str)):
                die("host(name, *args): name must be a string literal")
            hname = call.args[0].value
            for a in call.args[1:]:
                self.compile_expr(a, cur_func)
            self.emit_hostcall_expr(hname, len(call.args) - 1)
            return

        # User function
        self.emit_call_user_func(fname, call.args, cur_func)

    def emit_hostcall_expr(self, hname: str, argc: int) -> None:
        """Emit a hostcall in expression position, guaranteeing exactly one stack result."""
        if argc > 16:
            die(f"HOST {hname}: too many args ({argc}); BCVM hostcall limit is 16")
        self.asm.emit(f"HOST {hname} {argc}")
        if hname in HOSTCALLS_MULTI_RET:
            die(f"Hostcall '{hname}' returns {HOSTCALLS_MULTI_RET[hname]} values; use http.* helpers instead")
        if hname in HOSTCALLS_VOID:
            self.asm.emit("PUSHI #0")

    def unwrap_callp_result(self) -> None:
        """Transform (status, result) -> result, raising if status!=0."""
        ok_lbl = self.asm.new_label("CALL_OK")
        self.asm.emit("SWAP")          # result, status
        self.asm.emit("DUP")           # result, status, status
        self.asm.emit("PUSHI #0")
        self.asm.emit("EQ")            # result, status, (status==0)
        self.asm.emit(f"JT {ok_lbl}")  # pops bool
        self.asm.emit("SWAP")          # status, result
        self.asm.emit("POP")           # drop result
        self.asm.emit("RAISE")         # raise status
        self.asm.label(ok_lbl)
        self.asm.emit("POP")           # drop status

    def compile_struct_call(self, sname: str, method: str, args: List[ast.expr], cur_func: Optional[FuncSig]) -> None:
        """Compile calls on a struct pseudo-type: STRUCT.new(), STRUCT.field(h), STRUCT.field(h,v), ..."""
        sd = self.structs[sname]

        # meta
        if method == "size":
            if args:
                die(f"{sname}.size() takes no args")
            self.asm.emit(f"PUSHI #{sd.size}")
            return
        if method == "align":
            if args:
                die(f"{sname}.align() takes no args")
            self.asm.emit(f"PUSHI #{sd.align}")
            return
        if method == "new":
            if args:
                die(f"{sname}.new() takes no args")
            self.asm.emit(f"PUSHI #{sd.size}")
            self.emit_hostcall_expr("MEM_NEW", 1)
            return
        if method == "zero":
            if len(args) != 1:
                die(f"{sname}.zero(h) expects 1 arg")
            self.compile_expr(args[0], cur_func)
            self.asm.emit("PUSHI #0")
            self.asm.emit(f"PUSHI #{sd.size}")
            self.asm.emit("PUSHI #0")
            self.emit_hostcall_expr("MEM_FILL", 4)
            return

        # off_/addr_/view_ helpers
        if method.startswith("off_"):
            fname = method[len("off_"):]
            if args:
                die(f"{sname}.{method}() takes no args")
            if fname not in sd.fields:
                die(f"{sname}: unknown field '{fname}'")
            self.asm.emit(f"PUSHI #{sd.fields[fname].offset}")
            return
        if method.startswith("addr_"):
            fname = method[len("addr_"):]
            if len(args) != 1:
                die(f"{sname}.{method}(h) expects 1 arg")
            if fname not in sd.fields:
                die(f"{sname}: unknown field '{fname}'")
            self.compile_expr(args[0], cur_func)
            self.emit_hostcall_expr("MEM_PTR", 1)
            self.asm.emit(f"PUSHI #{sd.fields[fname].offset}")
            self.asm.emit("ADD")
            return
        if method.startswith("view_"):
            fname = method[len("view_"):]
            if len(args) != 1:
                die(f"{sname}.{method}(h) expects 1 arg")
            if fname not in sd.fields:
                die(f"{sname}: unknown field '{fname}'")
            f = sd.fields[fname]
            self.compile_expr(args[0], cur_func)
            self.asm.emit(f"PUSHI #{f.offset}")
            self.asm.emit(f"PUSHI #{f.size}")
            self.emit_hostcall_expr("MEM_SLICE", 3)
            return

        # field get/set
        if method not in sd.fields:
            die(f"Unknown struct member: {sname}.{method}")
        f = sd.fields[method]
        if len(args) == 1:
            # scalar -> mem.get_le/get_be; otherwise -> slice handle
            self.compile_expr(args[0], cur_func)
            if f.count == 1 and (f.base == "ptr" or f.base in _PRIM_SIZES):
                self.asm.emit(f"PUSHI #{f.offset}")
                # width
                w = self.ptr_size if f.base == "ptr" else _PRIM_SIZES[f.base]
                self.asm.emit(f"PUSHI #{w}")
                if f.endian == "be":
                    # __mbc_mem_get_be(h, off, width)
                    self.asm.emit("CALLP 65002 3")
                    self.unwrap_callp_result()
                else:
                    self.emit_hostcall_expr("MEM_GET_LE", 3)
                return
            # non-scalar: return slice
            self.asm.emit(f"PUSHI #{f.offset}")
            self.asm.emit(f"PUSHI #{f.size}")
            self.emit_hostcall_expr("MEM_SLICE", 3)
            return

        if len(args) == 2:
            self.compile_expr(args[0], cur_func)
            if f.count == 1 and (f.base == "ptr" or f.base in _PRIM_SIZES):
                self.asm.emit(f"PUSHI #{f.offset}")
                w = self.ptr_size if f.base == "ptr" else _PRIM_SIZES[f.base]
                self.asm.emit(f"PUSHI #{w}")
                self.compile_expr(args[1], cur_func)
                if f.endian == "be":
                    self.asm.emit("CALLP 65003 4")
                    self.unwrap_callp_result()
                else:
                    self.emit_hostcall_expr("MEM_SET_LE", 4)
                return
            # array/nested: treat value as bytes and write
            self.asm.emit(f"PUSHI #{f.offset}")
            self.compile_expr(args[1], cur_func)
            self.emit_hostcall_expr("MEM_WRITE", 3)
            return

        die(f"{sname}.{method} expects 1 or 2 args")

    def compile_module_call(self, mod: str, method: str, args: List[ast.expr], cur_func: Optional[FuncSig]) -> None:
        """Compile pseudo-module calls like mem.new(...), bytes.get_le(...), http.request_body(...)."""
        # endian helpers
        if mod == "bytes" and method in ("get_be", "set_be"):
            if method == "get_be":
                if len(args) != 3:
                    die("bytes.get_be(b, off, width) expects 3 args")
                for a in args:
                    self.compile_expr(a, cur_func)
                self.asm.emit("CALLP 65000 3")
                self.unwrap_callp_result()
                return
            if method == "set_be":
                if len(args) != 4:
                    die("bytes.set_be(b, off, width, val) expects 4 args")
                for a in args:
                    self.compile_expr(a, cur_func)
                self.asm.emit("CALLP 65001 4")
                self.unwrap_callp_result()
                return

        if mod == "mem" and method in ("get_be", "set_be"):
            if method == "get_be":
                if len(args) != 3:
                    die("mem.get_be(h, off, width) expects 3 args")
                for a in args:
                    self.compile_expr(a, cur_func)
                self.asm.emit("CALLP 65002 3")
                self.unwrap_callp_result()
                return
            if method == "set_be":
                if len(args) != 4:
                    die("mem.set_be(h, off, width, val) expects 4 args")
                for a in args:
                    self.compile_expr(a, cur_func)
                self.asm.emit("CALLP 65003 4")
                self.unwrap_callp_result()
                return

        # pointer helpers
        if mod == "ptr":
            if method == "null":
                if args:
                    die("ptr.null() takes no args")
                self.asm.emit("PUSHI #0")
                return
            if method == "add":
                if len(args) != 2:
                    die("ptr.add(p, off) expects 2 args")
                self.compile_expr(args[0], cur_func)
                self.compile_expr(args[1], cur_func)
                self.asm.emit("ADD")
                return
            if method == "from_mem":
                if len(args) != 1:
                    die("ptr.from_mem(h) expects 1 arg")
                self.compile_expr(args[0], cur_func)
                self.emit_hostcall_expr("MEM_PTR", 1)
                return
            if method == "of":
                if len(args) != 2:
                    die("ptr.of(h, off) expects 2 args")
                self.compile_expr(args[0], cur_func)
                self.emit_hostcall_expr("MEM_PTR", 1)
                self.compile_expr(args[1], cur_func)
                self.asm.emit("ADD")
                return
            die(f"Unknown ptr helper '{method}'")

        # http helpers (multi-return hostcall normalization)
        if mod == "http":
            if method == "request_body":
                if len(args) not in (2, 3, 4):
                    die("http.request_body(method, url, [body], [headers]) expects 2-4 args")
                for a in args:
                    self.compile_expr(a, cur_func)
                # HOST HTTP_REQUEST pushes status then body (body on top)
                self.asm.emit(f"HOST HTTP_REQUEST {len(args)}")
                # Keep body only: swap then pop status
                self.asm.emit("SWAP")
                self.asm.emit("POP")
                return
            if method == "request_status":
                if len(args) not in (2, 3, 4):
                    die("http.request_status(method, url, [body], [headers]) expects 2-4 args")
                for a in args:
                    self.compile_expr(a, cur_func)
                self.asm.emit(f"HOST HTTP_REQUEST {len(args)}")
                # Keep status only: pop body
                self.asm.emit("POP")
                return
            die(f"Unknown http helper '{method}'")

        # proc helpers for dynamic procedure import
        if mod == "proc":
            if method == "import_file":
                if len(args) != 3:
                    die("proc.import_file(proc_id, argc, path) expects 3 args")
                # push proc_id, argc, path -> FILE_READ returns bytes -> PROC_IMPORT
                self.compile_expr(args[0], cur_func)
                self.compile_expr(args[1], cur_func)
                self.compile_expr(args[2], cur_func)
                self.asm.emit("HOST FILE_READ 1")
                self.asm.emit("HOST PROC_IMPORT 3")
                return
            if method == "import_http":
                # proc.import_http(proc_id, argc, url) or proc.import_http(proc_id, argc, method, url, [body], [headers])
                if len(args) == 3:
                    proc_id_e, argc_e, url_e = args
                    self.compile_expr(proc_id_e, cur_func)
                    self.compile_expr(argc_e, cur_func)
                    self.asm.emit(f"PUSHS {qstr('GET')}")
                    self.compile_expr(url_e, cur_func)
                    self.asm.emit("HOST HTTP_REQUEST 2")
                    self.asm.emit("SWAP")
                    self.asm.emit("POP")
                    self.asm.emit("HOST PROC_IMPORT 3")
                    return
                if len(args) in (4, 5, 6):
                    proc_id_e = args[0]
                    argc_e = args[1]
                    method_e = args[2]
                    url_e = args[3]
                    rest = args[4:]
                    self.compile_expr(proc_id_e, cur_func)
                    self.compile_expr(argc_e, cur_func)
                    self.compile_expr(method_e, cur_func)
                    self.compile_expr(url_e, cur_func)
                    for a in rest:
                        self.compile_expr(a, cur_func)
                    self.asm.emit(f"HOST HTTP_REQUEST {2 + len(rest)}")
                    self.asm.emit("SWAP")
                    self.asm.emit("POP")
                    self.asm.emit("HOST PROC_IMPORT 3")
                    return
                die("proc.import_http expects 3 args (proc_id,argc,url) or 4-6 args (proc_id,argc,method,url,[body],[headers])")

        # generic module hostcall mapping
        if mod not in _MOD_HOSTCALLS or method not in _MOD_HOSTCALLS[mod]:
            die(f"Unknown pseudo-module call: {mod}.{method}(...)")
        hname, allowed = _MOD_HOSTCALLS[mod][method]
        if len(args) not in allowed:
            die(f"{mod}.{method} expects {allowed} args, got {len(args)}")
        for a in args:
            self.compile_expr(a, cur_func)
        self.emit_hostcall_expr(hname, len(args))

    def _compile_cfg_id(self, e: ast.expr, cur_func: Optional[FuncSig]) -> None:
        """Compile a CFG category/key.

        Convenience: a 4-char string literal is compiled to its FourCC int.
        Otherwise we compile the expression as-is and let the VM type-check at runtime.
        """
        if isinstance(e, ast.Constant) and isinstance(e.value, str):
            s = e.value
            # Convenience: allow shorter literals and right-pad with spaces.
            # Example: config.set("POLY", "FS", 1) -> FourCC("FS  ")
            if 1 <= len(s) <= 4:
                s = s.ljust(4, " ")
            if len(s) != 4:
                die("CFG cat/key string literals must be 1-4 characters (FourCC); shorter literals are space-padded")
            self.asm.emit(f"PUSHI #{fourcc(s)}")
            return
        self.compile_expr(e, cur_func)

    def compile_config_call(self, call: ast.Call, cur_func: Optional[FuncSig]) -> None:
        """Compile config.* calls to CFG_* opcodes."""
        method = call.func.attr  # type: ignore[attr-defined]

        if method == "set":
            if len(call.args) != 3:
                die("config.set(cat, key, value) expects 3 args")
            # Stack order for CFG_SET: val, key, cat (see examples/config.bcasm)
            self.compile_expr(call.args[2], cur_func)     # value
            self._compile_cfg_id(call.args[1], cur_func)  # key
            self._compile_cfg_id(call.args[0], cur_func)  # cat
            self.asm.emit("CFG_SET")
            # CFG_SET is void; synthesize a dummy result for expression context.
            self.asm.emit("PUSHI #0")
            return

        if method == "get":
            if len(call.args) != 2:
                die("config.get(cat, key) expects 2 args")
            # Stack order for CFG_GET: key, cat
            self._compile_cfg_id(call.args[1], cur_func)  # key
            self._compile_cfg_id(call.args[0], cur_func)  # cat
            self.asm.emit("CFG_GET")
            return

        if method == "has":
            if len(call.args) != 2:
                die("config.has(cat, key) expects 2 args")
            self._compile_cfg_id(call.args[1], cur_func)  # key
            self._compile_cfg_id(call.args[0], cur_func)  # cat
            self.asm.emit("CFG_HAS")
            return

        if method in ("delete", "del"):
            if len(call.args) != 2:
                die("config.delete(cat, key) expects 2 args")
            self._compile_cfg_id(call.args[1], cur_func)  # key
            self._compile_cfg_id(call.args[0], cur_func)  # cat
            self.asm.emit("CFG_DEL")
            self.asm.emit("PUSHI #0")
            return

        die(f"Unsupported config method: config.{method}(...)")

    def emit_call_user_func(self, fname: str, args: List[ast.expr], cur_func: Optional[FuncSig]) -> None:
        if fname not in self.funcs:
            die(f"Unknown function '{fname}'")
        fs = self.funcs[fname]
        if len(args) != fs.argc:
            die(f"Function '{fname}' expects {fs.argc} args, got {len(args)}")
        for a in args:
            self.compile_expr(a, cur_func)
        self.asm.emit(f"CALLP {fs.proc_id} {fs.argc}")

        # Unwrap (status, result) -> result, raising on error
        self.unwrap_callp_result()




# ---- Native-FFI (high-level) preprocessor
#
# Goal: allow users to paste MS/POSIX signatures and get convenient wrappers
# WITHOUT changing the VM. This is a compile-time source-to-source transform.
#
# Supported directives (top-level):
#   lib("kernel32.dll")
#   abi("win64"|"posix64"|"auto")
#   typedef("LPDWORD", "DWORD*")
#   extern("BOOL WINAPI GetComputerNameW(LPWSTR lpBuffer, LPDWORD nSize)", "auto")
#
# The preprocessor replaces these directives with generated Python-subset code.

_C_DEFAULT_BUF_WIN_WCHARS = 260
_C_DEFAULT_BUF_POSIX = 4096

# minimal typedefs for POC (extensible via typedef())
_NATIVE_TYPEDEFS_WIN = {
    'BOOL': 'u32',
    'DWORD': 'u32',
    'WORD': 'u16',
    'BYTE': 'u8',
    'SIZE_T': 'usize',
    'ULONG_PTR': 'usize',
    'HANDLE': 'handle',
    'HMODULE': 'handle',
    'HWND': 'handle',
    'LPSTR': 'char*',
    'LPCSTR': 'const char*',
    'LPWSTR': 'wchar*',
    'LPCWSTR': 'const wchar*',
    'LPDWORD': 'DWORD*',
}

_NATIVE_TYPEDEFS_POSIX = {
    'size_t': 'usize',
    'ssize_t': 'isize',
    'pid_t': 'i32',
    'char*': 'char*',
    'const char*': 'const char*',
    'void*': 'ptr',
}


def _nf_strip_ms_annotations(sig: str) -> str:
    # Remove common MS SAL annotations and calling convention macros
    # Keep it conservative; POC only.
    s = sig
    # drop SAL like _In_, _Out_, _Inout_, _Out_writes_to_(...), etc.
    s = re.sub(r"\b_\w+\b(\([^)]*\))?", "", s)
    # drop WINAPI / APIENTRY / __stdcall / __cdecl / __fastcall
    s = re.sub(r"\b(WINAPI|APIENTRY|CALLBACK|NTAPI|__stdcall|__cdecl|__fastcall)\b", "", s)
    # normalize spaces
    s = re.sub(r"\s+", " ", s).strip()
    return s


def _nf_parse_sig(sig: str):
    sig = _nf_strip_ms_annotations(sig)
    m = re.match(r"^(?P<ret>.+?)\s+(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*\((?P<args>.*)\)\s*$", sig)
    if not m:
        raise ValueError(f"Cannot parse extern signature: {sig}")
    ret = m.group('ret').strip()
    name = m.group('name').strip()
    args_s = m.group('args').strip()
    if args_s in ('', 'void'):
        args = []
    else:
        parts = [p.strip() for p in args_s.split(',') if p.strip()]
        args = []
        for p in parts:
            # split into type + name by last identifier
            pm = re.match(r"^(?P<typ>.+?)\s+(?P<var>[A-Za-z_][A-Za-z0-9_]*)$", p)
            if not pm:
                # allow unnamed arg like 'int'
                args.append((p.strip(), ""))
            else:
                args.append((pm.group('typ').strip(), pm.group('var').strip()))
    return ret, name, args


def _nf_norm_type(t: str, typedefs: dict) -> str:
    t = t.replace('CONST', 'const').replace('Const', 'const')
    t = re.sub(r"\s+", " ", t).strip()
    # normalize pointer syntax
    t = t.replace(' *', '*').replace('* ', '*')
    # collapse repeated spaces
    t = re.sub(r"\s+", " ", t).strip()
    # strip param annotations already removed
    # apply typedefs (one pass + recursive small loop)
    for _ in range(8):
        k = t.strip()
        if k in typedefs:
            t = typedefs[k]
        else:
            break
    return t


def _nf_is_wstr_out_pair(ret_t: str, args: list, typedefs: dict) -> bool:
    # pattern: BOOL GetXxxW(LPWSTR buf, LPDWORD size)
    if len(args) != 2:
        return False
    t0 = _nf_norm_type(args[0][0], typedefs)
    t1 = _nf_norm_type(args[1][0], typedefs)
    if t0 in ('wchar*', 'WCHAR*', 'LPWSTR') and ('DWORD*' in t1 or t1.endswith('*') and 'DWORD' in t1):
        return True
    return False


def _nf_is_getcwd_pattern(ret_t: str, name: str, args: list, typedefs: dict) -> bool:
    # pattern: char* getcwd(char* buf, size_t size)
    if name != 'getcwd':
        return False
    if len(args) != 2:
        return False
    t0 = _nf_norm_type(args[0][0], typedefs)
    t1 = _nf_norm_type(args[1][0], typedefs)
    return t0 in ('char*', 'const char*') and t1 in ('usize', 'size_t')


def _nf_gen_wrapper(libname: str, abi: str, typedefs: dict, sig: str, mode: str = 'auto', bufsize: int | None = None) -> str:
    ret_t, fname, args = _nf_parse_sig(sig)
    # default bufsize
    if bufsize is None:
        if abi == 'win64':
            bufsize = _C_DEFAULT_BUF_WIN_WCHARS
        else:
            bufsize = _C_DEFAULT_BUF_POSIX

    # Special auto wrapper: single OUT UTF-16 string pair
    if mode == 'auto' and _nf_is_wstr_out_pair(ret_t, args, typedefs):
        # Returns the single OUT string (empty on failure)
        return f"""

def {fname}():
    mem.scope_push()
    __chars = {bufsize}
    __buf = mem.new(__chars * 2)
    __sz = mem.new(4)
    mem.set_le(__sz, 0, 4, __chars)
    __fn = ffi.import_({libname!r}, {fname!r})
    __ok = ffi.call(__fn, mem.ptr(__buf), mem.ptr(__sz))
    if __ok == 0:
        mem.scope_pop()
        return ""
    __n = mem.get_le(__sz, 0, 4)
    __b = mem.read(__buf, 0, __n * 2)
    __s = enc.utf16lez_to_str(__b)
    mem.scope_pop()
    return __s
"""

    # Special auto wrapper: getcwd
    if mode == 'auto' and _nf_is_getcwd_pattern(ret_t, fname, args, typedefs):
        return f"""

def {fname}():
    mem.scope_push()
    __n = {bufsize}
    __buf = mem.new(__n)
    __fn = ffi.import_({libname!r}, {fname!r})
    __p = ffi.call(__fn, mem.ptr(__buf), __n)
    if __p == 0:
        mem.scope_pop()
        return ""
    __b = mem.read(__buf, 0, __n)
    __s = enc.cstrz_to_str(__b)
    mem.scope_pop()
    return __s
"""

    # Generic raw wrapper: user must pass args exactly in order.
    # This is still useful and keeps the system extensible; later we can add
    # per-type marshal rules without changing the VM.
    params = []
    for i,(t,v) in enumerate(args):
        params.append(v if v else f"a{i}")
    p = ", ".join(params)
    call_args = ", ".join(params)
    if call_args:
        call_args = ", " + call_args
    return f"""

def {fname}({p}):
    __fn = ffi.import_({libname!r}, {fname!r})
    return ffi.call(__fn{call_args})
"""


def preprocess_nativeffi(src: str) -> str:
    # Replace directives with generated wrappers.
    out_lines: list[str] = []
    cur_lib: str | None = None
    cur_abi = 'auto'
    typedefs = dict(_NATIVE_TYPEDEFS_POSIX)
    typedefs_win = dict(_NATIVE_TYPEDEFS_WIN)
    # local typedef table starts from abi selection
    def typedefs_for(abi: str):
        return dict(typedefs_win) if abi == 'win64' else dict(typedefs)

    for line in src.splitlines():
        m = re.match(r"^\s*(lib|dll|so)\(\s*(['\"])(.+?)\2\s*\)\s*$", line)
        if m:
            cur_lib = m.group(3)
            # keep the line out (compile-time only)
            continue
        m = re.match(r"^\s*abi\(\s*(['\"])(auto|win64|posix64)\1\s*\)\s*$", line)
        if m:
            cur_abi = m.group(2)
            continue
        m = re.match(r"^\s*typedef\(\s*(['\"])(.+?)\1\s*,\s*(['\"])(.+?)\3\s*\)\s*$", line)
        if m:
            k = m.group(2)
            v = m.group(4)
            # update both tables (user can override)
            typedefs[k] = v
            typedefs_win[k] = v
            continue
        m = re.match(r"^\s*extern\(\s*(['\"])(.+?)\1\s*(?:,\s*(['\"])(auto|raw)\3\s*)?(?:,\s*(\d+)\s*)?\)\s*$", line)
        if m:
            if not cur_lib:
                raise ValueError("extern(...) requires a preceding lib(...) directive")
            sig = m.group(2)
            mode = m.group(4) or 'auto'
            bufsize = int(m.group(5)) if m.group(5) else None
            abi_eff = cur_abi
            if abi_eff == 'auto':
                # simple heuristic: dll => win64 else posix64
                abi_eff = 'win64' if cur_lib.lower().endswith('.dll') else 'posix64'
            wrapper = _nf_gen_wrapper(cur_lib, abi_eff, typedefs_for(abi_eff), sig, mode=mode, bufsize=bufsize)
            out_lines.append(wrapper.rstrip('\n'))
            continue

        out_lines.append(line)

    return "\n".join(out_lines) + "\n"
def compile_file(
    src_path: str,
    out_path: str,
    emit_asm: bool = False,
    globals_override: Optional[int] = None,
    ptr_size: int = 8,
    proc_id_base: int = 300,
    helper_base: int = 65000,
    globals_base: int = 0,
) -> None:
    with open(src_path, "r", encoding="utf-8") as f:
        src = f.read()
    # Native-FFI preprocessor (directives: lib/abi/typedef/extern)
    # Prefer the split implementation in tools/tlglib/nativeffi.py.
    try:
        sys.path.insert(0, os.path.join(os.path.dirname(__file__)))
        from tlglib.nativeffi import preprocess_nativeffi as _preprocess_nativeffi  # type: ignore
        src = _preprocess_nativeffi(src)
    except Exception:
        # Fallback to the inline POC (kept for backwards compatibility)
        try:
            src = preprocess_nativeffi(src)
        except Exception as e:
            die(f"Native-FFI preprocessor error: {e}")
    try:
        mod = ast.parse(src, filename=src_path)
    except SyntaxError as e:
        die(f"syntax error: {e.msg}", line=e.lineno, col=e.offset)

    c = Compiler(ptr_size=ptr_size, proc_id_base=proc_id_base, helper_base=helper_base, globals_base=globals_base)
    asm_text, n_globals = c.compile_module(mod)
    if globals_override is not None:
        n_globals = globals_override

    asm_path = os.path.splitext(out_path)[0] + ".bcasm"
    if emit_asm:
        with open(asm_path, "w", encoding="utf-8") as f:
            f.write(
                "; generated by tools/taramis_lang.py\n"
                "; V1 language (Python subset) -> BCVM assembly\n\n"
            )
            f.write(asm_text)

    # Assemble using the project's bcasm module
    sys.path.insert(0, os.path.join(os.path.dirname(__file__)))
    import bcasm  # type: ignore

    with tempfile.NamedTemporaryFile("w", suffix=".bcasm", delete=False, encoding="utf-8") as tf:
        tf.write(asm_text)
        tmp_path = tf.name
    try:
        bcasm.assemble(tmp_path, out_path, n_globals=n_globals, verbose=False)
    except SystemExit as e:
        # bcasm signals assembler errors with SystemExit; repackage as TlgError
        die(f"in the generated assembly: {e}")
    finally:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass


def default_out_path(src_path: str) -> str:
    """Traditional compile: hello.tlg -> hello.bc next to the source."""
    root, _ = os.path.splitext(src_path)
    return root + ".bc"


def find_mbc_binary() -> Optional[str]:
    """Locate the mbc runner for --run (env MBC_BIN wins)."""
    bin = os.environ.get("MBC_BIN")
    if bin and os.path.isfile(bin):
        return bin
    here = os.path.dirname(os.path.abspath(__file__))
    for cand in (
        os.path.join(here, "..", "build", "mbc"),
        os.path.join(here, "..", "bcvm"),
    ):
        if os.path.isfile(cand):
            return os.path.normpath(cand)
    from shutil import which
    return which("mbc")


def main(argv: Optional[List[str]] = None) -> int:
    if argv is None:
        argv = sys.argv[1:]
    # Split runtime arguments manually: everything after the first "--" is
    # forwarded to the bytecode (for --run), not parsed as compiler flags.
    run_args: List[str] = []
    if "--" in argv:
        idx = argv.index("--")
        run_args = argv[idx + 1:]
        argv = argv[:idx]

    ap = argparse.ArgumentParser(
        description="Compile BCVM v1 language (Python subset) to .bc",
        epilog="One-shot: omit -o to compile <src>.bc next to the source, or add "
               "--run to also execute it with the mbc runner (set MBC_BIN to "
               "choose one, e.g. the cross-compiled mbc.exe).")
    ap.add_argument("src", help="Input source file (.tlg / .py-subset)")
    ap.add_argument("-o", "--out", default=None, help="Output .bc path (default: <src>.bc)")
    ap.add_argument("--run", action="store_true", help="Compile, then execute the bytecode with mbc")
    ap.add_argument("-S", "--emit-asm", action="store_true", help="Also emit a .bcasm file")
    ap.add_argument("--globals", type=int, default=None, help="Override global slot count")
    ap.add_argument("--ptr-size", type=int, choices=(4, 8), default=8, help="Pointer size for struct layouts (4 or 8)")
    ap.add_argument("--proc-id-base", "--pid-base", type=int, default=300, help="First auto-assigned procedure ID (proc id, not an OS pid; move for dynamically imported modules, e.g. 3000)")
    ap.add_argument("--helper-base", type=int, default=65000, help="First internal helper procedure ID")
    ap.add_argument("--globals-base", type=int, default=0, help="First global slot used by this module (use e.g. 128 for a host program)")
    ns = ap.parse_args(argv)

    out_path = ns.out or default_out_path(ns.src)
    try:
        compile_file(ns.src, out_path, emit_asm=ns.emit_asm, globals_override=ns.globals, ptr_size=ns.ptr_size, proc_id_base=ns.proc_id_base, helper_base=ns.helper_base, globals_base=ns.globals_base)
    except TlgError as e:
        print(f"tlg: {ns.src}: {e}", file=sys.stderr)
        return 1

    if ns.run:
        mbc = find_mbc_binary()
        if not mbc:
            die("--run: no mbc binary found (build one first or set MBC_BIN)")
        rc = subprocess.call([mbc, out_path] + run_args)
        return rc
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
