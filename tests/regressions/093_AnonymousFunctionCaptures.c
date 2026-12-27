#include "../test_util.h"
#include "unity.h"

/* Regression: anonymous functions captured outer bindings
   implicitly under the removed fn(...) literal spelling, so
   what a closure captured, and whether it shared a mutable
   cell, was invisible at the literal. The literal is now
   'anonymous function [capture name] (params) returns T',
   'Function(T) returns U' is the type only, and every capture is declared, diagnosed
   when undeclared, unused, duplicated, or global. */

void test_regression_093_anonymous_function_captures(void) {
    /* Declared captures in argument, return, array, struct
       field, ternary, match arm, and immediately-called
       positions; variable by value, mutable variable by shared cell. */
    expect_output(
        "private structure Box:\n"
        "\tpublic field f: Function(integer) returns integer\n"
        "end\n"
        "private function make(total: integer) returns Function(integer) returns integer:\n"
        "\treturn anonymous function [capture total] "
        "(x: integer) returns integer => x + total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tmutable variable count: integer = 0\n"
        "\tvariable bump: Function() returns integer = anonymous function "
        "[capture count] () returns integer:\n"
        "\t\tcount += 1\n"
        "\t\treturn count\n"
        "\tend\n"
        "\tvariable boxes: Box[] = [new Box(f: make(total))]\n"
        "\tvariable picked: Function(integer) returns integer = true ? boxes[0].f : "
        "anonymous function (x: integer) returns integer => x\n"
        "\tvariable matched: integer = match Some(1) { case Some(n) => "
        "(anonymous function [capture total] (x: integer) returns integer "
        "=> x + total)(n), case None => 0 }\n"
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
        "private function twice(n: integer) returns integer:\n"
        "\treturn n * 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tmutable variable count: integer = 1\n"
        "\tvariable f: Function(integer) returns integer = anonymous function "
        "[auto capture] (x: integer) returns integer => "
        "twice(x) + total + count\n"
        "\tcount = 2\n"
        "\tprint(f(0))\n"
        "end\n",
        "42\n");

    /* Nested anonymous functions declare the capture at every
       level; async expression bodies and generator blocks
       capture the same way. */
    expect_output(
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tvariable outer: Function() returns Function(integer) returns integer = anonymous "
        "function [capture total] () returns Function(integer) returns integer => "
        "anonymous function [capture total] (x: integer) returns integer "
        "=> x + total\n"
        "\tprint(outer()(2))\n"
        "\tvariable f: Function(integer) returns Future<integer> = asynchronous anonymous "
        "function [capture total] (x: integer) returns Future<integer> "
        "=> x + total\n"
        "\tprint(block_on(f(2)))\n"
        "\tvariable g: Function(integer) returns Iterator<integer> = generator "
        "anonymous function [capture total] (n: integer) returns "
        "Iterator<integer>:\n"
        "\t\tyield total + n\n"
        "\t\tyield total + n + 1\n"
        "\tend\n"
        "\tprint(g(1).sum())\n"
        "end\n",
        "42\n42\n83\n");

    /* self is captured explicitly inside a method. */
    expect_output(
        "private structure Counter:\n"
        "\tpublic field base: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic function adder(self: Counter) returns Function(integer) returns integer:\n"
        "\t\treturn anonymous function [capture self] "
        "(x: integer) returns integer => x + self.base\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable c: Counter = new Counter(base: 40)\n"
        "\tprint(c.adder()(2))\n"
        "end\n",
        "42\n");

    /* A snapshot capture crosses to a worker thread. */
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable count: integer = 40\n"
        "\tvariable count_snapshot: integer = count\n"
        "\tvariable handle: JoinHandle<integer> = thread_spawn("
        "anonymous function [capture count_snapshot] "
        "() returns integer => count_snapshot + 2)\n"
        "\tprint(handle.join().value_or(-1))\n"
        "end\n",
        "42\n");

    /* A capture list in a macro transcriber renames with the
       hygienic binding it names, not the call site's. */
    expect_output(
        "private macro_rules! with_total:\n"
        "\t($e:expr) => { (anonymous function () returns integer:\n"
        "\t\tvariable total: integer = 40\n"
        "\t\tvariable f: Function(integer) returns integer = anonymous function "
        "[capture total] (x: integer) returns integer => x + total\n"
        "\t\treturn f($e)\n"
        "\tend)() }\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable total: integer = 1\n"
        "\tprint(with_total!(2))\n"
        "\tprint(total)\n"
        "end\n",
        "42\n1\n");

    /* Undeclared, unused, duplicate, unknown, global, self,
       and parameter-conflicting captures are E1402 with the
       exact list to write. */
    expect_error(
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tvariable f: Function(integer) returns integer = anonymous function "
        "(x: integer) returns integer => x + total\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E1401]: the anonymous function captures "
        "'total' without declaring it in the capture list");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tvariable f: Function(integer) returns integer = anonymous function "
        "[capture total] (x: integer) returns integer => x + 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E1402]: capture 'total' is never used in "
        "the body");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tvariable f: Function(integer) returns integer = anonymous function "
        "[capture total, total] (x: integer) returns integer => x + total\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E1402]: capture 'total' is declared twice");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tvariable f: Function(integer) returns integer = anonymous function "
        "[capture totl] (x: integer) returns integer => x + total\n"
        "\tprint(f(2))\n"
        "end\n",
        "did you mean '[capture total]'?");
    expect_error(
        "private function helper() returns integer:\n"
        "\treturn 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable f: Function() returns integer = anonymous function "
        "[capture helper] () returns integer => helper()\n"
        "\tprint(f())\n"
        "end\n",
        "error[E1402]: capture 'helper' does not name a "
        "local binding");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable f: Function() returns integer = anonymous function "
        "[capture self] () returns integer => 1\n"
        "\tprint(f())\n"
        "end\n",
        "error[E1402]: capture 'self' has no binding here");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tvariable f: Function(integer) returns integer = anonymous function "
        "[capture total] (total: integer) returns integer => total + 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E1402]: capture 'total' conflicts with the "
        "parameter");

    /* An inner capture the outer function does not declare
       is diagnosed at the enclosing function. */
    expect_error(
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tvariable outer: Function() returns Function(integer) returns integer = anonymous "
        "function () returns Function(integer) returns integer => anonymous "
        "function [capture total] (x: integer) returns integer => "
        "x + total\n"
        "\tprint(outer()(2))\n"
        "end\n",
        "error[E1401]: an enclosing anonymous function "
        "captures 'total' without declaring it");

    /* An fn(...) literal, a backslash lambda, a generic
       anonymous function, and malformed capture lists are
       all plain errors. */
    expect_error(
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tvariable f: Function(integer) returns integer = fn(x: integer) returns integer => "
        "x + total\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E0201]");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns integer = \\x -> x + 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "unexpected character '\\'");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns integer = anonymous function <T> "
        "(x: T) returns T => x\n"
        "\tprint(f(2))\n"
        "end\n",
        "an anonymous function cannot declare type "
        "parameters");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tvariable f: Function(integer) returns integer = anonymous function "
        "[total] (x: integer) returns integer => x + total\n"
        "\tprint(f(2))\n"
        "end\n",
        "expected 'capture' or 'auto capture' in the "
        "capture list");
    expect_error(
        "private function main() returns void:\n"
        "\tmutable variable count: integer = 1\n"
        "\tvariable f: Function() returns integer = anonymous function "
        "[capture mutable count] () returns integer => count\n"
        "\tprint(f())\n"
        "end\n",
        "the capture list names bindings only");

    /* A mutable variable capture passed directly to thread_spawn
       is diagnosed instead of silently detaching the cell. */
    expect_error(
        "private function main() returns void:\n"
        "\tmutable variable count: integer = 40\n"
        "\tvariable handle: JoinHandle<integer> = thread_spawn("
        "anonymous function [capture count] () returns integer "
        "=> count + 2)\n"
        "\tprint(handle.join().value_or(-1))\n"
        "end\n",
        "error[E1402]: thread_spawn capture of "
        "'count' shares a place");
}
