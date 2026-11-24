/* hostcall layer: dynamic FFI (import/call) and dispatch hooks */

#include "host_internal.h"

/* === Dynamic FFI (imports + calls) ===
 *
 * Minimal, dependency-free FFI layer intended for benign plugin/scripting use.
 *
 * Supported in this first iteration:
 *   - dynamic symbol resolution via syslib_open/syslib_sym
 *   - calling conventions handled by the C compiler (Win64 + SysV x86_64)
 *   - arguments: int/bool/nil -> u64, bytes -> pointer to bytes data
 *   - return: u64 (pushed as VAL_INT)
 *
 * Not supported (by design): floats, structs-by-value, varargs, callbacks.
 */

static inline void ffi_clear_os_err(Host* h){
  (void)h;
#ifdef _WIN32
  SetLastError(0);
#else
  errno = 0;
#endif
}

static inline void ffi_capture_os_err(Host* h){
#ifdef _WIN32
  h->ffi_last_err = (uint64_t)GetLastError();
#else
  h->ffi_last_err = (uint64_t)errno;
#endif
}

static inline void ffi_set_err_fallback(Host* h){
  ffi_capture_os_err(h);
  if (h->ffi_last_err == 0) h->ffi_last_err = 1;
}

static int ffi_find_lib(Host* h, const char* name){
  for(int i=0;i<64;i++){
    if(h->ffi_libs[i].in_use && h->ffi_libs[i].name && strcmp(h->ffi_libs[i].name, name)==0)
      return i;
  }
  return -1;
}

static int ffi_open_lib(Host* h, const char* name){
  int idx = ffi_find_lib(h, name);
  if(idx >= 0) return idx;
  for(int i=0;i<64;i++){
    if(!h->ffi_libs[i].in_use){
      void* lh = syslib_open(name);
      if(!lh){ ffi_set_err_fallback(h); return -1; }
      h->ffi_libs[i].in_use = 1;
      h->ffi_libs[i].name = strdup(name);
      h->ffi_libs[i].h = lh;
      h->ffi_last_err = 0;
      return i;
    }
  }
  h->ffi_last_err = 2; /* table full */
  return -1;
}

static int ffi_find_sym(Host* h, int lib_idx, const char* name){
  for(int i=0;i<256;i++){
    if(h->ffi_syms[i].in_use && h->ffi_syms[i].lib_idx == (uint8_t)lib_idx && h->ffi_syms[i].name && strcmp(h->ffi_syms[i].name,name)==0)
      return i;
  }
  return -1;
}

static int ffi_resolve_sym(Host* h, int lib_idx, const char* name){
  int sidx = ffi_find_sym(h, lib_idx, name);
  if(sidx >= 0) return sidx;
  if(lib_idx < 0 || lib_idx >= 64 || !h->ffi_libs[lib_idx].in_use) { h->ffi_last_err = 3; return -1; }
  void* addr = syslib_sym(h->ffi_libs[lib_idx].h, name);
  if(!addr){ ffi_set_err_fallback(h); return -1; }
  for(int i=0;i<256;i++){
    if(!h->ffi_syms[i].in_use){
      h->ffi_syms[i].in_use = 1;
      h->ffi_syms[i].lib_idx = (uint8_t)lib_idx;
      h->ffi_syms[i].name = strdup(name);
      h->ffi_syms[i].addr = addr;
      h->ffi_last_err = 0;
      return i;
    }
  }
  h->ffi_last_err = 4; /* table full */
  return -1;
}

int host_ffi_import(struct VM* vm, int argc, Value* args){
  if (!vm->policy || !vm->policy->allow_ffi) return -1;
#if UINTPTR_MAX != 0xFFFFFFFFFFFFFFFFull
  /* This minimal FFI implementation is only supported on 64-bit builds.
     (32-bit calling conventions/widths are not handled here.) */
  if (vm->host) vm->host->ffi_last_err = 5;
  return -1;
#endif
  const char* lib=NULL; const char* sym=NULL;
  if(hargs(argc,args,"ss",&lib,NULL,&sym,NULL)!=0) return -1;
  Host* h = vm->host;
  if(!h) return -1;
  h->ffi_last_err = 0;
  int lidx = ffi_open_lib(h, lib);
  if(lidx < 0) return -1;
  int sidx = ffi_resolve_sym(h, lidx, sym);
  if(sidx < 0) return -1;
  return push_val(vm, _bc_make_int((int64_t)(sidx+1)));
}

/* === FFI dispatch hooks === */

/* Called from vm_ret_frame when a hook frame returns. Deliberately tolerant:
   an ignored slot id (removed hook) must never break the frame return. */
void host_hook_depth_leave(Host* h, int slot){
  if (!h || slot < 0 || slot >= BCVM_MAX_HOOKS) return;
  if (h->hooks[slot].depth > 0) h->hooks[slot].depth--;
}

static HookEnt* hook_find_by_sidx(Host* h, int sidx){
  for (int i = 0; i < BCVM_MAX_HOOKS; i++){
    if (h->hooks[i].in_use && h->hooks[i].sidx == sidx) return &h->hooks[i];
  }
  return NULL;
}

int host_hook_install(struct VM* vm, int argc, Value* args){
  if (!vm->policy || !vm->policy->allow_ffi) return -1;
  Host* h = vm->host;
  if (!h) return -1;
  int64_t sym_h = 0, proc_id = 0;
  if (hargs(argc, args, "ii", &sym_h, &proc_id) != 0)
    return -1;
  if (proc_id < 0 || proc_id > 65535) return -1;
  int sidx = (int)sym_h - 1;
  if (sidx < 0 || sidx >= 256 || !h->ffi_syms[sidx].in_use || !h->ffi_syms[sidx].addr) return -1;
  if (!find_proc(vm, (uint16_t)proc_id)) return -1;
  if (hook_find_by_sidx(h, sidx)) return -1; /* already hooked */

  HookEnt* hk = NULL;
  for (int i = 0; i < BCVM_MAX_HOOKS; i++){
    if (!h->hooks[i].in_use){ hk = &h->hooks[i]; break; }
  }
  if (!hk) return -1; /* table full */

  /* Register a __orig.<name> alias so the hook proc can call the real
     function through plain ffi.call. ffi_resolve_sym finds table entries
     before dlsym, so the alias resolves to the ORIGINAL address even while
     the symbol is hooked. */
  char orig_name[256];
  int n = snprintf(orig_name, sizeof(orig_name), "__orig.%s", h->ffi_syms[sidx].name ? h->ffi_syms[sidx].name : "?");
  orig_name[sizeof(orig_name)-1] = '\0';
  (void)n;
  int osidx = ffi_find_sym(h, h->ffi_syms[sidx].lib_idx, orig_name);
  if (osidx < 0){
    /* not yet aliased: create the table entry now (before hooking) */
    FfiSymEnt* os = NULL;
    for (int i = 0; i < 256; i++){
      if (!h->ffi_syms[i].in_use){ os = &h->ffi_syms[i]; break; }
    }
    if (!os) return -1;
    os->in_use = 1;
    os->lib_idx = h->ffi_syms[sidx].lib_idx;
    os->name = strdup(orig_name);
    os->addr = h->ffi_syms[sidx].addr;
    if (!os->name){ os->in_use = 0; return -1; }
  }

  hk->in_use = 1;
  hk->depth = 0;
  hk->sidx = sidx;
  hk->proc_id = (int)proc_id;
  hk->name = h->ffi_syms[sidx].name; /* borrowed display name (ffi table owns it) */
  return push_val(vm, _bc_make_int((int64_t)((int)(hk - h->hooks) + 1)));
}

int host_hook_remove(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  if (!h) return -1;
  if (argc != 1 || args[0].type != VAL_INT) return -1;
  int64_t hid = 0;
  if (expect_int(&args[0], &hid) != 0) return -1;
  int slot = (int)hid - 1;
  if (slot < 0 || slot >= BCVM_MAX_HOOKS) return push_val(vm, _bc_make_int(0));
  HookEnt* hk = &h->hooks[slot];
  if (!hk->in_use) return push_val(vm, _bc_make_int(0));
  hk->in_use = 0;
  hk->depth = 0;
  hk->sidx = -1;
  hk->proc_id = -1;
  hk->name = NULL; /* borrowed, ffi table owns it */
  return push_val(vm, _bc_make_int(1));
}

/* If this ffi.call target is hooked, redirect the call to the hook proc:
   push copies of the call args, open a hook frame and jump to the proc.
   The proc's return value is delivered by the frame-return path (one value,
   hostcall convention). Fails soft: any precondition miss falls through to
   the native call (depth guard, missing proc, arity mismatch, no frame). */
static int hook_try_dispatch(struct VM* vm, Host* h, int sidx, int n, Value* ffi_args){
  HookEnt* hk = hook_find_by_sidx(h, sidx);
  if (!hk || hk->depth > 0) return 0;
  struct ProcEnt* pe = find_proc(vm, (uint16_t)hk->proc_id);
  if (!pe || pe->argc != n) return 0;
  if (vm->fp >= BCVM_MAX_FRAMES) return 0;

  /* need n stack slots below the cap */
  if (n > 0 && vm->sp + n > BCVM_MAX_STACK) return 0;

  int pushed = 0;
  for (int i = 0; i < n; i++){
    Value c;
    if (!value_copy(&c, &ffi_args[i + 1])){
      for (int j = 0; j < pushed; j++) value_free(&vm->stack[--vm->sp]);
      return 0;
    }
    if (!vm_push(vm, c)){
      value_free(&c);
      for (int j = 0; j < pushed; j++) value_free(&vm->stack[--vm->sp]);
      return 0;
    }
    pushed++;
  }

  struct CallFrame* fr = &vm->frames[vm->fp++];
  fr->proc_id = (uint16_t)hk->proc_id;
  fr->argc = (uint8_t)n;
  fr->ret_off = (uint32_t)(vm->ip - vm->bc->code);
  fr->base_sp = vm->sp - n;
  fr->caller_bc = vm->bc;
  fr->discard_ret = 0;
  fr->hook_ret = 1;
  fr->hook_slot = (uint8_t)(hk - h->hooks) + 1;

  hk->depth++;
  if (pe->bc) vm_set_module(vm, pe->bc);
  vm->ip = vm->bc->code + pe->addr;
  return 1;
}

int host_ffi_call(struct VM* vm, int argc, Value* args){
  if (!vm->policy || !vm->policy->allow_ffi) return -1;
#if UINTPTR_MAX != 0xFFFFFFFFFFFFFFFFull
  if (vm->host) vm->host->ffi_last_err = 5;
  return -1;
#endif
  if(argc < 1) return -1;
  int64_t hnd=0; if(expect_int(&args[0],&hnd)!=0) return -1;
  int sidx = (int)hnd - 1;
  Host* h = vm->host;
  if(!h || sidx < 0 || sidx >= 256 || !h->ffi_syms[sidx].in_use || !h->ffi_syms[sidx].addr) return -1;
  int n = argc - 1;
  if(n > BCVM_FFI_MAX_ARGS) return -1;
  /* Dispatch hook: if this symbol is hooked, jump to the bytecode proc and
     let its return value become the ffi.call result (1 value, hostcall
     convention). Falls through to the native call on any precondition. */
  if (hook_try_dispatch(vm, h, sidx, n, args) != 0) return 0;
  uint64_t argv[BCVM_FFI_MAX_ARGS] = {0};
  for(int i=0;i<n;i++){
    Value* v = &args[i+1];
    if(v->type == VAL_INT) argv[i] = (uint64_t)(uint64_t)v->as.i;
    else if(v->type == VAL_BOOL) argv[i] = v->as.b ? 1u : 0u;
    else if(v->type == VAL_NIL) argv[i] = 0;
    else if(v->type == VAL_BYTES && v->as.by) argv[i] = (uint64_t)(uintptr_t)_bc_bytes_data(v->as.by);
    else return -1;
  }
  h->ffi_last_err = 0;
  ffi_clear_os_err(h);
  uint64_t r = 0;
  if (sys_ffi_call_guarded(h->ffi_syms[sidx].addr, argv, n, &r) != 0){
    /* The native call faulted (e.g. wrong signature or bad pointer) but the
       VM survived. Report it as ffi error 6 and return nil to the caller. */
    h->ffi_last_err = 6;
    return push_val(vm, _bc_make_nil());
  }
  ffi_capture_os_err(h);
  return push_val(vm, _bc_make_int((int64_t)r));
}

int host_ffi_set_addr(struct VM* vm, int argc, Value* args){
  /* FFI_SET_ADDR(handle, addr): retarget an imported symbol to call
     ADDR instead of its resolved address. This is the single primitive that
     unblocks indirect calls (COM vtables, function-pointer tables) from
     bytecode: import any symbol (gets you a usable handle), then point it
     at the raw function address you read out of a vtable.

     Guards: same policy as ffi.call, handle must be live, addr nonzero.
     The retarget survives until the symbol table entry is reused. */
  if (!vm->policy || !vm->policy->allow_ffi) return -1;
  if(argc != 2) return -1;
  int64_t hnd=0, addr=0;
  if(expect_int(&args[0],&hnd)!=0) return -1;
  if(expect_int(&args[1],&addr)!=0) return -1;
  int sidx = (int)hnd - 1;
  Host* h = vm->host;
  if(!h || sidx < 0 || sidx >= 256 || !h->ffi_syms[sidx].in_use) return -1;
  if ((uint64_t)addr == 0){ h->ffi_last_err = 6; return push_val(vm, _bc_make_int(0)); }
  h->ffi_syms[sidx].addr = (void*)(uintptr_t)addr;
  return push_val(vm, _bc_make_int(1));
}

int host_ffi_call_addr(struct VM* vm, int argc, Value* args){
  /* FFI_CALL_ADDR(addr, a0, a1, ...): call a RAW native address with the same
     guarded dispatch as ffi.call but WITHOUT any symbol-table entry. This is
     the safe primitive for vtable/indirect calls: ffi.set_addr retargets a
     persistent shared symbol entry (import + set_addr poisons that name for
     every future job resolved against the same lib in this process), while
     call_addr touches no entry at all._args[0] is the address; up to
     BCVM_FFI_MAX_ARGS-1 call arguments follow. int/bool/nil/bytesmarshalled
     exactly like ffi.call. */
  if (!vm->policy || !vm->policy->allow_ffi) return -1;
#if UINTPTR_MAX != 0xFFFFFFFFFFFFFFFFull
  if (vm->host) vm->host->ffi_last_err = 5;
  return -1;
#endif
  if(argc < 1) return -1;
  int64_t addr=0;
  if(expect_int(&args[0],&addr)!=0) return -1;
  if ((uint64_t)addr == 0){ vm->host->ffi_last_err = 6; return push_val(vm, _bc_make_nil()); }
  Host* h = vm->host;
  if(!h) return -1;
  int n = argc - 1;
  if(n > BCVM_FFI_MAX_ARGS) return -1;
  uint64_t argv[BCVM_FFI_MAX_ARGS] = {0};
  for(int i=0;i<n;i++){
    Value* v = &args[i+1];
    if(v->type == VAL_INT) argv[i] = (uint64_t)(uint64_t)v->as.i;
    else if(v->type == VAL_BOOL) argv[i] = v->as.b ? 1u : 0u;
    else if(v->type == VAL_NIL) argv[i] = 0;
    else if(v->type == VAL_BYTES && v->as.by) argv[i] = (uint64_t)(uintptr_t)_bc_bytes_data(v->as.by);
    else return -1;
  }
  h->ffi_last_err = 0;
  ffi_clear_os_err(h);
  uint64_t r = 0;
  if (sys_ffi_call_guarded((void*)(uintptr_t)addr, argv, n, &r) != 0){
    h->ffi_last_err = 6;
    return push_val(vm, _bc_make_nil());
  }
  ffi_capture_os_err(h);
  return push_val(vm, _bc_make_int((int64_t)r));
}

int host_ffi_last_err(struct VM* vm, int argc, Value* args){
  (void)args;
  if(argc!=0) return -1;
  Host* h = vm->host;
  if(!h) return -1;
  return push_val(vm, _bc_make_int((int64_t)h->ffi_last_err));
}

int host_ffi_clear_err(struct VM* vm, int argc, Value* args){
  (void)args;
  if(argc!=0) return -1;
  Host* h = vm->host;
  if(!h) return -1;
  h->ffi_last_err = 0;
  ffi_clear_os_err(h);
  return push_val(vm, _bc_make_int(0));
}

int host_ffi_close_lib(struct VM* vm, int argc, Value* args){
  if (!vm->policy || !vm->policy->allow_ffi) return -1;
  const char* lib=NULL; if(hargs(argc,args,"s",&lib,NULL)!=0) return -1;
  Host* h = vm->host;
  if(!h) return -1;
  int idx = ffi_find_lib(h, lib);
  if(idx < 0) return push_val(vm, _bc_make_int(0));
  /* drop dispatch hooks that target symbols of this library first: their
     display names are borrowed from the ffi symbol table */
  for (int i = 0; i < BCVM_MAX_HOOKS; i++){
    if (h->hooks[i].in_use &&
        h->ffi_syms[h->hooks[i].sidx].lib_idx == (uint8_t)idx){
      h->hooks[i].in_use = 0; h->hooks[i].depth = 0; h->hooks[i].sidx = -1;
      h->hooks[i].proc_id = -1; h->hooks[i].name = NULL;
    }
  }
  /* invalidate symbols */
  for(int i=0;i<256;i++){
    if(h->ffi_syms[i].in_use && h->ffi_syms[i].lib_idx == (uint8_t)idx){
      h->ffi_syms[i].in_use = 0;
      if(h->ffi_syms[i].name) free(h->ffi_syms[i].name);
      memset(&h->ffi_syms[i],0,sizeof(h->ffi_syms[i]));
    }
  }
  syslib_close(h->ffi_libs[idx].h);
  if(h->ffi_libs[idx].name) free(h->ffi_libs[idx].name);
  memset(&h->ffi_libs[idx],0,sizeof(h->ffi_libs[idx]));
  h->ffi_last_err = 0;
  return push_val(vm, _bc_make_int(1));
}
