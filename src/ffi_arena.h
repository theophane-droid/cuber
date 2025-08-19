#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct {
  uint8_t* base;
  size_t cap, off;
} FfiArena;

static inline void arena_init(FfiArena* a, void* buf, size_t cap){ a->base=(uint8_t*)buf; a->cap=cap; a->off=0; }
static inline void arena_reset(FfiArena* a){ a->off=0; }
static inline void* arena_alloc(FfiArena* a, size_t n, size_t align){
  size_t p = (a->off + (align-1)) & ~(align-1);
  if (p+n > a->cap) return NULL;
  void* out = a->base + p; a->off = p+n; return out;
}
