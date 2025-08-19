
#ifndef HOST_H
#define HOST_H

#include "bcvm.h"
#include <stdint.h>

/* Host call IDs */
enum {
    HOST_PRINT = 0,
    HOST_STRLEN = 1,
    HOST_SLEEP_MS = 2,
    HOST_TIME_MS = 3,
    HOST_PROC_EXEC = 10,
    HOST_PROC_RUN_CAPTURE = 11,
    HOST_PROC_RUN_STREAM_OPEN = 12,
    HOST_PROC_RUN_STREAM_READ = 13,
    HOST_PROC_RUN_STREAM_CLOSE = 14,

    HOST_NET_CONNECT = 20,
    HOST_NET_SEND = 21,
    HOST_NET_RECV = 22,
    HOST_NET_CLOSE = 23,
    HOST_NET_LISTEN = 24,
    HOST_NET_ACCEPT = 25,
    HOST_STR_FIND = 30,
    HOST_STR_REPLACE = 31,
    HOST_RE_MATCH = 32,
    HOST_RE_REPLACE = 33,
    HOST_FILE_READ = 40,
    HOST_FILE_WRITE = 41,
    HOST_FILE_CREATE = 42,
    HOST_FILE_EXISTS = 43,
    HOST_FILE_STAT = 44,
    HOST_DISK_INFO = 45
};

typedef struct Host Host;

/* Execute a host call with id and argc; pops argc args from stack and pushes a result if any. */
int host_call(Host* h, struct VM* vm, uint16_t id, uint8_t argc);

#endif
