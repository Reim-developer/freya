#include "../test_util.h"
#include "unity.h"

/* Regression: anonymous functions captured outer bindings
   implicitly under the removed fn(...) literal spelling, so
   what a closure captured, and whether it shared a mutable
   cell, was invisible at the literal. The literal is now
   'anonymous function [capture name] (params) returns T',
   'Function(IMMUTABLE VALUE T) returns U' is the type only, and every capture is declared, diagnosed
   when undeclared, unused, duplicated, or global. */

void test_regression_093_anonymous_function_captures(void) {
    /* Declared captures in argument, return, array, struct
       field, conditional, match arm, and immediately-called
       positions; variable by value, mutable variable by shared cell. */
    expect_output(
        "PRIVATE STRUCTURE Box:\n"
        "\tPUBLIC MUTABLE VALUE FIELD f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer\n"
        "END STRUCTURE Box\n"
        "PRIVATE FUNCTION make(IMMUTABLE VALUE total: integer) RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 0\n"
        "\tIMMUTABLE VALUE VARIABLE bump: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE count () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND count + 1 TO count\n"
        "\t\tRETURN count\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE boxes: ARRAY OF Box = ARRAY NEW Box(f: make(total)) END\n"
        "\tIMMUTABLE VALUE VARIABLE picked: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = CHOOSE boxes AT 0.f WHEN TRUE OTHERWISE ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x\n"
        "\tIMMUTABLE VALUE VARIABLE matched: integer = MATCH Some(1) { CASE Some(IMMUTABLE VALUE n) THEN (ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total)(n), CASE None THEN 0 }\n"
        "\tprint(picked(2))\n"
        "\tprint(matched)\n"
        "\tprint(bump())\n"
        "\tprint(bump())\n"
        "\tprint(count)\n"
        "\tBIND 40 TO count\n"
        "\tprint(bump())\n"
        "END FUNCTION main\n",
        "42\n41\n1\n2\n2\n41\n");

    /* Explicit captures name every used free variable: a global function needs no capture. */
    expect_output(
        "PRIVATE FUNCTION twice(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n * 2\n"
        "END FUNCTION twice\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 1\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total, MUTABLE VALUE count (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN twice(x) + total + count\n"
        "\tBIND 2 TO count\n"
        "\tprint(f(0))\n"
        "END FUNCTION main\n",
        "42\n");

    /* Nested anonymous functions declare the capture at every
       level; async expression bodies and generator blocks
       capture the same way. */
    expect_output(
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE outer: Function() RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total () RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer THEN ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total\n"
        "\tprint(outer()(2))\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE Future OF integer = ASYNCHRONOUS ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer THEN x + total\n"
        "\tprint(block_on_task(f(2)))\n"
        "\tIMMUTABLE VALUE VARIABLE g: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE Iterator OF integer = GENERATOR ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\t\tYIELD total + n\n"
        "\t\tYIELD total + n + 1\n"
        "\tEND\n"
        "\tprint(g(1).sum())\n"
        "END FUNCTION main\n",
        "42\n42\n83\n");

    /* self is captured explicitly inside a method. */
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD base: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC FUNCTION adder(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE SELF (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + SELF.base\n"
        "\tEND FUNCTION adder\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE c: Counter = NEW Counter(base: 40)\n"
        "\tprint(c.adder()(2))\n"
        "END FUNCTION main\n",
        "42\n");

    /* A snapshot capture crosses to a worker thread. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE count_snapshot: integer = count\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE count_snapshot () RETURNS IMMUTABLE VALUE integer THEN count_snapshot + 2)\n"
        "\tprint(handle.join().value_or(-1))\n"
        "END FUNCTION main\n",
        "42\n");

    /* Undeclared, unused, duplicate, unknown, global, self,
       and parameter-conflicting captures are E1402 with the
       exact list to write. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E1401]: the anonymous function captures "
        "'total' without declaring it in the capture list");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + 1\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E1402]: capture 'total' is never used in "
        "the body");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total, IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E1402]: capture 'total' is declared twice");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE totl (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "did you mean 'total'?");
    expect_error(
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE helper () RETURNS IMMUTABLE VALUE integer THEN helper()\n"
        "\tprint(f())\n"
        "END FUNCTION main\n",
        "error[E1402]: capture 'helper' does not name a "
        "local binding");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE SELF () RETURNS IMMUTABLE VALUE integer THEN 1\n"
        "\tprint(f())\n"
        "END FUNCTION main\n",
        "error[E1402]: capture 'SELF' has no binding here");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE total: integer) RETURNS IMMUTABLE VALUE integer THEN total + 1\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E1402]: capture 'total' conflicts with the "
        "parameter");

    /* An inner capture the outer function does not declare
       is diagnosed at the enclosing function. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE outer: Function() RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer THEN ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total\n"
        "\tprint(outer()(2))\n"
        "END FUNCTION main\n",
        "error[E1401]: an enclosing anonymous function "
        "captures 'total' without declaring it");

    /* An fn(...) literal, a backslash lambda, a generic
       anonymous function, and malformed capture lists are
       all plain errors. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = fn(x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E0201]");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = \\x -> x + 1\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "unexpected character '\\'");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION OF T (x: T) RETURNS IMMUTABLE VALUE T THEN x\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "an anonymous function cannot declare type "
        "parameters");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION ARRAY total END (x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "expected '(' after 'ANONYMOUS FUNCTION'");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 1\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE count () RETURNS IMMUTABLE VALUE integer THEN count\n"
        "\tprint(f())\n"
        "END FUNCTION main\n",
        "every binding declares MUTABLE or IMMUTABLE, then VALUE or REFERENCE");

    /* A mutable variable capture passed directly to thread_spawn
       is diagnosed instead of silently detaching the cell. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE count () RETURNS IMMUTABLE VALUE integer THEN count + 2)\n"
        "\tprint(handle.join().value_or(-1))\n"
        "END FUNCTION main\n",
        "error[E1402]: thread_spawn capture of "
        "'count' shares a place");
}
