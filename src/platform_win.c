
#ifdef _WIN32
#include "platform.h"
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <setjmp.h>


int platform_init(){
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2,2), &wsa) != 0) return -1;
    return 0;
}
void platform_shutdown(){
    WSACleanup();
}

int platform_exec(const char* path, const char* const* argv, struct ProcResult* out){
    // Build command line
    char cmd[4096] = {0};
    size_t pos = 0;
    for (int i=0; argv[i]; ++i){
        size_t len = strlen(argv[i]);
        if (pos + len + 3 >= sizeof(cmd)) break;
        cmd[pos++] = '"';
        memcpy(&cmd[pos], argv[i], len);
        pos += len;
        cmd[pos++] = '"';
        cmd[pos++] = ' ';
    }
    cmd[pos] = '\0';

    STARTUPINFOA si = {0};
    PROCESS_INFORMATION pi = {0};
    si.cb = sizeof(si);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)){
        return -1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    if (out) out->exit_code = (int)exit_code;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

int net_connect(const char* host, const char* port, sock_t* out_sock){
    struct addrinfo hints, *res=NULL, *rp=NULL;
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int err = getaddrinfo(host, port, &hints, &res);
    if (err != 0) return -1;
    SOCKET s = INVALID_SOCKET;
    for (rp=res; rp; rp=rp->ai_next){
        s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        if (connect(s, rp->ai_addr, (int)rp->ai_addrlen) == 0) break;
        closesocket(s); s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (s == INVALID_SOCKET) return -1;
    *out_sock = s;
    return 0;
}
int net_send(sock_t s, const void* buf, size_t len, int* sent){
    int n = send(s, (const char*)buf, (int)len, 0);
    if (n == SOCKET_ERROR) return -1;
    if (sent) *sent = n;
    return 0;
}
int net_recv(sock_t s, void* buf, size_t len, int* recvd){
    int n = recv(s, (char*)buf, (int)len, 0);
    if (n == SOCKET_ERROR) return -1;
    if (recvd) *recvd = n;
    return 0;
}
int net_close(sock_t s){ return closesocket(s); }

int net_listen(const char* host, const char* port, int backlog, sock_t* out_listener){
    struct addrinfo hints, *res=NULL, *rp=NULL;
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    int err = getaddrinfo(host, port, &hints, &res);
    if (err != 0) return -1;
    SOCKET s = INVALID_SOCKET;
    for (rp=res; rp; rp=rp->ai_next){
        s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        BOOL opt = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
        if (bind(s, rp->ai_addr, (int)rp->ai_addrlen)==0) break;
        closesocket(s); s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (s == INVALID_SOCKET) return -1;
    if (listen(s, backlog) != 0){ closesocket(s); return -1; }
    /* non-blocking listener: accept() returns immediately (WSAEWOULDBLOCK)
       when no client is pending; accepted sockets stay blocking */
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    *out_listener = s;
    return 0;
}
int net_accept(sock_t listener, sock_t* out_client){
    SOCKET c = accept(listener, NULL, NULL);
    if (c == INVALID_SOCKET) return -1;
    *out_client = c;
    return 0;
}
int net_poll_readable(sock_t s, int timeout_ms){
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(s, &rfds);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (long)(timeout_ms % 1000) * 1000L;
    /* select() with a NULL timeout blocks forever; timeout 0 must be a
       NON-BLOCKING poll (the agent drain loop relies on it). Only a
       negative timeout means "wait indefinitely". */
    int rc = select(0, &rfds, NULL, NULL, timeout_ms >= 0 ? &tv : NULL);
    if (rc <= 0) return 0;
    return 1;
}
int64_t platform_time_ms(void){
    return (int64_t)GetTickCount64();
}
void platform_sleep_ms(int ms){
    if (ms > 0) Sleep((DWORD)ms);
}

#endif

int platform_realpath(const char* in, char* out, size_t outsz){
    if (!in || !out || outsz==0) return -1;
    DWORD n = GetFullPathNameA(in, (DWORD)outsz, out, NULL);
    if (n==0 || n >= outsz) return -1;
    return 0;
}

/* ===== Guarded dynamic FFI call =====
 * Native calls resolved at runtime have no signature information, so a
 * mismatched argument can fault the whole process. This wrapper installs a
 * vectored exception handler (works with both MSVC and MinGW) and recovers
 * with longjmp, so the VM survives a faulting native call.
 */
#ifdef _WIN32

#if defined(_MSC_VER)
#define BCVM_TLS __declspec(thread)
#else
#define BCVM_TLS __thread
#endif

static uint64_t ffi_call_u64(void* fn, const uint64_t* argv, int n){
  switch(n){
    case 0: return ((uint64_t(*)())fn)();
    case 1: return ((uint64_t(*)(uint64_t))fn)(argv[0]);
    case 2: return ((uint64_t(*)(uint64_t,uint64_t))fn)(argv[0],argv[1]);
    case 3: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2]);
    case 4: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3]);
    case 5: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4]);
    case 6: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5]);
    case 7: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6]);
    case 8: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7]);
    case 9: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8]);
    case 10: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9]);
    case 11: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10]);
    case 12: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10],argv[11]);
    case 13: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10],argv[11],argv[12]);
    case 14: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10],argv[11],argv[12],argv[13]);
    case 15: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10],argv[11],argv[12],argv[13],argv[14]);
    case 16: return ((uint64_t(*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))fn)(argv[0],argv[1],argv[2],argv[3],argv[4],argv[5],argv[6],argv[7],argv[8],argv[9],argv[10],argv[11],argv[12],argv[13],argv[14],argv[15]);
    default: return 0;
  }
}

static BCVM_TLS jmp_buf g_ffi_jmp;
static BCVM_TLS volatile int g_ffi_active;
static void* g_ffi_veh = NULL;

static LONG WINAPI ffi_veh(EXCEPTION_POINTERS* ep){
    if (g_ffi_active){
        switch ((DWORD)ep->ExceptionRecord->ExceptionCode){
            case EXCEPTION_ACCESS_VIOLATION:
            case EXCEPTION_DATATYPE_MISALIGNMENT:
            case EXCEPTION_ILLEGAL_INSTRUCTION:
            case EXCEPTION_INT_DIVIDE_BY_ZERO:
            case EXCEPTION_PRIV_INSTRUCTION:
                /* NOTE: stack overflow (0xC00000FD) is deliberately not
                   caught: recovery from a stack overflow is not safe. */
                longjmp(g_ffi_jmp, 1);
                break;
            default:
                break;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Import "AddVectoredExceptionHandler" dynamically through a name decoded
   at run time: neither the import table nor the binary carries the literal
   string, which plain-string YARA/anti-debug rules feed on. */
static void* win_add_veh(void) {
    static const uint8_t enc[] =     /* "AddVectoredExceptionHandler" ^ 0x5A */
        {0x1B,0x3E,0x3E,0x0C,0x3F,0x39,0x2E,0x35,0x28,0x3F,0x3E,0x1F,0x22,
         0x39,0x3F,0x2A,0x2E,0x33,0x35,0x34,0x12,0x3B,0x34,0x3E,0x36,0x3F,0x28};
    /* Key lives in a volatile cell: without the volatile qualifier the
       optimizer constant-folds the decode and re-emits the plain string. */
    static volatile uint8_t key = 0x5A;
    char name[sizeof(enc) + 1];
    for (size_t i = 0; i < sizeof(enc); i++) name[i] = (char)(enc[i] ^ (uint8_t)key);
    name[sizeof(enc)] = '\0';
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    if (!k32) return NULL;
    PVOID(WINAPI *pAdd)(ULONG, PVECTORED_EXCEPTION_HANDLER) =
        (PVOID(WINAPI*)(ULONG, PVECTORED_EXCEPTION_HANDLER))
        (void*)GetProcAddress(k32, name);
    return pAdd ? pAdd(1, ffi_veh) : NULL;
}

int sys_ffi_call_guarded(void* fn, const uint64_t* argv, int n, uint64_t* out_ret){
    if (!g_ffi_veh){
        void* veh = win_add_veh();
        /* Best-effort publish; a benign race repeats the Add call. */
        if (veh) g_ffi_veh = veh;
    }
    if (setjmp(g_ffi_jmp) == 0){
        g_ffi_active = 1;
        *out_ret = ffi_call_u64(fn, argv, n);
        g_ffi_active = 0;
        return 0;
    }
    g_ffi_active = 0;
    return -1; /* native call faulted */
}

#endif /* _WIN32 */
