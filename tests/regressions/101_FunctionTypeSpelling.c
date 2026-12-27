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
        "import std::reflect from std as reflect\n"
        "private structure Handler:\n"
        "\tpublic field f: Function(integer) returns integer\n"
        "end\n"
        "private function apply(f: Function(integer) returns integer, x: integer) returns integer:\n"
        "\treturn f(x)\n"
        "end\n"
        "private function make(total: integer) returns Function(integer) returns integer:\n"
        "\treturn anonymous function [capture total] "
        "(x: integer) returns integer => x + total\n"
        "end\n"
        "private function pair(f: Function(integer) returns integer) returns integer[]:\n"
        "\treturn [f(1), f(2)]\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns integer = make(40)\n"
        "\tvariable outer: Function() returns Function(integer) returns integer = "
        "anonymous function [capture f] () returns "
        "Function(integer) returns integer => f\n"
        "\tvariable fs: (Function(integer) returns integer)[] = [f, outer()]\n"
        "\tvariable listed: Function(Function(integer) returns integer) returns integer[] "
        "= pair\n"
        "\tprint(apply(fs[1], 2))\n"
        "\tprint(listed(f)[0])\n"
        "\tmatch reflect::type_info(\"Handler\"):\n"
        "\t\tcase Some(info):\n"
        "\t\t\tprint(info.fields[0].type_name)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "42\n41\nFunction(integer) returns integer\n");

    /* The FFI surface: Callback<Function(ptr, ptr) returns integer>
       and ffi::callback<Function(ptr, ptr) returns integer> accept the
       spelling inside nested generics, and an extern callback
       parameter is a Function type. */
    expect_output(
        "import std::ffi from std as ffi\n"
        "private unsafe foreign function c_qsort(base: pointer, count: u64, "
        "size: u64, compare: Function(pointer, pointer) returns integer) returns void "
        "from library \"c\" symbol \"qsort\"\n"
        "private function main() returns void:\n"
        "\tvariable cmp: Callback<Function(pointer, pointer) returns integer> = "
        "unsafe ffi::callback<Function(pointer, pointer) returns integer>("
        "anonymous function (a: pointer, b: pointer) returns integer => 0)\n"
        "\tprint(cmp.release())\n"
        "end\n",
        "true\n");

    /* A type mismatch names the canonical spelling. */
    expect_error(
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns integer = 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "Function(integer) returns integer");

    /* The fn(A) returns B type form is a plain error, including
       inside generics. */
    expect_error(
        "private function main() returns void:\n"
        "\tvariable f: fn(integer) returns integer = anonymous function "
        "(x: integer) returns integer => x + 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E0201]");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<fn(integer) returns integer> = "
        "new Channel<fn(integer) returns integer>(capacity: unbounded)\n"
        "\tprint(1)\n"
        "end\n",
        "error[E0201]");
    /* Function is reserved in type position: bare, generic,
       qualified, and dynamic uses do not resolve to a user type,
       and no declaration may take the name. */
    expect_error(
        "private function main() returns void:\n"
        "\tvariable f: Function = 1\n"
        "\tprint(f)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable f: Function<integer> = 1\n"
        "\tprint(f)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable f: dynamic Function = 1\n"
        "\tprint(f)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private structure Function:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "structure name 'Function' collides");
    expect_error(
        "private enumeration Function:\n"
        "\tOnly\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "enumeration name 'Function' is reserved");
    expect_error(
        "private trait Function:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "trait name 'Function' collides");
    expect_error(
        "private type Function = integer\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "import std::typing from std as typing\n" "private generic function identity(x: Function) where Function: typing::AnyType returns Function:\n"
        "\treturn x\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(identity<integer>(1))\n"
        "end\n",
        "reserved for the function type");
    expect_error(
        "private generic function apply(x: T) where T: Function returns T:\n"
        "\treturn x\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(apply<integer>(1))\n"
        "end\n",
        "'Function' is reserved for the function type");
}
