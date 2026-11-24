#include "vm_internal.h"
#include <stdio.h>
#include "debug.h"

static int ensure_num(Value* a, Value* b, int* is_float){
    *is_float = 0;
    if ((a->type == VAL_FLOAT) || (b->type == VAL_FLOAT)) *is_float = 1;
    if ((a->type == VAL_INT || a->type == VAL_FLOAT) &&
        (b->type == VAL_INT || b->type == VAL_FLOAT)) return 1;
    return 0;
}



/* ===== Procedures (dynamic) ===== */

static int proc_find_slot(struct VM* vm, uint16_t id, int* out_free){
    if (out_free) *out_free = -1;
    if (!vm) return -1;
    int start = (int)(id % BCVM_MAX_PROCS);
    for (int i=0;i<BCVM_MAX_PROCS;i++){
        int idx = (start + i) % BCVM_MAX_PROCS;
        struct ProcEnt* e = &vm->procs[idx];
        if (e->used == 1 && e->id == id) return idx;
        if (e->used == 0){
            if (out_free && *out_free < 0) *out_free = idx;
            return -1;
        }
        if (e->used == 2){
            if (out_free && *out_free < 0) *out_free = idx;
        }
    }
    return -1;
}

static int proc_set(struct VM* vm, uint16_t id, uint8_t argc, uint32_t addr, const Bytecode* bc, Bytecode* owned, uint16_t name_str){
    int free_idx = -1;
    int idx = proc_find_slot(vm, id, &free_idx);
    if (idx >= 0){
        if (vm->procs[idx].owned_bc){
            bc_free(vm->procs[idx].owned_bc);
            free(vm->procs[idx].owned_bc);
        }
        vm->procs[idx].argc = argc;
        vm->procs[idx].addr = addr;
        vm->procs[idx].bc = bc;
        vm->procs[idx].owned_bc = owned;
        vm->procs[idx].name_str = name_str;
        return 0;
    }
    if (free_idx < 0) return -1;
    vm->procs[free_idx].id = id;
    vm->procs[free_idx].argc = argc;
    vm->procs[free_idx].addr = addr;
    vm->procs[free_idx].bc = bc;
    vm->procs[free_idx].owned_bc = owned;
    vm->procs[free_idx].name_str = name_str;
    vm->procs[free_idx].used = 1;
    return 0;
}

static int proc_get(struct VM* vm, uint16_t id, struct ProcEnt** out){
    int idx = proc_find_slot(vm, id, NULL);
    if (idx < 0) return -1;
    if (out) *out = &vm->procs[idx];
    return 0;
}

static int proc_del(struct VM* vm, uint16_t id){
    int idx = proc_find_slot(vm, id, NULL);
    if (idx < 0) return -1;
    if (vm->procs[idx].owned_bc){
        bc_free(vm->procs[idx].owned_bc);
        free(vm->procs[idx].owned_bc);
    }
    vm->procs[idx].used = 2;
    vm->procs[idx].bc = NULL;
    vm->procs[idx].owned_bc = NULL;
    vm->procs[idx].name_str = 0xFFFF;
    return 0;
}


int vm_proc_import(struct VM* vm, uint16_t id, uint8_t argc, const uint8_t* bc_blob, size_t bc_len){
    if (!vm || !bc_blob || bc_len < 8) { set_error(vm, BCERR_BC_FORMAT); return -1; }
    /* Scope last_error to the imported job: the supervisor reads the error
       code of THIS module right after invoke, so stale codes must not leak. */
    vm->last_error = 0;
    Bytecode* mod = (Bytecode*)calloc(1, sizeof(Bytecode));
    if (!mod) { set_error(vm, BCERR_OOM); return -1; }
    if (!bc_load_mem(bc_blob, bc_len, mod)){
        bc_free(mod);
        free(mod);
        set_error(vm, BCERR_BC_FORMAT);
        return -1;
    }
    uint16_t name_str = 0xFFFF;
    bc_proc_name_idx(mod, id, &name_str);
    if (proc_set(vm, id, argc, 0, mod, mod, name_str) != 0){
        bc_free(mod);
        free(mod);
        set_error(vm, BCERR_PROC_TABLE_FULL);
        return -1;
    }
    return 0;
}

int bcvm_proc_clear(struct VM* vm, uint16_t min_id, uint16_t max_id){
    if (!vm) return 0;
    int removed = 0;
    for (int i = 0; i < BCVM_MAX_PROCS; i++){
        struct ProcEnt* e = &vm->procs[i];
        if (e->used == 1 && e->id >= min_id && e->id <= max_id){
            if (e->owned_bc){
                bc_free(e->owned_bc);
                free(e->owned_bc);
            }
            e->used = 2;
            e->bc = NULL;
            e->owned_bc = NULL;
            e->name_str = 0xFFFF;
            removed++;
        }
    }
    return removed;
}

/* GBL_CLEAR(lo, hi): reset a globals range to nil (values freed).
 * Long-running hosts (the CUBE agent) call this after each imported job:
 * job modules live in globals [0..127] and must never read a stale typed
 * value left by a previous job (a 127-global module once crashed instantly
 * on a loaded agent because a leftover slot had the wrong type). */
int bcvm_gbl_clear(struct VM* vm, int lo, int hi){
    if (!vm) return 0;
    int cleared = 0;
    if (lo < 0) lo = 0;
    if (hi < lo) return 0;
    if (hi >= BCVM_MAX_GLOBALS) hi = BCVM_MAX_GLOBALS - 1;
    for (int i = lo; i <= hi; i++){
        if (vm->globals[i].type != VAL_NIL){
            value_free(&vm->globals[i]);
            cleared++;
        }
    }
    return cleared;
}


/* Switch the executing module. target == current module => no-op. */
void vm_set_module(struct VM* vm, const Bytecode* target){
    if (!vm || !target) return;
    if (vm->bc != target){
        vm->bc = target;
    }
    vm->code_end = vm->bc->code + vm->bc->code_size;
}

static int unwind_proc(struct VM* vm, int code){
    if (!vm || vm->fp <= 0) return -1;
    struct CallFrame* fr = &vm->frames[vm->fp-1];

    /* free all values in current frame */
    for (int i = fr->base_sp; i < vm->sp; i++){
        value_free(&vm->stack[i]);
    }
    vm->sp = fr->base_sp;
    vm->fp--;
        if (fr->caller_bc) vm_set_module(vm, fr->caller_bc);

    /* Print hook recursion guard: PROC 2 is invoked as discard_ret. */
    if (fr->proc_id == 2 && fr->discard_ret && vm->print_hook_depth > 0) {
        vm->print_hook_depth--;
    }

    /* resume after CALLP */
    if (fr->ret_off > vm->bc->code_size) return -1;
    vm->ip = vm->bc->code + fr->ret_off;

    /* push status + nil result (unless the frame is discard_ret) */
    if (!fr->discard_ret) {
        if (!vm_push(vm, _bc_make_int((int64_t)code))) return -1;
        if (!vm_push(vm, _bc_make_nil())) return -1;
    }
    return 0;
}

static int vm_raise(struct VM* vm, int code){
    set_error(vm, code);
    if (vm && vm->fp > 0){
        if (unwind_proc(vm, code) != 0) return -1;
        return 0;
    }
    if (vm_should_failfast(vm)) return -1;
    return 0;
}

bool vm_push(struct VM* vm, Value v){
    if (vm->sp >= BCVM_MAX_STACK) return false;
    vm->stack[vm->sp++] = v;
    return true;
}
bool vm_pop(struct VM* vm, Value* out){
    if (vm->sp <= 0) return false;
    *out = vm->stack[--vm->sp];
    return true;
}
bool vm_peek(struct VM* vm, int idx, Value* out){
    if (idx < 0 || idx >= vm->sp) return false;
    *out = vm->stack[vm->sp-1-idx];
    return true;
}

#define RETURN_ERROR(code) do { if (vm_raise(vm, (code)) < 0) return -1; else return 0; } while(0)

/* Returns from the current procedure frame with `retv` as result.
   Shared by OP_RET and OP_HALT-in-frame. */
static int vm_ret_frame(struct VM* vm, Value retv){
    struct CallFrame* fr = &vm->frames[vm->fp-1];

    /* free remaining values in frame (locals + args) */
    for (int i = fr->base_sp; i < vm->sp; i++){
        value_free(&vm->stack[i]);
    }
    vm->sp = fr->base_sp;
    vm->fp--;
    if (fr->caller_bc) vm_set_module(vm, fr->caller_bc);

    if (fr->ret_off > vm->bc->code_size){ value_free(&retv); return -1; }
    vm->ip = vm->bc->code + fr->ret_off;

    /* Print hook recursion guard: PROC 2 is invoked as discard_ret. */
    if (fr->proc_id == 2 && fr->discard_ret && vm->print_hook_depth > 0) {
        vm->print_hook_depth--;
    }

    /* FFI dispatch-hook frames bookkeeping: drop the reentrancy depth so the
       hook fires again on the next (non-nested) call. */
    if (fr->hook_slot > 0 && vm->host) {
        host_hook_depth_leave(vm->host, fr->hook_slot - 1);
    }

    if (!fr->discard_ret) {
        if (!fr->hook_ret) {
            if (!vm_push(vm, _bc_make_int(0))){ value_free(&retv); return -1; }
        }
        if (!vm_push(vm, retv)){ value_free(&retv); return -1; }
    } else {
        /* Fire-and-forget call (used by PROC 2 print hook). */
        value_free(&retv);
    }
    return 0;
}



/* OP_ADD/SUB/MUL/DIV: pop b,a; arithmetically combine; push the result.
   Called with op == OP_ADD..OP_DIV and returns tails the VM error code the
   caller must report (0 = ok). Keep in one place: the four opcodes share
   operand checks, int/float promotion and result pushes. */
#if defined(__GNUC__) || defined(__clang__)
#define VM_NOINLINE __attribute__((noinline))
#else
#define VM_NOINLINE
#endif

/* noinline: with LTO, an inlineable copy would be duplicated into each of
   the four case labels and INCREASE the text size (verified). */
static int VM_NOINLINE vm_arith(struct VM* vm, uint8_t op){
    Value b,a;
    if (!vm_pop(vm,&b) || !vm_pop(vm,&a)){ return BCERR_STACK_UNDER; }
    int isf;
    if (!ensure_num(&a,&b,&isf)){ value_free(&a); value_free(&b); return BCERR_TYPE; }
    if (op==OP_DIV && ((b.type==VAL_INT && b.as.i==0) ||
                       (b.type==VAL_FLOAT && b.as.f==0.0))){
        value_free(&a); value_free(&b); return BCERR_DIV_ZERO;
    }
    Value r;
    if (isf){
        double x=(a.type==VAL_FLOAT?a.as.f:(double)a.as.i);
        double y=(b.type==VAL_FLOAT?b.as.f:(double)b.as.i);
        double z = (op==OP_ADD)?(x+y):(op==OP_SUB)?(x-y):(op==OP_MUL)?(x*y):(x/y);
        r = _bc_make_float(z);
    } else {
        int64_t x=a.as.i, y=b.as.i;
        int64_t z = (op==OP_ADD)?(x+y):(op==OP_SUB)?(x-y):(op==OP_MUL)?(x*y):(x/y);
        r = _bc_make_int(z);
    }
    value_free(&a); value_free(&b);
    if (!vm_push(vm,r)){ return BCERR_STACK_OVER; }
    return 0;
}

/* ===== Operand readers / shared step helpers =====
   Every little helpers below dedupe the bounds-checked operand reads and
   the push/pop ceremonies that used to be repeated per opcode arm of
   vm_step_once. They only read/advance vm->ip or touch the stack; error
   POLICY stays identical (the arm still raises the same BCERR_*). */

static int rd_u16(struct VM* vm, uint16_t* out){
    if (vm->ip + 2 > vm->code_end) return -1;
    *out = (uint16_t)(vm->ip[0] | (vm->ip[1]<<8));
    vm->ip += 2;
    return 0;
}

static int rd_u32(struct VM* vm, uint32_t* out){
    if (vm->ip + 4 > vm->code_end) return -1;
    *out = (uint32_t)(vm->ip[0] | (vm->ip[1]<<8) | (vm->ip[2]<<16) | ((uint32_t)vm->ip[3]<<24));
    vm->ip += 4;
    return 0;
}

static int rd_u8(struct VM* vm, uint8_t* out){
    if (vm->ip >= vm->code_end) return -1;
    *out = *vm->ip++;
    return 0;
}

/* Relative jump (operands already consumed): -1 outside the code section. */
static int jump_rel(struct VM* vm, int32_t rel){
    const uint8_t* target = vm->ip + rel;
    if (target < vm->bc->code || target > vm->code_end) return -1;
    vm->ip = target;
    return 0;
}

/* OP_PUSH*-style helper: push a pool value refcounted via value_copy. */
static int push_poolval(struct VM* vm, const Value* src){
    Value cp; cp.type = VAL_NIL;
    if (!value_copy(&cp, src)) return -2;             /* OOM */
    if (!vm_push(vm, cp)){ value_free(&cp); return -1; } /* stack over */
    return 0;
}

/* Push a freshly-built string; ownership moves to the stack. */
static int push_ownstr(struct VM* vm, BcString* st){
    if (!st) return -2;
    Value v; v.type = VAL_STRING; v.as.s = st;
    if (!vm_push(vm, v)){ value_free(&v); return -1; }
    return 0;
}

/* Push a new string built from a C string. */
static int push_newstr(struct VM* vm, const char* s){
    return push_ownstr(vm, _bc_str_from_c(s));
}

/* The VAL_* -> small int id used by OP_TYPE / OP_ISTYPE. */
static int64_t val_type_id(ValueType t){
    switch (t) {
        case VAL_INT:    return 1;
        case VAL_FLOAT:  return 2;
        case VAL_STRING: return 3;
        case VAL_BOOL:   return 4;
        case VAL_BYTES:  return 5;
        default:         return 0;
    }
}

/* Comparison core for OP_EQ/NEQ/LT/LE/GT/GE: strings compare with strcmp,
   numbers as doubles; returns -1/0/1 or 2 on type error. */
static int cmp_three_way(Value* a, Value* b, int* err){
    *err = 0;
    if (a->type==VAL_STRING && b->type==VAL_STRING){
        int c = strcmp(_bc_str_cstr(a->as.s), _bc_str_cstr(b->as.s));
        return (c<0)?-1:(c>0)?1:0;
    }
    int isf;
    if (!ensure_num(a, b, &isf)){ *err = 1; return 0; }
    double x=(a->type==VAL_FLOAT?a->as.f:(double)a->as.i);
    double y=(b->type==VAL_FLOAT?b->as.f:(double)b->as.i);
    return (x<y)?-1:(x>y)?1:0;
}

static bool cmp_apply(uint8_t op, int c){
    switch (op) {
        case OP_EQ:  return c == 0;
        case OP_NEQ: return c != 0;
        case OP_LT:  return c < 0;
        case OP_LE:  return c <= 0;
        case OP_GT:  return c > 0;
        default:     return c >= 0;
    }
}

/* (cat,key) cfg keys: 0 ok, -1 underflow, -2 type (values freed). */
static int cfg_pop_keys(struct VM* vm, Value* catv, Value* keyv){
    if (!vm_pop(vm,catv) || !vm_pop(vm,keyv)) return -1;
    if (catv->type==VAL_INT && keyv->type==VAL_INT) return 0;
    value_free(catv); value_free(keyv);
    return -2;
}

/* CALLP soft-failure: status int + nil, with the error recorded. */
static int callp_push_error(struct VM* vm, int err){
    set_error(vm, err);
    if (!vm_push(vm, _bc_make_int((int64_t)err))) return -1;
    if (!vm_push(vm, _bc_make_nil())) return -1;
    return 0;
}

int vm_step_once(struct VM* vm){
    if (vm->ip >= vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
    uint8_t op = *vm->ip++;

    switch (op) {
    case OP_NOP: break;
    case OP_HALT:
        /* Top-level HALT stops the VM. Inside a procedure frame (e.g. a
           dynamically imported module invoked via CALLP), HALT instead
           returns from the frame with a nil result, so a misbehaving or
           imported payload can never terminate the host program. */
        if (vm->fp > 0){
            if (vm_ret_frame(vm, _bc_make_nil()) != 0){ RETURN_ERROR(BCERR_PROC_OOB); }
        } else {
            return 1;
        }
        break;

    case OP_PUSHNIL: {
        Value nv; nv.type = VAL_NIL; nv.as.i = 0;
        if (!vm_push(vm, nv)){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

case OP_PUSHI: {
        uint16_t idx;
        if (rd_u16(vm,&idx)) RETURN_ERROR(BCERR_CODE_OOB);
        if (idx >= vm->bc->n_ints) RETURN_ERROR(BCERR_CONST_OOB);
        if (!vm_push(vm, _bc_make_int(vm->bc->int_pool[idx]))) RETURN_ERROR(BCERR_STACK_OVER);
    } break;

    case OP_PUSHF: {
        uint16_t idx;
        if (rd_u16(vm,&idx)) RETURN_ERROR(BCERR_CODE_OOB);
        if (idx >= vm->bc->n_floats) RETURN_ERROR(BCERR_CONST_OOB);
        if (!vm_push(vm, _bc_make_float(vm->bc->float_pool[idx]))) RETURN_ERROR(BCERR_STACK_OVER);
    } break;

    case OP_PUSHS: {
        uint16_t idx;
        if (rd_u16(vm,&idx)) RETURN_ERROR(BCERR_CODE_OOB);
        if (idx >= vm->bc->n_strings) RETURN_ERROR(BCERR_CONST_OOB);
        Value v; v.type=VAL_STRING; v.as.s = vm->bc->str_pool[idx];
        int rc = push_poolval(vm, &v);
        if (rc == -1) RETURN_ERROR(BCERR_STACK_OVER);
        if (rc) RETURN_ERROR(BCERR_OOM);
    } break;

    case OP_POP: {
        Value v; if (!vm_pop(vm, &v)){ RETURN_ERROR(BCERR_STACK_UNDER); } value_free(&v);
    } break;

    case OP_DUP: {
        Value v; if (!vm_peek(vm, 0, &v)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        int rc = push_poolval(vm, &v);
        if (rc == -1) RETURN_ERROR(BCERR_STACK_OVER);
        if (rc) RETURN_ERROR(BCERR_OOM);
    } break;

    case OP_LOADG: {
        uint16_t idx;
        if (rd_u16(vm,&idx)) RETURN_ERROR(BCERR_CODE_OOB);
        if (idx >= BCVM_MAX_GLOBALS) RETURN_ERROR(BCERR_CONST_OOB);
        int rc = push_poolval(vm, &vm->globals[idx]);
        if (rc == -1) RETURN_ERROR(BCERR_STACK_OVER);
        if (rc) RETURN_ERROR(BCERR_OOM);
    } break;

    case OP_STOREG: {
        uint16_t idx;
        if (rd_u16(vm,&idx)) RETURN_ERROR(BCERR_CODE_OOB);
        if (idx >= BCVM_MAX_GLOBALS) RETURN_ERROR(BCERR_CONST_OOB);
        Value v; if (!vm_pop(vm, &v)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        value_free(&vm->globals[idx]);
        vm->globals[idx] = v;
    } break;

    case OP_ADD:
    case OP_SUB:
    case OP_MUL:
    case OP_DIV: {
        int ec = vm_arith(vm, op);
        if (ec){ RETURN_ERROR(ec); }
    } break;

    case OP_EQ:
    case OP_NEQ:
    case OP_LT:
    case OP_LE:
    case OP_GT:
    case OP_GE: {
        Value b,a; if (!vm_pop(vm,&b) || !vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        int err=0, c = cmp_three_way(&a, &b, &err);
        value_free(&a); value_free(&b);
        if (err){ RETURN_ERROR(BCERR_TYPE); }
        if (!vm_push(vm, cmp_apply(op,c) ? _bc_make_bool_true() : _bc_make_bool_false())){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_CONCAT: {
        Value b,a; if (!vm_pop(vm,&b) || !vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        if (a.type!=VAL_STRING || b.type!=VAL_STRING){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_TYPE); }
        BcString* c = _bc_str_concat(a.as.s, b.as.s);
        value_free(&a); value_free(&b);
        int rc = push_ownstr(vm, c);
        if (rc == -1) RETURN_ERROR(BCERR_STACK_OVER);
        if (rc) RETURN_ERROR(BCERR_HOSTCALL);
    } break;

    case OP_TOINT: {
        Value a; if (!vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        if (a.type==VAL_INT){ if (!vm_push(vm, a)){ value_free(&a); RETURN_ERROR(BCERR_STACK_OVER); } break; }
        if (a.type==VAL_FLOAT){ int64_t i = (int64_t)a.as.f; value_free(&a); if (!vm_push(vm, _bc_make_int(i))){ RETURN_ERROR(BCERR_STACK_OVER); } break; }
        if (a.type==VAL_BOOL){ int64_t i = a.as.b ? 1 : 0; value_free(&a); if (!vm_push(vm, _bc_make_int(i))){ RETURN_ERROR(BCERR_STACK_OVER); } break; }
        value_free(&a); RETURN_ERROR(BCERR_TYPE);
    } break;

    case OP_TOFLT: {
        Value a; if (!vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        if (a.type==VAL_FLOAT){ if (!vm_push(vm, a)){ value_free(&a); RETURN_ERROR(BCERR_STACK_OVER); } break; }
        if (a.type==VAL_INT){ double f = (double)a.as.i; value_free(&a); if (!vm_push(vm, _bc_make_float(f))){ RETURN_ERROR(BCERR_STACK_OVER); } break; }
        if (a.type==VAL_BOOL){ double f = a.as.b ? 1.0 : 0.0; value_free(&a); if (!vm_push(vm, _bc_make_float(f))){ RETURN_ERROR(BCERR_STACK_OVER); } break; }
        value_free(&a); RETURN_ERROR(BCERR_TYPE);
    } break;

    case OP_TOSTR: {
        Value a; if (!vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        char buf[64];
        int rc = -3; /* TYPE by default */
        switch (a.type){
            case VAL_STRING: rc = push_poolval(vm, &a); break;
            case VAL_INT:
                snprintf(buf, sizeof(buf), "%lld", (long long)a.as.i);
                rc = push_newstr(vm, buf); break;
            case VAL_FLOAT:
                snprintf(buf, sizeof(buf), "%.9g", a.as.f);
                rc = push_newstr(vm, buf); break;
            case VAL_BOOL:  rc = push_newstr(vm, a.as.b ? "true":"false"); break;
            case VAL_NIL:   rc = push_newstr(vm, "nil"); break;
            default: break;
        }
        value_free(&a);
        if (rc == -3) RETURN_ERROR(BCERR_TYPE);
        if (rc == -1) RETURN_ERROR(BCERR_STACK_OVER);
        if (rc) RETURN_ERROR(BCERR_OOM);
    } break;

    case OP_JMP: {
        uint32_t u;
        if (rd_u32(vm,&u)) RETURN_ERROR(BCERR_CODE_OOB);
        if (jump_rel(vm,(int32_t)u)) RETURN_ERROR(BCERR_CODE_OOB);
    } break;

    case OP_JT:
    case OP_JF: {
        uint32_t u;
        if (rd_u32(vm,&u)) RETURN_ERROR(BCERR_CODE_OOB);
        Value a; if (!vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        bool cond=false; (void)value_to_bool(&a, &cond); value_free(&a);
        if ((op == OP_JT) ? cond : !cond){
            if (jump_rel(vm,(int32_t)u)) RETURN_ERROR(BCERR_CODE_OOB);
        }
    } break;

    case OP_HOST: {
        uint16_t id; uint8_t argc;
        if (rd_u16(vm,&id)) RETURN_ERROR(BCERR_CODE_OOB);
        if (rd_u8(vm,&argc)) RETURN_ERROR(BCERR_CODE_OOB);
        if (argc > BCVM_MAX_HOSTCALL_ARGS){ RETURN_ERROR(BCERR_CONST_OOB); }
        int rc = host_call(vm->host, vm, id, argc);
        if (rc != 0){ 
#ifdef DEBUG
            printf("Host call error for id %d\n", id);
#endif
            RETURN_ERROR(BCERR_HOSTCALL);
        }


    } break;

    case OP_TYPE: {
        Value v; if (!vm_pop(vm, &v)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        int64_t t = val_type_id(v.type);
        value_free(&v);
        if (!vm_push(vm, _bc_make_int(t))){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    

case OP_ISTYPE: {
    Value expv, v;
    if (!vm_pop(vm, &expv) || !vm_pop(vm, &v)){ value_free(&expv); value_free(&v); RETURN_ERROR(BCERR_STACK_UNDER); }
    if (expv.type != VAL_INT){ value_free(&expv); value_free(&v); RETURN_ERROR(BCERR_TYPE); }
    int64_t expected = expv.as.i;
    int64_t t = val_type_id(v.type);
    value_free(&expv); value_free(&v);
    Value out = (t == expected) ? _bc_make_bool_true() : _bc_make_bool_false();
    if (!vm_push(vm, out)){ RETURN_ERROR(BCERR_STACK_OVER); }
} break;

case OP_PROCSET: {
    uint16_t proc_id; uint8_t argc; uint32_t addr;
    if (rd_u16(vm,&proc_id)) RETURN_ERROR(BCERR_CODE_OOB);
    if (rd_u8(vm,&argc)) RETURN_ERROR(BCERR_CODE_OOB);
    if (rd_u32(vm,&addr)) RETURN_ERROR(BCERR_CODE_OOB);
    if (addr >= vm->bc->code_size){ RETURN_ERROR(BCERR_PROC_OOB); }
    if (proc_id < 100) {
        /* Reserved system range (0–99). Allowed but potentially dangerous. */
        fprintf(stderr, "[proc] warning: PROCSET reserved proc id %u\n", (unsigned)proc_id);
    }
    /* Bind the proc to the current module (vm->bc) so calls remain stable even
       if invoked from another imported module later. Attach the proc name
       declared in this module (format v2 name map) when present. */
    uint16_t name_str = 0xFFFF;
    bc_proc_name_idx(vm->bc, proc_id, &name_str);
    if (proc_set(vm, proc_id, argc, addr, vm->bc, NULL, name_str) != 0){ RETURN_ERROR(BCERR_PROC_TABLE_FULL); }
} break;

case OP_PROCDEL: {
    uint16_t proc_id;
    if (rd_u16(vm,&proc_id)) RETURN_ERROR(BCERR_CODE_OOB);
    if (proc_id < 100) {
        fprintf(stderr, "[proc] warning: PROCDEL reserved proc id %u\n", (unsigned)proc_id);
    }
    (void)proc_del(vm, proc_id);
} break;

case OP_CALLP: {
        BCVM_DBG("CALLP");
    uint16_t proc_id; uint8_t argc;
    if (rd_u16(vm,&proc_id)) RETURN_ERROR(BCERR_CODE_OOB);
    if (rd_u8(vm,&argc)) RETURN_ERROR(BCERR_CODE_OOB);
    struct ProcEnt* pe = NULL;
    if (proc_get(vm, proc_id, &pe) != 0){
        if (callp_push_error(vm, BCERR_PROC_NOTFOUND)) RETURN_ERROR(BCERR_STACK_OVER);
        break;
    }
    if (argc != pe->argc){
        if (callp_push_error(vm, BCERR_PROC_BADARGS)) RETURN_ERROR(BCERR_STACK_OVER);
        break;
    }
    if (argc > vm->sp){ RETURN_ERROR(BCERR_STACK_UNDER); }
    if (vm->fp >= BCVM_MAX_FRAMES){ RETURN_ERROR(BCERR_PROC_STACK_OVER); }

    /* pop args into tmp (preserve order) */
    Value* tmp = NULL;
    if (argc > 0){
        tmp = (Value*)calloc(argc, sizeof(Value));
        if (!tmp){ RETURN_ERROR(BCERR_OOM); }
        for (int i=(int)argc-1;i>=0;i--){
            if (!vm_pop(vm, &tmp[i])){ free(tmp); RETURN_ERROR(BCERR_STACK_UNDER); }
        }
    }

    int base_sp = vm->sp;

    /* push args for callee */
    for (uint8_t i=0;i<argc;i++){
        if (!vm_push(vm, tmp[i])){
            /* rollback pushed args */
            for (int k=base_sp; k<vm->sp; k++) value_free(&vm->stack[k]);
            vm->sp = base_sp;
            /* free remaining tmp values not pushed */
            for (int r=i; r<(int)argc; r++) value_free(&tmp[r]);
            free(tmp);
            RETURN_ERROR(BCERR_STACK_OVER);
        }
        tmp[i].type = VAL_NIL; /* moved */
    }
    free(tmp);

    /* save frame and jump */
    struct CallFrame* fr = &vm->frames[vm->fp++];
    fr->proc_id = proc_id;
    fr->argc = argc;
    fr->base_sp = base_sp;
    fr->ret_off = (uint32_t)(vm->ip - vm->bc->code);
        fr->caller_bc = vm->bc; /* resume after CALLP operands */
    fr->discard_ret = 0;
    if (pe->bc) vm_set_module(vm, pe->bc);
        vm->ip = vm->bc->code + pe->addr;
} break;

case OP_ARG: {
    uint8_t idx;
    if (rd_u8(vm,&idx)) RETURN_ERROR(BCERR_CODE_OOB);
    if (vm->fp <= 0){ RETURN_ERROR(BCERR_PROC_NOFRAME); }
    struct CallFrame* fr = &vm->frames[vm->fp-1];
    if (idx >= fr->argc){ RETURN_ERROR(BCERR_PROC_BADARGS); }
    Value* src = &vm->stack[fr->base_sp + idx];
    Value cp; cp.type = VAL_NIL;
    if (!value_copy(&cp, src)){ RETURN_ERROR(BCERR_OOM); }
    if (!vm_push(vm, cp)){ value_free(&cp); RETURN_ERROR(BCERR_STACK_OVER); }
} break;

case OP_RET: {
        BCVM_DBG("RET");
    if (vm->fp <= 0){ RETURN_ERROR(BCERR_PROC_NOFRAME); }
    struct CallFrame* fr = &vm->frames[vm->fp-1];

    /* optional return value: only if something beyond args exists */
    Value retv = _bc_make_nil();
    if (vm->sp > fr->base_sp + fr->argc){
        if (!vm_pop(vm, &retv)){ RETURN_ERROR(BCERR_STACK_UNDER); }
    }

    /* vm_ret_frame consumes retv on every path (pushes or frees it) */
    if (vm_ret_frame(vm, retv) != 0){ RETURN_ERROR(BCERR_PROC_OOB); }
} break;

case OP_SWAP: {
    Value a,b;
    if (!vm_pop(vm,&a) || !vm_pop(vm,&b)){ RETURN_ERROR(BCERR_STACK_UNDER); }
    if (!vm_push(vm, a) || !vm_push(vm, b)){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_STACK_OVER); }
} break;

case OP_RAISE: {
    Value cv;
    if (!vm_pop(vm,&cv)){ RETURN_ERROR(BCERR_STACK_UNDER); }
    if (cv.type != VAL_INT){ value_free(&cv); RETURN_ERROR(BCERR_TYPE); }
    int code = (int)cv.as.i;
    value_free(&cv);
    if (vm_raise(vm, code) < 0) return -1;
} break;

case OP_GETERR: {
        if (!vm_push(vm, _bc_make_int((int64_t)vm->last_error))){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    /* ===== CFG ops ===== */
    case OP_CFG_SET: {
        Value catv,keyv,valv;
        int rc = cfg_pop_keys(vm,&catv,&keyv);
        if (rc == -1) RETURN_ERROR(BCERR_STACK_UNDER);
        if (rc) RETURN_ERROR(BCERR_TYPE);
        if (!vm_pop(vm,&valv)){ value_free(&catv); value_free(&keyv); RETURN_ERROR(BCERR_STACK_UNDER); }
        uint32_t cat = (uint32_t)(catv.as.i & 0xFFFFFFFF);
        uint32_t key = (uint32_t)(keyv.as.i & 0xFFFFFFFF);
        rc = cfg_set(vm, cat, key, &valv);
        value_free(&valv); value_free(&keyv); value_free(&catv);
        if (rc) RETURN_ERROR(BCERR_CFG_OVERFLOW);
    } break;

    case OP_CFG_GET: {
        Value catv,keyv;
        int rc = cfg_pop_keys(vm,&catv,&keyv);
        if (rc == -1) RETURN_ERROR(BCERR_STACK_UNDER);
        if (rc) RETURN_ERROR(BCERR_TYPE);
        uint32_t cat = (uint32_t)(catv.as.i & 0xFFFFFFFF);
        uint32_t key = (uint32_t)(keyv.as.i & 0xFFFFFFFF);
        Value out; out.type = VAL_NIL;
        int g = cfg_get(vm, cat, key, &out);
        value_free(&keyv); value_free(&catv);
        if (g){ RETURN_ERROR(BCERR_CFG_NOTFOUND); }
        if (!vm_push(vm, out)){ value_free(&out); RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_CFG_DEL: {
        Value catv,keyv;
        int rc = cfg_pop_keys(vm,&catv,&keyv);
        if (rc == -1) RETURN_ERROR(BCERR_STACK_UNDER);
        if (rc) RETURN_ERROR(BCERR_TYPE);
        uint32_t cat = (uint32_t)(catv.as.i & 0xFFFFFFFF);
        uint32_t key = (uint32_t)(keyv.as.i & 0xFFFFFFFF);
        rc = cfg_del(vm, cat, key);
        value_free(&keyv); value_free(&catv);
        if (rc) RETURN_ERROR(BCERR_CFG_NOTFOUND);
    } break;

    case OP_CFG_HAS: {
        Value catv,keyv;
        int rc = cfg_pop_keys(vm,&catv,&keyv);
        if (rc == -1) RETURN_ERROR(BCERR_STACK_UNDER);
        if (rc) RETURN_ERROR(BCERR_TYPE);
        uint32_t cat = (uint32_t)(catv.as.i & 0xFFFFFFFF);
        uint32_t key = (uint32_t)(keyv.as.i & 0xFFFFFFFF);
        int has = cfg_find(vm, cat, key) ? 1 : 0;
        value_free(&keyv); value_free(&catv);
        if (!vm_push(vm, _bc_make_int((int64_t)has))){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    default:
        RETURN_ERROR(BCERR_UNSUPPORTED);
    }

    return 0;
}

int bcvm_get_last_error(VM* vm) {
    if (!vm) return -1;
    return vm->last_error;
}
