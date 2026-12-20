#ifndef FREYA_REGRESSION_HTTP_SERVER_H
#define FREYA_REGRESSION_HTTP_SERVER_H

/* Scripted plain-HTTP server for regression tests: answers
   connection i with responses[i] and records every request
   head and body in captured, separated by a line of '='
   characters. One server serves its connections in order on
   its own thread; the test joins it before reading captured. */

#include <stdlib.h>
#include <string.h>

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
    char captured[16384];
    size_t captured_length;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} RegressionServer;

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
    while (used + 1 < capacity) {
        int got = (int)recv(client, request + used,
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
        RegressionSocket client =
            accept(server->listener, NULL, NULL);
        char request[8192];
        size_t used;
        const char *response;
        if (client == REGRESSION_INVALID_SOCKET) {
            break;
        }
        used = regression_read_request(client, request,
                                       sizeof request);
        regression_capture(server, request, used);
        regression_capture(server, "\n=====\n", 7);
        response = server->responses[i];
        regression_send_all(client, response, strlen(response));
        regression_close(client);
    }
    regression_close(server->listener);
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

/* Starts the server on 127.0.0.1 with an ephemeral port.
   Returns 1 on success. responses must outlive the join. */
static int regression_server_start(RegressionServer *server,
                                   int connections,
                                   const char *const *responses) {
    struct sockaddr_in address;
    socklen_t address_length = sizeof address;
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    memset(server, 0, sizeof *server);
    server->connections = connections;
    server->responses = responses;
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

static void regression_server_join(RegressionServer *server) {
#if defined(_WIN32)
    WaitForSingleObject(server->thread, INFINITE);
    CloseHandle(server->thread);
#else
    pthread_join(server->thread, NULL);
#endif
}

#endif
