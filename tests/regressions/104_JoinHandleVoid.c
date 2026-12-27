#include "unity.h"
#include "../test_util.h"

/* Regression: joining a JoinHandle<void> demanded a copy of
   the void Success payload. Hippo's per-connection thread is the
   natural shape: a void worker, joined for its completion.
   The Success payload is the unit value and needs no copy. The
   string prefix/suffix methods Hippo's request parser uses
   are exercised on the same path. */
void test_regression_104_join_handle_void(void) {
    const char *source =
        "PRIVATE FUNCTION work(n: integer) RETURNS void:\n"
        "\tprint(n)\n"
        "\tprint(\"hippo\".starts_with(\"hip\"))\n"
        "\tprint(\"hippo\".starts_with(\"ppo\"))\n"
        "\tprint(\"hippo\".ends_with(\"ppo\"))\n"
        "\tprint(\"hippo\".ends_with(\"hip\"))\n"
        "\tprint(\"hippo\".starts_with(EMPTY STRING))\n"
        "\tprint(\"hi\".ends_with(\"hippo\"))\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE n: integer = 42\n"
        "\tVARIABLE handle: JoinHandle OF void = thread_spawn(ANONYMOUS FUNCTION CAPTURE n() RETURNS void:\n"
        "\t\twork(n)\n"
        "\tEND)\n"
        "\tMATCH handle.join():\n"
        "\t\tCASE Success(done):\n"
        "\t\t\tprint(\"joined\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n";
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "42\ntrue\nfalse\ntrue\nfalse\ntrue\nfalse\njoined\n",
        result.output);
    TEST_ASSERT_EQUAL_STRING("", result.diagnostics);
}
