#include "../test_util.h"
#include "unity.h"

#include <string.h>

/* Regression: a scalar-JIT main has no VM frame. When it
   called a function whose body ran on the VM (a printing
   void function, below the general-path threshold), the
   JIT call helper entered the callee as the outermost VM
   frame and then popped its result from the stack. The
   RETURN opcode records the outermost result in vm->result
   instead of pushing it, so the pop read below the stack
   buffer: heap corruption, an infinite loop, or a crash
   depending on the garbage value. The zero-argument form
   also exposed a scalar call-argument encoding error:
   mov rsi, r12 was emitted with the wrong REX prefix and
   decoded as mov r14, rsp, overwriting the hot local that
   held the loop bound with the stack pointer, so the loop
   ran effectively forever. Found by corpus case
   integer-0, the first case of the combinatorial corpus.
   The loop runs past every tier-up threshold so the eager
   scalar main and the VM callee path both engage. */

void test_regression_178_jit_outermost_call_result(void) {
    char expected[4096];
    size_t offset = 0;
    int i;
    for (i = 0; i < 100; i++) {
        offset += (size_t)snprintf(expected + offset,
                                   sizeof expected - offset,
                                   "%d\n", i);
    }
    expect_output(
        "PRIVATE FUNCTION show(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(x)\n"
        "END FUNCTION show\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tshow(i)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        expected);

    offset = 0;
    for (i = 0; i < 100; i++) {
        offset += (size_t)snprintf(expected + offset,
                                   sizeof expected - offset,
                                   "9\n");
    }
    snprintf(expected + offset, sizeof expected - offset,
             "done\n");
    expect_output(
        "PRIVATE FUNCTION run_case() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(9)\n"
        "END FUNCTION run_case\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tIF i EQUAL 1:\n"
        "\t\t\tCONTINUE\n"
        "\t\tEND\n"
        "\t\trun_case()\n"
        "\tEND\n"
        "\tprint(\"done\")\n"
        "END FUNCTION main\n",
        /* 99 prints of 9, then done. */
        expected + 2);
}
