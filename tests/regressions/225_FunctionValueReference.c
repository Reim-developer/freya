#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: a named function or anonymous function with a
   REFERENCE parameter or REFERENCE return could not be used
   as a function value, even though the Function type spells
   every binding mode. A call through a value now passes the
   argument place cell and returns the result place exactly
   as a direct call does, for named, overloaded, generic, and
   anonymous functions, through higher-order parameters and
   function fields. The teeth are behavior: mutation and
   identity observed through the caller place in both the
   JIT (threshold one) and the VM, plus plain rejection of
   a temporary argument, a mode mismatch, a core adapter
   closure, an FFI callback, and a thread reference return. */

static void expect_rejected(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status, source);
}

void test_regression_225_function_value_reference(void) {
    const char *source =
    "FROM std IMPORT typing\n"
    "PRIVATE STRUCTURE Counter:\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Counter\n"
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD bump: Function(IMMUTABLE REFERENCE Counter) RETURNS IMMUTABLE REFERENCE Counter\n"
    "END STRUCTURE Holder\n"
    "PRIVATE OVERLOAD FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) RETURNS IMMUTABLE VALUE void:\n"
    "\tBIND counter.value + 1 TO counter.value\n"
    "END FUNCTION bump\n"
    "PRIVATE OVERLOAD FUNCTION bump(IMMUTABLE REFERENCE n: integer) RETURNS IMMUTABLE VALUE void:\n"
    "\tBIND n + 10 TO n\n"
    "END FUNCTION bump\n"
    "PRIVATE GENERIC FUNCTION identity_ref(IMMUTABLE REFERENCE item: T) WHERE T: typing::AnyType RETURNS IMMUTABLE REFERENCE T:\n"
    "\tRETURN item\n"
    "END FUNCTION identity_ref\n"
    "PRIVATE FUNCTION apply(IMMUTABLE VALUE f: Function(IMMUTABLE REFERENCE Counter) RETURNS IMMUTABLE REFERENCE Counter, IMMUTABLE REFERENCE counter: Counter) RETURNS IMMUTABLE REFERENCE Counter:\n"
    "\tRETURN f(counter)\n"
    "END FUNCTION apply\n"
    "PRIVATE FUNCTION make() RETURNS IMMUTABLE REFERENCE Counter:\n"
    "\tMUTABLE VALUE VARIABLE local: Counter = NEW Counter(value: 5)\n"
    "\tRETURN local\n"
    "END FUNCTION make\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(value: 41)\n"
    "\tMUTABLE VALUE VARIABLE n: integer = 1\n"
    "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE REFERENCE Counter) RETURNS IMMUTABLE VALUE void = bump\n"
    "\tIMMUTABLE VALUE VARIABLE g: Function(IMMUTABLE REFERENCE integer) RETURNS IMMUTABLE VALUE void = bump\n"
    "\tf(counter)\n"
    "\tg(n)\n"
    "\tprint(counter.value)\n"
    "\tprint(n)\n"
    "\tIMMUTABLE VALUE VARIABLE pick: Function(IMMUTABLE REFERENCE Counter) RETURNS IMMUTABLE REFERENCE Counter = identity_ref OF Counter\n"
    "\tIMMUTABLE REFERENCE VARIABLE alias: Counter = apply(pick, counter)\n"
    "\tBIND 99 TO alias.value\n"
    "\tprint(counter.value)\n"
    "\tprint(alias IDENTICAL TO counter)\n"
    "\tIMMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(bump: ANONYMOUS FUNCTION (IMMUTABLE REFERENCE c: Counter) RETURNS IMMUTABLE REFERENCE Counter:\n"
    "\t\tBIND c.value + 1 TO c.value\n"
    "\t\tRETURN c\n"
    "\tEND)\n"
    "\tIMMUTABLE REFERENCE VARIABLE via_field: Counter = holder.bump(counter)\n"
    "\tprint(counter.value)\n"
    "\tprint(via_field IDENTICAL TO counter)\n"
    "\tMUTABLE VALUE VARIABLE other: Counter = NEW Counter(value: 7)\n"
    "\tIMMUTABLE VALUE VARIABLE choose_other: Function(IMMUTABLE REFERENCE Counter) RETURNS IMMUTABLE REFERENCE Counter = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE other (IMMUTABLE REFERENCE c: Counter) RETURNS IMMUTABLE REFERENCE Counter:\n"
    "\t\tRETURN other\n"
    "\tEND\n"
    "\tIMMUTABLE REFERENCE VARIABLE chosen: Counter = choose_other(counter)\n"
    "\tBIND 70 TO chosen.value\n"
    "\tprint(other.value)\n"
    "\tprint(chosen IDENTICAL TO other)\n"
    "\tIMMUTABLE VALUE VARIABLE m: Function() RETURNS IMMUTABLE REFERENCE Counter = make\n"
    "\tIMMUTABLE REFERENCE VARIABLE escaped: Counter = m()\n"
    "\tBIND escaped.value + 1 TO escaped.value\n"
    "\tprint(escaped.value)\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 1000:\n"
    "\t\tf(counter)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(counter.value)\n"
    "END FUNCTION main\n";
    const char *expected =
        "42\n11\n99\ntrue\n100\ntrue\n70\ntrue\n6\n1100\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);

    /* Rejected: temporary. */
    expect_rejected(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND counter.value + 1 TO counter.value\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE REFERENCE Counter) RETURNS IMMUTABLE VALUE void = bump\n"
        "\tf(NEW Counter(value: 1))\n"
        "END FUNCTION main\n");

    /* Rejected: mode mismatch. */
    expect_rejected(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND counter.value + 1 TO counter.value\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE Counter) RETURNS IMMUTABLE VALUE void = bump\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");

    /* Rejected: core adapter. */
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END\n"
        "\tprint(xs.map(ANONYMOUS FUNCTION (IMMUTABLE REFERENCE n: integer) RETURNS IMMUTABLE VALUE integer THEN n + 1).sum())\n"
        "END FUNCTION main\n");

    /* Rejected: callback. */
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE cb: Callback OF Function(IMMUTABLE REFERENCE integer) RETURNS IMMUTABLE VALUE integer = UNSAFE ffi::callback(ANONYMOUS FUNCTION (IMMUTABLE REFERENCE n: integer) RETURNS IMMUTABLE VALUE integer THEN n)\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");

    /* Rejected: thread return. */
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE total () RETURNS IMMUTABLE REFERENCE integer THEN total)\n"
        "\tprint(handle.join())\n"
        "END FUNCTION main\n");
}
