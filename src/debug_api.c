#include "bcvm_debug.h"

#include "vm_internal.h"  /* internal VM struct + helpers */

#include <string.h>

struct BcDbgRt {
  Bytecode bc;
  Host* host;
  Policy* policy;
  VM* vm;
};

static void dbgval_init(BcDbgVal* v) {
  if (!v) return;
  memset(v, 0, sizeof(*v));
  v->type = BCDBG_NIL;
}

static int value_to_dbg(const Value* in, BcDbgVal* out) {
  if (!out) return -1;
  dbgval_init(out);
  if (!in) return 0;
  switch (in->type) {
    case VAL_NIL:
      out->type = BCDBG_NIL;
      return 0;
    case VAL_BOOL:
      out->type = BCDBG_BOOL;
      out->b = in->as.b ? 1 : 0;
      return 0;
    case VAL_INT:
      out->type = BCDBG_INT;
      out->i = in->as.i;
      return 0;
    case VAL_FLOAT:
      out->type = BCDBG_FLOAT;
      out->f = in->as.f;
      return 0;
    case VAL_STRING: {
      out->type = BCDBG_STRING;
      if (!in->as.s) {
        out->s = NULL;
        out->len = 0;
        return 0;
      }
      size_t n = in->as.s->len;
      char* buf = (char*)malloc(n + 1);
      if (!buf) return -1;
      memcpy(buf, _bc_str_cstr(in->as.s), n);
      buf[n] = '\0';
      out->s = buf;
      out->len = n;
      return 0;
    }
    case VAL_BYTES: {
      out->type = BCDBG_BYTES;
      if (!in->as.by) {
        out->by = NULL;
        out->len = 0;
        return 0;
      }
      size_t n = in->as.by->len;
      uint8_t* buf = (uint8_t*)malloc(n ? n : 1);
      if (!buf) return -1;
      if (n) memcpy(buf, in->as.by->data, n);
      out->by = buf;
      out->len = n;
      return 0;
    }
    default:
      return -1;
  }
}

static int dbg_to_value(const BcDbgVal* in, Value* out) {
  if (!out) return -1;
  if (!in) {
    *out = _bc_make_nil();
    return 0;
  }
  switch (in->type) {
    case BCDBG_NIL:
      *out = _bc_make_nil();
      return 0;
    case BCDBG_BOOL:
      *out = in->b ? _bc_make_bool_true() : _bc_make_bool_false();
      return 0;
    case BCDBG_INT:
      *out = _bc_make_int(in->i);
      return 0;
    case BCDBG_FLOAT:
      *out = _bc_make_float(in->f);
      return 0;
    case BCDBG_STRING: {
      const char* s = in->s ? in->s : "";
      size_t n = in->len;
      if (!in->s) n = 0;
      *out = _bc_make_string(s, n);
      return 0;
    }
    case BCDBG_BYTES: {
      const void* b = in->by;
      size_t n = in->len;
      *out = _bc_make_bytes(b, n);
      return 0;
    }
    default:
      return -1;
  }
}

BCDBG_API void bcdbg_val_free(BcDbgVal* v) {
  if (!v) return;
  if (v->s) free(v->s);
  if (v->by) free(v->by);
  dbgval_init(v);
}

BCDBG_API BcDbgRt* bcdbg_create_from_file(const char* path) {
  if (!path) return NULL;
  BcDbgRt* rt = (BcDbgRt*)calloc(1, sizeof(BcDbgRt));
  if (!rt) return NULL;

  if (!bc_load_file(path, &rt->bc)) {
    free(rt);
    return NULL;
  }
  rt->host = host_create();
  rt->policy = policy_from_env();
  rt->vm = vm_create(&rt->bc, rt->host, rt->policy);
  if (!rt->host || !rt->policy || !rt->vm) {
    bc_free(&rt->bc);
    if (rt->vm) vm_destroy(rt->vm);
    if (rt->host) host_destroy(rt->host);
    if (rt->policy) policy_destroy(rt->policy);
    free(rt);
    return NULL;
  }
  return rt;
}

BCDBG_API void bcdbg_destroy(BcDbgRt* rt) {
  if (!rt) return;
  if (rt->vm) vm_destroy(rt->vm);
  if (rt->host) host_destroy(rt->host);
  if (rt->policy) policy_destroy(rt->policy);
  bc_free(&rt->bc);
  free(rt);
}

BCDBG_API int bcdbg_step(BcDbgRt* rt) {
  if (!rt || !rt->vm) return -1;
  return vm_step_once(rt->vm);
}

BCDBG_API int bcdbg_run(BcDbgRt* rt, int max_steps) {
  if (!rt || !rt->vm) return -1;
  return vm_execute(rt->vm, max_steps);
}

BCDBG_API size_t bcdbg_ip_off(BcDbgRt* rt) {
  if (!rt || !rt->vm || !rt->vm->bc || !rt->vm->bc->code) return 0;
  if (rt->vm->ip < rt->vm->bc->code) return 0;
  return (size_t)(rt->vm->ip - rt->vm->bc->code);
}

BCDBG_API int bcdbg_next_opcode(BcDbgRt* rt) {
  if (!rt || !rt->vm || !rt->vm->ip || !rt->vm->code_end) return -1;
  if (rt->vm->ip >= rt->vm->code_end) return -1;
  return (int)(*rt->vm->ip);
}

BCDBG_API int bcdbg_last_error(BcDbgRt* rt) {
  if (!rt || !rt->vm) return -1;
  return rt->vm->last_error;
}

BCDBG_API int bcdbg_stack_size(BcDbgRt* rt) {
  if (!rt || !rt->vm) return -1;
  return rt->vm->sp;
}

BCDBG_API int bcdbg_stack_peek(BcDbgRt* rt, int idx_from_top, BcDbgVal* out) {
  if (!rt || !rt->vm || !out) return -1;
  Value v;
  if (!vm_peek(rt->vm, idx_from_top, &v)) return -1;
  return value_to_dbg(&v, out);
}

BCDBG_API int bcdbg_hostcall(
  BcDbgRt* rt,
  uint16_t host_id,
  int argc,
  const BcDbgVal* args,
  int* out_nrets,
  BcDbgVal* out_rets,
  int max_rets
) {
  if (!rt || !rt->vm || !rt->host) return -1;
  if (argc < 0 || argc > BCVM_MAX_HOSTCALL_ARGS) return -1;
  if (max_rets < 0) return -1;
  if ((max_rets > 0) && !out_rets) return -1;
  if (out_nrets) *out_nrets = 0;

  VM* vm = rt->vm;
  int old_sp = vm->sp;

  // Push args as the VM would see them (left-to-right)
  for (int i = 0; i < argc; i++) {
    Value v;
    if (dbg_to_value(&args[i], &v) != 0) {
      // rollback
      while (vm->sp > old_sp) {
        Value t; vm_pop(vm, &t); value_free(&t);
      }
      return -1;
    }
    if (!vm_push(vm, v)) {
      value_free(&v);
      while (vm->sp > old_sp) {
        Value t; vm_pop(vm, &t); value_free(&t);
      }
      return -1;
    }
  }

  int rc = host_call(vm->host, vm, host_id, (uint8_t)argc);
  if (rc != 0) {
    // host_call already popped args; it may or may not have pushed returns.
    // Cleanup any extra values pushed by a partial host.
    while (vm->sp > old_sp) {
      Value t; vm_pop(vm, &t); value_free(&t);
    }
    vm->sp = old_sp;
    return -1;
  }

  int nrets = vm->sp - old_sp;
  if (nrets < 0) nrets = 0;
  int to_copy = nrets;
  if (to_copy > max_rets) to_copy = max_rets;

  // Copy returns from bottom to top order (as pushed)
  for (int i = 0; i < to_copy; i++) {
    const Value* v = &vm->stack[old_sp + i];
    if (value_to_dbg(v, &out_rets[i]) != 0) {
      // best-effort cleanup
      for (int j = 0; j < i; j++) bcdbg_val_free(&out_rets[j]);
      // free VM return values
      while (vm->sp > old_sp) {
        Value t; vm_pop(vm, &t); value_free(&t);
      }
      vm->sp = old_sp;
      return -1;
    }
  }

  // Pop/free VM return values to restore stack.
  while (vm->sp > old_sp) {
    Value t; vm_pop(vm, &t); value_free(&t);
  }
  vm->sp = old_sp;

  if (out_nrets) *out_nrets = nrets;
  return 0;
}
