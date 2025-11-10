#include "vm_internal.h"
#include <stdio.h>

static int ensure_num(Value* a, Value* b, int* is_float){
    *is_float = 0;
    if ((a->type == VAL_FLOAT) || (b->type == VAL_FLOAT)) *is_float = 1;
    if ((a->type == VAL_INT || a->type == VAL_FLOAT) &&
        (b->type == VAL_INT || b->type == VAL_FLOAT)) return 1;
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

#define RETURN_ERROR(code) do {     set_error(vm, (code));     if (vm_should_failfast(vm)) return -1;     else return 0; } while(0)

int vm_step_once(struct VM* vm){
    if (vm->ip >= vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
    uint8_t op = *vm->ip++;

    switch (op) {
    case OP_NOP: break;
    case OP_HALT: return 1;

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
        if (!vm_push(vm, v)){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_LOADG: {
        if (vm->ip + 2 > vm->code_end){ RETURN_ERROR(BCERR_CODE_OOB); }
        uint16_t idx = vm->ip[0] | (vm->ip[1]<<8); vm->ip+=2;
        if (idx >= BCVM_MAX_GLOBALS){ RETURN_ERROR(BCERR_CONST_OOB); }
        Value v = vm->globals[idx];
        if (v.type == VAL_STRING && v.as.s) v.as.s->refcount++;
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
            case VAL_NIL:    t = 0; break;
            default:         t = 0; break;
        }
        value_free(&v);
        if (!vm_push(vm, _bc_make_int(t))){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    case OP_GETERR: {
        if (!vm_push(vm, _bc_make_int((int64_t)vm->last_error))){ RETURN_ERROR(BCERR_STACK_OVER); }
    } break;

    /* ===== CFG ops ===== */
    case OP_CFG_SET: {
        Value catv,keyv,valv;
        if (!vm_pop(vm,&catv) || !vm_pop(vm,&keyv) || !vm_pop(vm,&valv)){ RETURN_ERROR(BCERR_STACK_UNDER); }
        if (catv.type!=VAL_INT || keyv.type!=VAL_INT || valv.type!=VAL_STRING){
            value_free(&valv); value_free(&keyv); value_free(&catv); RETURN_ERROR(BCERR_TYPE);
        }
        uint32_t cat = (uint32_t)(catv.as.i & 0xFFFFFFFF);
        uint32_t key = (uint32_t)(keyv.as.i & 0xFFFFFFFF);
        const char* s = _bc_str_cstr(valv.as.s); size_t n = _bc_str_len(valv.as.s);
        if (cfg_set(vm, cat, key, s, n)!=0){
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
        const char* s=NULL; size_t n=0;
        if (cfg_get(vm, cat, key, &s, &n)!=0){ value_free(&keyv); value_free(&catv); RETURN_ERROR(BCERR_CFG_NOTFOUND); }
        Value out = _bc_make_string(s, n);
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
