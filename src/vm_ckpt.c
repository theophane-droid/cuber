#include "vm_internal.h"

/* ===== Helpers ===== */

static int ckpt_includes(uint8_t flags, uint8_t f) {
    if (flags == VM_CKPT_F_ALL) return 1; /* 0 => ALL */
    return (flags & f) != 0;
}

static void cfg_list_free(struct CfgEnt* head){
    struct CfgEnt* e = head;
    while (e){
        struct CfgEnt* n = e->next;
        value_free(&e->val);
        free(e);
        e = n;
    }
}

static struct CfgEnt* cfg_list_clone(struct VM* vm, struct CfgEnt* head){
    (void)vm;
    struct CfgEnt* out_head = NULL;
    struct CfgEnt* out_tail = NULL;
    for (struct CfgEnt* e = head; e; e = e->next){
        struct CfgEnt* ne = (struct CfgEnt*)calloc(1, sizeof(*ne));
        if (!ne){
            cfg_list_free(out_head);
            return NULL;
        }
        ne->cat = e->cat;
        ne->key = e->key;
        ne->val.type = VAL_NIL;
        if (!value_copy(&ne->val, &e->val)){
            free(ne);
            cfg_list_free(out_head);
            return NULL;
        }
        if (!out_head){
            out_head = out_tail = ne;
        } else {
            out_tail->next = ne;
            out_tail = ne;
        }
    }
    return out_head;
}

static void ckpt_free(struct VmCkpt* ck){
    if (!ck) return;

    /* Free snapshot stack values */
    for (int i=0;i<BCVM_MAX_STACK;i++) value_free(&ck->stack[i]);
    for (int i=0;i<BCVM_MAX_GLOBALS;i++) value_free(&ck->globals[i]);

    cfg_list_free(ck->cfg_head);
    ck->cfg_head = NULL;

    if (ck->policy_fs_root) free(ck->policy_fs_root);
    ck->policy_fs_root = NULL;

    free(ck);
}

static void policy_restore(struct VM* vm, const struct VmCkpt* ck){
    if (!vm || !vm->policy || !ck) return;
    Policy* p = vm->policy;
    /* free/replace fs_root */
    if (p->fs_root) free(p->fs_root);
    p->fs_root = NULL;
    /* Copy scalar fields */
    p->allow_fs = ck->policy.allow_fs;
    p->allow_network = ck->policy.allow_network;
    p->allow_process = ck->policy.allow_process;
    p->allow_ffi = ck->policy.allow_ffi;
    p->allow_insecure_tls = ck->policy.allow_insecure_tls;
    p->restrict_loopback_only = ck->policy.restrict_loopback_only;
    p->max_steps = ck->policy.max_steps;
    p->max_stack = ck->policy.max_stack;

    if (ck->policy_fs_root){
        p->fs_root = strdup(ck->policy_fs_root);
    }
}

/* ===== Public API ===== */

uint32_t vm_ckpt_push(struct VM* vm, uint8_t flags){
    if (!vm) return 0;

    struct VmCkpt* ck = (struct VmCkpt*)calloc(1, sizeof(*ck));
    if (!ck){ set_error(vm, BCERR_OOM); return 0; }

    ck->id = vm->ckpt_next_id++;
    ck->flags = flags;

    /* init value slots */
    for (int i=0;i<BCVM_MAX_STACK;i++) ck->stack[i] = _bc_make_nil();
    for (int i=0;i<BCVM_MAX_GLOBALS;i++) ck->globals[i] = _bc_make_nil();

    /* Snapshot stack */
    if (ckpt_includes(flags, VM_CKPT_F_STACK)){
        ck->sp = vm->sp;
        for (int i=0;i<vm->sp && i<BCVM_MAX_STACK;i++){
            value_copy(&ck->stack[i], &vm->stack[i]);
        }
    } else {
        ck->sp = 0;
    }

    /* Snapshot globals */
    if (ckpt_includes(flags, VM_CKPT_F_GLOBALS)){
        for (int i=0;i<BCVM_MAX_GLOBALS;i++){
            value_copy(&ck->globals[i], &vm->globals[i]);
        }
    }

    /* Snapshot config */
    if (ckpt_includes(flags, VM_CKPT_F_CFG)){
        ck->cfg_head = cfg_list_clone(vm, vm->cfg_head);
        if (vm->cfg_head && !ck->cfg_head){
            ckpt_free(ck);
            set_error(vm, BCERR_OOM);
            return 0;
        }

        /* Snapshot policy (because cfg_set can mutate it) */
        if (vm->policy){
            ck->policy = *vm->policy; /* shallow copy */
            ck->policy_fs_root = NULL;
            if (vm->policy->fs_root){
                ck->policy_fs_root = strdup(vm->policy->fs_root);
                ck->policy.fs_root = ck->policy_fs_root;
            } else {
                ck->policy.fs_root = NULL;
            }
        }
    }

    ck->prev = vm->ckpt_head;
    vm->ckpt_head = ck;

    return ck->id;
}

int vm_ckpt_commit(struct VM* vm, uint32_t id){
    if (!vm) return -1;
    struct VmCkpt* top = vm->ckpt_head;
    if (!top){ set_error(vm, BCERR_HOSTCALL); return -1; }
    if (id != 0 && top->id != id){ set_error(vm, BCERR_HOSTCALL); return -1; }

    vm->ckpt_head = top->prev;
    ckpt_free(top);
    return 0;
}

int vm_ckpt_rollback(struct VM* vm, uint32_t id){
    if (!vm) return -1;
    struct VmCkpt* top = vm->ckpt_head;
    if (!top){ set_error(vm, BCERR_HOSTCALL); return -1; }
    if (id != 0 && top->id != id){ set_error(vm, BCERR_HOSTCALL); return -1; }

    uint8_t flags = top->flags;

    /* Restore stack */
    if (ckpt_includes(flags, VM_CKPT_F_STACK)){
        for (int i=0;i<vm->sp;i++) value_free(&vm->stack[i]);
        vm->sp = top->sp;
        for (int i=0;i<vm->sp && i<BCVM_MAX_STACK;i++){
            vm->stack[i].type = VAL_NIL;
            value_copy(&vm->stack[i], &top->stack[i]);
        }
    }

    /* Restore globals */
    if (ckpt_includes(flags, VM_CKPT_F_GLOBALS)){
        for (int i=0;i<BCVM_MAX_GLOBALS;i++) value_free(&vm->globals[i]);
        for (int i=0;i<BCVM_MAX_GLOBALS;i++){
            vm->globals[i].type = VAL_NIL;
            value_copy(&vm->globals[i], &top->globals[i]);
        }
    }

    /* Restore config + policy */
    if (ckpt_includes(flags, VM_CKPT_F_CFG)){
        cfg_clear(vm);
        vm->cfg_head = cfg_list_clone(vm, top->cfg_head);
        if (top->cfg_head && !vm->cfg_head){
            set_error(vm, BCERR_OOM);
            return -1;
        }
        policy_restore(vm, top);
    }

    vm->ckpt_head = top->prev;
    ckpt_free(top);
    return 0;
}

void vm_ckpt_clear(struct VM* vm){
    if (!vm) return;
    struct VmCkpt* ck = vm->ckpt_head;
    while (ck){
        struct VmCkpt* p = ck->prev;
        ckpt_free(ck);
        ck = p;
    }
    vm->ckpt_head = NULL;
}
