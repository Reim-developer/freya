#include "unity.h"
#include "cpp_program.h"

/* Regression: a closure stored in a variable and then sent
   on a channel or spawned on a thread shared its captured
   environment in generated code, while the VM copies the
   environment at the boundary. The received closure, the
   closure nested in a struct, the recursive closure, and
   the spawned worker must each mutate their own copy of
   the captured cell; the sender's count moves only through
   its own calls. Before the fix the received and spawned
   closures advanced the sender's count. */
void test_regression_064_cpp_closure_channel_env_copy(void) {
    const char *source =
        "private struct Box:\n"
        "\tpublic f: Function() -> int\n"
        "\tpublic n: int\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var count: int = 10\n"
        "\tmutable var fact: Function(int) -> int = anonymous function [capture count, fact] (n: int) -> int:\n"
        "\t\tcount = count + 1\n"
        "\t\tif n <= 1:\n"
        "\t\t\treturn count\n"
        "\t\tend\n"
        "\t\treturn fact(n - 1)\n"
        "\tend\n"
        "\tprint(fact(3))\n"
        "\tvar ch: Channel<Box> = Channel<Box>::unbounded()\n"
        "\tvar stored: Function() -> int = anonymous function [capture count] () -> int:\n"
        "\t\tcount = count + 100\n"
        "\t\treturn count\n"
        "\tend\n"
        "\tprint(ch.send(Box { f: stored, n: count }))\n"
        "\tprint(stored())\n"
        "\tmatch ch.recv():\n"
        "\t\tSome(box):\n"
        "\t\t\tprint(box.n)\n"
        "\t\t\tprint(box.f())\n"
        "\t\t\tprint(box.f())\n"
        "\t\tend\n"
        "\t\tNone:\n"
        "\t\t\tprint(-1)\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(count)\n"
        "\tvar worker: Function() -> int = anonymous function [capture count] () -> int:\n"
        "\t\tcount = count + 1000\n"
        "\t\treturn count\n"
        "\tend\n"
        "\tvar handle: JoinHandle<int> = thread_spawn(worker)\n"
        "\tprint(handle.join().unwrap_or(-1))\n"
        "\tprint(count)\n"
        "\tprint(worker())\n"
        "\tvar ch2: Channel<Function(int) -> int> = Channel::unbounded()\n"
        "\tprint(ch2.send(fact))\n"
        "\tmatch ch2.recv():\n"
        "\t\tSome(f):\n"
        "\t\t\tprint(f(2))\n"
        "\t\tend\n"
        "\t\tNone:\n"
        "\t\t\tprint(-1)\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(count)\n"
        "end\n";
    char *generated = cpp_regression_generate(source);
    char *out = NULL;
    char *err = NULL;
    int status = cpp_regression_build_run("064", generated,
                                          NULL, &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, err);
    TEST_ASSERT_EQUAL_STRING("13\ntrue\n113\n13\n113\n213\n113\n1113\n113\n1113\ntrue\n1115\n1113\n", out);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(generated);
    free(out);
    free(err);
}
