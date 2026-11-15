"""The CUBE (Cube Language) compiler core.

Walks a restricted Python AST and emits BCVM assembly (.bcasm text),
which tools/bcasm.py then assembles into .bc bytecode.

The syntax-level entry point is compile_file() in tools/cube_lang.py;
struct and pseudo-module methods live in the sibling mixin modules.
"""

from __future__ import annotations

import ast
import re
from typing import Dict, List, Optional, Tuple

from .cube_common import (AsmBuilder, FuncSig, HOSTCALLS_MULTI_RET,
                         HOSTCALLS_VOID, StructDef, CubeError, _set_cur_line,
                         die, qstr)
from .cube_struct import CubeStructMixin
from .cube_modules import CubeModulesMixin


class Compiler(CubeStructMixin, CubeModulesMixin):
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
        # BE <-> LE conversion helpers (BYTES_SET/GET_LE) and the pure-VM
        # stdlib helpers (len/min/max/abs) live as real cube procedures so
        # the language surface needs no dedicated hostcall for them.
        # They are always registered so we can reference them during compilation.
        helpers = {
            "__cuber_bytes_get_be": (0, 3, ["b", "off", "width"]),
            "__cuber_bytes_set_be": (1, 4, ["b", "off", "width", "val"]),
            "__cuber_mem_get_be": (2, 3, ["h", "off", "width"]),
            "__cuber_mem_set_be": (3, 4, ["h", "off", "width", "val"]),
            "__cuber_len": (4, 1, ["x"]),
            "__cuber_min": (5, 2, ["a", "b"]),
            "__cuber_max": (6, 2, ["a", "b"]),
            "__cuber_abs": (7, 1, ["x"]),
        }
        for name, (off, argc, params) in helpers.items():
            self.funcs[name] = FuncSig(proc_id=base + off, argc=argc, params=params)

    # ---- globals
    def gidx(self, name: str) -> int:
        if name not in self.globals:
            self.globals[name] = self.globals_base + len(self.globals)
        return self.globals[name]

    # ---- structs (compile-time)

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
        g_tmp = self.gidx("__cube$tmp")
        g_tmp2 = self.gidx("__cube$tmp2")
        g_i = self.gidx("__cube$i")
        g_byte = self.gidx("__cube$byte")
        g_b = self.gidx("__cube$b")

        # ---- bytes get_be(b, off, width) -> int
        self.asm.label("fn___cuber_bytes_get_be")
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
        self.asm.label("fn___cuber_bytes_set_be")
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

        # ---- len(x) -> int: strlen for strings, byte length for bytes
        self.asm.label("fn___cuber_len")
        # if istype(x, string): return strlen(x)  (ISTYPE pops both operands)
        self.asm.emit("ARG 0")
        self.asm.emit("PUSHI #3")
        self.asm.emit("ISTYPE")
        lbl_not_str = self.asm.new_label("LEN_NOT_STR")
        self.asm.emit(f"JF {lbl_not_str}")
        self.asm.emit("ARG 0")
        self.asm.emit("HOST STRLEN 1")
        self.asm.emit("RET")
        # else: return bytes.len(x)
        self.asm.label(lbl_not_str)
        self.asm.emit("ARG 0")
        self.asm.emit("HOST BYTES_LEN 1")
        self.asm.emit("RET")

        # ---- min(a, b)
        self.asm.label("fn___cuber_min")
        self.asm.emit("ARG 0")
        self.asm.emit("ARG 1")
        self.asm.emit("LT")
        lbl_min_b = self.asm.new_label("MIN_ELSE")
        self.asm.emit(f"JF {lbl_min_b}")
        self.asm.emit("ARG 0")
        self.asm.emit("RET")
        self.asm.label(lbl_min_b)
        self.asm.emit("ARG 1")
        self.asm.emit("RET")

        # ---- max(a, b)
        self.asm.label("fn___cuber_max")
        self.asm.emit("ARG 0")
        self.asm.emit("ARG 1")
        self.asm.emit("LT")
        lbl_max_a = self.asm.new_label("MAX_ELSE")
        self.asm.emit(f"JF {lbl_max_a}")
        self.asm.emit("ARG 1")
        self.asm.emit("RET")
        self.asm.label(lbl_max_a)
        self.asm.emit("ARG 0")
        self.asm.emit("RET")

        # ---- abs(x)
        self.asm.label("fn___cuber_abs")
        self.asm.emit("ARG 0")
        self.asm.emit("PUSHI #0")
        self.asm.emit("LT")
        lbl_abs_pos = self.asm.new_label("ABS_POS")
        self.asm.emit(f"JF {lbl_abs_pos}")
        # 0 - x
        self.asm.emit("PUSHI #0")
        self.asm.emit("ARG 0")
        self.asm.emit("SUB")
        self.asm.emit("RET")
        self.asm.label(lbl_abs_pos)
        self.asm.emit("ARG 0")
        self.asm.emit("RET")

        # ---- mem get_be(h, off, width) -> int
        self.asm.label("fn___cuber_mem_get_be")
        # b = mem.read(h, off, width)
        self.asm.emit("ARG 0")
        self.asm.emit("ARG 1")
        self.asm.emit("ARG 2")
        self.asm.emit("HOST MEM_READ 3")
        self.asm.emit(f"STOREG {g_b}")
        # return __cuber_bytes_get_be(b, 0, width)
        self.asm.emit(f"LOADG {g_b}")
        self.asm.emit("PUSHI #0")
        self.asm.emit("ARG 2")
        self.asm.emit("CALLP 65000 3")
        self.unwrap_callp_result()
        self.asm.emit("RET")

        # ---- mem set_be(h, off, width, val) -> int
        self.asm.label("fn___cuber_mem_set_be")
        # tmp = bytes.new(width)
        self.asm.emit("ARG 2")
        self.asm.emit("HOST BYTES_NEW 1")
        self.asm.emit(f"STOREG {g_tmp2}")
        # __cuber_bytes_set_be(tmp, 0, width, val)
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

        # Builtin: int(x) -> TOINT (VM opcode, no hostcall)
        if fname == "int":
            if len(call.args) != 1:
                die("int(x) takes exactly one argument")
            self.compile_expr(call.args[0], cur_func)
            self.asm.emit("TOINT")
            return

        # Builtin: float(x) -> TOFLT (VM opcode, no hostcall)
        if fname == "float":
            if len(call.args) != 1:
                die("float(x) takes exactly one argument")
            self.compile_expr(call.args[0], cur_func)
            self.asm.emit("TOFLT")
            return

        # Pure-VM stdlib builtins: real cube helper procs, not hostcalls.
        _STDLIB1 = {"len": "__cuber_len", "abs": "__cuber_abs"}
        _STDLIB2 = {"min": "__cuber_min", "max": "__cuber_max"}
        if fname in _STDLIB1:
            if len(call.args) != 1:
                die(f"{fname}(x) takes exactly one argument")
            self.compile_expr(call.args[0], cur_func)
            self.emit_helper_call(_STDLIB1[fname])
            return
        if fname in _STDLIB2:
            if len(call.args) != 2:
                die(f"{fname}(a, b) takes exactly two arguments")
            for a in call.args:
                self.compile_expr(a, cur_func)
            self.emit_helper_call(_STDLIB2[fname])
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

    def emit_helper_call(self, name: str) -> None:
        """CALLP one of the __cuber_* helper procs and unwrap its result."""
        fs = self.funcs[name]
        self.asm.emit(f"CALLP {fs.proc_id} {fs.argc}")
        self.unwrap_callp_result()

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
