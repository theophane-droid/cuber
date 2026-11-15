"""Pseudo-module method compilation for the CUBE compiler.

Mixin for the Compiler class: `mem.*`, `bytes.*`, `net.*`, `sock.*`,
`ffi.*`, `hook.*`, `vm.*`, `config.*` and friends, driven by the
_MOD_HOSTCALLS table in cube_common.
"""

from __future__ import annotations

from typing import List, Optional, Tuple
import ast

from .cube_common import FuncSig, _MOD_HOSTCALLS, die, fourcc, qstr


class CubeModulesMixin:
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

        # net helpers: the raw hostcalls want the port as a STRING; the
        # language accepts int or string and coerces with TOSTR (idempotent
        # on strings, converts ints/floats at run time).
        if mod == "net" and method in ("connect", "listen") and len(args) == 2:
            self.compile_expr(args[0], cur_func)
            self.compile_expr(args[1], cur_func)
            self.asm.emit("TOSTR")
            self.emit_hostcall_expr("NET_CONNECT_TRY" if method == "connect" else "NET_LISTEN", 2)
            return

        # time helpers: python-parity wrappers over TIME_MS / SLEEP_MS
        if mod == "time":
            if method == "sleep":
                # time.sleep(seconds): the VM sleeps in whole milliseconds.
                if len(args) != 1:
                    die("time.sleep(seconds) expects 1 arg")
                self.compile_expr(args[0], cur_func)
                self.asm.emit("PUSHF #1000.0")
                self.asm.emit("MUL")
                self.asm.emit("TOINT")
                self.asm.emit("HOST SLEEP_MS 1")
                self.asm.emit("PUSHI #0")
                return
            if method == "time":
                # time.time(): epoch seconds as a float
                if args:
                    die("time.time() takes no args")
                self.asm.emit("HOST TIME_MS 0")
                self.asm.emit("PUSHF #1000.0")
                self.asm.emit("DIV")
                return
            if method == "sleep_ms":
                # time.sleep_ms(milliseconds): the raw quiescent sleep
                if len(args) != 1:
                    die("time.sleep_ms(milliseconds) expects 1 arg")
                self.compile_expr(args[0], cur_func)
                self.asm.emit("TOINT")
                self.asm.emit("HOST SLEEP_MS 1")
                self.asm.emit("PUSHI #0")
                return
            if method == "time_ms":
                if args:
                    die("time.time_ms() takes no args")
                self.asm.emit("HOST TIME_MS 0")
                return
            die(f"Unknown time helper '{method}'")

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
