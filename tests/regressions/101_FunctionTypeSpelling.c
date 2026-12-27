#include "../test_util.h"
#include "unity.h"

/* Regression: the function type was spelled fn(A) returns B, a
   lowercase keyword form unlike every other named type
   (Iterator<T>, Callback<F>, Map<K, V>), and the canonical
   type string carried the old spelling into diagnostics,
   reflect output, and embedding registration signatures.
   The type is now Function(A) returns B everywhere, Function is
   reserved in type position, and fn(A) returns B is a plain
   error. */

void test_regression_101_function_type_spelling(void) {
    /* Parameter, return, nested, array-of-functions, and
       generic-argument positions, plus the canonical string
       in reflect output. Function(integer) returns integer[] returns an
       array; (Function(integer) returns integer)[] is the array form. */
    expect_output(
        "IMPORT std::reflect FROM std AS reflect\n"
        "PRIVATE STRUCTURE Handler:\n"
        "\tPUBLIC FIELD f: Function(integer) RETURNS integer\n"
        "END STRUCTURE Handler\n"
        "PRIVATE FUNCTION apply(f: Function(integer) RETURNS integer, x: integer) RETURNS integer:\n"
        "\tRETURN f(x)\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION make(total: integer) RETURNS Function(integer) RETURNS integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE total (x: integer) RETURNS integer THEN x + total\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION pair(f: Function(integer) RETURNS integer) RETURNS ARRAY OF integer:\n"
        "\tRETURN ARRAY f(1), f(2) END\n"
        "END FUNCTION pair\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = make(40)\n"
        "\tVARIABLE outer: Function() RETURNS Function(integer) RETURNS integer = ANONYMOUS FUNCTION CAPTURE f () RETURNS Function(integer) RETURNS integer THEN f\n"
        "\tVARIABLE fs: ARRAY OF (Function(integer) RETURNS integer) = ARRAY f, outer() END\n"
        "\tVARIABLE listed: Function(Function(integer) RETURNS integer) RETURNS ARRAY OF integer = pair\n"
        "\tprint(apply(fs AT 1, 2))\n"
        "\tprint(listed(f) AT 0)\n"
        "\tMATCH reflect::type_info(\"Handler\"):\n"
        "\t\tCASE Some(info):\n"
        "\t\t\tprint(info.fields AT 0.type_name)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "42\n41\nFunction(integer) RETURNS integer\n");

    /* The FFI surface: Callback<Function(ptr, ptr) returns integer>
       and ffi::callback<Function(ptr, ptr) returns integer> accept the
       spelling inside nested generics, and an extern callback
       parameter is a Function type. */
    expect_output(
        "IMPORT std::ffi FROM std AS ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_qsort(base: pointer, count: u64, size: u64, compare: Function(pointer, pointer) RETURNS integer) RETURNS void FROM LIBRARY \"c\" SYMBOL \"qsort\"\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE cmp: Callback OF Function(pointer, pointer) RETURNS integer = UNSAFE ffi::callback OF Function(pointer, pointer) RETURNS integer(ANONYMOUS FUNCTION (a: pointer, b: pointer) RETURNS integer THEN 0)\n"
        "\tprint(cmp.release())\n"
        "END FUNCTION main\n",
        "true\n");

    /* A type mismatch names the canonical spelling. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: Function(integer) RETURNS integer = 1\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "Function(integer) RETURNS integer");

    /* The fn(A) returns B type form is a plain error, including
       inside generics. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: fn(integer) RETURNS integer = ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x + 1\n"
        "\tprint(f(2))\n"
        "END FUNCTION main\n",
        "error[E0201]");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE ch: Channel OF fn(integer) RETURNS integer = NEW Channel OF fn(integer) RETURNS integer (capacity: unbounded)\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "error[E0201]");
    /* Function is reserved in type position: bare, generic,
       qualified, and dynamic uses do not resolve to a user type,
       and no declaration may take the name. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: Function = 1\n"
        "\tprint(f)\n"
        "END FUNCTION main\n",
        "'Function' is reserved for the function type");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: Function OF integer = 1\n"
        "\tprint(f)\n"
        "END FUNCTION main\n",
        "'Function' is reserved for the function type");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: DYNAMIC Function = 1\n"
        "\tprint(f)\n"
        "END FUNCTION main\n",
        "'Function' is reserved for the function type");
    expect_error(
        "PRIVATE STRUCTURE Function:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE Function\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "structure name 'Function' collides");
    expect_error(
        "PRIVATE ENUMERATION Function:\n"
        "\tOnly\n"
        "END ENUMERATION Function\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "enumeration name 'Function' is reserved");
    expect_error(
        "PRIVATE TRAIT Function:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Function\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "trait name 'Function' collides");
    expect_error(
        "PRIVATE TYPE Function = integer\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "'Function' is reserved for the function type");
    expect_error(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE GENERIC FUNCTION identity(x: Function) WHERE Function: typing::AnyType RETURNS Function:\n"
        "\tRETURN x\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(identity OF integer(1))\n"
        "END FUNCTION main\n",
        "reserved for the function type");
    expect_error(
        "PRIVATE GENERIC FUNCTION apply(x: T) WHERE T: Function RETURNS T:\n"
        "\tRETURN x\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(apply OF integer(1))\n"
        "END FUNCTION main\n",
        "'Function' is reserved for the function type");
}
