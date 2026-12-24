#ifndef FREYA_REGRESSION_HTTP_SERVER_H
#define FREYA_REGRESSION_HTTP_SERVER_H

/* Scripted plain-HTTP server for regression tests: answers
   connection i with responses[i] and records every request
   head and body in captured, separated by a line of '='
   characters. One server serves its connections in order on
   its own thread; the test joins it before reading captured. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET RegressionSocket;
#define REGRESSION_INVALID_SOCKET INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int RegressionSocket;
#define REGRESSION_INVALID_SOCKET (-1)
#endif

typedef struct {
    RegressionSocket listener;
    int port;
    int connections;
    const char *const *responses;
    /* When positive, the response is sent in pieces of at
       most this many bytes with a pause between pieces, so
       framing split across recvs is exercised for real. */
    int send_chunk;
    char captured[16384];
    size_t captured_length;
    /* Written by the server thread; the bounded join polls
       done and reports the counts on a missing client. */
    volatile int done;
    volatile int accepted;
    volatile int accept_timed_out;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} RegressionServer;

/* Every wait is bounded, as in tests/test_https.c: a
   client that never connects or goes silent fails the
   named regression at the bound instead of hanging the
   aggregated suite until the Bazel timeout. */
#define REGRESSION_ACCEPT_TIMEOUT_MS 30000
#define REGRESSION_IO_TIMEOUT_MS 15000
#define REGRESSION_JOIN_TIMEOUT_MS 60000

static int64_t regression_now_ms(void) {
#if defined(_WIN32)
    return (int64_t)GetTickCount64();
#else
    /* timespec_get is C11, so no POSIX feature macro is
       needed in whichever regression includes this header;
       wall-clock steps only shift a test bound. */
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

static void regression_set_timeouts(RegressionSocket sock,
                                    int timeout_ms) {
    if (timeout_ms < 1) {
        timeout_ms = 1;
    }
#if defined(_WIN32)
    {
        DWORD value = (DWORD)timeout_ms;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                   (const char *)&value, sizeof value);
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO,
                   (const char *)&value, sizeof value);
    }
#else
    {
        struct timeval value;
        value.tv_sec = timeout_ms / 1000;
        value.tv_usec = (timeout_ms % 1000) * 1000;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &value,
                   sizeof value);
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &value,
                   sizeof value);
    }
#endif
}

static void regression_close(RegressionSocket sock) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
}

static void regression_capture(RegressionServer *server,
                               const char *data, size_t length) {
    size_t room = sizeof server->captured - 1 -
                  server->captured_length;
    if (length > room) {
        length = room;
    }
    memcpy(server->captured + server->captured_length, data, length);
    server->captured_length += length;
    server->captured[server->captured_length] = '\0';
}

static int regression_send_all(RegressionSocket sock,
                               const char *data, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        int chunk =
            (int)send(sock, data + sent, (int)(length - sent), 0);
        if (chunk <= 0) {
            return 0;
        }
        sent += (size_t)chunk;
    }
    return 1;
}

/* Reads one request head plus its Content-Length body. */
static size_t regression_read_request(RegressionSocket client,
                                      char *request,
                                      size_t capacity) {
    size_t used = 0;
    size_t body_wanted = 0;
    char *head_end = NULL;
    int64_t deadline =
        regression_now_ms() + REGRESSION_IO_TIMEOUT_MS;
    while (used + 1 < capacity) {
        int got;
        int64_t left = deadline - regression_now_ms();
        if (left <= 0) {
            break;
        }
        regression_set_timeouts(client, (int)left);
        got = (int)recv(client, request + used,
                        (int)(capacity - used - 1), 0);
        if (got <= 0) {
            break;
        }
        used += (size_t)got;
        request[used] = '\0';
        if (head_end == NULL) {
            head_end = strstr(request, "\r\n\r\n");
            if (head_end != NULL) {
                const char *length_at =
                    strstr(request, "Content-Length:");
                if (length_at != NULL) {
                    body_wanted =
                        (size_t)strtol(length_at + 15, NULL, 10);
                }
            }
        }
        if (head_end != NULL &&
            used >= (size_t)(head_end + 4 - request) + body_wanted) {
            break;
        }
    }
    return used;
}

#if defined(_WIN32)
static DWORD WINAPI regression_server_main(LPVOID argument)
#else
static void *regression_server_main(void *argument)
#endif
{
    RegressionServer *server = (RegressionServer *)argument;
    int i;
    for (i = 0; i < server->connections; i++) {
        RegressionSocket client;
        char request[8192];
        size_t used;
        const char *response;
        {
            fd_set readable;
            struct timeval timeout;
            int ready;
            FD_ZERO(&readable);
            FD_SET(server->listener, &readable);
            timeout.tv_sec = REGRESSION_ACCEPT_TIMEOUT_MS / 1000;
            timeout.tv_usec = 0;
#if defined(_WIN32)
            ready = select(0, &readable, NULL, NULL, &timeout);
#else
            ready = select(server->listener + 1, &readable,
                           NULL, NULL, &timeout);
#endif
            if (ready <= 0) {
                server->accept_timed_out = 1;
                break;
            }
        }
        client = accept(server->listener, NULL, NULL);
        if (client == REGRESSION_INVALID_SOCKET) {
            server->accept_timed_out = 1;
            break;
        }
        server->accepted = i + 1;
        regression_set_timeouts(client,
                                REGRESSION_IO_TIMEOUT_MS);
        used = regression_read_request(client, request,
                                       sizeof request);
        regression_capture(server, request, used);
        regression_capture(server, "\n=====\n", 7);
        response = server->responses[i];
        if (server->send_chunk > 0) {
            size_t length = strlen(response);
            size_t at = 0;
            while (at < length) {
                size_t piece = length - at;
                if (piece > (size_t)server->send_chunk) {
                    piece = (size_t)server->send_chunk;
                }
                if (!regression_send_all(client, response + at,
                                         piece)) {
                    break;
                }
                at += piece;
#if defined(_WIN32)
                Sleep(1);
#else
                {
                    struct timeval delay;
                    delay.tv_sec = 0;
                    delay.tv_usec = 1000;
                    select(0, NULL, NULL, NULL, &delay);
                }
#endif
            }
        } else {
            regression_send_all(client, response,
                                strlen(response));
        }
        regression_close(client);
    }
    regression_close(server->listener);
    server->done = 1;
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

/* Starts the server on 127.0.0.1 with an ephemeral port.
   Returns 1 on success. responses must outlive the join. */
static inline int regression_server_start_chunked(
    RegressionServer *server, int connections,
    const char *const *responses, int send_chunk) {
    struct sockaddr_in address;
    socklen_t address_length = sizeof address;
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    memset(server, 0, sizeof *server);
    server->connections = connections;
    server->responses = responses;
    server->send_chunk = send_chunk;
    server->listener = socket(AF_INET, SOCK_STREAM, 0);
    if (server->listener == REGRESSION_INVALID_SOCKET) {
        return 0;
    }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(0x7f000001u);
    address.sin_port = 0;
    if (bind(server->listener, (struct sockaddr *)&address,
             sizeof address) != 0 ||
        listen(server->listener, 8) != 0 ||
        getsockname(server->listener,
                    (struct sockaddr *)&address,
                    &address_length) != 0) {
        regression_close(server->listener);
        return 0;
    }
    server->port = (int)ntohs(address.sin_port);
#if defined(_WIN32)
    server->thread = CreateThread(NULL, 0, regression_server_main,
                                  server, 0, NULL);
    return server->thread != NULL;
#else
    return pthread_create(&server->thread, NULL,
                          regression_server_main, server) == 0;
#endif
}

static inline int regression_server_start(RegressionServer *server,
                                   int connections,
                                   const char *const *responses) {
    return regression_server_start_chunked(server, connections,
                                           responses, 0);
}

static void regression_server_join(RegressionServer *server) {
    int64_t deadline =
        regression_now_ms() + REGRESSION_JOIN_TIMEOUT_MS;
    while (!server->done) {
        if (regression_now_ms() >= deadline) {
            fprintf(stderr,
                    "regression server on port %d did not "
                    "finish within %d ms (accepted %d of %d "
                    "connections)\n",
                    server->port, REGRESSION_JOIN_TIMEOUT_MS,
                    server->accepted, server->connections);
            fflush(stderr);
            _Exit(1);
        }
#if defined(_WIN32)
        Sleep(5);
#else
        {
            struct timeval delay;
            delay.tv_sec = 0;
            delay.tv_usec = 5000;
            select(0, NULL, NULL, NULL, &delay);
        }
#endif
    }
#if defined(_WIN32)
    WaitForSingleObject(server->thread, INFINITE);
    CloseHandle(server->thread);
#else
    pthread_join(server->thread, NULL);
#endif
    if (server->accept_timed_out) {
        fprintf(stderr,
                "regression server on port %d accepted %d "
                "of %d connections within %d ms; the client "
                "never connected\n",
                server->port, server->accepted,
                server->connections,
                REGRESSION_ACCEPT_TIMEOUT_MS);
        fflush(stderr);
        _Exit(1);
    }
}

#endif
