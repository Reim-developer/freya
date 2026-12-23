#include "freya/cpp_support.h"
#include "unity.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif

/* Regression: the process-wide socket table was unsynchronized,
   so the canonical server shape - accept on a spawned thread
   while the main thread connects - raced two table stores.
   Both callers could claim the same slot and receive the same
   handle for two different sockets; the client then wrote to
   the accepted socket and both threads read from it, parking
   forever while the reply sat unread in the client socket.
   This is the tcp_test.frey loopback shape repeated: every
   round trip must hand out three distinct handles (listener,
   accepted, connected) and echo correctly. Before the fix the
   loop hung within a few hundred iterations; the distinct
   handle assertions also catch a duplicate claim that happens
   to complete the exchange. The listener binds port 0 and
   reads the assigned port back with freya_tcp_local_port:
   scanning guessed ports in the ephemeral range can claim a
   port another test process already holds on loopback (the
   wildcard SO_REUSEADDR bind succeeds over it on macOS), and
   the connect then reaches that process instead. */

typedef struct {
    int64_t listener;
    int64_t accepted;
    int ok;
} AcceptJob;

static int read_exactly(int64_t handle, char *buffer, size_t want) {
    size_t got = 0;
    while (got < want) {
        char *data = NULL;
        size_t length = 0;
        const char *error = NULL;
        if (!freya_tcp_read(handle, (int64_t)(want - got), &data,
                            &length, &error) ||
            length == 0) {
            free(data);
            return 0;
        }
        memcpy(buffer + got, data, length);
        free(data);
        got += length;
    }
    return 1;
}

static int write_all(int64_t handle, const char *text) {
    int64_t sent = 0;
    const char *error = NULL;
    return freya_tcp_write(handle, text, strlen(text), &sent,
                           &error) &&
           sent == (int64_t)strlen(text);
}

#if defined(_WIN32)
static DWORD WINAPI accept_main(LPVOID argument)
#else
static void *accept_main(void *argument)
#endif
{
    AcceptJob *job = (AcceptJob *)argument;
    const char *error = NULL;
    char buffer[4];
    job->ok = freya_tcp_accept(job->listener, &job->accepted,
                               &error) &&
              read_exactly(job->accepted, buffer, sizeof buffer) &&
              memcmp(buffer, "ping", sizeof buffer) == 0 &&
              write_all(job->accepted, "ping!");
    if (job->accepted != 0) {
        freya_tcp_close(job->accepted);
    }
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

void test_regression_072_tcp_concurrent_handles(void) {
    int i;
    for (i = 0; i < 500; i++) {
        int64_t listener = 0;
        int64_t client = 0;
        int64_t port = 0;
        const char *error = NULL;
        AcceptJob job;
        char reply[5];
#if defined(_WIN32)
        HANDLE thread;
#else
        pthread_t thread;
#endif
        TEST_ASSERT_TRUE_MESSAGE(
            freya_tcp_listen(0, &listener, &error),
            "bind(0) must succeed");
        TEST_ASSERT_TRUE_MESSAGE(
            freya_tcp_local_port(listener, &port, &error) &&
                port > 0,
            "local_port must report the assigned port");
        memset(&job, 0, sizeof job);
        job.listener = listener;
#if defined(_WIN32)
        thread = CreateThread(NULL, 0, accept_main, &job, 0, NULL);
        TEST_ASSERT_NOT_NULL_MESSAGE(thread,
                                     "accept thread must start");
#else
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            0, pthread_create(&thread, NULL, accept_main, &job),
            "accept thread must start");
#endif
        TEST_ASSERT_TRUE_MESSAGE(
            freya_tcp_connect("127.0.0.1", port, &client, &error),
            "connect must succeed");
        TEST_ASSERT_TRUE_MESSAGE(
            client != listener,
            "connected handle must differ from the listener");
        TEST_ASSERT_TRUE_MESSAGE(write_all(client, "ping"),
                                 "client write must succeed");
        TEST_ASSERT_TRUE_MESSAGE(
            read_exactly(client, reply, sizeof reply) &&
                memcmp(reply, "ping!", sizeof reply) == 0,
            "client must read the echo");
        freya_tcp_close(client);
        freya_tcp_close(listener);
#if defined(_WIN32)
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
#else
        pthread_join(thread, NULL);
#endif
        TEST_ASSERT_TRUE_MESSAGE(job.ok,
                                 "accept side must echo");
        TEST_ASSERT_TRUE_MESSAGE(
            job.accepted != listener && job.accepted != client,
            "accepted handle must differ from both others");
    }
}
