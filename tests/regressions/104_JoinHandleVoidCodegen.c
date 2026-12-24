#include "unity.h"
#include "cpp_program.h"

/* Regression: joining a JoinHandle<void> in generated C++
   demanded a deep-copy helper for the void Ok payload,
   emitting `void copy_N(const void& value, ...)` and
   failing the C++ compile. Hippo's per-connection thread
   is the natural shape: a void worker, joined for its
   completion. The Ok payload is the unit value and needs
   no copy. The same native build also emitted calls to
   frt::string_starts_with and frt::string_ends_with,
   which the C++ runtime never defined, so any native
   program using the string prefix/suffix methods failed
   to compile; Hippo's request parser is such a program.
   Both are exercised here. */
void test_regression_104_join_handle_void_codegen(void) {
    const char *source =
        "private function work(n: int) -> void:\n"
        "\tprint(n)\n"
        "\tprint(\"hippo\".starts_with(\"hip\"))\n"
        "\tprint(\"hippo\".starts_with(\"ppo\"))\n"
        "\tprint(\"hippo\".ends_with(\"ppo\"))\n"
        "\tprint(\"hippo\".ends_with(\"hip\"))\n"
        "\tprint(\"hippo\".starts_with(\"\"))\n"
        "\tprint(\"hi\".ends_with(\"hippo\"))\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar n: int = 42\n"
        "\tvar handle: JoinHandle<void> = thread_spawn("
        "anonymous function [capture n]() -> void:\n"
        "\t\twork(n)\n"
        "\tend)\n"
        "\tmatch handle.join():\n"
        "\t\tOk(done):\n"
        "\t\t\tprint(\"joined\")\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n";
    char *generated = cpp_regression_generate(source);
    char *out = NULL;
    char *err = NULL;
    int status = cpp_regression_build_run("104", generated,
                                          NULL, &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, err);
    TEST_ASSERT_EQUAL_STRING(
        "42\ntrue\nfalse\ntrue\nfalse\ntrue\nfalse\njoined\n",
        out);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(generated);
    free(out);
    free(err);
}
