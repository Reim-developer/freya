#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#else
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "build_daemon_internal.h"
#include "unity.h"

/* Regression: the build daemon read the complete
   request - up to 256 MiB, 200000 fields, 5-second
   per-recv timeouts on a single-threaded accept loop -
   before checking the token in its second field, so
   any local process could make it buffer a huge frame
   or occupy it indefinitely with a slow drip, token
   or no token. Authentication is now a small first
   frame (magic, token) validated under a total
   deadline before the body is read; the daemon
   answers auth-ok and only then does the client send
   the body carrying its cwd, argv, and environment.
   Wrong token, oversized pre-auth frame, and slow
   drip are refused without the body; the legitimate
   exchange is unchanged. This drives the same
   freya_daemon_recv_authenticated the server accept
   loop calls, over real loopback sockets. */

typedef struct {
    FreyaDaemonSocket listener;
    const char *token;
    int deadline_ms;
    volatile int done;
    volatile int accepted;
    FreyaDaemonMessage request;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} DaemonJob;

static void sleep_ms(int ms) {
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    struct timespec pause;
    pause.tv_sec = ms / 1000;
    pause.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&pause, NULL);
#endif
}

static long long now_ms(void) {
#if defined(_WIN32)
    return (long long)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 +
           (long long)(now.tv_nsec / 1000000);
#endif
}

#if defined(_WIN32)
static DWORD WINAPI daemon_thread(void *arg) {
#else
static void *daemon_thread(void *arg) {
#endif
    DaemonJob *job = (DaemonJob *)arg;
    int timed_out = 0;
    FreyaDaemonSocket client =
        freya_daemon_accept(job->listener, 10000, &timed_out);
    if (client != FREYA_DAEMON_INVALID_SOCKET) {
        job->accepted = freya_daemon_recv_authenticated(
            client, job->token, job->deadline_ms,
            &job->request);
        freya_daemon_socket_close(client);
    }
    job->done = 1;
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

static int daemon_start(DaemonJob *job, const char *token,
                        int deadline_ms) {
    int port = 0;
    memset(job, 0, sizeof *job);
    job->token = token;
    job->deadline_ms = deadline_ms;
    job->listener = freya_daemon_listen(&port);
    if (job->listener == FREYA_DAEMON_INVALID_SOCKET) {
        return 0;
    }
#if defined(_WIN32)
    job->thread =
        CreateThread(NULL, 0, daemon_thread, job, 0, NULL);
    if (job->thread == NULL) return 0;
#else
    if (pthread_create(&job->thread, NULL, daemon_thread,
                       job) != 0) {
        return 0;
    }
#endif
    return port;
}

static void daemon_join(DaemonJob *job) {
    long long deadline = now_ms() + 10000;
    while (!job->done && now_ms() < deadline) {
        sleep_ms(10);
    }
    TEST_ASSERT_TRUE_MESSAGE(
        job->done,
        "daemon handler did not finish within the bound");
#if defined(_WIN32)
    WaitForSingleObject(job->thread, 10000);
    CloseHandle(job->thread);
#else
    pthread_join(job->thread, NULL);
#endif
    freya_daemon_socket_close(job->listener);
}

static FreyaDaemonSocket client_connect(int port) {
    FreyaDaemonSocket socket_handle =
        freya_daemon_connect(port, 5000);
    TEST_ASSERT_TRUE(socket_handle !=
                     FREYA_DAEMON_INVALID_SOCKET);
    freya_daemon_socket_timeouts(socket_handle, 5000, 5000);
    return socket_handle;
}

static void send_auth(FreyaDaemonSocket socket_handle,
                      const char *token) {
    FreyaDaemonMessage auth;
    memset(&auth, 0, sizeof auth);
    freya_daemon_message_add_text(&auth, FREYA_DAEMON_MAGIC);
    freya_daemon_message_add_text(&auth, token);
    TEST_ASSERT_TRUE(
        freya_daemon_message_send(socket_handle, &auth));
    freya_daemon_message_free(&auth);
}

static int recv_ack(FreyaDaemonSocket socket_handle) {
    FreyaDaemonMessage ack;
    int ok = freya_daemon_message_recv_bounded(
                 socket_handle, &ack,
                 FREYA_DAEMON_MAX_AUTH_FIELD,
                 FREYA_DAEMON_MAX_AUTH_MESSAGE, 3, 5000) &&
             ack.count == 2 &&
             strcmp(ack.fields[0], FREYA_DAEMON_MAGIC) == 0 &&
             strcmp(ack.fields[1], "auth-ok") == 0;
    freya_daemon_message_free(&ack);
    return ok;
}

static int raw_send(FreyaDaemonSocket socket_handle,
                    const char *data, size_t length) {
#if defined(_WIN32)
    return send((SOCKET)socket_handle, data, (int)length,
                0) == (int)length;
#else
    return send((int)socket_handle, data, length, 0) ==
           (long)length;
#endif
}

static int peer_closed(FreyaDaemonSocket socket_handle) {
    fd_set readable;
    struct timeval wait;
    char byte;
    long got;
    FD_ZERO(&readable);
#if defined(_WIN32)
    FD_SET((SOCKET)socket_handle, &readable);
#else
    FD_SET((int)socket_handle, &readable);
#endif
    wait.tv_sec = 0;
    wait.tv_usec = 0;
    if (select(
#if defined(_WIN32)
            0,
#else
            (int)socket_handle + 1,
#endif
            &readable, NULL, NULL, &wait) <= 0) {
        return 0;
    }
#if defined(_WIN32)
    got = recv((SOCKET)socket_handle, &byte, 1, MSG_PEEK);
#else
    got = (long)recv((int)socket_handle, &byte, 1, MSG_PEEK);
#endif
    return got <= 0;
}

static const char *TOKEN =
    "0123456789abcdef0123456789abcdef"
    "0123456789abcdef0123456789abcdef";

void test_regression_129_daemon_pre_auth_boundary(void) {
    DaemonJob job;
    FreyaDaemonSocket client;
    int port;

    /* Legitimate exchange: auth frame, auth-ok, then
       the body, delivered to the server with the
       command first. */
    port = daemon_start(&job, TOKEN, 5000);
    TEST_ASSERT_TRUE(port > 0);
    client = client_connect(port);
    send_auth(client, TOKEN);
    TEST_ASSERT_TRUE(recv_ack(client));
    {
        FreyaDaemonMessage body;
        memset(&body, 0, sizeof body);
        freya_daemon_message_add_text(&body, "ping");
        freya_daemon_message_add_text(&body, "0.2.0");
        freya_daemon_message_add_text(&body, ".");
        freya_daemon_message_add_text(&body, "0");
        freya_daemon_message_add_text(&body, "0");
        TEST_ASSERT_TRUE(
            freya_daemon_message_send(client, &body));
        freya_daemon_message_free(&body);
    }
    freya_daemon_socket_close(client);
    daemon_join(&job);
    TEST_ASSERT_TRUE(job.accepted);
    TEST_ASSERT_EQUAL_UINT(5, job.request.count);
    TEST_ASSERT_EQUAL_STRING("ping", job.request.fields[0]);
    freya_daemon_message_free(&job.request);

    /* Wrong token: refused from the auth frame alone.
       No ack, no body read, handler finishes. */
    port = daemon_start(&job, TOKEN, 5000);
    TEST_ASSERT_TRUE(port > 0);
    client = client_connect(port);
    send_auth(
        client,
        "ffffffffffffffffffffffffffffffff"
        "ffffffffffffffffffffffffffffffff");
    TEST_ASSERT_FALSE(recv_ack(client));
    freya_daemon_socket_close(client);
    daemon_join(&job);
    TEST_ASSERT_FALSE(job.accepted);

    /* Oversized pre-auth frame: a 1 MiB field header
       is refused at the header, body bytes never
       sent. */
    port = daemon_start(&job, TOKEN, 5000);
    TEST_ASSERT_TRUE(port > 0);
    client = client_connect(port);
    TEST_ASSERT_TRUE(raw_send(client, "1048576\n", 8));
    TEST_ASSERT_FALSE(recv_ack(client));
    freya_daemon_socket_close(client);
    daemon_join(&job);
    TEST_ASSERT_FALSE(job.accepted);

    /* Slow drip: bytes keep arriving well inside any
       per-recv timeout, so only the total pre-auth
       deadline (400 ms here) can cut the connection. */
    port = daemon_start(&job, TOKEN, 400);
    TEST_ASSERT_TRUE(port > 0);
    client = client_connect(port);
    {
        long long started = now_ms();
        int closed = 0;
        int i;
        TEST_ASSERT_TRUE(raw_send(client, "1000\n", 5));
        for (i = 0; i < 40 && !closed; i++) {
            if (!raw_send(client, "x", 1)) {
                closed = 1;
                break;
            }
            sleep_ms(100);
            closed = peer_closed(client);
        }
        TEST_ASSERT_TRUE_MESSAGE(
            closed, "slow-drip pre-auth was not cut");
        TEST_ASSERT_TRUE(now_ms() - started < 3000);
    }
    freya_daemon_socket_close(client);
    daemon_join(&job);
    TEST_ASSERT_FALSE(job.accepted);
}
