#include "../test_util.h"
#include "unity.h"

/* Regression: anonymous functions captured outer bindings
   implicitly under the removed fn(...) literal spelling, so
   what a closure captured, and whether it shared a mutable
   cell, was invisible at the literal. The literal is now
   'anonymous function [capture name] (params) -> T',
   'Function(T) -> U' is the type only, and every capture is declared, diagnosed
   when undeclared, unused, duplicated, or global. */

static void expect_output(const char *source, const char *output) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

void test_regression_093_anonymous_function_captures(void) {
    /* Declared captures in argument, return, array, struct
       field, ternary, match arm, and immediately-called
       positions; var by value, mutable var by shared cell. */
    expect_output(
        "private struct Box:\n"
        "\tpublic f: Function(int) -> int\n"
        "end\n"
        "private function make(total: int) -> Function(int) -> int:\n"
        "\treturn anonymous function [capture total] "
        "(x: int) -> int => x + total\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tmutable var count: int = 0\n"
        "\tvar bump: Function() -> int = anonymous function "
        "[capture count] () -> int:\n"
        "\t\tcount += 1\n"
        "\t\treturn count\n"
        "\tend\n"
        "\tvar boxes: Box[] = [Box { f: make(total) }]\n"
        "\tvar picked: Function(int) -> int = true ? boxes[0].f : "
        "anonymous function (x: int) -> int => x\n"
        "\tvar matched: int = match Some(1) { Some(n) => "
        "(anonymous function [capture total] (x: int) -> int "
        "=> x + total)(n), None => 0 }\n"
        "\tprint(picked(2))\n"
        "\tprint(matched)\n"
        "\tprint(bump())\n"
        "\tprint(bump())\n"
        "\tprint(count)\n"
        "\tcount = 40\n"
        "\tprint(bump())\n"
        "end\n",
        "42\n41\n1\n2\n2\n41\n");

    /* [auto capture] captures every used free variable, and
       only those: a global function needs no capture. */
    expect_output(
        "private function twice(n: int) -> int:\n"
        "\treturn n * 2\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tmutable var count: int = 1\n"
        "\tvar f: Function(int) -> int = anonymous function "
        "[auto capture] (x: int) -> int => "
        "twice(x) + total + count\n"
        "\tcount = 2\n"
        "\tprint(f(0))\n"
        "end\n",
        "42\n");

    /* Nested anonymous functions declare the capture at every
       level; async expression bodies and generator blocks
       capture the same way. */
    expect_output(
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tvar outer: Function() -> Function(int) -> int = anonymous "
        "function [capture total] () -> Function(int) -> int => "
        "anonymous function [capture total] (x: int) -> int "
        "=> x + total\n"
        "\tprint(outer()(2))\n"
        "\tvar f: Function(int) -> Future<int> = async anonymous "
        "function [capture total] (x: int) -> Future<int> "
        "=> x + total\n"
        "\tprint(block_on(f(2)))\n"
        "\tvar g: Function(int) -> Iterator<int> = generator "
        "anonymous function [capture total] (n: int) -> "
        "Iterator<int>:\n"
        "\t\tyield total + n\n"
        "\t\tyield total + n + 1\n"
        "\tend\n"
        "\tprint(g(1).sum())\n"
        "end\n",
        "42\n42\n83\n");

    /* self is captured explicitly inside a method. */
    expect_output(
        "private struct Counter:\n"
        "\tpublic base: int\n"
        "end\n"
        "impl Counter:\n"
        "\tpublic function adder(self: Counter) -> Function(int) -> int:\n"
        "\t\treturn anonymous function [capture self] "
        "(x: int) -> int => x + self.base\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar c: Counter = Counter { base: 40 }\n"
        "\tprint(c.adder()(2))\n"
        "end\n",
        "42\n");

    /* A snapshot capture crosses to a worker thread. */
    expect_output(
        "private function main() -> void:\n"
        "\tmutable var count: int = 40\n"
        "\tvar count_snapshot: int = count\n"
        "\tvar handle: JoinHandle<int> = thread_spawn("
        "anonymous function [capture count_snapshot] "
        "() -> int => count_snapshot + 2)\n"
        "\tprint(handle.join().unwrap_or(-1))\n"
        "end\n",
        "42\n");

    /* A capture list in a macro transcriber renames with the
       hygienic binding it names, not the call site's. */
    expect_output(
        "private macro_rules! with_total:\n"
        "\t($e:expr) => { (anonymous function () -> int:\n"
        "\t\tvar total: int = 40\n"
        "\t\tvar f: Function(int) -> int = anonymous function "
        "[capture total] (x: int) -> int => x + total\n"
        "\t\treturn f($e)\n"
        "\tend)() }\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar total: int = 1\n"
        "\tprint(with_total!(2))\n"
        "\tprint(total)\n"
        "end\n",
        "42\n1\n");

    /* Concise lambdas are exempt from capture lists; an
       explicit anonymous function in a concise file is not. */
    expect_output(
        "enable: concise;\n"
        "\n"
        "main = do\n"
        "\tvar total = 40\n"
        "\tvar f = \\x -> x + total\n"
        "\tprint $ f 2\n"
        "end\n",
        "42\n");
    expect_error(
        "enable: concise;\n"
        "\n"
        "main = do\n"
        "\tvar total = 40\n"
        "\tvar f: Function(int) -> int = anonymous function "
        "(x: int) -> int => x + total\n"
        "\tprint $ f 2\n"
        "end\n",
        "error[E1401]: the anonymous function captures "
        "'total' without declaring it in the capture list");

    /* Undeclared, unused, duplicate, unknown, global, self,
       and parameter-conflicting captures are E1402 with the
       exact list to write. */
    expect_error(
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tvar f: Function(int) -> int = anonymous function "
        "(x: int) -> int => x + total\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E1401]: the anonymous function captures "
        "'total' without declaring it in the capture list");
    expect_error(
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tvar f: Function(int) -> int = anonymous function "
        "[capture total] (x: int) -> int => x + 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E1402]: capture 'total' is never used in "
        "the body");
    expect_error(
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tvar f: Function(int) -> int = anonymous function "
        "[capture total, total] (x: int) -> int => x + total\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E1402]: capture 'total' is declared twice");
    expect_error(
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tvar f: Function(int) -> int = anonymous function "
        "[capture totl] (x: int) -> int => x + total\n"
        "\tprint(f(2))\n"
        "end\n",
        "did you mean '[capture total]'?");
    expect_error(
        "private function helper() -> int:\n"
        "\treturn 1\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar f: Function() -> int = anonymous function "
        "[capture helper] () -> int => helper()\n"
        "\tprint(f())\n"
        "end\n",
        "error[E1402]: capture 'helper' does not name a "
        "local binding");
    expect_error(
        "private function main() -> void:\n"
        "\tvar f: Function() -> int = anonymous function "
        "[capture self] () -> int => 1\n"
        "\tprint(f())\n"
        "end\n",
        "error[E1402]: capture 'self' has no binding here");
    expect_error(
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tvar f: Function(int) -> int = anonymous function "
        "[capture total] (total: int) -> int => total + 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E1402]: capture 'total' conflicts with the "
        "parameter");

    /* An inner capture the outer function does not declare
       is diagnosed at the enclosing function. */
    expect_error(
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tvar outer: Function() -> Function(int) -> int = anonymous "
        "private function () -> Function(int) -> int => anonymous "
        "function [capture total] (x: int) -> int => "
        "x + total\n"
        "\tprint(outer()(2))\n"
        "end\n",
        "error[E1401]: an enclosing anonymous function "
        "captures 'total' without declaring it");

    /* The removed fn(...) literal, the concise spelling in
       an explicit file, a generic anonymous function, and
       malformed capture lists all name the migration. */
    expect_error(
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tvar f: Function(int) -> int = fn(x: int) -> int => "
        "x + total\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E0203]: the 'fn' anonymous function spelling "
        "was removed");
    expect_error(
        "private function main() -> void:\n"
        "\tvar f: Function(int) -> int = \\x -> x + 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "the concise lambda spelling is only available in "
        "a concise file");
    expect_error(
        "private function main() -> void:\n"
        "\tvar f: Function(int) -> int = anonymous function <T> "
        "(x: T) -> T => x\n"
        "\tprint(f(2))\n"
        "end\n",
        "an anonymous function cannot declare type "
        "parameters");
    expect_error(
        "private function main() -> void:\n"
        "\tvar total: int = 40\n"
        "\tvar f: Function(int) -> int = anonymous function "
        "[total] (x: int) -> int => x + total\n"
        "\tprint(f(2))\n"
        "end\n",
        "expected 'capture' or 'auto capture' in the "
        "capture list");
    expect_error(
        "private function main() -> void:\n"
        "\tmutable var count: int = 1\n"
        "\tvar f: Function() -> int = anonymous function "
        "[capture mutable count] () -> int => count\n"
        "\tprint(f())\n"
        "end\n",
        "the capture list names bindings only");

    /* A mutable var capture passed directly to thread_spawn
       is diagnosed instead of silently detaching the cell. */
    expect_error(
        "private function main() -> void:\n"
        "\tmutable var count: int = 40\n"
        "\tvar handle: JoinHandle<int> = thread_spawn("
        "anonymous function [capture count] () -> int "
        "=> count + 2)\n"
        "\tprint(handle.join().unwrap_or(-1))\n"
        "end\n",
        "error[E1402]: thread_spawn capture of mutable "
        "'count' shares one cell");
}
