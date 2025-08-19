#include "ffi_types.h"
#include <string.h>
#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* ---------- Registry simple ---------- */
#define MAX_TYPES 256
static FfiType g_types[MAX_TYPES];
static int     g_types_used = 0; /* 0 inutilisé; IDs commencent à 1 */

/* Index des types primitifs enregistrés */
static int T_I8, T_U8, T_I16, T_U16, T_I32, T_U32, T_I64, T_U64, T_F32, T_F64, T_PTR, T_CSTR, T_WSTR;

static int reg_add(int kind, size_t sz, size_t al){
  if (g_types_used+1 >= MAX_TYPES) return 0;
  int id = ++g_types_used;
  memset(&g_types[id], 0, sizeof(g_types[id]));
  g_types[id].kind = kind;
  g_types[id].size = sz;
  g_types[id].align = al ? al : 1;
  g_types[id].is_struct = 0;
  return id;
}

int ffi_types_init(void){
  if (g_types_used) return 0;  /* déjà fait */
  memset(g_types, 0, sizeof(g_types));

  T_I8  = reg_add(FFI_KIND_I8 , 1, 1);
  T_U8  = reg_add(FFI_KIND_U8 , 1, 1);
  T_I16 = reg_add(FFI_KIND_I16, 2, 2);
  T_U16 = reg_add(FFI_KIND_U16, 2, 2);
  T_I32 = reg_add(FFI_KIND_I32, 4, 4);
  T_U32 = reg_add(FFI_KIND_U32, 4, 4);
  T_I64 = reg_add(FFI_KIND_I64, 8, 8);
  T_U64 = reg_add(FFI_KIND_U64, 8, 8);
  T_F32 = reg_add(FFI_KIND_F32, 4, 4);
  T_F64 = reg_add(FFI_KIND_F64, 8, 8);
  T_PTR = reg_add(FFI_KIND_PTR, sizeof(void*), _Alignof(void*));
  T_CSTR= reg_add(FFI_KIND_CSTR, sizeof(void*), _Alignof(void*));
  T_WSTR= reg_add(FFI_KIND_WSTR, sizeof(void*), _Alignof(void*));
  return 0;
}

int ffi_type_from_kind(int kind){
  switch(kind){
    case FFI_KIND_I8:  return T_I8;
    case FFI_KIND_U8:  return T_U8;
    case FFI_KIND_I16: return T_I16;
    case FFI_KIND_U16: return T_U16;
    case FFI_KIND_I32: return T_I32;
    case FFI_KIND_U32: return T_U32;
    case FFI_KIND_I64: return T_I64;
    case FFI_KIND_U64: return T_U64;
    case FFI_KIND_F32: return T_F32;
    case FFI_KIND_F64: return T_F64;
    case FFI_KIND_PTR: return T_PTR;
    case FFI_KIND_CSTR:return T_CSTR;
    case FFI_KIND_WSTR:return T_WSTR;
    default: return 0;
  }
}

/* ---------- Builder struct mono-instance ---------- */
static FfiType builder;

int ffi_struct_begin(void){
  memset(&builder, 0, sizeof(builder));
  builder.is_struct = 1;
  builder.align = 1;
  return 0;
}

int ffi_struct_field(int type_id, size_t pad_bytes){
  if (!type_id) return -1;
  if (builder.nfields >= (int)(sizeof(builder.fields)/sizeof(builder.fields[0]))) return -1;
  builder.fields[builder.nfields].type_id = type_id;
  builder.fields[builder.nfields].pad     = pad_bytes;
  builder.nfields++;
  return 0;
}

int ffi_struct_end(void){
  if (!builder.nfields) return 0;
  if (g_types_used+1 >= MAX_TYPES) return 0;
  int id = ++g_types_used;
  g_types[id] = builder;

  /* Calcule une taille/alignment de layout "C-like" approximatif.
     NB: on ne passe pas (ici) ces structs par valeur via libffi,
     on s’en sert surtout pour GET/SET/alloc ; offsets calculés manuellement. */
  size_t off = 0, maxal = 1;
  for (int i=0;i<builder.nfields;i++){
    FfiType* f = &g_types[ builder.fields[i].type_id ];
    if (builder.fields[i].pad) off += builder.fields[i].pad;
    size_t al = f->align ? f->align : 1;
    if (al > maxal) maxal = al;
    off = (off + (al-1)) & ~(al-1);
    off += f->size ? f->size : sizeof(void*);
  }
  off = (off + (maxal-1)) & ~(maxal-1);
  g_types[id].size  = off;
  g_types[id].align = maxal;
  return id;
}

FfiType* ffi_type_get(int type_id){
  if (type_id <= 0 || type_id >= MAX_TYPES) return NULL;
  return &g_types[type_id];
}

/* ---------- Mapping vers libffi ---------- */

static ffi_type* ffi_primitive(FfiType* t){
  switch (t->kind){
    case FFI_KIND_I8:   return &ffi_type_sint8;
    case FFI_KIND_U8:   return &ffi_type_uint8;
    case FFI_KIND_I16:  return &ffi_type_sint16;
    case FFI_KIND_U16:  return &ffi_type_uint16;
    case FFI_KIND_I32:  return &ffi_type_sint32;
    case FFI_KIND_U32:  return &ffi_type_uint32;
    case FFI_KIND_I64:  return &ffi_type_sint64;
    case FFI_KIND_U64:  return &ffi_type_uint64;
    case FFI_KIND_F32:  return &ffi_type_float;
    case FFI_KIND_F64:  return &ffi_type_double;
    case FFI_KIND_PTR:
    case FFI_KIND_CSTR:
    case FFI_KIND_WSTR: return &ffi_type_pointer;
    default:            return NULL;
  }
}

ffi_type* ffi_type_to_ffi(FfiType* t, void* (*alloc)(size_t,size_t)){
  if (!t) return NULL;
  if (!t->is_struct) return ffi_primitive(t);

  /* ATTENTION:
     Si vous passez cette struct PAR VALEUR à libffi, on doit produire une vraie
     ffi_type STRUCT ici. Mais notre host_ffi passe les structs PAR POINTEUR.
     Donc ce code n’est actuellement pas utilisé dans le chemin nominal.
     On construit malgré tout une STRUCT "plate" pour compat. */
  ffi_type* st = (ffi_type*)alloc(sizeof(ffi_type), _Alignof(ffi_type));
  if (!st) return NULL;
  memset(st, 0, sizeof(*st));
  st->type = FFI_TYPE_STRUCT;

  ffi_type** elems = (ffi_type**)alloc(sizeof(ffi_type*)*(t->nfields+1), _Alignof(ffi_type*));
  if (!elems) return NULL;
  for (int i=0;i<t->nfields;i++){
    FfiType* f = ffi_type_get(t->fields[i].type_id);
    /* On ignore les pads ici (offsets gérés côté GET/SET). */
    elems[i] = f->is_struct ? &ffi_type_pointer : ffi_primitive(f);
    if (!elems[i]) elems[i] = &ffi_type_pointer;
  }
  elems[t->nfields] = NULL;
  st->elements = elems;
  return st;
}

/* ---------- UTF helpers ---------- */
wchar_t* utf8_to_utf16le(const char* s, size_t* out_bytes, void* (*alloc)(size_t,size_t)){
#ifdef _WIN32
  int n = MultiByteToWideChar(CP_UTF8,0,s,-1,NULL,0);
  if (n<=0) return NULL;
  wchar_t* w = (wchar_t*)alloc((size_t)n*sizeof(wchar_t), _Alignof(wchar_t));
  if (!w) return NULL;
  MultiByteToWideChar(CP_UTF8,0,s,-1,w,n);
  if (out_bytes) *out_bytes = (size_t)n*sizeof(wchar_t);
  return w;
#else
  /* Conversion minimaliste BMP */
  const unsigned char* p = (const unsigned char*)s;
  size_t cap = (strlen(s)+1)*2;
  uint16_t* w = (uint16_t*)alloc(cap, 2);
  if (!w) return NULL;
  size_t i=0;
  while (*p){
    unsigned c=*p++;
    if (c<0x80){ w[i++]=c; }
    else if((c&0xE0)==0xC0){ unsigned c2=*p++ & 0x3F; w[i++]=((c&0x1F)<<6)|c2; }
    else if((c&0xF0)==0xE0){ unsigned c2=*p++ & 0x3F, c3=*p++ & 0x3F; w[i++]=((c&0x0F)<<12)|(c2<<6)|c3; }
    else { w[i++]=0xFFFD; }
  }
  w[i++]=0;
  if (out_bytes) *out_bytes = i*2;
  return (wchar_t*)w;
#endif
}

char* utf16le_to_utf8(const uint16_t* s16, size_t* out_len, void* (*alloc)(size_t,size_t)){
#ifdef _WIN32
  int n = WideCharToMultiByte(CP_UTF8,0,(LPCWCH)s16,-1,NULL,0,NULL,NULL);
  if (n<=0) return NULL;
  char* u8 = (char*)alloc((size_t)n, 1);
  if (!u8) return NULL;
  WideCharToMultiByte(CP_UTF8,0,(LPCWCH)s16,-1,u8,n,NULL,NULL);
  if (out_len) *out_len = (size_t)(n-1);
  return u8;
#else
  /* Minimal: BMP */
  const uint16_t* p=s16; size_t cap=0;
  while (*p){ uint16_t c=*p++; cap += (c<0x80)?1:((c<0x800)?2:3); }
  char* u8=(char*)alloc(cap+1,1); if(!u8) return NULL;
  p=s16; char* o=u8;
  while (*p){
    uint16_t c=*p++;
    if (c<0x80){ *o++=(char)c; }
    else if (c<0x800){ *o++=(char)(0xC0|(c>>6)); *o++=(char)(0x80|(c&0x3F)); }
    else { *o++=(char)(0xE0|(c>>12)); *o++=(char)(0x80|((c>>6)&0x3F)); *o++=(char)(0x80|(c&0x3F)); }
  }
  *o=0; if (out_len) *out_len = (size_t)(o-u8);
  return u8;
#endif
}
