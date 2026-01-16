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
    HOST_RANDOM_INT = 4,
    HOST_RANDOM_F01 = 5,

    HOST_PROC_EXEC = 10,
    HOST_PROC_RUN_CAPTURE = 11,
    HOST_PROC_RUN_STREAM_OPEN = 12,
    HOST_PROC_RUN_STREAM_READ = 13,
    HOST_PROC_RUN_STREAM_CLOSE = 14,

    HOST_NET_CONNECT = 20,
    HOST_NET_SEND    = 21,
    HOST_NET_RECV    = 22,
    HOST_NET_CLOSE   = 23,
    HOST_NET_LISTEN  = 24,
    HOST_NET_ACCEPT  = 25,

    HOST_STR_FIND       = 30,
    HOST_STR_REPLACE    = 31,
    HOST_RE_MATCH       = 32,
    HOST_RE_REPLACE     = 33,
    HOST_STR_CONTAINS   = 34,
    HOST_STR_STARTSWITH = 35,
    HOST_STR_ENDSWITH   = 36,
    HOST_STR_BETWEEN    = 37,

    HOST_FILE_READ  = 40,
    HOST_FILE_WRITE = 41,
    HOST_FILE_CREATE = 42,
    HOST_FILE_EXISTS = 43,
    HOST_FILE_STAT   = 44,
    HOST_DISK_INFO   = 45,
    HOST_HTTP_REQUEST = 50,
    HOST_PROC_IMPORT  = 51,
    HOST_WS_CONNECT   = 60,
    HOST_WS_SEND      = 61,
    HOST_WS_RECV      = 62,
    HOST_WS_CLOSE     = 63,
};

typedef struct Host Host;

int host_call(Host* h, struct VM* vm, uint16_t id, uint8_t argc);

#endif
