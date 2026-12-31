#include "../test_util.h"
#include "unity.h"

/* Regression: the function type was spelled fn(A) returns B, a
   lowercase keyword form unlike every other named type
   (Iterator<T>, Callback<F>, Map<K, V>), and the canonical
   type string carried the old spelling into diagnostics,
   reflect output, and embedding registration signatures.
   The type is now Function(IMMUTABLE VALUE A) returns B everywhere, Function is
   reserved in type position, and fn(A) returns B is a plain
   error. */

void test_regression_101_function_type_spelling(void) {
    /* Parameter, return, nested, array-of-functions, and
       generic-argument positions, plus the canonical string
       in reflect output. Function(IMMUTABLE VALUE integer) returns integer[] returns an
       array; (Function(IMMUTABLE VALUE integer) returns integer)[] is the array form. */
    expect_output(
        "FROM std IMPORT reflect\n"
        "PRIVATE STRUCTURE Handler:\n"
        "\tPUBLIC MUTABLE VALUE FIELD f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer\n"
        "END STRUCTURE Handler\n"
        "PRIVATE FUNCTION apply(IMMUTABLE VALUE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer, IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN f(x)\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION make(IMMUTABLE VALUE total: integer) RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE total (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + total\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION pair(IMMUTABLE VALUE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE ARRAY OF integer:\n"
        "\tRETURN ARRAY f(1), f(2) END\n"
        "END FUNCTION pair\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = make(40)\n"
        "\tIMMUTABLE VALUE VARIABLE outer: Function() RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE f () RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer THEN f\n"
        "\tIMMUTABLE VALUE VARIABLE fs: ARRAY OF (Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer) = ARRAY f, outer() END\n"
        "\tIMMUTABLE VALUE VARIABLE listed: Function(IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE ARRAY OF integer = pair\n"
        "\tprint(apply(fs AT 1, 2))\n"
        "\tprint(listed(f) AT 0)\n"
        "\tMATCH reflect::type_info(\"Handler\"):\n"
        "\t\tCASE Some(IMMUTABLE VALUE info):\n"
        "\t\t\tprint(info.fields AT 0.type_name)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "42\n41\nFunction(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer\n");

    /* The FFI surface: Callback<Function(IMMUTABLE VALUE ptr, IMMUTABLE VALUE ptr) returns integer>
       and ffi::callback<Function(IMMUTABLE VALUE ptr, IMMUTABLE VALUE ptr) returns integer> accept the
       spelling inside nested generics, and an extern callback
       parameter is a Function type. */
    expect_output(
        "FROM std IMPORT ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_qsort(IMMUTABLE VALUE base: pointer, IMMUTABLE VALUE count: u64, IMMUTABLE VALUE size: u64, IMMUTABLE VALUE compare: Function(IMMUTABLE VALUE pointer, IMMUTABLE VALUE pointer) RETURNS IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE void FROM LIBRARY \"c\" SYMBOL \"qsort\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE cmp: Callback OF Function(IMMUTABLE VALUE pointer, IMMUTABLE VALUE pointer) RETURNS IMMUTABLE VALUE integer = UNSAFE ffi::callback OF Function(IMMUTABLE VALUE pointer, IMMUTABLE VALUE pointer) RETURNS IMMUTABLE VALUE integer(ANONYMOUS FUNCTION (IMMUTABLE VALUE a: pointer, IMMUTABLE VALUE b: pointer) RETURNS IMMUTABLE VALUE integer THEN 0)\n"
        "\tprint(cmp.release())\n"
        "END FUNCTION main\n",
        "true\n");

    /* A type mismatch names the canonical spelling. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = 1\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer");

    /* The fn(A) returns B type form is a plain error, including
       inside generics. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: fn(integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + 1\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E0201]");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF fn(integer) RETURNS IMMUTABLE VALUE integer = NEW Channel OF fn(integer) RETURNS IMMUTABLE VALUE integer (capacity: unbounded)\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "error[E0201]");
    /* Function is reserved in type position: bare, generic,
       qualified, and dynamic uses do not resolve to a user type,
       and no declaration may take the name. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function = 1\n"
        "\tprint(f)\n"
        "END FUNCTION main\n",
        "'Function' is reserved for the function type");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function OF integer = 1\n"
        "\tprint(f)\n"
        "END FUNCTION main\n",
        "'Function' is reserved for the function type");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: SHARED DYNAMIC Function = 1\n"
        "\tprint(f)\n"
        "END FUNCTION main\n",
        "'Function' is reserved for the function type");
    expect_error(
        "PRIVATE STRUCTURE Function:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Function\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "structure name 'Function' collides");
    expect_error(
        "PRIVATE ENUMERATION Function:\n"
        "\tOnly\n"
        "END ENUMERATION Function\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "enumeration name 'Function' is reserved");
    expect_error(
        "PRIVATE TRAIT Function:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Function\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "trait name 'Function' collides");
    expect_error(
        "PRIVATE TYPE Function = integer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "'Function' is reserved for the function type");
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE x: Function) WHERE Function: typing::AnyType RETURNS IMMUTABLE VALUE Function:\n"
        "\tRETURN x\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(identity OF integer(1))\n"
        "END FUNCTION main\n",
        "reserved for the function type");
    expect_error(
        "PRIVATE GENERIC FUNCTION apply(IMMUTABLE VALUE x: T) WHERE T: Function RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN x\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(apply OF integer(1))\n"
        "END FUNCTION main\n",
        "'Function' is reserved for the function type");
}
