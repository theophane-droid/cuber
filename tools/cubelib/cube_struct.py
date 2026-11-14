"""Struct declarations and struct-typed calls for the CUBE compiler.

Mixin for the Compiler class: struct("...multi-line block...") declarations
and <struct>.<field> calls compile to MEM/BYTES hostcalls with layouts
computed at compile time.
"""

from __future__ import annotations

from typing import Dict, List, Optional, Tuple
import ast

from .cube_common import (StructDef, StructField, _PRIM_SIZES, _align_up, _parse_struct_blocks,
                        _parse_type, die)


class CubeStructMixin:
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
                    # __cuber_mem_get_be(h, off, width)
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
