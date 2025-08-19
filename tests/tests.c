
#include "bcvm.h"
#include "bytecode.h"
#include "host.h"
#include "policy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Helper to write a simple bytecode buffer for tests */
static uint8_t* make_test_bc(size_t* out_size){
    /* Program: pushs "Hello", pushs " world", concat, host PRINT(1), halt */
    const char* s1="Hello";
    const char* s2=" world";
    size_t sz = 4+1+1+2+2+2+2+4; /* header */
    sz += 4 + strlen(s1); /* str1 */
    sz += 4 + strlen(s2); /* str2 */
    sz += 32; /* code approx */
    uint8_t* buf = (uint8_t*)calloc(sz, 1);
    uint8_t* p = buf;
    /* header */
    uint32_t magic = BCVM_MAGIC;
    memcpy(p, &magic, 4); p+=4;
    *p++ = BCVM_VERSION;
    *p++ = 0; /* flags */
    uint16_t n_ints=0, n_floats=0, n_strings=2, n_globals=0;
    memcpy(p, &n_ints, 2); p+=2;
    memcpy(p, &n_floats, 2); p+=2;
    memcpy(p, &n_strings, 2); p+=2;
    memcpy(p, &n_globals, 2); p+=2;
    uint8_t* code_size_ptr = p; p+=4; /* fill later */

    /* const strings */
    uint32_t len1 = (uint32_t)strlen(s1); memcpy(p, &len1, 4); p+=4; memcpy(p, s1, len1); p+=len1;
    uint32_t len2 = (uint32_t)strlen(s2); memcpy(p, &len2, 4); p+=4; memcpy(p, s2, len2); p+=len2;

    /* code */
    uint8_t* code = p;
    *p++ = OP_PUSHS; *p++ = 0; *p++ = 0; /* str[0] */
    *p++ = OP_PUSHS; *p++ = 1; *p++ = 0; /* str[1] */
    *p++ = OP_CONCAT;
    *p++ = OP_HOST;  /* print(1) */
    *p++ = HOST_PRINT & 0xFF; *p++ = (HOST_PRINT>>8) & 0xFF; *p++ = 0x01;
    *p++ = OP_HALT;
    uint32_t code_size = (uint32_t)(p - code);
    memcpy(code_size_ptr, &code_size, 4);

    *out_size = (size_t)(p - buf);
    return buf;
}

int main(void){
    size_t sz=0;
    uint8_t* buf = make_test_bc(&sz);
    const uint8_t* p = buf;
    Bytecode bc;
    /* load from memory by writing to temp file */
    const char* tmp = "test.bc";
    FILE* f = fopen(tmp, "wb");
    fwrite(buf, 1, sz, f);
    fclose(f);
    free(buf);

    if (!bc_load_file(tmp, &bc)){
        fprintf(stderr, "test: failed to load bc\n");
        return 1;
    }
    Policy* pol = policy_default();
    Host* host = host_create();
    VM* vm = vm_create(&bc, host, pol);
    int rc = vm_execute(vm, pol->max_steps);
    vm_destroy(vm); host_destroy(host); bc_free(&bc); policy_destroy(pol);
    if (rc != 0){
        fprintf(stderr, "test: vm execute rc=%d\n", rc);
        return 1;
    }
    printf("OK\n");
    return 0;
}
