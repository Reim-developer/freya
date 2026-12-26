#include "../test_util.h"
#include "unity.h"

/* Regression: the function type was spelled fn(A) -> B, a
   lowercase keyword form unlike every other named type
   (Iterator<T>, Callback<F>, Map<K, V>), and the canonical
   type string carried the old spelling into diagnostics,
   reflect output, and embedding registration signatures.
   The type is now Function(A) -> B everywhere, Function is
   reserved in type position, and fn(A) -> B is diagnosed
   with the migration. */

void test_regression_101_function_type_spelling(void) {
    /* Parameter, return, nested, array-of-functions, and
       generic-argument positions, plus the canonical string
       in reflect output. Function(integer) -> integer[] returns an
       array; (Function(integer) -> integer)[] is the array form. */
    expect_output(
        "import std::reflect from std as reflect\n"
        "private struct Handler:\n"
        "\tpublic f: Function(integer) -> integer\n"
        "end\n"
        "private function apply(f: Function(integer) -> integer, x: integer) -> integer:\n"
        "\treturn f(x)\n"
        "end\n"
        "private function make(total: integer) -> Function(integer) -> integer:\n"
        "\treturn anonymous function [capture total] "
        "(x: integer) -> integer => x + total\n"
        "end\n"
        "private function pair(f: Function(integer) -> integer) -> integer[]:\n"
        "\treturn [f(1), f(2)]\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvariable f: Function(integer) -> integer = make(40)\n"
        "\tvariable outer: Function() -> Function(integer) -> integer = "
        "anonymous function [capture f] () -> "
        "Function(integer) -> integer => f\n"
        "\tvariable fs: (Function(integer) -> integer)[] = [f, outer()]\n"
        "\tvariable listed: Function(Function(integer) -> integer) -> integer[] "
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
        "42\n41\nFunction(integer) -> integer\n");

    /* The FFI surface: Callback<Function(ptr, ptr) -> integer>
       and ffi::callback<Function(ptr, ptr) -> integer> accept the
       spelling inside nested generics, and an extern callback
       parameter is a Function type. */
    expect_output(
        "import std::ffi from std as ffi\n"
        "private unsafe extern function c_qsort(base: ptr, count: u64, "
        "size: u64, compare: Function(ptr, ptr) -> integer) -> void "
        "from \"c\" symbol \"qsort\"\n"
        "private function main() -> void:\n"
        "\tvariable cmp: Callback<Function(ptr, ptr) -> integer> = "
        "unsafe ffi::callback<Function(ptr, ptr) -> integer>("
        "anonymous function (a: ptr, b: ptr) -> integer => 0)\n"
        "\tprint(cmp.release())\n"
        "end\n",
        "true\n");

    /* A type mismatch names the canonical spelling. */
    expect_error(
        "private function main() -> void:\n"
        "\tvariable f: Function(integer) -> integer = 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "Function(integer) -> integer");

    /* The removed fn(A) -> B type spelling is an error whose
       diagnostic suggests Function(A) -> B, including inside
       generics. */
    expect_error(
        "private function main() -> void:\n"
        "\tvariable f: fn(integer) -> integer = anonymous function "
        "(x: integer) -> integer => x + 1\n"
        "\tprint(f(2))\n"
        "end\n",
        "error[E0203]: the 'fn' function type spelling was "
        "removed; the type is spelled 'Function(A) -> B'");
    expect_error(
        "private function main() -> void:\n"
        "\tvariable ch: Channel<fn(integer) -> integer> = "
        "Channel<fn(integer) -> integer>::unbounded()\n"
        "\tprint(1)\n"
        "end\n",
        "the 'fn' function type spelling was removed");
    /* Function is reserved in type position: bare, generic,
       qualified, and dynamic uses do not resolve to a user type,
       and no declaration may take the name. */
    expect_error(
        "private function main() -> void:\n"
        "\tvariable f: Function = 1\n"
        "\tprint(f)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private function main() -> void:\n"
        "\tvariable f: Function<integer> = 1\n"
        "\tprint(f)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private function main() -> void:\n"
        "\tvariable f: dynamic Function = 1\n"
        "\tprint(f)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private struct Function:\n"
        "\tpublic x: integer\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "struct name 'Function' collides");
    expect_error(
        "private enum Function:\n"
        "\tOnly\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "enum name 'Function' is reserved");
    expect_error(
        "private trait Function:\n"
        "\tpublic function show(self: Self) -> string\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "trait name 'Function' collides");
    expect_error(
        "private type Function = integer\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "'Function' is reserved for the function type");
    expect_error(
        "private function identity<Function>(x: Function) -> Function:\n"
        "\treturn x\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(identity<integer>(1))\n"
        "end\n",
        "reserved for the function type");
    expect_error(
        "private function apply<T: Function>(x: T) -> T:\n"
        "\treturn x\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(apply<integer>(1))\n"
        "end\n",
        "'Function' is reserved for the function type");
}
