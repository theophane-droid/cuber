#ifndef FFI_TYPES_H
#define FFI_TYPES_H

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>
#include <ffi.h>

/* Kinds primitifs cross-platform (doivent matcher bcasm.py) */
enum {
  FFI_KIND_I8 = 1, FFI_KIND_U8,
  FFI_KIND_I16,    FFI_KIND_U16,
  FFI_KIND_I32,    FFI_KIND_U32,
  FFI_KIND_I64,    FFI_KIND_U64,
  FFI_KIND_F32,    FFI_KIND_F64,
  FFI_KIND_PTR,
  FFI_KIND_CSTR,
  FFI_KIND_WSTR
};

typedef struct FfiField {
  int     type_id;   /* référence vers un type enregistré */
  size_t  pad;       /* octets de padding AVANT ce champ (optionnel) */
} FfiField;

typedef struct FfiType {
  int     kind;      /* FFI_KIND_* (0 si struct) */
  size_t  size;      /* taille en octets (pour struct) */
  size_t  align;     /* alignement (pour struct/primitifs) */
  int     is_struct; /* 0 = primitif, 1 = struct */
  int     nfields;   /* nb de champs valides dans fields[] */
  FfiField fields[64];
} FfiType;

/* API types */
int       ffi_types_init(void);
int       ffi_type_from_kind(int kind);
FfiType*  ffi_type_get(int type_id);

int       ffi_struct_begin(void);
int       ffi_struct_field(int type_id, size_t pad_bytes);
int       ffi_struct_end(void);

/* Mappe un FfiType -> ffi_type (libffi).
   NB: pour les structs, si vous passez la struct PAR POINTEUR (recommandé),
   n’utilisez PAS le résultat ici : utilisez &ffi_type_pointer côté appel. */
ffi_type* ffi_type_to_ffi(FfiType* t, void* (*alloc)(size_t,size_t));

/* UTF helpers utilisés par host_ffi.c */
wchar_t*  utf8_to_utf16le(const char* s, size_t* out_bytes, void* (*alloc)(size_t,size_t));
char*     utf16le_to_utf8(const uint16_t* s16, size_t* out_len, void* (*alloc)(size_t,size_t));

#endif /* FFI_TYPES_H */
