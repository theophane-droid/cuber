
#ifndef PLATFORM_H
#define PLATFORM_H

#include <stdint.h>
#include <stddef.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
typedef int sock_t;
#endif

typedef struct ProcResult {
    int exit_code;
} ProcResult;

/* Platform abstraction */
int platform_init();
void platform_shutdown();

/* Process execution (argv array of strings, NULL-terminated) */
int platform_exec(const char* path, const char* const* argv, struct ProcResult* out);

/* Networking */
int net_connect(const char* host, const char* port, sock_t* out_sock);
int net_send(sock_t s, const void* buf, size_t len, int* sent);
int net_recv(sock_t s, void* buf, size_t len, int* recvd);
int net_close(sock_t s);
int net_listen(const char* host, const char* port, int backlog, sock_t* out_listener);
int net_accept(sock_t listener, sock_t* out_client);

#endif


/* Time utilities */
#include <stdint.h>
int64_t platform_time_ms(void);
void platform_sleep_ms(int ms);


/* Path normalization to absolute real path. Returns 0 on success. */
int platform_realpath(const char* in, char* out, size_t outsz);
