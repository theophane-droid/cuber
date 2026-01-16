
#!/usr/bin/env python3
# bcasm.py — Assembleur minimal pour le runtime BCVM
# Génère un .bc compatible avec include/bytecode.h (magic 'BCVM', pools, code).
# Usage :
#   python3 tools/bcasm.py examples/strings.bcasm -o build/strings.bc -v

import sys, os, re, struct, argparse

# --- OpCodes (doivent correspondre à include/bytecode.h) ---
OP = {
    "NOP":   0x00,
    "HALT":  0x01,
    "PUSHI": 0x02,  # u16 const idx
    "PUSHF": 0x03,  # u16 const idx
    "PUSHS": 0x04,  # u16 const idx
    "POP":   0x05,
    "DUP":   0x06,
    "LOADG": 0x07,  # u16 idx
    "STOREG":0x08,  # u16 idx
    "ADD":   0x09,
    "SUB":   0x0A,
    "MUL":   0x0B,
    "DIV":   0x0C,
    "EQ":    0x0D,
    "NEQ":   0x0E,
    "LT":    0x0F,
    "LE":    0x10,
    "GT":    0x11,
    "GE":    0x12,
    "CONCAT":0x13,
    "TOINT": 0x14,
    "TOFLT": 0x15,
    "TOSTR": 0x16,
    "JMP":   0x17,  # s32 rel
    "JT":    0x18,  # s32 rel
    "JF":    0x19,  # s32 rel
    "HOST":  0x1A,  # u16 host_id, u8 argc
    "GETERR":0x1B,
    "CFG_SET":0x1C,
    "CFG_GET":0x1D,
    "CFG_DEL":0x1E,
    "CFG_HAS":0x1F,
    "TYPE": 0x20,
    "ISTYPE":0x21,

    "PROCSET":0x22,
    "PROCDEL":0x23,
    "CALLP":  0x24,
    "RET":    0x25,
    "ARG":    0x26,
    "SWAP":   0x27,
    "RAISE":  0x28,
}

# --- Host call names -> IDs (doit matcher include/host.h) ---
HOST = {
    "PRINT":0, "STRLEN":1, "SLEEP_MS":2, "TIME_MS":3,
    "RANDOM_INT":4, "RANDOM_F01":5,
    "PROC_EXEC":10, "PROC_RUN_CAPTURE":11, "PROC_RUN_STREAM_OPEN":12, "PROC_RUN_STREAM_READ":13, "PROC_RUN_STREAM_CLOSE":14,
    "NET_CONNECT":20, "NET_SEND":21, "NET_RECV":22, "NET_CLOSE":23, "NET_LISTEN":24, "NET_ACCEPT":25,
    "STR_FIND":30, "STR_REPLACE":31, "RE_MATCH":32, "RE_REPLACE":33,
    "STR_CONTAINS":34, "STR_STARTSWITH":35, "STR_ENDSWITH":36, "STR_BETWEEN":37, "STR_SUBSTR":38,
    "FILE_READ":40, "FILE_WRITE":41, "FILE_CREATE":42, "FILE_EXISTS":43, "FILE_STAT":44, "DISK_INFO":45,
    "HTTP_REQUEST":50,
    "PROC_IMPORT":51,
    "WS_CONNECT":60, "WS_SEND":61, "WS_RECV":62, "WS_CLOSE":63,
}


MAGIC = 0x4243564D  # 'BCVM'
VERSION = 1

# --- Pools ---
int_pool, float_pool, str_pool = [], [], []
int_idx, float_idx, str_idx = {}, {}, {}

def add_int(v:int) -> int:
    if v in int_idx: return int_idx[v]
    idx = len(int_pool); int_pool.append(int(v)); int_idx[v]=idx; return idx

def add_float(v:float) -> int:
    if v in float_idx: return float_idx[v]
    idx = len(float_pool); float_pool.append(float(v)); float_idx[v]=idx; return idx

def add_str(s:str) -> int:
    if s in str_idx: return str_idx[s]
    idx = len(str_pool); str_pool.append(s); str_idx[s]=idx; return idx

# --- Helpers ---
def strip_inline_semicolon_comment(line:str) -> str:
    """Supprime le commentaire ';' uniquement si on est hors chaîne."""
    out = []
    in_str = False
    quote = None
    esc = False
    for c in line:
        if esc:
            out.append(c); esc = False; continue
        if c == '\\':
            out.append(c); esc = True; continue
        if in_str:
            out.append(c)
            if c == quote:
                in_str = False; quote = None
            continue
        # hors chaîne
        if c in ('"', "'"):
            in_str = True; quote = c; out.append(c); continue
        if c == ';':
            break  # début commentaire
        out.append(c)
    return ''.join(out)

# --- Tokenizer (préserve les chaînes, gère ';' en string) ---
def tokenize_line(line:str):
    ls = line.lstrip()
    if not ls: return None
    # commentaire pleine ligne : '#' ou ';' en tête
    if ls[0] in ('#',';'): return None

    # commentaire inline: strip via analyse caractère-par-caractère
    line = strip_inline_semicolon_comment(line).rstrip()
    if not line: return None

    # label seul ?
    m = re.match(r'^\s*([A-Za-z_][A-Za-z0-9_]*)\s*:\s*$', line)
    if m: return ("LABEL", m.group(1))

    # découpe en tokens en gardant les guillemets
    tokens = []
    i, n = 0, len(line)
    while i < n:
        if line[i].isspace(): i += 1; continue
        if line[i] in ('"', "'"):
            q = line[i]; i += 1
            buf = []
            while i < n:
                c = line[i]
                if c == '\\' and i+1 < n:
                    esc = line[i+1]
                    if   esc == 'n': buf.append('\n')
                    elif esc == 't': buf.append('\t')
                    elif esc == 'r': buf.append('\r')
                    elif esc == '\\': buf.append('\\')
                    elif esc == q: buf.append(q)
                    else: buf.append(esc)
                    i += 2; continue
                if c == q:
                    i += 1; break
                buf.append(c); i += 1
            tokens.append(''.join(buf))
        else:
            start = i
            while i < n and not line[i].isspace():
                i += 1
            tokens.append(line[start:i])
    if not tokens: return None
    return ("INST", tokens)

# --- Parsing & assembly ---
def assemble(src_path:str, out_path:str, n_globals:int=4, verbose:bool=False):
    # reset pools
    int_pool.clear(); float_pool.clear(); str_pool.clear()
    int_idx.clear(); float_idx.clear(); str_idx.clear()

    items = []  # (lineno, kind, data)
    with open(src_path, 'r', encoding='utf-8') as f:
        for ln, line in enumerate(f, 1):
            t = tokenize_line(line)
            if not t: continue
            items.append((ln, t[0], t[1]))

    # IR intermédiaire + labels
    code = bytearray()
    labels = {}      # name -> offset
    fixups = []      # (pos, op, label)

    def emit_u8(x): code.append(x & 0xFF)
    def emit_u16(x): code.extend((x & 0xFF, (x>>8)&0xFF))
    def emit_s32(x): code.extend((x & 0xFF, (x>>8)&0xFF, (x>>16)&0xFF, (x>>24)&0xFF))
    def emit_u32(x):
        x = int(x) & 0xFFFFFFFF
        code.extend((x & 0xFF, (x>>8)&0xFF, (x>>16)&0xFF, (x>>24)&0xFF))

    # première passe : générer code + fixups
    for ln, kind, data in items:
        if kind == "LABEL":
            if data in labels:
                raise SystemExit(f"{src_path}:{ln}: duplicate label '{data}'")
            labels[data] = len(code)
            continue

        # kind == "INST"
        toks = data
        op = toks[0].upper()
        if op not in OP:
            raise SystemExit(f"{src_path}:{ln}: unknown opcode '{op}'")
        emit_u8(OP[op])

        def need_arg(msg="missing operand"):
            raise SystemExit(f"{src_path}:{ln}: {msg}")

        if op in ("PUSHI","PUSHF","PUSHS","LOADG","STOREG"):
            if len(toks) < 2: need_arg()
            arg = toks[1]
            if op == "PUSHI":
                v = int(arg.lstrip('#'), 0)
                idx = add_int(v)
                if idx > 0xFFFF: raise SystemExit(f"{src_path}:{ln}: int pool overflow")
                emit_u16(idx)
            elif op == "PUSHF":
                v = float(arg.lstrip('#'))
                idx = add_float(v)
                if idx > 0xFFFF: raise SystemExit(f"{src_path}:{ln}: float pool overflow")
                emit_u16(idx)
            elif op == "PUSHS":
                s = arg
                idx = add_str(s)
                if idx > 0xFFFF: raise SystemExit(f"{src_path}:{ln}: string pool overflow")
                emit_u16(idx)
            else:  # LOADG / STOREG
                g = int(arg)
                if g < 0 or g > 0xFFFF: raise SystemExit(f"{src_path}:{ln}: global index out of range")
                emit_u16(g)

        elif op == "PROCSET":
            if len(toks) < 4: need_arg("PROCSET <id> <argc> <label>")
            pid = int(toks[1], 0)
            argc = int(toks[2], 0)
            lbl = toks[3]
            if pid < 0 or pid > 0xFFFF: raise SystemExit(f"{src_path}:{ln}: proc id out of range")
            if argc < 0 or argc > 0xFF: raise SystemExit(f"{src_path}:{ln}: argc out of range")
            emit_u16(pid); emit_u8(argc)
            fixups.append((len(code), "ABS32", lbl))
            emit_u32(0)

        elif op == "PROCDEL":
            if len(toks) < 2: need_arg("PROCDEL <id>")
            pid = int(toks[1], 0)
            if pid < 0 or pid > 0xFFFF: raise SystemExit(f"{src_path}:{ln}: proc id out of range")
            emit_u16(pid)

        elif op == "CALLP":
            if len(toks) < 3: need_arg("CALLP <id> <argc>")
            pid = int(toks[1], 0)
            argc = int(toks[2], 0)
            if pid < 0 or pid > 0xFFFF: raise SystemExit(f"{src_path}:{ln}: proc id out of range")
            if argc < 0 or argc > 0xFF: raise SystemExit(f"{src_path}:{ln}: argc out of range")
            emit_u16(pid); emit_u8(argc)

        elif op == "ARG":
            if len(toks) < 2: need_arg("ARG <idx>")
            idx = int(toks[1], 0)
            if idx < 0 or idx > 0xFF: raise SystemExit(f"{src_path}:{ln}: arg index out of range")
            emit_u8(idx)

        elif op in ("JMP","JT","JF"):
            if len(toks) < 2: need_arg()
            target = toks[1]
            # support numérique relatif direct (+/-), sinon label
            if re.fullmatch(r'[+-]?\d+', target):
                rel = int(target)
                emit_s32(rel)
            else:
                fixups.append((len(code), op, target))
                emit_s32(0)

        elif op == "HOST":
            if len(toks) < 3: need_arg("HOST needs <name|id> <argc>")
            name = toks[1].upper()
            argc = int(toks[2])
            if name.isdigit():
                hid = int(name)
            else:
                if name not in HOST:
                    raise SystemExit(f"{src_path}:{ln}: unknown host '{name}'")
                hid = HOST[name]
            if hid < 0 or hid > 0xFFFF: raise SystemExit(f"{src_path}:{ln}: host id out of range")
            if argc < 0 or argc > 0xFF: raise SystemExit(f"{src_path}:{ln}: argc out of range")
            emit_u16(hid); emit_u8(argc)

        else:
            # opcodes sans opérande -> rien à faire
            pass

    # fixups : rel32 = target_offset - (pos_after_operand)
    for pos, op, lbl in fixups:
        if lbl not in labels:
            raise SystemExit(f"Undefined label '{lbl}'")
        target = labels[lbl]
        here_after = pos + 4
        if op == "ABS32":
            code[pos:pos+4] = bytes((target & 0xFF, (target>>8)&0xFF, (target>>16)&0xFF, (target>>24)&0xFF))
            continue
        rel = target - here_after
        code[pos:pos+4] = bytes((rel & 0xFF, (rel>>8)&0xFF, (rel>>16)&0xFF, (rel>>24)&0xFF))

    # --- Écriture finale du .bc ---
    header = bytearray()
    header += struct.pack("<I", MAGIC)
    header += struct.pack("<B", VERSION)
    header += struct.pack("<B", 0)  # flags
    header += struct.pack("<HHHH", len(int_pool), len(float_pool), len(str_pool), n_globals)
    header += struct.pack("<I", len(code))

    out = bytearray(header)
    for v in int_pool:
        out += struct.pack("<q", int(v))
    for v in float_pool:
        out += struct.pack("<d", float(v))
    for s in str_pool:
        b = s.encode("utf-8")
        out += struct.pack("<I", len(b)) + b
    out += code

    out_dir = os.path.dirname(out_path)
    if out_dir: os.makedirs(out_dir, exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(out)

def parse_args():
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("-o","--output", required=True)
    ap.add_argument("--globals", type=int, default=4)
    ap.add_argument("-v","--verbose", action="store_true")
    return ap.parse_args()

def main():
    args = parse_args()
    assemble(args.input, args.output, args.globals, args.verbose)
    if args.verbose:
        print(f"[bcasm] wrote {args.output}")

if __name__ == "__main__":
    main()
