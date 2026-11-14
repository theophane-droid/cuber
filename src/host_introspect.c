/* hostcall layer: VM introspection and checkpoints */

#include "host_internal.h"

/* ===== VM introspection (long-run audit view) ===== */

/* Growing text buffer used to build the introspection reports. */
typedef struct IbBuf { char* p; size_t len; size_t cap; int oom; } IbBuf;

static void ib_put(IbBuf* b, size_t need) {
  if (b->oom) return;
  size_t nlen = b->len + need + 64;
  if (nlen > 65536) { b->oom = 1; return; } /* hard report cap */
  if (nlen > b->cap) {
    size_t ncap = b->cap ? b->cap * 2 : 512;
    while (ncap < nlen) ncap *= 2;
    char* np = (char*)realloc(b->p, ncap);
    if (!np) { b->oom = 1; return; }
    b->p = np; b->cap = ncap;
  }
}

static void ib_str(IbBuf* b, const char* s) {
  size_t l = strlen(s);
  ib_put(b, l);
  if (b->oom) return;
  memcpy(b->p + b->len, s, l);
  b->len += l;
}

static void ib_line(IbBuf* b, const char* fmt, ...) {
  char tmp[128];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if ((size_t)n >= sizeof(tmp)) n = sizeof(tmp) - 1;
  ib_str(b, tmp);
}

static void ib_fourcc(IbBuf* b, uint32_t v) {
  char t[5];
  t[0] = (char)((v >> 24) & 0xFF); t[1] = (char)((v >> 16) & 0xFF);
  t[2] = (char)((v >> 8) & 0xFF);  t[3] = (char)(v & 0xFF);
  t[4] = 0;
  ib_str(b, t);
}

static void ib_finish(struct VM* vm, IbBuf* b) {
  if (b->oom) {
    free(b->p);
    push_val(vm, _bc_make_string("introspect: report too large\n", 30));
    return;
  }
  if (!b->p) { /* empty report (e.g. no entries in the requested scope) */
    push_val(vm, _bc_make_string("", 0));
    return;
  }
  Value v = _bc_make_string(b->p, b->len);
  free(b->p);
  push_val(vm, v);
}

/* counts of in_use slots, shared by the stat line */
static size_t ib_count_socks(Host* h) {
  size_t n = 0;
  for (int i = 0; i < BCVM_MAX_SOCKETS; i++)
    if (h->sockets[i].in_use) n++;
  return n;
}

int host_vm_introspect(struct VM* vm, int argc, struct Value* args) {
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  int what = (int)args[0].as.i;
  Host* h = vm->host;
  IbBuf b = {0};

  if (what == 0) { /* one-line state summary */
    int pu = 0, pt = 0;
    for (int i = 0; i < BCVM_MAX_PROCS; i++) {
      if (vm->procs[i].used == 1) pu++;
      else if (vm->procs[i].used == 2) pt++;
    }
    int mu = 0;
    size_t mb = 0;
    for (int i = 0; i < BCVM_MAX_MEM_HANDLES; i++)
      if (h->mem[i].in_use) { mu++; mb += h->mem[i].len; }
    int fsyms = 0;
    for (int i = 0; i < 256; i++) if (h->ffi_syms[i].in_use) fsyms++;
    int cfgn = 0;
    for (struct CfgEnt* e = vm->cfg_head; e; e = e->next) cfgn++;
    int hkn = 0;
    for (int i = 0; i < BCVM_MAX_HOOKS; i++) if (h->hooks[i].in_use) hkn++;
    ib_line(&b, "vm: stack=%d/%d frames=%d/%d procs=%d/%d tombstones=%d\n",
            vm->sp, BCVM_MAX_STACK, vm->fp, BCVM_MAX_FRAMES, pu,
            BCVM_MAX_PROCS, pt);
    ib_line(&b, "vm: mem_handles=%d mem_bytes=%zu mem_scope=%d sockets=%d/%d\n",
            mu, mb, h->mem_scope, (int)ib_count_socks(h), BCVM_MAX_SOCKETS);
    ib_line(&b, "vm: ffi_symbols=%d/256 hooks=%d config_entries=%d last_error=%d\n",
            fsyms, hkn, cfgn, vm->last_error);
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 1) { /* loaded procedures */
    for (int i = 0; i < BCVM_MAX_PROCS; i++) {
      struct ProcEnt* e = &vm->procs[i];
      if (e->used != 1) continue;
      const Bytecode* mb_bc = e->bc ? e->bc : vm->bc;
      const char* nm = "(unnamed)";
      char nbuf[64];
      if (mb_bc && e->name_str != 0xFFFF && e->name_str < mb_bc->n_strings &&
          mb_bc->str_pool && mb_bc->str_pool[e->name_str]) {
        BcString* ns = mb_bc->str_pool[e->name_str];
        size_t l = _bc_str_len(ns);
        if (l >= sizeof(nbuf)) l = sizeof(nbuf) - 1;
        memcpy(nbuf, _bc_str_cstr(ns), l);
        nbuf[l] = '\0';
        nm = nbuf;
      }
      ib_line(&b, "proc %u argc=%u", e->id, e->argc);
      ib_line(&b, " name=%s", nm);
      ib_line(&b, " addr=%u", e->addr);
      ib_str(&b, e->bc && e->bc != vm->bc ? " module" : "");
      ib_str(&b, e->owned_bc ? " imported" : "");
      ib_str(&b, "\n");
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 2) { /* managed memory blocks */
    for (int i = 0; i < BCVM_MAX_MEM_HANDLES; i++) {
      MemHandleEnt* e = &h->mem[i];
      if (!e->in_use) continue;
      ib_line(&b, "mem %d off=%zu len=%zu persist=%d scope=%d\n",
              i, e->off, e->len, e->persistent, e->scope);
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 3) { /* sockets */
    for (int i = 0; i < BCVM_MAX_SOCKETS; i++) {
      if (!h->sockets[i].in_use) continue;
      ib_line(&b, "sock %d fd=%d open\n", i, (int)h->sockets[i].s);
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 4) { /* config store entries */
    for (struct CfgEnt* e = vm->cfg_head; e; e = e->next) {
      ib_str(&b, "cfg ");
      ib_fourcc(&b, e->cat);
      ib_str(&b, ".");
      ib_fourcc(&b, e->key);
      if (e->val.type == VAL_INT)
        ib_line(&b, " i=%lld\n", (long long)e->val.as.i);
      else if (e->val.type == VAL_STRING)
        ib_line(&b, " s len=%zu\n", _bc_str_len(e->val.as.s));
      else if (e->val.type == VAL_BYTES)
        ib_line(&b, " b len=%zu\n", _bc_bytes_len(e->val.as.by));
      else
        ib_str(&b, " nil\n");
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 5) { /* non-nil globals, with a short preview */
    for (int i = 0; i < BCVM_MAX_GLOBALS; i++) {
      Value* g = &vm->globals[i];
      if (g->type == VAL_NIL) continue;
      if (g->type == VAL_INT) {
        ib_line(&b, "glb %d i=%lld\n", i, (long long)g->as.i);
      } else if (g->type == VAL_STRING) {
        size_t l = _bc_str_len(g->as.s);
        char tmp[40];
        size_t pv = l < 24 ? l : 24;
        memcpy(tmp, _bc_str_cstr(g->as.s), pv);
        tmp[pv] = 0;
        ib_line(&b, "glb %d s len=%zu \"", i, l);
        ib_str(&b, tmp);
        ib_str(&b, l > 24 ? "...\"\n" : "\"\n");
      } else if (g->type == VAL_BYTES) {
        ib_line(&b, "glb %d b len=%zu\n", i, _bc_bytes_len(g->as.by));
      } else if (g->type == VAL_BOOL) {
        ib_line(&b, "glb %d bool=%d\n", i, g->as.b);
      } else {
        ib_line(&b, "glb %d float=%g\n", i, g->as.f);
      }
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 6) { /* resolved FFI symbols */
    for (int i = 0; i < 256; i++) {
      FfiSymEnt* s = &h->ffi_syms[i];
      if (!s->in_use) continue;
      const char* lib = (s->lib_idx < 64 && h->ffi_libs[s->lib_idx].in_use)
                            ? h->ffi_libs[s->lib_idx].name : "?";
      ib_line(&b, "ffi %d %s:%s\n", i, lib, s->name ? s->name : "?");
    }
    ib_finish(vm, &b);
    return 0;
  }
  if (what == 7) { /* installed FFI dispatch hooks */
    for (int i = 0; i < BCVM_MAX_HOOKS; i++) {
      HookEnt* k = &h->hooks[i];
      if (!k->in_use) continue;
      const char* lib = (k->sidx >= 0 && k->sidx < 256 &&
                         h->ffi_syms[k->sidx].in_use &&
                         h->ffi_syms[k->sidx].lib_idx < 64 &&
                         h->ffi_libs[h->ffi_syms[k->sidx].lib_idx].in_use)
                            ? h->ffi_libs[h->ffi_syms[k->sidx].lib_idx].name : "?";
      ib_line(&b, "hook %d %s:%s -> proc %u depth=%d\n", i + 1, lib,
              k->name ? k->name : "?", (unsigned)k->proc_id, k->depth);
    }
    ib_finish(vm, &b);
    return 0;
  }
  return -1;
}

/* ===== VM checkpoints ===== */

int host_vm_ckpt_push(struct VM *vm, int argc, struct Value *args) {
  uint8_t flags = 0; /* 0 => ALL */
  if (argc > 1) return -1;
  if (argc == 1) {
    if (args[0].type == VAL_INT) {
      flags = (uint8_t)(args[0].as.i & 0xFF);
    } else if (args[0].type == VAL_BOOL) {
      flags = args[0].as.b ? 0 : 0; /* bool doesn't make sense; treat as ALL */
    } else if (args[0].type == VAL_NIL) {
      flags = 0;
    } else {
      set_error(vm, BCERR_TYPE);
      if (vm->sp >= BCVM_MAX_STACK) return -1;
      vm->stack[vm->sp++] = _bc_make_int(0);
      return 0;
    }
  }

  uint32_t id = vm_ckpt_push(vm, flags);
  if (vm->sp >= BCVM_MAX_STACK) return -1;
  vm->stack[vm->sp++] = _bc_make_int((int64_t)id);
  return 0;
}

int host_vm_ckpt_commit(struct VM *vm, int argc, struct Value *args) {
  if (argc > 1) return -1;
  uint32_t id = 0;
  if (argc == 1) {
    if (args[0].type == VAL_INT) id = (uint32_t)args[0].as.i;
    else if (args[0].type == VAL_NIL) id = 0;
    else { set_error(vm, BCERR_TYPE); id = 0xFFFFFFFFu; }
  }
  int rc = 0;
  if (id == 0xFFFFFFFFu) rc = -1; else rc = vm_ckpt_commit(vm, id);
  int err = (rc == 0) ? 0 : (vm->last_error ? vm->last_error : BCERR_HOSTCALL);
  if (vm->sp >= BCVM_MAX_STACK) return -1;
  vm->stack[vm->sp++] = _bc_make_int((int64_t)err);
  return 0;
}

int host_vm_ckpt_rollback(struct VM *vm, int argc, struct Value *args) {
  if (argc > 1) return -1;
  uint32_t id = 0;
  if (argc == 1) {
    if (args[0].type == VAL_INT) id = (uint32_t)args[0].as.i;
    else if (args[0].type == VAL_NIL) id = 0;
    else { set_error(vm, BCERR_TYPE); id = 0xFFFFFFFFu; }
  }
  int rc = 0;
  if (id == 0xFFFFFFFFu) rc = -1; else rc = vm_ckpt_rollback(vm, id);
  int err = (rc == 0) ? 0 : (vm->last_error ? vm->last_error : BCERR_HOSTCALL);
  if (vm->sp >= BCVM_MAX_STACK) return -1;
  vm->stack[vm->sp++] = _bc_make_int((int64_t)err);
  return 0;
}
