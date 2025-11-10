#include "host_ffi.h"
#include "vm_internal.h"   /* push_val, VM internals */
#include "bcvm.h"          /* Value, BcString, VAL_* types */

#include "ffi_types.h"
#include "ffi_arena.h"
#include "syslib.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ffi.h>
#include <stdio.h>

#ifndef BCVM_FFI_ARENA_SIZE
#define BCVM_FFI_ARENA_SIZE 65536
#endif

/* ==== Protos des constructeurs/strings fournis par value.c ==== */
Value _bc_make_nil(void);
Value _bc_make_int(int64_t i);
Value _bc_make_float(double f);
Value _bc_make_string(const char* s, size_t len);
size_t _bc_str_len(const BcString* s);
const char* _bc_str_cstr(const BcString* s);

/* ---- petits helpers VM ---- */
static int is_str(Value* v){ return v->type==VAL_STRING; }
static int is_int(Value* v){ return v->type==VAL_INT; }
static const char* as_cstr(Value* v){ return _bc_str_cstr(v->as.s); }
static int64_t as_i64(Value* v){ return v->as.i; }

/* ---- tables lib/func ---- */
#define MAX_LIBS 32
static void* g_libs[MAX_LIBS];

static int lib_store(void* h){
  for (int i=1;i<MAX_LIBS;i++){
    if (!g_libs[i]){ g_libs[i]=h; return i; }
  }
  return 0;
}

/* ---- signature builder simple (process-global) ---- */
#define MAX_PARAMS 32
static int g_abi = FFI_ABI_DEFAULT;
static int g_params[MAX_PARAMS], g_nparams=0, g_ret=0;

/* ---- arène ---- */
static uint8_t g_arena_buf[BCVM_FFI_ARENA_SIZE];
static FfiArena g_arena;

static void* aalloc(size_t n, size_t al){ return arena_alloc(&g_arena, n, al?al:1); }

/* ---- init types libffi (lazy) ---- */
static int s_types_inited = 0;
static void ensure_types_init(void){
  if (!s_types_inited){
    ffi_types_init();
    s_types_inited = 1;
  }
}

/* ---- map ABI ---- */
static ffi_abi map_abi(int abi) {
#if defined(_WIN64)
    /* Ancien code compatibilité (FFI_ABI_WIN64 supprimé depuis libffi 3.3) */
    (void)abi;
    return FFI_DEFAULT_ABI;
#elif defined(_WIN32)
    /* Sous Windows 32 bits, la convention par défaut est MS CDECL */
    return FFI_MS_CDECL;
#else
    /* Sous POSIX (Linux/macOS), c’est SYSV */
    return FFI_DEFAULT_ABI;
#endif
}

/* ---- marshalling IN (VM -> C) ---- */
static void* marshal_arg(Value* vin, FfiType* t){
  if (!t) return NULL;

  /* Structs : on passe toujours PAR POINTEUR */
  if (t->is_struct){
    void** slot = (void**)aalloc(sizeof(void*), _Alignof(void*));
    if (!slot) return NULL;
    *slot = (void*)(uintptr_t)as_i64(vin);
    return slot;
  }

  switch(t->kind){
    case FFI_KIND_CSTR:{
      const char* s = is_str(vin)? as_cstr(vin) : "";
      size_t L = strlen(s);
      char* dup = (char*)aalloc(L+1,1);
      if (!dup) return NULL;
      memcpy(dup, s, L+1);
      char** slot = (char**)aalloc(sizeof(char*), _Alignof(char*));
      if (!slot) return NULL;
      *slot = dup;
      return slot;
    }
    case FFI_KIND_WSTR:{
      const char* s = is_str(vin)? as_cstr(vin) : "";
      size_t nb=0; wchar_t* w = utf8_to_utf16le(s, &nb, aalloc);
      void** slot = (void**)aalloc(sizeof(void*), _Alignof(void*));
      if (!slot) return NULL;
      *slot = w;
      return slot;
    }
    case FFI_KIND_PTR:{
      void** slot = (void**)aalloc(sizeof(void*), _Alignof(void*));
      if (!slot) return NULL;
      *slot = (void*)(uintptr_t)as_i64(vin);
      return slot;
    }
    case FFI_KIND_I8: case FFI_KIND_U8:{
      int8_t* p=(int8_t*)aalloc(1,1); if (!p) return NULL; *p=(int8_t)as_i64(vin); return p;
    }
    case FFI_KIND_I16: case FFI_KIND_U16:{
      int16_t* p=(int16_t*)aalloc(2,2); if (!p) return NULL; *p=(int16_t)as_i64(vin); return p;
    }
    case FFI_KIND_I32: case FFI_KIND_U32:{
      int32_t* p=(int32_t*)aalloc(4,4); if (!p) return NULL; *p=(int32_t)as_i64(vin); return p;
    }
    case FFI_KIND_I64: case FFI_KIND_U64:{
      int64_t* p=(int64_t*)aalloc(8,8); if (!p) return NULL; *p=(int64_t)as_i64(vin); return p;
    }
    case FFI_KIND_F32:{
      float* p=(float*)aalloc(4,4); if (!p) return NULL;
      *p = (vin->type==VAL_FLOAT) ? (float)vin->as.f : (float)as_i64(vin);
      return p;
    }
    case FFI_KIND_F64:{
      double* p=(double*)aalloc(8,8); if (!p) return NULL;
      *p = (vin->type==VAL_FLOAT) ? vin->as.f : (double)as_i64(vin);
      return p;
    }
    default: return NULL;
  }
}

/* ---- marshalling OUT (retour) ---- */
static int push_ret(VM* vm, void* pret, FfiType* rt){
  if (!rt){ /* void */ return push_val(vm, _bc_make_nil()); }

  if (rt->is_struct){
    /* Convention choisie: struct renvoyée par POINTEUR => on pousse le ptr */
    int64_t ptr = (int64_t)(uintptr_t)(*(void**)pret);
    return push_val(vm, _bc_make_int(ptr));
  }

  switch(rt->kind){
    case FFI_KIND_CSTR:{
      const char* s = *(const char**)pret;
      if (!s) s="";
      Value v = _bc_make_string(s, strlen(s));
      return push_val(vm, v);
    }
    case FFI_KIND_WSTR:{
      const uint16_t* w = *(const uint16_t**)pret;
      size_t n=0; char* u8 = utf16le_to_utf8(w, &n, aalloc);
      Value v = _bc_make_string(u8?u8:"", u8?n:0);
      return push_val(vm, v);
    }
    case FFI_KIND_PTR:{
      int64_t ptr = (int64_t)(uintptr_t)(*(void**)pret);
      return push_val(vm, _bc_make_int(ptr));
    }
    case FFI_KIND_I8:  case FFI_KIND_U8:  return push_val(vm,_bc_make_int(*(int8_t*)pret));
    case FFI_KIND_I16: case FFI_KIND_U16: return push_val(vm,_bc_make_int(*(int16_t*)pret));
    case FFI_KIND_I32: case FFI_KIND_U32: return push_val(vm,_bc_make_int(*(int32_t*)pret));
    case FFI_KIND_I64: case FFI_KIND_U64: return push_val(vm,_bc_make_int(*(int64_t*)pret));
    case FFI_KIND_F32:                    return push_val(vm,_bc_make_float(*(float*)pret));
    case FFI_KIND_F64:                    return push_val(vm,_bc_make_float(*(double*)pret));
    default: return -1;
  }
}

/* ---- helpers pointeurs ---- */
static int ptr_alloc(VM* vm, int64_t sz){
  void* p = malloc((size_t)sz);
  if (!p) return -1;
  return push_val(vm, _bc_make_int((int64_t)(uintptr_t)p));
}
static int ptr_free(int64_t p){
  if (!p) return -1;
  free((void*)(uintptr_t)p);
  return 0;
}

/* ---- handler principal ---- */
int host_ffi_handle(struct VM* vm, uint16_t id, int argc, struct Value* args){
  ensure_types_init();
  arena_init(&g_arena, g_arena_buf, sizeof(g_arena_buf));

  switch(id){
    case HOST_FFI_LIB_OPEN:{
      if (argc!=1 || !is_str(&args[0])) return -1;
      void* h = syslib_open(as_cstr(&args[0]));
      int slot = h? lib_store(h):0;
    Value v = _bc_make_int(slot);
      return push_val(vm, v);
    }
    case HOST_FFI_LIB_SYM:{
      if (argc!=2 || !is_int(&args[0]) || !is_str(&args[1])) return -1;
      int h = (int)as_i64(&args[0]);
      if (h<=0 || h>=MAX_LIBS || !g_libs[h]) return -1;
      void* f = syslib_sym(g_libs[h], as_cstr(&args[1]));
      return push_val(vm, _bc_make_int((int64_t)(uintptr_t)f));
    }
    case HOST_FFI_LIB_CLOSE:{
      if (argc!=1 || !is_int(&args[0])) return -1;
      int h = (int)as_i64(&args[0]);
      if (h<=0 || h>=MAX_LIBS || !g_libs[h]) return push_val(vm,_bc_make_int(-1));
      int rc = syslib_close(g_libs[h]); g_libs[h]=NULL;
      return push_val(vm,_bc_make_int(rc));
    }

    /* --- signature --- */
    case HOST_FFI_SIG_BEGIN:{
      if (argc!=1 || !is_int(&args[0])) return -1;
      g_abi = (int)as_i64(&args[0]);
      g_nparams=0; g_ret=0;
      return 0;
    }
    case HOST_FFI_SIG_PARAM:{
      if (argc!=1 || !is_int(&args[0])) return -1;
      if (g_nparams>=MAX_PARAMS) return -1;
      g_params[g_nparams++] = (int)as_i64(&args[0]);
      return 0;
    }
    case HOST_FFI_SIG_RET:{
      if (argc!=1 || !is_int(&args[0])) return -1;
      g_ret = (int)as_i64(&args[0]);
      return 0;
    }
    case HOST_FFI_SIG_CLEAR:{
      g_nparams=0; g_ret=0; return 0;
    }

    /* --- buffers strings --- */
    case HOST_FFI_MAKE_CSTR:{
      if (argc!=1 || !is_str(&args[0])) return -1;
      const char* s = as_cstr(&args[0]);
      size_t L = strlen(s);
      char* dup = (char*)aalloc(L+1,1);
      if (!dup) return -1;
      memcpy(dup,s,L+1);
      return push_val(vm,_bc_make_int((int64_t)(uintptr_t)dup));
    }
    case HOST_FFI_MAKE_WSTR:{
      if (argc!=1 || !is_str(&args[0])) return -1;
      size_t nb=0; wchar_t* w = utf8_to_utf16le(as_cstr(&args[0]), &nb, aalloc);
      return push_val(vm,_bc_make_int((int64_t)(uintptr_t)w));
    }

    /* --- définition de types --- */
    case HOST_FFI_TDEF_PRIMITIVE:{
      if (argc!=1 || !is_int(&args[0])) return -1;
      int tid = ffi_type_from_kind((int)as_i64(&args[0]));
      return push_val(vm,_bc_make_int(tid));
    }
    case HOST_FFI_TDEF_STRUCT_BEGIN:{
      if (argc!=0) return -1;
      return (ffi_struct_begin()==0);
    }
    case HOST_FFI_TDEF_STRUCT_FIELD:{
      if (argc!=2 || !is_int(&args[0]) || !is_int(&args[1])) return -1;
      return (ffi_struct_field((int)as_i64(&args[0]), (size_t)as_i64(&args[1]))==0);
    }
    case HOST_FFI_TDEF_STRUCT_END:{
      if (argc!=0) return -1;
      int tid = ffi_struct_end(); if (!tid) return -1;
      return push_val(vm,_bc_make_int(tid));
    }

    /* --- allocation/accès structs mémoire --- */
    case HOST_FFI_STRUCT_NEW:{
      if (argc!=1 || !is_int(&args[0])) return -1;
      FfiType* t = ffi_type_get((int)as_i64(&args[0])); if (!t) return -1;
      size_t sz = t->size ? t->size : sizeof(void*);
      void* p = malloc(sz); if (!p) return -1;
      memset(p,0,sz);
      return push_val(vm,_bc_make_int((int64_t)(uintptr_t)p));
    }
    case HOST_FFI_STRUCT_GET:{
      if (argc!=3 || !is_int(&args[0])||!is_int(&args[1])||!is_int(&args[2])) return -1;
      uint8_t* base = (uint8_t*)(uintptr_t)as_i64(&args[0]);
      FfiType* t = ffi_type_get((int)as_i64(&args[1])); if (!t) return -1;
      size_t off = (size_t)as_i64(&args[2]);
      if (t->is_struct) return -1; /* GET élémentaire uniquement */
      switch(t->kind){
        case FFI_KIND_I8:  return push_val(vm,_bc_make_int(*(int8_t*)(base+off)));
        case FFI_KIND_U8:  return push_val(vm,_bc_make_int(*(uint8_t*)(base+off)));
        case FFI_KIND_I16: return push_val(vm,_bc_make_int(*(int16_t*)(base+off)));
        case FFI_KIND_U16: return push_val(vm,_bc_make_int(*(uint16_t*)(base+off)));
        case FFI_KIND_I32: return push_val(vm,_bc_make_int(*(int32_t*)(base+off)));
        case FFI_KIND_U32: return push_val(vm,_bc_make_int(*(uint32_t*)(base+off)));
        case FFI_KIND_I64: return push_val(vm,_bc_make_int(*(int64_t*)(base+off)));
        case FFI_KIND_U64: return push_val(vm,_bc_make_int(*(uint64_t*)(base+off)));
        case FFI_KIND_F32: return push_val(vm,_bc_make_float(*(float*)(base+off)));
        case FFI_KIND_F64: return push_val(vm,_bc_make_float(*(double*)(base+off)));
        case FFI_KIND_PTR: return push_val(vm,_bc_make_int((int64_t)(uintptr_t)(*(void**)(base+off))));
        case FFI_KIND_CSTR:{
          const char* s = *(const char**)(base+off);
          Value v=_bc_make_string(s?s:"", s?strlen(s):0);
          return push_val(vm,v);
        }
        case FFI_KIND_WSTR:{
          const uint16_t* w = *(const uint16_t**)(base+off);
          size_t n=0; char* u8 = utf16le_to_utf8(w,&n,aalloc);
          Value v=_bc_make_string(u8?u8:"", u8?n:0);
          return push_val(vm,v);
        }
        default: return -1;
      }
    }
    case HOST_FFI_STRUCT_SET:{
      if (argc<4) return -1;
      uint8_t* base = (uint8_t*)(uintptr_t)as_i64(&args[0]);
      FfiType* t = ffi_type_get((int)as_i64(&args[1])); if (!t) return -1;
      size_t off = (size_t)as_i64(&args[2]);
      Value* v = &args[3];
      if (t->is_struct) return -1;
      switch(t->kind){
        case FFI_KIND_I8:  *(int8_t*)(base+off)  = (int8_t)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_U8:  *(uint8_t*)(base+off) = (uint8_t)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_I16: *(int16_t*)(base+off) = (int16_t)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_U16: *(uint16_t*)(base+off)= (uint16_t)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_I32: *(int32_t*)(base+off) = (int32_t)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_U32: *(uint32_t*)(base+off)= (uint32_t)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_I64: *(int64_t*)(base+off) = (int64_t)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_U64: *(uint64_t*)(base+off)= (uint64_t)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_F32: *(float*)(base+off)   = (v->type==VAL_FLOAT)?(float)v->as.f:(float)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_F64: *(double*)(base+off)  = (v->type==VAL_FLOAT)?v->as.f:(double)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_PTR: *(void**)(base+off)   = (void*)(uintptr_t)as_i64(v); return push_val(vm,_bc_make_int(0));
        case FFI_KIND_CSTR:{
          const char* s = is_str(v)? as_cstr(v):"";
          *(const char**)(base+off)=s;
          return push_val(vm,_bc_make_int(0));
        }
        case FFI_KIND_WSTR:
          /* non-possesseur: à l'appelant de fournir un pointeur valide si besoin */
          return push_val(vm,_bc_make_int(-1));
        default: return -1;
      }
    }

    /* --- lecture/écriture mémoire brute --- */
    case HOST_FFI_MEM_READ:{
      if (argc!=2 || !is_int(&args[0]) || !is_int(&args[1])) return -1;
      uint8_t* p = (uint8_t*)(uintptr_t)as_i64(&args[0]);
      size_t n = (size_t)as_i64(&args[1]);
      Value v = _bc_make_string((const char*)p, n);
      return push_val(vm, v);
    }
    case HOST_FFI_MEM_WRITE:{
      if (argc!=2 || !is_int(&args[0]) || !is_str(&args[1])) return -1;
      uint8_t* p = (uint8_t*)(uintptr_t)as_i64(&args[0]);
      const char* s = as_cstr(&args[1]);
      size_t n = _bc_str_len(args[1].as.s);
      memcpy(p, s, n);
      return push_val(vm,_bc_make_int((int)n));
    }

    /* --- helpers pointeurs --- */
    case HOST_PTR_ALLOC:{
      if (argc!=1 || !is_int(&args[0])) return -1;
      return ptr_alloc(vm, as_i64(&args[0]));
    }
    case HOST_PTR_FREE:{
      if (argc!=1 || !is_int(&args[0])) return -1;
      int rc = ptr_free(as_i64(&args[0]));
      return push_val(vm,_bc_make_int(rc));
    }
    case HOST_PTR_PEEK8:{  if (argc!=1) return -1; uint8_t*  p=(uint8_t*)(uintptr_t)as_i64(&args[0]);  return push_val(vm,_bc_make_int(*p)); }
    case HOST_PTR_PEEK16:{ if (argc!=1) return -1; uint16_t* p=(uint16_t*)(uintptr_t)as_i64(&args[0]); return push_val(vm,_bc_make_int(*p)); }
    case HOST_PTR_PEEK32:{ if (argc!=1) return -1; uint32_t* p=(uint32_t*)(uintptr_t)as_i64(&args[0]); return push_val(vm,_bc_make_int(*p)); }
    case HOST_PTR_PEEK64:{ if (argc!=1) return -1; uint64_t* p=(uint64_t*)(uintptr_t)as_i64(&args[0]); return push_val(vm,_bc_make_int((int64_t)*p)); }
    case HOST_PTR_POKE8:{  if (argc!=2) return -1; uint8_t*  p=(uint8_t*)(uintptr_t)as_i64(&args[0]); *p=(uint8_t)as_i64(&args[1]);  return push_val(vm,_bc_make_int(0)); }
    case HOST_PTR_POKE16:{ if (argc!=2) return -1; uint16_t* p=(uint16_t*)(uintptr_t)as_i64(&args[0]); *p=(uint16_t)as_i64(&args[1]); return push_val(vm,_bc_make_int(0)); }
    case HOST_PTR_POKE32:{ if (argc!=2) return -1; uint32_t* p=(uint32_t*)(uintptr_t)as_i64(&args[0]); *p=(uint32_t)as_i64(&args[1]); return push_val(vm,_bc_make_int(0)); }
    case HOST_PTR_POKE64:{ if (argc!=2) return -1; uint64_t* p=(uint64_t*)(uintptr_t)as_i64(&args[0]); *p=(uint64_t)as_i64(&args[1]); return push_val(vm,_bc_make_int(0)); }

    /* --- appel --- */
    case HOST_FFI_CALL:{
      if (argc<2) return -1;
      void* f = (void*)(uintptr_t)as_i64(&args[0]);
      int nargs = (int)as_i64(&args[1]);
      if (nargs<0 || nargs>MAX_PARAMS || argc != 2+nargs){
        #ifdef DEBUG
            printf("Wrong args numbers =  %d, MAX_PARAMS =  %d, argc = %d\n", nargs, MAX_PARAMS, argc);
        #endif
        return -1;
      }
      arena_reset(&g_arena);

#ifdef DEBUG
    printf("balisea\n");
#endif
      /* types params */
      ffi_type** types = (ffi_type**)aalloc(sizeof(ffi_type*)*g_nparams, _Alignof(ffi_type*));
      void** values     = (void**)aalloc(sizeof(void*)*g_nparams, _Alignof(void*));
      if (!types || !values) return -1;
      for (int i=0;i<g_nparams;i++){
        FfiType* t = ffi_type_get(g_params[i]);
        types[i] = (t && t->is_struct) ? &ffi_type_pointer : ffi_type_to_ffi(t, aalloc);
        if (!types[i]) return -1;
      }

#ifdef DEBUG
    printf("baliseb\n");
#endif
      /* type retour */
      FfiType* rt = (g_ret? ffi_type_get(g_ret):NULL);
      ffi_type* rty = (!rt) ? &ffi_type_void
                            : (rt->is_struct ? &ffi_type_pointer : ffi_type_to_ffi(rt, aalloc));
      if (!rty) return -1;

      /* marshalling arguments */
      if (nargs != g_nparams) return -1;
      for (int i=0;i<nargs;i++){
        values[i] = marshal_arg(&args[2+i], ffi_type_get(g_params[i]));
        if (!values[i]) return -1;
      }
#ifdef DEBUG
    printf("balisec\n");
#endif
      /* buffer retour (16 octets suffisent pour scalaires/pointeurs communs) */
      void* pret = NULL;
      uint8_t* rbuf = NULL;
      if (rty != &ffi_type_void){
        rbuf = (uint8_t*)aalloc(16, 8);
        if (!rbuf) return -1;
        memset(rbuf,0,16);
        pret = rbuf;
      }

      /* CIF + appel */
      ffi_cif cif;
      if (ffi_prep_cif(&cif, map_abi(g_abi), g_nparams, rty, types) != FFI_OK) {
#ifdef DEBUG
        printf("Error during FFI PREP CIF\n");
#endif
        return -1;
      }
      ffi_call(&cif, FFI_FN(f), pret, values);
#ifdef DEBUG
    printf("balised\n");
#endif
      return push_ret(vm, pret, rt);
    }

        default: return -1;
  }
}
