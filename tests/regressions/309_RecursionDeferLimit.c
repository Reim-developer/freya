#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a deferred cleanup registered in the frame
   that reached the recursion limit never ran on the VM,
   and the top frame's cleanup never ran on the JIT either.
   The synthesized cleanup invocation counted toward the
   256 nested-call depth, so at the ceiling the VM cleanup
   call itself failed the limit and was suppressed under
   the recursion error - zero cleanup lines where the JIT
   splice, running the same body inline in its frame,
   printed every frame below the top one. The batch error
   unwind compounded it: the VM runs every frame's
   cleanups with the frames still live, so a cleanup that
   called a helper failed at the ceiling depth in every
   frame, where the JIT unwinding frame by frame let the
   helper run below the top frame.

   The cleanup invocation now lends its depth back for the
   call, so it does not count toward the limit in either
   engine, while every call the cleanup body itself makes
   counts against the depth its registering frame held:
   a printing cleanup runs in all 255 recursing frames, a
   helper-calling cleanup in the 254 below the ceiling,
   and a cleanup diving three calls deep in the 251 with
   room for the dive. The batch unwind charges each
   record its registering frame's depth, and live frames
   past the call depth - cleanup frames nested inside it -
   are bounded by a frame headroom whose overflow is the
   same recursion-limit error, never a frame array
   overrun. The teeth are the exact line counts on the VM
   and the JIT: before, the VM printed none of them and
   the JIT one frame fewer. */

static size_t count_lines(const char *output) {
    size_t lines = 0;
    const char *p;
    for (p = output; *p != '\0'; p++) {
        if (*p == '\n') {
            lines++;
        }
    }
    return lines;
}

/* Runs one program on the VM and the JIT and asserts both
   fail with the named diagnostic, print byte-identical
   output, and print exactly the expected line count. */
static void expect_unwind(const char *label, const char *source,
                          size_t expected_lines,
                          const char *diagnostic) {
    RunResult vm = run_source_options(source, 0, 1);
    RunResult jit = run_source_options(source, 1, 1);
    char message[160];
    snprintf(message, sizeof message,
             "%s: vm %zu lines, jit %zu lines, expected %zu",
             label, count_lines(vm.output),
             count_lines(jit.output), expected_lines);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, vm.status, message);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, jit.status, message);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(vm.output, jit.output,
                                     message);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(vm.diagnostics,
                                     jit.diagnostics, message);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(expected_lines,
                                   count_lines(vm.output),
                                   message);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(vm.diagnostics, diagnostic), message);
}

void test_regression_309_recursion_defer_limit(void) {
    size_t baseline = freya_runtime_live_objects();

    /* A printing cleanup runs in every recursing frame,
       the frame that hit the limit included: main plus
       255 recurse frames fill the depth, the next call
       fails, and all 255 cleanups print. */
    expect_unwind(
        "print cleanup",
        "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER print(\"cleanup\")\n"
        "\tRETURN recurse(n + 1)\n"
        "END FUNCTION recurse\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(recurse(0))\n"
        "END FUNCTION main\n",
        255, "recursion limit");

    /* Two cleanups per frame both run, last registered
       first, in every frame. */
    expect_unwind(
        "two print cleanups",
        "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER print(\"a\")\n"
        "\tDEFER print(\"b\")\n"
        "\tRETURN recurse(n + 1)\n"
        "END FUNCTION recurse\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(recurse(0))\n"
        "END FUNCTION main\n",
        510, "recursion limit");

    /* A cleanup that calls a helper: the helper call
       counts against the registering frame's depth, so
       it runs in every frame below the ceiling and is
       suppressed in the ceiling frame alone. */
    expect_unwind(
        "helper cleanup",
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE "
        "VALUE void:\n"
        "\tprint(\"helper cleanup\")\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER helper()\n"
        "\tRETURN recurse(n + 1)\n"
        "END FUNCTION recurse\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(recurse(0))\n"
        "END FUNCTION main\n",
        254, "recursion limit");

    /* The same helper cleanup under a division error in
       the ceiling frame: the batch unwind charges each
       record its own frame's depth, so the 254 frames
       below the ceiling still call the helper. */
    expect_unwind(
        "helper cleanup division unwind",
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE "
        "VALUE void:\n"
        "\tprint(\"helper cleanup\")\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER helper()\n"
        "\tIF n GREATER THAN OR EQUAL 254:\n"
        "\t\tRETURN 1 / 0\n"
        "\tEND\n"
        "\tRETURN recurse(n + 1)\n"
        "END FUNCTION recurse\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(recurse(0))\n"
        "END FUNCTION main\n",
        254, "division by zero");

    /* A USING close is a method call inside the cleanup,
       so it follows the helper rule: 254 closes. */
    expect_unwind(
        "using close",
        "PRIVATE STRUCTURE Res:\n"
        "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Res\n"
        "IMPLEMENT Res:\n"
        "\tPUBLIC FUNCTION close(MUTABLE VALUE SELF: Res) "
        "RETURNS IMMUTABLE VALUE void:\n"
        "\t\tprint(\"close\")\n"
        "\tEND FUNCTION close\n"
        "END IMPLEMENT Res\n"
        "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tUSING MUTABLE VALUE r: Res = NEW Res(n: n):\n"
        "\t\tRETURN recurse(n + 1)\n"
        "\tEND\n"
        "END FUNCTION recurse\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(recurse(0))\n"
        "END FUNCTION main\n",
        254, "recursion limit");

    /* Six captures past the inline record bound keep the
       closure form; it runs in every frame and observes
       each frame's own captures, ceiling included. */
    expect_unwind(
        "six capture cleanup",
        "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE a: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE b: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE c: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE d: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE e: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE f: integer = n\n"
        "\tDEFER print(a + b + c + d + e + f)\n"
        "\tRETURN recurse(n + 1)\n"
        "END FUNCTION recurse\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(recurse(0))\n"
        "END FUNCTION main\n",
        255, "recursion limit");

    /* A cleanup that dives three calls deep runs where
       the registering frame leaves room for the dive:
       251 of the 255 frames. */
    expect_unwind(
        "diving cleanup",
        "PRIVATE FUNCTION dive(IMMUTABLE VALUE n: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF n LESS THAN OR EQUAL 0:\n"
        "\t\tprint(\"bottom\")\n"
        "\t\tRETURN 0\n"
        "\tEND\n"
        "\tRETURN dive(n - 1)\n"
        "END FUNCTION dive\n"
        "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER dive(3)\n"
        "\tRETURN recurse(n + 1)\n"
        "END FUNCTION recurse\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(recurse(0))\n"
        "END FUNCTION main\n",
        251, "recursion limit");

    /* An exit requested by an outer cleanup during the
       recursion unwind stays suppressed under the first
       failure; every printing cleanup still runs. */
    expect_unwind(
        "exit cleanup suppressed",
        "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER print(\"cleanup\")\n"
        "\tRETURN recurse(n + 1)\n"
        "END FUNCTION recurse\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER exit(7)\n"
        "\tprint(recurse(0))\n"
        "END FUNCTION main\n",
        255, "recursion limit");

    /* Below the limit nothing changes: a shallow error
       unwind runs each helper cleanup, and a normal
       return runs cleanups last registered first. */
    {
        RunResult vm = run_source_options(
            "PRIVATE FUNCTION helper() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tprint(\"helper cleanup\")\n"
            "END FUNCTION helper\n"
            "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
            "integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tDEFER helper()\n"
            "\tIF n GREATER THAN OR EQUAL 3:\n"
            "\t\tRETURN 1 / 0\n"
            "\tEND\n"
            "\tRETURN recurse(n + 1)\n"
            "END FUNCTION recurse\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tprint(recurse(0))\n"
            "END FUNCTION main\n",
            0, 1);
        RunResult jit = run_source_options(
            "PRIVATE FUNCTION helper() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tprint(\"helper cleanup\")\n"
            "END FUNCTION helper\n"
            "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
            "integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tDEFER helper()\n"
            "\tIF n GREATER THAN OR EQUAL 3:\n"
            "\t\tRETURN 1 / 0\n"
            "\tEND\n"
            "\tRETURN recurse(n + 1)\n"
            "END FUNCTION recurse\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tprint(recurse(0))\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT(1, vm.status);
        TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
        TEST_ASSERT_EQUAL_UINT(4, count_lines(vm.output));
    }
    {
        RunResult vm = run_source_options(
            "PRIVATE FUNCTION work() RETURNS IMMUTABLE "
            "VALUE integer:\n"
            "\tDEFER print(\"first\")\n"
            "\tDEFER print(\"second\")\n"
            "\tRETURN 41\n"
            "END FUNCTION work\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tprint(work() + 1)\n"
            "END FUNCTION main\n",
            0, 1);
        RunResult jit = run_source_options(
            "PRIVATE FUNCTION work() RETURNS IMMUTABLE "
            "VALUE integer:\n"
            "\tDEFER print(\"first\")\n"
            "\tDEFER print(\"second\")\n"
            "\tRETURN 41\n"
            "END FUNCTION work\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tprint(work() + 1)\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT(0, vm.status);
        TEST_ASSERT_EQUAL_STRING("second\nfirst\n42\n",
                                 vm.output);
        TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
