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

static int proc_set(struct VM* vm, uint16_t id, uint8_t argc, uint32_t addr, const Bytecode* bc, Bytecode* owned){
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
        return 0;
    }
    if (free_idx < 0) return -1;
    vm->procs[free_idx].id = id;
    vm->procs[free_idx].argc = argc;
    vm->procs[free_idx].addr = addr;
    vm->procs[free_idx].bc = bc;
    vm->procs[free_idx].owned_bc = owned;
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
    if (proc_set(vm, id, argc, 0, mod, mod) != 0){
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
            removed++;
        }
    }
    return removed;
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
        if (fr->caller_bc) { vm->bc = fr->caller_bc; vm->code_end = vm->bc->code + vm->bc->code_size; }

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
    if (fr->caller_bc) { vm->bc = fr->caller_bc; vm->code_end = vm->bc->code + vm->bc->code_size; }

    if (fr->ret_off > vm->bc->code_size){ value_free(&retv); return -1; }
    vm->ip = vm->bc->code + fr->ret_off;

    /* Print hook recursion guard: PROC 2 is invoked as discard_ret. */
    if (fr->proc_id == 2 && fr->discard_ret && vm->print_hook_depth > 0) {
        vm->print_hook_depth--;
    }

    if (!fr->discard_ret) {
        if (!vm_push(vm, _bc_make_int(0))){ value_free(&retv); return -1; }
        if (!vm_push(vm, retv)){ value_free(&retv); return -1; }
    } else {
        /* Fire-and-forget call (used by PROC 2 print hook). */
        value_free(&retv);
    }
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

    case OP_PUSHI: {
        if (vm->ip + 2 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        uint16_t idx = vm->ip[0] | (vm->ip[1]<<8); vm->ip+=2;
        if (idx >= vm->bc->n_ints){ RETURN_ERROR(BCERR_CONST_OOB); }
        if (!vm_push(vm, _bc_make_int(vm->bc->int_pool[idx]))){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_PUSHF: {
        if (vm->ip + 2 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        uint16_t idx = vm->ip[0] | (vm->ip[1]<<8); vm->ip+=2;
        if (idx >= vm->bc->n_floats){ RETURN_ERROR(BCERR_CONST_OOB); }
        if (!vm_push(vm, _bc_make_float(vm->bc->float_pool[idx]))){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_PUSHS: {
        if (vm->ip + 2 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        uint16_t idx = vm->ip[0] | (vm->ip[1]<<8); vm->ip+=2;
        if (idx >= vm->bc->n_strings){ RETURN_ERROR(BCERR_CONST_OOB); }
        BcString* s = vm->bc->str_pool[idx];
        Value v; v.type=VAL_STRING; v.as.s=s; if (s) s->refcount++;
        if (!vm_push(vm, v)){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_POP: {
        Value v; if (!vm_pop(vm, &v)){ RETURN_ERROR(BCERR_STACK_UNDER); } value_free(&v);
    } break;

    case OP_DUP: {
        Value v; if (!vm_peek(vm, 0, &v)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        if (v.type == VAL_STRING && v.as.s) v.as.s->refcount++;
        if (v.type == VAL_BYTES && v.as.by) v.as.by->refcount++;
        if (!vm_push(vm, v)){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_LOADG: {
        if (vm->ip + 2 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        uint16_t idx = vm->ip[0] | (vm->ip[1]<<8); vm->ip+=2;
        if (idx >= BCVM_MAX_GLOBALS){ RETURN_ERROR(BCERR_CONST_OOB); }
        Value v = vm->globals[idx];
        if (v.type == VAL_STRING && v.as.s) v.as.s->refcount++;
        if (v.type == VAL_BYTES && v.as.by) v.as.by->refcount++;
        if (!vm_push(vm, v)){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_STOREG: {
        if (vm->ip + 2 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        uint16_t idx = vm->ip[0] | (vm->ip[1]<<8); vm->ip+=2;
        if (idx >= BCVM_MAX_GLOBALS){ RETURN_ERROR(BCERR_CONST_OOB); }
        Value v; if (!vm_pop(vm, &v)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        value_free(&vm->globals[idx]);
        vm->globals[idx] = v;
    } break;

    case OP_ADD: {
        Value b,a; if (!vm_pop(vm,&b) || !vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        int isf; if (!ensure_num(&a,&b,&isf)){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_TYPE); }
        if (isf) {
            double x=(a.type==VAL_FLOAT?a.as.f:(double)a.as.i);
            double y=(b.type==VAL_FLOAT?b.as.f:(double)b.as.i);
            if (!vm_push(vm,_bc_make_float(x+y))){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_STACK_OVER); }
        } else {
            if (!vm_push(vm, _bc_make_int(a.as.i + b.as.i))){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_STACK_OVER); }
        }
        value_free(&a); value_free(&b);
    } break;

    case OP_SUB: {
        Value b,a; if (!vm_pop(vm,&b) || !vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        int isf; if (!ensure_num(&a,&b,&isf)){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_TYPE); }
        if (isf) {
            double x=(a.type==VAL_FLOAT?a.as.f:(double)a.as.i);
            double y=(b.type==VAL_FLOAT?b.as.f:(double)b.as.i);
            if (!vm_push(vm,_bc_make_float(x-y))){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_STACK_OVER); }
        } else {
            if (!vm_push(vm, _bc_make_int(a.as.i - b.as.i))){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_STACK_OVER); }
        }
        value_free(&a); value_free(&b);
    } break;

    case OP_MUL: {
        Value b,a; if (!vm_pop(vm,&b) || !vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        int isf; if (!ensure_num(&a,&b,&isf)){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_TYPE); }
        if (isf) {
            double x=(a.type==VAL_FLOAT?a.as.f:(double)a.as.i);
            double y=(b.type==VAL_FLOAT?b.as.f:(double)b.as.i);
            if (!vm_push(vm,_bc_make_float(x*y))){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_STACK_OVER); }
        } else {
            if (!vm_push(vm, _bc_make_int(a.as.i * b.as.i))){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_STACK_OVER); }
        }
        value_free(&a); value_free(&b);
    } break;

    case OP_DIV: {
        Value b,a; if (!vm_pop(vm,&b) || !vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        int isf; if (!ensure_num(&a,&b,&isf)){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_TYPE); }
        if ((b.type==VAL_INT && b.as.i==0) || (b.type==VAL_FLOAT && b.as.f==0.0)){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_DIV_ZERO); }
        if (isf) {
            double x=(a.type==VAL_FLOAT?a.as.f:(double)a.as.i);
            double y=(b.type==VAL_FLOAT?b.as.f:(double)b.as.i);
            if (!vm_push(vm,_bc_make_float(x/y))){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_STACK_OVER); }
        } else {
            if (!vm_push(vm, _bc_make_int(a.as.i / b.as.i))){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_STACK_OVER); }
        }
        value_free(&a); value_free(&b);
    } break;

    case OP_EQ:
    case OP_NEQ:
    case OP_LT:
    case OP_LE:
    case OP_GT:
    case OP_GE: {
        Value b,a; if (!vm_pop(vm,&b) || !vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        bool res=false;
        if (a.type==VAL_STRING && b.type==VAL_STRING){
            int cmp = strcmp(_bc_str_cstr(a.as.s), _bc_str_cstr(b.as.s));
            switch (op){
                case OP_EQ: res = (cmp==0); break;
                case OP_NEQ: res = (cmp!=0); break;
                case OP_LT: res = (cmp<0); break;
                case OP_LE: res = (cmp<=0); break;
                case OP_GT: res = (cmp>0); break;
                case OP_GE: res = (cmp>=0); break;
        }
        } else {
            int isf; if (!ensure_num(&a,&b,&isf)){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_TYPE); }
            double x=(a.type==VAL_FLOAT?a.as.f:(double)a.as.i);
            double y=(b.type==VAL_FLOAT?b.as.f:(double)b.as.i);
            switch (op){
                case OP_EQ: res = (x==y); break;
                case OP_NEQ: res = (x!=y); break;
                case OP_LT: res = (x<y); break;
                case OP_LE: res = (x<=y); break;
                case OP_GT: res = (x>y); break;
                case OP_GE: res = (x>=y); break;
                default: res = false;
            }
        }
        value_free(&a); value_free(&b);
        if (!vm_push(vm, res ? _bc_make_bool_true() : _bc_make_bool_false())){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_CONCAT: {
        Value b,a; if (!vm_pop(vm,&b) || !vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        if (a.type!=VAL_STRING || b.type!=VAL_STRING){ value_free(&a); value_free(&b); RETURN_ERROR(BCERR_TYPE); }
        BcString* c = _bc_str_concat(a.as.s, b.as.s);
        value_free(&a); value_free(&b);
        if (!c){ RETURN_ERROR(BCERR_HOSTCALL); }
        Value v; v.type=VAL_STRING; v.as.s = c;
        if (!vm_push(vm, v)){ value_free(&v); RETURN_ERROR(BCERR_STACK_OVER); }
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
        BcString* s = NULL;
        char buf[64];
        switch (a.type){
            case VAL_STRING:
                if (!vm_push(vm, a)){ value_free(&a); RETURN_ERROR(BCERR_STACK_OVER); }
                break;
            case VAL_INT:
                snprintf(buf, sizeof(buf), "%lld", (long long)a.as.i);
                s = _bc_str_from_c(buf); value_free(&a);
                { Value v; v.type=VAL_STRING; v.as.s=s;
                  if (!vm_push(vm, v)){ value_free(&v); RETURN_ERROR(BCERR_STACK_OVER); } }
                break;
            case VAL_FLOAT:
                snprintf(buf, sizeof(buf), "%.9g", a.as.f);
                s = _bc_str_from_c(buf); value_free(&a);
                { Value v; v.type=VAL_STRING; v.as.s=s;
                  if (!vm_push(vm, v)){ value_free(&v); RETURN_ERROR(BCERR_STACK_OVER); } }
                break;
            case VAL_BOOL:
                s = _bc_str_from_c(a.as.b ? "true":"false"); value_free(&a);
                { Value v; v.type=VAL_STRING; v.as.s=s;
                  if (!vm_push(vm, v)){ value_free(&v); RETURN_ERROR(BCERR_STACK_OVER); } }
                break;
            case VAL_NIL:
                s = _bc_str_from_c("nil");
                { Value v; v.type=VAL_STRING; v.as.s=s;
                  if (!vm_push(vm, v)){ value_free(&v); RETURN_ERROR(BCERR_STACK_OVER); } }
                break;
            default:
                value_free(&a); RETURN_ERROR(BCERR_TYPE);
        }
    } break;

    case OP_JMP: {
        if (vm->ip + 4 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        int32_t rel = (int32_t)(vm->ip[0] | (vm->ip[1]<<8) | (vm->ip[2]<<16) | (vm->ip[3]<<24)); vm->ip+=4;
        const uint8_t* target = vm->ip + rel;
        if (target < vm->bc->code || target > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        vm->ip = target;
    } break;

    case OP_JT: {
        if (vm->ip + 4 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        int32_t rel = (int32_t)(vm->ip[0] | (vm->ip[1]<<8) | (vm->ip[2]<<16) | (vm->ip[3]<<24)); vm->ip+=4;
        Value a; if (!vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        bool cond=false; (void)value_to_bool(&a, &cond); value_free(&a);
        if (cond){
            const uint8_t* target = vm->ip + rel;
            if (target < vm->bc->code || target > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
            vm->ip = target;
        }
    } break;

    case OP_JF: {
        if (vm->ip + 4 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        int32_t rel = (int32_t)(vm->ip[0] | (vm->ip[1]<<8) | (vm->ip[2]<<16) | (vm->ip[3]<<24)); vm->ip+=4;
        Value a; if (!vm_pop(vm,&a)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        bool cond=false; (void)value_to_bool(&a, &cond); value_free(&a);
        if (!cond){
            const uint8_t* target = vm->ip + rel;
            if (target < vm->bc->code || target > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
            vm->ip = target;
        }
    } break;

    case OP_HOST: {
        if (vm->ip + 3 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        uint16_t id = vm->ip[0] | (vm->ip[1]<<8);
        uint8_t  argc = vm->ip[2];
        vm->ip += 3;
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
        int64_t t = 0;
        switch (v.type) {
            case VAL_INT:    t = 1; break;
            case VAL_FLOAT:  t = 2; break;
            case VAL_STRING: t = 3; break;
            case VAL_BOOL:   t = 4; break;
            case VAL_BYTES:  t = 5; break;
            case VAL_NIL:    t = 0; break;
            default:         t = 0; break;
        }
        value_free(&v);
        if (!vm_push(vm, _bc_make_int(t))){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    

case OP_ISTYPE: {
    Value expv, v;
    if (!vm_pop(vm, &expv) || !vm_pop(vm, &v)){ value_free(&expv); value_free(&v); RETURN_ERROR(BCERR_STACK_UNDER); }
    if (expv.type != VAL_INT){ value_free(&expv); value_free(&v); RETURN_ERROR(BCERR_TYPE); }
    int64_t expected = expv.as.i;
    int64_t t = 0;
    switch (v.type) {
        case VAL_INT:    t = 1; break;
        case VAL_FLOAT:  t = 2; break;
        case VAL_STRING: t = 3; break;
        case VAL_BOOL:   t = 4; break;
        case VAL_BYTES:  t = 5; break;
        case VAL_NIL:    t = 0; break;
        default:         t = 0; break;
    }
    value_free(&expv); value_free(&v);
    Value out = (t == expected) ? _bc_make_bool_true() : _bc_make_bool_false();
    if (!vm_push(vm, out)){ RETURN_ERROR(BCERR_STACK_OVER); }
} break;

case OP_PROCSET: {
    if (vm->ip + 7 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
    uint16_t proc_id = vm->ip[0] | (vm->ip[1]<<8); vm->ip += 2;
    uint8_t argc = *vm->ip++;
    uint32_t addr = (uint32_t)(vm->ip[0] | (vm->ip[1]<<8) | (vm->ip[2]<<16) | (vm->ip[3]<<24)); vm->ip += 4;
    if (addr >= vm->bc->code_size){ RETURN_ERROR(BCERR_PROC_OOB); }
    if (proc_id < 100) {
        /* Reserved system range (0–99). Allowed but potentially dangerous. */
        fprintf(stderr, "[proc] warning: PROCSET reserved proc id %u\n", (unsigned)proc_id);
    }
    /* Bind the proc to the current module (vm->bc) so calls remain stable even
       if invoked from another imported module later. */
    if (proc_set(vm, proc_id, argc, addr, vm->bc, NULL) != 0){ RETURN_ERROR(BCERR_PROC_TABLE_FULL); }
} break;

case OP_PROCDEL: {
    if (vm->ip + 2 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
    uint16_t proc_id = vm->ip[0] | (vm->ip[1]<<8); vm->ip += 2;
    if (proc_id < 100) {
        fprintf(stderr, "[proc] warning: PROCDEL reserved proc id %u\n", (unsigned)proc_id);
    }
    (void)proc_del(vm, proc_id);
} break;

case OP_CALLP: {
        BCVM_DBG("CALLP");
    if (vm->ip + 3 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
    uint16_t proc_id = vm->ip[0] | (vm->ip[1]<<8); vm->ip += 2;
    uint8_t argc = *vm->ip++;
    struct ProcEnt* pe = NULL;
    if (proc_get(vm, proc_id, &pe) != 0){
        set_error(vm, BCERR_PROC_NOTFOUND);
        if (!vm_push(vm, _bc_make_int((int64_t)BCERR_PROC_NOTFOUND))){ RETURN_ERROR(BCERR_STACK_OVER); }
        if (!vm_push(vm, _bc_make_nil())){ RETURN_ERROR(BCERR_STACK_OVER); }
        break;
    }
    if (argc != pe->argc){
        set_error(vm, BCERR_PROC_BADARGS);
        if (!vm_push(vm, _bc_make_int((int64_t)BCERR_PROC_BADARGS))){ RETURN_ERROR(BCERR_STACK_OVER); }
        if (!vm_push(vm, _bc_make_nil())){ RETURN_ERROR(BCERR_STACK_OVER); }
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
    if (pe->bc) { vm->bc = pe->bc; vm->code_end = vm->bc->code + vm->bc->code_size; }
        vm->ip = vm->bc->code + pe->addr;
} break;

case OP_ARG: {
    if (vm->ip + 1 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
    uint8_t idx = *vm->ip++;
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
        if (!vm_pop(vm,&catv) || !vm_pop(vm,&keyv) || !vm_pop(vm,&valv)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        if (catv.type!=VAL_INT || keyv.type!=VAL_INT){
            value_free(&valv); value_free(&keyv); value_free(&catv); RETURN_ERROR(BCERR_TYPE);
        }
        uint32_t cat = (uint32_t)(catv.as.i & 0xFFFFFFFF);
        uint32_t key = (uint32_t)(keyv.as.i & 0xFFFFFFFF);
        if (cfg_set(vm, cat, key, &valv)!=0){
            value_free(&valv); value_free(&keyv); value_free(&catv); RETURN_ERROR(BCERR_CFG_OVERFLOW);
        }
        value_free(&valv); value_free(&keyv); value_free(&catv);
    } break;

    case OP_CFG_GET: {
        Value catv,keyv;
        if (!vm_pop(vm,&catv) || !vm_pop(vm,&keyv)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        if (catv.type!=VAL_INT || keyv.type!=VAL_INT){ value_free(&keyv); value_free(&catv); RETURN_ERROR(BCERR_TYPE); }
        uint32_t cat = (uint32_t)(catv.as.i & 0xFFFFFFFF);
        uint32_t key = (uint32_t)(keyv.as.i & 0xFFFFFFFF);
        Value out; out.type = VAL_NIL;
        if (cfg_get(vm, cat, key, &out)!=0){ value_free(&keyv); value_free(&catv); RETURN_ERROR(BCERR_CFG_NOTFOUND); }
        value_free(&keyv); value_free(&catv);
        if (!vm_push(vm, out)){ value_free(&out); RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_CFG_DEL: {
        Value catv,keyv;
        if (!vm_pop(vm,&catv) || !vm_pop(vm,&keyv)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        if (catv.type!=VAL_INT || keyv.type!=VAL_INT){ value_free(&keyv); value_free(&catv); RETURN_ERROR(BCERR_TYPE); }
        uint32_t cat = (uint32_t)(catv.as.i & 0xFFFFFFFF);
        uint32_t key = (uint32_t)(keyv.as.i & 0xFFFFFFFF);
        if (cfg_del(vm, cat, key)!=0){ value_free(&keyv); value_free(&catv); RETURN_ERROR(BCERR_CFG_NOTFOUND); }
        value_free(&keyv); value_free(&catv);
    } break;

    case OP_CFG_HAS: {
        Value catv,keyv;
        if (!vm_pop(vm,&catv) || !vm_pop(vm,&keyv)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        if (catv.type!=VAL_INT || keyv.type!=VAL_INT){ value_free(&keyv); value_free(&catv); RETURN_ERROR(BCERR_TYPE); }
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
