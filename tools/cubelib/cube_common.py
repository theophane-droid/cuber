"""Shared tables and error machinery for the CUBE compiler.

Everything here is import-side-effect free and used by the compiler modules in
this package plus the CLI entry point (tools/cube_lang.py).
"""

from __future__ import annotations

import ast
import re
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple

# ---- Hostcall signatures for the CUBE surface language
#
# BCVM hostcalls are not uniform: most push exactly one return value, some push
# none ("void"), and a few push multiple values. In the CUBE language model,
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


# ---- Pseudo-modules exposed by the CUBE language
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
        "set_addr": ("FFI_SET_ADDR", (2,)),   # (handle, raw addr) -> 1 on retarget, 0 on null addr
        "call_addr": ("FFI_CALL_ADDR", tuple(range(1, 1 + 17))),  # (addr[, a0..a15]) call a raw native address/*, no symbol entry
    },
    "gbl": {
        # Reset a globals range to nil. Long-running hosts (the CUBE agent)
        # use it to isolate job modules from each other: a job's globals
        # (base 0) must never leak typed values into the next job.
        "clear": ("GBL_CLEAR", (2,)),   # (lo, hi) -> number of cleared slots
    },
    "proc": {
        # `proc.import(...)` cannot parse in Python (import is a keyword):
        # the underscore name is the real surface.
        "import_": ("PROC_IMPORT", (3,)),
        "clear": ("PROC_CLEAR", (2,)),   # (min_id, max_id) -> removed count
        # import_file(proc_id, argc, path) and import_http(...) are compiled as
        # higher-level sequences (see compile_module_call).
    },
    "args": {
        # Runtime arguments set by the host (management agent) via ARGS_SET_HEX.
        "count": ("ARGC", (0,)),
        "get": ("ARGV", (1,)),
        "get_int": ("ARGV_INT", (2,)),
        "set_hex": ("ARGS_SET_HEX", (2,)),   # (argc, hex-joined) as the agent feeds jobs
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
        "recv_bytes": ("NET_RECV_BYTES", (2,)),  # (sock, maxlen) -> BYTES (raw, binary protocols)
        "close": ("NET_CLOSE", (1,)),          # (sock)
        "poll": ("NET_POLL", (2,)),            # (sock, timeout_ms) -> 1/0
        "accept": ("NET_ACCEPT", (1,)),        # (listener) -> sock or -1
        "listen": ("NET_LISTEN", (2,)),        # (host, port) -> listener
    },
    "process": {
        # All gated by the PROCESS policy (BCVM_ALLOW_PROCESS=1 / -p).
        "exec": ("PROC_EXEC", tuple(range(1, 17))),        # (cmd, [args...]) -> exit code
        "capture": ("PROC_RUN_CAPTURE", tuple(range(1, 17))), # (cmd, [args...]) -> output
        "stream_open": ("PROC_RUN_STREAM_OPEN", tuple(range(1, 17))),  # -> handle
        "stream_read": ("PROC_RUN_STREAM_READ", (3,)),    # (handle, maxlen, timeout_ms) -> chunk
        "stream_close": ("PROC_RUN_STREAM_CLOSE", (1,)),  # (handle) -> 1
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
    "text": {
        # Existing STR_* / RE_* hostcalls, exposed python-style.
        "find": ("STR_FIND", (2, 3)),          # (haystack, needle[, from]) -> offset or -1
        "replace": ("STR_REPLACE", (3,)),      # (hay, old, new) -> all occurrences replaced
        "contains": ("STR_CONTAINS", (2,)),
        "startswith": ("STR_STARTSWITH", (2,)),
        "endswith": ("STR_ENDSWITH", (2,)),
        "between": ("STR_BETWEEN", (3,)),      # (s, left, right) -> first inner slice
        "re_match": ("RE_MATCH", (2,)),
        "re_replace": ("RE_REPLACE", (3,)),
    },
    "ws": {
        "connect": ("WS_CONNECT", (1,)),       # (url) -> ws handle or -1
        "send": ("WS_SEND", (2,)),             # (ws, string|bytes) -> sent
        "recv": ("WS_RECV", (1,)),             # (ws) -> payload or ""
        "close": ("WS_CLOSE", (1,)),
    },
    "random": {
        # Python-parity surface over RANDOM_INT / RANDOM_F01
        "randint": ("RANDOM_INT", (2,)),      # (lo, hi) -> int, inclusive
        "random": ("RANDOM_F01", (0,)),       # () -> float in [0, 1)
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


class CubeError(Exception):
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
    raise CubeError(msg, line, col)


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
    # V2 scoping: display name and function-local variable slots
    # (name -> global slot id, released to nil on every return).
    name: str = ""
    locals: Optional[dict] = None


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
