/* hostcall layer: BYTES and managed-memory (MEM) translators and value-format helpers */

#include "host_internal.h"

static uint64_t load_le(const unsigned char* p, int width){
  uint64_t r=0;
  for(int i=0;i<width;i++) r |= ((uint64_t)p[i]) << (8*i);
  return r;
}
static void store_le(unsigned char* p, int width, uint64_t v){
  for(int i=0;i<width;i++) p[i] = (unsigned char)((v >> (8*i)) & 0xFF);
}
static int valid_width(int64_t w){
  return (w==1||w==2||w==4||w==8);
}

static int mem_alloc_slot(Host* h){
  for(int i=0;i<BCVM_MAX_MEM_HANDLES;i++){
    if(!h->mem[i].in_use){
      memset(&h->mem[i],0,sizeof(h->mem[i]));
      h->mem[i].in_use=1;
      return i+1; /* handle */
    }
  }
  return 0;
}

static MemHandleEnt* mem_get_ent(Host* h, int handle){
  if(handle<=0||handle>BCVM_MAX_MEM_HANDLES) return NULL;
  MemHandleEnt* e=&h->mem[handle-1];
  if(!e->in_use) return NULL;
  return e;
}

static void memblock_incref(MemBlock* b){ if(b) b->refcount++; }
static void memblock_decref(MemBlock* b){
  if(!b) return;
  if(--b->refcount<=0){
    free(b->data);
    free(b);
  }
}

static int mem_free_handle(Host* h, int handle){
  MemHandleEnt* e=mem_get_ent(h,handle);
  if(!e) return 0;
  memblock_decref(e->blk);
  memset(e,0,sizeof(*e));
  return 1;
}

static MemBlock* memblock_new(size_t len){
  MemBlock* b=(MemBlock*)calloc(1,sizeof(MemBlock));
  if(!b) return NULL;
  b->len=len;
  b->refcount=1;
  b->data=(unsigned char*)calloc(len?len:1,1);
  if(!b->data){ free(b); return NULL; }
  return b;
}

/* ---- Hex helpers ---- */
static int hex_val(int c){
  if(c>='0'&&c<='9') return c-'0';
  if(c>='a'&&c<='f') return 10+(c-'a');
  if(c>='A'&&c<='F') return 10+(c-'A');
  return -1;
}

static Value bytes_clone_and_mutate(const BcBytes* b, size_t new_len){
  size_t old = b ? _bc_bytes_len(b) : 0;
  size_t n = new_len;
  unsigned char* tmp = (unsigned char*)calloc(n?n:1,1);
  if(tmp && b && old){
    size_t c = old < n ? old : n;
    memcpy(tmp, _bc_bytes_data(b), c);
  }
  Value v = _bc_make_bytes(tmp, n);
  free(tmp);
  return v;
}

/* ---- UTF conversions (UTF-8 <-> UTF-16LE) ---- */
static int utf8_decode_one(const unsigned char* s, size_t n, size_t* adv, uint32_t* cp){
  if(!n) return -1;
  unsigned char c=s[0];
  if(c<0x80){ *cp=c; *adv=1; return 0; }
  if((c&0xE0)==0xC0){
    if(n<2) return -1;
    unsigned char c1=s[1];
    if((c1&0xC0)!=0x80) return -1;
    uint32_t v=((c&0x1F)<<6)|(c1&0x3F);
    if(v<0x80) return -1; /* overlong */
    *cp=v; *adv=2; return 0;
  }
  if((c&0xF0)==0xE0){
    if(n<3) return -1;
    unsigned char c1=s[1], c2=s[2];
    if((c1&0xC0)!=0x80||(c2&0xC0)!=0x80) return -1;
    uint32_t v=((c&0x0F)<<12)|((c1&0x3F)<<6)|(c2&0x3F);
    if(v<0x800) return -1;
    if(v>=0xD800 && v<=0xDFFF) return -1;
    *cp=v; *adv=3; return 0;
  }
  if((c&0xF8)==0xF0){
    if(n<4) return -1;
    unsigned char c1=s[1], c2=s[2], c3=s[3];
    if((c1&0xC0)!=0x80||(c2&0xC0)!=0x80||(c3&0xC0)!=0x80) return -1;
    uint32_t v=((c&0x07)<<18)|((c1&0x3F)<<12)|((c2&0x3F)<<6)|(c3&0x3F);
    if(v<0x10000 || v>0x10FFFF) return -1;
    *cp=v; *adv=4; return 0;
  }
  return -1;
}

static void utf8_append(char** buf, size_t* len, size_t* cap, uint32_t cp){
  unsigned char out[4];
  size_t n=0;
  if(cp<=0x7F){ out[0]=cp; n=1; }
  else if(cp<=0x7FF){ out[0]=0xC0|((cp>>6)&0x1F); out[1]=0x80|(cp&0x3F); n=2; }
  else if(cp<=0xFFFF){ out[0]=0xE0|((cp>>12)&0x0F); out[1]=0x80|((cp>>6)&0x3F); out[2]=0x80|(cp&0x3F); n=3; }
  else { out[0]=0xF0|((cp>>18)&0x07); out[1]=0x80|((cp>>12)&0x3F); out[2]=0x80|((cp>>6)&0x3F); out[3]=0x80|(cp&0x3F); n=4; }
  if(*len + n + 1 > *cap){
    size_t ncap = (*cap?*cap:64);
    while(*len + n + 1 > ncap) ncap*=2;
    *buf = (char*)realloc(*buf, ncap);
    *cap = ncap;
  }
  memcpy(*buf + *len, out, n);
  *len += n;
  (*buf)[*len] = '\0';
}

static Value utf8_to_utf16lez(const char* in, size_t in_len){
  const unsigned char* s=(const unsigned char*)in;
  size_t i=0;
  /* worst case: 2 u16 per codepoint + null */
  size_t cap_u16 = in_len + 2;
  unsigned char* out=(unsigned char*)calloc(cap_u16*2,1);
  size_t out_u16=0;
  while(i<in_len){
    size_t adv=0; uint32_t cp=0;
    if(utf8_decode_one(s+i, in_len-i, &adv, &cp)!=0){
      cp=0xFFFD; adv=1;
    }
    i += adv;
    if(cp<=0xFFFF){
      uint16_t w=(uint16_t)cp;
      out[out_u16*2+0]=(unsigned char)(w & 0xFF);
      out[out_u16*2+1]=(unsigned char)((w>>8)&0xFF);
      out_u16++;
    } else {
      cp -= 0x10000;
      uint16_t hi = 0xD800 | ((cp>>10)&0x3FF);
      uint16_t lo = 0xDC00 | (cp & 0x3FF);
      out[out_u16*2+0]=(unsigned char)(hi & 0xFF);
      out[out_u16*2+1]=(unsigned char)((hi>>8)&0xFF);
      out_u16++;
      out[out_u16*2+0]=(unsigned char)(lo & 0xFF);
      out[out_u16*2+1]=(unsigned char)((lo>>8)&0xFF);
      out_u16++;
    }
    if((out_u16+2)*2 > cap_u16*2){
      cap_u16 *= 2;
      out = (unsigned char*)realloc(out, cap_u16*2);
    }
  }
  /* null-terminate */
  out[out_u16*2+0]=0; out[out_u16*2+1]=0;
  Value v = _bc_make_bytes(out, (out_u16+1)*2);
  free(out);
  return v;
}

static Value utf16lez_to_utf8(const unsigned char* in, size_t in_len, size_t max_u16){
  size_t n_u16 = in_len/2;
  if(max_u16 && max_u16 < n_u16) n_u16 = max_u16;
  char* buf=NULL; size_t len=0, cap=0;
  size_t i=0;
  while(i<n_u16){
    uint16_t w = (uint16_t)(in[i*2] | (in[i*2+1]<<8));
    if(w==0) break;
    uint32_t cp=w;
    if(w>=0xD800 && w<=0xDBFF){
      if(i+1<n_u16){
        uint16_t w2=(uint16_t)(in[(i+1)*2] | (in[(i+1)*2+1]<<8));
        if(w2>=0xDC00 && w2<=0xDFFF){
          cp = 0x10000 + (((w-0xD800)<<10) | (w2-0xDC00));
          i += 2;
          utf8_append(&buf,&len,&cap,cp);
          continue;
        }
      }
      cp = 0xFFFD;
    } else if(w>=0xDC00 && w<=0xDFFF){
      cp = 0xFFFD;
    }
    i += 1;
    utf8_append(&buf,&len,&cap,cp);
  }
  if(!buf){
    return _bc_make_string("",0);
  }
  Value v=_bc_make_string(buf,len);
  free(buf);
  return v;
}

/* === Hostcalls: BYTES / MEM / UTF / SYS === */

int host_bytes_new(struct VM* vm, int argc, Value* args){
  int64_t sz=0; if(argc!=1||expect_int(&args[0],&sz)!=0||sz<0) return -1;
  Value v = _bc_make_bytes(NULL,(size_t)sz);
  return push_val(vm,v);
}

int host_bytes_len(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; if(argc!=1||expect_bytes(&args[0],&b)!=0) return -1;
  return push_val(vm,_bc_make_int((int64_t)_bc_bytes_len(b)));
}

int host_bytes_slice(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0,len=0;
  if(argc!=3||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&off)!=0||expect_int(&args[2],&len)!=0) return -1;
  if(off<0||len<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off>bl) return -1;
  if((size_t)off+(size_t)len>bl) return -1;
  Value v=_bc_make_bytes(_bc_bytes_data(b)+off,(size_t)len);
  return push_val(vm,v);
}

int host_bytes_resize(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t newlen=0;
  if(argc!=2||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&newlen)!=0||newlen<0) return -1;
  Value v = bytes_clone_and_mutate(b,(size_t)newlen);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  return push_val(vm,v);
}

int host_bytes_fill(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0,len=0,bytev=0;
  if(argc!=4||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&off)!=0||expect_int(&args[2],&len)!=0||expect_int(&args[3],&bytev)!=0) return -1;
  if(off<0||len<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off+(size_t)len>bl) return -1;
  Value v=bytes_clone_and_mutate(b,bl);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  memset(v.as.by->data+off,(unsigned char)(bytev&0xFF),(size_t)len);
  return push_val(vm,v);
}

int host_bytes_copy(struct VM* vm, int argc, Value* args){
  const BcBytes* dst=NULL; const BcBytes* src=NULL; int64_t dst_off=0,src_off=0,len=0;
  if(argc!=5||expect_bytes(&args[0],&dst)!=0||expect_int(&args[1],&dst_off)!=0||expect_bytes(&args[2],&src)!=0||expect_int(&args[3],&src_off)!=0||expect_int(&args[4],&len)!=0) return -1;
  if(dst_off<0||src_off<0||len<0) return -1;
  size_t dl=_bc_bytes_len(dst), sl=_bc_bytes_len(src);
  if((size_t)dst_off+(size_t)len>dl) return -1;
  if((size_t)src_off+(size_t)len>sl) return -1;
  Value v=bytes_clone_and_mutate(dst,dl);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  memcpy(v.as.by->data+dst_off,_bc_bytes_data(src)+src_off,(size_t)len);
  return push_val(vm,v);
}

int host_bytes_concat(struct VM* vm, int argc, Value* args){
  const BcBytes* a=NULL; const BcBytes* b=NULL;
  if(argc!=2||expect_bytes(&args[0],&a)!=0||expect_bytes(&args[1],&b)!=0) return -1;
  BcBytes* r=_bc_bytes_concat(a,b);
  if(!r) return -1;
  Value v; v.type=VAL_BYTES; v.as.by=r;
  return push_val(vm,v);
}

int host_bytes_to_hex(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; if(argc!=1||expect_bytes(&args[0],&b)!=0) return -1;
  size_t n=_bc_bytes_len(b);
  const unsigned char* p=_bc_bytes_data(b);
  static const char* H="0123456789abcdef";
  char* out=(char*)malloc(n*2+1);
  if(!out) return -1;
  for(size_t i=0;i<n;i++){
    out[i*2]=H[(p[i]>>4)&0xF];
    out[i*2+1]=H[p[i]&0xF];
  }
  out[n*2]='\0';
  Value v=_bc_make_string(out,n*2);
  free(out);
  return push_val(vm,v);
}

int host_bytes_from_hex(struct VM* vm, int argc, Value* args){
  const char* s=NULL; size_t sl=0;
  if(argc!=1||expect_string(&args[0],&s,&sl)!=0) return -1;
  unsigned char* out=(unsigned char*)malloc(sl/2+1);
  if(!out) return -1;
  size_t oi=0; int hi=-1;
  for(size_t i=0;i<sl;i++){
    int c=(unsigned char)s[i];
    if(c==' '||c=='\n'||c=='\r'||c=='\t'||c==':'||c=='_'||c=='-') continue;
    if(c=='0' && i+1<sl && (s[i+1]=='x'||s[i+1]=='X')){ i++; continue; }
    int v=hex_val(c);
    if(v<0){ free(out); return -1; }
    if(hi<0) hi=v;
    else { out[oi++]=(unsigned char)((hi<<4)|v); hi=-1; }
  }
  if(hi>=0){ free(out); return -1; }
  Value v=_bc_make_bytes(out,oi);
  free(out);
  return push_val(vm,v);
}

int host_bytes_get_le(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0,w=0;
  if(argc!=3||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&off)!=0||expect_int(&args[2],&w)!=0) return -1;
  if(off<0||!valid_width(w)) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off+(size_t)w>bl) return -1;
  uint64_t r=load_le(_bc_bytes_data(b)+off,(int)w);
  return push_val(vm,_bc_make_int((int64_t)r));
}

int host_bytes_set_le(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0,w=0,val=0;
  if(argc!=4||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&off)!=0||expect_int(&args[2],&w)!=0||expect_int(&args[3],&val)!=0) return -1;
  if(off<0||!valid_width(w)) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off+(size_t)w>bl) return -1;
  Value v=bytes_clone_and_mutate(b,bl);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  store_le(v.as.by->data+off,(int)w,(uint64_t)val);
  return push_val(vm,v);
}

/* ---- BYTES helpers (comparison/search/bitwise/packing) ---- */

int host_bytes_eq(struct VM* vm, int argc, Value* args){
  const BcBytes* a=NULL; const BcBytes* b=NULL;
  if(argc!=2||expect_bytes(&args[0],&a)!=0||expect_bytes(&args[1],&b)!=0) return -1;
  size_t al=_bc_bytes_len(a), bl=_bc_bytes_len(b);
  if(al!=bl) return push_val(vm,_bc_make_bool_false());
  if(al==0) return push_val(vm,_bc_make_bool_true());
  int eq = memcmp(_bc_bytes_data(a), _bc_bytes_data(b), al)==0;
  return push_val(vm, eq ? _bc_make_bool_true() : _bc_make_bool_false());
}

int host_bytes_cmp(struct VM* vm, int argc, Value* args){
  const BcBytes* a=NULL; const BcBytes* b=NULL;
  if(argc!=2||expect_bytes(&args[0],&a)!=0||expect_bytes(&args[1],&b)!=0) return -1;
  size_t al=_bc_bytes_len(a), bl=_bc_bytes_len(b);
  size_t n = al<bl?al:bl;
  int c = (n==0)?0:memcmp(_bc_bytes_data(a), _bc_bytes_data(b), n);
  int64_t out = 0;
  if(c<0) out=-1;
  else if(c>0) out=1;
  else if(al<bl) out=-1;
  else if(al>bl) out=1;
  return push_val(vm,_bc_make_int(out));
}

int host_bytes_find(struct VM* vm, int argc, Value* args){
  const BcBytes* hay=NULL; const BcBytes* ndl=NULL; int64_t start=0;
  if(argc!=2 && argc!=3) return -1;
  if(expect_bytes(&args[0],&hay)!=0||expect_bytes(&args[1],&ndl)!=0) return -1;
  if(argc==3 && expect_int(&args[2],&start)!=0) return -1;
  if(start<0) return -1;
  size_t hl=_bc_bytes_len(hay), nl=_bc_bytes_len(ndl);
  if((size_t)start>hl) return push_val(vm,_bc_make_int(-1));
  if(nl==0) return push_val(vm,_bc_make_int(start));
  if(nl>hl-(size_t)start) return push_val(vm,_bc_make_int(-1));
  const unsigned char* hp=_bc_bytes_data(hay);
  const unsigned char* np=_bc_bytes_data(ndl);
  for(size_t i=(size_t)start; i+nl<=hl; i++){
    if(hp[i]==np[0] && memcmp(hp+i,np,nl)==0) return push_val(vm,_bc_make_int((int64_t)i));
  }
  return push_val(vm,_bc_make_int(-1));
}

int host_bytes_find_byte(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t bytev=0, start=0;
  if(argc!=2 && argc!=3) return -1;
  if(expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&bytev)!=0) return -1;
  if(argc==3 && expect_int(&args[2],&start)!=0) return -1;
  if(start<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)start>bl) return push_val(vm,_bc_make_int(-1));
  unsigned char needle=(unsigned char)(bytev&0xFF);
  const unsigned char* p=_bc_bytes_data(b);
  for(size_t i=(size_t)start;i<bl;i++){
    if(p[i]==needle) return push_val(vm,_bc_make_int((int64_t)i));
  }
  return push_val(vm,_bc_make_int(-1));
}

static int bytes_bitwise_binop(struct VM* vm, int argc, Value* args, int op){
  const BcBytes* a=NULL; const BcBytes* b=NULL;
  if(argc!=2||expect_bytes(&args[0],&a)!=0||expect_bytes(&args[1],&b)!=0) return -1;
  size_t al=_bc_bytes_len(a), bl=_bc_bytes_len(b);
  if(al!=bl) return -1;
  Value v=_bc_make_bytes(NULL,al);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  const unsigned char* ap=_bc_bytes_data(a);
  const unsigned char* bp=_bc_bytes_data(b);
  unsigned char* rp=v.as.by->data;
  for(size_t i=0;i<al;i++){
    unsigned char x=ap[i], y=bp[i];
    switch(op){
      case 0: rp[i]=(unsigned char)(x^y); break;
      case 1: rp[i]=(unsigned char)(x&y); break;
      case 2: rp[i]=(unsigned char)(x|y); break;
      default: return -1;
    }
  }
  return push_val(vm,v);
}

int host_bytes_xor(struct VM* vm, int argc, Value* args){ return bytes_bitwise_binop(vm,argc,args,0); }
int host_bytes_and(struct VM* vm, int argc, Value* args){ return bytes_bitwise_binop(vm,argc,args,1); }
int host_bytes_or (struct VM* vm, int argc, Value* args){ return bytes_bitwise_binop(vm,argc,args,2); }

int host_bytes_pack_le(struct VM* vm, int argc, Value* args){
  int64_t w=0,val=0;
  if(argc!=2||expect_int(&args[0],&w)!=0||expect_int(&args[1],&val)!=0) return -1;
  if(!valid_width(w)) return -1;
  Value v=_bc_make_bytes(NULL,(size_t)w);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  store_le(v.as.by->data,(int)w,(uint64_t)val);
  return push_val(vm,v);
}

int host_bytes_append_le(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t w=0,val=0;
  if(argc!=3||expect_bytes(&args[0],&b)!=0||expect_int(&args[1],&w)!=0||expect_int(&args[2],&val)!=0) return -1;
  if(!valid_width(w)) return -1;
  size_t bl=_bc_bytes_len(b);
  Value v=bytes_clone_and_mutate(b, bl + (size_t)w);
  if(v.type!=VAL_BYTES||!v.as.by) return -1;
  store_le(v.as.by->data + bl, (int)w, (uint64_t)val);
  return push_val(vm,v);
}

/* ---- MEM (handles) ---- */

/* ---- shared mem/arg helpers (dedupe the MEM hostcall family) ---- */

/* noinline variants: under LTO, inlining these back into every call site
   re-duplicates the body and GROWS the binary (verified with the
   Release+SIZEOPT build). */
#if defined(__GNUC__) || defined(__clang__)
#define H_NOINLINE __attribute__((noinline))
#else
#define H_NOINLINE
#endif

/* Parse n leading INTEGER arguments into out[] (0 = ok, -1 = type error). */
static int H_NOINLINE ints_from(Value* a, int n, int64_t* out){
  while (n--){ if (expect_int(a, out) != 0) return -1; a++; out++; }
  return 0;
}

/* Resolve a MEM handle to its entry (NULL when the handle is free/invalid). */
static MemHandleEnt* H_NOINLINE mem_ent(Host* h, int64_t handle){
  MemHandleEnt* e = mem_get_ent(h, (int)handle);
  return (e && e->blk) ? e : NULL;
}

/* Resolve a MEM handle and validate the [off, off+len) window inside it.
   Returns the window's base address (blk->data + blk->off), NULL on error. */
static const unsigned char* H_NOINLINE mem_window(Host* h, int64_t handle,
                                        int64_t off, int64_t len){
  MemHandleEnt* e = mem_ent(h, handle);
  if (!e) return NULL;
  if (off < 0 || len < 0 || (size_t)off + (size_t)len > e->len) return NULL;
  return e->blk->data + e->off;
}

int host_mem_scope_push(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  (void)vm; (void)args; if(argc!=0) return -1;
  h->mem_scope++;
  return push_val(vm,_bc_make_int(h->mem_scope));
}

int host_mem_scope_pop(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  (void)args; if(argc!=0) return -1;
  int freed=0;
  for(int i=0;i<BCVM_MAX_MEM_HANDLES;i++){
    MemHandleEnt* e=&h->mem[i];
    if(e->in_use && !e->persistent && e->scope==h->mem_scope){
      freed += mem_free_handle(h,i+1);
    }
  }
  if(h->mem_scope>0) h->mem_scope--;
  return push_val(vm,_bc_make_int(freed));
}

int host_mem_new(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t sz=0; if(argc!=1||expect_int(&args[0],&sz)!=0||sz<0) return -1;
  MemBlock* b=memblock_new((size_t)sz);
  if(!b) return -1;
  int handle=mem_alloc_slot(h);
  if(!handle){ memblock_decref(b); return -1; }
  MemHandleEnt* e=mem_get_ent(h,handle);
  e->blk=b; e->off=0; e->len=b->len; e->persistent=0; e->scope=h->mem_scope;
  return push_val(vm,_bc_make_int(handle));
}

static int host_mem_pin_common(struct VM* vm, Host* h, int argc, Value* args, int persistent){
  const BcBytes* by=NULL; if(argc!=1||expect_bytes(&args[0],&by)!=0) return -1;
  size_t n=_bc_bytes_len(by);
  MemBlock* b=memblock_new(n);
  if(!b) return -1;
  if(n) memcpy(b->data,_bc_bytes_data(by),n);
  int handle=mem_alloc_slot(h);
  if(!handle){ memblock_decref(b); return -1; }
  MemHandleEnt* e=mem_get_ent(h,handle);
  e->blk=b; e->off=0; e->len=n; e->persistent=persistent; e->scope=h->mem_scope;
  return push_val(vm,_bc_make_int(handle));
}

int host_mem_pin(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  return host_mem_pin_common(vm,h,argc,args,0);
}
int host_mem_pin_persist(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  return host_mem_pin_common(vm,h,argc,args,1);
}

int host_mem_unpin(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0; if(argc!=1||expect_int(&args[0],&handle)!=0) return -1;
  int freed=mem_free_handle(h,(int)handle);
  return push_val(vm,_bc_make_int(freed));
}

int host_mem_ptr(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0; if(argc!=1||expect_int(&args[0],&handle)!=0) return -1;
  MemHandleEnt* e=mem_get_ent(h,(int)handle);
  if(!e||!e->blk) return -1;
  uintptr_t p=(uintptr_t)(e->blk->data + e->off);
  return push_val(vm,_bc_make_int((int64_t)p));
}

int host_mem_size(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0; if(argc!=1||expect_int(&args[0],&handle)!=0) return -1;
  MemHandleEnt* e=mem_get_ent(h,(int)handle);
  if(!e) return -1;
  return push_val(vm,_bc_make_int((int64_t)e->len));
}

int host_mem_slice(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0, off=0, len=0;
  if(argc!=3||expect_int(&args[0],&handle)!=0||expect_int(&args[1],&off)!=0||expect_int(&args[2],&len)!=0) return -1;
  if(off<0||len<0) return -1;
  MemHandleEnt* e=mem_get_ent(h,(int)handle);
  if(!e||!e->blk) return -1;
  if((size_t)off+(size_t)len>e->len) return -1;
  int nh=mem_alloc_slot(h);
  if(!nh) return -1;
  MemHandleEnt* ne=mem_get_ent(h,nh);
  ne->blk=e->blk; memblock_incref(ne->blk);
  ne->off=e->off+(size_t)off; ne->len=(size_t)len;
  ne->persistent=e->persistent; ne->scope=e->scope;
  return push_val(vm,_bc_make_int(nh));
}

int host_mem_to_bytes(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0; if(argc!=1||expect_int(&args[0],&handle)!=0) return -1;
  MemHandleEnt* e=mem_get_ent(h,(int)handle);
  if(!e||!e->blk) return -1;
  Value v=_bc_make_bytes(e->blk->data+e->off,e->len);
  return push_val(vm,v);
}

int host_mem_read(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[3];
  if(argc!=3||ints_from(args,3,v)!=0) return -1;
  const unsigned char* base=mem_window(h,v[0],v[1],v[2]);
  if(!base) return -1;
  return push_val(vm,_bc_make_bytes(base+(size_t)v[1],(size_t)v[2]));
}

int host_mem_write(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[2]; const BcBytes* by=NULL;
  if(argc!=3||ints_from(args,2,v)!=0||expect_bytes(&args[2],&by)!=0) return -1;
  size_t n=_bc_bytes_len(by);
  const unsigned char* base=mem_window(h,v[0],v[1],(int64_t)n);
  if(!base) return -1;
  if(n) memcpy(base+(size_t)v[1],_bc_bytes_data(by),n);
  return push_val(vm,_bc_make_int((int64_t)n));
}

int host_mem_get_le(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[3];
  if(argc!=3||ints_from(args,3,v)!=0||!valid_width(v[2])) return -1;
  const unsigned char* base=mem_window(h,v[0],v[1],v[2]);
  if(!base) return -1;
  uint64_t r=load_le(base+(size_t)v[1],(int)v[2]);
  return push_val(vm,_bc_make_int((int64_t)r));
}

int host_mem_set_le(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[4];
  if(argc!=4||ints_from(args,4,v)!=0||!valid_width(v[2])) return -1;
  const unsigned char* base=mem_window(h,v[0],v[1],v[2]);
  if(!base) return -1;
  store_le(base+(size_t)v[1],(int)v[2],(uint64_t)v[3]);
  return push_val(vm,_bc_make_int(1));
}

int host_mem_promote(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0; if(argc!=1||expect_int(&args[0],&handle)!=0) return -1;
  MemHandleEnt* e=mem_get_ent(h,(int)handle);
  if(!e) return -1;
  if(e->scope>0) e->scope--;
  return push_val(vm,_bc_make_int((int64_t)handle));
}

/* ---- MEM helpers (bulk ops) ---- */

int host_mem_fill(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[4];
  if(argc!=4||ints_from(args,4,v)!=0) return -1;
  const unsigned char* base=mem_window(h,v[0],v[1],v[2]);
  if(!base) return -1;
  memset(base+(size_t)v[1],(unsigned char)(v[3]&0xFF),(size_t)v[2]);
  return push_val(vm,_bc_make_int(v[2]));
}

int host_mem_copy(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[5];
  if(argc!=5||ints_from(args,5,v)!=0) return -1;
  const unsigned char* dp=mem_window(h,v[0],v[1],v[4]);
  if(!dp) return -1;
  const unsigned char* sp=mem_window(h,v[2],v[3],v[4]);
  if(!sp) return -1;
  memmove(dp+(size_t)v[1], sp+(size_t)v[3], (size_t)v[4]);
  return push_val(vm,_bc_make_int(v[4]));
}

int host_mem_compare(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t v[5];
  if(argc!=5||ints_from(args,5,v)!=0) return -1;
  const unsigned char* ap=mem_window(h,v[0],v[1],v[4]);
  if(!ap) return -1;
  const unsigned char* bp=mem_window(h,v[2],v[3],v[4]);
  if(!bp) return -1;
  int c = (v[4]==0)?0:memcmp(ap+(size_t)v[1],bp+(size_t)v[3],(size_t)v[4]);
  int64_t out = (c<0)?-1:(c>0)?1:0;
  return push_val(vm,_bc_make_int(out));
}

int host_mem_find_byte(struct VM* vm, int argc, Value* args){
  Host* h = vm->host;
  int64_t handle=0, bytev=0, start=0;
  if(argc!=2 && argc!=3) return -1;
  if(expect_int(&args[0],&handle)!=0||expect_int(&args[1],&bytev)!=0) return -1;
  if(argc==3 && expect_int(&args[2],&start)!=0) return -1;
  if(start<0) return -1;
  MemHandleEnt* e=mem_ent(h,handle);
  if(!e) return -1;
  if((size_t)start>e->len) return push_val(vm,_bc_make_int(-1));
  unsigned char needle=(unsigned char)(bytev&0xFF);
  const unsigned char* p=e->blk->data+e->off;
  for(size_t i=(size_t)start;i<e->len;i++){
    if(p[i]==needle) return push_val(vm,_bc_make_int((int64_t)i));
  }
  return push_val(vm,_bc_make_int(-1));
}

/* ---- Encoding helpers ---- */

int host_str_to_cstrz(struct VM* vm, int argc, Value* args){
  const char* s=NULL; size_t sl=0;
  if(argc!=1||expect_string(&args[0],&s,&sl)!=0) return -1;
  unsigned char* tmp=(unsigned char*)malloc(sl+1);
  if(!tmp) return -1;
  if(sl) memcpy(tmp,s,sl);
  tmp[sl]=0;
  Value v=_bc_make_bytes(tmp,sl+1);
  free(tmp);
  return push_val(vm,v);
}

int host_bytes_cstrz_to_str(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0;
  if(argc!=1 && argc!=2) return -1;
  if(expect_bytes(&args[0],&b)!=0) return -1;
  if(argc==2 && expect_int(&args[1],&off)!=0) return -1;
  if(off<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off>bl) return -1;
  const unsigned char* p=_bc_bytes_data(b)+(size_t)off;
  size_t n=0;
  while((size_t)off+n<bl && p[n]!=0) n++;
  Value v=_bc_make_string((const char*)p,n);
  return push_val(vm,v);
}

int host_str_to_utf16lez(struct VM* vm, int argc, Value* args){
  const char* s=NULL; size_t sl=0;
  if(argc!=1||expect_string(&args[0],&s,&sl)!=0) return -1;
  Value v=utf8_to_utf16lez(s,sl);
  if(v.type!=VAL_BYTES) return -1;
  return push_val(vm,v);
}

int host_bytes_utf16lez_to_str(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0, maxu16=0;
  if(argc!=1 && argc!=2 && argc!=3) return -1;
  if(expect_bytes(&args[0],&b)!=0) return -1;
  if(argc>=2 && expect_int(&args[1],&off)!=0) return -1;
  if(argc==3 && expect_int(&args[2],&maxu16)!=0) return -1;
  if(off<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off>bl) return -1;
  if(((size_t)off)%2!=0) return -1;
  if(maxu16<=0) maxu16 = 0x7FFFFFFF;
  const unsigned char* p=_bc_bytes_data(b)+(size_t)off;
  size_t avail = bl-(size_t)off;
  Value v = utf16lez_to_utf8(p,avail,(size_t)maxu16);
  if(v.type!=VAL_STRING) return -1;
  return push_val(vm,v);
}

int host_str_to_utf8_bytes(struct VM* vm, int argc, Value* args){
  const char* s=NULL; size_t sl=0;
  if(argc!=1||expect_string(&args[0],&s,&sl)!=0) return -1;
  Value v=_bc_make_bytes((const unsigned char*)s,sl);
  return push_val(vm,v);
}

int host_bytes_utf8_to_str(struct VM* vm, int argc, Value* args){
  const BcBytes* b=NULL; int64_t off=0, len=-1;
  if(argc!=1 && argc!=2 && argc!=3) return -1;
  if(expect_bytes(&args[0],&b)!=0) return -1;
  if(argc>=2 && expect_int(&args[1],&off)!=0) return -1;
  if(argc==3 && expect_int(&args[2],&len)!=0) return -1;
  if(off<0) return -1;
  size_t bl=_bc_bytes_len(b);
  if((size_t)off>bl) return -1;
  size_t n = (len<0)? (bl-(size_t)off) : (size_t)len;
  if((size_t)off+n>bl) return -1;
  const char* p=(const char*)_bc_bytes_data(b)+(size_t)off;
  Value v=_bc_make_string(p,n);
  return push_val(vm,v);
}

/* ---- System helpers ---- */
int host_sys_ptr_size(struct VM* vm, int argc, Value* args){
  (void)args; if(argc!=0) return -1;
  return push_val(vm,_bc_make_int((int64_t)sizeof(void*)));
}

int host_sys_os_name(struct VM* vm, int argc, Value* args){
  (void)args; if(argc!=0) return -1;
#ifdef _WIN32
  const char* n="windows";
#else
  const char* n="linux";
#endif
  return push_val(vm,_bc_make_string(n,strlen(n)));
}
