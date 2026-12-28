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
       field, conditional, match arm, and immediately-called
       positions; variable by value, mutable variable by shared cell. */
    expect_output(
        "PRIVATE STRUCTURE Box:\n"
        "\tPUBLIC FIELD f: Function(integer) RETURNS integer\n"
        "END STRUCTURE Box\n"
        "PRIVATE FUNCTION make(total: integer) RETURNS Function(integer) RETURNS integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS integer THEN x + total\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tMUTABLE VARIABLE count: integer = 0\n"
        "\tVARIABLE bump: Function() RETURNS integer = ANONYMOUS FUNCTION CAPTURE count () RETURNS integer:\n"
        "\t\tBIND count + 1 TO count\n"
        "\t\tRETURN count\n"
        "\tEND\n"
        "\tVARIABLE boxes: ARRAY OF Box = ARRAY NEW Box(f: make(total)) END\n"
        "\tVARIABLE picked: Function(integer) RETURNS integer = CHOOSE boxes AT 0.f WHEN TRUE OTHERWISE ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x\n"
        "\tVARIABLE matched: integer = MATCH Some(1) { CASE Some(n) THEN (ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS integer THEN x + total)(n), CASE None THEN 0 }\n"
        "\tprint(picked(2))\n"
        "\tprint(matched)\n"
        "\tprint(bump())\n"
        "\tprint(bump())\n"
        "\tprint(count)\n"
        "\tBIND 40 TO count\n"
        "\tprint(bump())\n"
        "END FUNCTION main\n",
        "42\n41\n1\n2\n2\n41\n");

    /* [auto capture] captures every used free variable, and
       only those: a global function needs no capture. */
    expect_output(
        "PRIVATE FUNCTION twice(n: integer) RETURNS integer:\n"
        "\tRETURN n * 2\n"
        "END FUNCTION twice\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tMUTABLE VARIABLE count: integer = 1\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION AUTO CAPTURE (x: integer) RETURNS integer THEN twice(x) + total + count\n"
        "\tBIND 2 TO count\n"
        "\tprint(f(0))\n"
        "END FUNCTION main\n",
        "42\n");

    /* Nested anonymous functions declare the capture at every
       level; async expression bodies and generator blocks
       capture the same way. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tVARIABLE outer: Function() RETURNS Function(integer) RETURNS integer = ANONYMOUS FUNCTION CAPTURE total () RETURNS Function(integer) RETURNS integer THEN ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS integer THEN x + total\n"
        "\tprint(outer()(2))\n"
        "\tVARIABLE f: Function(integer) RETURNS Future OF integer = ASYNCHRONOUS ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS Future OF integer THEN x + total\n"
        "\tprint(block_on(f(2)))\n"
        "\tVARIABLE g: Function(integer) RETURNS Iterator OF integer = GENERATOR ANONYMOUS FUNCTION CAPTURE total (n: integer) RETURNS Iterator OF integer:\n"
        "\t\tYIELD total + n\n"
        "\t\tYIELD total + n + 1\n"
        "\tEND\n"
        "\tprint(g(1).sum())\n"
        "END FUNCTION main\n",
        "42\n42\n83\n");

    /* self is captured explicitly inside a method. */
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC FIELD base: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC FUNCTION adder(SELF: Counter) RETURNS Function(integer) RETURNS integer:\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE SELF (x: integer) RETURNS integer THEN x + SELF.base\n"
        "\tEND FUNCTION adder\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE c: Counter = NEW Counter(base: 40)\n"
        "\tprint(c.adder()(2))\n"
        "END FUNCTION main\n",
        "42\n");

    /* A snapshot capture crosses to a worker thread. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE count: integer = 40\n"
        "\tVARIABLE count_snapshot: integer = count\n"
        "\tVARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE count_snapshot () RETURNS integer THEN count_snapshot + 2)\n"
        "\tprint(handle.join().value_or(-1))\n"
        "END FUNCTION main\n",
        "42\n");

    /* A capture list in a macro transcriber renames with the
       hygienic binding it names, not the call site's. */
    expect_output(
        "PRIVATE MACRO_RULES! with_total:\n"
        "\t($e:EXPR) THEN { (ANONYMOUS FUNCTION () RETURNS integer:\n"
        "\t\tVARIABLE total: integer = 40\n"
        "\t\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS integer THEN x + total\n"
        "\t\tRETURN f($e)\n"
        "\tEND)() }\n"
        "END MACRO_RULES with_total\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 1\n"
        "\tprint(with_total!(2))\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "42\n1\n");

    /* Undeclared, unused, duplicate, unknown, global, self,
       and parameter-conflicting captures are E1402 with the
       exact list to write. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x + total\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E1401]: the anonymous function captures "
        "'total' without declaring it in the capture list");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS integer THEN x + 1\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E1402]: capture 'total' is never used in "
        "the body");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION CAPTURE total, total (x: integer) RETURNS integer THEN x + total\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E1402]: capture 'total' is declared twice");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION CAPTURE totl (x: integer) RETURNS integer THEN x + total\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "did you mean 'CAPTURE total'?");
    expect_error(
        "PRIVATE FUNCTION helper() RETURNS integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: Function() RETURNS integer = ANONYMOUS FUNCTION CAPTURE helper () RETURNS integer THEN helper()\n"
        "\tprint(f())\n"
        "END FUNCTION main\n",
        "error[E1402]: capture 'helper' does not name a "
        "local binding");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: Function() RETURNS integer = ANONYMOUS FUNCTION CAPTURE SELF () RETURNS integer THEN 1\n"
        "\tprint(f())\n"
        "END FUNCTION main\n",
        "error[E1402]: capture 'SELF' has no binding here");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION CAPTURE total (total: integer) RETURNS integer THEN total + 1\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E1402]: capture 'total' conflicts with the "
        "parameter");

    /* An inner capture the outer function does not declare
       is diagnosed at the enclosing function. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tVARIABLE outer: Function() RETURNS Function(integer) RETURNS integer = ANONYMOUS FUNCTION () RETURNS Function(integer) RETURNS integer THEN ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS integer THEN x + total\n"
        "\tprint(outer()(2))\n"
        "END FUNCTION main\n",
        "error[E1401]: an enclosing anonymous function "
        "captures 'total' without declaring it");

    /* An fn(...) literal, a backslash lambda, a generic
       anonymous function, and malformed capture lists are
       all plain errors. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = fn(x: integer) RETURNS integer THEN x + total\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E0201]");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = \\x -> x + 1\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "unexpected character '\\'");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION OF T (x: T) RETURNS T THEN x\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "an anonymous function cannot declare type "
        "parameters");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 40\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION ARRAY total END (x: integer) RETURNS integer THEN x + total\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "expected '(' after 'ANONYMOUS FUNCTION'");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE count: integer = 1\n"
        "\tVARIABLE f: Function() RETURNS integer = ANONYMOUS FUNCTION CAPTURE MUTABLE count () RETURNS integer THEN count\n"
        "\tprint(f())\n"
        "END FUNCTION main\n",
        "the capture list names bindings only");

    /* A mutable variable capture passed directly to thread_spawn
       is diagnosed instead of silently detaching the cell. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE count: integer = 40\n"
        "\tVARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE count () RETURNS integer THEN count + 2)\n"
        "\tprint(handle.join().value_or(-1))\n"
        "END FUNCTION main\n",
        "error[E1402]: thread_spawn capture of "
        "'count' shares a place");
}
