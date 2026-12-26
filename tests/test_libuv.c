#define _POSIX_C_SOURCE 200809L

#include "unity.h"
#include "uv.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

/* Smoke test for the libuv dependency itself: the pinned
   version links, a private loop (never the default loop)
   runs a one-shot timer and a cross-thread-style async
   wakeup, every handle closes, and the loop closes clean.
   The reactor glue built on this is exercised through the
   async, thread, and regression suites; this test exists so
   a platform where libuv does not build or link fails by
   name instead of inside the VM. */

static int timer_fired;
static int async_fired;

static void on_timer(uv_timer_t *timer) {
    timer_fired++;
    uv_close((uv_handle_t *)timer, NULL);
}

static void on_async(uv_async_t *async) {
    async_fired++;
    uv_close((uv_handle_t *)async, NULL);
}

static void test_libuv_timer_and_async(void) {
    uv_loop_t loop;
    uv_timer_t timer;
    uv_async_t async;
    timer_fired = 0;
    async_fired = 0;
    TEST_ASSERT_EQUAL_STRING("1.48.0", uv_version_string());
    TEST_ASSERT_EQUAL_INT(0, uv_loop_init(&loop));
    TEST_ASSERT_EQUAL_INT(0, uv_timer_init(&loop, &timer));
    TEST_ASSERT_EQUAL_INT(0, uv_async_init(&loop, &async, on_async));
    TEST_ASSERT_EQUAL_INT(
        0, uv_timer_start(&timer, on_timer, 1, 0));
    TEST_ASSERT_EQUAL_INT(0, uv_async_send(&async));
    TEST_ASSERT_EQUAL_INT(0, uv_run(&loop, UV_RUN_DEFAULT));
    TEST_ASSERT_EQUAL_INT(1, timer_fired);
    TEST_ASSERT_EQUAL_INT(1, async_fired);
    TEST_ASSERT_EQUAL_INT(0, uv_loop_close(&loop));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_libuv_timer_and_async);
    return UNITY_END();
}
