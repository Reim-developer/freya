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

#include "build/remote_internal.h"
#include "freya/build_file.h"
#include "unity.h"

/* Regression: the remote worker warned and served when
   told to listen beyond loopback without an auth
   token, executing argv for anyone who could reach
   the port, and it read the whole action message (up
   to 512 MiB, 30-minute per-recv timeouts,
   single-threaded) before checking the token, so an
   unauthenticated peer could make it buffer a huge
   frame or occupy it indefinitely with a slow drip.
   Now a non-loopback listen without --auth-env is
   refused at startup, loopback unauthenticated use
   still works, and authentication is a small first
   frame validated under a total deadline before the
   body is read: a wrong token, an oversized pre-auth
   frame, and a slow drip are all refused without the
   body. On the unfixed worker the start-refusal calls
   below bind and serve instead of returning, and the
   auth frame is answered as a malformed request. */

typedef struct {
    FreyaRemoteSocket listener;
    const char *token;
    int deadline_ms;
    volatile int done;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} WorkerJob;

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
static DWORD WINAPI worker_thread(void *arg) {
#else
static void *worker_thread(void *arg) {
#endif
    WorkerJob *job = (WorkerJob *)arg;
    FreyaRemoteSocket client =
        freya_remote_accept(job->listener);
    if (client != FREYA_REMOTE_INVALID_SOCKET) {
        freya_remote_worker_handle_with_deadline(
            client, "freya", job->token, job->deadline_ms);
        freya_remote_socket_close(client);
    }
    job->done = 1;
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

/* Starts one worker connection handler on an ephemeral
   loopback port. Returns the port, or 0 on failure. */
static int worker_start(WorkerJob *job, const char *token,
                        int deadline_ms) {
    char error[256];
    int port = 0;
    memset(job, 0, sizeof *job);
    job->token = token;
    job->deadline_ms = deadline_ms;
    job->listener = freya_remote_listen("127.0.0.1", 0, &port,
                                        error, sizeof error);
    if (job->listener == FREYA_REMOTE_INVALID_SOCKET) {
        return 0;
    }
#if defined(_WIN32)
    job->thread =
        CreateThread(NULL, 0, worker_thread, job, 0, NULL);
    if (job->thread == NULL) return 0;
#else
    if (pthread_create(&job->thread, NULL, worker_thread,
                       job) != 0) {
        return 0;
    }
#endif
    return port;
}

static void worker_join(WorkerJob *job) {
    long long deadline = now_ms() + 10000;
    while (!job->done && now_ms() < deadline) {
        sleep_ms(10);
    }
    TEST_ASSERT_TRUE_MESSAGE(
        job->done,
        "worker handler did not finish within the bound");
#if defined(_WIN32)
    WaitForSingleObject(job->thread, 10000);
    CloseHandle(job->thread);
#else
    pthread_join(job->thread, NULL);
#endif
    freya_remote_socket_close(job->listener);
}

static FreyaRemoteSocket client_connect(int port) {
    char error[256];
    FreyaRemoteSocket socket_handle =
        freya_remote_connect("127.0.0.1", port, 5000, error,
                             sizeof error);
    TEST_ASSERT_TRUE(socket_handle !=
                     FREYA_REMOTE_INVALID_SOCKET);
    freya_remote_socket_timeouts(socket_handle, 5000, 5000);
    return socket_handle;
}

static void send_auth(FreyaRemoteSocket socket_handle,
                      const char *token) {
    FreyaRemoteMessage auth;
    memset(&auth, 0, sizeof auth);
    freya_remote_message_add_text(&auth, FREYA_REMOTE_MAGIC);
    freya_remote_message_add_text(&auth, FREYA_REMOTE_VERSION);
    freya_remote_message_add_text(&auth, token);
    TEST_ASSERT_TRUE(
        freya_remote_message_send(socket_handle, &auth));
    freya_remote_message_free(&auth);
}

/* Receives one response and returns its kind field
   copied into kind, or 0 when the connection closes
   without a complete response. */
static int recv_kind(FreyaRemoteSocket socket_handle,
                     char *kind, size_t capacity,
                     char *detail, size_t detail_capacity) {
    FreyaRemoteMessage response;
    char error[256];
    const char *text;
    if (!freya_remote_message_recv_bounded(
            socket_handle, &response,
            FREYA_REMOTE_MAX_AUTH_FIELD,
            FREYA_REMOTE_MAX_AUTH_MESSAGE, 4, 5000, error,
            sizeof error)) {
        return 0;
    }
    text = response.count >= 3
               ? freya_remote_message_text(&response, 2)
               : NULL;
    snprintf(kind, capacity, "%s", text == NULL ? "" : text);
    text = response.count >= 4
               ? freya_remote_message_text(&response, 3)
               : NULL;
    snprintf(detail, detail_capacity, "%s",
             text == NULL ? "" : text);
    freya_remote_message_free(&response);
    return 1;
}

static int raw_send(FreyaRemoteSocket socket_handle,
                    const char *data, size_t length) {
#if defined(_WIN32)
    return send((SOCKET)socket_handle, data, (int)length,
                0) == (int)length;
#else
    return send((int)socket_handle, data, length, 0) ==
           (long)length;
#endif
}

/* 1 when the peer has closed: readable with nothing to
   peek, or a peek error. */
static int peer_closed(FreyaRemoteSocket socket_handle) {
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

void test_regression_126_remote_worker_auth_boundary(void) {
    WorkerJob job;
    FreyaRemoteSocket client;
    char kind[64];
    char detail[256];
    int port;

    /* Listen policy: loopback spellings only, and a
       name that merely starts with "127." is a DNS
       name, not loopback. */
    TEST_ASSERT_TRUE(
        freya_remote_worker_listen_allowed("127.0.0.1", 0));
    TEST_ASSERT_TRUE(
        freya_remote_worker_listen_allowed("127.5.0.9", 0));
    TEST_ASSERT_TRUE(
        freya_remote_worker_listen_allowed("::1", 0));
    TEST_ASSERT_TRUE(
        freya_remote_worker_listen_allowed("localhost", 0));
    TEST_ASSERT_TRUE(
        freya_remote_worker_listen_allowed("LOCALHOST", 0));
    TEST_ASSERT_FALSE(
        freya_remote_worker_listen_allowed("0.0.0.0", 0));
    TEST_ASSERT_FALSE(
        freya_remote_worker_listen_allowed("::", 0));
    TEST_ASSERT_FALSE(freya_remote_worker_listen_allowed(
        "worker.example.com", 0));
    TEST_ASSERT_FALSE(freya_remote_worker_listen_allowed(
        "127.evil.example.com", 0));
    TEST_ASSERT_FALSE(
        freya_remote_worker_listen_allowed("192.168.1.5", 0));
    TEST_ASSERT_TRUE(freya_remote_worker_listen_allowed(
        "worker.example.com", 1));
    TEST_ASSERT_TRUE(
        freya_remote_worker_listen_allowed("0.0.0.0", 1));

    /* Startup refusal: these return instead of
       binding and serving. */
    {
        char *argv[] = {(char *)"freya",
                        (char *)"build-worker",
                        (char *)"--listen",
                        (char *)"0.0.0.0:0", NULL};
        TEST_ASSERT_EQUAL_INT(
            2, freya_build_worker_command(4, argv));
    }
    {
        char *argv[] = {(char *)"freya",
                        (char *)"build-worker",
                        (char *)"--listen",
                        (char *)"[::]:0", NULL};
        TEST_ASSERT_EQUAL_INT(
            2, freya_build_worker_command(4, argv));
    }
    {
        char *argv[] = {(char *)"freya",
                        (char *)"build-worker",
                        (char *)"--listen",
                        (char *)"127.evil.example.com:0",
                        NULL};
        TEST_ASSERT_EQUAL_INT(
            2, freya_build_worker_command(4, argv));
    }

    /* Loopback unauthenticated use still works: auth
       frame with an empty token, auth-ok, then the
       body reaches validation (no argv declared). */
    port = worker_start(&job, NULL, 5000);
    TEST_ASSERT_TRUE(port > 0);
    client = client_connect(port);
    send_auth(client, "");
    TEST_ASSERT_TRUE(recv_kind(client, kind, sizeof kind,
                               detail, sizeof detail));
    TEST_ASSERT_EQUAL_STRING("auth-ok", kind);
    {
        FreyaRemoteMessage body;
        memset(&body, 0, sizeof body);
        freya_remote_message_add_text(&body, "act");
        freya_remote_message_add_text(&body, "/root");
        freya_remote_message_add_text(&body, "/out");
        freya_remote_message_add_text(&body, "-");
        freya_remote_message_add_text(&body, "0");
        TEST_ASSERT_TRUE(
            freya_remote_message_send(client, &body));
        freya_remote_message_free(&body);
    }
    TEST_ASSERT_TRUE(recv_kind(client, kind, sizeof kind,
                               detail, sizeof detail));
    TEST_ASSERT_EQUAL_STRING("error", kind);
    TEST_ASSERT_NOT_NULL(strstr(detail, "no argv"));
    freya_remote_socket_close(client);
    worker_join(&job);

    /* Correct token: auth-ok. Wrong token: refused
       from the auth frame alone, no body sent or
       read, handler finishes. */
    port = worker_start(&job, "s3cret", 5000);
    TEST_ASSERT_TRUE(port > 0);
    client = client_connect(port);
    send_auth(client, "s3cret");
    TEST_ASSERT_TRUE(recv_kind(client, kind, sizeof kind,
                               detail, sizeof detail));
    TEST_ASSERT_EQUAL_STRING("auth-ok", kind);
    freya_remote_socket_close(client);
    worker_join(&job);

    port = worker_start(&job, "s3cret", 5000);
    TEST_ASSERT_TRUE(port > 0);
    client = client_connect(port);
    send_auth(client, "wrong");
    TEST_ASSERT_TRUE(recv_kind(client, kind, sizeof kind,
                               detail, sizeof detail));
    TEST_ASSERT_EQUAL_STRING("error", kind);
    TEST_ASSERT_NOT_NULL(strstr(detail, "auth token"));
    freya_remote_socket_close(client);
    worker_join(&job);

    /* Oversized pre-auth frame: a 1 MiB field header
       is refused at the header, without the body
       bytes ever being sent. */
    port = worker_start(&job, "s3cret", 5000);
    TEST_ASSERT_TRUE(port > 0);
    client = client_connect(port);
    TEST_ASSERT_TRUE(raw_send(client, "1048576\n", 8));
    TEST_ASSERT_FALSE(recv_kind(client, kind, sizeof kind,
                                detail, sizeof detail));
    freya_remote_socket_close(client);
    worker_join(&job);

    /* Slow drip: bytes keep arriving well inside any
       per-recv timeout, so only the total pre-auth
       deadline (400 ms here) can cut the connection.
       The bound asserted is generous; the point is
       seconds, not the 30-minute idle timeout. */
    port = worker_start(&job, "s3cret", 400);
    TEST_ASSERT_TRUE(port > 0);
    client = client_connect(port);
    {
        long long started = now_ms();
        int closed = 0;
        int i;
        TEST_ASSERT_TRUE(raw_send(client, "4000\n", 5));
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
    freya_remote_socket_close(client);
    worker_join(&job);
}
