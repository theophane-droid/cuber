/* bbuf.h - growable byte buffer shared by the hostcall layer.
 *
 * One implementation for every "append into a buffer that grows" site:
 * process stream capture (host_proc.c), RE_REPLACE (host_text.c), UTF-8
 * transcoding (host_mem.c), print/directory rendering (host.c, host_fs.c).
 *
 * Contract:
 * - appends return 0 on success, -1 on OOM, and on OOM the buffer and its
 *   previous contents stay valid: the caller converts the failure into a
 *   clean hostcall error (no leak, no crash - this replaces several
 *   "realloc result unchecked" copies)
 * - the buffer is always NUL-terminated one byte past len, so data can be
 *   used directly as a C string: (const char*)b->data
 * - bbuf_free() wipes the contents before releasing them (the engine's
 *   wipe-on-free policy)
 */
#ifndef BCVM_BBUF_H
#define BCVM_BBUF_H

#include <stddef.h>
#include <stdint.h>

typedef struct BBuf {
    uint8_t* data;   /* always NUL-terminated at data[len] */
    size_t len;      /* payload bytes (the terminator is not counted) */
    size_t cap;      /* allocated bytes (>= len + 1) */
} BBuf;

/* Ensure cap >= len + extra + 1. 0 on success, -1 on OOM. */
int bbuf_reserve(BBuf* b, size_t extra);

/* Append n bytes / one byte / a C string / hex / one UTF-16LE code unit.
 * All return 0 on success, -1 on OOM (contents stay valid). */
int bbuf_append(BBuf* b, const void* p, size_t n);
int bbuf_append_ch(BBuf* b, uint8_t c);
int bbuf_append_cstr(BBuf* b, const char* s);
int bbuf_append_hex(BBuf* b, const uint8_t* d, size_t n);
int bbuf_append_u16le(BBuf* b, uint16_t w);

/* Wipe, free and reset to the empty state (the struct itself is not heap). */
void bbuf_free(BBuf* b);

#endif
