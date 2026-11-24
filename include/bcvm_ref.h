#ifndef BCVM_REF_H
#define BCVM_REF_H

/*
 * Single source of truth for:
 *  - opcode numeric values + immediate sizes
 *  - hostcall numeric ids
 *
 * C headers (bytecode.h, host.h) generate enums from these lists.
 * Python tooling (assembler/disassembler/debugger) parses this file.
 */

/* X(name, value, imm_bytes)
 * imm_bytes is the number of immediate bytes following the opcode.
 */
#define BCVM_OPCODE_LIST(X) \
    X(NOP,     0x00, 0) \
    X(HALT,    0x01, 0) \
    X(PUSHI,   0x02, 2) \
    X(PUSHF,   0x03, 2) \
    X(PUSHS,   0x04, 2) \
    X(POP,     0x05, 0) \
    X(DUP,     0x06, 0) \
    X(LOADG,   0x07, 2) \
    X(STOREG,  0x08, 2) \
    X(ADD,     0x09, 0) \
    X(SUB,     0x0A, 0) \
    X(MUL,     0x0B, 0) \
    X(DIV,     0x0C, 0) \
    X(EQ,      0x0D, 0) \
    X(NEQ,     0x0E, 0) \
    X(LT,      0x0F, 0) \
    X(LE,      0x10, 0) \
    X(GT,      0x11, 0) \
    X(GE,      0x12, 0) \
    X(CONCAT,  0x13, 0) \
    X(TOINT,   0x14, 0) \
    X(TOFLT,   0x15, 0) \
    X(TOSTR,   0x16, 0) \
    X(JMP,     0x17, 4) \
    X(JT,      0x18, 4) \
    X(JF,      0x19, 4) \
    X(HOST,    0x1A, 3) \
    X(GETERR,  0x1B, 0) \
    X(CFG_SET, 0x1C, 0) \
    X(CFG_GET, 0x1D, 0) \
    X(CFG_DEL, 0x1E, 0) \
    X(CFG_HAS, 0x1F, 0) \
    X(TYPE,    0x20, 0) \
    X(ISTYPE,  0x21, 0) \
    X(PROCSET, 0x22, 7) \
    X(PROCDEL, 0x23, 2) \
    X(CALLP,   0x24, 3) \
    X(RET,     0x25, 0) \
    X(ARG,     0x26, 1) \
    X(SWAP,    0x27, 0) \
    X(RAISE,   0x28, 0) \
    X(PUSHNIL, 0x29, 0)

/* X(symbol, value). HOST_GBL_CLEAR resets a globals range to nil
   (job-module isolation in long-running hosts; keep comment lines OUT of the
   backslash-continued list or the macro silently ends). */
#define BCVM_HOSTCALL_LIST(X) \
    X(HOST_PRINT, 0) \
    X(HOST_STRLEN, 1) \
    X(HOST_SLEEP_MS, 2) \
    X(HOST_TIME_MS, 3) \
    X(HOST_RANDOM_INT, 4) \
    X(HOST_RANDOM_F01, 5) \
    X(HOST_PROC_EXEC, 10) \
    X(HOST_PROC_RUN_CAPTURE, 11) \
    X(HOST_PROC_RUN_STREAM_OPEN, 12) \
    X(HOST_PROC_RUN_STREAM_READ, 13) \
    X(HOST_PROC_RUN_STREAM_CLOSE, 14) \
    X(HOST_NET_CONNECT, 20) \
    X(HOST_NET_SEND, 21) \
    X(HOST_NET_RECV, 22) \
    X(HOST_NET_CLOSE, 23) \
    X(HOST_NET_LISTEN, 24) \
    X(HOST_NET_ACCEPT, 25) \
    X(HOST_NET_POLL, 26) \
    /* non-throwing network calls (return -1/"" on failure) */ \
    X(HOST_NET_CONNECT_TRY, 120) \
    X(HOST_NET_SEND_TRY, 121) \
    X(HOST_NET_RECV_TRY, 122) \
    X(HOST_STR_FIND, 30) \
    X(HOST_STR_REPLACE, 31) \
    X(HOST_RE_MATCH, 32) \
    X(HOST_RE_REPLACE, 33) \
    X(HOST_STR_CONTAINS, 34) \
    X(HOST_STR_STARTSWITH, 35) \
    X(HOST_STR_ENDSWITH, 36) \
    X(HOST_STR_BETWEEN, 37) \
    X(HOST_FILE_READ, 40) \
    X(HOST_FILE_WRITE, 41) \
    X(HOST_FILE_CREATE, 42) \
    X(HOST_FILE_EXISTS, 43) \
    X(HOST_FILE_STAT, 44) \
    X(HOST_DISK_INFO, 45) \
    /* cross-platform FS helpers */ \
    X(HOST_SYS_PLATFORM, 46) \
    X(HOST_CWD, 47) \
    X(HOST_CHDIR, 48) \
    X(HOST_DIR_LIST, 49) \
    X(HOST_HTTP_REQUEST, 50) \
    X(HOST_PROC_IMPORT, 51) \
    /* runtime argv support */ \
    X(HOST_ARGC, 52) \
    X(HOST_ARGV, 53) \
    X(HOST_ARGV_INT, 54) \
    X(HOST_ARGS_SET_HEX, 55) \
    X(HOST_PROC_CLEAR, 56) \
    /* err -> human-readable error string (bcvm_errstr) */ \
    X(HOST_ERRSTR, 57) \
    X(HOST_WS_CONNECT, 60) \
    X(HOST_WS_SEND, 61) \
    X(HOST_WS_RECV, 62) \
    X(HOST_WS_CLOSE, 63) \
    X(HOST_BYTES_NEW, 70) \
    X(HOST_BYTES_LEN, 71) \
    X(HOST_BYTES_SLICE, 72) \
    X(HOST_BYTES_RESIZE, 73) \
    X(HOST_BYTES_FILL, 74) \
    X(HOST_BYTES_COPY, 75) \
    X(HOST_BYTES_CONCAT, 76) \
    X(HOST_BYTES_TO_HEX, 77) \
    X(HOST_BYTES_FROM_HEX, 78) \
    X(HOST_BYTES_GET_LE, 79) \
    X(HOST_BYTES_SET_LE, 80) \
    X(HOST_MEM_SCOPE_PUSH, 81) \
    X(HOST_MEM_SCOPE_POP, 82) \
    X(HOST_MEM_NEW, 83) \
    X(HOST_MEM_PIN, 84) \
    X(HOST_MEM_PIN_PERSIST, 85) \
    X(HOST_MEM_UNPIN, 86) \
    X(HOST_MEM_PTR, 87) \
    X(HOST_MEM_SIZE, 88) \
    X(HOST_MEM_SLICE, 89) \
    X(HOST_MEM_TO_BYTES, 90) \
    X(HOST_MEM_READ, 91) \
    X(HOST_MEM_WRITE, 92) \
    X(HOST_MEM_GET_LE, 93) \
    X(HOST_MEM_SET_LE, 94) \
    X(HOST_MEM_PROMOTE, 95) \
    X(HOST_STR_TO_CSTRZ, 96) \
    X(HOST_BYTES_CSTRZ_TO_STR, 97) \
    X(HOST_STR_TO_UTF16LEZ, 98) \
    X(HOST_BYTES_UTF16LEZ_TO_STR, 99) \
    X(HOST_SYS_PTR_SIZE, 100) \
    X(HOST_SYS_OS_NAME, 101) \
    X(HOST_BYTES_EQ, 102) \
    X(HOST_BYTES_CMP, 103) \
    X(HOST_BYTES_FIND, 104) \
    X(HOST_BYTES_FIND_BYTE, 105) \
    X(HOST_BYTES_XOR, 106) \
    X(HOST_BYTES_AND, 107) \
    X(HOST_BYTES_OR, 108) \
    X(HOST_BYTES_PACK_LE, 109) \
    X(HOST_BYTES_APPEND_LE, 110) \
    X(HOST_MEM_FILL, 111) \
    X(HOST_MEM_COPY, 112) \
    X(HOST_MEM_COMPARE, 113) \
    X(HOST_MEM_FIND_BYTE, 114) \
    X(HOST_STR_TO_UTF8_BYTES, 115) \
    X(HOST_BYTES_UTF8_TO_STR, 116) \
    X(HOST_FFI_IMPORT, 130) \
    X(HOST_FFI_CALL, 131) \
    X(HOST_FFI_LAST_ERR, 132) \
    X(HOST_FFI_CLEAR_ERR, 133) \
    X(HOST_FFI_CLOSE_LIB, 134) \
    X(HOST_FFI_SET_ADDR, 135) \
    X(HOST_FFI_CALL_ADDR, 136) \
    /* VM checkpoints (stack/globals/config rollback) */ \
    X(HOST_VM_CKPT_PUSH, 140) \
    X(HOST_VM_CKPT_COMMIT, 141) \
    X(HOST_VM_CKPT_ROLLBACK, 142) \
    /* VM introspection (dynamic audit view of the live VM) */ \
    X(HOST_VM_INTROSPECT, 143) \
    X(HOST_HOOK_INSTALL, 144) \
    X(HOST_HOOK_REMOVE, 145) \
    X(HOST_GBL_CLEAR, 146) \
    X(HOST_NET_RECV_BYTES, 147)

#endif /* BCVM_REF_H */
