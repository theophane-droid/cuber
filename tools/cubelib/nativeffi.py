"""Native-FFI high-level preprocessor for CUBE.

This is a *compile-time* source-to-source transformer.

It lets users paste signatures from Microsoft docs / man pages and generates
wrappers that call only existing VM primitives (ffi/mem/enc/bytes/sys).

No VM changes are required.
"""

from __future__ import annotations

import re
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple


# ----------------------------- Defaults / typedefs ----------------------------


# Minimal but practical typedef set. Users can extend at compile time via
# typedef("NAME", "ALIAS").
TYPEDEFS_WIN: Dict[str, str] = {
    "BOOL": "u32",
    "DWORD": "u32",
    "WORD": "u16",
    "BYTE": "u8",
    "SIZE_T": "usize",
    "ULONG_PTR": "usize",
    "HANDLE": "handle",
    "HMODULE": "handle",
    "HWND": "handle",
    "LPSTR": "char*",
    "LPCSTR": "const char*",
    "LPWSTR": "wchar*",
    "LPCWSTR": "const wchar*",
    "WCHAR": "wchar",
    "LPDWORD": "DWORD*",
    "PDWORD": "DWORD*",
    "LPVOID": "void*",
    "PVOID": "void*",
}

TYPEDEFS_POSIX: Dict[str, str] = {
    "size_t": "usize",
    "ssize_t": "isize",
    "pid_t": "i32",
    "char": "i8",
    "void": "void",
    "char*": "char*",
    "const char*": "const char*",
    "void*": "void*",
}


# ----------------------------- Signature parsing ------------------------------

_SAL_RE = re.compile(r"\b_\w+\b(\([^)]*\))?")
_CC_RE = re.compile(r"\b(WINAPI|APIENTRY|CALLBACK|NTAPI|__stdcall|__cdecl|__fastcall)\b")


def _strip_ms_annotations(sig: str) -> str:
    s = sig
    s = _SAL_RE.sub("", s)
    s = _CC_RE.sub("", s)
    # common typedef noise
    s = s.replace("IN ", " ").replace("OUT ", " ")
    s = re.sub(r"\s+", " ", s).strip()
    return s


@dataclass
class CArg:
    c_type: str
    name: str


@dataclass
class CFuncSig:
    ret_type: str
    name: str
    args: List[CArg]


def _split_args(args_s: str) -> List[str]:
    """Split a C argument list on commas, ignoring commas inside parentheses."""
    args_s = args_s.strip()
    if not args_s or args_s == "void":
        return []
    out: List[str] = []
    buf: List[str] = []
    depth = 0
    for ch in args_s:
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth = max(0, depth - 1)
        if ch == ',' and depth == 0:
            part = "".join(buf).strip()
            if part:
                out.append(part)
            buf = []
        else:
            buf.append(ch)
    part = "".join(buf).strip()
    if part:
        out.append(part)
    return out


_ID_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*$")


def _parse_arg(arg: str) -> CArg:
    a = arg.strip()
    # Drop parameter default / annotations remnants (rare)
    a = re.sub(r"=.+$", "", a).strip()
    # Fast path: single token (unnamed), e.g., "int"
    if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", a):
        return CArg(a, "")

    # Robustly split type/name even if pointer sticks: "char*buf"
    m = _ID_RE.search(a)
    if not m:
        return CArg(a, "")
    name = m.group(0)
    typ = a[: m.start()].strip()
    # If we found a name but no type, treat as unnamed.
    if not typ:
        return CArg(a, "")
    return CArg(typ, name)


def parse_signature(sig: str) -> CFuncSig:
    s = _strip_ms_annotations(sig)
    m = re.match(
        r"^(?P<ret>.+?)\s+(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*\((?P<args>.*)\)\s*$",
        s,
    )
    if not m:
        raise ValueError(f"Cannot parse extern signature: {sig}")
    ret = m.group("ret").strip()
    name = m.group("name").strip()
    args_s = m.group("args").strip()
    args = [ _parse_arg(p) for p in _split_args(args_s) ]
    return CFuncSig(ret, name, args)


# ----------------------------- Type normalization -----------------------------

def _norm_ws(t: str) -> str:
    t = t.replace("CONST", "const").replace("Const", "const")
    t = re.sub(r"\s+", " ", t).strip()
    # Normalize pointer spacing: "char *" -> "char*"
    t = t.replace(" *", "*").replace("* ", "*")
    t = re.sub(r"\s+", " ", t).strip()
    return t


def norm_type(t: str, typedefs: Dict[str, str]) -> str:
    """Normalize and expand typedefs (recursively) to a stable internal form."""
    t0 = _norm_ws(t)
    seen = set()
    cur = t0
    for _ in range(16):
        if cur in seen:
            break
        seen.add(cur)
        base = cur
        ptr = ""
        # keep trailing pointer stars
        while base.endswith("*"):
            base = base[:-1]
            ptr += "*"
        base = base.strip()
        if base in typedefs:
            cur = _norm_ws(typedefs[base]) + ptr
        else:
            cur = base + ptr
            break
    return _norm_ws(cur)


def _is_wchar_ptr(t: str) -> bool:
    return t in ("wchar*", "const wchar*")


def _is_char_ptr(t: str) -> bool:
    # Depending on typedef expansion, `char*` may become `i8*`.
    return t in ("char*", "const char*", "i8*", "const i8*")


def _is_u32_ptr(t: str) -> bool:
    return t in ("u32*", "DWORD*", "PDWORD", "LPDWORD") or t.endswith("u32*")


def _is_void_ptr(t: str) -> bool:
    return t in ("void*", "LPVOID", "PVOID")


def _is_usize(t: str) -> bool:
    return t in ("usize", "size_t", "SIZE_T")


def _is_usize_ptr(t: str) -> bool:
    return t in ("usize*", "SIZE_T*")


# ----------------------------- Code generation --------------------------------

def _gen_in_arg(var: str, t_norm: str, idx: int) -> Tuple[List[str], str]:
    """Return (pre_lines, expr) for an IN argument.

    On `const char*` / `const wchar*` positions a runtime type check
    decides: strings get converted + copied into a MEM buffer (pointer
    passed), anything else (int/nil for NULL args, bytes) is passed as-is."""
    pre: List[str] = []
    if t_norm == "const wchar*":
        pre += [
            f"    __e{idx} = {var}",
            f"    if istype({var}, 3):",
            f"        __b{idx} = enc.utf16lez({var})",
            f"        __m{idx} = mem.new(bytes.len(__b{idx}))",
            f"        mem.write(__m{idx}, 0, __b{idx})",
            f"        __e{idx} = mem.ptr(__m{idx})",
        ]
        return pre, f"__e{idx}"
    if t_norm == "const char*":
        pre += [
            f"    __e{idx} = {var}",
            f"    if istype({var}, 3):",
            f"        __b{idx} = enc.cstrz({var})",
            f"        __m{idx} = mem.new(bytes.len(__b{idx}))",
            f"        mem.write(__m{idx}, 0, __b{idx})",
            f"        __e{idx} = mem.ptr(__m{idx})",
        ]
        return pre, f"__e{idx}"
    return pre, var


def _emit_wrapper_header(fname: str, params: List[str]) -> str:
    p = ", ".join(params)
    return f"\n\ndef {fname}({p}):\n    mem.scope_push()"


def _emit_wrapper_footer(ret_expr: str) -> str:
    return f"\n    mem.scope_pop()\n    return {ret_expr}\n"


def _gen_raw_wrapper(lib: str, fs: CFuncSig, typedefs: Dict[str, str]) -> Tuple[str, str]:
    params = [a.name or f"a{i}" for i, a in enumerate(fs.args)]
    lines: List[str] = [_emit_wrapper_header(fs.name, params)]
    call_args: List[str] = []
    for i, a in enumerate(fs.args):
        v = params[i]
        t_norm = norm_type(a.c_type, typedefs)
        pre, expr = _gen_in_arg(v, t_norm, i)
        lines += pre
        call_args.append(expr)
    lines += [
        f"    __fn = ffi.import_({lib!r}, {fs.name!r})",
        f"    __r = ffi.call(__fn, {', '.join(call_args)})" if call_args else "    __r = ffi.call(__fn)",
    ]
    lines.append(_emit_wrapper_footer("__r").rstrip("\n"))
    call = f"{fs.name}({', '.join(params)})" if params else f"{fs.name}()"
    desc = (f"raw: {call} -> int (native u64); every argument is passed as-is, "
            "str args on const char*/const wchar* are converted automatically "
            "(int/nil pass through, e.g. for NULL)")
    return "\n".join(lines) + "\n", desc


def gen_wrapper(lib: str, abi: str, typedefs: Dict[str, str], sig: str) -> Tuple[str, str]:
    """Raw mode only: what you paste is what you call."""
    fs = parse_signature(sig)
    return _gen_raw_wrapper(lib, fs, typedefs)


# ----------------------------- Directive preprocessor --------------------------

_RE_LIB = re.compile(r"^\s*(lib|dll|so)\(\s*(['\"])(.+?)\2\s*\)\s*$")
_RE_ABI = re.compile(r"^\s*abi\(\s*(['\"])(auto|win64|posix64)\1\s*\)\s*$")
_RE_TYPEDEF = re.compile(r"^\s*typedef\(\s*(['\"])(.+?)\1\s*,\s*(['\"])(.+?)\3\s*\)\s*$")
_RE_EXTERN = re.compile(
    r"^\s*extern\(\s*(['\"])(.+?)\1\s*\)\s*$"
)


def preprocess_nativeffi(src: str, ffi_contracts: Optional[List[str]] = None) -> str:
    """Expand lib/abi/typedef/extern directives into CUBE source.

    When `ffi_contracts` is a list, one human-readable CONTRACT line is
    appended per extern(): which pattern matched (or raw), the exact call
    surface (name, user-supplied parameters) and the return behavior."""
    out_lines: List[str] = []
    cur_lib: Optional[str] = None
    cur_abi: str = "auto"
    # separate base tables; user typedef overrides are applied to both by default
    td_posix: Dict[str, str] = dict(TYPEDEFS_POSIX)
    td_win: Dict[str, str] = dict(TYPEDEFS_WIN)

    def td_for(abi: str) -> Dict[str, str]:
        return dict(td_win) if abi == "win64" else dict(td_posix)

    for line in src.splitlines():
        m = _RE_LIB.match(line)
        if m:
            cur_lib = m.group(3)
            continue
        m = _RE_ABI.match(line)
        if m:
            cur_abi = m.group(2)
            continue
        m = _RE_TYPEDEF.match(line)
        if m:
            k = m.group(2)
            v = m.group(4)
            td_posix[k] = v
            td_win[k] = v
            continue
        m = _RE_EXTERN.match(line)
        if m:
            if not cur_lib:
                raise ValueError("extern(...) requires a preceding lib(...) directive")
            sig = m.group(2)
            abi_eff = cur_abi
            if abi_eff == "auto":
                abi_eff = "win64" if cur_lib.lower().endswith(".dll") else "posix64"
            code, desc = gen_wrapper(cur_lib, abi_eff, td_for(abi_eff), sig)
            out_lines.append(code.rstrip("\n"))
            if ffi_contracts is not None:
                ffi_contracts.append(f"{sig.strip()}\n    -> {desc}")
            continue

        out_lines.append(line)

    return "\n".join(out_lines) + "\n"
