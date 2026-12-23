#include "unity.h"
#include "cpp_program.h"

/* Regression: a reference cycle through a suspended
   generator frame was collected only when the frame was
   destroyed, because generated code traced no frame locals.
   The generator below holds the holder array that holds the
   generator; once make_cycle returns, the cycle is garbage
   while the generator is still suspended at its first
   yield. Allocation pressure must collect it mid-run, so
   the deferred cleanup prints before "after", not at
   shutdown. Before the fix the cleanup printed only after
   "after" (or not at all). */
void test_regression_062_cpp_generator_frame_cycle(void) {
    const char *source =
        "private generator function gen(holder: Iterator<int>[]) -> Iterator<int>:\n"
        "\tdefer print(\"gen-cleanup\")\n"
        "\tmutable var xs: Iterator<int>[] = holder\n"
        "\tprint(len(xs))\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "private function pull(it: Iterator<int>) -> void:\n"
        "\tfor x: int in it:\n"
        "\t\tprint(x)\n"
        "\t\tbreak\n"
        "\tend\n"
        "end\n"
        "private function make_cycle() -> void:\n"
        "\tmutable var holder: Iterator<int>[] = [gen([])]\n"
        "\tmutable var it: Iterator<int> = gen(holder)\n"
        "\tholder[0] = it\n"
        "\tpull(it)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmake_cycle()\n"
        "\tfor i: int in 0..30000:\n"
        "\t\tmutable var junk: int[] = [i, i + 1]\n"
        "\t\tif junk[0] == -1:\n"
        "\t\t\tprint(junk[1])\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(\"after\")\n"
        "end\n";
    char *generated = cpp_regression_generate(source);
    char *out = NULL;
    char *err = NULL;
    int status = cpp_regression_build_run("062", generated,
                                          NULL, &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, err);
    TEST_ASSERT_EQUAL_STRING("1\n1\ngen-cleanup\nafter\n", out);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(generated);
    free(out);
    free(err);
}
